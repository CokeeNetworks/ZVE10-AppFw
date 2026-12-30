//! ZV-E10 Astra Flasher — 轻盈极简居中桌面界面 + Wi-Fi 全自动相机 IP 发现。

use crate::builder::{
    build_firmware, classify_build_source, clean_git_sha_for_url, detect_tool_env,
    github_repo_web_url, inspect_source, pull_source, run_build_env_self_check, BuildEnvSelfCheck,
    BuildMode, BuildOutcome, BuildParams, BuildSource, CheckLevel, InjectBackend, RepoStatus,
    ToolEnvStatus, DEFAULT_REPO_URL,
};
use crate::driver_helper::{
    download_and_launch_driver_tool, inspect_camera_usb_drivers, CameraUsbDriverEntry,
    DriverStatusKind,
};
#[cfg(target_os = "windows")]
use crate::driver_helper::{open_device_manager, restore_stock_storage_driver};
use crate::image_audit::{
    audit_image, compute_diff_preview, default_cache_dir, detect_work_root, inspect_local_backups,
    scan_local_images,
};
use crate::job_runner::JobRunner;
use crate::log_export::{
    export_logs_zip, reveal_in_file_manager, CameraPullSource, LogExportParams, LogExportResult,
    LogOutputTarget,
};
use crate::models::{
    format_duration, human_size, AppMode, AstraBuildStamp, BackupOverview, DeviceProbeResult,
    DiffPreviewResult, FlashMode, ImageAuditResult, JobSnapshot, JobState, LocalImageEntry, SerialPortEntry,
    TransportKind, UsbPresence, WifiCandidate, APP_VERSION, BUILD_CHANNEL, BUILD_CHANNEL_LABEL,
    PROJECT_URL,
};
use crate::safety::{validate_safety_ack, SafetyAck, EXPECTED_A15_SIZE};
use crate::transports::fastboot::{
    list_serial_ports, run_pico_inject, FastbootFlashParams, FastbootTransport,
};
use crate::transports::usb_jiritsu::{probe_usb_presence, UsbJiritsuTransport};
use crate::transports::wifi::{
    scan_wifi_agents, WifiFlashParams, WifiFlashTransport, DEFAULT_WIFI_PORT,
};
use crate::ui::theme::{apply_theme, configure_cjk_fonts, Palette, ThemeMode};
use crate::ui::widgets::{
    danger_btn, draw_drop_zone, draw_light_stepper, draw_minimal_logo, draw_slim_heatmap,
    ghost_btn, kv_row, nav_tab, primary_btn, soft_notice, status_dot, subtle_divider, surface_card,
};
use egui::{Color32, CornerRadius, Margin, RichText, ScrollArea, Stroke, Ui};
use std::path::PathBuf;
use std::sync::mpsc::{self, Receiver};
use std::sync::Arc;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum NavPage {
    Wizard,
    Build,
    BackupRescue,
    Logs,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum GuideTab {
    Disclaimer,
    Manual,
}

#[derive(Debug, Clone)]
enum PendingModal {
    EnableHardware,
    ConfirmFlash,
    PostFlashClearWbiReminder {
        is_fastboot: bool,
        is_restore_factory: bool,
    },
    ConfirmRestoreFactory,
    ConfirmRestoreWbi,
    ConfirmClearWbi,
    ConfirmCancelWrite,
    ConfirmDeployPreload,
    ConfirmResetJiritsuWorkspace,
}

enum BgMessage {
    AuditDone(u64, ImageAuditResult),
    DiffDone(Result<DiffPreviewResult, String>),
    ProbeDone(DeviceProbeResult),
    WifiScanDone(Vec<WifiCandidate>),
    ToolEnvDone(ToolEnvStatus),
    EnvSelfCheckReady(BuildEnvSelfCheck),
    RepoInspectDone(Result<RepoStatus, String>),
    BuildOutcomeReady(BuildOutcome),
    LogExportReady(LogExportResult),
    SystemRefreshed {
        usb: UsbPresence,
        serials: Vec<SerialPortEntry>,
        backups: BackupOverview,
        drivers: Vec<CameraUsbDriverEntry>,
    },
    DriverRefreshDone {
        usb: UsbPresence,
        drivers: Vec<CameraUsbDriverEntry>,
        checked_at: String,
    },
    BackupOnlyRefreshed(BackupOverview),
}

pub struct AstraFlasherApp {
    work_root: PathBuf,
    theme: ThemeMode,
    app_mode: AppMode,
    nav: NavPage,
    wizard_step: usize,

    // 镜像 & 体检 & 差量
    local_images: Vec<LocalImageEntry>,
    selected_image_path: String,
    audit_seq: u64,
    audit_loading: bool,
    audit_result: Option<ImageAuditResult>,

    // 通道与参数
    transport: TransportKind,
    flash_mode: FlashMode,
    base_image_path: String,
    diff_loading: bool,
    diff_result: Option<DiffPreviewResult>,
    diff_error: Option<String>,

    // 专业参数（默认折叠）
    chunk_kb: u32,
    preview_settings: Option<String>,
    confirmed_target: Option<String>,
    reset_progress: bool,
    wifi_auto_reset_fuse: bool,

    // Wi-Fi 自动发现相机 IP
    wifi_ip: String,
    wifi_ip_edited_by_user: bool,
    wifi_port: u16,
    wifi_custom_subnet: String,
    wifi_auto_scan: bool,
    wifi_scanning: bool,
    wifi_last_scan: Option<Instant>,
    wifi_candidates: Vec<WifiCandidate>,

    // Pico & 硬件状态
    serial_ports: Vec<SerialPortEntry>,
    selected_pico_port: String,
    pico_duration: u32,
    pico_no_reset: bool,
    usb_presence: UsbPresence,
    usb_drivers: Vec<CameraUsbDriverEntry>,
    usb_drivers_checked_at: Option<String>,
    driver_refreshing: bool,
    backup_overview: BackupOverview,
    probe_loading: bool,
    probe_result: Option<DeviceProbeResult>,

    // 备份 & 救砖
    backup_include_wbi: bool,
    factory_a15_path: String,
    factory_a5_path: String,
    legacy_a5_digest: String,
    deploy_enable_preload: bool,

    // 一键拉取与编译固件
    build_repo_dir: String,
    build_branch: String,
    build_pull_before: bool,
    build_mode: BuildMode,
    build_inject_backend: InjectBackend,
    build_base_image: String,
    tool_env: Option<ToolEnvStatus>,
    tool_env_loading: bool,
    env_self_check: Option<BuildEnvSelfCheck>,
    repo_status: Option<RepoStatus>,
    repo_checking: bool,
    repo_error: Option<String>,
    last_build_outcome: Option<BuildOutcome>,

    // 日志一键导出与打包
    log_export_dir: String,
    log_include_app: bool,
    log_include_camera_dir: bool,
    log_camera_dir: String,
    log_selected_files: Vec<PathBuf>,
    log_pull_mode: u8, // 0=不拉取, 1=Wi-Fi, 2=Fastboot
    last_log_export: Option<LogExportResult>,

    // 弹窗 & 轻提示
    startup_gate_open: bool,
    startup_agreed: bool,
    help_modal_open: bool,
    guide_tab: GuideTab,
    modal: Option<PendingModal>,
    last_wbi_reminder_job_id: Option<String>,
    ack: SafetyAck,
    toast_error: Option<String>,
    toast_info: Option<String>,

    runner: Arc<JobRunner>,
    bg_rx: Receiver<BgMessage>,
    bg_tx: mpsc::Sender<BgMessage>,
}

impl AstraFlasherApp {
    pub fn new(cc: &eframe::CreationContext<'_>) -> Self {
        configure_cjk_fonts(&cc.egui_ctx);
        let work_root = detect_work_root();
        let local_images = scan_local_images(&work_root);
        let backup_overview = inspect_local_backups(&work_root);
        let (bg_tx, bg_rx) = mpsc::channel();

        let default_a15 = backup_overview.nflasha15.path.to_string_lossy().to_string();
        let default_a5 = backup_overview.nflasha5.path.to_string_lossy().to_string();
        let default_repo_dir = DEFAULT_REPO_URL.to_string();
        let default_log_camera_dir = work_root
            .join("build_out")
            .join("flasher_logs")
            .to_string_lossy()
            .to_string();
        let default_log_export_dir = work_root
            .join("build_out")
            .join("exported_logs")
            .to_string_lossy()
            .to_string();
        let default_build_base = local_images
            .iter()
            .find(|e| !e.is_zip && e.size_bytes == EXPECTED_A15_SIZE)
            .map(|e| e.path.to_string_lossy().to_string())
            .unwrap_or_default();

        let mut app = Self {
            work_root,
            theme: ThemeMode::Light,
            app_mode: AppMode::Offline,
            nav: NavPage::Wizard,
            wizard_step: 0,
            local_images,
            selected_image_path: String::new(),
            audit_seq: 0,
            audit_loading: false,
            audit_result: None,
            transport: TransportKind::Fastboot,
            flash_mode: FlashMode::Full,
            base_image_path: String::new(),
            diff_loading: false,
            diff_result: None,
            diff_error: None,
            chunk_kb: 256,
            preview_settings: None,
            confirmed_target: None,
            reset_progress: false,
            wifi_auto_reset_fuse: true,
            wifi_ip: "192.168.122.1".into(),
            wifi_ip_edited_by_user: false,
            wifi_port: DEFAULT_WIFI_PORT,
            wifi_custom_subnet: String::new(),
            wifi_auto_scan: true,
            wifi_scanning: false,
            wifi_last_scan: None,
            wifi_candidates: Vec::new(),
            serial_ports: Vec::new(),
            selected_pico_port: String::new(),
            pico_duration: 15,
            pico_no_reset: false,
            usb_presence: UsbPresence::default(),
            usb_drivers: Vec::new(),
            usb_drivers_checked_at: None,
            driver_refreshing: false,
            backup_overview,
            probe_loading: false,
            probe_result: None,
            backup_include_wbi: true,
            factory_a15_path: default_a15,
            factory_a5_path: default_a5,
            legacy_a5_digest: String::new(),
            deploy_enable_preload: false,
            build_repo_dir: default_repo_dir,
            build_branch: "dev".into(),
            build_pull_before: true,
            build_mode: BuildMode::IncrementalInject,
            build_inject_backend: InjectBackend::BuiltinRust,
            build_base_image: default_build_base,
            tool_env: None,
            tool_env_loading: false,
            env_self_check: None,
            repo_status: None,
            repo_checking: false,
            repo_error: None,
            last_build_outcome: None,
            log_export_dir: default_log_export_dir,
            log_include_app: true,
            log_include_camera_dir: true,
            log_camera_dir: default_log_camera_dir,
            log_selected_files: Vec::new(),
            log_pull_mode: 0,
            last_log_export: None,
            startup_gate_open: true,
            startup_agreed: false,
            help_modal_open: false,
            guide_tab: GuideTab::Disclaimer,
            modal: None,
            last_wbi_reminder_job_id: None,
            ack: SafetyAck::default(),
            toast_error: None,
            toast_info: None,
            runner: Arc::new(JobRunner::new()),
            bg_rx,
            bg_tx,
        };

        if let Some(first) = app.local_images.first().cloned() {
            app.selected_image_path = first.path.to_string_lossy().to_string();
            app.trigger_audit();
        }
        app
    }

    fn poll_bg(&mut self) {
        while let Ok(msg) = self.bg_rx.try_recv() {
            match msg {
                BgMessage::AuditDone(seq, res) => {
                    if seq == self.audit_seq {
                        self.audit_loading = false;
                        self.runner.append_app_log(format!(
                            "镜像体检完成: {} ready={} sha256={}",
                            res.path.display(),
                            res.ready_to_flash,
                            &res.sha256[..12.min(res.sha256.len())]
                        ));
                        self.audit_result = Some(res);
                    }
                }
                BgMessage::DiffDone(res) => {
                    self.diff_loading = false;
                    match res {
                        Ok(d) => {
                            self.diff_result = Some(d);
                            self.diff_error = None;
                        }
                        Err(e) => {
                            self.diff_result = None;
                            self.diff_error = Some(e);
                        }
                    }
                }
                BgMessage::ProbeDone(res) => {
                    self.probe_loading = false;
                    self.runner.append_app_log(format!(
                        "设备探测 ({}): connected={} identity={} addr={}",
                        res.transport, res.connected, res.identity, res.address
                    ));
                    self.probe_result = Some(res);
                }
                BgMessage::WifiScanDone(cands) => {
                    self.wifi_scanning = false;
                    self.wifi_last_scan = Some(Instant::now());
                    if let Some(first) = cands.first() {
                        // 首次发现或用户未手动改写 IP 时自动填入发现到的相机 IP
                        if cands.len() == 1 && self.modal.is_none() && !self.runner.is_running()
                            && (!self.wifi_ip_edited_by_user || self.wifi_ip.trim().is_empty()) {
                            self.wifi_ip = first.ip.clone();
                            self.wifi_port = first.port;
                        }
                    }
                    self.wifi_candidates = cands;
                }
                BgMessage::SystemRefreshed {
                    usb,
                    serials,
                    backups,
                    drivers,
                } => {
                    self.usb_presence = usb;
                    self.usb_drivers = drivers;
                    self.usb_drivers_checked_at =
                        Some(chrono::Local::now().format("%H:%M:%S").to_string());
                    self.driver_refreshing = false;
                    if self.selected_pico_port.is_empty() {
                        if let Some(pico) = serials
                            .iter()
                            .find(|s| s.is_pico_candidate)
                            .or_else(|| serials.first())
                        {
                            self.selected_pico_port = pico.port.clone();
                        }
                    }
                    self.serial_ports = serials;
                    self.backup_overview = backups;
                }
                BgMessage::DriverRefreshDone {
                    usb,
                    drivers,
                    checked_at,
                } => {
                    self.driver_refreshing = false;
                    self.usb_presence = usb;
                    let online_n = drivers.iter().filter(|d| d.online).count();
                    let ready_n = drivers
                        .iter()
                        .filter(|d| d.status == DriverStatusKind::Ready)
                        .count();
                    self.usb_drivers = drivers;
                    self.usb_drivers_checked_at = Some(checked_at.clone());
                    self.toast_error = None;
                    self.toast_info = Some(format!(
                        "[{checked_at}] 驱动检测完成：当前在线 {online_n} 个设备，已安装 WinUSB {ready_n}/3 个核心身份"
                    ));
                }
                BgMessage::BackupOnlyRefreshed(backups) => {
                    self.backup_overview = backups;
                }
                BgMessage::ToolEnvDone(env) => {
                    self.tool_env_loading = false;
                    self.tool_env = Some(env);
                }
                BgMessage::EnvSelfCheckReady(report) => {
                    if report.can_build_firmware {
                        self.toast_error = None;
                        self.toast_info = Some(format!(
                            "环境编译自检全部通过（{:.1} 秒），本机可直接一键编译固件",
                            report.elapsed_ms as f64 / 1000.0
                        ));
                    } else {
                        self.toast_error = Some("环境编译自检发现缺失项，请查看下方修复指引".into());
                    }
                    self.env_self_check = Some(report);
                }
                BgMessage::RepoInspectDone(res) => {
                    self.repo_checking = false;
                    match res {
                        Ok(st) => {
                            self.repo_status = Some(st);
                            self.repo_error = None;
                        }
                        Err(e) => {
                            self.repo_error = Some(e);
                        }
                    }
                }
                BgMessage::BuildOutcomeReady(outcome) => {
                    self.local_images = scan_local_images(&self.work_root);
                    if outcome.image_path.is_some() {
                        self.toast_info = Some(format!(
                            "最新固件 ({}) 编译并体检通过，请核对下方产物后点击选用",
                            outcome.git_sha
                        ));
                    } else {
                        self.toast_info = Some(format!(
                            "appFwBoot_real.so ({}) 编译与 ABI 校验通过",
                            outcome.git_sha
                        ));
                    }
                    self.last_build_outcome = Some(outcome);
                }
                BgMessage::LogExportReady(res) => {
                    self.toast_error = None;
                    self.toast_info = Some(format!(
                        "日志已打包导出：{}（共 {} 个文件）",
                        res.zip_path.display(),
                        res.total_files
                    ));
                    self.last_log_export = Some(res);
                }
            }
        }
    }

    fn build_diagnostics_json(&self) -> String {
        let diag = serde_json::json!({
            "app_version": APP_VERSION,
            "build_channel": BUILD_CHANNEL,
            "app_mode": self.app_mode,
            "work_root": self.work_root,
            "transport": self.transport,
            "flash_mode": self.flash_mode,
            "wifi_ip": self.wifi_ip,
            "wifi_port": self.wifi_port,
            "selected_image_path": self.selected_image_path,
            "base_image_path": self.base_image_path,
            "audit_result": self.audit_result,
            "probe_result": self.probe_result,
            "backup_overview": self.backup_overview,
            "usb_presence": self.usb_presence,
            "serial_ports": self.serial_ports,
            "wifi_candidates": self.wifi_candidates,
        });
        serde_json::to_string_pretty(&diag).unwrap_or_else(|_| "{}".into())
    }

    fn start_export_logs_job(&mut self, output_target: LogOutputTarget) {
        let camera_pull = if self.app_mode == AppMode::Hardware {
            match self.log_pull_mode {
                1 => CameraPullSource::Wifi {
                    ip: self.wifi_ip.clone(),
                    port: self.wifi_port,
                },
                2 => CameraPullSource::Fastboot,
                _ => CameraPullSource::None,
            }
        } else {
            CameraPullSource::None
        };

        let params = LogExportParams {
            work_root: self.work_root.clone(),
            output_target,
            include_app_logs: self.log_include_app,
            app_session_log: self.runner.export_session_log(),
            current_job_snapshot: self.runner.snapshot(),
            diagnostics_json: self.build_diagnostics_json(),
            include_camera_dir: self.log_include_camera_dir,
            camera_log_dir: PathBuf::from(self.log_camera_dir.trim()),
            selected_files: self.log_selected_files.clone(),
            camera_pull,
        };
        let tx = self.bg_tx.clone();
        match self.runner.start("export_logs", "local", true, move |sink| {
            let res = export_logs_zip(&params, &sink)?;
            let mut summary = vec![
                format!("压缩包路径: {}", res.zip_path.display()),
                format!(
                    "文件数量: 共 {} 个（软件 {} / 相机 {} / 手选 {}）",
                    res.total_files, res.app_files, res.camera_files, res.selected_files
                ),
                format!("压缩包大小: {}", human_size(res.zip_size)),
                format!("SHA-256: {}", res.zip_sha256),
            ];
            if let Some(note) = &res.camera_pull_note {
                summary.push(format!("相机实时拉取: {note}"));
            }
            let _ = tx.send(BgMessage::LogExportReady(res));
            Ok(summary)
        }) {
            Ok(()) => {
                self.toast_error = None;
                self.toast_info = Some("正在汇总并打包软件与相机日志...".into());
            }
            Err(e) => self.toast_error = Some(e),
        }
    }

    fn trigger_detect_tool_env(&mut self) {
        if self.tool_env_loading {
            return;
        }
        self.tool_env_loading = true;
        let tx = self.bg_tx.clone();
        std::thread::spawn(move || {
            let env = detect_tool_env();
            let _ = tx.send(BgMessage::ToolEnvDone(env));
        });
    }

    fn trigger_inspect_repo(&mut self, fetch_remote: bool) {
        let src = self.build_repo_dir.trim().to_string();
        if src.is_empty() {
            self.repo_error = Some("请填写 GitHub 项目地址，或选择本地目录 / 本地文件".into());
            return;
        }
        if self.repo_checking {
            return;
        }
        self.repo_checking = true;
        self.repo_error = None;
        let branch = self.build_branch.trim().to_string();
        let root = self.work_root.clone();
        let tx = self.bg_tx.clone();
        std::thread::spawn(move || {
            let res = inspect_source(&src, &root, &branch, fetch_remote);
            let _ = tx.send(BgMessage::RepoInspectDone(res));
        });
    }

    fn start_env_self_check_job(&mut self) {
        let root = self.work_root.clone();
        let tx = self.bg_tx.clone();
        match self.runner.start("env_check", "local", true, move |sink| {
            let report = run_build_env_self_check(&root, &sink);
            let summary: Vec<String> = report
                .items
                .iter()
                .map(|it| {
                    let tag = match it.level {
                        CheckLevel::Pass => "PASS",
                        CheckLevel::Warn => "WARN",
                        CheckLevel::Fail => "FAIL",
                    };
                    format!("[{tag}] {}: {}", it.name, it.detail)
                })
                .collect();
            let ok = report.can_build_firmware;
            let _ = tx.send(BgMessage::EnvSelfCheckReady(report));
            if ok {
                Ok(summary)
            } else {
                Err("环境编译自检存在未通过项，请按「编译固件」页提示安装对应依赖".into())
            }
        }) {
            Ok(()) => {
                self.toast_error = None;
                self.toast_info = Some("正在执行环境编译自检（含 ARMv7 交叉编译烟雾测试）...".into());
            }
            Err(e) => self.toast_error = Some(e),
        }
    }

    fn start_pull_only_job(&mut self) {
        let src = self.build_repo_dir.trim().to_string();
        if src.is_empty() {
            self.toast_error = Some("请先填写 GitHub 地址或选择本地目录".into());
            return;
        }
        let branch = self.build_branch.trim().to_string();
        let root = self.work_root.clone();
        let tx = self.bg_tx.clone();
        match self.runner.start("git_pull", "local", true, move |sink| {
            let st = pull_source(&src, &root, &branch, &sink)?;
            let summary = vec![
                format!("来源类型: {}", st.source_kind),
                format!("本地目录: {}", st.repo_dir.display()),
                format!("当前分支: {} @ {} ({})", st.branch, st.head_sha, st.head_date),
                format!("最新提交: {}", st.head_subject),
            ];
            let _ = tx.send(BgMessage::RepoInspectDone(Ok(st)));
            Ok(summary)
        }) {
            Ok(()) => {
                self.toast_error = None;
                self.toast_info = Some("正在拉取最新源码...".into());
            }
            Err(e) => self.toast_error = Some(e),
        }
    }

    fn start_build_firmware_job(&mut self) {
        let src = self.build_repo_dir.trim().to_string();
        if src.is_empty() {
            self.toast_error = Some("请先填写 GitHub 地址或选择本地目录 / 文件".into());
            return;
        }
        if self.build_mode == BuildMode::IncrementalInject
            && self.build_base_image.trim().is_empty()
        {
            self.toast_error = Some("增量注入模式需先选择本地 300 MiB 底包 .bin".into());
            return;
        }
        let params = BuildParams {
            source: src.clone(),
            work_root: self.work_root.clone(),
            branch: self.build_branch.trim().to_string(),
            pull_before_build: self.build_pull_before,
            mode: self.build_mode,
            inject_backend: self.build_inject_backend,
            base_image_path: PathBuf::from(self.build_base_image.trim()),
        };
        let branch_after = params.branch.clone();
        let root_after = params.work_root.clone();
        let tx = self.bg_tx.clone();
        match self.runner.start("build_fw", "local", true, move |sink| {
            let outcome = build_firmware(&params, &sink)?;
            let mut summary = vec![
                format!("源码版本: {}", outcome.git_sha),
                format!("真机 .so: {}", outcome.so_path.display()),
                format!(".so SHA-256: {}", outcome.so_sha256),
            ];
            if let Some(st) = &outcome.so_stamp {
                summary.push(format!("内嵌版本戳: {}", st.display_short()));
            }
            if let Some(img) = &outcome.image_path {
                summary.push(format!("输出镜像: {}", img.display()));
            }
            if let Some(audit) = &outcome.image_audit {
                summary.push(format!("镜像 SHA-256: {}", audit.sha256));
                summary.push(format!(
                    "离线体检: {}",
                    if audit.ready_to_flash { "通过" } else { "未通过" }
                ));
            }
            if let Ok(repo_st) = inspect_source(&src, &root_after, &branch_after, false) {
                let _ = tx.send(BgMessage::RepoInspectDone(Ok(repo_st)));
            }
            let _ = tx.send(BgMessage::BuildOutcomeReady(outcome));
            Ok(summary)
        }) {
            Ok(()) => {
                self.toast_error = None;
                self.toast_info = Some("已开始编译最新固件，可在下方查看实时进度".into());
            }
            Err(e) => self.toast_error = Some(e),
        }
    }

    /// 硬件模式下若开启「自动扫描相机 IP」，在进入 Wi-Fi 通道且未发现相机时自动周期扫描。
    fn tick_auto_wifi_scan(&mut self) {
        if self.app_mode != AppMode::Hardware
            || !self.wifi_auto_scan
            || self.wifi_scanning
            || self.runner.is_running()
        {
            return;
        }
        let on_wifi_context = (self.nav == NavPage::Wizard && self.transport == TransportKind::Wifi)
            || self.nav == NavPage::BackupRescue;
        if !on_wifi_context {
            return;
        }
        let should_scan = match self.wifi_last_scan {
            None => true,
            Some(t) => self.wifi_candidates.is_empty() && t.elapsed() >= Duration::from_secs(6),
        };
        if should_scan {
            self.trigger_wifi_scan();
        }
    }

    fn trigger_audit(&mut self) {
        let trimmed = self.selected_image_path.trim().to_string();
        if trimmed.is_empty() {
            return;
        }
        self.audit_seq = self.audit_seq.wrapping_add(1);
        let seq = self.audit_seq;
        self.audit_loading = true;
        self.audit_result = None;
        self.diff_result = None;
        self.diff_error = None;
        let tx = self.bg_tx.clone();
        let cache = default_cache_dir(&self.work_root);
        std::thread::spawn(move || {
            let res = audit_image(&PathBuf::from(trimmed), &cache);
            let _ = tx.send(BgMessage::AuditDone(seq, res));
        });
    }

    fn trigger_diff(&mut self) {
        let img = self.selected_image_path.trim().to_string();
        let base = self.base_image_path.trim().to_string();
        if img.is_empty() || base.is_empty() {
            self.diff_error = Some("请先同时选择目标镜像与差量基准镜像".into());
            return;
        }
        self.diff_loading = true;
        self.diff_error = None;
        let chunk_kb = self.chunk_kb;
        let cache = default_cache_dir(&self.work_root);
        let tx = self.bg_tx.clone();
        std::thread::spawn(move || {
            let res = compute_diff_preview(&PathBuf::from(img), &PathBuf::from(base), chunk_kb, &cache);
            let _ = tx.send(BgMessage::DiffDone(res));
        });
    }

    fn trigger_refresh_system(&mut self) {
        let root = self.work_root.clone();
        let tx = self.bg_tx.clone();
        let is_hw = self.app_mode == AppMode::Hardware;
        if is_hw {
            if self.driver_refreshing { return; }
            self.driver_refreshing = true;
        }
        std::thread::spawn(move || {
            let backups = inspect_local_backups(&root);
            if is_hw {
                let usb = probe_usb_presence();
                let serials = list_serial_ports();
                let drivers = inspect_camera_usb_drivers();
                let _ = tx.send(BgMessage::SystemRefreshed {
                    usb,
                    serials,
                    backups,
                    drivers,
                });
            } else {
                let _ = tx.send(BgMessage::BackupOnlyRefreshed(backups));
            }
        });
    }

    fn start_driver_install_job(&mut self, force_redownload: bool) {
        let root = self.work_root.clone();
        match self.runner.start("driver_install", "local", true, move |sink| {
            download_and_launch_driver_tool(&root, force_redownload, &sink)
        }) {
            Ok(()) => {
                self.toast_error = None;
                self.toast_info = Some(if force_redownload {
                    "正在重新下载并更新官方 Zadig 驱动工具...".into()
                } else {
                    "正在准备并启动官方 Zadig (WinUSB) 驱动安装工具...".into()
                });
            }
            Err(e) => self.toast_error = Some(e),
        }
    }

    #[cfg(target_os = "windows")]
    fn start_restore_usbstor_job(&mut self) {
        match self.runner.start("driver_restore", "local", false, move |sink| {
            restore_stock_storage_driver(&sink)
        }) {
            Ok(()) => {
                self.toast_error = None;
                self.toast_info = Some("正在请求管理员权限恢复 054C:0D95 原厂存储驱动 (USBSTOR)...".into());
            }
            Err(e) => self.toast_error = Some(e),
        }
    }

    fn trigger_driver_refresh(&mut self, ctx: &egui::Context) {
        if self.app_mode != AppMode::Hardware || self.driver_refreshing {
            return;
        }
        self.driver_refreshing = true;
        let tx = self.bg_tx.clone();
        let ctx_clone = ctx.clone();
        std::thread::spawn(move || {
            let usb = probe_usb_presence();
            let drivers = inspect_camera_usb_drivers();
            let checked_at = chrono::Local::now().format("%H:%M:%S").to_string();
            let _ = tx.send(BgMessage::DriverRefreshDone {
                usb,
                drivers,
                checked_at,
            });
            ctx_clone.request_repaint();
        });
    }

    fn draw_usb_driver_panel(&mut self, ui: &mut Ui, p: &Palette, compact: bool) {
        if self.app_mode != AppMode::Hardware {
            ui.label("离线模式不枚举 USB 设备。请切换到硬件模式后查看驱动。");
            return;
        }
        let running = self.runner.is_running();
        // 首次展示驱动面板时自动做一次只读系统驱动检测（不打开相机）
        if self.usb_drivers_checked_at.is_none() && !self.driver_refreshing {
            self.trigger_driver_refresh(ui.ctx());
        }

        // 判断当前通道对应的核心驱动是否已安装就绪
        let current_mode_ready = if !self.usb_drivers.is_empty() {
            match self.transport {
                TransportKind::Fastboot => self
                    .usb_drivers
                    .iter()
                    .any(|d| d.vid_pid == "18D1:4EE0" && d.status == DriverStatusKind::Ready),
                TransportKind::UsbJiritsu => {
                    let msc_ok = self
                        .usb_drivers
                        .iter()
                        .any(|d| d.vid_pid == "054C:0D95" && d.status == DriverStatusKind::Ready);
                    let svc_ok = self
                        .usb_drivers
                        .iter()
                        .any(|d| d.vid_pid == "054C:0336" && d.status == DriverStatusKind::Ready);
                    msc_ok && svc_ok
                }
                TransportKind::Wifi => true,
            }
        } else {
            false
        };
        let has_wrong_mode = self
            .usb_drivers
            .iter()
            .any(|d| d.status == DriverStatusKind::WrongCameraMode);
        let need_winusb = !current_mode_ready
            && self
                .usb_drivers
                .iter()
                .any(|d| d.status == DriverStatusKind::NeedWinUsb);

        let (frame_fill, frame_stroke, title_col) = if has_wrong_mode {
            (p.danger_tint, p.danger, p.danger)
        } else if need_winusb {
            (p.warn_tint, p.warn, p.warn)
        } else if current_mode_ready {
            (p.success_tint, p.success, p.success)
        } else {
            (p.surface_muted, p.line, p.text)
        };

        egui::Frame::new()
            .fill(frame_fill)
            .stroke(Stroke::new(1.0_f32, frame_stroke))
            .corner_radius(CornerRadius::same(8))
            .inner_margin(Margin::symmetric(12, 9))
            .show(ui, |ui| {
                ui.set_width(ui.available_width());
                ui.horizontal(|ui| {
                    let header = if current_mode_ready && !has_wrong_mode {
                        "✓ WinUSB 驱动已安装就绪（下次直接打开即可使用，无需重复安装）"
                    } else {
                        "USB 驱动快速安装与切换助手（WinUSB / 原厂存储）"
                    };
                    ui.label(
                        RichText::new(header)
                            .size(12.5)
                            .strong()
                            .color(title_col),
                    );
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        let btn_lbl = if self.driver_refreshing {
                            "检测中..."
                        } else {
                            "刷新驱动状态"
                        };
                        if ui
                            .add_enabled(!self.driver_refreshing, ghost_btn(btn_lbl, p))
                            .clicked()
                        {
                            self.trigger_driver_refresh(ui.ctx());
                        }
                        if self.driver_refreshing {
                            ui.spinner();
                        }
                    });
                });

                if !self.usb_drivers.is_empty() {
                    ui.add_space(4.0);
                    for d in &self.usb_drivers {
                        let col = match d.status {
                            DriverStatusKind::Ready => p.success,
                            DriverStatusKind::NeedWinUsb => p.warn,
                            DriverStatusKind::WrongCameraMode => p.danger,
                            DriverStatusKind::InfoOnly | DriverStatusKind::NotInstalled => {
                                p.text_muted
                            }
                        };
                        let online_tag = if d.online { "在线" } else { "离线" };
                        status_dot(
                            ui,
                            col,
                            &format!(
                                "{} [{}] · {} · 驱动: {} — {}",
                                d.vid_pid, online_tag, d.role, d.driver_name, d.hint
                            ),
                            col,
                        );
                    }
                    if let Some(ts) = &self.usb_drivers_checked_at {
                        ui.label(
                            RichText::new(format!(
                                "最近检测时间：{ts}（包含实时在线、Windows 注册表与 Driver Store 驱动包）"
                            ))
                            .size(11.0)
                            .color(p.text_muted),
                        );
                    }
                } else if !compact {
                    ui.label(
                        RichText::new("正在检测本机已安装的 ZV-E10 / Fastboot USB 驱动...")
                            .size(11.5)
                            .color(p.text_muted),
                    );
                }

                let mut trigger_install: Option<bool> = None;
                let mut trigger_restore = false;
                let mut trigger_devmgmt = false;

                let draw_actions = |ui: &mut Ui,
                                    trigger_install: &mut Option<bool>,
                                    trigger_restore: &mut bool,
                                    trigger_devmgmt: &mut bool| {
                    ui.horizontal_wrapped(|ui| {
                        let install_lbl = if cfg!(target_os = "windows") {
                            "一键下载并启动 Zadig (安装 WinUSB)"
                        } else if cfg!(target_os = "linux") {
                            "生成 Linux udev 权限规则"
                        } else {
                            "查看 macOS USB 权限指引"
                        };
                        let btn = if current_mode_ready {
                            ghost_btn(install_lbl, p)
                        } else {
                            primary_btn(install_lbl, p)
                        };
                        if ui.add_enabled(!running, btn).clicked() {
                            *trigger_install = Some(false);
                        }
                        #[cfg(target_os = "windows")]
                        {
                            if ui.add_enabled(!running, ghost_btn("更新 Zadig", p)).clicked() {
                                *trigger_install = Some(true);
                            }
                            if ui
                                .add_enabled(!running, ghost_btn("恢复原厂存储驱动 (USBSTOR)", p))
                                .clicked()
                            {
                                *trigger_restore = true;
                            }
                            if ui.add(ghost_btn("打开设备管理器", p)).clicked() {
                                *trigger_devmgmt = true;
                            }
                        }
                    });
                };

                ui.add_space(6.0);
                if compact && current_mode_ready && !has_wrong_mode {
                    egui::CollapsingHeader::new(
                        RichText::new("驱动维护（重新打开 Zadig / 更新 / 恢复原厂存储驱动）")
                            .size(11.5)
                            .color(p.text_sub),
                    )
                    .id_salt("driver_maint_compact")
                    .show(ui, |ui| {
                        ui.add_space(4.0);
                        draw_actions(
                            ui,
                            &mut trigger_install,
                            &mut trigger_restore,
                            &mut trigger_devmgmt,
                        );
                    });
                } else {
                    draw_actions(
                        ui,
                        &mut trigger_install,
                        &mut trigger_restore,
                        &mut trigger_devmgmt,
                    );
                }

                if let Some(force) = trigger_install {
                    self.start_driver_install_job(force);
                }
                #[cfg(target_os = "windows")]
                {
                    if trigger_restore {
                        self.start_restore_usbstor_job();
                    }
                    if trigger_devmgmt {
                        if let Err(e) = open_device_manager() {
                            self.toast_error = Some(e);
                        }
                    }
                }
                #[cfg(not(target_os = "windows"))]
                let _ = (trigger_restore, trigger_devmgmt);

                let snap = self.runner.snapshot();
                if matches!(snap.kind.as_str(), "driver_install" | "driver_restore")
                    && snap.state != JobState::Idle
                {
                    ui.add_space(6.0);
                    ui.horizontal(|ui| {
                        if snap.state == JobState::Running {
                            ui.spinner();
                        }
                        ui.label(RichText::new(&snap.message).size(11.5).color(p.text_sub));
                    });
                    if let Some(err) = &snap.error {
                        ui.label(RichText::new(err).size(11.5).color(p.danger));
                    }
                    for line in &snap.summary_lines {
                        ui.label(RichText::new(format!("· {line}")).size(11.5).color(p.text_sub));
                    }
                }
            });
    }

    fn trigger_probe(&mut self) {
        if self.app_mode != AppMode::Hardware {
            self.toast_error = Some("当前处于离线模式，请先在右上角切换至「硬件模式」".into());
            return;
        }
        self.probe_loading = true;
        let transport = self.transport;
        let root = self.work_root.clone();
        let ip = self.wifi_ip.clone();
        let port = self.wifi_port;
        let tx = self.bg_tx.clone();
        std::thread::spawn(move || {
            let res = match transport {
                TransportKind::Fastboot => FastbootTransport::new(root).probe(),
                TransportKind::Wifi => WifiFlashTransport::new(root).probe(&ip, port),
                TransportKind::UsbJiritsu => UsbJiritsuTransport::new(root).probe(),
            };
            let _ = tx.send(BgMessage::ProbeDone(res));
        });
    }

    fn trigger_wifi_scan(&mut self) {
        if self.app_mode != AppMode::Hardware {
            self.toast_error = Some("离线模式已禁止局域网扫描，请先切换至「硬件模式」".into());
            return;
        }
        if self.wifi_scanning {
            return;
        }
        self.wifi_scanning = true;
        let subnet = if self.wifi_custom_subnet.trim().is_empty() {
            None
        } else {
            Some(self.wifi_custom_subnet.trim().to_string())
        };
        let port = self.wifi_port;
        let tx = self.bg_tx.clone();
        std::thread::spawn(move || {
            let found = scan_wifi_agents(subnet.as_deref(), port, 280);
            let _ = tx.send(BgMessage::WifiScanDone(found));
        });
    }

    fn flash_settings(&self) -> String {
        format!("{:?}", (self.transport, self.flash_mode, &self.selected_image_path,
            &self.base_image_path, self.chunk_kb, self.reset_progress, &self.wifi_ip,
            self.wifi_port, self.wifi_auto_reset_fuse, self.audit_result.as_ref().map(|a| &a.sha256)))
    }

    fn preview_ready(&self, snap: &JobSnapshot) -> bool {
        snap.kind == "flash" && snap.dry_run && snap.state == JobState::Succeeded
            && snap.preview_plan.is_some() && self.preview_settings.as_ref() == Some(&self.flash_settings())
    }

    fn confirm_device(&mut self, modal: PendingModal) {
        self.legacy_a5_digest.clear();
        if self.app_mode != AppMode::Hardware || self.runner.is_running() || self.probe_loading {
            self.toast_error = Some("请进入硬件模式并等待当前操作完成".into());
            return;
        }
        self.confirmed_target = if matches!(modal, PendingModal::ConfirmFlash) && self.transport == TransportKind::Wifi {
            Some(format!("{}:{}", self.wifi_ip, self.wifi_port))
        } else {
            let fastboot = !matches!(modal, PendingModal::ConfirmDeployPreload | PendingModal::ConfirmResetJiritsuWorkspace);
            match crate::transports::usb_target(fastboot) {
                Ok(Some(d)) => Some(crate::transports::usb_identity(&d)),
                Ok(None) => { self.toast_error = Some("未找到目标相机，无法确认".into()); return; }
                Err(e) => { self.toast_error = Some(e); return; }
            }
        };
        self.modal = Some(modal);
    }

    fn start_flash_job(&mut self, dry_run: bool) {
        if !dry_run && self.app_mode != AppMode::Hardware {
            self.toast_error = Some("离线模式下仅允许零写入预演".into());
            return;
        }
        let Some(audit) = self.audit_result.clone() else {
            self.toast_error = Some("请先完成镜像体检".into());
            return;
        };
        if !audit.ready_to_flash {
            self.toast_error = Some("镜像体检未通过，禁止继续".into());
            return;
        }
        let diff_from = if self.flash_mode == FlashMode::Diff {
            if self.base_image_path.trim().is_empty() {
                self.toast_error = Some("差量模式必须先选择基准镜像".into());
                return;
            }
            Some(PathBuf::from(self.base_image_path.trim()))
        } else {
            None
        };

        let root = self.work_root.clone();
        let transport = self.transport;
        let image_path = PathBuf::from(self.selected_image_path.trim());
        let chunk_kb = self.chunk_kb;
        let snap = self.runner.snapshot();
        if !dry_run && (!self.preview_ready(&snap) || self.confirmed_target.is_none()
            || validate_safety_ack(&self.ack, false).is_err() || self.probe_loading) {
            self.toast_error = Some("请重新预演并确认当前设备".into());
            return;
        }
        let target = self.confirmed_target.clone().unwrap_or_default();
        let preview_plan = if dry_run { None } else { snap.preview_plan };
        let settings = self.flash_settings();
        let reset_progress = self.reset_progress;
        let expected_sha256 = audit.sha256;
        let wifi_ip = self.wifi_ip.clone();
        let wifi_port = self.wifi_port;
        let auto_reset_fuse = self.wifi_auto_reset_fuse;

        let res = self.runner.start("flash", transport.as_str(), dry_run, move |sink| {
            match transport {
                TransportKind::Fastboot => {
                    let params = FastbootFlashParams {
                        image_path,
                        diff_from,
                        chunk_kb,
                        preview_plan,
                        dry_run,
                        reset_progress,
                        expected_sha256,
                    };
                    FastbootTransport::bound(root, target).flash_with_client(&params, None, &sink)
                }
                TransportKind::Wifi => {
                    let params = WifiFlashParams {
                        ip: wifi_ip,
                        port: wifi_port,
                        image_path,
                        diff_from,
                        chunk_kb,
                        preview_plan,
                        dry_run,
                        reset_progress,
                        expected_sha256,
                        auto_reset_fuse,
                    };
                    WifiFlashTransport::new(root).flash_image(&params, &sink)
                }
                TransportKind::UsbJiritsu => Err("USB 开机模式不可直接刷写 /usr".into()),
            }
        });

        match res {
            Ok(()) => {
                self.toast_error = None;
                self.preview_settings = dry_run.then_some(settings);
                self.toast_info = Some(if dry_run {
                    "已运行零写入预演".into()
                } else {
                    "正式刷写已启动，期间请保持连接与供电".into()
                });
                if !dry_run {
                    self.wizard_step = 3;
                }
            }
            Err(e) => self.toast_error = Some(e),
        }
    }

    fn handle_dropped_files(&mut self, ctx: &egui::Context) {
        let dropped: Vec<PathBuf> = ctx.input(|i| {
            i.raw
                .dropped_files
                .iter()
                .filter_map(|f| f.path.clone())
                .collect()
        });
        if let Some(path) = dropped.into_iter().next() {
            self.selected_image_path = path.to_string_lossy().to_string();
            self.nav = NavPage::Wizard;
            self.wizard_step = 1;
            self.trigger_audit();
        }
    }

    fn draw_topbar(&mut self, ui: &mut Ui, p: &Palette) {
        let running = self.runner.is_running();
        ui.horizontal(|ui| {
            draw_minimal_logo(ui, p);
            ui.label(RichText::new("Astra Flasher").size(15.0).strong().color(p.text));
            ui.label(
                RichText::new(format!("{BUILD_CHANNEL_LABEL} {APP_VERSION}"))
                    .size(11.0)
                    .color(if BUILD_CHANNEL == "RELEASE" { p.success } else { p.text_muted }),
            );

            ui.add_space(28.0);
            if nav_tab(ui, "刷写", self.nav == NavPage::Wizard, p) {
                self.nav = NavPage::Wizard;
            }
            if nav_tab(ui, "编译固件", self.nav == NavPage::Build, p) {
                self.nav = NavPage::Build;
                if self.tool_env.is_none() && !self.tool_env_loading {
                    self.trigger_detect_tool_env();
                }
                if self.repo_status.is_none() && !self.repo_checking {
                    self.trigger_inspect_repo(false);
                }
            }
            if nav_tab(ui, "备份与救砖", self.nav == NavPage::BackupRescue, p) {
                self.nav = NavPage::BackupRescue;
            }
            if nav_tab(ui, "日志", self.nav == NavPage::Logs, p) {
                self.nav = NavPage::Logs;
            }

            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let theme_text = match self.theme {
                    ThemeMode::Light => "深色",
                    ThemeMode::Dark => "浅色",
                };
                if ui.add(ghost_btn(theme_text, p)).clicked() {
                    self.theme = match self.theme {
                        ThemeMode::Light => ThemeMode::Dark,
                        ThemeMode::Dark => ThemeMode::Light,
                    };
                }

                if ui.add(ghost_btn("使用说明", p)).clicked() {
                    self.guide_tab = GuideTab::Manual;
                    self.help_modal_open = true;
                }

                // 轻盈的 离线 / 硬件 分段胶囊
                egui::Frame::new()
                    .fill(p.surface_muted)
                    .corner_radius(CornerRadius::same(8))
                    .inner_margin(Margin::same(2))
                    .show(ui, |ui| {
                        ui.horizontal(|ui| {
                            ui.spacing_mut().item_spacing.x = 2.0;
                            let off = self.app_mode == AppMode::Offline;
                            let off_btn = egui::Button::new(
                                RichText::new("离线")
                                    .size(12.0)
                                    .color(if off { p.text } else { p.text_muted }),
                            )
                            .fill(if off { p.surface } else { Color32::TRANSPARENT })
                            .stroke(if off { Stroke::new(1.0_f32, p.line) } else { Stroke::NONE })
                            .corner_radius(CornerRadius::same(6));
                            if ui.add_enabled(!running && !self.probe_loading && !self.driver_refreshing && !self.wifi_scanning, off_btn).clicked() && !off {
                                self.app_mode = AppMode::Offline;
                                self.modal = None;
                                self.confirmed_target = None;
                                self.ack = SafetyAck::default();
                                self.probe_result = None;
                                self.wifi_candidates.clear();
                                self.wifi_last_scan = None;
                            }

                            let hw = self.app_mode == AppMode::Hardware;
                            let hw_btn = egui::Button::new(
                                RichText::new("硬件")
                                    .size(12.0)
                                    .color(if hw { Color32::WHITE } else { p.text_muted }),
                            )
                            .fill(if hw { p.accent } else { Color32::TRANSPARENT })
                            .stroke(Stroke::NONE)
                            .corner_radius(CornerRadius::same(6));
                            if ui.add_enabled(!running, hw_btn).clicked() && !hw {
                                self.modal = Some(PendingModal::EnableHardware);
                            }
                        });
                    });
            });
        });
    }

    /// 安全外链按钮：
    /// - 左键通过 egui 原生 ShellExecuteW / open / xdg-open 打开浏览器（绝不触发 explorer.exe 0xc0000142）
    /// - 右键直接复制链接到剪贴板（若用户现有 Edge 以管理员权限运行导致提权弹窗，右键复制即可零摩擦粘贴访问）
    fn external_link(&mut self, ui: &mut Ui, label: &str, url: &str, color: Color32, size: f32) {
        let btn = egui::Button::new(RichText::new(label).size(size).color(color).underline())
            .frame(false);
        let resp = ui
            .add(btn)
            .on_hover_text(format!("{url}\n左键在浏览器打开 · 右键复制网址"));
        if resp.clicked() {
            ui.ctx().open_url(egui::OpenUrl::new_tab(url));
            ui.ctx().copy_text(url.to_string());
            self.toast_error = None;
            self.toast_info = Some(format!(
                "已调用默认浏览器打开并同步复制网址：{url}"
            ));
        } else if resp.secondary_clicked() {
            ui.ctx().copy_text(url.to_string());
            self.toast_error = None;
            self.toast_info = Some(format!("已复制网址到剪贴板：{url}"));
        }
    }

    /// 直观展示 GitHub 固件版本跳转链接与最近更新说明列表（软件内直接可见，点击跳转对应 commit / compare 页面）。
    fn draw_github_changelog_box(&mut self, ui: &mut Ui, st: &RepoStatus, p: &Palette) {
        let repo_web = github_repo_web_url(st.remote_url.as_deref());
        let branch = if st.branch.trim().is_empty() {
            self.build_branch.trim().to_string()
        } else {
            st.branch.trim().to_string()
        };
        let branch = if branch.is_empty() {
            "dev".to_string()
        } else {
            branch
        };

        ui.add_space(8.0);
        ui.horizontal_wrapped(|ui| {
            ui.label(RichText::new("快捷查看：").size(11.5).color(p.text_muted));
            self.external_link(
                ui,
                &format!("分支 {branch} 更新日志"),
                &format!("{repo_web}/commits/{branch}"),
                p.accent,
                11.5,
            );
            if let Some(rsha) = st.remote_sha.as_deref().and_then(clean_git_sha_for_url) {
                ui.label(RichText::new("·").color(p.line_strong));
                self.external_link(
                    ui,
                    &format!("最新提交 {rsha} 详情"),
                    &format!("{repo_web}/commit/{rsha}"),
                    p.accent,
                    11.5,
                );
                // 若存在本地旧提交或相机当前版本，提供一键直达两版差异对比页
                let base_sha = self
                    .probe_result
                    .as_ref()
                    .and_then(|pr| pr.camera_astra_stamp.as_ref())
                    .and_then(|s| s.git_sha.as_deref())
                    .and_then(clean_git_sha_for_url)
                    .or_else(|| clean_git_sha_for_url(&st.head_sha));
                if let Some(bsha) = base_sha {
                    if bsha != rsha {
                        ui.label(RichText::new("·").color(p.line_strong));
                        self.external_link(
                            ui,
                            &format!("查看 {bsha} → {rsha} 变更对比"),
                            &format!("{repo_web}/compare/{bsha}...{rsha}"),
                            p.accent,
                            11.5,
                        );
                    }
                }
            }
            ui.label(RichText::new("·").color(p.line_strong));
            self.external_link(
                ui,
                "版本更新说明 (CHANGELOG)",
                &format!("{repo_web}/blob/{branch}/CHANGELOG.md"),
                p.accent,
                11.5,
            );
            ui.label(RichText::new("·").color(p.line_strong));
            self.external_link(
                ui,
                "GitHub Releases",
                &format!("{repo_web}/releases"),
                p.text_sub,
                11.5,
            );
        });

        if !st.recent_commits.is_empty() {
            ui.add_space(6.0);
            egui::Frame::new()
                .fill(p.surface_muted)
                .corner_radius(CornerRadius::same(8))
                .inner_margin(Margin::symmetric(12, 8))
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.add(
                        egui::Label::new(
                            RichText::new(format!(
                                "最近固件与软件更新说明（{branch} 分支 · 左键跳 GitHub，右键复制网址）"
                            ))
                            .size(11.5)
                            .color(p.text_muted),
                        )
                        .wrap(),
                    );
                    ui.add_space(4.0);
                    for c in st.recent_commits.iter().take(6) {
                        ui.horizontal(|ui| {
                            let url = format!("{repo_web}/commit/{}", c.sha);
                            self.external_link(ui, &c.sha, &url, p.accent, 11.5);
                            if !c.date.is_empty() {
                                ui.label(
                                    RichText::new(&c.date)
                                        .monospace()
                                        .size(11.0)
                                        .color(p.text_muted),
                                );
                            }
                            ui.add(
                                egui::Label::new(
                                    RichText::new(&c.subject).size(11.5).color(p.text_sub),
                                )
                                .truncate(),
                            )
                            .on_hover_text(&c.subject);
                        });
                    }
                });
        }
    }

    fn draw_footer(&mut self, ui: &mut Ui, p: &Palette) {
        ui.horizontal(|ui| {
            let bk_col = if self.backup_overview.complete_factory_ready {
                p.success
            } else {
                p.warn
            };
            let bk_txt = if self.backup_overview.complete_factory_ready {
                "原厂备份已核验"
            } else {
                "默认目录未发现完整原厂备份"
            };
            status_dot(ui, bk_col, bk_txt, p.text_sub);

            ui.label(RichText::new("·").color(p.line_strong));
            ui.label(
                RichText::new("仅写 nflasha15 · WBI1 硬锁 · 零专有固件")
                    .size(11.5)
                    .color(p.text_muted),
            );
            ui.label(RichText::new("·").color(p.line_strong));
            self.external_link(ui, "GitHub 开源项目", PROJECT_URL, p.text_sub, 11.5);

            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if self.app_mode == AppMode::Hardware {
                    if let Some(first) = self.wifi_candidates.first() {
                        status_dot(
                            ui,
                            p.success,
                            &format!("相机 Wi-Fi {}", first.ip),
                            p.text_sub,
                        );
                    } else if self.usb_presence.fastboot_present {
                        status_dot(ui, p.success, "Fastboot 已连接", p.text_sub);
                    } else if self.wifi_scanning {
                        ui.label(RichText::new("正在自动扫描局域网相机...").size(11.5).color(p.text_muted));
                    } else {
                        status_dot(ui, p.text_muted, "等待相机连接", p.text_muted);
                    }
                } else {
                    status_dot(ui, p.text_muted, "离线安全模式", p.text_muted);
                }
            });
        });
    }

    fn draw_wizard(&mut self, ui: &mut Ui, p: &Palette) {
        let connected_ok = self.probe_result.as_ref().is_some_and(|r| r.connected)
            || (self.transport == TransportKind::Fastboot && self.usb_presence.fastboot_present)
            || (self.transport == TransportKind::Wifi && !self.wifi_candidates.is_empty());
        let audit_ok = self.audit_result.as_ref().is_some_and(|a| a.ready_to_flash)
            && (self.flash_mode == FlashMode::Full || !self.base_image_path.trim().is_empty());
        let snap = self.runner.snapshot();
        let preview_done = self.preview_ready(&snap);
        let flash_done = !snap.dry_run && snap.kind == "flash" && snap.state == JobState::Succeeded;

        if let Some(step) = draw_light_stepper(
            ui,
            self.wizard_step,
            [connected_ok, audit_ok, preview_done, flash_done],
            p,
        ) {
            self.wizard_step = step;
        }
        ui.add_space(18.0);

        match self.wizard_step {
            0 => self.draw_step_connect(ui, p),
            1 => self.draw_step_image(ui, p),
            2 => self.draw_step_preview(ui, p),
            _ => self.draw_step_execute(ui, p),
        }
    }

    fn draw_step_connect(&mut self, ui: &mut Ui, p: &Palette) {
        let hw = self.app_mode == AppMode::Hardware;
        let running = self.runner.is_running();

        surface_card(p).show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.label(RichText::new("连接相机").size(18.0).strong());
                    ui.label(
                        RichText::new("先选择连接方式并确认相机在线；也可跳过此步，仅在离线模式下体检与预演镜像。")
                            .size(12.5)
                            .color(p.text_sub),
                    );
                });
            });
            ui.add_space(14.0);

            if !hw {
                ui.horizontal(|ui| {
                    soft_notice(
                        ui,
                        "当前处于离线安全模式，不会主动访问 USB 或扫描局域网。",
                        p.text_sub,
                        p.surface_muted,
                    );
                });
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    if ui.add_enabled(!running, primary_btn("启用硬件模式并连接相机", p)).clicked() {
                        self.modal = Some(PendingModal::EnableHardware);
                    }
                    if ui.add(ghost_btn("暂不连接，先离线选镜像", p)).clicked() {
                        self.wizard_step = 1;
                    }
                });
                ui.add_space(14.0);
                subtle_divider(ui, p);
                ui.add_space(12.0);
            }

            ui.columns(3, |cols| {
                for (i, (kind, title, sub)) in [
                    (
                        TransportKind::Fastboot,
                        "有线 Fastboot",
                        "18D1:4EE0 · 稳定高速 · 刷写与救砖首选",
                    ),
                    (
                        TransportKind::Wifi,
                        "Wi-Fi 无线",
                        "TCP 7777 · 自动扫描局域网相机 IP",
                    ),
                    (
                        TransportKind::UsbJiritsu,
                        "USB 开机模式",
                        "054C:0D95 · 仅探测/备份/推送 Agent",
                    ),
                ]
                .into_iter()
                .enumerate()
                {
                    let active = self.transport == kind;
                    let frame = egui::Frame::new()
                        .fill(if active { p.accent_tint } else { p.surface_muted })
                        .stroke(Stroke::new(
                            if active { 1.4_f32 } else { 1.0_f32 },
                            if active { p.accent } else { p.line },
                        ))
                        .corner_radius(CornerRadius::same(10))
                        .inner_margin(Margin::same(12));
                    let resp = frame
                        .show(&mut cols[i], |ui| {
                            ui.set_width(ui.available_width());
                            ui.label(
                                RichText::new(title)
                                    .size(13.5)
                                    .color(if active { p.accent } else { p.text })
                                    .strong(),
                            );
                            ui.add_space(3.0);
                            ui.label(RichText::new(sub).size(11.0).color(p.text_sub));
                        })
                        .response
                        .interact(egui::Sense::click());
                    if resp.clicked() {
                        self.transport = kind;
                        self.probe_result = None;
                        if kind == TransportKind::Wifi && hw && self.wifi_auto_scan {
                            self.wifi_last_scan = None;
                        }
                    }
                }
            });

            ui.add_space(14.0);
            subtle_divider(ui, p);
            ui.add_space(12.0);

            match self.transport {
                TransportKind::Fastboot => {
                    ui.horizontal(|ui| {
                        let col = if self.usb_presence.fastboot_present {
                            p.success
                        } else {
                            p.text_muted
                        };
                        let txt = if !hw {
                            "USB 检测已暂停（离线安全模式）".to_string()
                        } else if self.usb_presence.fastboot_present {
                            format!("检测到 Fastboot 设备：{}", self.usb_presence.fastboot_desc)
                        } else {
                            "未检测到 18D1:4EE0，请先用 Pico 注入 stage1 并确认 WinUSB 驱动".into()
                        };
                        status_dot(ui, col, &txt, p.text_sub);
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            if ui
                                .add_enabled(hw && !self.probe_loading && !running, primary_btn("连接并探测", p))
                                .clicked()
                            {
                                self.trigger_probe();
                            }
                            if ui.add_enabled(hw && !running, ghost_btn("刷新 USB", p)).clicked() {
                                self.trigger_refresh_system();
                            }
                            if self.probe_loading {
                                ui.spinner();
                            }
                        });
                    });

                    // 在第 1 步直接提供 Pico stage1 注入入口，免去来回切换标签页
                    ui.add_space(10.0);
                    egui::Frame::new()
                        .fill(p.surface_muted)
                        .corner_radius(CornerRadius::same(8))
                        .inner_margin(Margin::symmetric(12, 9))
                        .show(ui, |ui| {
                            ui.set_width(ui.available_width());
                            ui.horizontal_wrapped(|ui| {
                                ui.label(RichText::new("Pico stage1 注入").size(12.5).strong());
                                egui::ComboBox::from_id_salt("pico_port_step1")
                                    .selected_text(if self.selected_pico_port.is_empty() {
                                        "未检测到串口".to_string()
                                    } else {
                                        self.selected_pico_port.clone()
                                    })
                                    .show_ui(ui, |ui| {
                                        for sp in &self.serial_ports {
                                            let lbl = if sp.is_pico_candidate {
                                                format!("{} · Pico ({})", sp.port, sp.description)
                                            } else {
                                                format!("{} ({})", sp.port, sp.description)
                                            };
                                            ui.selectable_value(
                                                &mut self.selected_pico_port,
                                                sp.port.clone(),
                                                lbl,
                                            );
                                        }
                                    });
                                ui.label(RichText::new("秒").size(12.0).color(p.text_sub));
                                ui.add(egui::DragValue::new(&mut self.pico_duration).range(5..=120));
                                ui.checkbox(&mut self.pico_no_reset, "跳过复位");
                                if ui
                                    .add_enabled(hw && !running, ghost_btn("注入 stage1 进入 Fastboot", p))
                                    .clicked()
                                {
                                    let port = self.selected_pico_port.clone();
                                    let dur = self.pico_duration;
                                    let nr = self.pico_no_reset;
                                    if let Err(e) = self.runner.start("pico_inject", "fastboot", false, move |sink| {
                                        run_pico_inject(&port, dur, nr, &sink)
                                    }) {
                                        self.toast_error = Some(e);
                                    }
                                }
                            });
                            let snap = self.runner.snapshot();
                            if snap.kind == "pico_inject" && snap.state != JobState::Idle {
                                ui.add_space(6.0);
                                ui.horizontal(|ui| {
                                    if snap.state == JobState::Running {
                                        ui.spinner();
                                    }
                                    ui.label(RichText::new(&snap.message).size(11.5).color(p.text_sub));
                                    if snap.state == JobState::Running {
                                        if ui.add(danger_btn("中止", p)).clicked() {
                                            self.runner.request_cancel();
                                        }
                                    } else if snap.state == JobState::Succeeded {
                                        if ui.add(ghost_btn("刷新并探测 Fastboot", p)).clicked() {
                                            self.trigger_refresh_system();
                                            self.trigger_probe();
                                        }
                                    }
                                });
                                if let Some(err) = &snap.error {
                                    ui.label(RichText::new(err).size(11.5).color(p.danger));
                                }
                            }
                        });
                }
                TransportKind::Wifi => {
                    ui.horizontal(|ui| {
                        ui.label(RichText::new("相机 IP 自动发现").size(13.0).strong());
                        ui.add_space(8.0);
                        ui.checkbox(&mut self.wifi_auto_scan, "自动扫描局域网");
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            if ui
                                .add_enabled(hw && !self.probe_loading && !running, primary_btn("连接并探测", p))
                                .clicked()
                            {
                                self.trigger_probe();
                            }
                            if ui
                                .add_enabled(hw && !self.wifi_scanning, ghost_btn("重新扫描", p))
                                .clicked()
                            {
                                self.trigger_wifi_scan();
                            }
                            if self.wifi_scanning || self.probe_loading {
                                ui.spinner();
                            }
                        });
                    });

                    ui.add_space(8.0);
                    if hw && !self.wifi_candidates.is_empty() {
                        ui.horizontal_wrapped(|ui| {
                            for c in self.wifi_candidates.clone() {
                                let selected = self.wifi_ip == c.ip && self.wifi_port == c.port;
                                let lbl = format!(
                                    "{}:{} · {:.1}ms ({})",
                                    c.ip, c.port, c.latency_ms, c.source
                                );
                                let btn = egui::Button::new(
                                    RichText::new(lbl)
                                        .size(12.0)
                                        .color(if selected { p.success } else { p.text }),
                                )
                                .fill(if selected { p.success_tint } else { p.surface_muted })
                                .stroke(Stroke::new(
                                    1.0_f32,
                                    if selected { p.success } else { p.line },
                                ))
                                .corner_radius(CornerRadius::same(7));
                                if ui.add(btn).clicked() {
                                    self.wifi_ip = c.ip;
                                    self.wifi_port = c.port;
                                    self.wifi_ip_edited_by_user = true;
                                }
                            }
                        });
                        ui.add_space(8.0);
                    } else if hw && self.wifi_scanning {
                        ui.label(
                            RichText::new("正在并发扫描本机多网卡与 ARP 邻居，发现后将自动填入相机 IP...")
                                .size(12.0)
                                .color(p.text_muted),
                        );
                        ui.add_space(6.0);
                    } else if hw && self.wifi_last_scan.is_some() {
                        ui.label(
                            RichText::new("暂未发现运行 TCP 7777 的相机，自动扫描每 6 秒重试；也可直接输入 IP。")
                                .size(12.0)
                                .color(p.text_muted),
                        );
                        ui.add_space(6.0);
                    }

                    ui.horizontal(|ui| {
                        ui.label(RichText::new("目标 IP").size(12.5).color(p.text_sub));
                        let resp = ui.add(
                            egui::TextEdit::singleline(&mut self.wifi_ip)
                                .hint_text("192.168.122.1")
                                .desired_width(170.0),
                        );
                        if resp.changed() {
                            self.wifi_ip_edited_by_user = true;
                        }
                        ui.label(RichText::new("端口").size(12.5).color(p.text_sub));
                        ui.add(egui::DragValue::new(&mut self.wifi_port).range(1..=65535));
                    });
                }
                TransportKind::UsbJiritsu => {
                    ui.horizontal(|ui| {
                        let col = if self.usb_presence.msc_present || self.usb_presence.svc_present {
                            p.success
                        } else {
                            p.text_muted
                        };
                        let txt = if !hw {
                            "USB 检测已暂停（离线安全模式）".to_string()
                        } else {
                            self.usb_presence.usb_note.clone()
                        };
                        status_dot(ui, col, &txt, p.text_sub);
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            if ui
                                .add_enabled(hw && !self.probe_loading && !running, primary_btn("连接并探测", p))
                                .clicked()
                            {
                                self.trigger_probe();
                            }
                            if ui.add(ghost_btn("前往备份与部署 Agent", p)).clicked() {
                                self.nav = NavPage::BackupRescue;
                            }
                            if self.probe_loading {
                                ui.spinner();
                            }
                        });
                    });
                    ui.add_space(6.0);
                    ui.label(
                        RichText::new("注：USB 开机模式已支持 2.02/2.03 探测、备份、清熔断与推送 Wi-Fi Agent；刷写 /usr 请使用 Fastboot 或 Wi-Fi。")
                            .size(11.5)
                            .color(p.text_muted),
                    );
                }
            }

            if matches!(
                self.transport,
                TransportKind::Fastboot | TransportKind::UsbJiritsu
            ) {
                ui.add_space(10.0);
                self.draw_usb_driver_panel(ui, p, true);
            }

            if let Some(probe) = self.probe_result.clone() {
                ui.add_space(14.0);
                subtle_divider(ui, p);
                ui.add_space(10.0);
                if probe.connected {
                    status_dot(
                        ui,
                        p.success,
                        &format!("已连接相机 · {} ({})", probe.identity, probe.address),
                        p.success,
                    );
                    if probe.camera_fw_version.is_some() || probe.camera_astra_stamp.is_some() {
                        ui.add_space(6.0);
                    }
                    if let Some(fw) = &probe.camera_fw_version {
                        kv_row(ui, "机身系统固件", fw, p.text, true, p);
                    }
                    if let Some(st) = &probe.camera_astra_stamp.clone() {
                        kv_row(ui, "相机当前 Astra", &st.display_short(), p.accent, true, p);
                        if let Some(clean_sha) = st.git_sha.as_deref().and_then(clean_git_sha_for_url) {
                            ui.horizontal(|ui| {
                                ui.label(RichText::new("对应固件说明：").size(11.5).color(p.text_muted));
                                self.external_link(
                                    ui,
                                    &format!("查看提交 {clean_sha} 更新说明"),
                                    &format!("{PROJECT_URL}/commit/{clean_sha}"),
                                    p.accent,
                                    11.5,
                                );
                            });
                        }
                    }
                } else {
                    status_dot(ui, p.danger, "连接失败", p.danger);
                }
                if let Some(err) = &probe.error {
                    ui.add_space(4.0);
                    soft_notice(ui, err, p.danger, p.danger_tint);
                }
                for note in &probe.notes {
                    ui.label(RichText::new(format!("· {note}")).size(12.0).color(p.text_sub));
                }
            }

            ui.add_space(18.0);
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let next_lbl = if self.probe_result.as_ref().is_some_and(|r| r.connected) {
                    "下一步：选择镜像"
                } else {
                    "下一步：选择镜像（可稍后连接）"
                };
                if ui.add(primary_btn(next_lbl, p)).clicked() {
                    if self.transport == TransportKind::UsbJiritsu {
                        self.transport = TransportKind::Fastboot;
                    }
                    self.wizard_step = 1;
                }
            });
        });
    }

    fn draw_step_image(&mut self, ui: &mut Ui, p: &Palette) {
        surface_card(p).show(ui, |ui| {
            ui.label(RichText::new("选择固件镜像与写入策略").size(18.0).strong());
            ui.label(
                RichText::new("选择自编译的 nflasha15 (.bin) 或发布包 (.zip)，工具将自动完成离线体检。")
                    .size(12.5)
                    .color(p.text_sub),
            );
            ui.add_space(14.0);

            let drop_title = if self.selected_image_path.trim().is_empty() {
                "点击选择镜像文件，或直接将 .bin / .zip 拖入窗口"
            } else {
                "点击更换镜像，或拖入新文件覆盖"
            };
            let drop_sub = if self.selected_image_path.trim().is_empty() {
                "支持 300 MiB nflasha15 原始镜像与含 SHA256SUMS 的发布包"
            } else {
                self.selected_image_path.as_str()
            };
            if draw_drop_zone(ui, drop_title, drop_sub, p) {
                if let Some(file) = rfd::FileDialog::new()
                    .add_filter("Astra 镜像 (.bin / .zip)", &["bin", "zip"])
                    .pick_file()
                {
                    self.selected_image_path = file.to_string_lossy().to_string();
                    self.trigger_audit();
                }
            }

            if !self.local_images.is_empty() {
                ui.add_space(12.0);
                ui.horizontal(|ui| {
                    ui.label(RichText::new("本机发现的镜像").size(12.0).color(p.text_muted));
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui
                            .add(egui::Button::new(RichText::new("重新扫描").size(11.5).color(p.text_sub)).frame(false))
                            .clicked()
                        {
                            self.local_images = scan_local_images(&self.work_root);
                        }
                    });
                });
                ui.add_space(4.0);
                ScrollArea::horizontal().max_height(34.0).show(ui, |ui| {
                    ui.horizontal(|ui| {
                        let items = self.local_images.clone();
                        for entry in items.iter().take(8) {
                            let active = self.selected_image_path == entry.path.to_string_lossy();
                            let btn = egui::Button::new(
                                RichText::new(&entry.name)
                                    .size(12.0)
                                    .color(if active { p.accent } else { p.text_sub }),
                            )
                            .fill(if active { p.accent_tint } else { p.surface_muted })
                            .stroke(if active {
                                Stroke::new(1.0_f32, p.accent)
                            } else {
                                Stroke::NONE
                            })
                            .corner_radius(CornerRadius::same(7));
                            if ui.add(btn).clicked() {
                                self.selected_image_path = entry.path.to_string_lossy().to_string();
                                self.trigger_audit();
                            }
                        }
                    });
                });
            }

            if self.audit_loading {
                ui.add_space(16.0);
                subtle_divider(ui, p);
                ui.add_space(12.0);
                ui.horizontal(|ui| {
                    ui.spinner();
                    ui.label(RichText::new("正在计算 300 MiB SHA-256 并校验 ext2 内部文件...").color(p.text_sub));
                });
            } else if let Some(audit) = self.audit_result.clone() {
                ui.add_space(16.0);
                subtle_divider(ui, p);
                ui.add_space(12.0);

                ui.horizontal(|ui| {
                    if audit.ready_to_flash {
                        status_dot(ui, p.success, "离线体检通过", p.success);
                    } else {
                        status_dot(ui, p.danger, "体检未通过（已禁止刷写）", p.danger);
                    }
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui
                            .add(egui::Button::new(RichText::new("复制 SHA-256").size(11.5).color(p.text_sub)).frame(false))
                            .clicked()
                        {
                            ui.ctx().copy_text(audit.sha256.clone());
                            self.toast_info = Some("已复制镜像完整 SHA-256".into());
                        }
                    });
                });

                ui.add_space(8.0);
                kv_row(
                    ui,
                    "分区容量",
                    &human_size(audit.size_bytes),
                    if audit.size_ok { p.text } else { p.danger },
                    true,
                    p,
                );
                if let Some(sb) = &audit.superblock {
                    let sb_txt = if sb.valid_ext2 {
                        format!(
                            "有效 (0xEF53 · 剩余 {})",
                            human_size((sb.free_blocks as u64) * (sb.block_size as u64))
                        )
                    } else {
                        format!("无效 (0x{:04X})", sb.magic)
                    };
                    kv_row(
                        ui,
                        "ext2 文件系统",
                        &sb_txt,
                        if sb.valid_ext2 { p.text } else { p.danger },
                        false,
                        p,
                    );
                }
                let short_sha = if audit.sha256.len() > 24 {
                    format!(
                        "{} … {}",
                        &audit.sha256[..14],
                        &audit.sha256[audit.sha256.len() - 10..]
                    )
                } else {
                    audit.sha256.clone()
                };
                kv_row(ui, "SHA-256 摘要", &short_sha, p.text_sub, true, p);
                if let Some(stamp) = &audit.astra_stamp {
                    kv_row(ui, "镜像 Astra 版本", &stamp.display_short(), p.accent, true, p);
                    let img_clean_sha = stamp.git_sha.as_deref().and_then(clean_git_sha_for_url);
                    let cam_clean_sha = self
                        .probe_result
                        .as_ref()
                        .and_then(|pr| pr.camera_astra_stamp.as_ref())
                        .and_then(|s| s.git_sha.as_deref())
                        .and_then(clean_git_sha_for_url);
                    if let Some(cam_stamp) = self
                        .probe_result
                        .as_ref()
                        .and_then(|pr| pr.camera_astra_stamp.as_ref())
                    {
                        let (cmp_txt, cmp_col) = compare_stamps(cam_stamp, stamp, p);
                        kv_row(ui, "版本对比（相机 → 镜像）", &cmp_txt, cmp_col, true, p);
                    }
                    if img_clean_sha.is_some() {
                        ui.horizontal_wrapped(|ui| {
                            if let Some(isha) = &img_clean_sha {
                                self.external_link(
                                    ui,
                                    &format!("查看 {isha} 更新说明"),
                                    &format!("{PROJECT_URL}/commit/{isha}"),
                                    p.accent,
                                    11.5,
                                );
                            }
                            if let (Some(csha), Some(isha)) = (&cam_clean_sha, &img_clean_sha) {
                                if csha != isha {
                                    ui.label(RichText::new("·").color(p.line_strong));
                                    self.external_link(
                                        ui,
                                        &format!("查看 {csha} → {isha} 完整变更"),
                                        &format!("{PROJECT_URL}/compare/{csha}...{isha}"),
                                        p.accent,
                                        11.5,
                                    );
                                }
                            }
                        });
                    }
                } else if audit.is_factory_image {
                    kv_row(ui, "镜像类型", "已知原厂镜像", p.text_sub, false, p);
                }
                if let Some(matched) = audit.sha256sums_match {
                    kv_row(
                        ui,
                        "SHA256SUMS 清单",
                        if matched { "校验一致" } else { "校验不匹配" },
                        if matched { p.success } else { p.danger },
                        false,
                        p,
                    );
                }

                for err in &audit.errors {
                    ui.add_space(6.0);
                    soft_notice(ui, err, p.danger, p.danger_tint);
                }

                ui.add_space(6.0);
                egui::CollapsingHeader::new(
                    RichText::new("查看内部 ELF 审计明细与提示").size(12.0).color(p.text_sub),
                )
                .show(ui, |ui| {
                    ui.add_space(4.0);
                    for f in &audit.internal_files {
                        let val = if f.exists {
                            format!(
                                "{} · {}…",
                                human_size(f.size),
                                f.sha256
                                    .as_deref()
                                    .map(|s| &s[..10.min(s.len())])
                                    .unwrap_or("-")
                            )
                        } else {
                            "缺失".into()
                        };
                        kv_row(
                            ui,
                            &f.path,
                            &val,
                            if f.exists { p.text_sub } else { p.danger },
                            true,
                            p,
                        );
                    }
                    for w in &audit.warnings {
                        ui.add_space(4.0);
                        ui.label(RichText::new(format!("提示：{w}")).size(11.5).color(p.text_muted));
                    }
                });
            }

            ui.add_space(14.0);
            subtle_divider(ui, p);
            ui.add_space(12.0);

            ui.horizontal(|ui| {
                ui.label(RichText::new("写入方式").size(13.0).strong());
                ui.add_space(8.0);
                ui.selectable_value(&mut self.flash_mode, FlashMode::Full, "全量写入 (300 MiB)");
                ui.selectable_value(&mut self.flash_mode, FlashMode::Diff, "差量写入（仅写变更块）");
            });

            if self.flash_mode == FlashMode::Diff {
                ui.add_space(10.0);
                ui.horizontal(|ui| {
                    ui.add(
                        egui::TextEdit::singleline(&mut self.base_image_path)
                            .hint_text("选择与相机当前分区一致的基准 .bin / .zip ...")
                            .desired_width((ui.available_width() - 185.0).max(160.0)),
                    );
                    if ui.add(ghost_btn("选择基准", p)).clicked() {
                        if let Some(f) = rfd::FileDialog::new()
                            .add_filter("基准镜像 (.bin / .zip)", &["bin", "zip"])
                            .pick_file()
                        {
                            self.base_image_path = f.to_string_lossy().to_string();
                            self.trigger_diff();
                        }
                    }
                    if ui.add(ghost_btn("计算差量", p)).clicked() {
                        self.trigger_diff();
                    }
                });
                if self.diff_loading {
                    ui.horizontal(|ui| {
                        ui.spinner();
                        ui.label(RichText::new("正在计算 300 MiB 区块差异...").color(p.text_sub));
                    });
                }
                if let Some(err) = &self.diff_error {
                    ui.add_space(4.0);
                    soft_notice(ui, err, p.danger, p.danger_tint);
                }
                if let Some(diff) = &self.diff_result {
                    ui.add_space(8.0);
                    kv_row(
                        ui,
                        "变更区块",
                        &format!(
                            "{} / {} 块（{}）",
                            diff.changed_chunks,
                            diff.total_chunks,
                            human_size(diff.changed_bytes)
                        ),
                        p.accent,
                        true,
                        p,
                    );
                    kv_row(
                        ui,
                        "参考传输耗时",
                        &format!(
                            "Fastboot {} · Wi-Fi {}",
                            format_duration(diff.est_fastboot_sec),
                            format_duration(diff.est_wifi_sec)
                        ),
                        p.text_sub,
                        false,
                        p,
                    );
                }
            }

            ui.add_space(10.0);
            egui::CollapsingHeader::new(
                RichText::new("高级参数（默认已采用安全推荐配置）").size(12.0).color(p.text_sub),
            )
            .show(ui, |ui| {
                ui.add_space(6.0);
                ui.horizontal(|ui| {
                    ui.label(RichText::new("分块大小").size(12.0).color(p.text_sub));
                    for kb in [64u32, 128, 256, 512, 1024] {
                        ui.selectable_value(&mut self.chunk_kb, kb, format!("{kb} KiB"));
                    }
                });
                ui.label("正式刷写必须先预演，写后自动回读校验。");
                ui.checkbox(&mut self.reset_progress, "忽略历史断点，重新规划写入");
                if self.transport == TransportKind::Wifi {
                    ui.checkbox(&mut self.wifi_auto_reset_fuse, "Wi-Fi 写前自动清零 fail_v2 熔断计数");
                    ui.horizontal(|ui| {
                        ui.label(RichText::new("指定扫描网段（可选）").size(12.0).color(p.text_sub));
                        ui.add(
                            egui::TextEdit::singleline(&mut self.wifi_custom_subnet)
                                .hint_text("留空则自动扫全网卡+ARP，例如 192.168.100.0/24")
                                .desired_width(280.0),
                        );
                    });
                }
            });

            let ready = self.audit_result.as_ref().is_some_and(|a| a.ready_to_flash);
            ui.add_space(18.0);
            ui.horizontal(|ui| {
                if ui.add(ghost_btn("上一步：连接相机", p)).clicked() {
                    self.wizard_step = 0;
                }
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.add_enabled(ready, primary_btn("下一步：预演核对", p)).clicked() {
                        self.wizard_step = 2;
                    }
                });
            });
        });
    }

    fn draw_step_preview(&mut self, ui: &mut Ui, p: &Palette) {
        let running = self.runner.is_running();
        let snap = self.runner.snapshot();

        surface_card(p).show(ui, |ui| {
            ui.label(RichText::new("预演与设备核对").size(18.0).strong());
            ui.label(
                RichText::new("正式写入前可先零写入预演确认分片与耗时；硬件模式下可顺带探测相机遥测。")
                    .size(12.5)
                    .color(p.text_sub),
            );
            ui.add_space(14.0);

            if let Some(a) = &self.audit_result {
                kv_row(
                    ui,
                    "目标镜像",
                    a.path.file_name().and_then(|n| n.to_str()).unwrap_or("-"),
                    p.text,
                    false,
                    p,
                );
                let short = if a.sha256.len() > 20 {
                    format!("{}…{}", &a.sha256[..12], &a.sha256[a.sha256.len() - 8..])
                } else {
                    a.sha256.clone()
                };
                kv_row(ui, "镜像 SHA-256", &short, p.text_sub, true, p);
                if let Some(stamp) = &a.astra_stamp {
                    kv_row(ui, "镜像 Astra 版本", &stamp.display_short(), p.accent, true, p);
                    if let Some(cam_stamp) = self
                        .probe_result
                        .as_ref()
                        .and_then(|pr| pr.camera_astra_stamp.as_ref())
                    {
                        let (cmp_txt, cmp_col) = compare_stamps(cam_stamp, stamp, p);
                        kv_row(ui, "版本对比（相机 → 镜像）", &cmp_txt, cmp_col, true, p);
                    }
                }
            }
            let ch_desc = match self.transport {
                TransportKind::Fastboot => "有线 Fastboot (18D1:4EE0)".into(),
                TransportKind::Wifi => format!("Wi-Fi ({}:{})", self.wifi_ip, self.wifi_port),
                TransportKind::UsbJiritsu => "USB 开机模式".into(),
            };
            kv_row(ui, "传输通道", &ch_desc, p.text, false, p);
            kv_row(
                ui,
                "写后校验",
                "强制开启", p.success,
                false,
                p,
            );

            if !self.backup_overview.complete_factory_ready {
                ui.add_space(10.0);
                soft_notice(
                    ui,
                    "默认备份目录尚未核验到完整原厂 nflasha15 + nflasha5，请确保你已在其他位置妥善保存原厂备份。",
                    p.warn,
                    p.warn_tint,
                );
            }

            ui.add_space(14.0);
            ui.horizontal(|ui| {
                if ui.add_enabled(!running, primary_btn("运行零写入预演", p)).clicked() {
                    self.start_flash_job(true);
                }
                if ui
                    .add_enabled(
                        self.app_mode == AppMode::Hardware && !self.probe_loading && !running,
                        ghost_btn("探测相机状态", p),
                    )
                    .clicked()
                {
                    self.trigger_probe();
                }
                if self.probe_loading {
                    ui.spinner();
                }
            });

            if self.preview_ready(&snap) && !snap.summary_lines.is_empty() {
                ui.add_space(16.0);
                subtle_divider(ui, p);
                ui.add_space(12.0);
                status_dot(ui, p.success, "离线预演结果（零写入）", p.success);
                ui.add_space(6.0);
                for line in &snap.summary_lines {
                    ui.label(RichText::new(line).size(12.0).color(p.text_sub).monospace());
                }
                if !snap.block_states.is_empty() {
                    ui.add_space(8.0);
                    draw_slim_heatmap(ui, &snap.block_states, p);
                }
            }

            if let Some(probe) = self.probe_result.clone() {
                ui.add_space(14.0);
                subtle_divider(ui, p);
                ui.add_space(12.0);
                if probe.connected {
                    status_dot(ui, p.success, &format!("相机在线 · {}", probe.identity), p.success);
                } else {
                    status_dot(ui, p.danger, "未连接到相机", p.danger);
                }
                if let Some(err) = &probe.error {
                    ui.add_space(4.0);
                    ui.label(RichText::new(err).size(12.0).color(p.danger));
                }
                for note in &probe.notes {
                    ui.label(RichText::new(format!("· {note}")).size(12.0).color(p.text_sub));
                }
            }

            ui.add_space(18.0);
            ui.horizontal(|ui| {
                if ui.add(ghost_btn("上一步", p)).clicked() {
                    self.wizard_step = 1;
                }
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.add(primary_btn("下一步：执行刷写", p)).clicked() {
                        self.wizard_step = 3;
                    }
                });
            });
        });
    }

    fn draw_step_execute(&mut self, ui: &mut Ui, p: &Palette) {
        let snap = self.runner.snapshot();
        let running = snap.state == JobState::Running;
        let can_real = self.app_mode == AppMode::Hardware
            && !running && !self.probe_loading && self.preview_ready(&snap)
            && self.audit_result.as_ref().is_some_and(|a| a.ready_to_flash);

        surface_card(p).show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.label(RichText::new("执行刷写").size(18.0).strong());
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let (col, txt) = match snap.state {
                        JobState::Idle => (p.text_muted, "就绪"),
                        JobState::Running => (p.accent, "执行中"),
                        JobState::Succeeded => (p.success, "已完成"),
                        JobState::Failed => (p.danger, "失败"),
                        JobState::Cancelled => (p.warn, "已中止"),
                    };
                    status_dot(ui, col, txt, col);
                });
            });

            if self.app_mode == AppMode::Offline {
                ui.add_space(10.0);
                soft_notice(
                    ui,
                    "当前处于离线安全模式，仅支持零写入预演。如需真实写入，请先切换右上角为「硬件」。",
                    p.text_sub,
                    p.surface_muted,
                );
            }

            ui.add_space(20.0);
            ui.vertical_centered(|ui| {
                ui.label(
                    RichText::new(format!("{:.1}%", snap.progress_pct))
                        .size(36.0)
                        .monospace()
                        .strong()
                        .color(if snap.state == JobState::Succeeded {
                            p.success
                        } else {
                            p.text
                        }),
                );
                ui.label(RichText::new(&snap.message).size(13.0).color(p.text_sub));
            });

            ui.add_space(12.0);
            let frac = (snap.progress_pct / 100.0).clamp(0.0, 1.0);
            ui.add(egui::ProgressBar::new(frac).desired_height(8.0));

            if !snap.block_states.is_empty() {
                ui.add_space(8.0);
                draw_slim_heatmap(ui, &snap.block_states, p);
            }

            ui.add_space(10.0);
            ui.horizontal(|ui| {
                ui.label(
                    RichText::new(format!(
                        "速度 {:.2} MB/s  ·  已用 {}  ·  剩余 {}",
                        snap.speed_mbps,
                        format_duration(snap.elapsed_sec),
                        format_duration(snap.eta_sec)
                    ))
                    .size(12.0)
                    .color(p.text_muted)
                    .monospace(),
                );
            });

            if let Some(err) = &snap.error {
                ui.add_space(12.0);
                soft_notice(ui, err, p.danger, p.danger_tint);
            }

            if !snap.summary_lines.is_empty() {
                ui.add_space(12.0);
                subtle_divider(ui, p);
                ui.add_space(10.0);
                for line in &snap.summary_lines {
                    ui.label(RichText::new(line).size(12.0).color(p.text_sub).monospace());
                }
            }

            if !snap.dry_run && snap.state == JobState::Succeeded && snap.kind == "flash" {
                ui.add_space(14.0);
                egui::Frame::new()
                    .fill(p.warn_tint)
                    .stroke(Stroke::new(1.0_f32, p.warn))
                    .corner_radius(CornerRadius::same(10))
                    .inner_margin(Margin::symmetric(14, 12))
                    .show(ui, |ui| {
                        ui.label(
                            RichText::new("⚠ 刷机完成后的重要提醒：请清除 WBI1（nflasha5）分区头前 512 字节")
                                .size(13.5)
                                .strong()
                                .color(p.warn),
                        );
                        ui.add_space(4.0);
                        ui.label(
                            RichText::new("为避免相机原有暖启动快照（WBI1）与刚刷入的 /usr 固件不匹配导致无法冷启动或系统异常，请在重启进入新固件前清除 nflasha5 分区头前 512 字节（清零后下次开机将走冷启动，后续可随时用原厂备份恢复）。")
                                .size(12.0)
                                .color(p.text),
                        );
                        ui.add_space(10.0);
                        let fastboot_ready =
                            snap.transport == "fastboot" || self.transport == TransportKind::Fastboot;
                        ui.horizontal_wrapped(|ui| {
                            if fastboot_ready {
                                if ui
                                    .add_enabled(
                                        self.app_mode == AppMode::Hardware && !running,
                                        primary_btn("立即清除 WBI1 前 512 字节（推荐）", p),
                                    )
                                    .clicked()
                                {
                                    self.ack = SafetyAck::default();
                                    self.confirm_device(PendingModal::ConfirmClearWbi);
                                }
                                if ui.add(ghost_btn("前往「备份与救砖」", p)).clicked() {
                                    self.nav = NavPage::BackupRescue;
                                }
                            } else {
                                if ui
                                    .add(primary_btn("前往「备份与救砖」清除 WBI1", p))
                                    .clicked()
                                {
                                    self.nav = NavPage::BackupRescue;
                                }
                                ui.label(
                                    RichText::new("（清除 WBI1 需进入有线 Fastboot 18D1:4EE0 后执行）")
                                        .size(11.5)
                                        .color(p.text_sub),
                                );
                            }
                        });
                    });
            } else if !snap.dry_run
                && snap.state == JobState::Succeeded
                && snap.kind == "clear_wbi"
            {
                ui.add_space(12.0);
                soft_notice(
                    ui,
                    "✓ 已完成 WBI1（nflasha5）分区头前 512 字节清零并回读校验，现在可以安全重启相机进入新固件。",
                    p.success,
                    p.success_tint,
                );
            }

            if !running && !self.preview_ready(&snap) {
                ui.label("正式刷写前，请先对当前镜像和设置运行零写入预演。");
            }
            ui.add_space(18.0);
            ui.horizontal(|ui| {
                if ui.add_enabled(!running, ghost_btn("上一步", p)).clicked() {
                    self.wizard_step = 2;
                }
                if ui.add_enabled(!running, ghost_btn("零写入预演", p)).clicked() {
                    self.start_flash_job(true);
                }
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if running {
                        if ui.add(danger_btn("请求中止", p)).clicked() {
                            if snap.dry_run {
                                self.runner.request_cancel();
                            } else {
                                self.modal = Some(PendingModal::ConfirmCancelWrite);
                            }
                        }
                    } else if ui
                        .add_enabled(can_real, primary_btn("开始正式刷入 nflasha15", p))
                        .clicked()
                    {
                        self.ack = SafetyAck::default();
                        self.confirm_device(PendingModal::ConfirmFlash);
                    }
                });
            });
        });
    }

    fn draw_build_page(&mut self, ui: &mut Ui, p: &Palette) {
        let running = self.runner.is_running();
        let snap = self.runner.snapshot();
        let is_build_job =
            snap.kind == "build_fw" || snap.kind == "git_pull" || snap.kind == "env_check";
        let classified = classify_build_source(&self.build_repo_dir);
        let is_git_source = matches!(
            classified,
            BuildSource::GitUrl { .. } | BuildSource::LocalDir(_)
        );
        let is_local_so = matches!(classified, BuildSource::LocalSo(_));

        surface_card(p).show(ui, |ui| {
            ui.label(RichText::new("拉取源码与一键编译固件").size(18.0).strong());
            ui.label(
                RichText::new("直接填写 GitHub 项目地址，或选择本地项目目录 / 源码压缩包 (.zip) / 已编译 .so 文件。")
                    .size(12.5)
                    .color(p.text_sub),
            );
            ui.add_space(14.0);

            // 1. 项目来源（GitHub 地址 或 本地目录 / 本地文件）
            ui.horizontal(|ui| {
                ui.label(RichText::new("项目来源").size(12.5).strong().color(p.text));
                ui.label(
                    RichText::new(format!("· {}", classified.kind_label()))
                        .size(11.5)
                        .color(p.accent),
                );
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui
                        .add_enabled(
                            !running,
                            egui::Button::new(
                                RichText::new("填本地工作区").size(11.5).color(p.text_sub),
                            )
                            .frame(false),
                        )
                        .clicked()
                    {
                        self.build_repo_dir = self.work_root.to_string_lossy().to_string();
                        self.repo_status = None;
                        self.repo_error = None;
                        self.trigger_inspect_repo(false);
                    }
                    ui.label(RichText::new("|").size(11.0).color(p.line_strong));
                    if ui
                        .add_enabled(
                            !running,
                            egui::Button::new(
                                RichText::new("填默认 GitHub 地址").size(11.5).color(p.accent),
                            )
                            .frame(false),
                        )
                        .clicked()
                    {
                        self.build_repo_dir = DEFAULT_REPO_URL.to_string();
                        self.repo_status = None;
                        self.repo_error = None;
                        self.trigger_inspect_repo(false);
                    }
                });
            });
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                let edit = ui.add(
                    egui::TextEdit::singleline(&mut self.build_repo_dir)
                        .hint_text("https://github.com/CokeeNetworks/ZVE10-AppFw 或本地目录 / .zip / .so")
                        .desired_width((ui.available_width() - 185.0).max(180.0)),
                );
                if edit.changed() {
                    if let BuildSource::GitUrl {
                        inferred_branch: Some(br),
                        ..
                    } = classify_build_source(&self.build_repo_dir)
                    {
                        self.build_branch = br;
                    }
                    self.repo_status = None;
                    self.repo_error = None;
                }
                if ui.add_enabled(!running, ghost_btn("选择目录", p)).clicked() {
                    if let Some(dir) = rfd::FileDialog::new().pick_folder() {
                        self.build_repo_dir = dir.to_string_lossy().to_string();
                        self.repo_status = None;
                        self.repo_error = None;
                        self.trigger_inspect_repo(false);
                    }
                }
                if ui.add_enabled(!running, ghost_btn("选择文件", p)).clicked() {
                    if let Some(file) = rfd::FileDialog::new()
                        .add_filter("源码包或编译产物 (.zip / .so)", &["zip", "so"])
                        .pick_file()
                    {
                        self.build_repo_dir = file.to_string_lossy().to_string();
                        if matches!(
                            classify_build_source(&self.build_repo_dir),
                            BuildSource::LocalSo(_)
                        ) && self.build_mode == BuildMode::FullProdImage
                        {
                            self.build_mode = BuildMode::IncrementalInject;
                        }
                        self.repo_status = None;
                        self.repo_error = None;
                        self.trigger_inspect_repo(false);
                    }
                }
            });

            if is_git_source {
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.label(RichText::new("目标分支").size(12.5).color(p.text_sub));
                    for preset in ["dev", "main"] {
                        let active = self.build_branch.trim() == preset;
                        let btn = egui::Button::new(
                            RichText::new(preset)
                                .size(12.0)
                                .color(if active { p.accent } else { p.text_sub }),
                        )
                        .fill(if active { p.accent_tint } else { p.surface_muted })
                        .stroke(if active {
                            Stroke::new(1.0_f32, p.accent)
                        } else {
                            Stroke::NONE
                        })
                        .corner_radius(CornerRadius::same(6));
                        if ui.add_enabled(!running, btn).clicked() {
                            self.build_branch = preset.to_string();
                        }
                    }
                    ui.add(
                        egui::TextEdit::singleline(&mut self.build_branch)
                            .hint_text("自定义分支名")
                            .desired_width(120.0),
                    );

                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui
                            .add_enabled(!running && !self.repo_checking, ghost_btn("仅拉取源码", p))
                            .clicked()
                        {
                            self.start_pull_only_job();
                        }
                        if ui
                            .add_enabled(!running && !self.repo_checking, ghost_btn("检查远端更新", p))
                            .clicked()
                        {
                            self.trigger_inspect_repo(true);
                        }
                        if self.repo_checking {
                            ui.spinner();
                        }
                    });
                });
            }

            if let Some(err) = &self.repo_error {
                ui.add_space(8.0);
                soft_notice(ui, err, p.danger, p.danger_tint);
            } else if let Some(st) = self.repo_status.clone() {
                ui.add_space(10.0);
                if st.is_local_file {
                    kv_row(ui, "来源类型", &st.source_kind, p.accent, false, p);
                    kv_row(
                        ui,
                        "文件大小",
                        &human_size(st.local_file_size),
                        p.text,
                        true,
                        p,
                    );
                    if let Some(sha) = &st.local_file_sha256 {
                        let short = if sha.len() > 24 {
                            format!("{} … {}", &sha[..14], &sha[sha.len() - 10..])
                        } else {
                            sha.clone()
                        };
                        kv_row(ui, "文件 SHA-256", &short, p.text_sub, true, p);
                    }
                    if let Some(stamp) = &st.local_so_stamp {
                        kv_row(ui, "内嵌 Astra 版本戳", &stamp.display_short(), p.accent, true, p);
                    }
                } else if st.is_git_repo {
                    if let Some(url) = &st.remote_url {
                        kv_row(ui, "远程仓库", url, p.text_sub, true, p);
                        kv_row(
                            ui,
                            "本地缓存目录",
                            &st.repo_dir.to_string_lossy(),
                            p.text_muted,
                            true,
                            p,
                        );
                    }
                    let head_txt = format!(
                        "{} @ {} ({})",
                        st.branch,
                        st.head_sha,
                        if st.head_date.is_empty() { "-" } else { &st.head_date }
                    );
                    kv_row(ui, "本地源码版本", &head_txt, p.text, true, p);
                    if !st.head_subject.is_empty() {
                        kv_row(ui, "最新提交说明", &st.head_subject, p.text_sub, false, p);
                    }
                    let wt_txt = if st.dirty {
                        format!("存在 {} 处未提交改动（拉取将被安全拦截）", st.dirty_count)
                    } else {
                        "工作区干净（可安全 pull --ff-only）".into()
                    };
                    kv_row(
                        ui,
                        "工作区状态",
                        &wt_txt,
                        if st.dirty { p.warn } else { p.success },
                        false,
                        p,
                    );
                    if let Some(rsha) = &st.remote_sha {
                        let (upd_txt, upd_col) = if st.behind > 0 {
                            (
                                format!(
                                    "发现新固件源码：远端 {}（落后 {} 个提交）",
                                    rsha, st.behind
                                ),
                                p.accent,
                            )
                        } else if st.ahead > 0 {
                            (
                                format!("本地领先远端 {} 个提交（远端 {}）", st.ahead, rsha),
                                p.text_sub,
                            )
                        } else {
                            (format!("已是最新（与远端 {} 一致）", rsha), p.success)
                        };
                        kv_row(ui, "远端更新对比", &upd_txt, upd_col, true, p);
                    }
                    if let Some(cam_stamp) = self
                        .probe_result
                        .as_ref()
                        .and_then(|pr| pr.camera_astra_stamp.as_ref())
                    {
                        let target_sha = st.remote_sha.as_deref().unwrap_or(&st.head_sha);
                        let cam_sha = cam_stamp.git_sha.as_deref().unwrap_or("未知");
                        let same = !target_sha.is_empty() && cam_sha.starts_with(target_sha);
                        let (txt, col) = if same {
                            (format!("相机已运行最新源码 ({cam_sha})"), p.success)
                        } else {
                            (
                                format!("相机 {cam_sha} → 仓库 {target_sha}（可编译升级）"),
                                p.accent,
                            )
                        };
                        kv_row(ui, "相机与源码对比", &txt, col, true, p);
                    }
                    if st.app_has_update {
                        if let Some(tag) = &st.app_latest_tag {
                            ui.add_space(4.0);
                            ui.horizontal(|ui| {
                                status_dot(
                                    ui,
                                    p.accent,
                                    &format!("发现更新的刷机软件发布标签：{tag}"),
                                    p.accent,
                                );
                                self.external_link(
                                    ui,
                                    "查看刷机软件发布说明",
                                    &format!("{PROJECT_URL}/releases/tag/{tag}"),
                                    p.accent,
                                    12.0,
                                );
                            });
                        }
                    }
                    self.draw_github_changelog_box(ui, &st, p);
                } else if st.remote_url.is_some() {
                    if let Some(rsha) = &st.remote_sha {
                        kv_row(
                            ui,
                            "GitHub 最新固件版本",
                            &format!("{} @ {}", st.branch, rsha),
                            p.accent,
                            true,
                            p,
                        );
                        if let Some(subj) = &st.remote_subject {
                            kv_row(ui, "最新更新说明", subj, p.text_sub, false, p);
                        }
                    } else {
                        soft_notice(
                            ui,
                            &format!(
                                "尚未在本地克隆此 GitHub 仓库：点击「检查远端更新」可先预览最新固件版本与更新说明，点击「一键拉取并编译」将自动克隆至 {}。",
                                st.repo_dir.display()
                            ),
                            p.text_sub,
                            p.surface_muted,
                        );
                    }
                    if st.app_has_update {
                        if let Some(tag) = &st.app_latest_tag {
                            ui.add_space(4.0);
                            ui.horizontal(|ui| {
                                status_dot(
                                    ui,
                                    p.accent,
                                    &format!("发现更新的刷机软件发布标签：{tag}"),
                                    p.accent,
                                );
                                self.external_link(
                                    ui,
                                    "查看刷机软件发布说明",
                                    &format!("{PROJECT_URL}/releases/tag/{tag}"),
                                    p.accent,
                                    12.0,
                                );
                            });
                        }
                    }
                    self.draw_github_changelog_box(ui, &st, p);
                } else if st.is_empty_dir || !st.exists {
                    soft_notice(
                        ui,
                        "所选目录为空或尚未创建：点击「仅拉取源码」或「一键编译」将自动从 GitHub 克隆仓库。",
                        p.text_sub,
                        p.surface_muted,
                    );
                } else {
                    soft_notice(
                        ui,
                        "所选目录非空且不是 Git 仓库，请改选已有项目目录、空目录，或直接填入 GitHub 地址。",
                        p.warn,
                        p.warn_tint,
                    );
                }
            }

            ui.add_space(16.0);
            subtle_divider(ui, p);
            ui.add_space(14.0);

            // 2. 编译模式选择
            ui.label(RichText::new("选择编译模式").size(15.0).strong());
            ui.add_space(8.0);
            ui.columns(3, |cols| {
                for (i, (mode, title, sub)) in [
                    (
                        BuildMode::IncrementalInject,
                        "增量注入底包 .bin",
                        "推荐 · 替换 .so 输出 300 MiB 可刷镜像",
                    ),
                    (
                        BuildMode::BootSoOnly,
                        "仅编译 appFwBoot_real.so",
                        "纯本机 uv · 无需 WSL 或 Linux",
                    ),
                    (
                        BuildMode::FullProdImage,
                        "从零完整组装",
                        "调用 build_prod_image.py（需 WSL + gen5）",
                    ),
                ]
                .into_iter()
                .enumerate()
                {
                    let active = self.build_mode == mode;
                    let frame = egui::Frame::new()
                        .fill(if active { p.accent_tint } else { p.surface_muted })
                        .stroke(Stroke::new(
                            if active { 1.4_f32 } else { 1.0_f32 },
                            if active { p.accent } else { p.line },
                        ))
                        .corner_radius(CornerRadius::same(10))
                        .inner_margin(Margin::same(11));
                    let resp = frame
                        .show(&mut cols[i], |ui| {
                            ui.set_width(ui.available_width());
                            ui.label(
                                RichText::new(title)
                                    .size(13.0)
                                    .color(if active { p.accent } else { p.text })
                                    .strong(),
                            );
                            ui.add_space(3.0);
                            ui.label(RichText::new(sub).size(11.0).color(p.text_sub));
                        })
                        .response
                        .interact(egui::Sense::click());
                    if resp.clicked() && !running {
                        self.build_mode = mode;
                    }
                }
            });

            if is_git_source {
                ui.add_space(10.0);
                ui.checkbox(
                    &mut self.build_pull_before,
                    "编译前自动拉取最新源码（git pull --ff-only；工作区有未提交改动时将自动拦截）",
                );
            }

            if self.build_mode == BuildMode::IncrementalInject {
                ui.add_space(10.0);
                ui.horizontal_wrapped(|ui| {
                    ui.label(RichText::new("本机 ext2 注入引擎").size(12.5).color(p.text_sub));
                    ui.selectable_value(
                        &mut self.build_inject_backend,
                        InjectBackend::BuiltinRust,
                        "内置原生引擎（免 WSL · 推荐）",
                    );
                    let debugfs_lbl = if cfg!(target_os = "windows") {
                        "本地 WSL (debugfs)"
                    } else {
                        "本地 debugfs (e2fsprogs)"
                    };
                    ui.selectable_value(
                        &mut self.build_inject_backend,
                        InjectBackend::LocalWsl,
                        debugfs_lbl,
                    );
                });

                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.label(RichText::new("300 MiB 底包").size(12.5).color(p.text_sub));
                    ui.add(
                        egui::TextEdit::singleline(&mut self.build_base_image)
                            .hint_text("选择本地已有 nflasha15 生产底包 .bin ...")
                            .desired_width((ui.available_width() - 100.0).max(160.0)),
                    );
                    if ui.add_enabled(!running, ghost_btn("选择底包", p)).clicked() {
                        if let Some(f) = rfd::FileDialog::new()
                            .add_filter("nflasha15 底包 (.bin)", &["bin"])
                            .pick_file()
                        {
                            self.build_base_image = f.to_string_lossy().to_string();
                        }
                    }
                });
            }

            ui.add_space(10.0);
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!running, ghost_btn("运行环境编译自检（实测 ARM 交叉编译）", p))
                    .clicked()
                {
                    self.start_env_self_check_job();
                }
                if let Some(rep) = &self.env_self_check {
                    let (col, lbl) = if rep.can_build_firmware {
                        (
                            p.success,
                            format!(
                                "自检通过 · {} ({:.1}s)",
                                rep.platform,
                                rep.elapsed_ms as f64 / 1000.0
                            ),
                        )
                    } else {
                        (p.danger, format!("存在缺失项 · {}", rep.platform))
                    };
                    status_dot(ui, col, &lbl, col);
                }
            });

            if let Some(rep) = self.env_self_check.clone() {
                ui.add_space(6.0);
                egui::Frame::new()
                    .fill(p.surface_muted)
                    .corner_radius(CornerRadius::same(8))
                    .inner_margin(Margin::symmetric(12, 8))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        for item in &rep.items {
                            let col = match item.level {
                                CheckLevel::Pass => p.success,
                                CheckLevel::Warn => p.warn,
                                CheckLevel::Fail => p.danger,
                            };
                            kv_row(ui, &item.name, &item.detail, col, false, p);
                            if let Some(hint) = &item.fix_hint {
                                ui.label(
                                    RichText::new(format!("   建议：{hint}"))
                                        .size(11.0)
                                        .color(p.text_muted),
                                );
                            }
                        }
                    });
            }

            ui.add_space(8.0);
            egui::CollapsingHeader::new(
                RichText::new("基础工具快速状态（git / uv / 可选 debugfs）")
                    .size(12.0)
                    .color(p.text_sub),
            )
            .show(ui, |ui| {
                ui.add_space(4.0);
                if self.tool_env_loading {
                    ui.horizontal(|ui| {
                        ui.spinner();
                        ui.label(RichText::new("正在检测本机工具链...").size(12.0).color(p.text_sub));
                    });
                } else if let Some(env) = &self.tool_env {
                    kv_row(
                        ui,
                        "git",
                        &env.git_ver,
                        if env.git_ok { p.success } else { p.danger },
                        true,
                        p,
                    );
                    kv_row(
                        ui,
                        "uv (Python + Zig 编译)",
                        &env.uv_ver,
                        if env.uv_ok { p.success } else { p.danger },
                        true,
                        p,
                    );
                    kv_row(
                        ui,
                        "本地 WSL（仅从零完整组装需要）",
                        &env.wsl_note,
                        if env.wsl_ok { p.success } else { p.text_muted },
                        false,
                        p,
                    );
                }
                ui.add_space(4.0);
                if ui.add_enabled(!self.tool_env_loading, ghost_btn("重新检测环境", p)).clicked() {
                    self.trigger_detect_tool_env();
                }
            });

            ui.add_space(16.0);
            ui.horizontal(|ui| {
                let primary_lbl = if is_local_so {
                    "校验并注入 300 MiB 底包"
                } else if is_git_source && self.build_pull_before {
                    "一键拉取并编译最新固件"
                } else {
                    "一键编译固件"
                };
                if ui.add_enabled(!running, primary_btn(primary_lbl, p)).clicked() {
                    self.start_build_firmware_job();
                }
                if running && is_build_job {
                    if ui.add(danger_btn("中止编译", p)).clicked() {
                        self.runner.request_cancel();
                    }
                    ui.spinner();
                    ui.label(RichText::new(&snap.message).size(12.5).color(p.text_sub));
                }
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.add(ghost_btn("查看完整日志", p)).clicked() {
                        self.nav = NavPage::Logs;
                    }
                });
            });

            if is_build_job && snap.state != JobState::Idle {
                ui.add_space(10.0);
                let frac = (snap.progress_pct / 100.0).clamp(0.0, 1.0);
                ui.add(egui::ProgressBar::new(frac).desired_height(6.0));
                if let Some(err) = &snap.error {
                    ui.add_space(8.0);
                    soft_notice(ui, err, p.danger, p.danger_tint);
                } else if !snap.logs.is_empty() {
                    ui.add_space(6.0);
                    let start = snap.logs.len().saturating_sub(6);
                    for line in &snap.logs[start..] {
                        ui.add(
                            egui::Label::new(
                                RichText::new(line).monospace().size(11.5).color(p.text_muted),
                            )
                            .truncate(),
                        )
                        .on_hover_text(line);
                    }
                }
            }

            // 3. 最近一次编译产物（核对后一键送去刷写）
            if let Some(outcome) = self.last_build_outcome.clone() {
                ui.add_space(18.0);
                subtle_divider(ui, p);
                ui.add_space(14.0);
                status_dot(
                    ui,
                    p.success,
                    &format!("编译产物已就绪 · git {}", outcome.git_sha),
                    p.success,
                );
                ui.add_space(8.0);
                let mode_label = match outcome.mode {
                    BuildMode::IncrementalInject => "增量注入底包 .bin",
                    BuildMode::BootSoOnly => "仅编译 appFwBoot_real.so",
                    BuildMode::FullProdImage => "从零完整组装",
                };
                kv_row(ui, "编译模式", mode_label, p.text_sub, false, p);
                kv_row(
                    ui,
                    "appFwBoot_real.so",
                    &outcome.so_path.to_string_lossy(),
                    p.text_sub,
                    true,
                    p,
                );
                let short_so = if outcome.so_sha256.len() > 24 {
                    format!(
                        "{} … {}",
                        &outcome.so_sha256[..14],
                        &outcome.so_sha256[outcome.so_sha256.len() - 10..]
                    )
                } else {
                    outcome.so_sha256.clone()
                };
                kv_row(ui, ".so SHA-256", &short_so, p.text_sub, true, p);
                if let Some(st) = &outcome.so_stamp {
                    kv_row(ui, "内嵌版本戳", &st.display_short(), p.accent, true, p);
                }

                if let (Some(img_path), Some(audit)) = (outcome.image_path, outcome.image_audit) {
                    kv_row(
                        ui,
                        "生成 300 MiB 镜像",
                        &img_path.to_string_lossy(),
                        p.text,
                        true,
                        p,
                    );
                    let short_img = if audit.sha256.len() > 24 {
                        format!(
                            "{} … {}",
                            &audit.sha256[..14],
                            &audit.sha256[audit.sha256.len() - 10..]
                        )
                    } else {
                        audit.sha256.clone()
                    };
                    kv_row(ui, "镜像 SHA-256", &short_img, p.text_sub, true, p);
                    kv_row(
                        ui,
                        "离线体检结果",
                        if audit.ready_to_flash {
                            "全部通过（ext2 + 5 项 ELF + .so 摘要一致）"
                        } else {
                            "未通过"
                        },
                        if audit.ready_to_flash { p.success } else { p.danger },
                        false,
                        p,
                    );

                    ui.add_space(12.0);
                    ui.horizontal_wrapped(|ui| {
                        let new_path_str = img_path.to_string_lossy().to_string();
                        if ui
                            .add_enabled(
                                audit.ready_to_flash,
                                primary_btn("核对无误 · 选用此固件包去刷写", p),
                            )
                            .clicked()
                        {
                            self.selected_image_path = new_path_str.clone();
                            self.audit_result = Some(audit.clone());
                            self.audit_loading = false;
                            self.diff_result = None;
                            self.diff_error = None;
                            self.nav = NavPage::Wizard;
                            self.wizard_step = 2;
                            self.toast_info = Some(format!(
                                "已载入新编译镜像 ({})，请核对预演后刷写",
                                outcome.git_sha
                            ));
                        }

                        let prev_selected = self.selected_image_path.trim().to_string();
                        if audit.ready_to_flash
                            && !prev_selected.is_empty()
                            && prev_selected != new_path_str
                        {
                            if ui.add(ghost_btn("以上一版镜像为基准差量刷写", p)).clicked() {
                                self.base_image_path = prev_selected;
                                self.selected_image_path = new_path_str;
                                self.audit_result = Some(audit);
                                self.audit_loading = false;
                                self.flash_mode = FlashMode::Diff;
                                self.nav = NavPage::Wizard;
                                self.wizard_step = 1;
                                self.trigger_diff();
                                self.toast_info = Some("已自动设为差量刷写并计算区块差异".into());
                            }
                        }
                    });
                }
            }
        });
    }

    fn draw_backup_rescue(&mut self, ui: &mut Ui, p: &Palette) {
        let hw = self.app_mode == AppMode::Hardware;
        let running = self.runner.is_running();
        let snap = self.runner.snapshot();

        if !hw {
            soft_notice(
                ui,
                "当前处于离线安全模式。切换右上角至「硬件」即可执行分区备份、Pico 注入、清熔断与救砖恢复。",
                p.text_sub,
                p.surface_muted,
            );
            ui.add_space(12.0);
        }

        if snap.state != JobState::Idle
            && snap.kind != "flash"
            && snap.kind != "build_fw"
            && snap.kind != "git_pull"
        {
            surface_card(p).show(ui, |ui| {
                ui.horizontal(|ui| {
                    let (col, lbl) = match snap.state {
                        JobState::Running => (p.accent, "维护任务执行中"),
                        JobState::Succeeded => (p.success, "维护任务已完成"),
                        JobState::Failed => (p.danger, "维护任务失败"),
                        JobState::Cancelled => (p.warn, "维护任务已中止"),
                        JobState::Idle => (p.text_muted, "就绪"),
                    };
                    status_dot(ui, col, &format!("{lbl} · {}", snap.message), col);
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui.add(ghost_btn("查看日志", p)).clicked() {
                            self.nav = NavPage::Logs;
                        }
                        if running {
                            if ui.add(danger_btn("中止", p)).clicked() {
                                self.runner.request_cancel();
                            }
                            ui.spinner();
                        }
                    });
                });
                if let Some(err) = &snap.error {
                    ui.add_space(6.0);
                    soft_notice(ui, err, p.danger, p.danger_tint);
                }
                for line in &snap.summary_lines {
                    ui.label(RichText::new(line).monospace().size(11.5).color(p.text_sub));
                }
            });
            ui.add_space(12.0);
        }

        surface_card(p).show(ui, |ui| {
            ui.label(RichText::new("原厂分区备份").size(16.0).strong());
            ui.label(
                RichText::new("自动防覆盖：若默认目录已有备份，将另存至 snapshot-* 子目录。")
                    .size(12.0)
                    .color(p.text_sub),
            );
            ui.add_space(10.0);
            ui.checkbox(&mut self.backup_include_wbi, "同时备份 nflasha5 (60 MiB WBI1 引导分区)");
            ui.add_space(8.0);
            ui.horizontal_wrapped(|ui| {
                if ui.add_enabled(hw && !running, primary_btn("Fastboot 备份", p)).clicked() {
                    let root = self.work_root.clone();
                    let inc = self.backup_include_wbi;
                    let _ = self.runner.start("backup", "fastboot", false, move |sink| {
                        FastbootTransport::new(root.clone())
                            .backup_partitions(&root.join("firmware").join("backup"), inc, &sink)
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("Wi-Fi 备份", p)).clicked() {
                    let root = self.work_root.clone();
                    let ip = self.wifi_ip.clone();
                    let port = self.wifi_port;
                    let inc = self.backup_include_wbi;
                    let _ = self.runner.start("backup", "wifi", false, move |sink| {
                        WifiFlashTransport::new(root.clone()).backup_partitions(
                            &ip,
                            port,
                            &root.join("firmware").join("backup"),
                            inc,
                            &sink,
                        )
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("USB 开机模式备份", p)).clicked() {
                    let root = self.work_root.clone();
                    let inc = self.backup_include_wbi;
                    let _ = self.runner.start("backup", "usb_jiritsu", false, move |sink| {
                        UsbJiritsuTransport::new(root.clone())
                            .backup_partitions(&root.join("firmware").join("backup"), inc, &sink)
                    });
                }
            });
            ui.add_space(8.0);
            ui.horizontal_wrapped(|ui| {
                ui.label(RichText::new("全分区完整备份（所有 nflasha* + SHA256SUMS）：").size(12.0).color(p.text_sub));
                if ui.add_enabled(hw && !running, ghost_btn("Fastboot 全分区备份", p)).clicked() {
                    let root = self.work_root.clone();
                    let _ = self.runner.start("backup_all", "fastboot", false, move |sink| {
                        FastbootTransport::new(root.clone())
                            .backup_all_partitions(&root.join("firmware").join("backup"), &sink)
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("Wi-Fi 全分区备份", p)).clicked() {
                    let root = self.work_root.clone();
                    let ip = self.wifi_ip.clone();
                    let port = self.wifi_port;
                    let _ = self.runner.start("backup_all", "wifi", false, move |sink| {
                        WifiFlashTransport::new(root.clone()).backup_all_partitions(
                            &ip,
                            port,
                            &root.join("firmware").join("backup"),
                            &sink,
                        )
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("USB 全分区备份", p)).clicked() {
                    let root = self.work_root.clone();
                    let _ = self.runner.start("backup_all", "usb_jiritsu", false, move |sink| {
                        UsbJiritsuTransport::new(root.clone())
                            .backup_all_partitions(&root.join("firmware").join("backup"), &sink)
                    });
                }
            });

            ui.add_space(18.0);
            subtle_divider(ui, p);
            ui.add_space(14.0);

            self.draw_usb_driver_panel(ui, p, false);

            ui.add_space(18.0);
            subtle_divider(ui, p);
            ui.add_space(14.0);

            ui.label(RichText::new("Pico 串口注入与相机维护").size(16.0).strong());
            ui.add_space(8.0);
            ui.horizontal(|ui| {
                ui.label(RichText::new("串口").size(12.5).color(p.text_sub));
                egui::ComboBox::from_id_salt("pico_port_minimal")
                    .selected_text(if self.selected_pico_port.is_empty() {
                        "未检测到串口".to_string()
                    } else {
                        self.selected_pico_port.clone()
                    })
                    .show_ui(ui, |ui| {
                        for sp in &self.serial_ports {
                            let lbl = if sp.is_pico_candidate {
                                format!("{} · Pico ({})", sp.port, sp.description)
                            } else {
                                format!("{} ({})", sp.port, sp.description)
                            };
                            ui.selectable_value(&mut self.selected_pico_port, sp.port.clone(), lbl);
                        }
                    });
                ui.label(RichText::new("秒").size(12.5).color(p.text_sub));
                ui.add(egui::DragValue::new(&mut self.pico_duration).range(5..=120));
                ui.checkbox(&mut self.pico_no_reset, "跳过复位");
                if ui.add_enabled(hw && !running, primary_btn("启动注入", p)).clicked() {
                    let port = self.selected_pico_port.clone();
                    let dur = self.pico_duration;
                    let nr = self.pico_no_reset;
                    if let Err(e) = self.runner.start("pico_inject", "fastboot", false, move |sink| {
                        run_pico_inject(&port, dur, nr, &sink)
                    }) {
                        self.toast_error = Some(e);
                    }
                }
            });

            ui.add_space(10.0);
            ui.horizontal_wrapped(|ui| {
                if ui.add_enabled(hw && !running, ghost_btn("Wi-Fi 清熔断", p)).clicked() {
                    let root = self.work_root.clone();
                    let ip = self.wifi_ip.clone();
                    let port = self.wifi_port;
                    let _ = self.runner.start("reset_fuse", "wifi", false, move |sink| {
                        WifiFlashTransport::new(root).reset_astra_fuse(&ip, port, &sink)
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("USB 清熔断", p)).clicked() {
                    let root = self.work_root.clone();
                    let _ = self.runner.start("reset_fuse", "usb_jiritsu", false, move |sink| {
                        UsbJiritsuTransport::new(root).reset_astra_fuse(&sink)
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("Wi-Fi 重启相机", p)).clicked() {
                    let root = self.work_root.clone();
                    let ip = self.wifi_ip.clone();
                    let port = self.wifi_port;
                    let _ = self.runner.start("reboot", "wifi", false, move |sink| {
                        WifiFlashTransport::new(root).reboot_camera(&ip, port, &sink)
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("USB 推送 Wi-Fi Agent", p)).clicked() {
                    if self.deploy_enable_preload {
                        self.ack = SafetyAck::default();
                        self.confirm_device(PendingModal::ConfirmDeployPreload);
                    } else {
                        let root = self.work_root.clone();
                        let _ = self.runner.start("deploy_agent", "usb_jiritsu", false, move |sink| {
                            UsbJiritsuTransport::new(root).deploy_wifi_agent(false, &sink)
                        });
                    }
                }
                if ui.add_enabled(hw && !running, ghost_btn("检查 Jiritsu 工作区", p)).clicked() {
                    let root = self.work_root.clone();
                    let _ = self.runner.start("workspace_inspect", "usb_jiritsu", true, move |sink| {
                        UsbJiritsuTransport::new(root).inspect_or_reset_workspace(false, &sink)
                    });
                }
                if ui.add_enabled(hw && !running, ghost_btn("清理残留 Jiritsu 工作区", p)).clicked() {
                    self.ack = SafetyAck::default();
                    self.confirm_device(PendingModal::ConfirmResetJiritsuWorkspace);
                }
            });
            ui.add_space(4.0);
            ui.checkbox(
                &mut self.deploy_enable_preload,
                "推送 Wi-Fi Agent 时同步写入 /etc/ld.so.preload 开机自启（保留 libefence.so）",
            );

            ui.add_space(18.0);
            subtle_divider(ui, p);
            ui.add_space(14.0);

            ui.label(RichText::new("救砖与原厂恢复").size(16.0).strong());
            ui.add_space(8.0);
            ui.horizontal(|ui| {
                ui.label(RichText::new("原厂 /usr").size(12.5).color(p.text_sub));
                ui.add(
                    egui::TextEdit::singleline(&mut self.factory_a15_path)
                        .desired_width((ui.available_width() - 210.0).max(150.0)),
                );
                if ui.add(ghost_btn("浏览", p)).clicked() {
                    if let Some(f) = rfd::FileDialog::new().add_filter("BIN", &["bin"]).pick_file() {
                        self.factory_a15_path = f.to_string_lossy().to_string();
                    }
                }
                if ui.add_enabled(hw && !running, primary_btn("恢复原厂 /usr", p)).clicked() {
                    self.ack = SafetyAck::default();
                    self.confirm_device(PendingModal::ConfirmRestoreFactory);
                }
            });
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.label(RichText::new("原厂 WBI1").size(12.5).color(p.text_sub));
                ui.add(
                    egui::TextEdit::singleline(&mut self.factory_a5_path)
                        .desired_width((ui.available_width() - 210.0).max(150.0)),
                );
                if ui.add(ghost_btn("浏览", p)).clicked() {
                    if let Some(f) = rfd::FileDialog::new().add_filter("BIN", &["bin"]).pick_file() {
                        self.factory_a5_path = f.to_string_lossy().to_string();
                    }
                }
                if ui.add_enabled(hw && !running, danger_btn("独立修复 WBI1", p)).clicked() {
                    self.ack = SafetyAck::default();
                    self.confirm_device(PendingModal::ConfirmRestoreWbi);
                }
            });
            ui.add_space(10.0);
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.label(RichText::new("清除 WBI1 前 512 字节（仅限 Fastboot）").size(13.0).strong());
                    ui.label(
                        RichText::new("将 nflasha5 偏移 0x0 的 512 字节清零，禁用旧暖启动快照、强制下次走冷启动；写后立即回读校验全零。")
                            .size(11.5)
                            .color(p.text_sub),
                    );
                });
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui
                        .add_enabled(hw && !running, danger_btn("清除 WBI1 前 512 字节", p))
                        .clicked()
                    {
                        self.ack = SafetyAck::default();
                        self.confirm_device(PendingModal::ConfirmClearWbi);
                    }
                });
            });
        });
    }

    fn draw_logs_page(&mut self, ui: &mut Ui, p: &Palette) {
        let hw = self.app_mode == AppMode::Hardware;
        let running = self.runner.is_running();
        let snap = self.runner.snapshot();

        surface_card(p).show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.label(RichText::new("运行日志与相机日志提取").size(16.0).strong());
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.add(ghost_btn("复制全部日志", p)).clicked() {
                        ui.ctx().copy_text(self.runner.export_session_log());
                        self.toast_info = Some("已复制完整软件会话日志到剪贴板".into());
                    }
                    if ui.add_enabled(hw && !running, ghost_btn("Wi-Fi 拉取日志", p)).clicked() {
                        let root = self.work_root.clone();
                        let ip = self.wifi_ip.clone();
                        let port = self.wifi_port;
                        let out = if self.log_camera_dir.trim().is_empty() {
                            root.join("build_out").join("flasher_logs")
                        } else {
                            PathBuf::from(self.log_camera_dir.trim())
                        };
                        let _ = self.runner.start("extract_logs", "wifi", false, move |sink| {
                            WifiFlashTransport::new(root).pull_boot_logs(&ip, port, &out, &sink)
                        });
                    }
                    if ui.add_enabled(hw && !running, ghost_btn("Fastboot 提取 FAT 日志", p)).clicked() {
                        let root = self.work_root.clone();
                        let out = if self.log_camera_dir.trim().is_empty() {
                            root.join("build_out").join("flasher_logs")
                        } else {
                            PathBuf::from(self.log_camera_dir.trim())
                        };
                        let _ = self.runner.start("extract_logs", "fastboot", false, move |sink| {
                            FastbootTransport::new(root).extract_fat_logs(&out, &sink)
                        });
                    }
                });
            });

            ui.add_space(12.0);
            egui::Frame::new()
                .fill(p.surface_muted)
                .corner_radius(CornerRadius::same(8))
                .inner_margin(Margin::same(12))
                .show(ui, |ui| {
                    ScrollArea::vertical()
                        .id_salt("live_logs_scroll")
                        .auto_shrink([false; 2])
                        .stick_to_bottom(true)
                        .max_height(260.0)
                        .show(ui, |ui| {
                            if snap.logs.is_empty() {
                                ui.label(RichText::new("暂无输出。运行预演或硬件操作后将实时显示。").color(p.text_muted));
                            } else {
                                for line in &snap.logs {
                                    ui.label(RichText::new(line).monospace().size(12.0).color(p.text_sub));
                                }
                            }
                        });
                });

            ui.add_space(18.0);
            subtle_divider(ui, p);
            ui.add_space(14.0);

            // 一键导出并打包软件 + 相机日志
            ui.label(RichText::new("一键导出并打包压缩包（软件 + 相机日志）").size(16.0).strong());
            ui.label(
                RichText::new("支持打包软件全会话日志、指定目录中的相机日志以及手动勾选的额外日志文件，一键生成带清单校验的 .zip 压缩包。")
                    .size(12.0)
                    .color(p.text_sub),
            );
            ui.add_space(12.0);

            ui.checkbox(
                &mut self.log_include_app,
                "包含软件全会话运行日志与脱敏诊断快照（app_session.log + current_job.log + diagnostics.json）",
            );
            ui.add_space(6.0);

            ui.checkbox(
                &mut self.log_include_camera_dir,
                "包含指定目录中的相机 / 本地日志（自动递归子目录，跳过 .zip 防套娃）",
            );
            if self.log_include_camera_dir {
                ui.add_space(4.0);
                ui.horizontal(|ui| {
                    ui.label(RichText::new("日志目录").size(12.5).color(p.text_sub));
                    ui.add(
                        egui::TextEdit::singleline(&mut self.log_camera_dir)
                            .hint_text("选择包含相机日志或任意需要打包日志的目录...")
                            .desired_width((ui.available_width() - 105.0).max(180.0)),
                    );
                    if ui.add_enabled(!running, ghost_btn("选择目录", p)).clicked() {
                        if let Some(dir) = rfd::FileDialog::new().pick_folder() {
                            self.log_camera_dir = dir.to_string_lossy().to_string();
                        }
                    }
                });
            }

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                ui.label(
                    RichText::new(format!(
                        "额外手选日志文件（已选 {} 个）",
                        self.log_selected_files.len()
                    ))
                    .size(12.5)
                    .color(p.text_sub),
                );
                if ui.add_enabled(!running, ghost_btn("选择日志文件...", p)).clicked() {
                    if let Some(files) = rfd::FileDialog::new()
                        .add_filter("日志与文本文件", &["log", "txt", "json", "csv", "out", "bin"])
                        .pick_files()
                    {
                        for f in files {
                            if !self.log_selected_files.contains(&f) {
                                self.log_selected_files.push(f);
                            }
                        }
                    }
                }
                if !self.log_selected_files.is_empty()
                    && ui.add_enabled(!running, ghost_btn("清空手选", p)).clicked()
                {
                    self.log_selected_files.clear();
                }
            });
            if !self.log_selected_files.is_empty() {
                ui.add_space(4.0);
                let mut remove_idx: Option<usize> = None;
                for (idx, path) in self.log_selected_files.iter().enumerate() {
                    ui.horizontal(|ui| {
                        let name = path
                            .file_name()
                            .and_then(|n| n.to_str())
                            .unwrap_or("file");
                        let full = format!("· {name}  ({})", path.display());
                        ui.add(
                            egui::Label::new(
                                RichText::new(&full)
                                    .size(11.5)
                                    .color(p.text_muted)
                                    .monospace(),
                            )
                            .truncate(),
                        )
                        .on_hover_text(path.display().to_string());
                        if ui
                            .add(egui::Button::new(RichText::new("移除").size(11.0).color(p.danger)).frame(false))
                            .clicked()
                        {
                            remove_idx = Some(idx);
                        }
                    });
                }
                if let Some(i) = remove_idx {
                    self.log_selected_files.remove(i);
                }
            }

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                ui.label(RichText::new("导出前同步拉取相机日志").size(12.5).color(p.text_sub));
                ui.selectable_value(&mut self.log_pull_mode, 0, "不拉取（仅打包本地）");
                ui.add_enabled_ui(hw, |ui| {
                    ui.selectable_value(&mut self.log_pull_mode, 1, "同步 Wi-Fi 拉取");
                    ui.selectable_value(&mut self.log_pull_mode, 2, "同步 Fastboot 提取");
                });
                if !hw {
                    ui.label(RichText::new("（硬件模式下可实时拉取）").size(11.0).color(p.text_muted));
                }
            });

            ui.add_space(10.0);
            ui.horizontal(|ui| {
                ui.label(RichText::new("导出目录").size(12.5).color(p.text_sub));
                ui.add(
                    egui::TextEdit::singleline(&mut self.log_export_dir)
                        .hint_text("指定导出压缩包的保存目录...")
                        .desired_width((ui.available_width() - 105.0).max(180.0)),
                );
                if ui.add_enabled(!running, ghost_btn("选择目录", p)).clicked() {
                    if let Some(dir) = rfd::FileDialog::new().pick_folder() {
                        self.log_export_dir = dir.to_string_lossy().to_string();
                    }
                }
            });

            ui.add_space(14.0);
            ui.horizontal(|ui| {
                if ui.add_enabled(!running, primary_btn("一键导出并打包 .zip", p)).clicked() {
                    let target_dir = if self.log_export_dir.trim().is_empty() {
                        self.work_root.join("build_out").join("exported_logs")
                    } else {
                        PathBuf::from(self.log_export_dir.trim())
                    };
                    self.start_export_logs_job(LogOutputTarget::Directory(target_dir));
                }
                if ui.add_enabled(!running, ghost_btn("另存为 .zip ...", p)).clicked() {
                    let default_name = format!(
                        "AstraLogs_{}.zip",
                        chrono::Local::now().format("%Y%m%d_%H%M%S")
                    );
                    if let Some(file) = rfd::FileDialog::new()
                        .set_file_name(&default_name)
                        .add_filter("ZIP 压缩包", &["zip"])
                        .save_file()
                    {
                        self.start_export_logs_job(LogOutputTarget::ZipFile(file));
                    }
                }
                if running && snap.kind == "export_logs" {
                    ui.spinner();
                    ui.label(RichText::new(&snap.message).size(12.0).color(p.text_sub));
                }
            });

            if let Some(res) = self.last_log_export.clone() {
                ui.add_space(14.0);
                subtle_divider(ui, p);
                ui.add_space(10.0);
                status_dot(
                    ui,
                    p.success,
                    &format!(
                        "导出完成 · 共 {} 个文件（软件 {} / 相机 {} / 手选 {}）",
                        res.total_files, res.app_files, res.camera_files, res.selected_files
                    ),
                    p.success,
                );
                ui.add_space(6.0);
                kv_row(
                    ui,
                    "压缩包路径",
                    &res.zip_path.to_string_lossy(),
                    p.text,
                    true,
                    p,
                );
                kv_row(
                    ui,
                    "大小与 SHA-256",
                    &format!(
                        "{} · {}…",
                        human_size(res.zip_size),
                        &res.zip_sha256[..16.min(res.zip_sha256.len())]
                    ),
                    p.text_sub,
                    true,
                    p,
                );
                if let Some(note) = &res.camera_pull_note {
                    kv_row(ui, "相机实时拉取", note, p.text_sub, false, p);
                }
                for skip in &res.skipped_notes {
                    ui.label(RichText::new(format!("提示：{skip}")).size(11.5).color(p.text_muted));
                }
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    if ui.add(ghost_btn("打开所在目录", p)).clicked() {
                        reveal_in_file_manager(&res.zip_path);
                    }
                    if ui.add(ghost_btn("复制压缩包路径", p)).clicked() {
                        ui.ctx().copy_text(res.zip_path.to_string_lossy().to_string());
                        self.toast_info = Some("已复制日志压缩包路径".into());
                    }
                });
            }
        });
    }

    fn draw_modal(&mut self, ctx: &egui::Context, p: &Palette) {
        let Some(modal) = self.modal.clone() else {
            return;
        };

        let title = match modal {
            PendingModal::EnableHardware => "切换至硬件连接模式",
            PendingModal::ConfirmFlash => "正式刷写二次确认",
            PendingModal::PostFlashClearWbiReminder { .. } => "刷机完成 · 请清除 WBI1 分区头前 512 字节",
            PendingModal::ConfirmRestoreFactory => "原厂 /usr 恢复确认",
            PendingModal::ConfirmRestoreWbi => "高风险 WBI1 修复双重确认",
            PendingModal::ConfirmClearWbi => "高风险：清除 WBI1 前 512 字节双重确认",
            PendingModal::ConfirmCancelWrite => "确认中止当前写入？",
            PendingModal::ConfirmDeployPreload => "确认写入 /etc/ld.so.preload？",
            PendingModal::ConfirmResetJiritsuWorkspace => "清理残留 Jiritsu 临时工作区确认",
        };

        let needs_target = !matches!(modal, PendingModal::EnableHardware | PendingModal::ConfirmCancelWrite
            | PendingModal::PostFlashClearWbiReminder { .. });
        if needs_target && (self.app_mode != AppMode::Hardware || self.confirmed_target.is_none()
            || self.runner.is_running() || self.probe_loading) {
            self.modal = None;
            self.ack = SafetyAck::default();
            return;
        }
        let target = self.confirmed_target.clone().unwrap_or_default();
        egui::Modal::new(egui::Id::new("operation_confirmation"))
            .show(ctx, |ui| {
                ui.set_width(440.0_f32.min(ctx.screen_rect().width() - 40.0).max(180.0));
                ui.heading(title);
                if needs_target { ui.label(format!("目标设备：{target}")); }
                match modal {
                    PendingModal::EnableHardware => {
                        ui.label("启用后将允许枚举本机 USB / 串口，并自动扫描局域网发现相机 IP。");
                        ui.add_space(4.0);
                        ui.label(RichText::new("所有真实写入操作仍需二次安全确认。").color(p.text_sub));
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("保持离线", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ui.add(primary_btn("进入硬件模式", p)).clicked() {
                                    self.app_mode = AppMode::Hardware;
                                    self.modal = None;
                                    self.wifi_last_scan = None;
                                    self.trigger_refresh_system();
                                    if self.wifi_auto_scan {
                                        self.trigger_wifi_scan();
                                    }
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmFlash => {
                        if let Some(a) = &self.audit_result {
                            kv_row(
                                ui,
                                "镜像",
                                a.path.file_name().and_then(|n| n.to_str()).unwrap_or("-"),
                                p.text,
                                false,
                                p,
                            );
                            kv_row(ui, "SHA-256", &a.sha256, p.text_sub, true, p);
                        }
                        kv_row(ui, "通道", self.transport.display_name(), p.text, false, p);
                        kv_row(
                            ui,
                            "写后校验",
                            "强制开启", p.success,
                            false,
                            p,
                        );
                        if !self.backup_overview.complete_factory_ready {
                            ui.add_space(8.0);
                            soft_notice(
                                ui,
                                "默认目录未检测到已核验的原厂备份，请确认已在其他位置完整保存。",
                                p.warn,
                                p.warn_tint,
                            );
                        }
                        ui.add_space(10.0);
                        ui.checkbox(&mut self.ack.has_backup, "我已核实并保存本机原厂 nflasha15 + nflasha5 完整备份");
                        ui.checkbox(&mut self.ack.understands_risk, "我确认刷写期间不断电不拔线，仅写入 nflasha15");
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("取消", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let ready = validate_safety_ack(&self.ack, false).is_ok();
                                if ui.add_enabled(ready, primary_btn("确认开始刷入", p)).clicked() {
                                    self.modal = None;
                                    self.start_flash_job(false);
                                }
                            });
                        });
                    }
                    PendingModal::PostFlashClearWbiReminder {
                        is_fastboot,
                        is_restore_factory,
                    } => {
                        let done_label = if is_restore_factory {
                            "原厂 /usr（nflasha15）恢复与回读校验已完成！"
                        } else {
                            "固件 nflasha15（/usr）刷写与回读校验已完成！"
                        };
                        soft_notice(ui, done_label, p.success, p.success_tint);
                        ui.add_space(10.0);
                        soft_notice(
                            ui,
                            "请务必清除 WBI1（nflasha5）分区头前 512 字节！\n清除后可避免旧版暖启动快照与新固件不匹配导致无法冷启动或系统异常；清零仅影响偏移 0x0 的 512 字节头，后续可随时用原厂 nflasha5 备份恢复。",
                            p.warn,
                            p.warn_tint,
                        );
                        if !is_fastboot {
                            ui.add_space(8.0);
                            ui.label(
                                RichText::new("提示：当前为 Wi-Fi 刷写，清除 WBI1 需进入有线 Fastboot（18D1:4EE0）后在「备份与救砖 → 清除 WBI1 前 512 字节」执行。")
                                    .size(12.0)
                                    .color(p.text_sub),
                            );
                        } else if is_restore_factory {
                            ui.add_space(8.0);
                            ui.label(
                                RichText::new("原厂恢复已通过校验，仍停留在 Fastboot。请核对目标后再决定是否清除。")
                                    .size(12.0)
                                    .color(p.text_sub),
                            );
                        }
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("稍后自行处理", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if is_fastboot {
                                    if ui
                                        .add(primary_btn("立即清除 WBI1 前 512 字节（推荐）", p))
                                        .clicked()
                                    {
                                        self.ack = SafetyAck::default();
                                        self.confirm_device(PendingModal::ConfirmClearWbi);
                                    }
                                } else if ui
                                    .add(primary_btn("前往「备份与救砖」", p))
                                    .clicked()
                                {
                                    self.modal = None;
                                    self.nav = NavPage::BackupRescue;
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmRestoreFactory => {
                        ui.label(format!("文件：{}", self.factory_a15_path));
                        ui.label(RichText::new("仅接受已知原厂 SHA-256 镜像，强制 Fastboot 全量写入并全分区回读验证。").color(p.text_sub));
                        ui.add_space(10.0);
                        ui.checkbox(&mut self.ack.has_backup, "已核实原厂备份文件");
                        ui.checkbox(&mut self.ack.understands_risk, "已确认相机处于 Fastboot 且电量充足");
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("取消", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let ready = validate_safety_ack(&self.ack, false).is_ok();
                                if ui.add_enabled(ready, primary_btn("确认恢复", p)).clicked() {
                                    let root = self.work_root.clone();
                                    let path = PathBuf::from(self.factory_a15_path.trim());
                                    self.modal = None;
                                    if let Err(e) = self.runner.start("restore_factory", "fastboot", false, move |sink| {
                                        FastbootTransport::bound(root, target).restore_factory(&path, &sink)
                                    }) {
                                        self.toast_error = Some(e);
                                    }
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmRestoreWbi => {
                        ui.label(format!("备份文件：{}", self.factory_a5_path));
                        let legacy = !PathBuf::from(self.factory_a5_path.trim())
                            .with_file_name("backup_metadata.json").is_file();
                        if legacy {
                            ui.label("未找到备份清单。请输入备份时独立保存的完整 SHA-256。");
                            ui.text_edit_singleline(&mut self.legacy_a5_digest);
                        }
                        let digest = self.legacy_a5_digest.trim().to_owned();
                        let digest_ready = !legacy || (digest.len() == 64 && digest.bytes().all(|b| b.is_ascii_hexdigit()));
                        soft_notice(
                            ui,
                            "仅在确认 WBI1 引导头损坏且持有本台相机原厂 nflasha5 备份时使用，只写回 512 字节头并回读校验。",
                            p.danger,
                            p.danger_tint,
                        );
                        ui.add_space(8.0);
                        ui.checkbox(&mut self.ack.has_backup, "确认此文件为本机原厂 nflasha5 备份");
                        ui.checkbox(&mut self.ack.understands_risk, "已了解 0x2C000 扇区写入风险");
                        ui.checkbox(&mut self.ack.confirm_wbi_write, "明确授权写回 512 字节 WBI1 引导头");
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("取消", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let ready = digest_ready && validate_safety_ack(&self.ack, true).is_ok();
                                if ui.add_enabled(ready, danger_btn("确认写回 WBI1", p)).clicked() {
                                    let root = self.work_root.clone();
                                    let path = PathBuf::from(self.factory_a5_path.trim());
                                    self.modal = None;
                                    if let Err(e) = self.runner.start("restore_wbi", "fastboot", false, move |sink| {
                                        FastbootTransport::bound(root, target).restore_wbi(&path, &digest, &sink)
                                    }) {
                                        self.toast_error = Some(e);
                                    }
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmClearWbi => {
                        soft_notice(
                            ui,
                            "本操作仅通过 Fastboot 向 nflasha5（0x2C000）偏移 0x0 写入 512 字节 0x00 并立即回读校验全零，用于清除旧暖启动快照、强制冷启动；不会擦除其余扇区，后续可随时用「独立修复 WBI1」写回原厂 512 字节头。",
                            p.danger,
                            p.danger_tint,
                        );
                        if !self.backup_overview.nflasha5.valid {
                            ui.add_space(8.0);
                            soft_notice(
                                ui,
                                "警告：默认备份目录尚未核验到有效的原厂 nflasha5.bin 备份！强烈建议先备份 nflasha5 再执行清除。",
                                p.warn,
                                p.warn_tint,
                            );
                        }
                        ui.add_space(8.0);
                        ui.checkbox(
                            &mut self.ack.has_backup,
                            "我已在安全位置完整保存本台相机的原厂 nflasha5.bin（含有效 WBI1 头）",
                        );
                        ui.checkbox(
                            &mut self.ack.understands_risk,
                            "我了解清零 WBI1 前 512 字节的风险，并确认相机处于 Fastboot 且电量充足",
                        );
                        ui.checkbox(
                            &mut self.ack.confirm_wbi_write,
                            "明确授权向 nflasha5 偏移 0x0 写入 512 字节 0x00 并执行回读校验",
                        );
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("取消", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let ready = validate_safety_ack(&self.ack, true).is_ok();
                                if ui.add_enabled(ready, danger_btn("确认清零 WBI1 前 512 字节", p)).clicked() {
                                    let root = self.work_root.clone();
                                    self.modal = None;
                                    if let Err(e) = self.runner.start("clear_wbi", "fastboot", false, move |sink| {
                                        FastbootTransport::bound(root, target).clear_wbi_header(&sink)
                                    }) {
                                        self.toast_error = Some(e);
                                    }
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmCancelWrite => {
                        soft_notice(
                            ui,
                            "中止不会撤销已写入数据。中止后切勿拔电池或直接重启，应先核对设备状态再决定续传或恢复。",
                            p.warn,
                            p.warn_tint,
                        );
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("继续写入", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ui.add(danger_btn("确认中止", p)).clicked() {
                                    self.runner.request_cancel();
                                    self.modal = None;
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmDeployPreload => {
                        ui.label("将在核对 /log/zve10_agent.so SHA-256 完全一致后写入 /etc/ld.so.preload（保留 libefence.so）。");
                        ui.add_space(10.0);
                        ui.checkbox(&mut self.ack.has_backup, "已持有原厂备份与救砖条件");
                        ui.checkbox(&mut self.ack.understands_risk, "确认启用 Wi-Fi Agent 开机自启");
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("取消", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let ready = validate_safety_ack(&self.ack, false).is_ok();
                                if ui.add_enabled(ready, primary_btn("确认部署", p)).clicked() {
                                    let root = self.work_root.clone();
                                    self.modal = None;
                                    let _ = self.runner.start("deploy_agent", "usb_jiritsu", false, move |sink| {
                                        UsbJiritsuTransport::bound(root, target).deploy_wifi_agent(true, &sink)
                                    });
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmResetJiritsuWorkspace => {
                        soft_notice(
                            ui,
                            "仅在 2.03 USB 操作中途异常中断导致 /tmp/jiritsu 残留 run.sh / libJit.so / out.txt 时使用。仅处理这三个固定路径，若 libJit.so 非内置 MIT 加载器将拒绝覆盖。",
                            p.warn,
                            p.warn_tint,
                        );
                        ui.add_space(8.0);
                        ui.checkbox(&mut self.ack.has_backup, "我已拔掉 USB 线并取下电池至少 5 秒后再重新开机连接");
                        ui.checkbox(&mut self.ack.understands_risk, "清理确认完成后我将立即关机、拔 USB 并取下电池 5 秒");
                        ui.add_space(14.0);
                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("取消", p)).clicked() {
                                self.modal = None;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let ready = validate_safety_ack(&self.ack, false).is_ok();
                                if ui.add_enabled(ready, primary_btn("确认清理工作区", p)).clicked() {
                                    let root = self.work_root.clone();
                                    self.modal = None;
                                    let _ = self.runner.start("workspace_reset", "usb_jiritsu", false, move |sink| {
                                        UsbJiritsuTransport::bound(root, target).inspect_or_reset_workspace(true, &sink)
                                    });
                                }
                            });
                        });
                    }
                }
            });
    }

    fn draw_guide_body(&mut self, ui: &mut Ui, p: &Palette, body_height: f32) {
        ui.horizontal(|ui| {
            if nav_tab(
                ui,
                "免责声明与安全红线",
                self.guide_tab == GuideTab::Disclaimer,
                p,
            ) {
                self.guide_tab = GuideTab::Disclaimer;
            }
            ui.add_space(12.0);
            if nav_tab(ui, "详细使用说明", self.guide_tab == GuideTab::Manual, p) {
                self.guide_tab = GuideTab::Manual;
            }
        });
        subtle_divider(ui, p);
        ui.add_space(12.0);

        let scroll_id = match self.guide_tab {
            GuideTab::Disclaimer => "guide_scroll_disclaimer",
            GuideTab::Manual => "guide_scroll_manual",
        };
        ScrollArea::vertical()
            .id_salt(scroll_id)
            .auto_shrink([false, false])
            .min_scrolled_height(body_height)
            .max_height(body_height)
            .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysVisible)
            .show(ui, |ui| {
                ui.set_width((ui.available_width() - 10.0).max(200.0));
                match self.guide_tab {
                GuideTab::Disclaimer => {
                    soft_notice(
                        ui,
                        "请仔细阅读以下免责说明。继续使用本软件即表示你充分理解硬件刷写风险并自愿承担全部后果。",
                        p.warn,
                        p.warn_tint,
                    );
                    ui.add_space(12.0);

                    for (title, body) in [
                        (
                            "1. 零专有固件声明（GPLv3 开源工具）",
                            "本软件为开源刷写与离线体检工具，不包含、不下载、不分发任何索尼（Sony）专有固件、分区镜像或闭源库。所有待刷写的 nflasha15 镜像均须由用户自行合法编译或从本人相机备份取得。",
                        ),
                        (
                            "2. 刷机风险与免责条款",
                            "向相机闪存分区写入数据属于底层硬件高风险操作。因电池电量不足、USB/Wi-Fi 连接中断、驱动异常、镜像不兼容或误操作造成的设备故障、数据丢失、保修失效或无法开机（变砖），均由使用者自行承担全部责任，软件作者与开源贡献者不承担任何直接或间接损失赔偿。",
                        ),
                        (
                            "3. 软件内置的不可绕过安全红线",
                            "• 每次启动默认处于「离线安全模式」，不会主动探测 USB/串口或扫描局域网。\n• 常规刷写硬锁仅允许写入 nflasha15（/usr，严格 314,572,800 B，起始 LBA 0x16C000）。\n• 绝对禁止常规路径触碰 nflasha5（0x2C000 WBI1 引导头）、nflasha3（内核）、nflasha7（rootfs）与 /setting/BACKUP.BIN。\n• 差量/续传前自动回读校验跳过区间；正式刷写前强制预演，写后强制回读校验。",
                        ),
                        (
                            "4. 刷前强制准备事项",
                            "执行任何真实写盘前，请务必：① 已完整备份本台相机的原厂 nflasha15.bin（300 MiB）与 nflasha5.bin（60 MiB）；② 保持电池电量 > 50% 且避免电脑休眠；③ 了解并常备 Pico Fastboot 救砖环境以应对意外情况。",
                        ),
                    ] {
                        ui.label(RichText::new(title).size(13.5).strong().color(p.text));
                        ui.add_space(3.0);
                        ui.label(RichText::new(body).size(12.5).color(p.text_sub));
                        ui.add_space(10.0);
                    }
                    ui.horizontal(|ui| {
                        ui.label(RichText::new("项目开源地址：").size(12.5).color(p.text_sub));
                        self.external_link(ui, PROJECT_URL, PROJECT_URL, p.accent, 12.5);
                        if ui
                            .add(egui::Button::new(RichText::new("复制网址").size(11.5).color(p.text_sub)).frame(false))
                            .clicked()
                        {
                            ui.ctx().copy_text(PROJECT_URL.to_string());
                            self.toast_info = Some("已复制项目地址到剪贴板".into());
                        }
                    });
                }
                GuideTab::Manual => {
                    for (title, body) in [
                        (
                            "一、标准 4 步刷机流程",
                            "① 连接相机：在顶部或首屏切换至「硬件模式」，选择有线 Fastboot 或 Wi-Fi 无线（支持自动扫描局域网发现相机 IP），点击「连接并探测」确认相机在线。若只想离线检查镜像，可直接跳过连接。\n② 选择镜像：点击虚线区或将 .bin / 发布 .zip 拖入窗口，等待离线体检通过（自动校验 300 MiB 尺寸、SHA256SUMS、ext2 超级块及 5 项内部 ELF）。日常迭代推荐选择「差量写入」并指定旧版基准镜像。\n③ 预演核对：点击「运行零写入预演」，核对变更分片数、写入量、参考耗时与原厂备份状态。\n④ 执行刷写：点击「开始正式刷入 nflasha15」，完成二次安全确认，等待写入及回读校验 100% 通过后，请按界面提示清除 WBI1（nflasha5）分区头前 512 字节（避免旧暖启动快照与新固件冲突），再重启相机。",
                        ),
                        (
                            "二、免 Pico 起步：首次部署 Wi-Fi 无线刷机（兼容 2.02 / 2.03）",
                            "1. 相机菜单将 USB 连接模式设为「大容量存储」，用普通 USB 数据线连接正常开机的相机。\n2. Windows 首次使用会在界面看到 054C:0D95 当前为系统驱动 USBSTOR：直接点击「一键下载并启动 Zadig (安装 WinUSB)」，勾选 Options → List All Devices，为 054C:0D95 安装 WinUSB（首次切换服务模式时 054C:0336 同样装一次 WinUSB）；刷完后可随时点「恢复原厂存储驱动 (USBSTOR)」还原普通读卡模式。\n3. 进入顶部「备份与救砖」页，先点「USB 开机模式备份」保存原厂 nflasha15 + nflasha5（软件自动识别 2.02 FileControl 或 2.03 Jiritsu 通道并执行双端/磁盘重读校验）。\n4. 点击「USB 推送 Wi-Fi Agent」（如需开机自启可勾选写入 /etc/ld.so.preload，软件会先回读校验 SHA-256 并自动保留 /usr/tool/libefence.so）。\n5. 若 2.03 操作异常中断导致 /tmp/jiritsu 残留临时文件，先拔 USB 取电池 5 秒后点「清理残留 Jiritsu 工作区」。重启并连入同一局域网后即可用 Wi-Fi 极速差量刷写。",
                        ),
                        (
                            "三、有线 Fastboot 与 Pico 串口注入",
                            "1. 若使用 Pico（已刷入 zve10_uart_od 15 固件），可在「备份与救砖」选择对应 COM 口点击「启动注入」，退出时会自动释放 UART。\n2. 设备进入 Fastboot（18D1:4EE0，绑定 WinUSB 驱动）后，软件会自动校验 stage1 指纹并切换至内置 stage2-flash 长会话（带看门狗保活），通过 1 MiB libsparse 分片写入并全分区回读校验 SHA-256。",
                        ),
                        (
                            "四、本机一键拉取最新源码并编译固件",
                            "• 切换顶部「编译固件」页，项目来源默认直接填入 GitHub 仓库地址（https://github.com/CokeeNetworks/ZVE10-AppFw），也可点「选择目录」选用本地仓库，或点「选择文件」选用本地源码压缩包 (.zip) / 已编译 .so 文件。\n• 点击「检查远端更新」可对比本地源码、远端提交、相机当前运行的 Astra 版本与刷机软件新版本。\n• 全部流程均在本机电脑完成，支持 3 种模式：① 增量注入底包 .bin（推荐，默认使用内置纯 Rust ext2 引擎免 WSL 直接生成 300 MiB 可刷镜像）；② 仅编译 appFwBoot_real.so（纯本机 uv）；③ 从零完整组装（build_prod_image.py，需本地 WSL）。\n• 编译完成后软件会自动执行 300 MiB 离线体检与 .so 摘要核对，核对无误后点击「选用此固件包去刷写」或「以上一版镜像为基准差量刷写」即可直接进入刷机流程。",
                        ),
                        (
                            "五、异常中断、校验失败与日志打包排查",
                            "• 中止或校验失败不会自动撤销已写入的数据。\n• 一旦刷写中途失败或中止，请切勿立刻拔电池、拔线或强行重启！保持供电，先检查日志与分区状态，再决定继续断点续传，或使用 Pico Fastboot 进入「备份与救砖」执行「恢复原厂 /usr」。\n• 「独立修复 WBI1」与「清除 WBI1 前 512 字节」均为仅限 Fastboot 的高风险独立操作，须完成 3 项双重确认；前者写回原厂 512 字节引导头，后者将 nflasha5 偏移 0x0 的 512 字节清零以禁用旧暖启动快照、强制冷启动，写后均立即回读核验。\n• 遇到问题可在顶部「日志」页勾选软件日志、指定相机日志目录及额外手选文件（硬件模式下还可选同步拉取相机最新日志），点击「一键导出并打包 .zip」或「另存为 .zip」生成带 manifest.json 校验清单的完整排错压缩包。",
                        ),
                    ] {
                        ui.label(RichText::new(title).size(13.5).strong().color(p.text));
                        ui.add_space(3.0);
                        ui.label(RichText::new(body).size(12.5).color(p.text_sub));
                        ui.add_space(10.0);
                    }
                }
                }
            });
    }

    fn draw_startup_gate(&mut self, ctx: &egui::Context, p: &Palette) {
        egui::CentralPanel::default()
            .frame(egui::Frame::new().fill(p.bg).inner_margin(Margin::same(0)))
            .show(ctx, |ui| {
                let avail = ui.available_rect_before_wrap();
                let card_w = (avail.width() - 48.0).clamp(480.0, 740.0);
                let top_pad = 24.0_f32;
                let left = avail.center().x - card_w * 0.5;
                let card_rect = egui::Rect::from_min_max(
                    egui::Pos2::new(left, avail.min.y + top_pad),
                    egui::Pos2::new(left + card_w, (avail.max.y - 24.0).max(avail.min.y + 480.0)),
                );
                let body_h = (card_rect.height() - 235.0).clamp(240.0, 460.0);

                ui.allocate_new_ui(egui::UiBuilder::new().max_rect(card_rect), |ui| {
                    surface_card(p).show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.horizontal(|ui| {
                            draw_minimal_logo(ui, p);
                            ui.vertical(|ui| {
                                ui.spacing_mut().item_spacing.y = 1.0;
                                ui.label(
                                    RichText::new("ZV-E10 Astra Flasher")
                                        .size(18.0)
                                        .strong()
                                        .color(p.text),
                                );
                                ui.horizontal(|ui| {
                                    ui.label(
                                        RichText::new(format!(
                                            "v{APP_VERSION} · {BUILD_CHANNEL_LABEL} · 启动前必读免责声明与使用说明 ·"
                                        ))
                                        .size(11.5)
                                        .color(p.text_muted),
                                    );
                                    self.external_link(ui, "GitHub 开源仓库", PROJECT_URL, p.accent, 11.5);
                                });
                            });
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let theme_text = match self.theme {
                                    ThemeMode::Light => "深色",
                                    ThemeMode::Dark => "浅色",
                                };
                                if ui.add(ghost_btn(theme_text, p)).clicked() {
                                    self.theme = match self.theme {
                                        ThemeMode::Light => ThemeMode::Dark,
                                        ThemeMode::Dark => ThemeMode::Light,
                                    };
                                }
                            });
                        });

                        ui.add_space(12.0);
                        self.draw_guide_body(ui, p, body_h);

                        ui.add_space(12.0);
                        subtle_divider(ui, p);
                        ui.add_space(12.0);

                        ui.checkbox(
                            &mut self.startup_agreed,
                            "我已完整阅读上述免责说明与详细使用指南，知悉刷机风险并自愿承担全部后果",
                        );
                        ui.add_space(12.0);

                        ui.horizontal(|ui| {
                            if ui.add(ghost_btn("不同意并退出", p)).clicked() {
                                ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                            }
                            if self.guide_tab == GuideTab::Disclaimer
                                && ui.add(ghost_btn("查看详细使用说明", p)).clicked()
                            {
                                self.guide_tab = GuideTab::Manual;
                            }
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ui
                                    .add_enabled(
                                        self.startup_agreed,
                                        primary_btn("同意并进入软件", p),
                                    )
                                    .clicked()
                                {
                                    self.startup_gate_open = false;
                                }
                            });
                        });
                    });
                });
            });
    }

    fn draw_help_modal(&mut self, ctx: &egui::Context, p: &Palette) {
        if !self.help_modal_open {
            return;
        }
        let mut open = self.help_modal_open;
        egui::Window::new("使用说明与免责声明")
            .open(&mut open)
            .collapsible(false)
            .resizable(false)
            .anchor(egui::Align2::CENTER_CENTER, [0.0, 0.0])
            .min_width(640.0)
            .max_width(680.0)
            .show(ctx, |ui| {
                self.draw_guide_body(ui, p, 360.0);
                ui.add_space(10.0);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.add(primary_btn("我知道了", p)).clicked() {
                        self.help_modal_open = false;
                    }
                });
            });
        if !open {
            self.help_modal_open = false;
        }
    }
}

impl eframe::App for AstraFlasherApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.poll_bg();
        if ctx.input(|i| i.viewport().close_requested()) && self.runner.is_running() {
            ctx.send_viewport_cmd(egui::ViewportCommand::CancelClose);
            self.toast_error = Some("任务执行中，已阻止关闭窗口。请等待任务结束或先安全中止。".into());
        }
        let p = apply_theme(ctx, self.theme);

        if self.startup_gate_open {
            self.draw_startup_gate(ctx, &p);
            return;
        }

        // 真实刷机或原厂恢复成功后自动弹出一次 WBI1 前 512 字节清除提醒
        if self.modal.is_none() {
            let snap = self.runner.snapshot();
            if !snap.dry_run
                && snap.state == JobState::Succeeded
                && (snap.kind == "flash" || snap.kind == "restore_factory")
                && !snap.job_id.is_empty()
                && self.last_wbi_reminder_job_id.as_deref() != Some(snap.job_id.as_str())
            {
                self.last_wbi_reminder_job_id = Some(snap.job_id.clone());
                self.modal = Some(PendingModal::PostFlashClearWbiReminder {
                    is_fastboot: snap.transport == "fastboot",
                    is_restore_factory: snap.kind == "restore_factory",
                });
            }
        }

        if self.modal.is_none() && !self.runner.is_running() {
            self.tick_auto_wifi_scan();
            self.handle_dropped_files(ctx);
        }

        if self.runner.is_running()
            || self.audit_loading
            || self.diff_loading
            || self.probe_loading
            || self.wifi_scanning
            || self.tool_env_loading
            || self.repo_checking
            || self.driver_refreshing
        {
            ctx.request_repaint_after(Duration::from_millis(80));
        } else if self.app_mode == AppMode::Hardware && self.wifi_auto_scan && self.wifi_candidates.is_empty() {
            ctx.request_repaint_after(Duration::from_secs(1));
        }

        egui::TopBottomPanel::top("minimal_topbar")
            .frame(
                egui::Frame::new()
                    .fill(p.surface)
                    .stroke(Stroke::new(1.0_f32, p.line))
                    .inner_margin(Margin::symmetric(22, 10)),
            )
            .show(ctx, |ui| self.draw_topbar(ui, &p));

        egui::TopBottomPanel::bottom("minimal_footer")
            .frame(
                egui::Frame::new()
                    .fill(p.surface)
                    .stroke(Stroke::new(1.0_f32, p.line))
                    .inner_margin(Margin::symmetric(22, 7)),
            )
            .show(ctx, |ui| self.draw_footer(ui, &p));

        egui::CentralPanel::default()
            .frame(egui::Frame::new().fill(p.bg).inner_margin(Margin::same(0)))
            .show(ctx, |ui| {
                let avail = ui.available_rect_before_wrap();
                let content_w = (avail.width() - 40.0).clamp(480.0, 760.0);
                let left = avail.center().x - content_w * 0.5;
                let inner_rect = egui::Rect::from_min_max(
                    egui::Pos2::new(left, avail.min.y + 18.0),
                    egui::Pos2::new(left + content_w, avail.max.y - 14.0),
                );
                ui.allocate_new_ui(egui::UiBuilder::new().max_rect(inner_rect), |ui| {
                    ScrollArea::vertical()
                        .id_salt("main_center_scroll")
                        .auto_shrink([false, false])
                        .show(ui, |ui| {
                            ui.set_width(content_w);
                            ui.set_max_width(content_w);

                            if let Some(err) = self.toast_error.clone() {
                                soft_notice(ui, &err, p.danger, p.danger_tint);
                                ui.add_space(10.0);
                            } else if let Some(info) = self.toast_info.clone() {
                                soft_notice(ui, &info, p.success, p.success_tint);
                                ui.add_space(10.0);
                            }

                            match self.nav {
                                NavPage::Wizard => self.draw_wizard(ui, &p),
                                NavPage::Build => self.draw_build_page(ui, &p),
                                NavPage::BackupRescue => self.draw_backup_rescue(ui, &p),
                                NavPage::Logs => self.draw_logs_page(ui, &p),
                            }
                        });
                });
            });

        self.draw_modal(ctx, &p);
        self.draw_help_modal(ctx, &p);
    }
}

fn compare_stamps(
    cam: &AstraBuildStamp,
    img: &AstraBuildStamp,
    p: &Palette,
) -> (String, Color32) {
    let cam_sha = cam.git_sha.as_deref().unwrap_or("未知");
    let img_sha = img.git_sha.as_deref().unwrap_or("未知");
    if cam_sha != "未知" && cam_sha == img_sha {
        (format!("版本一致 ({cam_sha})"), p.success)
    } else {
        (format!("{cam_sha} → {img_sha}"), p.accent)
    }
}
