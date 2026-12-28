//! ZV-E10 Astra Flasher 原生桌面主界面（瑞士精密仪器风 + 4 步向导 + 可折叠专业抽屉）。

use crate::image_audit::{
    audit_image, compute_diff_preview, default_cache_dir, detect_work_root, inspect_local_backups,
    scan_local_images,
};
use crate::job_runner::JobRunner;
use crate::models::{
    format_duration, human_size, AppMode, BackupOverview, DeviceProbeResult, DiffPreviewResult,
    FlashMode, ImageAuditResult, JobState, LocalImageEntry, SerialPortEntry, TransportKind,
    UsbPresence, WifiCandidate, APP_VERSION, BUILD_CHANNEL, BUILD_CHANNEL_LABEL,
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
    banner_frame, card_frame, danger_button, draw_badge, draw_block_heatmap, draw_lens_logo,
    draw_metric_card, draw_status_pill, draw_stepper, primary_button, subcard_frame,
};
use egui::{Color32, RichText, ScrollArea, Ui};
use std::path::PathBuf;
use std::sync::mpsc::{self, Receiver};
use std::sync::Arc;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum NavPage {
    Wizard,
    BackupRescue,
    Logs,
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

    // 本地镜像 & 体检 & 差量
    local_images: Vec<LocalImageEntry>,
    selected_image_path: String,
    audit_seq: u64,
    audit_loading: bool,
    audit_result: Option<ImageAuditResult>,

    // 通道与参数（专业参数默认折叠）
    transport: TransportKind,
    flash_mode: FlashMode,
    base_image_path: String,
    diff_loading: bool,
    diff_result: Option<DiffPreviewResult>,
    diff_error: Option<String>,

    // 折叠的专业参数
    show_advanced: bool,
    chunk_kb: u32,
    verify_after_write: bool,
    reset_progress: bool,
    wifi_auto_reset_fuse: bool,

    // Wi-Fi / Pico / 硬件遥测
    wifi_ip: String,
    wifi_port: u16,
    wifi_custom_subnet: String,
    wifi_scanning: bool,
    wifi_candidates: Vec<WifiCandidate>,
    serial_ports: Vec<SerialPortEntry>,
    selected_pico_port: String,
    pico_duration: u32,
    pico_no_reset: bool,

    usb_presence: UsbPresence,
    backup_overview: BackupOverview,
    probe_loading: bool,
    probe_result: Option<DeviceProbeResult>,

    // 备份 & 救砖字段
    backup_include_wbi: bool,
    factory_a15_path: String,
    factory_a5_path: String,
    deploy_enable_preload: bool,

    // 确认模态框状态
    modal: Option<PendingModal>,
    ack: SafetyAck,
    toast_error: Option<String>,
    toast_info: Option<String>,

    // 后台任务与消息通道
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
            show_advanced: false,
            chunk_kb: 256,
            verify_after_write: true,
            reset_progress: false,
            wifi_auto_reset_fuse: true,
            wifi_ip: "192.168.122.1".into(),
            wifi_port: DEFAULT_WIFI_PORT,
            wifi_custom_subnet: String::new(),
            wifi_scanning: false,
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
            modal: None,
            ack: SafetyAck::default(),
            toast_error: None,
            toast_info: None,
            runner: Arc::new(JobRunner::new()),
            bg_rx,
            bg_tx,
        };

        // 如果本地扫描到镜像，自动选中最新的并离线体检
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
                    if let Some(first) = cands.first() {
                        self.wifi_ip = first.ip.clone();
                        self.wifi_port = first.port;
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
            self.toast_error = Some("当前处于离线安全模式，请先在顶部切换至「硬件连接模式」".into());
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
            self.toast_error = Some("离线安全模式禁止扫描局域网".into());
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
            let found = scan_wifi_agents(subnet.as_deref(), port, 320);
            let _ = tx.send(BgMessage::WifiScanDone(found));
        });
    }

    fn start_flash_job(&mut self, dry_run: bool) {
        if !dry_run && self.app_mode != AppMode::Hardware {
            self.toast_error = Some("离线安全模式下仅允许「离线预演（零写入）」".into());
            return;
        }
        if self.transport == TransportKind::UsbJiritsu {
            self.toast_error = Some("USB 开机模式不支持直接刷写 /usr，请切换为有线 Fastboot 或 Wi-Fi".into());
            return;
        }
        let Some(audit) = self.audit_result.clone() else {
            self.toast_error = Some("请先完成镜像体检".into());
            return;
        };
        if !audit.ready_to_flash {
            self.toast_error = Some("镜像体检存在错误，禁止继续".into());
            return;
        }
        let diff_from = if self.flash_mode == FlashMode::Diff {
            if self.base_image_path.trim().is_empty() {
                self.toast_error = Some("差量模式必须先选择基准镜像并计算差量".into());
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
                TransportKind::UsbJiritsu => Err("USB Jiritsu 不可直接刷写 /usr".into()),
            }
        });

        match res {
            Ok(()) => {
                self.toast_error = None;
                self.toast_info = Some(if dry_run {
                    "已开始离线预演（零写入）".into()
                } else {
                    "正式刷写任务已启动，请保持供电与连接".into()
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
            self.wizard_step = 0;
            self.trigger_audit();
            self.toast_info = Some(format!("已拖入镜像：{}", path.display()));
        }
    }

    fn draw_topbar(&mut self, ui: &mut Ui, p: &Palette) {
        let running = self.runner.is_running();
        ui.horizontal(|ui| {
            draw_lens_logo(ui, p);
            ui.vertical(|ui| {
                ui.spacing_mut().item_spacing.y = 1.0;
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new("ASTRA FLASHER")
                            .size(16.0)
                            .strong()
                            .color(p.text_primary),
                    );
                    draw_badge(
                        ui,
                        &format!("v{APP_VERSION} · {BUILD_CHANNEL} {BUILD_CHANNEL_LABEL}"),
                        if BUILD_CHANNEL == "RELEASE" { p.success } else { p.accent },
                        if BUILD_CHANNEL == "RELEASE" { p.success_soft } else { p.accent_soft },
                    );
                });
                ui.label(
                    RichText::new("SONY ZV-E10 · nflasha15 (/usr) 原生零依赖桌面刷写台")
                        .size(11.0)
                        .color(p.text_muted),
                );
            });

            ui.add_space(16.0);

            // 离线安全模式 <-> 硬件连接模式 分段切换
            egui::Frame::new()
                .fill(p.bg_subtle)
                .stroke(egui::Stroke::new(1.0_f32, p.border_strong))
                .corner_radius(egui::CornerRadius::same(9))
                .inner_margin(egui::Margin::same(3))
                .show(ui, |ui| {
                    ui.horizontal(|ui| {
                        ui.spacing_mut().item_spacing.x = 3.0;
                        let off_active = self.app_mode == AppMode::Offline;
                        let off_btn = egui::Button::new(
                            RichText::new("🛡 离线安全模式")
                                .size(12.0)
                                .color(if off_active { Color32::WHITE } else { p.text_secondary })
                                .strong(),
                        )
                        .fill(if off_active { p.success } else { Color32::TRANSPARENT })
                        .stroke(egui::Stroke::NONE);
                        if ui.add_enabled(!running, off_btn).clicked() && !off_active {
                            self.app_mode = AppMode::Offline;
                            self.probe_result = None;
                            self.toast_info = Some("已切换至离线安全模式（所有硬件访问已禁用）".into());
                        }

                        let hw_active = self.app_mode == AppMode::Hardware;
                        let hw_btn = egui::Button::new(
                            RichText::new("⚡ 硬件连接模式")
                                .size(12.0)
                                .color(if hw_active { Color32::WHITE } else { p.text_secondary })
                                .strong(),
                        )
                        .fill(if hw_active { p.accent } else { Color32::TRANSPARENT })
                        .stroke(egui::Stroke::NONE);
                        if ui.add_enabled(!running, hw_btn).clicked() && !hw_active {
                            self.modal = Some(PendingModal::EnableHardware);
                        }
                    });
                });

            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let theme_lbl = match self.theme {
                    ThemeMode::Light => "☾ 深色",
                    ThemeMode::Dark => "☀ 浅色",
                };
                if ui.button(theme_lbl).clicked() {
                    self.theme = match self.theme {
                        ThemeMode::Light => ThemeMode::Dark,
                        ThemeMode::Dark => ThemeMode::Light,
                    };
                }

                if ui.button("↻ 刷新").clicked() {
                    self.local_images = scan_local_images(&self.work_root);
                    self.trigger_refresh_system();
                }

                let bk_color = if self.backup_overview.complete_factory_ready {
                    p.success
                } else {
                    p.warn
                };
                let bk_val = if self.backup_overview.complete_factory_ready {
                    "已核验"
                } else {
                    "待核实"
                };
                draw_status_pill(ui, "原厂备份", bk_val, bk_color, p);

                if self.app_mode == AppMode::Hardware {
                    let fb_col = if self.usb_presence.fastboot_present {
                        p.success
                    } else {
                        p.text_muted
                    };
                    draw_status_pill(
                        ui,
                        "FASTBOOT",
                        if self.usb_presence.fastboot_present { "在线" } else { "未连" },
                        fb_col,
                        p,
                    );
                } else {
                    draw_status_pill(ui, "硬件探测", "离线锁定", p.text_muted, p);
                }
            });
        });
    }

    fn draw_sidebar(&mut self, ui: &mut Ui, p: &Palette) {
        ui.add_space(6.0);
        ui.label(RichText::new("工作台导航").size(11.0).color(p.text_muted).strong());
        ui.add_space(4.0);

        for (page, title, desc) in [
            (NavPage::Wizard, "① 刷写向导", "体检 · 预演 · 刷入"),
            (NavPage::BackupRescue, "② 备份与救砖", "原厂备份 · WBI1 · Pico"),
            (NavPage::Logs, "③ 诊断与日志", "日志提取 · 实时终端"),
        ] {
            let active = self.nav == page;
            let frame = egui::Frame::new()
                .fill(if active { p.accent_soft } else { Color32::TRANSPARENT })
                .stroke(egui::Stroke::new(
                    1.0_f32,
                    if active { p.accent } else { Color32::TRANSPARENT },
                ))
                .corner_radius(egui::CornerRadius::same(9))
                .inner_margin(egui::Margin::symmetric(11, 9));
            let resp = frame
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.label(
                        RichText::new(title)
                            .size(13.5)
                            .color(if active { p.accent } else { p.text_primary })
                            .strong(),
                    );
                    ui.label(RichText::new(desc).size(11.0).color(p.text_muted));
                })
                .response
                .interact(egui::Sense::click());
            if resp.clicked() {
                self.nav = page;
            }
            ui.add_space(4.0);
        }

        ui.with_layout(egui::Layout::bottom_up(egui::Align::LEFT), |ui| {
            subcard_frame(p).show(ui, |ui| {
                ui.label(RichText::new("安全红线硬锁").size(11.5).color(p.accent).strong());
                ui.add_space(3.0);
                for line in [
                    "• 常规仅写 nflasha15 (/usr)",
                    "• 0x2C000 WBI1 禁止误写",
                    "• 严禁触碰 BACKUP.BIN",
                    "• 零专有固件分发",
                ] {
                    ui.label(RichText::new(line).size(11.0).color(p.text_secondary));
                }
            });
            ui.add_space(8.0);
            ui.label(
                RichText::new(format!("工作目录:\n{}", self.work_root.display()))
                    .size(10.5)
                    .color(p.text_muted)
                    .monospace(),
            );
        });
    }

    fn draw_wizard(&mut self, ui: &mut Ui, p: &Palette) {
        let audit_ok = self.audit_result.as_ref().is_some_and(|a| a.ready_to_flash);
        let channel_ok = self.transport != TransportKind::UsbJiritsu
            && (self.flash_mode == FlashMode::Full || !self.base_image_path.trim().is_empty());
        let snap = self.runner.snapshot();
        let preview_done = snap.dry_run && snap.state == JobState::Succeeded;
        let flash_done = !snap.dry_run && snap.kind == "flash" && snap.state == JobState::Succeeded;

        if let Some(target) = draw_stepper(
            ui,
            self.wizard_step,
            [audit_ok, channel_ok && audit_ok, preview_done, flash_done],
            p,
        ) {
            self.wizard_step = target;
        }
        ui.add_space(10.0);

        match self.wizard_step {
            0 => self.draw_step_image(ui, p),
            1 => self.draw_step_channel(ui, p),
            2 => self.draw_step_preview(ui, p),
            _ => self.draw_step_execute(ui, p),
        }
    }

    fn draw_step_image(&mut self, ui: &mut Ui, p: &Palette) {
        card_frame(p).show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.label(RichText::new("第一步 · 选择并体检 nflasha15 镜像").size(15.5).strong());
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new("支持直接拖入 .bin 或 .zip 到窗口").size(11.5).color(p.text_muted));
                });
            });
            ui.add_space(8.0);

            ui.horizontal(|ui| {
                let edit = egui::TextEdit::singleline(&mut self.selected_image_path)
                    .hint_text("请选择或拖入自编译 nflasha15*.bin / 发布 .zip ...")
                    .desired_width((ui.available_width() - 220.0).max(180.0));
                ui.add(edit);

                if ui.button("📂 浏览文件...").clicked() {
                    if let Some(file) = rfd::FileDialog::new()
                        .add_filter("Astra 镜像 (.bin / .zip)", &["bin", "zip"])
                        .pick_file()
                    {
                        self.selected_image_path = file.to_string_lossy().to_string();
                        self.trigger_audit();
                    }
                }
                if ui.add(primary_button("🔍 离线体检", p)).clicked() {
                    self.trigger_audit();
                }
            });

            if !self.local_images.is_empty() {
                ui.add_space(8.0);
                ui.label(RichText::new("本机已扫描到的候选镜像（点击快速选用）：").size(12.0).color(p.text_secondary));
                ui.add_space(4.0);
                ScrollArea::horizontal().max_height(40.0).show(ui, |ui| {
                    ui.horizontal(|ui| {
                        let items = self.local_images.clone();
                        for entry in items.iter().take(10) {
                            let label = format!(
                                "{} ({})",
                                entry.name,
                                human_size(entry.size_bytes)
                            );
                            let selected = self.selected_image_path == entry.path.to_string_lossy();
                            let btn = egui::Button::new(
                                RichText::new(label)
                                    .size(11.5)
                                    .color(if selected { p.accent } else { p.text_primary }),
                            )
                            .fill(if selected { p.accent_soft } else { p.bg_subtle });
                            if ui.add(btn).clicked() {
                                self.selected_image_path = entry.path.to_string_lossy().to_string();
                                self.trigger_audit();
                            }
                        }
                    });
                });
            }
        });

        ui.add_space(10.0);

        if self.audit_loading {
            card_frame(p).show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.spinner();
                    ui.label("正在流式计算 300 MiB SHA-256 与解析 ext2 内部 ELF...");
                });
            });
            return;
        }

        if let Some(audit) = self.audit_result.clone() {
            card_frame(p).show(ui, |ui| {
                ui.horizontal(|ui| {
                    if audit.ready_to_flash {
                        draw_badge(ui, "✓ 体检通过 · 可进入预演/刷写", p.success, p.success_soft);
                    } else {
                        draw_badge(ui, "✕ 体检未通过 · 已禁止写入", p.danger, p.danger_soft);
                    }
                    if audit.is_factory_image {
                        draw_badge(ui, "已知原厂镜像", p.info, p.info_soft);
                    } else if audit.ready_to_flash {
                        draw_badge(ui, "自定义 / Astra 移植镜像", p.accent, p.accent_soft);
                    }
                    if let Some(ok) = audit.sha256sums_match {
                        if ok {
                            draw_badge(ui, "SHA256SUMS 核验一致", p.success, p.success_soft);
                        } else {
                            draw_badge(ui, "SHA256SUMS 不一致", p.danger, p.danger_soft);
                        }
                    }
                });

                ui.add_space(10.0);
                ui.horizontal_wrapped(|ui| {
                    draw_metric_card(
                        ui,
                        "分区尺寸",
                        &human_size(audit.size_bytes),
                        if audit.size_ok { p.success } else { p.danger },
                        p,
                    );
                    if let Some(sb) = &audit.superblock {
                        draw_metric_card(
                            ui,
                            "ext2 超级块",
                            if sb.valid_ext2 { "0xEF53 正常" } else { "无效" },
                            if sb.valid_ext2 { p.success } else { p.danger },
                            p,
                        );
                        draw_metric_card(
                            ui,
                            "剩余空间",
                            &human_size((sb.free_blocks as u64) * (sb.block_size as u64)),
                            p.text_primary,
                            p,
                        );
                    }
                    if let Some(same) = audit.appfwboot_matches_leaktracer {
                        draw_metric_card(
                            ui,
                            "Boot/Tracer 一致性",
                            if same { "一致" } else { "不同" },
                            if same { p.success } else { p.warn },
                            p,
                        );
                    }
                });

                ui.add_space(8.0);
                subcard_frame(p).show(ui, |ui| {
                    ui.horizontal(|ui| {
                        ui.label(RichText::new("SHA-256:").size(11.5).color(p.text_muted));
                        ui.label(RichText::new(&audit.sha256).monospace().size(12.0));
                        if ui.small_button("复制").clicked() {
                            ui.ctx().copy_text(audit.sha256.clone());
                            self.toast_info = Some("已复制镜像 SHA-256".into());
                        }
                    });
                });

                if !audit.errors.is_empty() {
                    ui.add_space(8.0);
                    banner_frame(p.danger_soft, p.danger).show(ui, |ui| {
                        for err in &audit.errors {
                            ui.label(RichText::new(format!("✕ {err}")).color(p.danger));
                        }
                    });
                }
                if !audit.warnings.is_empty() {
                    ui.add_space(6.0);
                    banner_frame(p.warn_soft, p.warn).show(ui, |ui| {
                        for w in &audit.warnings {
                            ui.label(RichText::new(format!("⚠ {w}")).color(p.warn));
                        }
                    });
                }

                // 折叠式内部 ELF 明细抽屉
                ui.add_space(8.0);
                egui::CollapsingHeader::new(
                    RichText::new("展开内部关键 ELF 审计明细（5 项）").size(12.5).color(p.text_secondary),
                )
                .show(ui, |ui| {
                    for f in &audit.internal_files {
                        ui.horizontal(|ui| {
                            let mark = if f.exists { "✓" } else { "✕" };
                            let col = if f.exists { p.success } else { p.danger };
                            ui.label(RichText::new(mark).color(col).strong());
                            ui.label(RichText::new(&f.path).monospace().size(12.0));
                            ui.label(
                                RichText::new(if f.exists {
                                    human_size(f.size)
                                } else {
                                    "缺失".into()
                                })
                                .size(11.5)
                                .color(p.text_muted),
                            );
                            if let Some(sha) = &f.sha256 {
                                ui.label(
                                    RichText::new(format!("{}…", &sha[..16.min(sha.len())]))
                                        .monospace()
                                        .size(11.0)
                                        .color(p.text_muted),
                                );
                            }
                        });
                    }
                });

                ui.add_space(10.0);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui
                        .add_enabled(audit.ready_to_flash, primary_button("下一步：选择通道 →", p))
                        .clicked()
                    {
                        self.wizard_step = 1;
                    }
                });
            });
        }
    }

    fn draw_step_channel(&mut self, ui: &mut Ui, p: &Palette) {
        card_frame(p).show(ui, |ui| {
            ui.label(RichText::new("第二步 · 选择传输通道与刷写策略").size(15.5).strong());
            ui.add_space(10.0);

            ui.columns(2, |cols| {
                for (i, (kind, title, sub)) in [
                    (
                        TransportKind::Fastboot,
                        "有线 Fastboot（推荐）",
                        "18D1:4EE0 · 稳定高速 · 支持 1 MiB Sparse 与全分区回读校验",
                    ),
                    (
                        TransportKind::Wifi,
                        "Wi-Fi 无线 (TCP 7777)",
                        "免拆线 · 连接相机 zve10_agent.so · 推荐搭配差量刷写",
                    ),
                ]
                .into_iter()
                .enumerate()
                {
                    let active = self.transport == kind;
                    let frame = egui::Frame::new()
                        .fill(if active { p.accent_soft } else { p.bg_subtle })
                        .stroke(egui::Stroke::new(
                            if active { 1.6_f32 } else { 1.0_f32 },
                            if active { p.accent } else { p.border },
                        ))
                        .corner_radius(egui::CornerRadius::same(10))
                        .inner_margin(egui::Margin::same(14));
                    let resp = frame
                        .show(&mut cols[i], |ui| {
                            ui.set_width(ui.available_width());
                            ui.label(
                                RichText::new(title)
                                    .size(14.0)
                                    .color(if active { p.accent } else { p.text_primary })
                                    .strong(),
                            );
                            ui.add_space(3.0);
                            ui.label(RichText::new(sub).size(11.5).color(p.text_secondary));
                        })
                        .response
                        .interact(egui::Sense::click());
                    if resp.clicked() {
                        self.transport = kind;
                    }
                }
            });

            if self.transport == TransportKind::Wifi {
                ui.add_space(10.0);
                subcard_frame(p).show(ui, |ui| {
                    ui.label(RichText::new("Wi-Fi 相机地址").size(12.5).strong());
                    ui.horizontal(|ui| {
                        ui.label("IP:");
                        ui.add(egui::TextEdit::singleline(&mut self.wifi_ip).desired_width(160.0));
                        ui.label("端口:");
                        ui.add(egui::DragValue::new(&mut self.wifi_port).range(1..=65535));
                        if ui
                            .add_enabled(
                                self.app_mode == AppMode::Hardware && !self.wifi_scanning,
                                egui::Button::new("📡 扫描局域网 7777"),
                            )
                            .clicked()
                        {
                            self.trigger_wifi_scan();
                        }
                        if self.wifi_scanning {
                            ui.spinner();
                        }
                    });
                    if !self.wifi_candidates.is_empty() {
                        ui.horizontal_wrapped(|ui| {
                            for c in self.wifi_candidates.clone() {
                                if ui
                                    .small_button(format!("{}:{} ({:.1}ms)", c.ip, c.port, c.latency_ms))
                                    .clicked()
                                {
                                    self.wifi_ip = c.ip;
                                    self.wifi_port = c.port;
                                }
                            }
                        });
                    }
                });
            }

            ui.add_space(12.0);
            ui.horizontal(|ui| {
                ui.label(RichText::new("写入方式：").strong());
                ui.selectable_value(&mut self.flash_mode, FlashMode::Full, "全量写入 (300 MiB)");
                ui.selectable_value(
                    &mut self.flash_mode,
                    FlashMode::Diff,
                    "差量写入（仅写改动区块，极速）",
                );
            });

            if self.flash_mode == FlashMode::Diff {
                ui.add_space(6.0);
                subcard_frame(p).show(ui, |ui| {
                    ui.label(
                        RichText::new("差量基准镜像（须与相机当前分区内容一致，写入前会回读验证跳过区间）")
                            .size(12.0)
                            .color(p.text_secondary),
                    );
                    ui.horizontal(|ui| {
                        ui.add(
                            egui::TextEdit::singleline(&mut self.base_image_path)
                                .hint_text("选择旧版本 .bin / .zip 作为差量基准...")
                                .desired_width((ui.available_width() - 210.0).max(160.0)),
                        );
                        if ui.button("📂 选择基准...").clicked() {
                            if let Some(file) = rfd::FileDialog::new()
                                .add_filter("基准镜像 (.bin / .zip)", &["bin", "zip"])
                                .pick_file()
                            {
                                self.base_image_path = file.to_string_lossy().to_string();
                                self.trigger_diff();
                            }
                        }
                        if ui.button("⚖ 计算差量").clicked() {
                            self.trigger_diff();
                        }
                    });
                    if self.diff_loading {
                        ui.horizontal(|ui| {
                            ui.spinner();
                            ui.label("正在逐块比对 300 MiB 镜像差异...");
                        });
                    }
                    if let Some(err) = &self.diff_error {
                        ui.label(RichText::new(format!("✕ {err}")).color(p.danger));
                    }
                    if let Some(diff) = &self.diff_result {
                        ui.add_space(6.0);
                        ui.horizontal_wrapped(|ui| {
                            draw_metric_card(
                                ui,
                                "变更块数",
                                &format!("{} / {}", diff.changed_chunks, diff.total_chunks),
                                p.accent,
                                p,
                            );
                            draw_metric_card(
                                ui,
                                "实际写入量",
                                &human_size(diff.changed_bytes),
                                p.info,
                                p,
                            );
                            draw_metric_card(
                                ui,
                                "Fastboot 预估",
                                &format_duration(diff.est_fastboot_sec),
                                p.text_primary,
                                p,
                            );
                            draw_metric_card(
                                ui,
                                "Wi-Fi 预估",
                                &format_duration(diff.est_wifi_sec),
                                p.text_primary,
                                p,
                            );
                        });
                    }
                });
            }

            // 可折叠的专业参数抽屉（默认收起，保持主界面清爽）
            ui.add_space(10.0);
            egui::CollapsingHeader::new(
                RichText::new("⚙ 高级与专业参数（默认已采用安全推荐值）")
                    .size(12.5)
                    .color(p.text_secondary),
            )
            .default_open(self.show_advanced)
            .show(ui, |ui| {
                self.show_advanced = true;
                subcard_frame(p).show(ui, |ui| {
                    ui.horizontal(|ui| {
                        ui.label("分块大小 (KiB):");
                        for kb in [64u32, 128, 256, 512, 1024] {
                            ui.selectable_value(&mut self.chunk_kb, kb, format!("{kb} KiB"));
                        }
                    });
                    ui.checkbox(
                        &mut self.verify_after_write,
                        "写后自动回读校验（强烈建议保持开启；Fastboot 全分区 SHA-256 / Wi-Fi 逐块回读）",
                    );
                    ui.checkbox(
                        &mut self.reset_progress,
                        "忽略历史断点，从头重新规划写入（预演不改动断点文件）",
                    );
                    if self.transport == TransportKind::Wifi {
                        ui.checkbox(
                            &mut self.wifi_auto_reset_fuse,
                            "Wi-Fi 刷写前自动清零 /setting/astra/fail_v2 熔断计数",
                        );
                        ui.horizontal(|ui| {
                            ui.label("自定义扫描网段（可选）:");
                            ui.add(
                                egui::TextEdit::singleline(&mut self.wifi_custom_subnet)
                                    .hint_text("例如 192.168.122.0/24")
                                    .desired_width(180.0),
                            );
                        });
                    }
                });
            });

            ui.add_space(12.0);
            ui.horizontal(|ui| {
                if ui.button("← 上一步").clicked() {
                    self.wizard_step = 0;
                }
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.add(primary_button("下一步：预演核对 →", p)).clicked() {
                        self.wizard_step = 2;
                    }
                });
            });
        });
    }

    fn draw_step_preview(&mut self, ui: &mut Ui, p: &Palette) {
        let running = self.runner.is_running();
        let snap = self.runner.snapshot();

        card_frame(p).show(ui, |ui| {
            ui.label(RichText::new("第三步 · 离线预演与相机状态核对").size(15.5).strong());
            ui.add_space(8.0);

            if !self.backup_overview.complete_factory_ready {
                banner_frame(p.warn_soft, p.warn).show(ui, |ui| {
                    ui.label(
                        RichText::new(format!(
                            "⚠ 默认备份目录未确认完整原厂备份（nflasha15: {}；nflasha5: {}）。真机刷写前请务必确认你持有完整原厂备份。",
                            self.backup_overview.nflasha15.detail,
                            self.backup_overview.nflasha5.detail
                        ))
                        .color(p.warn),
                    );
                });
                ui.add_space(8.0);
            }

            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!running, primary_button("🧪 执行离线预演（零写入）", p))
                    .clicked()
                {
                    self.start_flash_job(true);
                }
                if ui
                    .add_enabled(
                        self.app_mode == AppMode::Hardware && !self.probe_loading && !running,
                        egui::Button::new("🔍 探测相机遥测"),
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
                ui.add_space(10.0);
                subcard_frame(p).show(ui, |ui| {
                    ui.label(RichText::new("离线预演报告（零硬件写入）").color(p.success).strong());
                    for line in &snap.summary_lines {
                        ui.label(RichText::new(line).monospace().size(12.0));
                    }
                    if !snap.block_states.is_empty() {
                        ui.add_space(6.0);
                        draw_block_heatmap(ui, &snap.block_states, p);
                    }
                });
            }

            if let Some(probe) = &self.probe_result {
                ui.add_space(10.0);
                subcard_frame(p).show(ui, |ui| {
                    ui.horizontal(|ui| {
                        ui.label(RichText::new("相机实时遥测").strong());
                        if probe.connected {
                            draw_badge(ui, &format!("已连接 · {}", probe.identity), p.success, p.success_soft);
                        } else {
                            draw_badge(ui, "未连接", p.danger, p.danger_soft);
                        }
                    });
                    if let Some(err) = &probe.error {
                        ui.label(RichText::new(format!("✕ {err}")).color(p.danger));
                    }
                    for note in &probe.notes {
                        ui.label(RichText::new(format!("• {note}")).size(12.0).color(p.text_secondary));
                    }
                });
            }

            ui.add_space(12.0);
            ui.horizontal(|ui| {
                if ui.button("← 上一步").clicked() {
                    self.wizard_step = 1;
                }
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.add(primary_button("下一步：执行刷写 →", p)).clicked() {
                        self.wizard_step = 3;
                    }
                });
            });
        });
    }

    fn draw_step_execute(&mut self, ui: &mut Ui, p: &Palette) {
        let snap = self.runner.snapshot();
        let running = snap.state == JobState::Running;
        let can_real_flash = self.app_mode == AppMode::Hardware
            && !running
            && self.audit_result.as_ref().is_some_and(|a| a.ready_to_flash);

        card_frame(p).show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.label(RichText::new("第四步 · 执行刷写与实时回读监控").size(15.5).strong());
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let (txt, fg, bg) = match snap.state {
                        JobState::Idle => ("空闲就绪", p.text_muted, p.bg_subtle),
                        JobState::Running => ("执行中", p.accent, p.accent_soft),
                        JobState::Succeeded => ("已完成", p.success, p.success_soft),
                        JobState::Failed => ("失败", p.danger, p.danger_soft),
                        JobState::Cancelled => ("已中止", p.warn, p.warn_soft),
                    };
                    draw_badge(ui, txt, fg, bg);
                });
            });

            if self.app_mode == AppMode::Offline {
                ui.add_space(8.0);
                banner_frame(p.info_soft, p.info).show(ui, |ui| {
                    ui.label(
                        RichText::new("当前处于离线安全模式，仅可运行「离线预演」。如需真实写入相机，请在顶部切换至「硬件连接模式」。")
                            .color(p.info),
                    );
                });
            }

            ui.add_space(10.0);
            ui.horizontal(|ui| {
                if ui
                    .add_enabled(!running, egui::Button::new("🧪 离线预演（零写入）"))
                    .clicked()
                {
                    self.start_flash_job(true);
                }
                if ui
                    .add_enabled(can_real_flash, primary_button("🚀 开始正式刷入 nflasha15", p))
                    .clicked()
                {
                    self.ack = SafetyAck::default();
                    self.modal = Some(PendingModal::ConfirmFlash);
                }
                if running && ui.add(danger_button("⏹ 请求中止", p)).clicked() {
                    if snap.dry_run {
                        self.runner.request_cancel();
                    } else {
                        self.modal = Some(PendingModal::ConfirmCancelWrite);
                    }
                }
            });

            ui.add_space(12.0);
            let frac = (snap.progress_pct / 100.0).clamp(0.0, 1.0);
            ui.add(
                egui::ProgressBar::new(frac)
                    .text(format!("{:.1}% · {}", snap.progress_pct, snap.message))
                    .desired_height(22.0),
            );

            ui.add_space(10.0);
            ui.horizontal_wrapped(|ui| {
                draw_metric_card(ui, "当前阶段", &snap.phase, p.text_primary, p);
                draw_metric_card(
                    ui,
                    "吞吐速度",
                    &format!("{:.2} MB/s", snap.speed_mbps),
                    p.accent,
                    p,
                );
                draw_metric_card(
                    ui,
                    "预计剩余",
                    &format_duration(snap.eta_sec),
                    p.info,
                    p,
                );
                draw_metric_card(
                    ui,
                    "已用时长",
                    &format_duration(snap.elapsed_sec),
                    p.text_secondary,
                    p,
                );
            });

            if !snap.block_states.is_empty() {
                ui.add_space(10.0);
                ui.label(RichText::new("nflasha15 分区区块写入/校验热力图").size(12.0).color(p.text_secondary));
                ui.add_space(4.0);
                draw_block_heatmap(ui, &snap.block_states, p);
            }

            if let Some(err) = &snap.error {
                ui.add_space(10.0);
                banner_frame(p.danger_soft, p.danger).show(ui, |ui| {
                    ui.label(RichText::new(format!("✕ {err}")).color(p.danger));
                });
            }

            if !snap.summary_lines.is_empty() {
                ui.add_space(10.0);
                subcard_frame(p).show(ui, |ui| {
                    ui.label(RichText::new("任务结果摘要").strong().color(p.success));
                    for line in &snap.summary_lines {
                        ui.label(RichText::new(line).monospace().size(12.0));
                    }
                });
            }
        });
    }

    fn draw_backup_rescue(&mut self, ui: &mut Ui, p: &Palette) {
        let hw = self.app_mode == AppMode::Hardware;
        let running = self.runner.is_running();

        if !hw {
            banner_frame(p.info_soft, p.info).show(ui, |ui| {
                ui.label(
                    RichText::new("当前处于离线安全模式。如需备份、Pico 注入、清熔断或救砖恢复，请先在顶部切换至「硬件连接模式」。")
                        .color(p.info),
                );
            });
            ui.add_space(10.0);
        }

        // 1. 分区备份
        card_frame(p).show(ui, |ui| {
            ui.label(RichText::new("1. 原厂分区安全备份（自动 snapshot 防覆盖）").size(14.5).strong());
            ui.add_space(6.0);
            ui.checkbox(
                &mut self.backup_include_wbi,
                "同时备份 nflasha5 (60 MiB WBI1 暖启动引导分区，强烈推荐)",
            );
            ui.add_space(6.0);
            ui.horizontal_wrapped(|ui| {
                if ui
                    .add_enabled(hw && !running, primary_button("💾 Fastboot 备份分区", p))
                    .clicked()
                {
                    let root = self.work_root.clone();
                    let inc = self.backup_include_wbi;
                    let _ = self.runner.start("backup", "fastboot", false, move |sink| {
                        FastbootTransport::new(root.clone())
                            .backup_partitions(&root.join("firmware").join("backup"), inc, &sink)
                    });
                }
                if ui
                    .add_enabled(hw && !running, egui::Button::new("💾 Wi-Fi 备份分区"))
                    .clicked()
                {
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
                if ui
                    .add_enabled(hw && !running, egui::Button::new("💾 USB Jiritsu 备份分区"))
                    .clicked()
                {
                    let root = self.work_root.clone();
                    let inc = self.backup_include_wbi;
                    let _ = self.runner.start("backup", "usb_jiritsu", false, move |sink| {
                        UsbJiritsuTransport::new(root.clone())
                            .backup_partitions(&root.join("firmware").join("backup"), inc, &sink)
                    });
                }
            });
        });

        ui.add_space(10.0);

        // 2. Pico 注入 & USB/Wi-Fi 维护工具
        card_frame(p).show(ui, |ui| {
            ui.label(RichText::new("2. Pico 串口注入与维护工具").size(14.5).strong());
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.label("Pico 串口:");
                egui::ComboBox::from_id_salt("pico_port_combo")
                    .selected_text(if self.selected_pico_port.is_empty() {
                        "未选择串口".to_string()
                    } else {
                        self.selected_pico_port.clone()
                    })
                    .show_ui(ui, |ui| {
                        for sp in &self.serial_ports {
                            let lbl = if sp.is_pico_candidate {
                                format!("★ {} ({})", sp.port, sp.description)
                            } else {
                                format!("{} ({})", sp.port, sp.description)
                            };
                            ui.selectable_value(&mut self.selected_pico_port, sp.port.clone(), lbl);
                        }
                    });
                ui.label("窗口(秒):");
                ui.add(egui::DragValue::new(&mut self.pico_duration).range(5..=120));
                ui.checkbox(&mut self.pico_no_reset, "跳过 GP27 复位");
                if ui
                    .add_enabled(hw && !running, primary_button("⚡ 启动 Pico 注入", p))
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

            ui.add_space(8.0);
            ui.horizontal_wrapped(|ui| {
                if ui
                    .add_enabled(hw && !running, egui::Button::new("🧹 Wi-Fi 清熔断 (fail_v2=0)"))
                    .clicked()
                {
                    let root = self.work_root.clone();
                    let ip = self.wifi_ip.clone();
                    let port = self.wifi_port;
                    let _ = self.runner.start("reset_fuse", "wifi", false, move |sink| {
                        WifiFlashTransport::new(root).reset_astra_fuse(&ip, port, &sink)
                    });
                }
                if ui
                    .add_enabled(hw && !running, egui::Button::new("🧹 USB Jiritsu 清熔断"))
                    .clicked()
                {
                    let root = self.work_root.clone();
                    let _ = self.runner.start("reset_fuse", "usb_jiritsu", false, move |sink| {
                        UsbJiritsuTransport::new(root).reset_astra_fuse(&sink)
                    });
                }
                if ui
                    .add_enabled(hw && !running, egui::Button::new("🔄 Wi-Fi 重启相机"))
                    .clicked()
                {
                    let root = self.work_root.clone();
                    let ip = self.wifi_ip.clone();
                    let port = self.wifi_port;
                    let _ = self.runner.start("reboot", "wifi", false, move |sink| {
                        WifiFlashTransport::new(root).reboot_camera(&ip, port, &sink)
                    });
                }
            });

            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.checkbox(
                    &mut self.deploy_enable_preload,
                    "部署 Wi-Fi Agent 时同步写入 /etc/ld.so.preload 开机自启（保留 libefence.so）",
                );
                if ui
                    .add_enabled(hw && !running, egui::Button::new("📶 USB 推送 zve10_agent.so"))
                    .clicked()
                {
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
        });

        ui.add_space(10.0);

        // 3. 原厂恢复 & WBI1 独立修复
        card_frame(p).show(ui, |ui| {
            ui.label(RichText::new("3. 救砖恢复（原厂 /usr 与 WBI1 严格分离）").size(14.5).strong());
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.label("原厂 nflasha15:");
                ui.add(
                    egui::TextEdit::singleline(&mut self.factory_a15_path)
                        .desired_width((ui.available_width() - 260.0).max(160.0)),
                );
                if ui.button("📂 浏览").clicked() {
                    if let Some(f) = rfd::FileDialog::new().add_filter("BIN", &["bin"]).pick_file() {
                        self.factory_a15_path = f.to_string_lossy().to_string();
                    }
                }
                if ui
                    .add_enabled(hw && !running, primary_button("🚑 恢复原厂 /usr", p))
                    .clicked()
                {
                    self.ack = SafetyAck::default();
                    self.modal = Some(PendingModal::ConfirmRestoreFactory);
                }
            });

            ui.add_space(6.0);
            ui.horizontal(|ui| {
                ui.label("原厂 nflasha5:");
                ui.add(
                    egui::TextEdit::singleline(&mut self.factory_a5_path)
                        .desired_width((ui.available_width() - 260.0).max(160.0)),
                );
                if ui.button("📂 浏览").clicked() {
                    if let Some(f) = rfd::FileDialog::new().add_filter("BIN", &["bin"]).pick_file() {
                        self.factory_a5_path = f.to_string_lossy().to_string();
                    }
                }
                if ui
                    .add_enabled(hw && !running, danger_button("⚠ 独立修复 WBI1 (512B)", p))
                    .clicked()
                {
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

        card_frame(p).show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.label(RichText::new("诊断与实时控制台日志").size(15.5).strong());
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui.button("📋 复制全部日志").clicked() {
                        ui.ctx().copy_text(snap.logs.join("\n"));
                        self.toast_info = Some("已复制全部日志到剪贴板".into());
                    }
                    if ui
                        .add_enabled(hw && !running, egui::Button::new("📥 Wi-Fi 拉取开机日志"))
                        .clicked()
                    {
                        let root = self.work_root.clone();
                        let ip = self.wifi_ip.clone();
                        let port = self.wifi_port;
                        let out = root.join("build_out").join("flasher_logs");
                        let _ = self.runner.start("extract_logs", "wifi", false, move |sink| {
                            WifiFlashTransport::new(root).pull_boot_logs(&ip, port, &out, &sink)
                        });
                    }
                    if ui
                        .add_enabled(hw && !running, egui::Button::new("📥 Fastboot 提取 FAT 日志"))
                        .clicked()
                    {
                        let root = self.work_root.clone();
                        let out = root.join("build_out").join("flasher_logs");
                        let _ = self.runner.start("extract_logs", "fastboot", false, move |sink| {
                            FastbootTransport::new(root).extract_fat_logs(&out, &sink)
                        });
                    }
                });
            });

            ui.add_space(8.0);
            egui::Frame::new()
                .fill(p.bg_input)
                .stroke(egui::Stroke::new(1.0_f32, p.border))
                .corner_radius(egui::CornerRadius::same(8))
                .inner_margin(egui::Margin::same(10))
                .show(ui, |ui| {
                    ScrollArea::vertical()
                        .auto_shrink([false; 2])
                        .stick_to_bottom(true)
                        .max_height(430.0)
                        .show(ui, |ui| {
                            if snap.logs.is_empty() {
                                ui.label(RichText::new("暂无运行日志。执行体检、预演或硬件任务后将实时输出。").color(p.text_muted));
                            } else {
                                for line in &snap.logs {
                                    ui.label(RichText::new(line).monospace().size(12.0));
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
            PendingModal::ConfirmFlash => "正式刷写二次安全确认",
            PendingModal::ConfirmRestoreFactory => "原厂 /usr 恢复二次确认",
            PendingModal::ConfirmRestoreWbi => "高风险 WBI1 引导头写入双重确认",
            PendingModal::ConfirmCancelWrite => "确认中止正在进行的硬件写入？",
            PendingModal::ConfirmDeployPreload => "确认写入 /etc/ld.so.preload？",
        };

        egui::Window::new(title)
            .collapsible(false)
            .resizable(false)
            .anchor(egui::Align2::CENTER_CENTER, [0.0, 0.0])
            .min_width(470.0)
            .show(ctx, |ui| {
                match modal {
                    PendingModal::EnableHardware => {
                        ui.label("切换至硬件连接模式后，本软件将允许枚举本机 USB 设备、串口与扫描局域网 TCP 7777。");
                        ui.add_space(4.0);
                        ui.label(RichText::new("注：任何真实写入、原厂恢复与 WBI1 修复仍会强制要求二次安全确认。").color(p.text_secondary));
                        ui.add_space(12.0);
                        ui.horizontal(|ui| {
                            if ui.button("保持离线").clicked() {
                                self.modal = None;
                            }
                            if ui.add(primary_button("确认进入硬件模式", p)).clicked() {
                                self.app_mode = AppMode::Hardware;
                                self.modal = None;
                                self.trigger_refresh_system();
                                self.toast_info = Some("已启用硬件连接模式".into());
                            }
                        });
                    }
                    PendingModal::ConfirmFlash => {
                        if let Some(a) = &self.audit_result {
                            ui.label(format!("目标镜像: {}", a.path.display()));
                            ui.label(RichText::new(format!("SHA-256 : {}", a.sha256)).monospace().size(11.5));
                        }
                        ui.label(format!(
                            "传输通道: {} · 写后回读校验: {}",
                            self.transport.display_name(),
                            if self.verify_after_write { "开启（推荐）" } else { "已关闭（存在风险）" }
                        ));
                        if !self.backup_overview.complete_factory_ready {
                            ui.add_space(6.0);
                            banner_frame(p.warn_soft, p.warn).show(ui, |ui| {
                                ui.label(RichText::new("⚠ 默认目录未发现已确认的完整原厂备份，请确认已在其他位置妥善保存！").color(p.warn));
                            });
                        }
                        ui.add_space(8.0);
                        ui.checkbox(&mut self.ack.has_backup, "我已核实并妥善保存本机原厂 nflasha15 + nflasha5 完整备份");
                        ui.checkbox(&mut self.ack.understands_risk, "我确认目标分区仅限 nflasha15，刷写期间不断电、不拔线");
                        ui.add_space(10.0);
                        ui.horizontal(|ui| {
                            if ui.button("取消").clicked() {
                                self.modal = None;
                            }
                            let ready = validate_safety_ack(&self.ack, false).is_ok();
                            if ui.add_enabled(ready, primary_button("确认开始正式刷入", p)).clicked() {
                                self.modal = None;
                                self.start_flash_job(false);
                            }
                        });
                    }
                    PendingModal::ConfirmRestoreFactory => {
                        ui.label(format!("原厂镜像路径: {}", self.factory_a15_path));
                        ui.label("将通过 Fastboot 校验已知原厂 SHA-256、强制全量写入 nflasha15 并全分区回读验证，不会改动 WBI1。");
                        ui.add_space(8.0);
                        ui.checkbox(&mut self.ack.has_backup, "我已核实此文件为有效原厂备份");
                        ui.checkbox(&mut self.ack.understands_risk, "我确认相机处于 Fastboot 且电量充足");
                        ui.add_space(10.0);
                        ui.horizontal(|ui| {
                            if ui.button("取消").clicked() {
                                self.modal = None;
                            }
                            let ready = validate_safety_ack(&self.ack, false).is_ok();
                            if ui.add_enabled(ready, primary_button("确认恢复原厂 /usr", p)).clicked() {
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
                    }
                    PendingModal::ConfirmRestoreWbi => {
                        banner_frame(p.danger_soft, p.danger).show(ui, |ui| {
                            ui.label(RichText::new("⚠ 高风险操作：仅在确认 WBI1 引导头损坏且持有本机原厂 nflasha5 备份时使用！").color(p.danger));
                        });
                        ui.add_space(6.0);
                        ui.label(format!("源文件: {}", self.factory_a5_path));
                        ui.checkbox(&mut self.ack.has_backup, "我确认这是本台相机备份的原厂 nflasha5 文件");
                        ui.checkbox(&mut self.ack.understands_risk, "我已理解写坏 0x2C000 扇区的风险");
                        ui.checkbox(&mut self.ack.confirm_wbi_write, "我明确授权向 nflasha5 写回 512 字节 WBI1 引导头并回读校验");
                        ui.add_space(10.0);
                        ui.horizontal(|ui| {
                            if ui.button("取消").clicked() {
                                self.modal = None;
                            }
                            let ready = validate_safety_ack(&self.ack, true).is_ok();
                            if ui.add_enabled(ready, danger_button("确认写回 WBI1", p)).clicked() {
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
                    }
                    PendingModal::ConfirmCancelWrite => {
                        banner_frame(p.warn_soft, p.warn).show(ui, |ui| {
                            ui.label(RichText::new("中止不会撤销已写入设备的数据！中止后请切勿拔电池或直接重启，应先核对状态再续传或恢复。").color(p.warn));
                        });
                        ui.add_space(10.0);
                        ui.horizontal(|ui| {
                            if ui.button("继续刷写").clicked() {
                                self.modal = None;
                            }
                            if ui.add(danger_button("确认请求中止", p)).clicked() {
                                self.runner.request_cancel();
                                self.modal = None;
                            }
                        });
                    }
                    PendingModal::ConfirmDeployPreload => {
                        ui.label("将在核对 /log/zve10_agent.so SHA-256 完全一致后，写入 /etc/ld.so.preload（保留 /usr/tool/libefence.so）。");
                        ui.add_space(8.0);
                        ui.checkbox(&mut self.ack.has_backup, "我已持有原厂备份与 Pico Fastboot 救砖条件");
                        ui.checkbox(&mut self.ack.understands_risk, "我确认写入 ld.so.preload 开机自启 Wi-Fi Agent");
                        ui.add_space(10.0);
                        ui.horizontal(|ui| {
                            if ui.button("取消").clicked() {
                                self.modal = None;
                            }
                            let ready = validate_safety_ack(&self.ack, false).is_ok();
                            if ui.add_enabled(ready, primary_button("确认部署并启用自启", p)).clicked() {
                                let root = self.work_root.clone();
                                self.modal = None;
                                let _ = self.runner.start("deploy_agent", "usb_jiritsu", false, move |sink| {
                                    UsbJiritsuTransport::new(root).deploy_wifi_agent(true, &sink)
                                });
                            }
                        });
                    }
                }
            });
    }
}

impl eframe::App for AstraFlasherApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.poll_bg();
        self.handle_dropped_files(ctx);
        let p = apply_theme(ctx, self.theme);

        if self.runner.is_running() || self.audit_loading || self.diff_loading || self.probe_loading || self.wifi_scanning {
            ctx.request_repaint_after(std::time::Duration::from_millis(80));
        }

        egui::TopBottomPanel::top("astra_topbar")
            .frame(
                egui::Frame::new()
                    .fill(p.bg_card)
                    .stroke(egui::Stroke::new(1.0_f32, p.border))
                    .inner_margin(egui::Margin::symmetric(16, 10)),
            )
            .show(ctx, |ui| self.draw_topbar(ui, &p));

        egui::SidePanel::left("astra_sidebar")
            .resizable(false)
            .exact_width(196.0)
            .frame(
                egui::Frame::new()
                    .fill(p.bg_sidebar)
                    .stroke(egui::Stroke::new(1.0_f32, p.border))
                    .inner_margin(egui::Margin::same(12)),
            )
            .show(ctx, |ui| self.draw_sidebar(ui, &p));

        egui::CentralPanel::default()
            .frame(
                egui::Frame::new()
                    .fill(p.bg_canvas)
                    .inner_margin(egui::Margin::same(18)),
            )
            .show(ctx, |ui| {
                ScrollArea::vertical().show(ui, |ui| {
                    if let Some(err) = self.toast_error.clone() {
                        banner_frame(p.danger_soft, p.danger).show(ui, |ui| {
                            ui.horizontal(|ui| {
                                ui.label(RichText::new(format!("✕ {err}")).color(p.danger));
                                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                    if ui.small_button("关闭").clicked() {
                                        self.toast_error = None;
                                    }
                                });
                            });
                        });
                        ui.add_space(8.0);
                    } else if let Some(info) = self.toast_info.clone() {
                        banner_frame(p.success_soft, p.success).show(ui, |ui| {
                            ui.horizontal(|ui| {
                                ui.label(RichText::new(format!("✓ {info}")).color(p.success));
                                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                    if ui.small_button("关闭").clicked() {
                                        self.toast_info = None;
                                    }
                                });
                            });
                        });
                        ui.add_space(8.0);
                    }

                    match self.nav {
                        NavPage::Wizard => self.draw_wizard(ui, &p),
                        NavPage::BackupRescue => self.draw_backup_rescue(ui, &p),
                        NavPage::Logs => self.draw_logs_page(ui, &p),
                    }
                });
            });

        self.draw_modal(ctx, &p);
    }
}
