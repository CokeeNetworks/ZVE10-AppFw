//! 传输通道公共模块：断点持久化、跳过前回读校验、进度上报与区块热力降采样。

pub mod fastboot;
pub mod usb_jiritsu;
pub mod wifi;

use crate::models::{human_size, BlockState, JobSnapshot, JobState};
use crate::safety::SafetyViolationError;
use chrono::Local;
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const MAX_LOG_LINES: usize = 600;
const MAX_VIS_CELLS: usize = 300;
const VERIFY_SKIP_CHUNK: usize = 256 * 1024;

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
    image_path: &Path,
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
    let mut file = File::open(image_path).map_err(|e| format!("打开镜像失败: {e}"))?;
    let mut checked = 0u64;
    let mut local_buf = vec![0u8; VERIFY_SKIP_CHUNK];

    for (start, len) in skipped {
        let mut pos = 0u64;
        while pos < len {
            sink.check_cancel()?;
            let want = (VERIFY_SKIP_CHUNK as u64).min(len - pos) as usize;
            let abs_off = start + pos;
            file.seek(SeekFrom::Start(abs_off))
                .map_err(|e| format!("定位镜像失败: {e}"))?;
            file.read_exact(&mut local_buf[..want])
                .map_err(|e| format!("读取镜像失败: {e}"))?;

            let remote = read_device(abs_off, want)?;
            if remote.len() != want || remote[..] != local_buf[..want] {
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

pub fn read_slice_at(path: &Path, offset: u64, length: usize) -> io::Result<Vec<u8>> {
    let mut file = File::open(path)?;
    file.seek(SeekFrom::Start(offset))?;
    let mut buf = vec![0u8; length];
    file.read_exact(&mut buf)?;
    Ok(buf)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn downsample_preserves_error_priority() {
        let mut cells = vec![BlockState::Verified; 600];
        cells[123] = BlockState::Error;
        let ds = downsample_block_states(&cells);
        assert_eq!(ds.len(), 300);
        assert!(ds.contains(&BlockState::Error));
    }
}
