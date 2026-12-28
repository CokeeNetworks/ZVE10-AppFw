//! ZV-E10 Astra Flasher — 轻盈极简居中桌面界面 + Wi-Fi 全自动相机 IP 发现。

use crate::image_audit::{
    audit_image, compute_diff_preview, default_cache_dir, detect_work_root, inspect_local_backups,
    scan_local_images,
};
use crate::job_runner::JobRunner;
use crate::models::{
    format_duration, human_size, AppMode, BackupOverview, DeviceProbeResult, DiffPreviewResult,
    FlashMode, ImageAuditResult, JobState, LocalImageEntry, SerialPortEntry, TransportKind,
    UsbPresence, WifiCandidate, APP_VERSION, BUILD_CHANNEL, BUILD_CHANNEL_LABEL, PROJECT_URL,
};
use crate::safety::{validate_safety_ack, SafetyAck};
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
    ConfirmRestoreFactory,
    ConfirmRestoreWbi,
    ConfirmCancelWrite,
    ConfirmDeployPreload,
}

enum BgMessage {
    AuditDone(u64, ImageAuditResult),
    DiffDone(Result<DiffPreviewResult, String>),
    ProbeDone(DeviceProbeResult),
    WifiScanDone(Vec<WifiCandidate>),
    SystemRefreshed {
        usb: UsbPresence,
        serials: Vec<SerialPortEntry>,
        backups: BackupOverview,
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
    verify_after_write: bool,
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
    backup_overview: BackupOverview,
    probe_loading: bool,
    probe_result: Option<DeviceProbeResult>,

    // 备份 & 救砖
    backup_include_wbi: bool,
    factory_a15_path: String,
    factory_a5_path: String,
    deploy_enable_preload: bool,

    // 弹窗 & 轻提示
    startup_gate_open: bool,
    startup_agreed: bool,
    help_modal_open: bool,
    guide_tab: GuideTab,
    modal: Option<PendingModal>,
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
            verify_after_write: true,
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
            backup_overview,
            probe_loading: false,
            probe_result: None,
            backup_include_wbi: true,
            factory_a15_path: default_a15,
            factory_a5_path: default_a5,
            deploy_enable_preload: false,
            startup_gate_open: true,
            startup_agreed: false,
            help_modal_open: false,
            guide_tab: GuideTab::Disclaimer,
            modal: None,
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
                    self.probe_result = Some(res);
                }
                BgMessage::WifiScanDone(cands) => {
                    self.wifi_scanning = false;
                    self.wifi_last_scan = Some(Instant::now());
                    if let Some(first) = cands.first() {
                        // 首次发现或用户未手动改写 IP 时自动填入发现到的相机 IP
                        if !self.wifi_ip_edited_by_user || self.wifi_ip.trim().is_empty() {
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
                } => {
                    self.usb_presence = usb;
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
                BgMessage::BackupOnlyRefreshed(backups) => {
                    self.backup_overview = backups;
                }
            }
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
        std::thread::spawn(move || {
            let backups = inspect_local_backups(&root);
            if is_hw {
                let usb = probe_usb_presence();
                let serials = list_serial_ports();
                let _ = tx.send(BgMessage::SystemRefreshed {
                    usb,
                    serials,
                    backups,
                });
            } else {
                let _ = tx.send(BgMessage::BackupOnlyRefreshed(backups));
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
        let verify = self.verify_after_write;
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
                        verify,
                        dry_run,
                        reset_progress,
                        expected_sha256,
                    };
                    FastbootTransport::new(root).flash_with_client(&params, None, &sink)
                }
                TransportKind::Wifi => {
                    let params = WifiFlashParams {
                        ip: wifi_ip,
                        port: wifi_port,
                        image_path,
                        diff_from,
                        chunk_kb,
                        verify,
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
                            if ui.add_enabled(!running, off_btn).clicked() && !off {
                                self.app_mode = AppMode::Offline;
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
            ui.hyperlink_to(
                RichText::new("GitHub 开源项目").size(11.5).color(p.text_sub),
                PROJECT_URL,
            )
            .on_hover_text(PROJECT_URL);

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
        let preview_done = snap.dry_run && snap.state == JobState::Succeeded;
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
                        RichText::new("注：USB 开机模式用于备份、清熔断与推送 Wi-Fi Agent；刷写 /usr 请使用 Fastboot 或 Wi-Fi。")
                            .size(11.5)
                            .color(p.text_muted),
                    );
                }
            }

            if let Some(probe) = &self.probe_result {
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
                ui.checkbox(&mut self.verify_after_write, "写后自动回读校验（强烈推荐保持开启）");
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
                if self.verify_after_write { "开启（推荐）" } else { "已手动关闭" },
                if self.verify_after_write { p.success } else { p.warn },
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

            if snap.dry_run && !snap.summary_lines.is_empty() {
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

            if let Some(probe) = &self.probe_result {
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
            && !running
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
                        self.modal = Some(PendingModal::ConfirmFlash);
                    }
                });
            });
        });
    }

    fn draw_backup_rescue(&mut self, ui: &mut Ui, p: &Palette) {
        let hw = self.app_mode == AppMode::Hardware;
        let running = self.runner.is_running();

        if !hw {
            soft_notice(
                ui,
                "当前处于离线安全模式。切换右上角至「硬件」即可执行分区备份、Pico 注入、清熔断与救砖恢复。",
                p.text_sub,
                p.surface_muted,
            );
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
                        self.modal = Some(PendingModal::ConfirmDeployPreload);
                    } else {
                        let root = self.work_root.clone();
                        let _ = self.runner.start("deploy_agent", "usb_jiritsu", false, move |sink| {
                            UsbJiritsuTransport::new(root).deploy_wifi_agent(false, &sink)
                        });
                    }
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
                    self.modal = Some(PendingModal::ConfirmRestoreFactory);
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
                    self.modal = Some(PendingModal::ConfirmRestoreWbi);
                }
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
                    if ui.add(ghost_btn("复制日志", p)).clicked() {
                        ui.ctx().copy_text(snap.logs.join("\n"));
                        self.toast_info = Some("已复制日志到剪贴板".into());
                    }
                    if ui.add_enabled(hw && !running, ghost_btn("Wi-Fi 拉取日志", p)).clicked() {
                        let root = self.work_root.clone();
                        let ip = self.wifi_ip.clone();
                        let port = self.wifi_port;
                        let out = root.join("build_out").join("flasher_logs");
                        let _ = self.runner.start("extract_logs", "wifi", false, move |sink| {
                            WifiFlashTransport::new(root).pull_boot_logs(&ip, port, &out, &sink)
                        });
                    }
                    if ui.add_enabled(hw && !running, ghost_btn("Fastboot 提取 FAT 日志", p)).clicked() {
                        let root = self.work_root.clone();
                        let out = root.join("build_out").join("flasher_logs");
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
                        .auto_shrink([false; 2])
                        .stick_to_bottom(true)
                        .max_height(420.0)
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
        });
    }

    fn draw_modal(&mut self, ctx: &egui::Context, p: &Palette) {
        let Some(modal) = self.modal.clone() else {
            return;
        };

        let title = match modal {
            PendingModal::EnableHardware => "切换至硬件连接模式",
            PendingModal::ConfirmFlash => "正式刷写二次确认",
            PendingModal::ConfirmRestoreFactory => "原厂 /usr 恢复确认",
            PendingModal::ConfirmRestoreWbi => "高风险 WBI1 修复双重确认",
            PendingModal::ConfirmCancelWrite => "确认中止当前写入？",
            PendingModal::ConfirmDeployPreload => "确认写入 /etc/ld.so.preload？",
        };

        egui::Window::new(title)
            .collapsible(false)
            .resizable(false)
            .anchor(egui::Align2::CENTER_CENTER, [0.0, 0.0])
            .min_width(440.0)
            .show(ctx, |ui| {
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
                            if self.verify_after_write { "开启" } else { "关闭（风险）" },
                            if self.verify_after_write { p.success } else { p.warn },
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
                                        FastbootTransport::new(root).restore_factory(&path, &sink)
                                    }) {
                                        self.toast_error = Some(e);
                                    }
                                }
                            });
                        });
                    }
                    PendingModal::ConfirmRestoreWbi => {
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
                                let ready = validate_safety_ack(&self.ack, true).is_ok();
                                if ui.add_enabled(ready, danger_btn("确认写回 WBI1", p)).clicked() {
                                    let root = self.work_root.clone();
                                    let path = PathBuf::from(self.factory_a5_path.trim());
                                    self.modal = None;
                                    if let Err(e) = self.runner.start("restore_wbi", "fastboot", false, move |sink| {
                                        FastbootTransport::new(root).restore_wbi(&path, &sink)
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
                                        UsbJiritsuTransport::new(root).deploy_wifi_agent(true, &sink)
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
                            "• 每次启动默认处于「离线安全模式」，不会主动探测 USB/串口或扫描局域网。\n• 常规刷写硬锁仅允许写入 nflasha15（/usr，严格 314,572,800 B，起始 LBA 0x16C000）。\n• 绝对禁止常规路径触碰 nflasha5（0x2C000 WBI1 引导头）、nflasha3（内核）、nflasha7（rootfs）与 /setting/BACKUP.BIN。\n• 差量/续传前自动回读校验跳过区间；写后默认开启回读校验。",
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
                        ui.hyperlink_to(
                            RichText::new(PROJECT_URL).size(12.5).color(p.accent),
                            PROJECT_URL,
                        );
                    });
                }
                GuideTab::Manual => {
                    for (title, body) in [
                        (
                            "一、标准 4 步刷机流程",
                            "① 连接相机：在顶部或首屏切换至「硬件模式」，选择有线 Fastboot 或 Wi-Fi 无线（支持自动扫描局域网发现相机 IP），点击「连接并探测」确认相机在线。若只想离线检查镜像，可直接跳过连接。\n② 选择镜像：点击虚线区或将 .bin / 发布 .zip 拖入窗口，等待离线体检通过（自动校验 300 MiB 尺寸、SHA256SUMS、ext2 超级块及 5 项内部 ELF）。日常迭代推荐选择「差量写入」并指定旧版基准镜像。\n③ 预演核对：点击「运行零写入预演」，核对变更分片数、写入量、参考耗时与原厂备份状态。\n④ 执行刷写：点击「开始正式刷入 nflasha15」，完成二次安全确认，等待写入及回读校验 100% 通过后重启相机。",
                        ),
                        (
                            "二、免 Pico 起步：首次部署 Wi-Fi 无线刷机",
                            "1. 相机菜单将 USB 连接模式设为「大容量存储」，用普通 USB 数据线连接正常开机的相机（Windows 需用 Zadig 为 054C:0D95 / 0336 绑定 WinUSB 驱动）。\n2. 进入顶部「备份与救砖」页，先点「USB 开机模式备份」保存原厂 nflasha15 + nflasha5。\n3. 点击「USB 推送 Wi-Fi Agent」（如需开机自启可勾选写入 /etc/ld.so.preload，软件会先回读校验 SHA-256 并自动保留 /usr/tool/libefence.so）。\n4. 重启相机并连入同一局域网后，回到「刷写 → Wi-Fi 无线」，软件将自动扫描多网卡与 ARP 邻居并填入相机 IP，后续无需数据线即可极速差量刷写。",
                        ),
                        (
                            "三、有线 Fastboot 与 Pico 串口注入",
                            "1. 若使用 Pico（已刷入 zve10_uart_od 15 固件），可在「备份与救砖」选择对应 COM 口点击「启动注入」，退出时会自动释放 UART。\n2. 设备进入 Fastboot（18D1:4EE0，绑定 WinUSB 驱动）后，软件会自动校验 stage1 指纹并切换至内置 stage2-flash 长会话（带看门狗保活），通过 1 MiB libsparse 分片写入并全分区回读校验 SHA-256。",
                        ),
                        (
                            "四、异常中断、校验失败与救砖须知",
                            "• 中止或校验失败不会自动撤销已写入的数据。\n• 一旦刷写中途失败或中止，请切勿立刻拔电池、拔线或强行重启！保持供电，先检查日志与分区状态，再决定继续断点续传，或使用 Pico Fastboot 进入「备份与救砖」执行「恢复原厂 /usr」。\n• 「独立修复 WBI1」仅在确认 0x2C000 引导头损坏且持有本机原厂 nflasha5.bin 时使用，只写回 512 字节头并立即回读核验。",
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
                                    ui.hyperlink_to(
                                        RichText::new("GitHub 开源仓库").size(11.5).color(p.accent),
                                        PROJECT_URL,
                                    )
                                    .on_hover_text(PROJECT_URL);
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
        let p = apply_theme(ctx, self.theme);

        if self.startup_gate_open {
            self.draw_startup_gate(ctx, &p);
            return;
        }

        self.tick_auto_wifi_scan();
        self.handle_dropped_files(ctx);

        if self.runner.is_running()
            || self.audit_loading
            || self.diff_loading
            || self.probe_loading
            || self.wifi_scanning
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

                            if let Some(err) = self.toast_error.clone() {
                                soft_notice(ui, &err, p.danger, p.danger_tint);
                                ui.add_space(10.0);
                            } else if let Some(info) = self.toast_info.clone() {
                                soft_notice(ui, &info, p.success, p.success_tint);
                                ui.add_space(10.0);
                            }

                            match self.nav {
                                NavPage::Wizard => self.draw_wizard(ui, &p),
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
