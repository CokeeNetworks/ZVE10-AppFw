//! Wi-Fi（TCP 7777 `zve10_agent.so`）纯 Rust 传输通道。
//!
//! 协议：
//! - `PING` -> `PONG`
//! - `RUN <n>\n<cmd>` -> `OUT <m>\n<out>`
//! - `SIZE <path>\n` -> `SIZE <n>`
//! - `GET <off> <len> <path>\n` -> `DATA <n>\n<bytes>`
//! - `PUT <total>\n<path>\0<bytes>` -> `OK`
//! - `WR <off> <len>\n<path>\0<bytes>` -> `OK`
//! - `SYNC\n` -> `OK`

use crate::builder::parse_camera_astra_version_txt;
use crate::ext2::parse_ext2_superblock;
use crate::image_audit::{
    changed_chunk_indices, default_cache_dir, estimate_write_seconds, require_image,
};
use crate::models::{
    format_duration, human_size, BlockState, DeviceProbeResult, PartitionInfo, WbiStatus,
    WifiCandidate,
};
use crate::payloads::sha256_hex;
use crate::safety::{
    self, assert_path_not_forbidden, assert_valid_image_size, assert_wifi_target_device,
    ALLOWED_WIFI_DEVICE, EXPECTED_A15_SIZE, FLASH_PARTITION, SPARSE_BLK, WBI_HEADER_SIZE,
};
use crate::transports::{
    atomic_write_json, load_resume_offsets, frozen_image, resolve_backup_target_dir,
    verify_skipped_ranges, ProgressCheckpoint, ProgressSink,
};
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpStream, UdpSocket};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

pub const DEFAULT_WIFI_PORT: u16 = 7777;
pub const WIFI_WBI_DEVICE: &str = "/dev/nflasha5";
pub const WIFI_FAIL_V2_PATH: &str = "/setting/astra/fail_v2";
pub const WIFI_VERSION_PATH: &str = "/version.txt";
pub const MAX_REMOTE_READ: usize = 8 * 1024 * 1024;

pub const RESET_FUSE_COMMAND: &str =
    "echo 0 > /setting/astra/fail_v2 && rm -rf /tmp/astra* && rm -rf /setting/astra/disable && echo ASTRA_RESET_OK";

fn checked_reset(client: &mut WifiAgentClient) -> Result<(), String> {
    if client.run(RESET_FUSE_COMMAND)?.trim() != "ASTRA_RESET_OK" {
        return Err("清熔断命令未确认成功，已停止".into());
    }
    client.sync()?;
    if client.run(&format!("cat {WIFI_FAIL_V2_PATH}"))?.trim() != "0" {
        return Err("清熔断回读失败，已停止".into());
    }
    Ok(())
}

const BOOT_LOG_PATHS: &[&str] = &[
    "/log/astra/boot.log",
    "/log/boot.log",
    "/log/kernel.log",
    "/log/syslog.log",
    "/log/messages",
    "/tmp/astra_boot.log",
];

pub struct WifiAgentClient {
    ip: String,
    port: u16,
    reader: BufReader<TcpStream>,
    writer: TcpStream,
}

impl WifiAgentClient {
    pub fn connect(ip: &str, port: u16, timeout: Duration) -> Result<Self, String> {
        let addr_str = format!("{}:{port}", ip.trim());
        let addr: SocketAddr = addr_str
            .parse()
            .map_err(|_| format!("无效的相机地址: {addr_str}"))?;
        let stream = TcpStream::connect_timeout(&addr, timeout)
            .map_err(|e| format!("连接 Wi-Fi Agent {addr_str} 失败: {e}"))?;
        let _ = stream.set_read_timeout(Some(timeout));
        let _ = stream.set_write_timeout(Some(timeout));
        let _ = stream.set_nodelay(true);
        let writer = stream
            .try_clone()
            .map_err(|e| format!("复制 TCP 句柄失败: {e}"))?;
        Ok(Self {
            ip: ip.trim().to_string(),
            port,
            reader: BufReader::new(stream),
            writer,
        })
    }

    fn send_all(&mut self, data: &[u8]) -> Result<(), String> {
        self.writer
            .write_all(data)
            .map_err(|e| format!("发送到 {}:{} 失败: {e}", self.ip, self.port))
    }

    fn read_line(&mut self) -> Result<String, String> {
        let mut line = String::new();
        let n = self
            .reader
            .read_line(&mut line)
            .map_err(|e| format!("读取 {}:{} 响应失败: {e}", self.ip, self.port))?;
        if n == 0 {
            return Err(format!("Wi-Fi Agent {}:{} 连接已关闭", self.ip, self.port));
        }
        Ok(line.trim_end_matches(&['\r', '\n'][..]).to_string())
    }

    fn read_exact(&mut self, len: usize) -> Result<Vec<u8>, String> {
        let mut buf = vec![0u8; len];
        self.reader
            .read_exact(&mut buf)
            .map_err(|e| format!("读取 {}:{} 数据流中断: {e}", self.ip, self.port))?;
        Ok(buf)
    }

    fn check_ok(&mut self) -> Result<(), String> {
        let line = self.read_line()?;
        if let Some(rest) = line.strip_prefix("ERR") {
            return Err(format!("相机 Agent 返回错误: {}", rest.trim()));
        }
        if line.trim() != "OK" {
            return Err(format!("Wi-Fi Agent 响应异常: {line:?}"));
        }
        Ok(())
    }

    pub fn ping(&mut self) -> Result<bool, String> {
        self.send_all(b"PING\n")?;
        Ok(self.read_line()?.trim().starts_with("PONG"))
    }

    pub fn run(&mut self, cmd: &str) -> Result<String, String> {
        let payload = cmd.as_bytes();
        if payload.len() > 16 * 1024 * 1024 {
            return Err("RUN 命令过长（> 16 MiB）".into());
        }
        self.send_all(format!("RUN {}\n", payload.len()).as_bytes())?;
        self.send_all(payload)?;
        let line = self.read_line()?;
        if let Some(rest) = line.strip_prefix("ERR") {
            return Err(format!("RUN 错误: {}", rest.trim()));
        }
        let size_str = line
            .strip_prefix("OUT ")
            .ok_or_else(|| format!("RUN 响应异常: {line:?}"))?;
        let size: usize = size_str
            .trim()
            .parse()
            .map_err(|_| format!("RUN 输出长度异常: {line:?}"))?;
        let data = self.read_exact(size)?;
        Ok(String::from_utf8_lossy(&data).to_string())
    }

    pub fn size(&mut self, remote_path: &str) -> Result<u64, String> {
        assert_path_not_forbidden(remote_path).map_err(|e| e.to_string())?;
        self.send_all(format!("SIZE {remote_path}\n").as_bytes())?;
        let line = self.read_line()?;
        if let Some(rest) = line.strip_prefix("ERR") {
            return Err(format!("SIZE {remote_path} 错误: {}", rest.trim()));
        }
        let size_str = line
            .strip_prefix("SIZE ")
            .ok_or_else(|| format!("SIZE 响应异常: {line:?}"))?;
        size_str
            .trim()
            .parse::<u64>()
            .map_err(|_| format!("SIZE 数值异常: {line:?}"))
    }

    pub fn get_chunk(&mut self, remote_path: &str, offset: u64, length: usize) -> Result<Vec<u8>, String> {
        assert_path_not_forbidden(remote_path).map_err(|e| e.to_string())?;
        if length == 0 {
            return Ok(Vec::new());
        }
        if length > MAX_REMOTE_READ {
            return Err(format!("单次 GET 过大: {length} B（上限 {MAX_REMOTE_READ} B）"));
        }
        self.send_all(format!("GET {offset} {length} {remote_path}\n").as_bytes())?;
        let line = self.read_line()?;
        if let Some(rest) = line.strip_prefix("ERR") {
            return Err(format!("GET 错误: {}", rest.trim()));
        }
        let size_str = line
            .strip_prefix("DATA ")
            .ok_or_else(|| format!("GET 响应异常: {line:?}"))?;
        let size: usize = size_str
            .trim()
            .parse()
            .map_err(|_| format!("GET 长度异常: {line:?}"))?;
        self.read_exact(size)
    }

    #[allow(dead_code)]
    pub fn put_bytes(&mut self, remote_path: &str, data: &[u8]) -> Result<(), String> {
        assert_path_not_forbidden(remote_path).map_err(|e| e.to_string())?;
        let path_bytes = remote_path.as_bytes();
        let total = path_bytes.len() + 1 + data.len();
        self.send_all(format!("PUT {total}\n").as_bytes())?;
        self.send_all(path_bytes)?;
        self.send_all(&[0u8])?;
        for chunk in data.chunks(1024 * 1024) {
            self.send_all(chunk)?;
        }
        self.check_ok()
    }

    pub fn wr_chunk(&mut self, remote_path: &str, offset: u64, data: &[u8]) -> Result<(), String> {
        assert_wifi_target_device(remote_path).map_err(|e| e.to_string())?;
        assert_path_not_forbidden(remote_path).map_err(|e| e.to_string())?;
        let path_bytes = remote_path.as_bytes();
        self.send_all(format!("WR {offset} {}\n", data.len()).as_bytes())?;
        self.send_all(path_bytes)?;
        self.send_all(&[0u8])?;
        self.send_all(data)?;
        self.check_ok()
    }

    pub fn sync(&mut self) -> Result<(), String> {
        self.send_all(b"SYNC\n")?;
        self.check_ok()
    }
}

fn local_ipv4_prefix_candidates() -> Vec<Ipv4Addr> {
    let mut out = Vec::new();
    let mut push_unique = |ip: Ipv4Addr| {
        if !ip.is_loopback() && !ip.is_unspecified() && !ip.is_link_local() && !out.contains(&ip) {
            out.push(ip);
        }
    };

    if let Ok(sock) = UdpSocket::bind("0.0.0.0:0") {
        if sock.connect("8.8.8.8:80").is_ok() {
            if let Ok(SocketAddr::V4(v4)) = sock.local_addr() {
                push_unique(*v4.ip());
            }
        }
    }

    // 枚举本机所有活跃 IPv4 网卡（支持多网卡 / 相机直连 Wi-Fi 热点 / 家用局域网同时发现）
    #[cfg(target_os = "windows")]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        if let Ok(output) = std::process::Command::new("ipconfig")
            .creation_flags(CREATE_NO_WINDOW)
            .output()
        {
            let text = String::from_utf8_lossy(&output.stdout);
            for line in text.lines() {
                if !line.contains("IPv4") && !line.contains("IP Address") && !line.contains("地址") {
                    continue;
                }
                if let Some(val) = line.rsplit(':').next() {
                    let cleaned = val.trim().trim_end_matches("(Preferred)").trim();
                    if let Ok(ip) = cleaned.parse::<Ipv4Addr>() {
                        push_unique(ip);
                    }
                }
            }
        }
    }

    #[cfg(target_os = "macos")]
    {
        if let Ok(output) = std::process::Command::new("ifconfig").output() {
            let text = String::from_utf8_lossy(&output.stdout);
            for line in text.lines() {
                let t = line.trim();
                if let Some(rest) = t.strip_prefix("inet ") {
                    if let Some(ip_str) = rest.split_whitespace().next() {
                        if let Ok(ip) = ip_str.parse::<Ipv4Addr>() {
                            push_unique(ip);
                        }
                    }
                }
            }
        }
    }

    #[cfg(all(not(target_os = "windows"), not(target_os = "macos")))]
    {
        if let Ok(output) = std::process::Command::new("ip")
            .args(["-4", "-o", "addr", "show"])
            .output()
        {
            let text = String::from_utf8_lossy(&output.stdout);
            for line in text.lines() {
                for tok in line.split_whitespace() {
                    if let Some((ip_str, _)) = tok.split_once('/') {
                        if let Ok(ip) = ip_str.parse::<Ipv4Addr>() {
                            push_unique(ip);
                        }
                    }
                }
            }
        }
    }

    // 索尼相机常见直连热点网关
    push_unique(Ipv4Addr::new(192, 168, 122, 1));
    out
}

fn arp_neighbor_ips() -> Vec<String> {
    let mut hosts = Vec::new();
    let mut push_unique = |ip: Ipv4Addr| {
        if !ip.is_loopback()
            && !ip.is_unspecified()
            && !ip.is_multicast()
            && !ip.is_broadcast()
            && ip.octets()[3] != 255
        {
            let s = ip.to_string();
            if !hosts.contains(&s) {
                hosts.push(s);
            }
        }
    };

    #[cfg(target_os = "windows")]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        if let Ok(output) = std::process::Command::new("arp")
            .arg("-a")
            .creation_flags(CREATE_NO_WINDOW)
            .output()
        {
            let text = String::from_utf8_lossy(&output.stdout);
            for line in text.lines() {
                let parts: Vec<&str> = line.split_whitespace().collect();
                if parts.len() >= 2 {
                    if let Ok(ip) = parts[0].parse::<Ipv4Addr>() {
                        let mac = parts[1].to_ascii_lowercase();
                        if (mac.contains('-') || mac.contains(':'))
                            && mac != "ff-ff-ff-ff-ff-ff"
                            && mac != "00-00-00-00-00-00"
                        {
                            push_unique(ip);
                        }
                    }
                }
            }
        }
    }

    #[cfg(target_os = "macos")]
    {
        if let Ok(output) = std::process::Command::new("arp").arg("-an").output() {
            let text = String::from_utf8_lossy(&output.stdout);
            for line in text.lines() {
                if line.contains("(incomplete)") {
                    continue;
                }
                if let (Some(l), Some(r)) = (line.find('('), line.find(')')) {
                    if r > l + 1 {
                        if let Ok(ip) = line[l + 1..r].parse::<Ipv4Addr>() {
                            push_unique(ip);
                        }
                    }
                }
            }
        }
    }

    #[cfg(all(not(target_os = "windows"), not(target_os = "macos")))]
    {
        if let Ok(text) = fs::read_to_string("/proc/net/arp") {
            for line in text.lines().skip(1) {
                let parts: Vec<&str> = line.split_whitespace().collect();
                if parts.len() >= 4 && parts[3] != "00:00:00:00:00:00" {
                    if let Ok(ip) = parts[0].parse::<Ipv4Addr>() {
                        push_unique(ip);
                    }
                }
            }
        }
        if let Ok(output) = std::process::Command::new("ip")
            .args(["-4", "neigh", "show"])
            .output()
        {
            let text = String::from_utf8_lossy(&output.stdout);
            for line in text.lines() {
                if line.contains("FAILED") || line.contains("INCOMPLETE") {
                    continue;
                }
                if let Some(ip_str) = line.split_whitespace().next() {
                    if let Ok(ip) = ip_str.parse::<Ipv4Addr>() {
                        push_unique(ip);
                    }
                }
            }
        }
    }
    hosts
}

fn expand_subnet_hosts(spec: &str, max_hosts: usize) -> Vec<String> {
    let trimmed = spec.trim();
    if trimmed.is_empty() {
        return Vec::new();
    }
    let ip_part = trimmed.split('/').next().unwrap_or(trimmed);
    let Ok(ip) = ip_part.parse::<Ipv4Addr>() else {
        return Vec::new();
    };
    if trimmed.ends_with("/32") {
        return vec![ip.to_string()];
    }
    let octets = ip.octets();
    let mut hosts = Vec::with_capacity(max_hosts.min(254));
    for last in 1..=254u8 {
        hosts.push(format!("{}.{}.{}.{}", octets[0], octets[1], octets[2], last));
        if hosts.len() >= max_hosts {
            break;
        }
    }
    hosts
}

/// 并发探测局域网 TCP 7777，并用 `PING -> PONG` 验证是真正的相机 Agent。
///
/// 优先扫描 ARP 缓存中的活跃主机与索尼相机热点网关，再并发扫描本机全部 IPv4 网卡所在 `/24` 子网。
pub fn scan_wifi_agents(
    custom_subnet: Option<&str>,
    port: u16,
    timeout_ms: u64,
) -> Vec<WifiCandidate> {
    let mut ordered_targets: Vec<(String, String)> = Vec::new();
    let mut seen: BTreeSet<String> = BTreeSet::new();
    let mut add_target = |host: String, source: &str| {
        if seen.insert(host.clone()) {
            ordered_targets.push((host, source.to_string()));
        }
    };

    if let Some(sub) = custom_subnet.filter(|s| !s.trim().is_empty()) {
        for part in sub.split(',') {
            for host in expand_subnet_hosts(part, 254) {
                add_target(host, "自定义网段");
            }
        }
    } else {
        // 1. 最高优先级：索尼热点直连 IP 与 ARP 缓存邻居（毫秒级命中）
        add_target("192.168.122.1".into(), "相机热点");
        for host in arp_neighbor_ips() {
            add_target(host, "ARP 邻居");
        }
        // 2. 全网卡 /24 子网补充扫描（最多扫描前 3 个私网 /24，避免虚拟网卡拖慢）
        let mut scanned_prefixes: BTreeSet<[u8; 3]> = BTreeSet::new();
        for ip in local_ipv4_prefix_candidates() {
            let oct = ip.octets();
            if oct == [192, 168, 122, 1] {
                continue;
            }
            let prefix = [oct[0], oct[1], oct[2]];
            if scanned_prefixes.len() >= 3 || !scanned_prefixes.insert(prefix) {
                continue;
            }
            for host in expand_subnet_hosts(&ip.to_string(), 254) {
                add_target(host, "局域网");
            }
        }
    }
    add_target("127.0.0.1".into(), "本机回环");

    let items = ordered_targets;
    let found = Arc::new(Mutex::new(Vec::<WifiCandidate>::new()));
    let cursor = Arc::new(std::sync::atomic::AtomicUsize::new(0));
    let timeout = Duration::from_millis(timeout_ms.max(80));
    let workers = 64.min(items.len()).max(1);
    let shared_items = Arc::new(items);

    let mut handles = Vec::with_capacity(workers);
    for _ in 0..workers {
        let items_ref = Arc::clone(&shared_items);
        let found_ref = Arc::clone(&found);
        let cur_ref = Arc::clone(&cursor);
        handles.push(std::thread::spawn(move || loop {
            let idx = cur_ref.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            if idx >= items_ref.len() {
                break;
            }
            let (host, source) = &items_ref[idx];
            let started = Instant::now();
            if let Ok(mut client) = WifiAgentClient::connect(host, port, timeout) {
                if client.ping().unwrap_or(false) {
                    let latency = (started.elapsed().as_secs_f64() * 10000.0).round() / 10.0;
                    if let Ok(mut guard) = found_ref.lock() {
                        guard.push(WifiCandidate {
                            ip: host.clone(),
                            port,
                            latency_ms: latency,
                            source: source.clone(),
                        });
                    }
                }
            }
        }));
    }
    for h in handles {
        let _ = h.join();
    }
    let mut results = found.lock().map(|g| g.clone()).unwrap_or_default();
    results.sort_by(|a, b| {
        a.latency_ms
            .partial_cmp(&b.latency_ms)
            .unwrap_or(std::cmp::Ordering::Equal)
            .then_with(|| a.ip.cmp(&b.ip))
    });
    results
}

#[derive(Debug, Clone)]
pub struct WifiFlashParams {
    pub ip: String,
    pub port: u16,
    pub image_path: PathBuf,
    pub diff_from: Option<PathBuf>,
    pub chunk_kb: u32,
    pub preview_plan: Option<String>,
    pub dry_run: bool,
    pub reset_progress: bool,
    pub expected_sha256: String,
    pub auto_reset_fuse: bool,
}

pub struct WifiFlashTransport {
    pub work_root: PathBuf,
}

impl WifiFlashTransport {
    pub fn new(work_root: PathBuf) -> Self {
        Self { work_root }
    }

    fn cache_dir(&self) -> PathBuf {
        default_cache_dir(&self.work_root)
    }

    fn progress_path(&self, image_sha: &str) -> PathBuf {
        self.cache_dir()
            .join("progress")
            .join(format!("wifi_{FLASH_PARTITION}_{}.json", &image_sha[..16.min(image_sha.len())]))
    }

    pub fn probe(&self, ip: &str, port: u16) -> DeviceProbeResult {
        let mut res = DeviceProbeResult {
            transport: "wifi".into(),
            connected: false,
            identity: "zve10_agent".into(),
            address: format!("{}:{port}", ip.trim()),
            ..Default::default()
        };
        let mut client = match WifiAgentClient::connect(ip, port, Duration::from_secs(6)) {
            Ok(c) => c,
            Err(e) => {
                res.error = Some(e);
                res.notes
                    .push("请确认相机已运行 Wi-Fi Agent（可用 USB Jiritsu 一键部署）".into());
                return res;
            }
        };
        if !client.ping().unwrap_or(false) {
            res.error = Some("相机未响应 PING".into());
            return res;
        }
        res.connected = true;

        match client.size(ALLOWED_WIFI_DEVICE) {
            Ok(sz) => {
                res.partitions.insert(
                    FLASH_PARTITION.into(),
                    PartitionInfo {
                        start_bytes: None,
                        start_lba: None,
                        size_bytes: sz,
                        dev: None,
                    },
                );
                if sz == EXPECTED_A15_SIZE {
                    res.notes
                        .push(format!("{ALLOWED_WIFI_DEVICE} 尺寸正常（{sz} B）"));
                } else {
                    res.notes.push(format!(
                        "{ALLOWED_WIFI_DEVICE} 尺寸异常: {sz} B（期望 {EXPECTED_A15_SIZE} B）"
                    ));
                }
            }
            Err(e) => res.notes.push(format!("读取 {ALLOWED_WIFI_DEVICE} 失败: {e}")),
        }

        if let Ok(head) = client.get_chunk(ALLOWED_WIFI_DEVICE, 0, 4096) {
            let sb = parse_ext2_superblock(&head);
            if sb.valid_ext2 {
                res.notes.push(format!(
                    "ext2 超级块有效：{} 块 × {} B",
                    sb.blocks_count, sb.block_size
                ));
            } else {
                res.notes
                    .push(format!("ext2 超级块无效（magic=0x{:04X}）", sb.magic));
            }
            res.superblock = Some(sb);
        }

        if let Ok(wbi_head) = client.get_chunk(WIFI_WBI_DEVICE, 0, WBI_HEADER_SIZE) {
            let magic = String::from_utf8_lossy(&wbi_head[..4.min(wbi_head.len())]).to_string();
            let head_hex: String = wbi_head
                .iter()
                .take(32)
                .map(|b| format!("{b:02x}"))
                .collect();
            let nonzero = wbi_head.iter().filter(|&&b| b != 0).count();
            let present = wbi_head.len() == WBI_HEADER_SIZE && magic == "WBI1";
            res.notes.push(if present {
                format!("WBI1 存在（magic={magic:?}，非零 {nonzero}/512 B）")
            } else {
                format!("未识别到有效 WBI1 头（非零 {nonzero}/512 B）")
            });
            res.wbi = Some(WbiStatus {
                present,
                magic_ascii: magic,
                head_hex,
                nonzero_bytes: nonzero,
                matches_factory: None,
            });
        }

        if let Ok(fail_v2) = client.run(&format!("cat {WIFI_FAIL_V2_PATH} 2>/dev/null")) {
            let v = fail_v2.trim().to_string();
            let shown = if v.is_empty() { "0".into() } else { v };
            res.notes.push(format!("ASTRA fail_v2 = {shown}"));
            res.fail_v2 = Some(shown);
        }

        if let Ok(ver) = client.run(&format!("cat {WIFI_VERSION_PATH} 2>/dev/null")) {
            let v = ver.trim();
            if !v.is_empty() {
                res.camera_fw_version = Some(v.to_string());
                res.notes.push(format!("相机官方固件: {v}"));
            }
        }
        if let Ok(astra_ver) = client.run("cat /log/astra/version.txt 2>/dev/null") {
            if let Some(stamp) = parse_camera_astra_version_txt(&astra_ver) {
                res.notes.push(format!("相机当前 Astra: {}", stamp.display_short()));
                res.camera_astra_stamp = Some(stamp);
            }
        }
        res
    }

    pub fn reset_astra_fuse(&self, ip: &str, port: u16, sink: &ProgressSink) -> Result<Vec<String>, String> {
        let mut client = WifiAgentClient::connect(ip, port, Duration::from_secs(15))?;
        sink.update_phase("reset_fuse", "正在清零 ASTRA fail_v2 熔断计数...");
        sink.log(format!("[*] 执行: {RESET_FUSE_COMMAND}"));
        checked_reset(&mut client)?;
        let cleaned = "0";
        sink.log(format!("[+] fail_v2 -> {cleaned}"));
        Ok(vec![
            format!("通道: Wi-Fi ({ip}:{port})"),
            format!("当前 fail_v2: {cleaned}"),
        ])
    }

    pub fn flash_image(&self, params: &WifiFlashParams, sink: &ProgressSink) -> Result<Vec<String>, String> {
        let chunk_bytes = (params.chunk_kb as u64) * 1024;
        if chunk_bytes == 0 || chunk_bytes % SPARSE_BLK != 0 || chunk_bytes as usize > MAX_REMOTE_READ {
            return Err(format!("chunk_kb 非法: {} KiB", params.chunk_kb));
        }
        assert_wifi_target_device(ALLOWED_WIFI_DEVICE).map_err(|e| e.to_string())?;

        sink.check_cancel()?;
        sink.update_phase("prepare", "正在复核镜像体检与 SHA-256...");
        let audit = require_image(&params.image_path, &self.cache_dir(), &params.expected_sha256)
            .map_err(|e| e.to_string())?;
        let bin_path = audit.resolved_bin_path;
        let size = audit.size_bytes;
        assert_valid_image_size(size, chunk_bytes).map_err(|e| e.to_string())?;

        let mut base_digest = None;
        let (offsets, mode_label) = if let Some(base_path) = &params.diff_from {
            let base_audit = require_image(base_path, &self.cache_dir(), "")
                .map_err(|e| format!("差量基准镜像校验失败: {e}"))?;
            base_digest = Some(base_audit.sha256.clone());
            let idxs = changed_chunk_indices(&bin_path, &base_audit.resolved_bin_path, chunk_bytes as usize)
                .map_err(|e| format!("差量计算失败: {e}"))?;
            let offs: Vec<u64> = idxs.into_iter().map(|i| (i as u64) * chunk_bytes).collect();
            (offs, "差量 (diff)")
        } else {
            let count = (size / chunk_bytes) as usize;
            let offs: Vec<u64> = (0..count).map(|i| (i as u64) * chunk_bytes).collect();
            (offs, "全量 (full)")
        };

        let total_units = offsets.len();
        let _diff_bytes = (total_units as u64) * chunk_bytes;
        let progress_path = self.progress_path(&audit.sha256);

        let mut completed: BTreeSet<u64> = if params.reset_progress {
            BTreeSet::new()
        } else {
            load_resume_offsets(
                &progress_path,
                "wifi_wr",
                FLASH_PARTITION,
                &audit.sha256,
                size,
                None,
                Some(chunk_bytes),
            )
        };
        let planned_set: BTreeSet<u64> = offsets.iter().copied().collect();
        completed.retain(|off| planned_set.contains(off));
        let pending: Vec<u64> = offsets
            .iter()
            .copied()
            .filter(|off| !completed.contains(off))
            .collect();
        let pending_bytes = (pending.len() as u64) * chunk_bytes;
        let est_sec = estimate_write_seconds("wifi", pending_bytes, pending.len());

        super::check_plan(sink, params.dry_run, params.preview_plan.as_deref(), (
            "wifi", &params.ip, params.port, params.auto_reset_fuse, &offsets, &pending, &audit.sha256, base_digest,
            &params.image_path, &params.diff_from, chunk_bytes, params.reset_progress,
        ))?;
        if params.dry_run {
            let vis: Vec<BlockState> = offsets
                .iter()
                .map(|off| {
                    if completed.contains(off) {
                        BlockState::Skip
                    } else {
                        BlockState::Pending
                    }
                })
                .collect();
            sink.update_progress(
                "dry_run",
                "Wi-Fi 离线预演完成（零写入、未改动断点）",
                total_units - pending.len(),
                total_units.max(1),
                0,
                pending_bytes,
                0.0,
                est_sec,
                Some(vis),
            );
            sink.log(format!(
                "[预演] Wi-Fi {mode_label}：总计划 {total_units} 块，待写 {} 块（{}），预计耗时 {}",
                pending.len(),
                human_size(pending_bytes),
                format_duration(est_sec)
            ));
            return Ok(vec![
                format!("模式: Wi-Fi {mode_label} 离线预演（零写入）"),
                format!("目标镜像 SHA-256: {}", audit.sha256),
                format!(
                    "计划分块: {} 块（{} KiB/块），待写 {} 块，可续传跳过 {} 块",
                    total_units,
                    params.chunk_kb,
                    pending.len(),
                    total_units - pending.len()
                ),
                format!("预计传输量: {}，参考耗时: {}", human_size(pending_bytes), format_duration(est_sec)),
            ]);
        }

        if offsets.is_empty() {
            return Err(safety::SafetyViolationError("目标镜像与基准镜像完全一致，无需刷写".into()).to_string());
        }
        sink.check_cancel()?;

        let image = frozen_image(&bin_path, size, &audit.sha256)?;
        let mut client = WifiAgentClient::connect(&params.ip, params.port, Duration::from_secs(25))?;
        if !client.ping()? {
            return Err("相机 Wi-Fi Agent 未响应 PING".into());
        }
        let remote_size = client.size(ALLOWED_WIFI_DEVICE)?;
        if remote_size != size {
            return Err(safety::SafetyViolationError(format!(
                "{ALLOWED_WIFI_DEVICE} 尺寸 {remote_size} B 与镜像 {size} B 不一致，拒绝写入"
            ))
            .to_string());
        }

        let pending_ranges: Vec<(u64, u64)> = pending.iter().map(|&o| (o, chunk_bytes)).collect();
        verify_skipped_ranges(
            &image,
            size,
            &pending_ranges,
            |pos, n| client.get_chunk(ALLOWED_WIFI_DEVICE, pos, n),
            sink,
        )?;

        if params.auto_reset_fuse && !pending.is_empty() {
            checked_reset(&mut client)?;
            sink.log("[*] 写前已清零并回读 fail_v2 熔断计数");
        }

        let mut states: Vec<BlockState> = offsets
            .iter()
            .map(|off| {
                if completed.contains(off) {
                    BlockState::Verified
                } else {
                    BlockState::Pending
                }
            })
            .collect();

        sink.log(format!(
            "[*] 开始 Wi-Fi {mode_label} 刷写 → {ALLOWED_WIFI_DEVICE}，共 {total_units} 块（待写 {} 块 / {}）",
            pending.len(),
            human_size(pending_bytes)
        ));

        let started = Instant::now();
        let mut written_bytes = 0u64;
        let mut written_offsets: Vec<(usize, u64)> = Vec::new();
        let mut done_units = total_units - pending.len();

        for (idx, &offset) in offsets.iter().enumerate() {
            if completed.contains(&offset) {
                continue;
            }
            if sink.is_cancelled() {
                if written_bytes > 0 {
                    sink.log("[!] 收到中止请求，正在执行 SYNC 刷盘已写入数据，请勿断电...");
                    client.sync().map_err(|e| format!("中止时同步失败，请勿断电: {e}"))?;
                }
                return Err("CANCELLED: Wi-Fi 刷写已中止（已写入块保留在设备上，不会自动回滚）".into());
            }

            states[idx] = BlockState::Active;
            let data = &image[offset as usize..(offset + chunk_bytes) as usize];
            client.wr_chunk(ALLOWED_WIFI_DEVICE, offset, data)?;

            written_bytes += chunk_bytes;
            done_units += 1;
            states[idx] = BlockState::Written;
            completed.insert(offset);
            written_offsets.push((idx, offset));

            let cp = ProgressCheckpoint {
                engine: "wifi_wr".into(),
                partition: FLASH_PARTITION.into(),
                image: params.image_path.to_string_lossy().to_string(),
                image_sha256: audit.sha256.clone(),
                size_bytes: size,
                plan_id: String::new(),
                device: ALLOWED_WIFI_DEVICE.into(),
                chunk_bytes,
                completed_offsets: completed.iter().copied().collect(),
                updated_at: SystemTime::now()
                    .duration_since(UNIX_EPOCH)
                    .map(|d| d.as_secs())
                    .unwrap_or(0),
            };
            if let Err(e) = atomic_write_json(&progress_path, &cp) {
                sink.log(format!("[!] 断点保存失败，后续可能无法续传: {e}"));
            }

            let elapsed = started.elapsed().as_secs_f64().max(0.001);
            let speed = (written_bytes as f64 / (1024.0 * 1024.0)) / elapsed;
            let eta = if speed > 0.0 {
                (pending_bytes.saturating_sub(written_bytes) as f64 / (1024.0 * 1024.0)) / speed
            } else {
                0.0
            };
            sink.update_progress(
                "flash",
                format!(
                    "已写入 {} / {}（{:.2} MB/s）",
                    human_size(written_bytes),
                    human_size(pending_bytes),
                    speed
                ),
                done_units,
                total_units,
                written_bytes,
                pending_bytes,
                speed,
                eta,
                Some(states.clone()),
            );
        }

        sink.update_phase("sync", "正在执行 SYNC 刷盘...");
        client.sync()?;
        sink.log("[+] SYNC 完成");

        let mut verified_count = 0usize;
        {
            sink.log(format!("[*] 开始写后逐块回读校验（{} 块）...", written_offsets.len()));
            for (v_idx, &(slot, offset)) in written_offsets.iter().enumerate() {
                sink.check_cancel()?;
                let expected = &image[offset as usize..(offset + chunk_bytes) as usize];
                let actual = client.get_chunk(ALLOWED_WIFI_DEVICE, offset, chunk_bytes as usize)?;
                if actual != expected {
                    states[slot] = BlockState::Error;
                    let _ = fs::remove_file(&progress_path);
                    sink.update_progress(
                        "error",
                        format!("写后校验失败 @ 0x{offset:08X}"),
                        v_idx,
                        written_offsets.len(),
                        0,
                        0,
                        0.0,
                        0.0,
                        Some(states),
                    );
                    return Err(format!(
                        "Wi-Fi 写后回读校验失败 @ 0x{offset:08X}！已清除断点文件，切勿断电，请重新刷写或恢复原厂备份"
                    ));
                }
                states[slot] = BlockState::Verified;
                verified_count += 1;
                sink.update_progress(
                    "verify",
                    format!("写后回读校验 {verified_count} / {} 块", written_offsets.len()),
                    verified_count,
                    written_offsets.len(),
                    (verified_count as u64) * chunk_bytes,
                    written_bytes,
                    0.0,
                    0.0,
                    Some(states.clone()),
                );
            }
            let _ = fs::remove_file(&progress_path);
            sink.log("[+] 全部写入块回读校验一致，断点文件已清理");
        }

        let elapsed = started.elapsed().as_secs_f64();
        let avg_speed = if elapsed > 0.0 {
            (written_bytes as f64 / (1024.0 * 1024.0)) / elapsed
        } else {
            0.0
        };
        Ok(vec![
            format!("通道: Wi-Fi ({}:{}) · {mode_label}", params.ip, params.port),
            format!("目标分区: {ALLOWED_WIFI_DEVICE} ({})", human_size(size)),
            format!("镜像 SHA-256: {}", audit.sha256),
            format!(
                "本次写入: {} 块（{}），平均速度 {:.2} MB/s，总耗时 {}",
                written_offsets.len(),
                human_size(written_bytes),
                avg_speed,
                format_duration(elapsed)
            ),
            format!("写后回读校验: 通过（{verified_count} 块逐字节一致）"),
            "重要提醒: 刷机已完成！请务必通过 Fastboot 清除 WBI1（nflasha5）分区头前 512 字节（避免旧暖启动快照与新固件冲突），清除后再重启相机；可前往「备份与救砖 → 清除 WBI1 前 512 字节」操作。".into(),
        ])
    }

    pub fn backup_partitions(
        &self,
        ip: &str,
        port: u16,
        output_base: &Path,
        include_wbi: bool,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let target_dir = resolve_backup_target_dir(output_base)
            .map_err(|e| format!("创建备份目录失败: {e}"))?;
        let mut client = WifiAgentClient::connect(ip, port, Duration::from_secs(30))?;
        if !client.ping()? {
            return Err("相机 Wi-Fi Agent 未响应 PING".into());
        }

        let mut parts = vec![("nflasha15", "/dev/nflasha15")];
        if include_wbi {
            parts.push(("nflasha5", "/dev/nflasha5"));
        }

        let mut meta = serde_json::Map::new();
        let mut summary = vec![format!("备份目录: {}", target_dir.display())];

        for (name, dev_path) in parts {
            sink.check_cancel()?;
            let total = client.size(dev_path)?;
            sink.log(format!("[*] 开始备份 {name} ({}) ...", human_size(total)));
            let out_path = target_dir.join(format!("{name}.bin"));
            let tmp_path = target_dir.join(format!("{name}.bin.part"));
            let mut file = File::create(&tmp_path).map_err(|e| format!("创建备份文件失败: {e}"))?;
            let mut hasher = sha2::Sha256::new();
            let mut pos = 0u64;
            let chunk = 512 * 1024usize;
            while pos < total {
                sink.check_cancel()?;
                let want = (chunk as u64).min(total - pos) as usize;
                let data = client.get_chunk(dev_path, pos, want)?;
                file.write_all(&data).map_err(|e| format!("写入备份失败: {e}"))?;
                use sha2::Digest;
                hasher.update(&data);
                pos += data.len() as u64;
                sink.update_progress(
                    "backup",
                    format!("备份 {name}: {} / {}", human_size(pos), human_size(total)),
                    pos as usize,
                    total as usize,
                    pos,
                    total,
                    0.0,
                    0.0,
                    None,
                );
            }
            file.flush().map_err(|e| format!("刷新备份失败: {e}"))?;
            drop(file);
            if out_path.exists() {
                let _ = fs::remove_file(&out_path);
            }
            fs::rename(&tmp_path, &out_path).map_err(|e| format!("保存备份失败: {e}"))?;
            use sha2::Digest;
            let digest = hasher
                .finalize()
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect::<String>();
            sink.log(format!("[+] {name} 备份完成: sha256={digest}"));
            summary.push(format!("{name}.bin ({}) SHA-256: {digest}", human_size(total)));
            meta.insert(
                name.into(),
                serde_json::json!({
                    "file": format!("{name}.bin"),
                    "size_bytes": total,
                    "sha256": digest,
                }),
            );
        }

        atomic_write_json(
            &target_dir.join("backup_metadata.json"),
            &serde_json::json!({
                "transport": "wifi",
                "address": format!("{ip}:{port}"),
                "partitions": meta,
            }),
        ).map_err(|e| format!("备份已落盘，但保存校验清单失败: {e}"))?;
        Ok(summary)
    }

    /// Wi-Fi 全分区备份：枚举相机 `/dev/nflasha*` 全部独立分区并逐一拉回落盘与计算 SHA-256。
    pub fn backup_all_partitions(
        &self,
        ip: &str,
        port: u16,
        output_base: &Path,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let ts = super::Local::now().format("%Y%m%d_%H%M%S");
        let target_dir = output_base.join(format!("full_backup_wifi_{ts}"));
        fs::create_dir_all(&target_dir)
            .map_err(|e| format!("创建全分区备份目录 {} 失败: {e}", target_dir.display()))?;

        let mut client = WifiAgentClient::connect(ip, port, Duration::from_secs(30))?;
        if !client.ping()? {
            return Err("相机 Wi-Fi Agent 未响应 PING".into());
        }

        let listing = client.run("ls -1 /dev/nflasha* 2>/dev/null")?;
        let mut devs: Vec<String> = listing
            .lines()
            .map(str::trim)
            .filter(|s| s.strip_prefix("/dev/").is_some_and(super::partition_filename_ok))
            .map(ToString::to_string)
            .collect();
        devs.sort_by(|a, b| {
            let key = |s: &str| -> (u8, u32, String) {
                let name = s.trim_start_matches("/dev/");
                if let Some(rest) = name.strip_prefix("nflasha") {
                    if let Ok(n) = rest.parse::<u32>() {
                        return (0, n, name.to_string());
                    }
                    return (1, 0, name.to_string());
                }
                (2, 0, name.to_string())
            };
            key(a).cmp(&key(b))
        });

        let mut sized_parts: Vec<(String, String, u64)> = Vec::new();
        for dev in devs {
            if let Ok(sz) = client.size(&dev) {
                if sz > 0 {
                    let name = dev.trim_start_matches("/dev/").to_string();
                    sized_parts.push((name, dev, sz));
                }
            }
        }
        if sized_parts.is_empty() {
            return Err("未在相机上发现可读取的 /dev/nflasha* 分区".into());
        }

        let total_all_bytes: u64 = sized_parts.iter().map(|(_, _, s)| *s).sum();
        let total_parts = sized_parts.len();
        sink.log(format!(
            "[*] Wi-Fi 全分区备份共 {total_parts} 个分区（总计 {}）-> {}",
            human_size(total_all_bytes),
            target_dir.display()
        ));

        let mut summary = vec![
            format!("全分区备份目录: {}", target_dir.display()),
            format!("通道: Wi-Fi ({ip}:{port}) · 共 {total_parts} 个分区（{}）", human_size(total_all_bytes)),
        ];
        let mut meta = serde_json::Map::new();
        let mut sums_lines = Vec::new();
        let mut done_all_bytes = 0u64;

        for (idx, (name, dev_path, total)) in sized_parts.into_iter().enumerate() {
            sink.check_cancel()?;
            sink.log(format!(
                "[*] [{}/{}] Wi-Fi 备份 {name} ({}) ...",
                idx + 1,
                total_parts,
                human_size(total)
            ));
            let out_path = target_dir.join(format!("{name}.bin"));
            let tmp_path = target_dir.join(format!("{name}.bin.part"));
            let mut file = File::create(&tmp_path).map_err(|e| format!("创建 {name}.bin 失败: {e}"))?;
            let mut hasher = sha2::Sha256::new();
            let mut pos = 0u64;
            let chunk = 512 * 1024usize;
            while pos < total {
                sink.check_cancel()?;
                let want = (chunk as u64).min(total - pos) as usize;
                let data = client.get_chunk(&dev_path, pos, want)?;
                file.write_all(&data).map_err(|e| format!("写入 {name}.bin 失败: {e}"))?;
                use sha2::Digest;
                hasher.update(&data);
                pos += data.len() as u64;
                sink.update_progress(
                    "backup_all",
                    format!(
                        "[{}/{}] 备份 {name}: {} / {}",
                        idx + 1,
                        total_parts,
                        human_size(pos),
                        human_size(total)
                    ),
                    idx,
                    total_parts,
                    done_all_bytes + pos,
                    total_all_bytes,
                    0.0,
                    0.0,
                    None,
                );
            }
            file.flush().map_err(|e| format!("刷新 {name}.bin 失败: {e}"))?;
            drop(file);
            if out_path.exists() {
                let _ = fs::remove_file(&out_path);
            }
            fs::rename(&tmp_path, &out_path).map_err(|e| format!("保存 {name}.bin 失败: {e}"))?;
            done_all_bytes += total;
            use sha2::Digest;
            let digest = hasher
                .finalize()
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect::<String>();
            sink.log(format!("[+] {name}.bin 完成 ({}) sha256={digest}", human_size(total)));
            summary.push(format!("{name}.bin ({}) SHA-256: {digest}", human_size(total)));
            sums_lines.push(format!("{digest}  {name}.bin"));
            meta.insert(
                name.clone(),
                serde_json::json!({
                    "file": format!("{name}.bin"),
                    "size_bytes": total,
                    "sha256": digest,
                }),
            );
        }

        let _ = fs::write(
            target_dir.join("SHA256SUMS.txt"),
            sums_lines.join("\n") + "\n",
        );
        atomic_write_json(
            &target_dir.join("backup_metadata.json"),
            &serde_json::json!({
                "transport": "wifi",
                "address": format!("{ip}:{port}"),
                "full_backup": true,
                "total_partitions": total_parts,
                "total_bytes": total_all_bytes,
                "partitions": meta,
            }),
        ).map_err(|e| format!("备份已落盘，但保存校验清单失败: {e}"))?;
        sink.set_percent("done", "Wi-Fi 全分区备份全部完成", 100.0);
        Ok(summary)
    }

    pub fn pull_boot_logs(
        &self,
        ip: &str,
        port: u16,
        output_dir: &Path,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        fs::create_dir_all(output_dir).map_err(|e| format!("创建日志目录失败: {e}"))?;
        let mut client = WifiAgentClient::connect(ip, port, Duration::from_secs(15))?;
        let mut pulled = Vec::new();
        for &remote in BOOT_LOG_PATHS {
            sink.check_cancel()?;
            let Ok(sz) = client.size(remote) else {
                continue;
            };
            if sz == 0 || sz > MAX_REMOTE_READ as u64 {
                continue;
            }
            if let Ok(data) = client.get_chunk(remote, 0, sz as usize) {
                let safe_name = remote.trim_start_matches('/').replace('/', "_");
                let dest = output_dir.join(&safe_name);
                fs::write(&dest, &data).map_err(|e| format!("写入日志失败: {e}"))?;
                let sha = sha256_hex(&data);
                sink.log(format!("[+] 拉取 {remote} -> {} ({} B)", dest.display(), data.len()));
                pulled.push(format!("{safe_name} ({} B, sha256={}…)", data.len(), &sha[..12]));
            }
        }
        if pulled.is_empty() {
            pulled.push("未在常见路径发现开机日志".into());
        }
        Ok(pulled)
    }

    pub fn reboot_camera(&self, ip: &str, port: u16, sink: &ProgressSink) -> Result<Vec<String>, String> {
        let mut client = WifiAgentClient::connect(ip, port, Duration::from_secs(10))?;
        sink.update_phase("reboot", "正在发送 SYNC 并请求相机重启...");
        let _ = client.sync();
        let _ = client.run("sync; reboot -f >/dev/null 2>&1 &");
        sink.log("[+] 重启指令已发送");
        Ok(vec![format!("已向 {ip}:{port} 发送同步并重启指令")])
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::models::JobSnapshot;
    use std::net::TcpListener;
    use std::sync::atomic::AtomicBool;
    #[test]
    fn reset_requires_ack_sync_and_zero_readback() {
        for (ack, sync, value, ok) in [
            ("ASTRA_RESET_OK", "OK", "0", true),
            ("", "OK", "0", false),
            ("ASTRA_RESET_OK", "ERR", "0", false),
            ("ASTRA_RESET_OK", "OK", "1", false),
        ] {
            let listener = TcpListener::bind("127.0.0.1:0").unwrap();
            let port = listener.local_addr().unwrap().port();
            let server = std::thread::spawn(move || {
                let (mut socket, _) = listener.accept().unwrap();
                let mut reader = BufReader::new(socket.try_clone().unwrap());
                for reply in [ack, value] {
                    let mut line = String::new();
                    if reader.read_line(&mut line).unwrap() == 0 { break; }
                    if line.trim() == "SYNC" {
                        writeln!(socket, "{sync}").unwrap();
                        line.clear();
                        if reader.read_line(&mut line).unwrap() == 0 { break; }
                    }
                    let len: usize = line.trim().strip_prefix("RUN ").unwrap().parse().unwrap();
                    let mut buf = vec![0; len];
                    reader.read_exact(&mut buf).unwrap();
                    write!(socket, "OUT {}\n{}", reply.len(), reply).unwrap();
                }
            });
            let mut client = WifiAgentClient::connect("127.0.0.1", port, Duration::from_secs(2)).unwrap();
            assert_eq!(checked_reset(&mut client).is_ok(), ok);
            drop(client);
            server.join().unwrap();
        }
    }


    fn spawn_mock_agent() -> (u16, Arc<Mutex<Vec<u8>>>) {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let mem = Arc::new(Mutex::new(vec![0u8; 4096]));
        let mem_clone = Arc::clone(&mem);
        std::thread::spawn(move || {
            for stream in listener.incoming().flatten() {
                let mut reader = BufReader::new(stream.try_clone().unwrap());
                let mut writer = stream;
                let mem_ref = Arc::clone(&mem_clone);
                loop {
                    let mut line = String::new();
                    if reader.read_line(&mut line).unwrap_or(0) == 0 {
                        break;
                    }
                    let cmd = line.trim();
                    if cmd == "PING" {
                        let _ = writer.write_all(b"PONG\n");
                    } else if cmd == "SYNC" {
                        let _ = writer.write_all(b"OK\n");
                    } else if let Some(path) = cmd.strip_prefix("SIZE ") {
                        if path == "/dev/nflasha15" {
                            let len = mem_ref.lock().unwrap().len();
                            let _ = writer.write_all(format!("SIZE {len}\n").as_bytes());
                        } else {
                            let _ = writer.write_all(b"ERR ENOENT\n");
                        }
                    } else if let Some(rest) = cmd.strip_prefix("WR ") {
                        let parts: Vec<&str> = rest.split_whitespace().collect();
                        let off: usize = parts[0].parse().unwrap();
                        let len: usize = parts[1].parse().unwrap();
                        let mut path_buf = Vec::new();
                        let _ = reader.read_until(0, &mut path_buf);
                        let mut payload = vec![0u8; len];
                        let _ = reader.read_exact(&mut payload);
                        let mut g = mem_ref.lock().unwrap();
                        g[off..off + len].copy_from_slice(&payload);
                        let _ = writer.write_all(b"OK\n");
                    } else if let Some(rest) = cmd.strip_prefix("GET ") {
                        let parts: Vec<&str> = rest.split_whitespace().collect();
                        let off: usize = parts[0].parse().unwrap();
                        let len: usize = parts[1].parse().unwrap();
                        let g = mem_ref.lock().unwrap();
                        let slice = &g[off..off + len];
                        let _ = writer.write_all(format!("DATA {}\n", slice.len()).as_bytes());
                        let _ = writer.write_all(slice);
                    } else {
                        let _ = writer.write_all(b"ERR UNKNOWN\n");
                    }
                }
            }
        });
        (port, mem)
    }

    #[test]
    fn wifi_client_roundtrip_and_safety_guard() {
        let (port, _mem) = spawn_mock_agent();
        let mut client = WifiAgentClient::connect("127.0.0.1", port, Duration::from_secs(2)).unwrap();
        assert!(client.ping().unwrap());
        assert_eq!(client.size("/dev/nflasha15").unwrap(), 4096);
        assert!(client.wr_chunk("/dev/nflasha5", 0, &[1, 2, 3, 4]).is_err());
        assert!(client.get_chunk("/setting/BACKUP.BIN", 0, 16).is_err());

        client.wr_chunk("/dev/nflasha15", 0, b"ASTRA_OK").unwrap();
        client.sync().unwrap();
        let back = client.get_chunk("/dev/nflasha15", 0, 8).unwrap();
        assert_eq!(&back, b"ASTRA_OK");
        drop(client);

        let found = scan_wifi_agents(Some("127.0.0.1/32"), port, 500);
        assert!(found.iter().any(|c| c.ip == "127.0.0.1" && c.port == port));
        let _sink = ProgressSink::new(
            Arc::new(Mutex::new(JobSnapshot::default())),
            Arc::new(AtomicBool::new(false)),
        );
    }
}
