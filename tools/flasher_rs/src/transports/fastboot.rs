//! 有线 Fastboot (`18D1:4EE0`)、Pico UART 注入 (`zve10_uart_od 15`) 与 FAT12/16 日志提取。
//!
//! 100% 纯 Rust 实现：
//! - USB 通信使用 `nusb`（Windows 原生 WinUSB，无需外部 `libusb-1.0.dll`）
//! - 串口注入使用 `serialport`（Windows 原生 Win32 COM API）
//! - 内嵌 `stage1.bin` / `stage2-flash.bin` 并严格校验运行态 ABI 指纹

use crate::ext2::parse_ext2_superblock;
use crate::image_audit::{
    changed_chunk_indices, default_cache_dir, estimate_write_seconds, merge_chunk_ranges,
    require_image, SPARSE_SLICE_BYTES,
};
use crate::models::{
    format_duration, human_size, BlockState, DeviceProbeResult, PartitionInfo, SerialPortEntry,
    WbiStatus,
};
use crate::payloads::{
    sha256_hex, verify_embedded_payloads, STAGE1_BIN, STAGE1_IMMUTABLE_SIZE, STAGE2_FLASH_BIN,
    STAGE2_IDENTITY,
};
use crate::safety::{
    assert_partition_writable, assert_valid_image_size, is_factory_a15_sha256,
    SafetyViolationError, EXPECTED_A15_SIZE, FLASH_PARTITION, FORBIDDEN_SECTOR_WBI,
    PARTITION_A15_START_LBA, SECTOR_SIZE, SPARSE_BLK, WBI_HEADER_SIZE, WBI_PARTITION,
};
use crate::transports::{
    atomic_write_json, block_on_timeout, load_resume_offsets, frozen_image,
    resolve_backup_target_dir, verify_file_sha256, verify_skipped_ranges, ProgressCheckpoint,
    ProgressSink,
};
#[cfg(not(target_os = "android"))]
use nusb::transfer::RequestBuffer;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

pub const FASTBOOT_VID: u16 = 0x18D1;
pub const FASTBOOT_PID: u16 = 0x4EE0;
pub const STAGE1_LOAD_ADDR: u32 = 0xFE02_0000;
pub const STAGE2_LOAD_ADDR: u32 = 0xFE30_0000;

const FASTBOOT_CMD_TIMEOUT: Duration = Duration::from_secs(15);
const FASTBOOT_FLASH_TIMEOUT: Duration = Duration::from_secs(30);
const FASTBOOT_XFER_TIMEOUT: Duration = Duration::from_secs(15);

pub const SPARSE_MAGIC: u32 = 0xED26_FF3A;
pub const SPARSE_HDR_SIZE: u16 = 28;
pub const SPARSE_CHUNK_HDR_SIZE: u16 = 12;
pub const CHUNK_RAW: u16 = 0xCAC1;
pub const CHUNK_SKIP: u16 = 0xCAC3;
pub const DL_MAX: usize = 0x10_0000;
pub const FETCH_BATCH_BYTES: usize = 4 * 1024 * 1024;

// Pico 串口协议常量（zve10_uart_od 15）
pub const PICO_VID: u16 = 0x2E8A;
const PICO_DEFAULT_VERSION: &str = "zve10_uart_od 15";
const PICO_PROTOCOL_VERSION: u32 = 0x8CB1_02DC;
const PICO_ENTRY_ADDR: u32 = 0xFE02_0001;
const PICO_RECORD_CHUNK: usize = 4084;
const PICO_RECORD_GAP_MS: u64 = 2;
const PICO_GROUP_GAP_MS: u64 = 50;
const PICO_MAX_REPLY_BYTES: usize = 4100;
const PICO_CMD_VERSION: u8 = 1;
const PICO_CMD_RESET: u8 = 2;
const PICO_CMD_DRIVE: u8 = 3;
const PICO_CMD_RECORD: u8 = 4;
const PICO_CMD_STATUS: u8 = 9;

// ---------------------------------------------------------------------------
// 硬件枚举（仅硬件模式调用）
// ---------------------------------------------------------------------------

#[cfg(not(target_os = "android"))]
pub fn list_serial_ports() -> Vec<SerialPortEntry> {
    let Ok(ports) = serialport::available_ports() else {
        return Vec::new();
    };
    ports
        .into_iter()
        .filter(|p| {
            // macOS 下优先只展示 /dev/cu.* 呼叫端设备，避免 /dev/tty.* 打开时因等待 DCD 阻塞
            #[cfg(target_os = "macos")]
            {
                !p.port_name.starts_with("/dev/tty.")
            }
            #[cfg(not(target_os = "macos"))]
            {
                let _ = p;
                true
            }
        })
        .map(|p| {
            let (desc, vid, pid) = match p.port_type {
                serialport::SerialPortType::UsbPort(info) => {
                    let prod = info.product.unwrap_or_default();
                    let mfg = info.manufacturer.unwrap_or_default();
                    let label = format!("{mfg} {prod}").trim().to_string();
                    (label, Some(info.vid), Some(info.pid))
                }
                serialport::SerialPortType::BluetoothPort => ("Bluetooth".into(), None, None),
                serialport::SerialPortType::PciPort => ("PCI".into(), None, None),
                serialport::SerialPortType::Unknown => (String::new(), None, None),
            };
            let is_pico = vid == Some(PICO_VID) || desc.to_ascii_lowercase().contains("pico");
            SerialPortEntry {
                port: p.port_name,
                description: desc,
                vid,
                pid,
                is_pico_candidate: is_pico,
            }
        })
        .collect()
}

#[cfg(not(target_os = "android"))]
pub fn probe_fastboot_usb_present() -> (bool, String) {
    let Ok(devs) = nusb::list_devices() else {
        return (false, "无法枚举 USB 设备".into());
    };
    for dev in devs {
        let vid = dev.vendor_id();
        let pid = dev.product_id();
        let prod = dev.product_string().unwrap_or_default();
        let is_fb = (vid == FASTBOOT_VID && pid == FASTBOOT_PID)
            || (matches!(vid, 0x0FCE | 0x18D1 | 0x0483)
                && prod.to_ascii_lowercase().contains("fastboot"));
        if is_fb {
            return (
                true,
                format!("{vid:04X}:{pid:04X} {}", if prod.is_empty() { "Fastboot" } else { prod }),
            );
        }
    }
    (false, "未连接".into())
}

// ---------------------------------------------------------------------------
// Android libsparse 1 MiB 分片构造器
// ---------------------------------------------------------------------------

pub fn build_sparse_slice(
    total_partition_bytes: u64,
    byte_offset: u64,
    data: &[u8],
) -> Result<Vec<u8>, String> {
    if total_partition_bytes == 0 || total_partition_bytes % SPARSE_BLK != 0 {
        return Err(format!("分区大小必须为 4 KiB 倍数: {total_partition_bytes}"));
    }
    if byte_offset % SPARSE_BLK != 0 {
        return Err(format!("写入偏移必须为 4 KiB 倍数: 0x{byte_offset:x}"));
    }
    if data.is_empty() || (data.len() as u64) % SPARSE_BLK != 0 {
        return Err(format!("写入数据必须非空且为 4 KiB 倍数: {}", data.len()));
    }
    if byte_offset + (data.len() as u64) > total_partition_bytes {
        return Err("sparse 分片写入越界".into());
    }

    let total_blks = (total_partition_bytes / SPARSE_BLK) as u32;
    let skip_blks = (byte_offset / SPARSE_BLK) as u32;
    let raw_blks = (data.len() as u64 / SPARSE_BLK) as u32;
    let total_chunks: u32 = if skip_blks > 0 { 2 } else { 1 };

    let mut blob = Vec::with_capacity(
        SPARSE_HDR_SIZE as usize + (total_chunks as usize) * (SPARSE_CHUNK_HDR_SIZE as usize) + data.len(),
    );
    blob.extend_from_slice(&SPARSE_MAGIC.to_le_bytes());
    blob.extend_from_slice(&1u16.to_le_bytes());
    blob.extend_from_slice(&0u16.to_le_bytes());
    blob.extend_from_slice(&SPARSE_HDR_SIZE.to_le_bytes());
    blob.extend_from_slice(&SPARSE_CHUNK_HDR_SIZE.to_le_bytes());
    blob.extend_from_slice(&(SPARSE_BLK as u32).to_le_bytes());
    blob.extend_from_slice(&total_blks.to_le_bytes());
    blob.extend_from_slice(&total_chunks.to_le_bytes());
    blob.extend_from_slice(&0u32.to_le_bytes());

    if skip_blks > 0 {
        blob.extend_from_slice(&CHUNK_SKIP.to_le_bytes());
        blob.extend_from_slice(&0u16.to_le_bytes());
        blob.extend_from_slice(&skip_blks.to_le_bytes());
        blob.extend_from_slice(&(SPARSE_CHUNK_HDR_SIZE as u32).to_le_bytes());
    }
    blob.extend_from_slice(&CHUNK_RAW.to_le_bytes());
    blob.extend_from_slice(&0u16.to_le_bytes());
    blob.extend_from_slice(&raw_blks.to_le_bytes());
    blob.extend_from_slice(&(SPARSE_CHUNK_HDR_SIZE as u32 + data.len() as u32).to_le_bytes());
    blob.extend_from_slice(data);

    if blob.len() > DL_MAX {
        return Err(format!("Sparse 分片超出 1 MiB 缓冲上限: {} > {DL_MAX}", blob.len()));
    }
    Ok(blob)
}

pub fn split_ranges_for_slices(ranges: &[(u64, u64)], max_slice: u64) -> Vec<(u64, u64)> {
    let mut slices = Vec::new();
    for &(start, len) in ranges {
        let mut pos = 0u64;
        while pos < len {
            let take = max_slice.min(len - pos);
            slices.push((start + pos, take));
            pos += take;
        }
    }
    slices
}

// ---------------------------------------------------------------------------
// Fastboot 客户端抽象 + 纯 Rust nusb 实现
// ---------------------------------------------------------------------------

pub trait FastbootLink {
    fn identity(&self) -> String;
    fn getvar(&mut self, name: &str) -> Result<String, String>;
    fn get_partitions(&mut self) -> Result<BTreeMap<String, PartitionInfo>, String>;
    fn download_and_flash(&mut self, partition: &str, blob: &[u8]) -> Result<(), String>;
    fn fetch_exact(&mut self, partition: &str, offset: u64, size: usize) -> Result<Vec<u8>, String>;
    fn reboot(&mut self) -> Result<(), String>;
}

pub struct NusbFastbootClient {
    #[cfg(not(target_os = "android"))]
    interface: nusb::Interface,
    ep_out: u8,
    ep_in: u8,
    identity: String,
    max_download_size: usize,
    cancel: Option<Arc<AtomicBool>>,
}

#[cfg(target_os = "android")]
impl NusbFastbootClient {
    pub fn connect(_: Duration, allow_writer: bool, cancel: Option<Arc<AtomicBool>>, target: Option<&str>) -> Result<Self,String> {
        verify_embedded_payloads()?;
        let mut client = Self {
            ep_in: 0, ep_out: 0, identity: target.ok_or("未绑定 USB 设备")?.into(),
            max_download_size: DL_MAX, cancel,
        };
        // 兼容已运行 stage2-flash 长会话与刚注入的 stage1（自动校验 ABI 指纹并接管升级至 stage2）
        let (tag, body, _) = client.command("getvar:version-bootloader")?;
        if tag == *b"OKAY" && body == STAGE2_IDENTITY.as_bytes() {
            client.verify_running_stage2(allow_writer)?;
        } else {
            client.handoff_stage2(allow_writer)?;
        }
        let limit = client.getvar("max-download-size")?;
        client.max_download_size = usize::from_str_radix(limit.trim().trim_start_matches("0x"), 16)
            .map_err(|_| "Fastboot 无法确认传输上限")?.min(DL_MAX);
        if client.max_download_size < 65536 { return Err("Fastboot 传输上限异常".into()); }
        Ok(client)
    }

    fn bulk_out_timeout(&self, data: &[u8], timeout: Duration) -> Result<(),String> {
        crate::otg::write(data, timeout, self.cancel.as_deref())
    }

    fn bulk_in_timeout(&self, len: usize, timeout: Duration) -> Result<Vec<u8>,String> {
        crate::otg::read(len, timeout, self.cancel.as_deref())
    }
}

impl NusbFastbootClient {
    #[cfg(not(target_os = "android"))]
    pub fn connect(
        timeout: Duration,
        allow_writer: bool,
        cancel: Option<Arc<AtomicBool>>,
        expected_device: Option<&str>,
    ) -> Result<Self, String> {
        verify_embedded_payloads()?;
        let deadline = Instant::now() + timeout;
        let dev_info = loop {
            if cancel
                .as_ref()
                .is_some_and(|c| c.load(std::sync::atomic::Ordering::SeqCst))
            {
                return Err("CANCELLED: 等待 Fastboot 设备已中止".into());
            }
            if let Some(info) = super::usb_target(true)? {
                if expected_device.is_some_and(|id| id != super::usb_identity(&info)) {
                    return Err("Fastboot 设备已变化，请重新确认".into());
                }
                break info;
            }
            if Instant::now() >= deadline {
                return Err("等待 Fastboot 设备 (18D1:4EE0) 超时，请确认已注入 stage1 且已绑定 WinUSB 驱动".into());
            }
            std::thread::sleep(Duration::from_millis(350));
        };

        let device = dev_info
            .open()
            .map_err(|e| format!("打开 Fastboot USB 设备失败（请用 Zadig 绑定 WinUSB 驱动）: {e}"))?;

        // 对齐 zv-e10-toolkit/fastboot/host/bootstrap.py：确保 USB Configuration 为 1，并动态校验 Bulk 端点
        let need_set_cfg = match device.active_configuration() {
            Ok(cfg) => cfg.configuration_value() != 1,
            Err(_) => true,
        };
        if need_set_cfg {
            let _ = device.set_configuration(1);
        }

        let mut ep_out = None;
        let mut ep_in = None;
        if let Ok(cfg) = device.active_configuration() {
            if let Some(intf) = cfg.interfaces().next() {
                if let Some(alt) = intf.alt_settings().next() {
                    for ep in alt.endpoints() {
                        if ep.transfer_type() == nusb::transfer::EndpointType::Bulk {
                            if ep.direction() == nusb::transfer::Direction::In && ep_in.is_none() {
                                ep_in = Some(ep.address());
                            } else if ep.direction() == nusb::transfer::Direction::Out
                                && ep_out.is_none()
                            {
                                ep_out = Some(ep.address());
                            }
                        }
                    }
                }
            }
        }
        let ep_out = ep_out.unwrap_or(0x01);
        let ep_in = ep_in.unwrap_or(0x81);

        let interface = device
            .detach_and_claim_interface(0)
            .map_err(|e| format!("占用 Fastboot 接口 0 失败: {e}"))?;

        let mut client = Self {
            interface,
            ep_out,
            ep_in,
            identity: STAGE2_IDENTITY.into(),
            max_download_size: DL_MAX,
            cancel,
        };

        // 检查是否已运行 stage2-flash 长会话，否则执行 stage1 ABI 指纹校验并 handoff
        let (tag, body, _) = client.command("getvar:version-bootloader")?;
        if tag == *b"OKAY" && body == STAGE2_IDENTITY.as_bytes() {
            client.verify_running_stage2(allow_writer)?;
        } else {
            client.handoff_stage2(allow_writer)?;
        }

        if let Ok(raw) = client.getvar("max-download-size") {
            if let Ok(val) = usize::from_str_radix(raw.trim().trim_start_matches("0x"), 16) {
                if val >= 65536 {
                    client.max_download_size = val;
                }
            }
        }
        Ok(client)
    }

    #[cfg(not(target_os = "android"))]
    fn bulk_out_timeout(&self, data: &[u8], timeout: Duration) -> Result<(), String> {
        let comp = block_on_timeout(
            self.interface.bulk_out(self.ep_out, data.to_vec()),
            timeout,
            self.cancel.as_deref(),
        )?;
        comp.status.map_err(|e| format!("Fastboot USB 写入失败: {e}"))?;
        if comp.data.actual_length() != data.len() {
            return Err(format!(
                "Fastboot USB 写入不完整: {} != {}",
                comp.data.actual_length(),
                data.len()
            ));
        }
        Ok(())
    }

    fn bulk_out(&self, data: &[u8]) -> Result<(), String> {
        self.bulk_out_timeout(data, FASTBOOT_XFER_TIMEOUT)
    }

    #[cfg(not(target_os = "android"))]
    fn bulk_in_timeout(&self, max_len: usize, timeout: Duration) -> Result<Vec<u8>, String> {
        let comp = block_on_timeout(
            self.interface
                .bulk_in(self.ep_in, RequestBuffer::new(max_len)),
            timeout,
            self.cancel.as_deref(),
        )?;
        comp.status.map_err(|e| format!("Fastboot USB 读取失败: {e}"))?;
        Ok(comp.data)
    }

    fn bulk_in(&self, max_len: usize) -> Result<Vec<u8>, String> {
        self.bulk_in_timeout(max_len, FASTBOOT_XFER_TIMEOUT)
    }

    fn read_reply_timeout(&self, timeout: Duration) -> Result<([u8; 4], Vec<u8>, Vec<String>), String> {
        let mut infos = Vec::new();
        for _ in 0..2048 {
            let raw = self.bulk_in_timeout(64, timeout)?;
            if raw.len() < 4 {
                return Err("Fastboot 响应帧过短".into());
            }
            let tag = [raw[0], raw[1], raw[2], raw[3]];
            let body = raw[4..].to_vec();
            if &tag == b"INFO" {
                infos.push(String::from_utf8_lossy(&body).to_string());
                continue;
            }
            if matches!(&tag, b"OKAY" | b"FAIL" | b"DATA") {
                return Ok((tag, body, infos));
            }
            return Err(format!("未知 Fastboot 响应标签: {:?}", String::from_utf8_lossy(&tag)));
        }
        Err("Fastboot INFO 响应数量超限".into())
    }

    fn read_reply(&self) -> Result<([u8; 4], Vec<u8>, Vec<String>), String> {
        self.read_reply_timeout(FASTBOOT_CMD_TIMEOUT)
    }

    fn command_timeout(&self, cmd: &str, timeout: Duration) -> Result<([u8; 4], Vec<u8>, Vec<String>), String> {
        self.bulk_out_timeout(cmd.as_bytes(), FASTBOOT_CMD_TIMEOUT)?;
        self.read_reply_timeout(timeout)
    }

    fn command(&self, cmd: &str) -> Result<([u8; 4], Vec<u8>, Vec<String>), String> {
        self.command_timeout(cmd, FASTBOOT_CMD_TIMEOUT)
    }

    fn require_timeout(&self, cmd: &str, timeout: Duration) -> Result<(Vec<u8>, Vec<String>), String> {
        let (tag, body, infos) = self.command_timeout(cmd, timeout)?;
        if &tag != b"OKAY" {
            return Err(format!(
                "{cmd} 失败: {} {}",
                String::from_utf8_lossy(&tag),
                String::from_utf8_lossy(&body)
            ));
        }
        Ok((body, infos))
    }

    fn require(&self, cmd: &str) -> Result<(Vec<u8>, Vec<String>), String> {
        self.require_timeout(cmd, FASTBOOT_CMD_TIMEOUT)
    }

    fn download(&self, blob: &[u8]) -> Result<(), String> {
        if blob.is_empty() || blob.len() > self.max_download_size {
            return Err(format!(
                "download 长度非法: {}（上限 {}）",
                blob.len(),
                self.max_download_size
            ));
        }
        let hex_len = format!("{:08x}", blob.len());
        let (tag, body, _) = self.command(&format!("download:{hex_len}"))?;
        if &tag != b"DATA" || body != hex_len.as_bytes() {
            return Err(format!(
                "download 被拒: {} {}",
                String::from_utf8_lossy(&tag),
                String::from_utf8_lossy(&body)
            ));
        }
        for chunk in blob.chunks(32 * 1024) {
            self.bulk_out(chunk)?;
        }
        let (tag, body, _) = self.read_reply()?;
        if &tag != b"OKAY" {
            return Err(format!(
                "download 结束阶段失败: {} {}",
                String::from_utf8_lossy(&tag),
                String::from_utf8_lossy(&body)
            ));
        }
        Ok(())
    }

    fn verify_running_stage2(&self, allow_writer: bool) -> Result<(), String> {
        let (ver, _) = self.require("getvar:version-bootloader")?;
        if ver != STAGE2_IDENTITY.as_bytes() {
            return Err(format!(
                "stage2 标识不匹配: 期望 {STAGE2_IDENTITY}，实际 {}",
                String::from_utf8_lossy(&ver)
            ));
        }
        let (ro, _) = self.require("getvar:read-only")?;
        let expect_ro = if allow_writer { b"no".as_slice() } else { b"yes".as_slice() };
        if ro != expect_ro {
            return Err(format!(
                "stage2 写能力标识不匹配: {}",
                String::from_utf8_lossy(&ro)
            ));
        }
        Ok(())
    }

    fn handoff_stage2(&self, allow_writer: bool) -> Result<(), String> {
        let (ver, _) = self.require("getvar:version")?;
        if ver != b"0.4" {
            return Err(format!(
                "stage1 协议版本异常: {}（期望 0.4，请使用最新 stage1.bin 重新注入）",
                String::from_utf8_lossy(&ver)
            ));
        }
        // oem peek 逐字核对运行中的 stage1 不可变代码段
        let expected = &STAGE1_BIN[..STAGE1_IMMUTABLE_SIZE];
        let mut actual = Vec::with_capacity(expected.len());
        let mut offset = 0usize;
        while offset < expected.len() {
            let count = 4096.min(expected.len() - offset);
            let addr = STAGE1_LOAD_ADDR + offset as u32;
            let (_, infos) = self.require(&format!("oem peek:{addr:08x}:{count:08x}"))?;
            let mut cur_addr = addr;
            for line in infos {
                let mut parts = line.splitn(2, ':');
                let Some(a_str) = parts.next() else {
                    return Err(format!("oem peek 输出异常: {line:?}"));
                };
                let Some(words_str) = parts.next() else {
                    return Err(format!("oem peek 输出异常: {line:?}"));
                };
                let line_addr = u32::from_str_radix(a_str.trim(), 16)
                    .map_err(|_| format!("oem peek 地址非法: {line:?}"))?;
                if line_addr != cur_addr {
                    return Err(format!("oem peek 地址错位: 0x{line_addr:08x} != 0x{cur_addr:08x}"));
                }
                for w in words_str.split_whitespace() {
                    let word = u32::from_str_radix(w, 16)
                        .map_err(|_| format!("oem peek 字节非法: {w:?}"))?;
                    actual.extend_from_slice(&word.to_le_bytes());
                    cur_addr = cur_addr.wrapping_add(4);
                }
            }
            if cur_addr != addr + count as u32 {
                return Err("stage1 运行态回读不完整".into());
            }
            offset += count;
        }
        if actual != expected {
            return Err("相机运行中的 stage1 与固定 ABI 不匹配（可能是旧版 fastboot_zve10.bin），请重新用内置 stage1 注入".into());
        }

        self.download(STAGE2_FLASH_BIN)?;
        self.require(&format!("oem load:{STAGE2_LOAD_ADDR:08x}"))?;
        self.bulk_out(format!("oem call:{:08x}", STAGE2_LOAD_ADDR | 1).as_bytes())?;
        self.verify_running_stage2(allow_writer)?;
        Ok(())
    }
}

impl FastbootLink for NusbFastbootClient {
    fn identity(&self) -> String {
        self.identity.clone()
    }

    fn getvar(&mut self, name: &str) -> Result<String, String> {
        let (body, _) = self.require(&format!("getvar:{name}"))?;
        Ok(String::from_utf8_lossy(&body).to_string())
    }

    fn get_partitions(&mut self) -> Result<BTreeMap<String, PartitionInfo>, String> {
        let (_, infos) = self.require("oem partition")?;
        let mut map = BTreeMap::new();
        for line in infos {
            let toks: Vec<&str> = line.split_whitespace().collect();
            if toks.len() < 3 {
                continue;
            }
            let name = toks[0].to_string();
            let mut start = None;
            let mut size = None;
            let mut dev = None;
            for tok in &toks[1..] {
                if let Some(v) = tok.strip_prefix("start=") {
                    start = u64::from_str_radix(v, 16).ok();
                } else if let Some(v) = tok.strip_prefix("size=") {
                    size = u64::from_str_radix(v, 16).ok();
                } else if let Some(v) = tok.strip_prefix("dev=") {
                    dev = u32::from_str_radix(v, 16).ok();
                }
            }
            if let Some(sz) = size {
                map.insert(
                    name,
                    PartitionInfo {
                        start_bytes: start,
                        start_lba: start.map(|s| s / SECTOR_SIZE),
                        size_bytes: sz,
                        dev,
                    },
                );
            }
        }
        Ok(map)
    }

    fn download_and_flash(&mut self, partition: &str, blob: &[u8]) -> Result<(), String> {
        self.download(blob)?;
        self.require_timeout(&format!("flash:{partition}"), FASTBOOT_FLASH_TIMEOUT)?;
        Ok(())
    }

    fn fetch_exact(&mut self, partition: &str, offset: u64, size: usize) -> Result<Vec<u8>, String> {
        let cmd = format!("fetch:{partition}:0x{offset:08x}:0x{size:08x}");
        let (tag, body, _) = self.command(&cmd)?;
        if &tag != b"DATA" {
            return Err(format!(
                "fetch {partition} 被拒: {} {}",
                String::from_utf8_lossy(&tag),
                String::from_utf8_lossy(&body)
            ));
        }
        let announced = usize::from_str_radix(String::from_utf8_lossy(&body).trim(), 16)
            .map_err(|_| format!("fetch 长度解析失败: {:?}", String::from_utf8_lossy(&body)))?;
        if announced != size {
            return Err(format!("fetch 长度不符: {announced} != {size}"));
        }
        let mut out = Vec::with_capacity(size);
        while out.len() < size {
            let want = (32 * 1024).min(size - out.len());
            let chunk = self.bulk_in(want)?;
            if chunk.is_empty() {
                return Err(format!("fetch {partition} 提前结束: {}/{size}", out.len()));
            }
            out.extend_from_slice(&chunk);
        }
        let (tag, body, _) = self.read_reply()?;
        if &tag != b"OKAY" {
            return Err(format!(
                "fetch {partition} 收尾失败: {} {}",
                String::from_utf8_lossy(&tag),
                String::from_utf8_lossy(&body)
            ));
        }
        Ok(out)
    }

    fn reboot(&mut self) -> Result<(), String> {
        let _ = self.command_timeout("reboot", Duration::from_secs(5));
        Ok(())
    }
}

// ---------------------------------------------------------------------------
// Pico UART 注入（zve10_uart_od 15）
// ---------------------------------------------------------------------------

fn pico_record(rtype: u16, value: u32, payload: &[u8]) -> Vec<u8> {
    let mut body = Vec::with_capacity(10 + payload.len() + 4);
    let len = (10 + payload.len()) as u32;
    body.extend_from_slice(&len.to_le_bytes());
    body.extend_from_slice(&rtype.to_le_bytes());
    body.extend_from_slice(&value.to_le_bytes());
    body.extend_from_slice(payload);
    let crc = crc32fast::hash(&body);
    body.extend_from_slice(&crc.to_le_bytes());
    body
}

pub fn build_pico_records(payload: &[u8]) -> Vec<Vec<u8>> {
    let mut records = vec![pico_record(0x0000, PICO_PROTOCOL_VERSION, &[])];
    for (idx, chunk) in payload.chunks(PICO_RECORD_CHUNK).enumerate() {
        let addr = STAGE1_LOAD_ADDR + (idx * PICO_RECORD_CHUNK) as u32;
        records.push(pico_record(0x0001, addr, chunk));
    }
    records.push(pico_record(0xFFFF, PICO_ENTRY_ADDR, &[]));
    records.push(pico_record(0x0000, PICO_PROTOCOL_VERSION, &[]));
    records
}

trait PicoIo {
    fn write_all(&mut self, data: &[u8]) -> Result<(), String>;
    fn read_exact(&mut self, buf: &mut [u8]) -> Result<(), String>;
}

#[cfg(not(target_os = "android"))]
impl PicoIo for dyn serialport::SerialPort + '_ {
    fn write_all(&mut self, data: &[u8]) -> Result<(), String> {
        std::io::Write::write_all(self, data).map_err(|e| format!("Pico 串口写入失败: {e}"))?;
        std::io::Write::flush(self).map_err(|e| format!("Pico 串口 flush 失败: {e}"))
    }
    fn read_exact(&mut self, buf: &mut [u8]) -> Result<(), String> {
        std::io::Read::read_exact(self, buf).map_err(|e| format!("Pico 串口读取超时: {e}"))
    }
}

fn pico_exchange<P: PicoIo + ?Sized>(port: &mut P, cmd: u8, data: &[u8]) -> Result<Vec<u8>, String> {
    if data.len() > 4096 {
        return Err(format!("Pico 数据包过大: {} B", data.len()));
    }
    let mut pkt = Vec::with_capacity(3 + data.len());
    pkt.push(cmd);
    pkt.extend_from_slice(&(data.len() as u16).to_le_bytes());
    pkt.extend_from_slice(data);
    port.write_all(&pkt)?;

    let mut hdr = [0u8; 3];
    port.read_exact(&mut hdr)
        .map_err(|e| format!("Pico 串口响应头超时: {e}"))?;
    let status = hdr[0];
    let size = u16::from_le_bytes([hdr[1], hdr[2]]) as usize;
    if size > PICO_MAX_REPLY_BYTES {
        return Err(format!(
            "Pico 响应长度异常 ({size} > {PICO_MAX_REPLY_BYTES} B)，请检查固件版本或串口线"
        ));
    }
    let mut payload = vec![0u8; size];
    if size > 0 {
        port.read_exact(&mut payload)
            .map_err(|e| format!("Pico 串口数据体超时: {e}"))?;
    }
    if status == 0x82 {
        return Err(format!(
            "Pico 返回错误: {}",
            String::from_utf8_lossy(&payload)
        ));
    }
    if status != 0x81 {
        return Err(format!("Pico 响应状态异常: 0x{status:02X}"));
    }
    Ok(payload)
}

fn pico_is_idle(raw: &[u8]) -> bool {
    raw.len() == 7 && raw[0] == 0 && raw[1] == 5 && raw[3] == 0 && raw[4] == 0 && raw[5] == 0 && raw[6] == 0
}

fn run_pico_inject_with_io<P: PicoIo + ?Sized>(
    port: &mut P,
    port_label: &str,
    duration_sec: u32,
    no_reset: bool,
    next_step_hint: &str,
    sink: &ProgressSink,
) -> Result<Vec<String>, String> {
    verify_embedded_payloads()?;
    let duration = duration_sec.clamp(5, 120) as f64;
    let records = build_pico_records(STAGE1_BIN);
    sink.log(format!(
        "[Pico] 打开串口 {port_label}，内置 stage1.bin ({} B，{} 条记录/轮)，注入窗口 {duration:.0}s",
        STAGE1_BIN.len(),
        records.len()
    ));

    let fw = pico_exchange(port, PICO_CMD_VERSION, &[])?;
    let fw_str = String::from_utf8_lossy(&fw).trim().to_string();
    if fw_str != PICO_DEFAULT_VERSION {
        return Err(format!(
            "Pico 固件不匹配：期望 {PICO_DEFAULT_VERSION:?}，实际 {fw_str:?}"
        ));
    }
    let st = pico_exchange(port, PICO_CMD_STATUS, &[])?;
    if !pico_is_idle(&st) {
        return Err(format!(
            "Pico 未处于空闲态（{st:?}），请断开相机 UART 后重新插拔 Pico"
        ));
    }

    let mut passes = 0usize;
    let mut records_sent = 0usize;
    let started = Instant::now();
    let deadline = started + Duration::from_secs_f64(duration);

    let run_res: Result<(), String> = (|| {
        pico_exchange(port, PICO_CMD_DRIVE, &[1])?;
        sink.log("[Pico] 已接管 UART（drive on）");
        if !no_reset {
            pico_exchange(port, PICO_CMD_RESET, &[])?;
            sink.log("[Pico] 已发送 GP27 复位脉冲");
        }
        std::thread::sleep(Duration::from_millis(100));

        while Instant::now() < deadline {
            for rec in &records {
                if sink.is_cancelled() {
                    return Err("CANCELLED: Pico 注入已取消（已释放回空闲态）".into());
                }
                pico_exchange(port, PICO_CMD_RECORD, rec)?;
                records_sent += 1;
                std::thread::sleep(Duration::from_millis(PICO_RECORD_GAP_MS));
            }
            passes += 1;
            let elapsed = started.elapsed().as_secs_f64();
            let pct = ((elapsed / duration) * 100.0).min(99.5) as f32;
            sink.set_percent(
                "pico",
                format!("注入中：{records_sent} 条记录 / {passes} 轮"),
                pct,
            );
            // 对齐 zv-e10-toolkit/fastboot/pico/inject_payload.py：每轮之间留 50ms group_gap
            if Instant::now() < deadline {
                std::thread::sleep(Duration::from_millis(PICO_GROUP_GAP_MS));
            }
        }
        Ok(())
    })();

    // 无论成功、失败还是取消，必须释放 Pico drive off
    let release_ok = pico_exchange(port, PICO_CMD_DRIVE, &[0]).is_ok();
    let after_idle = pico_exchange(port, PICO_CMD_STATUS, &[])
        .map(|s| pico_is_idle(&s))
        .unwrap_or(false);
    sink.log(format!(
        "[Pico] 已释放 UART (drive_off={release_ok}, idle={after_idle})"
    ));

    run_res?;
    Ok(vec![
        format!("Pico 串口: {port_label} ({fw_str})"),
        format!("发送统计: {records_sent} 条记录 / {passes} 轮（record_gap={PICO_RECORD_GAP_MS}ms, group_gap={PICO_GROUP_GAP_MS}ms）"),
        format!("退出释放状态: drive_off={release_ok}, idle={after_idle}"),
        next_step_hint.into(),
    ])
}

#[cfg(not(target_os = "android"))]
pub fn run_pico_inject(
    port_name: &str,
    duration_sec: u32,
    no_reset: bool,
    sink: &ProgressSink,
) -> Result<Vec<String>, String> {
    let port_trim = port_name.trim();
    if port_trim.is_empty() {
        return Err("必须指定 Pico 串口（例如 COM7）".into());
    }
    let mut port = serialport::new(port_trim, 115_200)
        .timeout(Duration::from_secs(2))
        .open()
        .map_err(|e| format!("打开 Pico 串口 {port_trim} 失败: {e}"))?;
    run_pico_inject_with_io(
        &mut *port,
        port_trim,
        duration_sec,
        no_reset,
        "下一步: 请在 30 秒内将相机 USB 线从 Pico 改插到电脑，再点击「连接并探测」进入 Fastboot",
        sink,
    )
}

#[cfg(target_os = "android")]
pub fn run_pico_inject_android(
    device_label: &str,
    duration_sec: u32,
    no_reset: bool,
    sink: &ProgressSink,
) -> Result<Vec<String>, String> {
    struct AndroidCdc<W, R>(crate::otg::BufferedCdcStream<W, R>);
    impl<W, R> PicoIo for AndroidCdc<W, R>
    where
        W: FnMut(&[u8], Duration, Option<&AtomicBool>) -> Result<(), String>,
        R: FnMut(usize, Duration, Option<&AtomicBool>) -> Result<Vec<u8>, String>,
    {
        fn write_all(&mut self, data: &[u8]) -> Result<(), String> {
            self.0.write_all(data)
        }
        fn read_exact(&mut self, buf: &mut [u8]) -> Result<(), String> {
            self.0.read_exact(buf)
        }
    }
    let mut io = AndroidCdc(crate::otg::open_android_cdc(
        Duration::from_secs(2),
        Some(sink.cancel_arc()),
    ));
    run_pico_inject_with_io(
        &mut io,
        device_label,
        duration_sec,
        no_reset,
        "下一步: 请拔掉 Pico，在 30 秒内将相机直接通过 OTG 线连接手机，切到「Fastboot OTG」点击「连接并探测」（将自动接管升级至 stage2）",
        sink,
    )
}

// ---------------------------------------------------------------------------
// FastbootTransport 业务层（支持真实硬件与单元测试 Mock）
// ---------------------------------------------------------------------------

#[derive(Debug, Clone)]
pub struct FastbootFlashParams {
    pub image_path: PathBuf,
    pub diff_from: Option<PathBuf>,
    pub chunk_kb: u32,
    pub preview_plan: Option<String>,
    pub dry_run: bool,
    pub reset_progress: bool,
    pub expected_sha256: String,
}

fn validate_wbi_layout(parts: &BTreeMap<String, PartitionInfo>) -> Result<(), String> {
    let p = parts.get(WBI_PARTITION).ok_or("缺少 nflasha5 分区")?;
    if p.start_bytes != Some(FORBIDDEN_SECTOR_WBI * SECTOR_SIZE)
        || p.start_lba != Some(FORBIDDEN_SECTOR_WBI)
        || p.size_bytes != crate::image_audit::EXPECTED_A5_SIZE {
        return Err("nflasha5 位置或大小异常，拒绝写入".into());
    }
    assert_partition_writable(WBI_PARTITION, p.start_lba, true).map_err(|e| e.to_string())
}

fn validate_wbi_backup(size: u64, head: &[u8]) -> Result<(), String> {
    if size != crate::image_audit::EXPECTED_A5_SIZE || head.len() != WBI_HEADER_SIZE || !head.starts_with(b"WBI1") {
        return Err("需要完整的 60 MiB 本机原厂 WBI1 备份".into());
    }
    Ok(())
}

fn needs_wbi_clear(head: &[u8]) -> Result<bool, String> {
    if head.len() != WBI_HEADER_SIZE { return Err("WBI1 读取不完整".into()); }
    if head.iter().all(|b| *b == 0) { return Ok(false); }
    if !head.starts_with(b"WBI1") { return Err("未知分区头，拒绝清除".into()); }
    Ok(true)
}

pub struct FastbootTransport {
    pub work_root: PathBuf,
    target: Option<String>,
}

impl FastbootTransport {
    pub fn new(work_root: PathBuf) -> Self {
        Self { work_root, target: None }
    }

    pub fn bound(work_root: PathBuf, target: String) -> Self {
        Self { work_root, target: Some(target) }
    }

    fn cache_dir(&self) -> PathBuf {
        default_cache_dir(&self.work_root)
    }

    fn progress_path(&self, image_sha: &str) -> PathBuf {
        self.cache_dir().join("progress").join(format!(
            "fastboot_{FLASH_PARTITION}_{}.json",
            &image_sha[..16.min(image_sha.len())]
        ))
    }

    pub fn probe_with_client(&self, client: &mut dyn FastbootLink) -> DeviceProbeResult {
        let mut res = DeviceProbeResult {
            transport: "fastboot".into(),
            connected: true,
            identity: client.identity(),
            address: "usb:18D1:4EE0".into(),
            ..Default::default()
        };

        match client.get_partitions() {
            Ok(parts) => {
                if let Some(a15) = parts.get(FLASH_PARTITION) {
                    if a15.size_bytes == EXPECTED_A15_SIZE {
                        res.notes.push("nflasha15 尺寸正常（314,572,800 B）".into());
                    } else {
                        res.notes.push(format!("nflasha15 尺寸异常: {} B", a15.size_bytes));
                    }
                    if a15.start_lba == Some(PARTITION_A15_START_LBA) {
                        res.notes
                            .push(format!("nflasha15 起始 LBA 正确（0x{PARTITION_A15_START_LBA:X}）"));
                    } else {
                        res.notes
                            .push(format!("nflasha15 起始 LBA 异常: {:?}", a15.start_lba));
                    }
                } else {
                    res.notes.push("分区表中缺少 nflasha15".into());
                }
                res.partitions = parts;
            }
            Err(e) => res.notes.push(format!("读取分区表失败: {e}")),
        }

        // 采集 stage2 硬件 eMMC / USB 诊断变量（对齐 zv-e10-toolkit/fastboot/host/bootstrap.py）
        let mut diag_parts = Vec::new();
        for var in [
            "emmc-status",
            "emmc-init-rc",
            "part-load-rc",
            "part-count",
            "mmc-last-error",
            "usb-last-error",
        ] {
            if let Ok(v) = client.getvar(var) {
                let t = v.trim();
                if !t.is_empty() {
                    diag_parts.push(format!("{var}={t}"));
                }
            }
        }
        if !diag_parts.is_empty() {
            res.notes.push(format!("stage2 诊断: {}", diag_parts.join(", ")));
        }

        if let Ok(head) = client.fetch_exact(FLASH_PARTITION, 0, 4096) {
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

        if let Ok(wbi_head) = client.fetch_exact(WBI_PARTITION, 0, WBI_HEADER_SIZE) {
            let magic = String::from_utf8_lossy(&wbi_head[..4.min(wbi_head.len())]).to_string();
            let nonzero = wbi_head.iter().filter(|&&b| b != 0).count();
            let present = wbi_head.len() == WBI_HEADER_SIZE && magic == "WBI1";
            let head_hex: String = wbi_head.iter().take(32).map(|b| format!("{b:02x}")).collect();
            let factory_a5 = self.work_root.join("firmware").join("backup").join("nflasha5.bin");
            let matches_factory = File::open(factory_a5).ok().and_then(|mut f| {
                let mut buf = [0u8; WBI_HEADER_SIZE];
                f.read_exact(&mut buf).ok().map(|()| buf[..] == wbi_head[..])
            });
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
                matches_factory,
            });
        }

        res.notes
            .push("Fastboot 通道无法读取 /setting/astra/fail_v2（如需查看请使用 Wi-Fi 或 USB Jiritsu）".into());
        res
    }

    pub fn probe(&self) -> DeviceProbeResult {
        match NusbFastbootClient::connect(Duration::from_secs(12), true, None, self.target.as_deref()) {
            Ok(mut c) => self.probe_with_client(&mut c),
            Err(e) => DeviceProbeResult {
                transport: "fastboot".into(),
                connected: false,
                address: "usb:18D1:4EE0".into(),
                error: Some(e),
                notes: vec!["请确认相机处于 Fastboot 模式，且已通过 Zadig 安装 WinUSB 驱动".into()],
                ..Default::default()
            },
        }
    }

    pub fn flash_with_client(
        &self,
        params: &FastbootFlashParams,
        mut client: Option<&mut dyn FastbootLink>,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let chunk_bytes = (params.chunk_kb as u64) * 1024;
        if chunk_bytes == 0 || chunk_bytes % SPARSE_BLK != 0 {
            return Err(format!("chunk_kb 非法: {} KiB", params.chunk_kb));
        }

        sink.check_cancel()?;
        sink.update_phase("prepare", "正在复核镜像体检与 SHA-256...");
        let audit = require_image(&params.image_path, &self.cache_dir(), &params.expected_sha256)
            .map_err(|e| e.to_string())?;
        let bin_path = audit.resolved_bin_path;
        let size = audit.size_bytes;
        assert_valid_image_size(size, chunk_bytes).map_err(|e| e.to_string())?;

        let mut base_digest = None;
        let (ranges, mode_label) = if let Some(base_path) = &params.diff_from {
            let base_audit = require_image(base_path, &self.cache_dir(), "")
                .map_err(|e| format!("差量基准镜像校验失败: {e}"))?;
            base_digest = Some(base_audit.sha256.clone());
            let idxs = changed_chunk_indices(
                &bin_path,
                &base_audit.resolved_bin_path,
                chunk_bytes as usize,
            )
            .map_err(|e| format!("差量计算失败: {e}"))?;
            let merged = merge_chunk_ranges(&idxs);
            let rs: Vec<(u64, u64)> = merged
                .into_iter()
                .map(|(s, e)| {
                    let start = (s as u64) * chunk_bytes;
                    let end = ((e as u64 + 1) * chunk_bytes).min(size);
                    (start, end - start)
                })
                .collect();
            (rs, "差量 (diff)")
        } else {
            (vec![(0u64, size)], "全量 (full)")
        };

        let slices = split_ranges_for_slices(&ranges, SPARSE_SLICE_BYTES);
        let plan_json = serde_json::to_string(&slices).unwrap_or_default();
        let plan_id = sha256_hex(plan_json.as_bytes());
        let total_units = slices.len();
        let total_bytes_all: u64 = slices.iter().map(|&(_, l)| l).sum();

        let progress_path = self.progress_path(&audit.sha256);
        let mut completed: BTreeSet<u64> = if params.reset_progress {
            BTreeSet::new()
        } else {
            load_resume_offsets(
                &progress_path,
                "fastboot_sparse",
                FLASH_PARTITION,
                &audit.sha256,
                size,
                Some(&plan_id),
                None,
            )
        };
        let planned_offs: BTreeSet<u64> = slices.iter().map(|&(o, _)| o).collect();
        completed.retain(|o| planned_offs.contains(o));

        let pending: Vec<(u64, u64)> = slices
            .iter()
            .copied()
            .filter(|(o, _)| !completed.contains(o))
            .collect();
        let pending_bytes: u64 = pending.iter().map(|&(_, l)| l).sum();
        let est_sec = estimate_write_seconds("fastboot", pending_bytes, pending.len());

        super::check_plan(sink, params.dry_run, params.preview_plan.as_deref(), (
            "fastboot", &slices, &pending, &audit.sha256, base_digest,
            &params.image_path, &params.diff_from, chunk_bytes, params.reset_progress,
        ))?;
        if params.dry_run {
            let vis: Vec<BlockState> = slices
                .iter()
                .map(|(o, _)| {
                    if completed.contains(o) {
                        BlockState::Skip
                    } else {
                        BlockState::Pending
                    }
                })
                .collect();
            sink.update_progress(
                "dry_run",
                "Fastboot 离线预演完成（零写入、未改动断点）",
                total_units - pending.len(),
                total_units.max(1),
                0,
                pending_bytes,
                0.0,
                est_sec,
                Some(vis),
            );
            sink.log(format!(
                "[预演] Fastboot {mode_label}：总分片 {total_units}，待写 {} 分片（{}），预计耗时 {}",
                pending.len(),
                human_size(pending_bytes),
                format_duration(est_sec)
            ));
            return Ok(vec![
                format!("模式: Fastboot {mode_label} 离线预演（零写入）"),
                format!("目标镜像 SHA-256: {}", audit.sha256),
                format!(
                    "Sparse 1 MiB 分片: 总计 {total_units} 片，待写 {} 片，可续传跳过 {} 片",
                    pending.len(),
                    total_units - pending.len()
                ),
                format!(
                    "预计写入量: {}（总变更 {}），参考耗时: {}",
                    human_size(pending_bytes),
                    human_size(total_bytes_all),
                    format_duration(est_sec)
                ),
            ]);
        }

        if slices.is_empty() {
            return Err(SafetyViolationError("目标镜像与基准镜像完全一致，无需刷写".into()).to_string());
        }
        sink.check_cancel()?;
        let image = frozen_image(&bin_path, size, &audit.sha256)?;
        let mut owned_client;
        let link: &mut dyn FastbootLink = match client.take() {
            Some(c) => c,
            None => {
                owned_client =
                    NusbFastbootClient::connect(Duration::from_secs(30), true, Some(sink.cancel_arc()), self.target.as_deref())?;
                &mut owned_client
            }
        };

        let parts = link
            .get_partitions()
            .map_err(|e| SafetyViolationError(format!("无法读取分区表，拒绝写入: {e}")).to_string())?;
        let a15 = parts
            .get(FLASH_PARTITION)
            .ok_or_else(|| SafetyViolationError("设备分区表中缺少 nflasha15，拒绝写入".into()).to_string())?;
        if a15.start_bytes != Some(PARTITION_A15_START_LBA * SECTOR_SIZE) {
            return Err(SafetyViolationError("无法确认 nflasha15 起始 LBA 为 0x16C000，拒绝写入".into()).to_string());
        }
        assert_partition_writable(FLASH_PARTITION, a15.start_lba, false).map_err(|e| e.to_string())?;
        if a15.size_bytes != size {
            return Err(SafetyViolationError("nflasha15 分区尺寸与镜像不一致，拒绝写入".into()).to_string());
        }

        verify_skipped_ranges(
            &image,
            size,
            &pending,
            |pos, n| link.fetch_exact(FLASH_PARTITION, pos, n),
            sink,
        )?;

        let mut states: Vec<BlockState> = slices
            .iter()
            .map(|(o, _)| {
                if completed.contains(o) {
                    BlockState::Verified
                } else {
                    BlockState::Pending
                }
            })
            .collect();

        sink.log(format!(
            "[*] 开始 Fastboot {mode_label} 刷写 → {FLASH_PARTITION}，{} 个分片（待写 {} / {}）",
            total_units,
            pending.len(),
            human_size(pending_bytes)
        ));

        let started = Instant::now();
        let mut written_bytes = 0u64;
        let mut done_units = total_units - pending.len();

        for (idx, &(offset, len)) in slices.iter().enumerate() {
            if completed.contains(&offset) {
                continue;
            }
            sink.check_cancel()?;
            states[idx] = BlockState::Active;
            let raw = &image[offset as usize..(offset + len) as usize];
            let sparse = build_sparse_slice(size, offset, raw)?;
            link.download_and_flash(FLASH_PARTITION, &sparse)?;

            written_bytes += len;
            done_units += 1;
            states[idx] = BlockState::Written;
            completed.insert(offset);

            let cp = ProgressCheckpoint {
                engine: "fastboot_sparse".into(),
                partition: FLASH_PARTITION.into(),
                image: params.image_path.to_string_lossy().to_string(),
                image_sha256: audit.sha256.clone(),
                size_bytes: size,
                plan_id: plan_id.clone(),
                device: String::new(),
                chunk_bytes: 0,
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
                    "写入分片 {done_units}/{total_units} · {} / {}（{:.2} MB/s）",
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

        {
            sink.log("[*] 开始全分区写后回读校验（fetch SHA-256）...");
            let mut hasher = Sha256::new();
            let mut pos = 0u64;
            while pos < size {
                if pos > 0 {
                    sink.check_cancel()?;
                }
                let want = (FETCH_BATCH_BYTES as u64).min(size - pos) as usize;
                let data = link.fetch_exact(FLASH_PARTITION, pos, want)?;
                hasher.update(&data);
                pos += data.len() as u64;
                sink.update_progress(
                    "verify",
                    format!("全分区回读校验 {} / {}", human_size(pos), human_size(size)),
                    pos as usize,
                    size as usize,
                    pos,
                    size,
                    0.0,
                    0.0,
                    None,
                );
            }
            let digest = hasher
                .finalize()
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect::<String>();
            if digest != audit.sha256 {
                let _ = fs::remove_file(&progress_path);
                return Err(format!(
                    "写后回读校验失败：远端 SHA-256 {digest} != 镜像 {}！已清除断点，请勿断电，重新执行全量刷写或原厂恢复",
                    audit.sha256
                ));
            }

            let _ = fs::remove_file(&progress_path);
            let all_ok = vec![BlockState::Verified; states.len()];
            sink.update_progress("verify", "全分区回读校验通过", total_units, total_units, size, size, 0.0, 0.0, Some(all_ok));
            sink.log("[+] 写后全分区 SHA-256 校验通过！");
        }

        let elapsed = started.elapsed().as_secs_f64();
        let avg_speed = if elapsed > 0.0 {
            (written_bytes as f64 / (1024.0 * 1024.0)) / elapsed
        } else {
            0.0
        };
        Ok(vec![
            format!("通道: 有线 Fastboot · {mode_label}"),
            format!("目标分区: {FLASH_PARTITION} ({})", human_size(size)),
            format!("镜像 SHA-256: {}", audit.sha256),
            format!(
                "写入分片: {}/{}（{}），平均速度 {:.2} MB/s，总耗时 {}",
                pending.len(),
                total_units,
                human_size(written_bytes),
                avg_speed,
                format_duration(elapsed)
            ),
            format!("全分区回读校验: 通过 ({})", audit.sha256),
            "重要提醒: 刷机已完成！请务必清除 WBI1（nflasha5）分区头前 512 字节（强制下次冷启动，避免旧暖启动快照与新固件冲突），然后再重启相机。".into(),
        ])
    }

    pub fn backup_partitions(
        &self,
        output_base: &Path,
        include_wbi: bool,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let target_dir = resolve_backup_target_dir(output_base)
            .map_err(|e| format!("创建备份目录失败: {e}"))?;
        let mut client =
            NusbFastbootClient::connect(Duration::from_secs(30), true, Some(sink.cancel_arc()), self.target.as_deref())?;
        let parts = client.get_partitions()?;

        let mut want_parts = vec![FLASH_PARTITION];
        if include_wbi {
            want_parts.push(WBI_PARTITION);
        }

        let mut summary = vec![format!("备份保存位置: {}", target_dir.display())];
        let mut meta = serde_json::Map::new();

        for name in want_parts {
            sink.check_cancel()?;
            let info = parts
                .get(name)
                .ok_or_else(|| format!("设备分区表缺少 {name}"))?;
            let total = info.size_bytes;
            let out_path = target_dir.join(format!("{name}.bin"));
            let tmp_path = target_dir.join(format!("{name}.bin.part"));
            let mut file = File::create(&tmp_path).map_err(|e| format!("创建备份文件失败: {e}"))?;
            let mut hasher = Sha256::new();
            let mut pos = 0u64;
            sink.log(format!("[*] Fastboot 备份 {name} ({}) ...", human_size(total)));
            while pos < total {
                sink.check_cancel()?;
                let want = (FETCH_BATCH_BYTES as u64).min(total - pos) as usize;
                let data = client.fetch_exact(name, pos, want)?;
                file.write_all(&data).map_err(|e| format!("写入备份失败: {e}"))?;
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
            let _ = file.sync_all();
            drop(file);
            let digest = hasher
                .finalize()
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect::<String>();
            let reread = verify_file_sha256(&tmp_path)?;
            if reread != digest {
                return Err(format!(
                    "{name}.bin 落盘后独立重读 SHA-256 不一致 ({reread} != {digest})，已保留 .part 未覆盖"
                ));
            }
            if out_path.exists() {
                let _ = fs::remove_file(&out_path);
            }
            fs::rename(&tmp_path, &out_path).map_err(|e| format!("保存备份失败: {e}"))?;
            sink.log(format!("[+] {name} 备份完成并通过磁盘重读校验: sha256={digest}"));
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
                "transport": "fastboot",
                "partitions": meta,
            }),
        ).map_err(|e| format!("备份已落盘，但保存校验清单失败: {e}"))?;
        Ok(summary)
    }

    /// Fastboot 全分区完整备份：动态读取设备分区表中全部非零分区，逐一原子落盘并生成 `SHA256SUMS.txt` 与元数据清单。
    pub fn backup_all_partitions(
        &self,
        output_base: &Path,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let ts = super::Local::now().format("%Y%m%d_%H%M%S");
        let target_dir = output_base.join(format!("full_backup_{ts}"));
        fs::create_dir_all(&target_dir)
            .map_err(|e| format!("创建全分区备份目录 {} 失败: {e}", target_dir.display()))?;

        let mut client =
            NusbFastbootClient::connect(Duration::from_secs(30), true, Some(sink.cancel_arc()), self.target.as_deref())?;
        let parts = client.get_partitions()?;

        // 过滤掉 0 字节或整盘别名，按分区名自然排序（nflasha1, nflasha2, ..., nflasha15, ..., nflashaB0）
        let mut ordered: Vec<(String, PartitionInfo)> = parts
            .into_iter()
            .filter(|(name, info)| info.size_bytes > 0 && super::partition_filename_ok(name))
            .collect();
        ordered.sort_by(|(a, _), (b, _)| {
            let key = |s: &str| -> (u8, u32, String) {
                if let Some(rest) = s.strip_prefix("nflasha") {
                    if let Ok(n) = rest.parse::<u32>() {
                        return (0, n, s.to_string());
                    }
                    return (1, 0, s.to_string());
                }
                (2, 0, s.to_string())
            };
            key(a).cmp(&key(b))
        });

        if ordered.is_empty() {
            return Err("设备分区表为空，无法执行全分区备份".into());
        }

        let total_all_bytes: u64 = ordered.iter().map(|(_, p)| p.size_bytes).sum();
        let total_parts = ordered.len();
        sink.log(format!(
            "[*] Fastboot 全分区备份共 {total_parts} 个分区（总计 {}）-> {}",
            human_size(total_all_bytes),
            target_dir.display()
        ));

        let mut summary = vec![
            format!("全分区备份目录: {}", target_dir.display()),
            format!("分区总数: {total_parts} 个（总计 {}）", human_size(total_all_bytes)),
        ];
        let mut meta = serde_json::Map::new();
        let mut sums_lines = Vec::new();
        let mut done_all_bytes = 0u64;

        for (idx, (name, info)) in ordered.into_iter().enumerate() {
            sink.check_cancel()?;
            let total = info.size_bytes;
            let out_path = target_dir.join(format!("{name}.bin"));
            let tmp_path = target_dir.join(format!("{name}.bin.part"));
            let mut file = File::create(&tmp_path).map_err(|e| format!("创建 {name}.bin 失败: {e}"))?;
            let mut hasher = Sha256::new();
            let mut pos = 0u64;
            sink.log(format!(
                "[*] [{}/{}] 备份 {name} ({}) ...",
                idx + 1,
                total_parts,
                human_size(total)
            ));
            while pos < total {
                sink.check_cancel()?;
                let want = (FETCH_BATCH_BYTES as u64).min(total - pos) as usize;
                let data = client.fetch_exact(&name, pos, want)?;
                file.write_all(&data).map_err(|e| format!("写入 {name}.bin 失败: {e}"))?;
                hasher.update(&data);
                pos += data.len() as u64;
                let cur_total = done_all_bytes + pos;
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
                    cur_total,
                    total_all_bytes,
                    0.0,
                    0.0,
                    None,
                );
            }
            file.flush().map_err(|e| format!("刷新 {name}.bin 失败: {e}"))?;
            let _ = file.sync_all();
            drop(file);
            let digest = hasher
                .finalize()
                .iter()
                .map(|b| format!("{b:02x}"))
                .collect::<String>();
            let reread = verify_file_sha256(&tmp_path)?;
            if reread != digest {
                return Err(format!(
                    "{name}.bin 落盘后独立重读 SHA-256 不一致 ({reread} != {digest})，已保留 .part"
                ));
            }
            if out_path.exists() {
                let _ = fs::remove_file(&out_path);
            }
            fs::rename(&tmp_path, &out_path).map_err(|e| format!("保存 {name}.bin 失败: {e}"))?;
            done_all_bytes += total;
            sink.log(format!("[+] {name}.bin 完成并重读校验通过 ({}) sha256={digest}", human_size(total)));
            summary.push(format!("{name}.bin ({}) SHA-256: {digest}", human_size(total)));
            sums_lines.push(format!("{digest}  {name}.bin"));
            meta.insert(
                name.clone(),
                serde_json::json!({
                    "file": format!("{name}.bin"),
                    "size_bytes": total,
                    "start_lba": info.start_lba,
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
                "transport": "fastboot",
                "full_backup": true,
                "total_partitions": total_parts,
                "total_bytes": total_all_bytes,
                "partitions": meta,
            }),
        ).map_err(|e| format!("备份已落盘，但保存校验清单失败: {e}"))?;
        sink.set_percent("done", "Fastboot 全分区备份全部完成", 100.0);
        Ok(summary)
    }

    /// 原厂 `/usr` 恢复：强制核对已知原厂 SHA-256 + 强制全量写入 + 强制全分区回读校验 + 完成后尝试重启。
    pub fn restore_factory(
        &self,
        factory_image: &Path,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let audit = require_image(factory_image, &self.cache_dir(), "").map_err(|e| e.to_string())?;
        if !is_factory_a15_sha256(&audit.sha256) {
            return Err(SafetyViolationError(format!(
                "原厂恢复仅接受已知原厂 SHA-256 的 nflasha15 镜像，当前摘要 {} 不在白名单内",
                audit.sha256
            ))
            .to_string());
        }
        let mut params = FastbootFlashParams {
            image_path: factory_image.to_path_buf(),
            diff_from: None,
            chunk_kb: 256,
            preview_plan: None,
            dry_run: true,
            reset_progress: true,
            expected_sha256: audit.sha256,
        };
        self.flash_with_client(&params, None, sink)?;
        params.preview_plan = sink.snapshot.lock().map_err(|_| "任务锁异常")?.preview_plan.take();
        params.dry_run = false;
        sink.check_cancel()?;
        self.flash_with_client(&params, None, sink)
    }

    /// 独立高风险 WBI1 引导头恢复：仅写回 512 字节 `WBI1` 头到 `nflasha5` 并立即回读校验。
    pub fn restore_wbi(&self, factory_a5: &Path, legacy_digest: &str, sink: &ProgressSink) -> Result<Vec<String>, String> {
        if !factory_a5.is_file() {
            return Err(format!("原厂 nflasha5 备份文件不存在: {}", factory_a5.display()));
        }
        let mut file = File::open(factory_a5).map_err(|e| e.to_string())?;
        let size = file.metadata().map_err(|e| e.to_string())?.len();
        let mut head = vec![0u8; WBI_HEADER_SIZE];
        file.read_exact(&mut head).map_err(|e| e.to_string())?;
        validate_wbi_backup(size, &head)?;
        let metadata = factory_a5.with_file_name("backup_metadata.json");
        let mut hasher = Sha256::new();
        hasher.update(&head);
        let copied = std::io::copy(&mut file.take(size), &mut hasher).map_err(|e| e.to_string())?;
        if copied + head.len() as u64 != size { return Err("备份长度变化".into()); }
        let digest = format!("{:x}", hasher.finalize());
        match fs::read(&metadata) {
            Ok(bytes) => {
                let manifest: serde_json::Value = serde_json::from_slice(&bytes).map_err(|e| e.to_string())?;
                if manifest["partitions"][WBI_PARTITION]["sha256"].as_str() != Some(&digest) {
                    return Err("nflasha5 备份与同目录 backup_metadata.json 不一致".into());
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                if !digest.eq_ignore_ascii_case(legacy_digest) {
                    return Err("缺少备份清单，且旧备份摘要未通过核对，已停止".into());
                }
            }
            Err(e) => return Err(format!("无法读取备份校验清单: {e}")),
        }

        sink.check_cancel()?;
        let mut client =
            NusbFastbootClient::connect(Duration::from_secs(30), true, Some(sink.cancel_arc()), self.target.as_deref())?;
        validate_wbi_layout(&client.get_partitions()?)?;
        sink.update_phase("restore_wbi", "正在写回 nflasha5 512 字节 WBI1 引导头...");
        client.download_and_flash(WBI_PARTITION, &head)?;

        sink.update_phase("verify", "正在回读校验 nflasha5 WBI1 引导头...");
        let readback = client.fetch_exact(WBI_PARTITION, 0, WBI_HEADER_SIZE)?;
        if readback != head {
            return Err("WBI1 写后回读校验不一致！请勿断电并检查连接后重试".into());
        }
        let sha = sha256_hex(&head);
        client.reboot().map_err(|e| format!("WBI1 已校验，但发送重启指令失败: {e}"))?;
        sink.log(format!("[+] WBI1 512 B 恢复并回读校验通过 (sha256={sha})"));
        Ok(vec![
            format!("源文件: {}", factory_a5.display()),
            format!("WBI1 512 B SHA-256: {sha}"),
            "写后回读校验: 512 字节完全一致，已发送重启指令".into(),
        ])
    }

    /// 独立高风险 WBI1 前 512 字节清零（禁用旧暖启动快照、强制下次走冷启动）：
    /// 仅限 Fastboot，需用户完成 3 项双重确认；写后立即回读验证 512 字节全为 0x00。
    pub fn clear_wbi_header(&self, sink: &ProgressSink) -> Result<Vec<String>, String> {
        sink.check_cancel()?;

        let mut client =
            NusbFastbootClient::connect(Duration::from_secs(30), true, Some(sink.cancel_arc()), self.target.as_deref())?;
        validate_wbi_layout(&client.get_partitions()?)?;
        let before = client.fetch_exact(WBI_PARTITION, 0, WBI_HEADER_SIZE)?;
        let before_magic = String::from_utf8_lossy(&before[..4.min(before.len())]).to_string();
        let before_nonzero = before.iter().filter(|&&b| b != 0).count();
        sink.log(format!(
            "[*] 清除前 nflasha5 前 512 B: magic={before_magic:?}, 非零 {before_nonzero}/512 B"
        ));

        if !needs_wbi_clear(&before)? {
            return Ok(vec!["WBI1 头部已经清零，未执行写入".into()]);
        }
        sink.check_cancel()?;
        let zeros = vec![0u8; WBI_HEADER_SIZE];
        sink.update_phase("clear_wbi", "正在将 nflasha5 前 512 字节清零（清除 WBI1 暖启动头）...");
        client.download_and_flash(WBI_PARTITION, &zeros)?;

        sink.update_phase("verify", "正在回读校验 nflasha5 前 512 字节是否全部清零...");
        let readback = client.fetch_exact(WBI_PARTITION, 0, WBI_HEADER_SIZE)?;
        if readback.len() != WBI_HEADER_SIZE || readback.iter().any(|&b| b != 0) {
            return Err("清除 WBI1 后回读校验失败（前 512 字节未全为零），请勿断电并核实连接".into());
        }
        sink.log("[+] nflasha5 前 512 字节已全部清零并通过回读校验");
        Ok(vec![
            format!("清除前状态: magic={before_magic:?}，非零 {before_nonzero}/512 B"),
            "写入操作: 已向 nflasha5 偏移 0x0 写入 512 字节 0x00".into(),
            "写后回读校验: 512 字节全部为 0x00（下次开机将走冷启动，可用「独立修复 WBI1」随时恢复）".into(),
        ])
    }

    /// Fastboot 独立重启相机指令。
    #[allow(dead_code)]
    pub fn reboot_camera(&self, sink: &ProgressSink) -> Result<Vec<String>, String> {
        sink.check_cancel()?;
        sink.update_phase("reboot", "正在通过 Fastboot 发送重启指令...");
        let mut client =
            NusbFastbootClient::connect(Duration::from_secs(20), true, Some(sink.cancel_arc()), self.target.as_deref())?;
        client.reboot()?;
        sink.log("[+] 已发送 Fastboot 重启指令，请等待相机重新启动");
        Ok(vec!["已向相机发送 Fastboot 重启指令，请等待机身重启完成".into()])
    }

    /// Fastboot 只读 FAT12/16 日志提取（`nflasha11`/`nflasha2`/`nflasha10`）。
    pub fn extract_fat_logs(&self, output_dir: &Path, sink: &ProgressSink) -> Result<Vec<String>, String> {
        fs::create_dir_all(output_dir).map_err(|e| format!("创建日志目录失败: {e}"))?;
        let mut client =
            NusbFastbootClient::connect(Duration::from_secs(20), true, Some(sink.cancel_arc()), self.target.as_deref())?;
        let mut extracted = Vec::new();
        for (part, label) in [("nflasha11", "log"), ("nflasha2", "setting"), ("nflasha10", "tmp")] {
            sink.check_cancel()?;
            sink.update_phase("extract_logs", format!("正在读取 {part} (/{label}) FAT 目录..."));
            match extract_fat_partition_logs(&mut client, part, label, output_dir, sink) {
                Ok(mut files) => extracted.append(&mut files),
                Err(e) => sink.log(format!("[!] 跳过 {part}: {e}")),
            }
        }
        if extracted.is_empty() {
            extracted.push("未提取到日志文件（卷可能为空或非 FAT12/16）".into());
        }
        Ok(extracted)
    }
}

fn extract_fat_partition_logs(
    client: &mut dyn FastbootLink,
    partition: &str,
    label: &str,
    output_dir: &Path,
    sink: &ProgressSink,
) -> Result<Vec<String>, String> {
    let boot = client.fetch_exact(partition, 0, 512)?;
    if boot.len() < 512 {
        return Err("引导扇区不完整".into());
    }
    let bps = u16::from_le_bytes([boot[11], boot[12]]) as u64;
    let bps = if matches!(bps, 512 | 1024 | 2048 | 4096) { bps } else { 512 };
    let spc = (boot[13].max(1)) as u64;
    let reserved = u16::from_le_bytes([boot[14], boot[15]]).max(1) as u64;
    let nfats = boot[16].max(1) as u64;
    let root_entries = u16::from_le_bytes([boot[17], boot[18]]) as u64;
    let total16 = u16::from_le_bytes([boot[19], boot[20]]) as u64;
    let fat16 = u16::from_le_bytes([boot[22], boot[23]]) as u64;
    let total32 = u32::from_le_bytes([boot[32], boot[33], boot[34], boot[35]]) as u64;
    let fat32 = u32::from_le_bytes([boot[36], boot[37], boot[38], boot[39]]) as u64;

    let total_sectors = if total16 != 0 { total16 } else { total32 };
    let spf = if fat16 != 0 { fat16 } else { fat32 };
    if spf == 0 {
        return Err("非可识别 FAT 卷".into());
    }
    let cluster_bytes = bps * spc;
    let root_dir_sectors = (root_entries * 32).div_ceil(bps);
    let fat_offset = reserved * bps;
    let root_offset = (reserved + nfats * spf) * bps;
    let data_offset = root_offset + root_dir_sectors * bps;
    let fat_bytes = (spf * bps).min(8 * 1024 * 1024) as usize;
    let data_sectors = total_sectors.saturating_sub(reserved + nfats * spf + root_dir_sectors);
    let is_fat12 = (data_sectors / spc) < 4085;

    let fat = client.fetch_exact(partition, fat_offset, fat_bytes)?;
    let root_size = (root_dir_sectors * bps) as usize;
    if root_size == 0 {
        return Ok(Vec::new());
    }
    let root_data = client.fetch_exact(partition, root_offset, root_size)?;
    let mut results = Vec::new();
    let mut lfns: Vec<(u8, Vec<u8>)> = Vec::new();

    for entry in root_data.chunks_exact(32) {
        if entry[0] == 0x00 {
            break;
        }
        if entry[0] == 0xE5 {
            lfns.clear();
            continue;
        }
        let attr = entry[11];
        if attr == 0x0F {
            let mut seg = Vec::with_capacity(26);
            seg.extend_from_slice(&entry[1..11]);
            seg.extend_from_slice(&entry[14..26]);
            seg.extend_from_slice(&entry[28..32]);
            lfns.push((entry[0] & 0x1F, seg));
            continue;
        }
        let is_dir = (attr & 0x10) != 0;
        let short_name = String::from_utf8_lossy(&entry[0..8]).trim().to_string();
        let short_ext = String::from_utf8_lossy(&entry[8..11]).trim().to_string();
        let short = if short_ext.is_empty() {
            short_name
        } else {
            format!("{short_name}.{short_ext}")
        };
        let name = if !lfns.is_empty() {
            lfns.sort_by_key(|(ord, _)| *ord);
            let u16s: Vec<u16> = lfns
                .iter()
                .flat_map(|(_, seg)| seg.chunks_exact(2).map(|c| u16::from_le_bytes([c[0], c[1]])))
                .take_while(|&w| w != 0 && w != 0xFFFF)
                .collect();
            lfns.clear();
            String::from_utf16_lossy(&u16s)
        } else {
            short
        };
        if is_dir || name.is_empty() || name == "." || name == ".." {
            continue;
        }
        let lower = name.to_ascii_lowercase();
        let is_log = lower.ends_with(".log")
            || lower.ends_with(".txt")
            || lower.starts_with("boot")
            || lower.starts_with("astra")
            || lower.starts_with("dmesg");
        if !is_log {
            continue;
        }
        let file_size = u32::from_le_bytes([entry[28], entry[29], entry[30], entry[31]]) as usize;
        if file_size == 0 || file_size > 16 * 1024 * 1024 {
            continue;
        }
        let mut cluster = ((u16::from_le_bytes([entry[20], entry[21]]) as u32) << 16)
            | (u16::from_le_bytes([entry[26], entry[27]]) as u32);
        let mut blob = Vec::with_capacity(file_size);
        let mut visited = BTreeSet::new();
        while cluster >= 2 && cluster < 0xFFF0 && blob.len() < file_size && visited.insert(cluster) {
            let off = data_offset + (cluster as u64 - 2) * cluster_bytes;
            let take = (cluster_bytes as usize).min(file_size - blob.len());
            if let Ok(chunk) = client.fetch_exact(partition, off, take) {
                blob.extend_from_slice(&chunk);
            } else {
                break;
            }
            let next = if is_fat12 {
                let idx = (cluster + (cluster >> 1)) as usize;
                if idx + 1 >= fat.len() {
                    break;
                }
                let raw = (fat[idx] as u16) | ((fat[idx + 1] as u16) << 8);
                let val = if (cluster & 1) != 0 { raw >> 4 } else { raw & 0x0FFF };
                if val >= 0x0FF8 { 0xFFFF } else { val as u32 }
            } else {
                let idx = (cluster * 2) as usize;
                if idx + 1 >= fat.len() {
                    break;
                }
                let val = u16::from_le_bytes([fat[idx], fat[idx + 1]]);
                if val >= 0xFFF8 { 0xFFFF } else { val as u32 }
            };
            cluster = next;
        }
        let dest = output_dir.join(format!("{label}_{name}"));
        if fs::write(&dest, &blob).is_ok() {
            sink.log(format!("[+] 提取 {partition}/{name} -> {} ({} B)", dest.display(), blob.len()));
            results.push(format!("{label}_{name} ({} B)", blob.len()));
        }
    }
    Ok(results)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wbi_guard_checks_device_geometry() {
        let mut parts = BTreeMap::new();
        assert!(validate_wbi_layout(&parts).is_err());
        let mut p = PartitionInfo {
            start_bytes: Some(FORBIDDEN_SECTOR_WBI * SECTOR_SIZE),
            start_lba: Some(FORBIDDEN_SECTOR_WBI),
            size_bytes: crate::image_audit::EXPECTED_A5_SIZE, dev: None,
        };
        parts.insert(WBI_PARTITION.into(), p.clone());
        assert!(validate_wbi_layout(&parts).is_ok());
        p.size_bytes -= 1;
        parts.insert(WBI_PARTITION.into(), p.clone());
        assert!(validate_wbi_layout(&parts).is_err());
        p.size_bytes += 1;
        p.start_bytes = None;
        parts.insert(WBI_PARTITION.into(), p);
        assert!(validate_wbi_layout(&parts).is_err());
    }

    #[test]
    fn wbi_guard_rejects_truncated_or_unknown_input() {
        let mut head = [0; WBI_HEADER_SIZE];
        assert!(!needs_wbi_clear(&head).unwrap());
        head[0] = 1;
        assert!(needs_wbi_clear(&head).is_err());
        head[..4].copy_from_slice(b"WBI1");
        assert!(needs_wbi_clear(&head).unwrap());
        assert!(validate_wbi_backup(512, &head).is_err());
        assert!(validate_wbi_backup(crate::image_audit::EXPECTED_A5_SIZE, &head).is_ok());
    }

    #[test]
    fn sparse_slice_encodes_skip_and_raw_chunks() {
        let data = vec![0x5Au8; 8192];
        let blob = build_sparse_slice(EXPECTED_A15_SIZE, 4096, &data).unwrap();
        assert_eq!(u32::from_le_bytes(blob[0..4].try_into().unwrap()), SPARSE_MAGIC);
        // 28B header + 12B SKIP + 12B RAW + 8192B payload
        assert_eq!(blob.len(), 28 + 12 + 12 + 8192);
        assert_eq!(u16::from_le_bytes(blob[28..30].try_into().unwrap()), CHUNK_SKIP);
        assert_eq!(u16::from_le_bytes(blob[40..42].try_into().unwrap()), CHUNK_RAW);
    }

    #[test]
    fn pico_records_cover_stage1_payload() {
        let recs = build_pico_records(STAGE1_BIN);
        assert!(recs.len() >= 4);
        // 首尾均为版本帧，且 CRC32 合法
        for r in &recs {
            let split = r.len() - 4;
            let expected = crc32fast::hash(&r[..split]);
            let actual = u32::from_le_bytes(r[split..].try_into().unwrap());
            assert_eq!(expected, actual);
        }
    }
}
