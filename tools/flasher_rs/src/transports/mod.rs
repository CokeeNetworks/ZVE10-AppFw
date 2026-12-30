//! 传输通道公共模块：断点持久化、跳过前回读校验、进度上报与区块热力降采样。

pub mod fastboot;
pub mod usb_jiritsu;
pub mod wifi;

use crate::models::{human_size, BlockState, JobSnapshot, JobState};
use crate::safety::SafetyViolationError;
#[cfg(not(target_os = "android"))]
use chrono::Local;
#[cfg(target_os = "android")]
use crate::Local;
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const MAX_LOG_LINES: usize = 600;
const MAX_VIS_CELLS: usize = 300;
const VERIFY_SKIP_CHUNK: usize = 256 * 1024;

fn partition_filename_ok(name: &str) -> bool {
    name.strip_prefix("nflasha").is_some_and(|suffix| {
        !suffix.is_empty() && suffix.len() <= 8 && suffix.bytes().all(|c| c.is_ascii_alphanumeric())
    })
}

#[allow(dead_code)]
#[derive(Debug, Clone)]
pub struct CancelledError(pub String);

impl std::fmt::Display for CancelledError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.0)
    }
}

impl std::error::Error for CancelledError {}

#[derive(Clone)]
pub struct ProgressSink {
    snapshot: Arc<Mutex<JobSnapshot>>,
    cancel: Arc<AtomicBool>,
    started: Instant,
}

impl ProgressSink {
    pub fn new(snapshot: Arc<Mutex<JobSnapshot>>, cancel: Arc<AtomicBool>) -> Self {
        Self {
            snapshot,
            cancel,
            started: Instant::now(),
        }
    }

    pub fn is_cancelled(&self) -> bool {
        self.cancel.load(Ordering::SeqCst)
    }

    pub fn cancel_arc(&self) -> Arc<AtomicBool> {
        Arc::clone(&self.cancel)
    }

    pub fn check_cancel(&self) -> Result<(), String> {
        if self.is_cancelled() {
            return Err("CANCELLED: 任务已按请求中止".into());
        }
        Ok(())
    }

    pub fn log(&self, line: impl Into<String>) {
        let ts = Local::now().format("%H:%M:%S");
        let text = format!("[{ts}] {}", line.into());
        if let Ok(mut guard) = self.snapshot.lock() {
            guard.logs.push(text);
            if guard.logs.len() > MAX_LOG_LINES {
                let drop_n = guard.logs.len() - MAX_LOG_LINES;
                guard.logs.drain(0..drop_n);
            }
            guard.elapsed_sec = self.started.elapsed().as_secs_f64();
        }
    }

    pub fn update_phase(&self, phase: &str, message: impl Into<String>) {
        if let Ok(mut guard) = self.snapshot.lock() {
            guard.phase = phase.into();
            guard.message = message.into();
            guard.elapsed_sec = self.started.elapsed().as_secs_f64();
        }
    }

    #[allow(clippy::too_many_arguments)]
    pub fn update_progress(
        &self,
        phase: &str,
        message: impl Into<String>,
        done_units: usize,
        total_units: usize,
        bytes_done: u64,
        bytes_total: u64,
        speed_mbps: f64,
        eta_sec: f64,
        block_states: Option<Vec<BlockState>>,
    ) {
        if let Ok(mut guard) = self.snapshot.lock() {
            guard.phase = phase.into();
            guard.message = message.into();
            guard.done_units = done_units;
            guard.total_units = total_units;
            guard.bytes_done = bytes_done;
            guard.bytes_total = bytes_total;
            guard.speed_mbps = speed_mbps;
            guard.eta_sec = eta_sec;
            guard.elapsed_sec = self.started.elapsed().as_secs_f64();
            if bytes_total > 0 {
                guard.progress_pct = ((bytes_done as f64 / bytes_total as f64) * 100.0)
                    .clamp(0.0, 100.0) as f32;
            } else if total_units > 0 {
                guard.progress_pct =
                    ((done_units as f64 / total_units as f64) * 100.0).clamp(0.0, 100.0) as f32;
            }
            if let Some(cells) = block_states {
                guard.block_states = downsample_block_states(&cells);
            }
        }
    }

    pub fn set_percent(&self, phase: &str, message: impl Into<String>, pct: f32) {
        if let Ok(mut guard) = self.snapshot.lock() {
            guard.phase = phase.into();
            guard.message = message.into();
            guard.progress_pct = pct.clamp(0.0, 100.0);
            guard.elapsed_sec = self.started.elapsed().as_secs_f64();
        }
    }

    pub fn finish_ok(&self, message: impl Into<String>, summary: Vec<String>) {
        if let Ok(mut guard) = self.snapshot.lock() {
            guard.state = JobState::Succeeded;
            guard.phase = "done".into();
            guard.message = message.into();
            guard.progress_pct = 100.0;
            guard.elapsed_sec = self.started.elapsed().as_secs_f64();
            guard.summary_lines = summary;
            guard.error = None;
        }
    }

    pub fn finish_err(&self, err: String) {
        if let Ok(mut guard) = self.snapshot.lock() {
            if err.starts_with("CANCELLED:") || self.is_cancelled() {
                guard.state = JobState::Cancelled;
                guard.phase = "cancelled".into();
                guard.message = err.trim_start_matches("CANCELLED:").trim().to_string();
                guard.error = Some(guard.message.clone());
            } else {
                guard.state = JobState::Failed;
                guard.phase = "error".into();
                guard.message = "任务失败".into();
                guard.error = Some(err);
            }
            guard.elapsed_sec = self.started.elapsed().as_secs_f64();
        }
    }
}

/// 将任意长度的区块状态数组降采样至 <= 300 格，保留最高优先级状态（Error > Active > Pending > Written > Verified > Skip）。
pub fn downsample_block_states(states: &[BlockState]) -> Vec<BlockState> {
    if states.len() <= MAX_VIS_CELLS {
        return states.to_vec();
    }
    let mut out = Vec::with_capacity(MAX_VIS_CELLS);
    let n = states.len();
    for i in 0..MAX_VIS_CELLS {
        let start = i * n / MAX_VIS_CELLS;
        let end = ((i + 1) * n / MAX_VIS_CELLS).max(start + 1).min(n);
        let mut chosen = BlockState::Skip;
        let mut best_prio = 0u8;
        for &s in &states[start..end] {
            let prio = match s {
                BlockState::Skip => 1,
                BlockState::Verified => 2,
                BlockState::Written => 3,
                BlockState::Pending => 4,
                BlockState::Active => 5,
                BlockState::Error => 6,
            };
            if prio > best_prio {
                best_prio = prio;
                chosen = s;
            }
        }
        out.push(chosen);
    }
    out
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ProgressCheckpoint {
    pub engine: String,
    pub partition: String,
    pub image: String,
    pub image_sha256: String,
    pub size_bytes: u64,
    #[serde(default)]
    pub plan_id: String,
    #[serde(default)]
    pub device: String,
    #[serde(default)]
    pub chunk_bytes: u64,
    pub completed_offsets: Vec<u64>,
    pub updated_at: u64,
}

pub fn atomic_write_json<T: Serialize>(path: &Path, payload: &T) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let tmp = path.with_extension("tmp");
    let text = serde_json::to_string_pretty(payload)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
    fs::write(&tmp, &text)?;
    for attempt in 0..8 {
        match fs::rename(&tmp, path) {
            Ok(()) => return Ok(()),
            Err(e) if attempt < 7 && e.kind() == io::ErrorKind::PermissionDenied => {
                std::thread::sleep(Duration::from_millis(15 * (attempt + 1) as u64));
            }
            Err(_) => {
                let _ = fs::remove_file(path);
                if fs::rename(&tmp, path).is_ok() {
                    return Ok(());
                }
                let res = fs::write(path, &text);
                let _ = fs::remove_file(&tmp);
                return res;
            }
        }
    }
    Ok(())
}

pub fn load_resume_offsets(
    path: &Path,
    engine: &str,
    partition: &str,
    image_sha256: &str,
    size_bytes: u64,
    plan_id: Option<&str>,
    chunk_bytes: Option<u64>,
) -> BTreeSet<u64> {
    let Ok(text) = fs::read_to_string(path) else {
        return BTreeSet::new();
    };
    let Ok(cp) = serde_json::from_str::<ProgressCheckpoint>(&text) else {
        return BTreeSet::new();
    };
    if cp.engine != engine
        || cp.partition != partition
        || cp.image_sha256 != image_sha256
        || cp.size_bytes != size_bytes
    {
        return BTreeSet::new();
    }
    if let Some(pid) = plan_id {
        if cp.plan_id != pid {
            return BTreeSet::new();
        }
    }
    if let Some(cb) = chunk_bytes {
        if cp.chunk_bytes != cb {
            return BTreeSet::new();
        }
    }
    cp.completed_offsets.into_iter().collect()
}

/// 在差量写入或断点续传前，逐段回读目标设备上所有“计划跳过”的区间，
/// 确认与目标镜像逐字节一致；若不一致立即拒绝写入（防止选错基准或旧断点失效导致分区损坏）。
pub fn verify_skipped_ranges<F>(
    image: &[u8],
    image_size: u64,
    pending_ranges: &[(u64, u64)],
    mut read_device: F,
    sink: &ProgressSink,
) -> Result<u64, String>
where
    F: FnMut(u64, usize) -> Result<Vec<u8>, String>,
{
    let mut sorted = pending_ranges.to_vec();
    sorted.sort_by_key(|&(off, _)| off);

    let mut skipped: Vec<(u64, u64)> = Vec::new();
    let mut cursor = 0u64;
    for (off, len) in sorted {
        if off > cursor {
            skipped.push((cursor, off - cursor));
        }
        cursor = cursor.max(off + len);
    }
    if cursor < image_size {
        skipped.push((cursor, image_size - cursor));
    }

    let total_skip: u64 = skipped.iter().map(|&(_, l)| l).sum();
    if total_skip == 0 {
        return Ok(0);
    }

    sink.log(format!(
        "[*] 写前校验：核对 {} 个计划跳过区间（共 {}），防止基准/断点不匹配...",
        skipped.len(),
        human_size(total_skip)
    ));
    let mut checked = 0u64;

    for (start, len) in skipped {
        let mut pos = 0u64;
        while pos < len {
            sink.check_cancel()?;
            let want = (VERIFY_SKIP_CHUNK as u64).min(len - pos) as usize;
            let abs_off = start + pos;
            let local = &image[abs_off as usize..abs_off as usize + want];
            let remote = read_device(abs_off, want)?;
            if remote != local {
                return Err(SafetyViolationError(format!(
                    "写前跳过区间核对失败 @ 0x{abs_off:08X}（设备当前内容与跳过数据不一致）。请检查是否选错差量基准，或先确认旧断点后再选择全量刷写"
                ))
                .to_string());
            }
            pos += want as u64;
            checked += want as u64;
            sink.update_progress(
                "precheck",
                format!("写前核对跳过区间 {} / {}", human_size(checked), human_size(total_skip)),
                checked as usize,
                total_skip as usize,
                checked,
                total_skip,
                0.0,
                0.0,
                None,
            );
        }
    }
    sink.log(format!("[+] 跳过区间全部一致（{}），开始正式写入", human_size(checked)));
    Ok(checked)
}

/// 若默认备份目录中已有分区文件或清单，则自动在 `snapshot-<timestamp>/` 子目录中保存，绝不覆盖已有原厂备份。
pub fn resolve_backup_target_dir(base_dir: &Path) -> io::Result<PathBuf> {
    fs::create_dir_all(base_dir)?;
    let has_existing = fs::read_dir(base_dir)?
        .flatten()
        .any(|e| {
            let name = e.file_name().to_string_lossy().to_ascii_lowercase();
            name.ends_with(".bin") || name == "backup_metadata.json"
        });
    if has_existing {
        let stamp = Local::now().format("%Y%m%d-%H%M%S");
        let snap = base_dir.join(format!("snapshot-{stamp}"));
        fs::create_dir_all(&snap)?;
        Ok(snap)
    } else {
        Ok(base_dir.to_path_buf())
    }
}

// Freeze the audited bytes once, before opening the device. Never reopen a mutable path mid-write.
fn frozen_image(path: &Path, size: u64, digest: &str) -> Result<Vec<u8>, String> {
    let file = File::open(path).map_err(|e| e.to_string())?;
    let mut bytes = Vec::new();
    bytes.try_reserve_exact(size as usize + 1).map_err(|_| "内存不足，无法固定镜像")?;
    file.take(size + 1).read_to_end(&mut bytes).map_err(|e| e.to_string())?;
    if bytes.len() as u64 != size || crate::payloads::sha256_hex(&bytes) != digest {
        return Err("镜像已变化，请重新体检和预演".into());
    }
    Ok(bytes)
}

fn check_plan(sink: &ProgressSink, dry: bool, expected: Option<&str>, plan: impl Serialize) -> Result<(), String> {
    let id = crate::payloads::sha256_hex(&serde_json::to_vec(&plan).map_err(|e| e.to_string())?);
    if dry {
        sink.snapshot.lock().map_err(|_| "任务锁异常")?.preview_plan = Some(id);
    } else if expected != Some(id.as_str()) {
        return Err("缺少匹配的预演，镜像、基准、目标或断点已变化，请重新预演".into());
    }
    Ok(())
}

fn unique_device<T>(mut matches: impl Iterator<Item = T>) -> Result<Option<T>, String> {
    let first = matches.next();
    if matches.next().is_some() {
        return Err("检测到多台候选设备，请仅连接目标相机".into());
    }
    Ok(first)
}

#[cfg(not(target_os = "android"))]
pub fn usb_target(fastboot: bool) -> Result<Option<nusb::DeviceInfo>, String> {
    unique_device(nusb::list_devices().map_err(|e| e.to_string())?.filter(|d| {
        if fastboot {
            d.vendor_id() == fastboot::FASTBOOT_VID && d.product_id() == fastboot::FASTBOOT_PID
        } else {
            d.vendor_id() == usb_jiritsu::SONY_VID && matches!(d.product_id(), usb_jiritsu::MSC_PID | usb_jiritsu::SVC_PID)
        }
    }))
}

#[cfg(not(target_os = "android"))]
pub fn usb_identity(d: &nusb::DeviceInfo) -> String {
    format!("{:04X}:{:04X} · {:?} · {}", d.vendor_id(), d.product_id(), d.id(), d.serial_number().unwrap_or("无序列号"))
}

/// 从主机磁盘独立重读文件并计算 SHA-256（用于备份落盘后的二次完整性核验）。
pub(crate) fn verify_file_sha256(path: &Path) -> Result<String, String> {
    use sha2::{Digest, Sha256};
    let mut f = File::open(path)
        .map_err(|e| format!("独立重读校验打开 {} 失败: {e}", path.display()))?;
    let mut hasher = Sha256::new();
    let mut buf = vec![0u8; 4 * 1024 * 1024];
    loop {
        let n = f
            .read(&mut buf)
            .map_err(|e| format!("独立重读校验读取 {} 失败: {e}", path.display()))?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(hasher
        .finalize()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect())
}

/// 带硬超时与取消感知的单 Future 阻塞执行器（用于 `nusb` 同步 USB 调用）。
///
/// 当超时或用户点击「中止」时，会主动 `drop(fut)` 取消底层未完成的 USB 传输，
/// 彻底避免相机 USB 栈挂死或拔线后后台线程永久卡死的问题。
pub(crate) fn block_on_timeout<F: std::future::Future>(
    fut: F,
    timeout: Duration,
    cancel: Option<&AtomicBool>,
) -> Result<F::Output, String> {
    use std::pin::Pin;
    use std::task::{Context, Poll, Wake, Waker};
    use std::thread::{self, Thread};

    struct ThreadWaker(Thread);
    impl Wake for ThreadWaker {
        fn wake(self: Arc<Self>) {
            self.0.unpark();
        }
        fn wake_by_ref(self: &Arc<Self>) {
            self.0.unpark();
        }
    }

    let waker = Waker::from(Arc::new(ThreadWaker(thread::current())));
    let mut cx = Context::from_waker(&waker);
    let mut fut = Box::pin(fut);
    let deadline = Instant::now() + timeout;

    loop {
        match Pin::as_mut(&mut fut).poll(&mut cx) {
            Poll::Ready(val) => return Ok(val),
            Poll::Pending => {
                if cancel.is_some_and(|c| c.load(Ordering::SeqCst)) {
                    drop(fut);
                    return Err("CANCELLED: 任务已按请求中止（已取消当前 USB 传输）".into());
                }
                let now = Instant::now();
                if now >= deadline {
                    drop(fut);
                    return Err(format!(
                        "USB 传输超时（超过 {:.1} 秒无响应，请检查数据线或重插拔相机）",
                        timeout.as_secs_f64()
                    ));
                }
                let remain = deadline.saturating_duration_since(now);
                thread::park_timeout(remain.min(Duration::from_millis(80)));
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ambiguous_usb_target_is_rejected() {
        assert_eq!(unique_device(std::iter::empty::<u8>()).unwrap(), None);
        assert_eq!(unique_device([1].into_iter()).unwrap(), Some(1));
        assert!(unique_device([1, 2].into_iter()).is_err());
    }

    #[test]
    fn plan_requires_successful_match() {
        let snap = Arc::new(Mutex::new(JobSnapshot::default()));
        let sink = ProgressSink::new(snap.clone(), Arc::new(AtomicBool::new(false)));
        let plan = ("wifi", "camera", vec![0, 10]);
        assert!(check_plan(&sink, false, None, &plan).is_err());
        check_plan(&sink, true, None, &plan).unwrap();
        let id = snap.lock().unwrap().preview_plan.clone();
        check_plan(&sink, false, id.as_deref(), &plan).unwrap();
        assert!(check_plan(&sink, false, id.as_deref(), ("wifi", "camera", vec![10])).is_err());
        assert!(check_plan(&sink, false, id.as_deref(), ("wifi", "other", vec![0, 10])).is_err());
    }

    #[test]
    fn frozen_bytes_survive_source_replacement() {
        let base = std::env::var_os("CARGO_TARGET_TMPDIR")
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("target"));
        let _ = fs::create_dir_all(&base);
        let path = base.join(format!("astra_image_test_{}.tmp", std::process::id()));
        fs::write(&path, b"original").unwrap();
        let digest = crate::payloads::sha256_hex(b"original");
        let image = frozen_image(&path, 8, &digest).unwrap();
        fs::write(&path, b"replaced").unwrap();
        assert_eq!(image, b"original");
        assert!(frozen_image(&path, 8, &digest).is_err());
        let _ = fs::remove_file(path);
    }

    #[test]
    fn skipped_region_must_match_frozen_input() {
        let sink = ProgressSink::new(Arc::new(Mutex::new(JobSnapshot::default())), Arc::new(AtomicBool::new(false)));
        let image = b"abcdefgh";
        assert!(verify_skipped_ranges(image, 8, &[(0,4)], |_,_| Ok(b"abcd".to_vec()), &sink).is_err());
        assert_eq!(verify_skipped_ranges(image, 8, &[(0,4)], |_,_| Ok(b"efgh".to_vec()), &sink).unwrap(), 4);
    }

    #[test]
    fn downsample_preserves_error_priority() {
        let mut cells = vec![BlockState::Verified; 600];
        cells[123] = BlockState::Error;
        let ds = downsample_block_states(&cells);
        assert_eq!(ds.len(), 300);
        assert!(ds.contains(&BlockState::Error));
    }
}
