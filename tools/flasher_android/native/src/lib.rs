#![allow(dead_code, unused_imports)]
// Android compiles the same audit, planning and transport implementations as desktop.
#[path = "../../../flasher_rs/src/build_stamp.rs"] mod builder;
#[path = "../../../flasher_rs/src/ext2.rs"] mod ext2;
#[path = "../../../flasher_rs/src/image_audit.rs"] mod image_audit;
#[path = "../../../flasher_rs/src/models.rs"] mod models;
#[path = "../../../flasher_rs/src/payloads.rs"] mod payloads;
#[path = "../../../flasher_rs/src/safety.rs"] mod safety;
#[path = "../../../flasher_rs/src/transports/mod.rs"] mod transports;
mod otg;

use models::{JobSnapshot, JobState};
use serde::Deserialize;
use serde_json::{json, Value};
use std::ffi::{CString, c_char};
use std::fs;
use std::net::Ipv4Addr;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, LazyLock, atomic::{AtomicBool, Ordering}};
use transports::{
    ProgressSink,
    fastboot::{FastbootTransport, FastbootFlashParams},
    usb_jiritsu::UsbJiritsuTransport,
    wifi::{WifiFlashTransport, WifiFlashParams, scan_wifi_agents},
};

struct Local;
impl Local {
    fn now() -> chrono::DateTime<chrono::Utc> { std::time::SystemTime::now().into() }
}

static BUSY: Mutex<()> = Mutex::new(());
static JOB: LazyLock<Arc<Mutex<JobSnapshot>>> = LazyLock::new(|| Arc::new(Mutex::new(JobSnapshot::default())));
static CANCEL: LazyLock<Arc<AtomicBool>> = LazyLock::new(|| Arc::new(AtomicBool::new(false)));
static PLAN: Mutex<Option<(String,String)>> = Mutex::new(None);

#[derive(Deserialize)]
#[serde(rename_all="camelCase")]
struct Request {
    root: PathBuf, op: String, channel: String, endpoint: String,
    image: String, base: String, sha: String, diff: bool, reset: bool,
    clear_fuse: bool, a5_sha: String, acknowledged: bool, high_risk: bool,
    #[serde(default)]
    subnet: String,
    #[serde(default)]
    port: u16,
    #[serde(default)]
    enable_preload: bool,
    #[serde(default)]
    do_reset: bool,
    #[serde(default)]
    pico_duration: u32,
    #[serde(default)]
    pico_no_reset: bool,
    #[serde(default)]
    so_file: String,
}

fn resolve_wifi_port(port: u16) -> u16 {
    if port == 0 { 7777 } else { port }
}

fn validate_private_subnets(raw: &str) -> Result<Option<String>, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Ok(None);
    }
    let mut parts = Vec::new();
    for item in trimmed.split(',') {
        let spec = item.trim();
        if spec.is_empty() {
            continue;
        }
        let (ip_str, prefix) = match spec.split_once('/') {
            Some((ip, p)) => (ip.trim(), Some(p.trim())),
            None => (spec, None),
        };
        let ip = ip_str
            .parse::<Ipv4Addr>()
            .map_err(|_| format!("无效的局域网扫描网段: {spec}"))?;
        if !ip.is_private() && !ip.is_link_local() {
            return Err(format!("仅允许扫描私网或链路本地网段: {spec}"));
        }
        if let Some(p) = prefix {
            if p != "24" && p != "32" {
                return Err(format!("仅支持 /24 或 /32 网段: {spec}"));
            }
            parts.push(format!("{ip}/{p}"));
        } else {
            parts.push(ip.to_string());
        }
    }
    if parts.is_empty() {
        Ok(None)
    } else {
        Ok(Some(parts.join(",")))
    }
}

/// 严格核验待注入的 `appFwBoot_real.so`：32-bit ARM little-endian 共享库且不含 `PT_TLS` 段。
fn validate_arm32_boot_so(data: &[u8]) -> Result<(), String> {
    if data.len() < 32 * 1024 || data.len() > 16 * 1024 * 1024 {
        return Err(format!(
            "垫片 .so 文件大小异常（{} B，期望 32 KiB ~ 16 MiB）",
            data.len()
        ));
    }
    if &data[0..4] != b"\x7FELF" {
        return Err("所选文件不是有效的 ELF 共享库".into());
    }
    if data[4] != 1 || data[5] != 1 {
        return Err("ELF 格式不匹配：必须为 32 位小端 ARM 共享库".into());
    }
    let e_type = u16::from_le_bytes([data[16], data[17]]);
    let e_machine = u16::from_le_bytes([data[18], data[19]]);
    if e_type != 3 || e_machine != 40 {
        return Err(format!(
            "ELF 目标架构不匹配：期望 ET_DYN(3) + EM_ARM(40)，实际 type={e_type}, machine={e_machine}"
        ));
    }
    let e_phoff = u32::from_le_bytes([data[28], data[29], data[30], data[31]]) as usize;
    let e_phentsize = u16::from_le_bytes([data[42], data[43]]) as usize;
    let e_phnum = u16::from_le_bytes([data[44], data[45]]) as usize;
    if e_phentsize >= 32 && e_phnum > 0 {
        for i in 0..e_phnum {
            let off = e_phoff.saturating_add(i.saturating_mul(e_phentsize));
            if off + 4 > data.len() {
                return Err("ELF 程序头表越界或文件截断".into());
            }
            let p_type = u32::from_le_bytes([data[off], data[off + 1], data[off + 2], data[off + 3]]);
            if p_type == 7 {
                return Err("ABI 红线拦截：检测到 PT_TLS 段，禁止注入以免导致相机加载失败".into());
            }
        }
    }
    Ok(())
}

fn format_audit_json(report: &models::ImageAuditResult) -> Value {
    let internal: Vec<Value> = report
        .internal_files
        .iter()
        .map(|f| {
            json!({
                "path": f.path,
                "exists": f.exists,
                "size": f.size,
                "sha256": f.sha256,
            })
        })
        .collect();
    let stamp = report.astra_stamp.as_ref().map(|s| s.display_short());
    let mut lines = vec![
        format!("体检通过 · {} MiB", report.size_bytes / 1048576),
        format!("内部文件检查 {} 项", report.internal_files.len()),
    ];
    if let Some(ref s) = stamp {
        lines.push(format!("镜像版本戳: {s}"));
    }
    if !report.warnings.is_empty() {
        lines.push(report.warnings.join(" · "));
    }
    json!({
        "sha": report.sha256,
        "factory": report.is_factory_image,
        "sizeBytes": report.size_bytes,
        "imageStamp": stamp,
        "bootMatchesLeak": report.appfwboot_matches_leaktracer,
        "libobjStock": report.libobj_matches_stock,
        "warnings": report.warnings,
        "internalFiles": internal,
        "lines": lines,
    })
}

fn input(root: &Path, name: &str) -> Result<PathBuf,String> {
    if !matches!(name, "image.bin" | "image.zip" | "base.bin" | "base.zip" | "wbi.bin" | "boot.so") {
        return Err("请先选择文件".into());
    }
    Ok(root.join(name))
}

fn inject_so_offline(root: &Path, base_slot: &str, so_slot: &str, sink: &ProgressSink) -> Result<Value, String> {
    let cache = image_audit::default_cache_dir(root);
    let base_in = input(root, base_slot)?;
    let so_in = input(root, so_slot)?;
    if !so_in.is_file() {
        return Err("请先导入要注入的 appFwBoot_real.so".into());
    }

    sink.set_percent("prepare", "正在校核 .so ELF/ABI 与 300 MiB 底包...", 10.0);
    let so_bytes = fs::read(&so_in).map_err(|e| format!("读取 .so 失败: {e}"))?;
    validate_arm32_boot_so(&so_bytes)?;
    let so_sha = payloads::sha256_hex(&so_bytes);
    let so_stamp = builder::extract_astra_stamp_from_elf(&so_bytes);
    let tag = so_stamp
        .as_ref()
        .and_then(|s| s.git_sha.clone())
        .unwrap_or_else(|| so_sha[..8].to_string());
    let clean_tag: String = tag
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-')
        .take(24)
        .collect();
    let tag_final = if clean_tag.is_empty() { so_sha[..8].to_string() } else { clean_tag };

    let base_audit = image_audit::require_image(&base_in, &cache, "")
        .map_err(|e| format!("底包校验失败: {e}"))?;
    sink.log(format!(
        "[*] .so 校验通过 ({} B, sha256={}…{})",
        so_bytes.len(),
        &so_sha[..12],
        so_stamp.as_ref().map(|s| format!(", {}", s.display_short())).unwrap_or_default()
    ));

    let out_dir = root.join("outputs").join("injected");
    fs::create_dir_all(&out_dir).map_err(|e| format!("创建输出目录失败: {e}"))?;
    let file_name = format!("nflasha15_astra_{tag_final}.bin");
    let out_path = out_dir.join(&file_name);
    let tmp_path = out_dir.join(format!("{file_name}.part"));

    sink.set_percent("copy", "正在复制 300 MiB 底包镜像...", 28.0);
    fs::copy(&base_audit.resolved_bin_path, &tmp_path)
        .map_err(|e| format!("复制底包镜像失败: {e}"))?;

    sink.set_percent("inject", "正在纯 Rust 注入 /lib/appFwBoot.so ...", 52.0);
    if let Err(e) = ext2::replace_regular_file_in_ext2(&tmp_path, "/lib/appFwBoot.so", &so_bytes, 0o755) {
        let _ = fs::remove_file(&tmp_path);
        return Err(e);
    }
    sink.set_percent("inject", "正在纯 Rust 注入 /tool/LeakTracer.so ...", 70.0);
    if let Err(e) = ext2::replace_regular_file_in_ext2(&tmp_path, "/tool/LeakTracer.so", &so_bytes, 0o755) {
        let _ = fs::remove_file(&tmp_path);
        return Err(e);
    }

    let final_sz = fs::metadata(&tmp_path).map(|m| m.len()).unwrap_or(0);
    if final_sz != safety::EXPECTED_A15_SIZE {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("注入后镜像尺寸异常: {final_sz} B"));
    }

    sink.set_percent("audit", "正在对新镜像执行全量离线体检与哈希复核...", 84.0);
    let report = image_audit::audit_image(&tmp_path, &cache);
    if !report.ready_to_flash {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("注入后体检未通过: {}", report.errors.join(" · ")));
    }
    let boot_ok = report
        .internal_files
        .iter()
        .find(|f| f.path == "/lib/appFwBoot.so")
        .and_then(|f| f.sha256.as_deref())
        == Some(so_sha.as_str());
    let leak_ok = report
        .internal_files
        .iter()
        .find(|f| f.path == "/tool/LeakTracer.so")
        .and_then(|f| f.sha256.as_deref())
        == Some(so_sha.as_str());
    if !boot_ok || !leak_ok {
        let _ = fs::remove_file(&tmp_path);
        return Err("注入后 /lib/appFwBoot.so 或 /tool/LeakTracer.so 摘要复核不一致，已拒绝保存".into());
    }

    if out_path.exists() {
        let _ = fs::remove_file(&out_path);
    }
    fs::rename(&tmp_path, &out_path).map_err(|e| format!("保存注入镜像失败: {e}"))?;

    // 同时将新镜像载入当前待刷槽位 image.bin，方便直接前往第 2/3 步预演刷写
    let active_img = root.join("image.bin");
    let active_tmp = root.join("image.bin.part");
    fs::copy(&out_path, &active_tmp).map_err(|e| format!("同步载入当前刷写槽位失败: {e}"))?;
    if active_img.exists() {
        let _ = fs::remove_file(&active_img);
    }
    fs::rename(&active_tmp, &active_img).map_err(|e| format!("替换当前刷写镜像失败: {e}"))?;
    let _ = fs::remove_file(root.join("image.zip"));

    sink.set_percent("done", "离线 .so 注入与体检全部完成", 100.0);
    let mut val = format_audit_json(&report);
    if let Some(obj) = val.as_object_mut() {
        obj.insert("injectedFile".into(), json!(file_name));
        obj.insert("soSha".into(), json!(so_sha));
        obj.insert(
            "lines".into(),
            json!([
                format!("离线注入成功并已设为当前目标镜像 · {file_name}"),
                format!("新镜像 SHA-256: {}", report.sha256),
                format!("注入 .so SHA-256: {so_sha}"),
                so_stamp
                    .as_ref()
                    .map(|s| format!("版本戳: {}（/lib/appFwBoot.so 与 /tool/LeakTracer.so 双校验通过）", s.display_short()))
                    .unwrap_or_else(|| "/lib/appFwBoot.so 与 /tool/LeakTracer.so 双校验通过".into()),
            ]),
        );
    }
    Ok(val)
}

fn execute(q: Request, sink: &ProgressSink) -> Result<Value,String> {
    let root = &q.root;
    let cache = image_audit::default_cache_dir(root);
    let channel = q.channel.as_str();
    if !matches!(channel, "wifi" | "fastboot" | "usb" | "pico") {
        return Err("未知连接方式".into());
    }
    let wifi = channel == "wifi";
    let fastboot = channel == "fastboot";
    let usb = channel == "usb";
    let addr = q.endpoint.as_str();
    let port = resolve_wifi_port(q.port);

    if q.op == "audit" {
        let report = image_audit::audit_image(&input(root, &q.image)?, &cache);
        if !report.ready_to_flash {
            return Err(report.errors.join(" · "));
        }
        return Ok(format_audit_json(&report));
    }

    if q.op == "injectSo" {
        let so_slot = if q.so_file.is_empty() { "boot.so" } else { q.so_file.as_str() };
        return inject_so_offline(root, &q.image, so_slot, sink);
    }

    if q.op == "scanWifi" {
        if !wifi {
            return Err("仅 Wi-Fi 通道支持扫描局域网相机".into());
        }
        let subnet = validate_private_subnets(&q.subnet)?;
        sink.update_phase("scan", format!("正在并发扫描局域网相机 (TCP {port})…"));
        sink.log(format!(
            "[*] 开始扫描 Wi-Fi 相机 (TCP {port}): {}",
            subnet.as_deref().unwrap_or("默认私网与相机热点")
        ));
        let found: Vec<_> = scan_wifi_agents(subnet.as_deref(), port, 420)
            .into_iter()
            .filter(|c| {
                c.ip.parse::<Ipv4Addr>()
                    .is_ok_and(|ip| ip.is_private() || ip.is_link_local())
            })
            .collect();
        let items: Vec<Value> = found
            .iter()
            .map(|c| {
                json!({
                    "ip": c.ip,
                    "port": c.port,
                    "latencyMs": c.latency_ms,
                    "source": c.source,
                })
            })
            .collect();
        let lines = if found.is_empty() {
            vec![format!("未扫描到运行 Astra Wi-Fi Agent (TCP {port}) 的相机，请确认相机已连入同一 Wi-Fi 或核对端口/手动填写 IP")]
        } else {
            let mut out = vec![format!("发现 {} 台 Astra Wi-Fi 相机 (TCP {port})", found.len())];
            for c in &found {
                out.push(format!("{} : {} ({:.1} ms · {})", c.ip, c.port, c.latency_ms, c.source));
            }
            out
        };
        return Ok(json!({ "candidates": items, "lines": lines }));
    }

    if q.op == "picoInject" {
        if !q.acknowledged {
            return Err("缺少操作确认".into());
        }
        if addr.is_empty() {
            return Err("请先连接并授权 Pico OTG 设备".into());
        }
        #[cfg(target_os = "android")]
        {
            let dur = if q.pico_duration == 0 { 15 } else { q.pico_duration };
            let lines = transports::fastboot::run_pico_inject_android(addr, dur, q.pico_no_reset, sink)?;
            return Ok(json!({ "lines": lines }));
        }
        #[cfg(not(target_os = "android"))]
        {
            return Err("picoInject 仅在 Android OTG 环境运行".into());
        }
    }

    if q.op != "preview" && wifi {
        let ip = addr.parse::<Ipv4Addr>().map_err(|_| "请输入相机局域网 IPv4 地址")?;
        if !ip.is_private() && !ip.is_link_local() { return Err("仅允许局域网相机地址".into()); }
    }
    if !wifi && q.op != "preview" && addr.is_empty() { return Err("请先选择 USB 设备".into()); }

    let backup = root.join("outputs").join("backups");
    let logs = root.join("outputs").join("logs");
    let w = WifiFlashTransport::new(root.clone());
    let f = FastbootTransport::bound(root.clone(), addr.into());
    let u = UsbJiritsuTransport::bound(root.clone(), addr.into());

    if q.op == "probe" {
        let p = if wifi {
            w.probe(addr, port)
        } else if fastboot {
            f.probe()
        } else if usb {
            u.probe()
        } else {
            return Err("该通道不支持直接探测".into());
        };
        if !p.connected {
            return Err(p.error.unwrap_or_else(|| "相机连接失败".into()));
        }
        if wifi || fastboot {
            let size = p.partitions.get("nflasha15").map(|i| i.size_bytes).unwrap_or(0);
            if size != safety::EXPECTED_A15_SIZE {
                return Err("无法确认目标 /usr 分区大小".into());
            }
        }
        return Ok(json!({
            "identity": p.identity,
            "cameraFw": p.camera_fw_version,
            "wbiPresent": p.wbi.as_ref().map(|w| w.present),
            "wbiNonzeroBytes": p.wbi.as_ref().map(|w| w.nonzero_bytes),
            "failV2": p.fail_v2,
            "astraStamp": p.camera_astra_stamp.as_ref().map(|s| s.display_short()),
            "partitionsCount": p.partitions.len(),
            "lines": [format!("已连接 · {}", p.identity), p.notes.join("\n")]
        }));
    }

    let is_readonly = matches!(q.op.as_str(), "preview" | "backup" | "backupAll" | "logs")
        || (q.op == "workspace" && !q.do_reset);
    if !is_readonly && !q.acknowledged {
        return Err("缺少操作确认".into());
    }

    let lines = match q.op.as_str() {
        "preview" | "flash" if wifi || fastboot => {
            if q.sha.len()!=64 { return Err("请先完成体检".into()); }
            let dry_run = q.op == "preview";
            let image_path = input(root,&q.image)?;
            let diff_from = if q.diff {Some(input(root,&q.base)?)} else {None};
            let target_key = if wifi { format!("{addr}:{port}") } else { addr.to_string() };
            let preview_plan = if dry_run {
                *PLAN.lock().unwrap() = None;
                None
            } else {
                let (target, token) = PLAN.lock().unwrap().take().ok_or("需要重新预演")?;
                if target != target_key { return Err("目标已变化，请重新预演".into()); }
                Some(token)
            };
            let summary = if wifi {
                w.flash_image(&WifiFlashParams{
                    ip:addr.into(), port, image_path, diff_from, chunk_kb:256, preview_plan,
                    dry_run, reset_progress:q.reset, expected_sha256:q.sha, auto_reset_fuse:q.clear_fuse,
                },sink)?
            } else {
                f.flash_with_client(&FastbootFlashParams{
                    image_path,diff_from,chunk_kb:256,preview_plan,dry_run,
                    reset_progress:q.reset,expected_sha256:q.sha,
                },None,sink)?
            };
            if dry_run {
                let token = JOB.lock().unwrap().preview_plan.clone().ok_or("预演计划未生成")?;
                *PLAN.lock().unwrap() = Some((target_key, token));
            }
            summary
        },
        "backup" if wifi => w.backup_partitions(addr,port,&backup,true,sink)?,
        "backup" if fastboot => f.backup_partitions(&backup,true,sink)?,
        "backup" if usb => u.backup_partitions(&backup,true,sink)?,
        "backupAll" if wifi => w.backup_all_partitions(addr,port,&backup,sink)?,
        "backupAll" if fastboot => f.backup_all_partitions(&backup,sink)?,
        "backupAll" if usb => u.backup_all_partitions(&backup,sink)?,
        "logs" if wifi => w.pull_boot_logs(addr,port,&logs,sink)?,
        "logs" if fastboot => f.extract_fat_logs(&logs,sink)?,
        "resetFuse" if wifi => w.reset_astra_fuse(addr,port,sink)?,
        "resetFuse" if usb => u.reset_astra_fuse(sink)?,
        "reboot" if wifi => w.reboot_camera(addr,port,sink)?,
        "reboot" if fastboot => f.reboot_camera(sink)?,
        "deployAgent" if usb => {
            if q.enable_preload && !q.high_risk {
                return Err("写入 /etc/ld.so.preload 需要勾选额外风险确认".into());
            }
            u.deploy_wifi_agent(q.enable_preload, sink)?
        },
        "workspace" if usb => {
            if q.do_reset && !q.high_risk {
                return Err("清理残留 Jiritsu 工作区需要额外风险确认（请先取电池 5 秒）".into());
            }
            u.inspect_or_reset_workspace(q.do_reset, sink)?
        },
        "restore" if fastboot => {
            let path=input(root,&q.image)?;
            image_audit::require_image(&path,&cache,&q.sha).map_err(|e|e.to_string())?;
            f.restore_factory(&path,sink)?
        },
        "restoreWbi" if fastboot && q.high_risk => f.restore_wbi(&input(root,"wbi.bin")?,&q.a5_sha,sink)?,
        "clearWbi" if fastboot && q.high_risk => f.clear_wbi_header(sink)?,
        _ => return Err("此通道不支持该操作或缺少额外确认".into()),
    };
    Ok(json!({"lines":lines}))
}

fn output(value: Value) -> *mut c_char {
    CString::new(value.to_string()).unwrap().into_raw()
}

#[no_mangle]
pub unsafe extern "C" fn astra_run(ptr:*const u8, len:usize) -> *mut c_char {
    let Ok(_lock) = BUSY.try_lock() else { return output(json!({"error":"已有任务执行中"})); };
    CANCEL.store(false,Ordering::SeqCst);
    *JOB.lock().unwrap() = JobSnapshot{state:JobState::Running,..Default::default()};
    let sink = ProgressSink::new(JOB.clone(),CANCEL.clone());
    let result = std::panic::catch_unwind(|| {
        let q: Request = serde_json::from_slice(std::slice::from_raw_parts(ptr,len)).map_err(|e|e.to_string())?;
        sink.update_phase("prepare","正在准备…");
        execute(q,&sink)
    }).unwrap_or_else(|_|Err("内部异常，操作已终止。请保持相机供电并检查日志".into()));
    match result {
        Ok(v) => { sink.finish_ok("任务完成",Vec::new()); output(v) }
        Err(e) => { sink.finish_err(e.clone()); output(json!({"error":e})) }
    }
}

#[no_mangle]
pub extern "C" fn astra_status() -> *mut c_char {
    let j=JOB.lock().unwrap();
    output(json!({"progress":j.progress_pct,"message":j.message,"logs":j.logs,
        "speed":j.speed_mbps,"blocks":j.block_states}))
}
#[no_mangle]
pub extern "C" fn astra_cancel() { CANCEL.store(true,Ordering::SeqCst); }
#[no_mangle]
pub unsafe extern "C" fn astra_free(ptr:*mut c_char) { drop(CString::from_raw(ptr)); }

#[cfg(test)]
mod tests {
    use super::*;
    static TEST_SERIAL: Mutex<()> = Mutex::new(());
    fn call(request: &Value) -> Value {
        let _guard = TEST_SERIAL.lock().unwrap();
        let request = request.to_string();
        unsafe {
            let res = astra_run(request.as_ptr(), request.len());
            let parsed = serde_json::from_slice(std::ffi::CStr::from_ptr(res).to_bytes()).unwrap();
            astra_free(res);
            parsed
        }
    }

    #[test]
    fn mobile_rejects_unconfirmed_operations_and_arbitrary_paths() {
        let mut request = json!({"op":"flash","root":std::env::temp_dir(),"channel":"wifi",
            "endpoint":"192.168.122.1","image":"../file","base":"","sha":"","diff":false,
            "reset":false,"clearFuse":false,"a5Sha":"","acknowledged":false,"highRisk":false});
        assert_eq!(call(&request)["error"], "缺少操作确认");
        request["op"] = json!("audit");
        assert_eq!(call(&request)["error"], "请先选择文件");
        request["op"] = json!("probe");
        request["endpoint"] = json!("8.8.8.8");
        assert_eq!(call(&request)["error"], "仅允许局域网相机地址");
        request["channel"] = json!("usb");
        request["endpoint"] = json!("dev1");
        request["op"] = json!("deployAgent");
        request["enablePreload"] = json!(true);
        request["acknowledged"] = json!(true);
        assert!(call(&request)["error"].as_str().unwrap().contains("ld.so.preload"));
        request["op"] = json!("picoInject");
        request["channel"] = json!("pico");
        request["acknowledged"] = json!(false);
        assert_eq!(call(&request)["error"], "缺少操作确认");
    }

    #[test]
    fn scan_wifi_validates_private_subnets_and_channel() {
        let mut request = json!({"op":"scanWifi","root":std::env::temp_dir(),"channel":"wifi",
            "endpoint":"","image":"","base":"","sha":"","diff":false,"reset":false,
            "clearFuse":false,"a5Sha":"","acknowledged":false,"highRisk":false,
            "subnet":"8.8.8.0/24","port":8888});
        assert!(call(&request)["error"].as_str().unwrap().contains("私网"));
        request["subnet"] = json!("192.168.1.1/16");
        assert!(call(&request)["error"].as_str().unwrap().contains("/24"));
        request["channel"] = json!("fastboot");
        request["subnet"] = json!("192.168.122.1/32");
        assert!(call(&request)["error"].as_str().unwrap().contains("仅 Wi-Fi"));
        assert_eq!(resolve_wifi_port(0), 7777);
        assert_eq!(resolve_wifi_port(8888), 8888);
        assert_eq!(
            validate_private_subnets("192.168.122.1/32, 192.168.1.25/24, 169.254.1.2/32").unwrap(),
            Some("192.168.122.1/32,192.168.1.25/24,169.254.1.2/32".into())
        );
    }

    #[test]
    fn boot_so_elf_guard_accepts_arm32_and_blocks_pt_tls() {
        let mut elf = vec![0u8; 64 * 1024];
        elf[0..4].copy_from_slice(b"\x7FELF");
        elf[4] = 1; // 32-bit
        elf[5] = 1; // little-endian
        elf[16..18].copy_from_slice(&3u16.to_le_bytes()); // ET_DYN
        elf[18..20].copy_from_slice(&40u16.to_le_bytes()); // EM_ARM
        elf[28..32].copy_from_slice(&52u32.to_le_bytes()); // e_phoff
        elf[42..44].copy_from_slice(&32u16.to_le_bytes()); // e_phentsize
        elf[44..46].copy_from_slice(&1u16.to_le_bytes()); // e_phnum
        elf[52..56].copy_from_slice(&1u32.to_le_bytes()); // PT_LOAD
        assert!(validate_arm32_boot_so(&elf).is_ok());

        // 注入 PT_TLS (7) 必须被 ABI 红线拦截
        elf[52..56].copy_from_slice(&7u32.to_le_bytes());
        assert!(validate_arm32_boot_so(&elf).unwrap_err().contains("PT_TLS"));

        // 截断或非 ARM 架构必须被拒绝
        elf[52..56].copy_from_slice(&1u32.to_le_bytes());
        elf[18..20].copy_from_slice(&183u16.to_le_bytes()); // AArch64
        assert!(validate_arm32_boot_so(&elf).is_err());
        assert!(validate_arm32_boot_so(&[0u8; 128]).is_err());
    }

    #[test]
    #[ignore = "requires local image.bin and base.bin, no hardware"]
    fn offline_mobile_plans() {
        let dir = std::env::var("ASTRA_TEST_IMAGES").unwrap();
        let mut request = json!({"op":"audit","root":dir,"channel":"wifi","endpoint":"192.168.122.1",
            "image":"image.bin","base":"base.bin","sha":"","diff":false,"reset":true,
            "clearFuse":false,"a5Sha":"","acknowledged":false,"highRisk":false});
        let report = call(&request);
        assert_eq!(report["sha"].as_str().unwrap().len(),64);
        request["sha"] = report["sha"].clone();
        request["op"] = json!("preview");
        for channel in ["wifi","fastboot"] {
            for diff in [false,true] {
                request["channel"] = json!(channel);
                request["diff"] = json!(diff);
                let res = call(&request);
                assert!(res["lines"].is_array(), "{res}");
                println!("{}",res["lines"][0]);
            }
        }
    }
}
