//! 精密仪器定制组件：镜头徽标、状态胶囊、4 步向导进度条、300 格分区热力图。

use crate::models::BlockState;
use crate::ui::theme::Palette;
use egui::{Align2, Color32, CornerRadius, FontId, Frame, Margin, Pos2, Rect, RichText, Sense, Stroke, StrokeKind, Ui, Vec2};

pub fn card_frame(p: &Palette) -> Frame {
    Frame::new()
        .fill(p.bg_card)
        .stroke(Stroke::new(1.0_f32, p.border))
        .corner_radius(CornerRadius::same(11))
        .inner_margin(Margin::same(16))
}

pub fn subcard_frame(p: &Palette) -> Frame {
    Frame::new()
        .fill(p.bg_subtle)
        .stroke(Stroke::new(1.0_f32, p.border))
        .corner_radius(CornerRadius::same(9))
        .inner_margin(Margin::same(12))
}

pub fn banner_frame(bg: Color32, border: Color32) -> Frame {
    Frame::new()
        .fill(bg)
        .stroke(Stroke::new(1.0_f32, border))
        .corner_radius(CornerRadius::same(9))
        .inner_margin(Margin::symmetric(12, 9))
}

/// 绘制镜头光圈矢量徽标。
pub fn draw_lens_logo(ui: &mut Ui, p: &Palette) {
    let (rect, _) = ui.allocate_exact_size(Vec2::splat(32.0), Sense::hover());
    let painter = ui.painter();
    let center = rect.center();
    painter.circle_filled(center, 15.0, p.text_primary);
    painter.circle_stroke(center, 14.5, Stroke::new(1.8_f32, p.accent));
    painter.circle_stroke(center, 8.5, Stroke::new(1.0_f32, p.bg_card.gamma_multiply(0.75)));
    painter.circle_filled(center, 3.8, p.accent);
}

/// 绘制顶部仪器状态胶囊（带 LED 圆点）。
pub fn draw_status_pill(ui: &mut Ui, label: &str, value: &str, dot: Color32, p: &Palette) {
    Frame::new()
        .fill(p.bg_subtle)
        .stroke(Stroke::new(1.0_f32, p.border))
        .corner_radius(CornerRadius::same(20))
        .inner_margin(Margin::symmetric(10, 5))
        .show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.spacing_mut().item_spacing.x = 6.0;
                let (dot_rect, _) = ui.allocate_exact_size(Vec2::splat(8.0), Sense::hover());
                ui.painter().circle_filled(dot_rect.center(), 3.6, dot);
                ui.label(RichText::new(label).size(11.0).color(p.text_muted).strong());
                ui.label(RichText::new(value).size(11.5).color(p.text_primary));
            });
        });
}

/// 绘制紧凑标签徽章。
pub fn draw_badge(ui: &mut Ui, text: &str, fg: Color32, bg: Color32) {
    Frame::new()
        .fill(bg)
        .stroke(Stroke::new(1.0_f32, fg.gamma_multiply(0.45)))
        .corner_radius(CornerRadius::same(6))
        .inner_margin(Margin::symmetric(7, 2))
        .show(ui, |ui| {
            ui.label(RichText::new(text).size(11.0).color(fg).strong());
        });
}

/// 极简 4 步向导进度条（可点击切换步骤）。
pub fn draw_stepper(
    ui: &mut Ui,
    current: usize,
    completed: [bool; 4],
    p: &Palette,
) -> Option<usize> {
    const STEPS: [&str; 4] = ["选择镜像", "选择通道", "预演核对", "执行刷写"];
    let mut clicked = None;

    card_frame(p).inner_margin(Margin::symmetric(16, 12)).show(ui, |ui| {
        ui.columns(4, |cols| {
            for (idx, title) in STEPS.iter().enumerate() {
                let is_active = idx == current;
                let is_done = completed[idx];
                cols[idx].horizontal(|ui| {
                    let bg = if is_active {
                        p.accent
                    } else if is_done {
                        p.success
                    } else {
                        p.bg_subtle
                    };
                    let num_fg = if is_active || is_done {
                        Color32::WHITE
                    } else {
                        p.text_secondary
                    };
                    let (circle_rect, resp_c) = ui.allocate_exact_size(Vec2::splat(24.0), Sense::click());
                    ui.painter().circle_filled(circle_rect.center(), 11.5, bg);
                    let num_str = if is_done && !is_active {
                        "✓".to_string()
                    } else {
                        format!("{}", idx + 1)
                    };
                    ui.painter().text(
                        circle_rect.center(),
                        Align2::CENTER_CENTER,
                        num_str,
                        FontId::proportional(12.0),
                        num_fg,
                    );

                    let label_color = if is_active {
                        p.text_primary
                    } else if is_done {
                        p.success
                    } else {
                        p.text_secondary
                    };
                    let mut text = RichText::new(*title).size(13.5).color(label_color);
                    if is_active {
                        text = text.strong();
                    }
                    let resp_t = ui.add(egui::Label::new(text).sense(Sense::click()));
                    if resp_c.clicked() || resp_t.clicked() {
                        clicked = Some(idx);
                    }
                });
            }
        });
    });

    clicked
}

/// 绘制等宽键值指标卡。
pub fn draw_metric_card(ui: &mut Ui, title: &str, value: &str, accent_color: Color32, p: &Palette) {
    subcard_frame(p).show(ui, |ui| {
        ui.set_min_width(130.0);
        ui.label(RichText::new(title).size(11.0).color(p.text_muted));
        ui.add_space(2.0);
        ui.label(
            RichText::new(value)
                .size(15.0)
                .color(accent_color)
                .monospace()
                .strong(),
        );
    });
}

/// 绘制最多 300 格的 eMMC 分区写入/校验热力图。
pub fn draw_block_heatmap(ui: &mut Ui, states: &[BlockState], p: &Palette) {
    if states.is_empty() {
        return;
    }
    let cols = 60usize.min(states.len()).max(1);
    let rows = states.len().div_ceil(cols);
    let avail_w = ui.available_width().max(240.0);
    let gap = 2.0;
    let cell_w = ((avail_w - gap * (cols.saturating_sub(1) as f32)) / cols as f32).clamp(3.0, 14.0);
    let cell_h = 8.0f32;
    let total_h = rows as f32 * (cell_h + gap) - gap;

    let (rect, _) = ui.allocate_exact_size(Vec2::new(avail_w, total_h.max(10.0)), Sense::hover());
    let painter = ui.painter();

    for (i, state) in states.iter().enumerate() {
        let r = i / cols;
        let c = i % cols;
        let x = rect.min.x + c as f32 * (cell_w + gap);
        let y = rect.min.y + r as f32 * (cell_h + gap);
        let cell = Rect::from_min_size(Pos2::new(x, y), Vec2::new(cell_w, cell_h));
        let fill = match state {
            BlockState::Skip => p.border,
            BlockState::Pending => p.bg_subtle,
            BlockState::Active => p.accent,
            BlockState::Written => p.info,
            BlockState::Verified => p.success,
            BlockState::Error => p.danger,
        };
        painter.rect_filled(cell, CornerRadius::same(2), fill);
        if *state == BlockState::Pending {
            painter.rect_stroke(cell, CornerRadius::same(2), Stroke::new(0.5_f32, p.border_strong), StrokeKind::Inside);
        }
    }

    ui.add_space(5.0);
    ui.horizontal_wrapped(|ui| {
        ui.spacing_mut().item_spacing.x = 12.0;
        for (lbl, col) in [
            ("跳过/不变", p.border_strong),
            ("待写入", p.bg_subtle),
            ("写入中", p.accent),
            ("已写入", p.info),
            ("回读已验", p.success),
            ("校验异常", p.danger),
        ] {
            ui.horizontal(|ui| {
                ui.spacing_mut().item_spacing.x = 4.0;
                let (r, _) = ui.allocate_exact_size(Vec2::new(10.0, 8.0), Sense::hover());
                ui.painter().rect_filled(r, CornerRadius::same(2), col);
                ui.label(RichText::new(lbl).size(11.0).color(p.text_muted));
            });
        }
    });
}

pub fn primary_button(text: &str, p: &Palette) -> egui::Button<'static> {
    egui::Button::new(RichText::new(text.to_string()).color(Color32::WHITE).strong())
        .fill(p.accent)
        .stroke(Stroke::new(1.0_f32, p.accent))
}

pub fn danger_button(text: &str, p: &Palette) -> egui::Button<'static> {
    egui::Button::new(RichText::new(text.to_string()).color(Color32::WHITE).strong())
        .fill(p.danger)
        .stroke(Stroke::new(1.0_f32, p.danger))
}
