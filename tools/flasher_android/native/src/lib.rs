#![allow(dead_code, unused_imports)]
// Android compiles the same audit, planning and transport implementations as desktop.
#[path = "../../../flasher_rs/src/build_stamp.rs"] mod builder;
#[path = "../../../flasher_rs/src/ext2.rs"] mod ext2;
#[path = "../../../flasher_rs/src/image_audit.rs"] mod image_audit;
#[path = "../../../flasher_rs/src/models.rs"] mod models;
#[path = "../../../flasher_rs/src/payloads.rs"] mod payloads;
#[path = "../../../flasher_rs/src/safety.rs"] mod safety;
#[path = "../../../flasher_rs/src/transports/mod.rs"] mod transports;
#[cfg(target_os = "android")]
mod otg;

use models::{JobSnapshot, JobState};
use serde::Deserialize;
use serde_json::{json, Value};
use std::ffi::{CString, c_char};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, LazyLock, atomic::{AtomicBool, Ordering}};
use transports::{ProgressSink, fastboot::{FastbootTransport, FastbootFlashParams}, wifi::{WifiFlashTransport, WifiFlashParams}};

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
}

fn input(root: &Path, name: &str) -> Result<PathBuf,String> {
    if !matches!(name, "image.bin" | "image.zip" | "base.bin" | "base.zip" | "wbi.bin") {
        return Err("请先选择文件".into());
    }
    Ok(root.join(name))
}

fn execute(q: Request, sink: &ProgressSink) -> Result<Value,String> {
    let root = &q.root;
    let cache = image_audit::default_cache_dir(root);
    let wifi = q.channel == "wifi";
    if !wifi && q.channel != "fastboot" { return Err("未知连接方式".into()); }
    let addr = q.endpoint.as_str();
    let port = 7777;
    if q.op == "audit" {
        let report = image_audit::audit_image(&input(root,&q.image)?, &cache);
        if !report.ready_to_flash { return Err(report.errors.join(" · ")); }
        return Ok(json!({"sha":report.sha256, "factory":report.is_factory_image,
            "lines":[format!("体检通过 · {} MiB",report.size_bytes/1048576),
            format!("内部文件检查 {} 项", report.internal_files.len()),
            report.warnings.join(" · ")]}));
    }
    if q.op != "preview" && wifi {
        let ip = addr.parse::<std::net::Ipv4Addr>().map_err(|_| "请输入相机局域网 IPv4 地址")?;
        if !ip.is_private() && !ip.is_link_local() { return Err("仅允许局域网相机地址".into()); }
    }
    if !wifi && q.op != "preview" && addr.is_empty() { return Err("请先选择 USB 设备".into()); }
    let backup = root.join("outputs").join("backups");
    let logs = root.join("outputs").join("logs");
    let w = WifiFlashTransport::new(root.clone());
    let f = FastbootTransport::bound(root.clone(),addr.into());
    if q.op == "probe" {
        let p = if wifi { w.probe(addr,port) } else { f.probe() };
        if !p.connected { return Err(p.error.unwrap_or_else(|| "相机连接失败".into())); }
        let size = p.partitions.get("nflasha15").map(|i|i.size_bytes).unwrap_or(0);
        if size != safety::EXPECTED_A15_SIZE { return Err("无法确认目标 /usr 分区大小".into()); }
        return Ok(json!({"lines":[format!("已连接 · {}",p.identity),p.notes.join("\n")]}));
    }
    if !matches!(q.op.as_str(),"preview"|"backup"|"backupAll"|"logs") && !q.acknowledged {
        return Err("缺少操作确认".into());
    }
    let lines = match q.op.as_str() {
        "preview" | "flash" => {
            if q.sha.len()!=64 { return Err("请先完成体检".into()); }
            let dry_run = q.op == "preview";
            let image_path = input(root,&q.image)?;
            let diff_from = if q.diff {Some(input(root,&q.base)?)} else {None};
            let preview_plan = if dry_run {
                *PLAN.lock().unwrap() = None;
                None
            } else {
                let (target, token) = PLAN.lock().unwrap().take().ok_or("需要重新预演")?;
                if target != addr {return Err("目标已变化，请重新预演".into());}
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
                *PLAN.lock().unwrap() = Some((addr.into(),token));
            }
            summary
        },
        "backup" if wifi => w.backup_partitions(addr,port,&backup,true,sink)?,
        "backup" => f.backup_partitions(&backup,true,sink)?,
        "backupAll" if wifi => w.backup_all_partitions(addr,port,&backup,sink)?,
        "backupAll" => f.backup_all_partitions(&backup,sink)?,
        "logs" if wifi => w.pull_boot_logs(addr,port,&logs,sink)?,
        "logs" => f.extract_fat_logs(&logs,sink)?,
        "resetFuse" if wifi => w.reset_astra_fuse(addr,port,sink)?,
        "reboot" if wifi => w.reboot_camera(addr,port,sink)?,
        "restore" if !wifi => {
            let path=input(root,&q.image)?;
            image_audit::require_image(&path,&cache,&q.sha).map_err(|e|e.to_string())?;
            f.restore_factory(&path,sink)?
        },
        "restoreWbi" if !wifi && q.high_risk => f.restore_wbi(&input(root,"wbi.bin")?,&q.a5_sha,sink)?,
        "clearWbi" if !wifi && q.high_risk => f.clear_wbi_header(sink)?,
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
    fn call(request: &Value) -> Value {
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
