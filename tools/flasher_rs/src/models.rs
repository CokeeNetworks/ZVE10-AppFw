//! 公共领域模型与任务状态定义。

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::PathBuf;

/// 当前编译的统一版本号（优先由 CI Tag / `tools/FLASHER_VERSION` 注入，回退至 `CARGO_PKG_VERSION`）。
pub const APP_VERSION: &str = match option_env!("ASTRA_APP_VERSION") {
    Some(v) => v,
    None => env!("CARGO_PKG_VERSION"),
};
pub const PROJECT_URL: &str = "https://github.com/CokeeNetworks/ZVE10-AppFw";

#[cfg(feature = "release-channel")]
pub const BUILD_CHANNEL: &str = "RELEASE";
#[cfg(not(feature = "release-channel"))]
pub const BUILD_CHANNEL: &str = "DEV";

#[cfg(feature = "release-channel")]
pub const BUILD_CHANNEL_LABEL: &str = "正式版";
#[cfg(not(feature = "release-channel"))]
pub const BUILD_CHANNEL_LABEL: &str = "开发版";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum AppMode {
    /// 离线安全模式：禁止枚举 USB/串口、扫描局域网及任何硬件写入。
    Offline,
    /// 硬件连接模式：允许探测相机、备份、刷写与救援（写入仍须二次安全确认）。
    Hardware,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum TransportKind {
    Fastboot,
    Wifi,
    UsbJiritsu,
}

impl TransportKind {
    pub fn as_str(&self) -> &'static str {
        match self {
            TransportKind::Fastboot => "fastboot",
            TransportKind::Wifi => "wifi",
            TransportKind::UsbJiritsu => "usb_jiritsu",
        }
    }

    pub fn display_name(&self) -> &'static str {
        match self {
            TransportKind::Fastboot => "有线 Fastboot",
            TransportKind::Wifi => "Wi-Fi 无线 (7777)",
            TransportKind::UsbJiritsu => "USB 开机模式 (Jiritsu)",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum FlashMode {
    Full,
    Diff,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct SuperblockInfo {
    pub valid_ext2: bool,
    pub magic: u16,
    pub inodes_count: u32,
    pub blocks_count: u32,
    pub free_blocks: u32,
    pub free_inodes: u32,
    pub block_size: u32,
    pub state: u16,
    pub label: String,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct WbiStatus {
    pub present: bool,
    pub magic_ascii: String,
    pub head_hex: String,
    pub nonzero_bytes: usize,
    pub matches_factory: Option<bool>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct ImageFileCheck {
    pub path: String,
    pub exists: bool,
    pub size: u64,
    pub sha256: Option<String>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct LocalImageEntry {
    pub path: PathBuf,
    pub name: String,
    pub size_bytes: u64,
    pub mtime_secs: u64,
    pub category: String,
    pub is_zip: bool,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct AstraBuildStamp {
    pub git_sha: Option<String>,
    pub build_time: Option<String>,
    pub target: Option<String>,
}

impl AstraBuildStamp {
    pub fn display_short(&self) -> String {
        let mut parts = Vec::new();
        if let Some(sha) = &self.git_sha {
            parts.push(sha.clone());
        }
        if let Some(bt) = &self.build_time {
            parts.push(bt.clone());
        }
        if let Some(tgt) = &self.target {
            parts.push(tgt.clone());
        }
        if parts.is_empty() {
            "未识别 Astra 版本戳".into()
        } else {
            parts.join(" · ")
        }
    }
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct ImageAuditResult {
    pub path: PathBuf,
    pub resolved_bin_path: PathBuf,
    pub is_zip: bool,
    pub size_bytes: u64,
    pub size_ok: bool,
    pub aligned_4k: bool,
    pub sha256: String,
    pub sha256sums_match: Option<bool>,
    pub superblock: Option<SuperblockInfo>,
    pub is_factory_image: bool,
    pub astra_stamp: Option<AstraBuildStamp>,
    pub internal_files: Vec<ImageFileCheck>,
    pub appfwboot_matches_leaktracer: Option<bool>,
    pub libobj_matches_stock: Option<bool>,
    pub warnings: Vec<String>,
    pub errors: Vec<String>,
    pub ready_to_flash: bool,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct DiffPreviewResult {
    pub image_path: PathBuf,
    pub base_path: PathBuf,
    pub image_sha256: String,
    pub base_sha256: String,
    pub chunk_kb: u32,
    pub total_chunks: usize,
    pub changed_chunks: usize,
    pub changed_bytes: u64,
    pub sparse_slices: usize,
    pub est_fastboot_sec: f64,
    pub est_wifi_sec: f64,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct PartitionInfo {
    pub start_bytes: Option<u64>,
    pub start_lba: Option<u64>,
    pub size_bytes: u64,
    pub dev: Option<u32>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct DeviceProbeResult {
    pub transport: String,
    pub connected: bool,
    pub identity: String,
    pub address: String,
    pub partitions: BTreeMap<String, PartitionInfo>,
    pub superblock: Option<SuperblockInfo>,
    pub wbi: Option<WbiStatus>,
    pub fail_v2: Option<String>,
    pub camera_fw_version: Option<String>,
    pub camera_astra_stamp: Option<AstraBuildStamp>,
    pub notes: Vec<String>,
    pub error: Option<String>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct SerialPortEntry {
    pub port: String,
    pub description: String,
    pub vid: Option<u16>,
    pub pid: Option<u16>,
    pub is_pico_candidate: bool,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct WifiCandidate {
    pub ip: String,
    pub port: u16,
    pub latency_ms: f64,
    pub source: String,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct UsbPresence {
    pub fastboot_present: bool,
    pub fastboot_desc: String,
    pub msc_present: bool,
    pub svc_present: bool,
    pub usb_note: String,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct BackupFileStatus {
    pub exists: bool,
    pub valid: bool,
    pub path: PathBuf,
    pub size_bytes: u64,
    pub detail: String,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct BackupOverview {
    pub backup_dir: PathBuf,
    pub nflasha15: BackupFileStatus,
    pub nflasha5: BackupFileStatus,
    pub complete_factory_ready: bool,
}

/// 区块可视化热力单元状态（0..=5）。
#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum BlockState {
    Skip = 0,
    Pending = 1,
    Active = 2,
    Written = 3,
    Verified = 4,
    Error = 5,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum JobState {
    Idle,
    Running,
    Succeeded,
    Failed,
    Cancelled,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct JobSnapshot {
    #[serde(skip)]
    pub preview_plan: Option<String>,
    pub job_id: String,
    pub kind: String,
    pub transport: String,
    pub dry_run: bool,
    pub state: JobState,
    pub cancel_requested: bool,
    pub phase: String,
    pub message: String,
    pub progress_pct: f32,
    pub done_units: usize,
    pub total_units: usize,
    pub bytes_done: u64,
    pub bytes_total: u64,
    pub speed_mbps: f64,
    pub eta_sec: f64,
    pub elapsed_sec: f64,
    pub summary_lines: Vec<String>,
    pub error: Option<String>,
    pub logs: Vec<String>,
    pub block_states: Vec<BlockState>,
}

impl Default for JobSnapshot {
    fn default() -> Self {
        Self {
            preview_plan: None,
            job_id: String::new(),
            kind: String::new(),
            transport: String::new(),
            dry_run: true,
            state: JobState::Idle,
            cancel_requested: false,
            phase: "idle".into(),
            message: "就绪".into(),
            progress_pct: 0.0,
            done_units: 0,
            total_units: 0,
            bytes_done: 0,
            bytes_total: 0,
            speed_mbps: 0.0,
            eta_sec: 0.0,
            elapsed_sec: 0.0,
            summary_lines: Vec::new(),
            error: None,
            logs: Vec::new(),
            block_states: Vec::new(),
        }
    }
}

pub fn human_size(size_bytes: u64) -> String {
    const UNITS: [&str; 5] = ["B", "KiB", "MiB", "GiB", "TiB"];
    let mut val = size_bytes as f64;
    for unit in UNITS {
        if val < 1024.0 || unit == "TiB" {
            return if unit == "B" {
                format!("{size_bytes} B")
            } else {
                format!("{val:.2} {unit}")
            };
        }
        val /= 1024.0;
    }
    format!("{size_bytes} B")
}

pub fn format_duration(seconds: f64) -> String {
    let total = seconds.max(0.0).round() as u64;
    let h = total / 3600;
    let m = (total % 3600) / 60;
    let s = total % 60;
    if h > 0 {
        format!("{h}小时{m:02}分{s:02}秒")
    } else if m > 0 {
        format!("{m}分{s:02}秒")
    } else {
        format!("{s}秒")
    }
}
