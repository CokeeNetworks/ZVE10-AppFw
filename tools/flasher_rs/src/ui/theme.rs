//! 瑞士精密仪器浅/深双主题系统 + Windows/Linux 原生中文字体加载 + 矢量窗口图标。

use egui::{Color32, CornerRadius, FontData, FontDefinitions, FontFamily, Stroke, Visuals};
use std::path::Path;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ThemeMode {
    Light,
    Dark,
}

#[derive(Debug, Clone, Copy)]
pub struct Palette {
    #[allow(dead_code)]
    pub mode: ThemeMode,
    pub bg_canvas: Color32,
    pub bg_sidebar: Color32,
    pub bg_card: Color32,
    pub bg_subtle: Color32,
    pub bg_input: Color32,
    pub border: Color32,
    pub border_strong: Color32,
    pub text_primary: Color32,
    pub text_secondary: Color32,
    pub text_muted: Color32,
    pub accent: Color32,
    pub accent_soft: Color32,
    pub success: Color32,
    pub success_soft: Color32,
    pub warn: Color32,
    pub warn_soft: Color32,
    pub danger: Color32,
    pub danger_soft: Color32,
    pub info: Color32,
    pub info_soft: Color32,
}

impl Palette {
    pub fn for_mode(mode: ThemeMode) -> Self {
        match mode {
            ThemeMode::Light => Self {
                mode,
                bg_canvas: Color32::from_rgb(244, 246, 249),
                bg_sidebar: Color32::from_rgb(250, 251, 253),
                bg_card: Color32::from_rgb(255, 255, 255),
                bg_subtle: Color32::from_rgb(238, 241, 246),
                bg_input: Color32::from_rgb(252, 253, 255),
                border: Color32::from_rgb(222, 228, 236),
                border_strong: Color32::from_rgb(196, 205, 218),
                text_primary: Color32::from_rgb(20, 26, 35),
                text_secondary: Color32::from_rgb(84, 96, 114),
                text_muted: Color32::from_rgb(134, 146, 164),
                accent: Color32::from_rgb(230, 72, 23),
                accent_soft: Color32::from_rgba_unmultiplied(230, 72, 23, 26),
                success: Color32::from_rgb(14, 159, 110),
                success_soft: Color32::from_rgba_unmultiplied(14, 159, 110, 26),
                warn: Color32::from_rgb(202, 119, 6),
                warn_soft: Color32::from_rgba_unmultiplied(217, 119, 6, 28),
                danger: Color32::from_rgb(220, 38, 38),
                danger_soft: Color32::from_rgba_unmultiplied(220, 38, 38, 24),
                info: Color32::from_rgb(37, 99, 235),
                info_soft: Color32::from_rgba_unmultiplied(37, 99, 235, 24),
            },
            ThemeMode::Dark => Self {
                mode,
                bg_canvas: Color32::from_rgb(13, 16, 22),
                bg_sidebar: Color32::from_rgb(17, 21, 29),
                bg_card: Color32::from_rgb(22, 27, 36),
                bg_subtle: Color32::from_rgb(29, 36, 48),
                bg_input: Color32::from_rgb(15, 19, 26),
                border: Color32::from_rgb(42, 50, 64),
                border_strong: Color32::from_rgb(64, 76, 96),
                text_primary: Color32::from_rgb(236, 240, 247),
                text_secondary: Color32::from_rgb(148, 160, 178),
                text_muted: Color32::from_rgb(100, 112, 130),
                accent: Color32::from_rgb(255, 90, 31),
                accent_soft: Color32::from_rgba_unmultiplied(255, 90, 31, 36),
                success: Color32::from_rgb(45, 212, 164),
                success_soft: Color32::from_rgba_unmultiplied(45, 212, 164, 30),
                warn: Color32::from_rgb(245, 183, 59),
                warn_soft: Color32::from_rgba_unmultiplied(245, 183, 59, 32),
                danger: Color32::from_rgb(239, 68, 68),
                danger_soft: Color32::from_rgba_unmultiplied(239, 68, 68, 32),
                info: Color32::from_rgb(96, 165, 250),
                info_soft: Color32::from_rgba_unmultiplied(96, 165, 250, 32),
            },
        }
    }
}

pub fn apply_theme(ctx: &egui::Context, mode: ThemeMode) -> Palette {
    let p = Palette::for_mode(mode);
    let mut visuals = match mode {
        ThemeMode::Light => Visuals::light(),
        ThemeMode::Dark => Visuals::dark(),
    };
    visuals.panel_fill = p.bg_canvas;
    visuals.window_fill = p.bg_card;
    visuals.faint_bg_color = p.bg_subtle;
    visuals.extreme_bg_color = p.bg_input;
    visuals.override_text_color = Some(p.text_primary);
    visuals.selection.bg_fill = p.accent_soft;
    visuals.selection.stroke = Stroke::new(1.0_f32, p.accent);
    visuals.window_corner_radius = CornerRadius::same(12);
    visuals.window_stroke = Stroke::new(1.0_f32, p.border_strong);

    visuals.widgets.noninteractive.bg_fill = p.bg_card;
    visuals.widgets.noninteractive.bg_stroke = Stroke::new(1.0_f32, p.border);
    visuals.widgets.noninteractive.fg_stroke = Stroke::new(1.0_f32, p.text_primary);
    visuals.widgets.noninteractive.corner_radius = CornerRadius::same(8);

    visuals.widgets.inactive.bg_fill = p.bg_subtle;
    visuals.widgets.inactive.weak_bg_fill = p.bg_subtle;
    visuals.widgets.inactive.bg_stroke = Stroke::new(1.0_f32, p.border);
    visuals.widgets.inactive.fg_stroke = Stroke::new(1.0_f32, p.text_primary);
    visuals.widgets.inactive.corner_radius = CornerRadius::same(8);

    visuals.widgets.hovered.bg_fill = if mode == ThemeMode::Light {
        Color32::from_rgb(230, 235, 243)
    } else {
        Color32::from_rgb(38, 46, 61)
    };
    visuals.widgets.hovered.bg_stroke = Stroke::new(1.0_f32, p.accent);
    visuals.widgets.hovered.fg_stroke = Stroke::new(1.0_f32, p.text_primary);
    visuals.widgets.hovered.corner_radius = CornerRadius::same(8);

    visuals.widgets.active.bg_fill = p.accent_soft;
    visuals.widgets.active.bg_stroke = Stroke::new(1.2_f32, p.accent);
    visuals.widgets.active.fg_stroke = Stroke::new(1.0_f32, p.text_primary);
    visuals.widgets.active.corner_radius = CornerRadius::same(8);

    ctx.set_visuals(visuals);

    let mut style = (*ctx.style()).clone();
    style.spacing.item_spacing = egui::vec2(10.0, 9.0);
    style.spacing.button_padding = egui::vec2(13.0, 7.0);
    style.spacing.window_margin = egui::Margin::same(16);
    ctx.set_style(style);

    p
}

/// 加载 Windows / Linux 系统自带中文字体，确保 UI 汉字清晰锐利无方块。
pub fn configure_cjk_fonts(ctx: &egui::Context) {
    let mut fonts = FontDefinitions::default();

    let cjk_candidates: &[&str] = &[
        r"C:\Windows\Fonts\msyh.ttc",
        r"C:\Windows\Fonts\msyh.ttf",
        r"C:\Windows\Fonts\simhei.ttf",
        r"C:\Windows\Fonts\simsun.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    ];
    let mono_candidates: &[&str] = &[
        r"C:\Windows\Fonts\CascadiaMono.ttf",
        r"C:\Windows\Fonts\consola.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    ];

    for path in cjk_candidates {
        if Path::new(path).is_file() {
            if let Ok(bytes) = std::fs::read(path) {
                fonts
                    .font_data
                    .insert("sys_cjk".into(), FontData::from_owned(bytes).into());
                fonts
                    .families
                    .entry(FontFamily::Proportional)
                    .or_default()
                    .insert(0, "sys_cjk".into());
                fonts
                    .families
                    .entry(FontFamily::Monospace)
                    .or_default()
                    .push("sys_cjk".into());
                break;
            }
        }
    }

    for path in mono_candidates {
        if Path::new(path).is_file() {
            if let Ok(bytes) = std::fs::read(path) {
                fonts
                    .font_data
                    .insert("sys_mono".into(), FontData::from_owned(bytes).into());
                fonts
                    .families
                    .entry(FontFamily::Monospace)
                    .or_default()
                    .insert(0, "sys_mono".into());
                break;
            }
        }
    }

    ctx.set_fonts(fonts);
}

/// 程序内生成的 64x64 矢量镜头光圈窗口图标（无需外部 PNG 文件）。
pub fn build_app_icon() -> egui::IconData {
    let size = 64usize;
    let mut rgba = vec![0u8; size * size * 4];
    let c = (size as f32 - 1.0) * 0.5;

    for y in 0..size {
        for x in 0..size {
            let dx = x as f32 - c;
            let dy = y as f32 - c;
            let r = (dx * dx + dy * dy).sqrt();
            let idx = (y * size + x) * 4;

            let color = if r <= 6.5 {
                // Alpha 炽橙中心点
                [230, 72, 23, 255]
            } else if (14.0..=16.5).contains(&r) {
                // 内光圈环
                [230, 72, 23, 235]
            } else if (23.0..=27.5).contains(&r) {
                // 外金属环
                [244, 246, 249, 255]
            } else if r <= 30.0 {
                // 镜头深炭底盘
                [20, 26, 35, 255]
            } else {
                [0, 0, 0, 0]
            };
            rgba[idx..idx + 4].copy_from_slice(&color);
        }
    }

    egui::IconData {
        rgba,
        width: size as u32,
        height: size as u32,
    }
}
