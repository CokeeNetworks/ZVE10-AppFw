//! 极简轻盈现代浅/深双主题系统（Airy Precision Minimalism）。
//!
//! 设计原则：
//! - 95% 中性留白与细腻灰阶，彻底告别“框中套框”的厚重仪表感
//! - 单一收敛强调色，状态仅以微圆点 + 柔色文本表达
//! - 优雅的字号层级与更宽裕的呼吸间距

use egui::{Color32, CornerRadius, FontData, FontDefinitions, FontFamily, Stroke, Visuals};
use std::path::Path;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ThemeMode {
    Light,
    Dark,
}

#[derive(Debug, Clone, Copy)]
pub struct Palette {
    pub bg: Color32,
    pub surface: Color32,
    pub surface_muted: Color32,
    pub hover: Color32,
    pub line: Color32,
    pub line_strong: Color32,
    pub text: Color32,
    pub text_sub: Color32,
    pub text_muted: Color32,
    pub accent: Color32,
    pub accent_tint: Color32,
    pub success: Color32,
    pub success_tint: Color32,
    pub warn: Color32,
    pub warn_tint: Color32,
    pub danger: Color32,
    pub danger_tint: Color32,
}

impl Palette {
    pub fn for_mode(mode: ThemeMode) -> Self {
        match mode {
            ThemeMode::Light => Self {
                bg: Color32::from_rgb(250, 250, 252),
                surface: Color32::from_rgb(255, 255, 255),
                surface_muted: Color32::from_rgb(243, 245, 248),
                hover: Color32::from_rgb(236, 239, 244),
                line: Color32::from_rgb(232, 235, 240),
                line_strong: Color32::from_rgb(206, 212, 222),
                text: Color32::from_rgb(22, 26, 33),
                text_sub: Color32::from_rgb(92, 102, 118),
                text_muted: Color32::from_rgb(144, 154, 170),
                // 克制高级的深碳暖橙，仅用于主 CTA 与关键激活态
                accent: Color32::from_rgb(225, 76, 34),
                accent_tint: Color32::from_rgba_unmultiplied(225, 76, 34, 18),
                success: Color32::from_rgb(16, 152, 104),
                success_tint: Color32::from_rgba_unmultiplied(16, 152, 104, 18),
                warn: Color32::from_rgb(194, 118, 12),
                warn_tint: Color32::from_rgba_unmultiplied(194, 118, 12, 18),
                danger: Color32::from_rgb(212, 48, 48),
                danger_tint: Color32::from_rgba_unmultiplied(212, 48, 48, 18),
            },
            ThemeMode::Dark => Self {
                bg: Color32::from_rgb(18, 20, 24),
                surface: Color32::from_rgb(24, 27, 33),
                surface_muted: Color32::from_rgb(31, 35, 43),
                hover: Color32::from_rgb(39, 44, 54),
                line: Color32::from_rgb(41, 46, 56),
                line_strong: Color32::from_rgb(62, 69, 84),
                text: Color32::from_rgb(236, 239, 244),
                text_sub: Color32::from_rgb(154, 163, 178),
                text_muted: Color32::from_rgb(104, 113, 128),
                accent: Color32::from_rgb(242, 98, 52),
                accent_tint: Color32::from_rgba_unmultiplied(242, 98, 52, 26),
                success: Color32::from_rgb(48, 198, 146),
                success_tint: Color32::from_rgba_unmultiplied(48, 198, 146, 24),
                warn: Color32::from_rgb(238, 178, 62),
                warn_tint: Color32::from_rgba_unmultiplied(238, 178, 62, 24),
                danger: Color32::from_rgb(236, 86, 86),
                danger_tint: Color32::from_rgba_unmultiplied(236, 86, 86, 24),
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
    visuals.panel_fill = p.bg;
    visuals.window_fill = p.surface;
    visuals.faint_bg_color = p.surface_muted;
    visuals.extreme_bg_color = p.surface;
    visuals.override_text_color = Some(p.text);
    visuals.selection.bg_fill = p.accent_tint;
    visuals.selection.stroke = Stroke::new(1.0_f32, p.accent);
    visuals.window_corner_radius = CornerRadius::same(14);
    visuals.window_stroke = Stroke::new(1.0_f32, p.line_strong);

    // 轻盈低对比控件，避免处处黑框
    visuals.widgets.noninteractive.bg_fill = p.surface;
    visuals.widgets.noninteractive.bg_stroke = Stroke::new(1.0_f32, p.line);
    visuals.widgets.noninteractive.fg_stroke = Stroke::new(1.0_f32, p.text);
    visuals.widgets.noninteractive.corner_radius = CornerRadius::same(8);

    visuals.widgets.inactive.bg_fill = p.surface;
    visuals.widgets.inactive.weak_bg_fill = p.surface_muted;
    visuals.widgets.inactive.bg_stroke = Stroke::new(1.0_f32, p.line_strong);
    visuals.widgets.inactive.fg_stroke = Stroke::new(1.0_f32, p.text);
    visuals.widgets.inactive.corner_radius = CornerRadius::same(4);

    visuals.widgets.hovered.bg_fill = p.hover;
    visuals.widgets.hovered.weak_bg_fill = p.hover;
    visuals.widgets.hovered.bg_stroke = Stroke::new(1.0_f32, p.line_strong);
    visuals.widgets.hovered.fg_stroke = Stroke::new(1.0_f32, p.text);
    visuals.widgets.hovered.corner_radius = CornerRadius::same(4);

    visuals.widgets.active.bg_fill = p.accent_tint;
    visuals.widgets.active.bg_stroke = Stroke::new(1.0_f32, p.accent);
    visuals.widgets.active.fg_stroke = Stroke::new(1.0_f32, p.text);
    visuals.widgets.active.corner_radius = CornerRadius::same(4);

    ctx.set_visuals(visuals);

    let mut style = (*ctx.style()).clone();
    style.spacing.item_spacing = egui::vec2(10.0, 10.0);
    style.spacing.button_padding = egui::vec2(14.0, 7.0);
    style.spacing.window_margin = egui::Margin::same(20);
    style.interaction.selectable_labels = true;
    ctx.set_style(style);

    p
}

/// 加载 Windows / macOS / Linux 系统原生中文字体，保证三平台中文清晰细腻无方块。
pub fn configure_cjk_fonts(ctx: &egui::Context) {
    let mut fonts = FontDefinitions::default();

    let cjk_candidates: &[&str] = &[
        // Windows
        r"C:\Windows\Fonts\msyh.ttc",
        r"C:\Windows\Fonts\msyh.ttf",
        r"C:\Windows\Fonts\simhei.ttf",
        r"C:\Windows\Fonts\simsun.ttc",
        // macOS
        "/System/Library/Fonts/PingFang.ttc",
        "/System/Library/Fonts/Hiragino Sans GB.ttc",
        "/System/Library/Fonts/STHeiti Medium.ttc",
        "/System/Library/Fonts/STHeiti Light.ttc",
        "/Library/Fonts/Arial Unicode.ttf",
        // Linux (Ubuntu / Debian / Fedora / Arch)
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
    ];
    let mono_candidates: &[&str] = &[
        // Windows
        r"C:\Windows\Fonts\CascadiaMono.ttf",
        r"C:\Windows\Fonts\consola.ttf",
        // macOS
        "/System/Library/Fonts/SFNSMono.ttf",
        "/System/Library/Fonts/Menlo.ttc",
        "/System/Library/Fonts/Monaco.ttf",
        // Linux
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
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

/// 64x64 矢量镜头光圈窗口图标。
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

            let color = if r <= 6.0 {
                [225, 76, 34, 255]
            } else if (14.5..=17.0).contains(&r) {
                [225, 76, 34, 230]
            } else if (23.5..=27.5).contains(&r) {
                [250, 250, 252, 255]
            } else if r <= 30.0 {
                [24, 27, 33, 255]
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
