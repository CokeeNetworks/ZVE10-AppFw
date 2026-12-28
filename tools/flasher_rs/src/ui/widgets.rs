//! 极简轻盈 UI 组件库（零 Emoji 杂乱感，纯矢量细节与克制留白）。

use crate::models::BlockState;
use crate::ui::theme::Palette;
use egui::{
    Align2, Color32, CornerRadius, FontId, Frame, Margin, Pos2, Rect, RichText, Sense, Stroke,
    StrokeKind, Ui, Vec2,
};

/// 极简顶栏徽标（22px 精致同心环）。
pub fn draw_minimal_logo(ui: &mut Ui, p: &Palette) {
    let (rect, _) = ui.allocate_exact_size(Vec2::splat(22.0), Sense::hover());
    let painter = ui.painter();
    let c = rect.center();
    painter.circle_stroke(c, 9.5, Stroke::new(1.6_f32, p.text));
    painter.circle_filled(c, 3.2, p.accent);
}

/// 轻盈单层白卡片（仅最外层使用，内部禁止再套重框）。
pub fn surface_card(p: &Palette) -> Frame {
    Frame::new()
        .fill(p.surface)
        .stroke(Stroke::new(1.0_f32, p.line))
        .corner_radius(CornerRadius::same(12))
        .inner_margin(Margin::same(22))
}

/// 柔和提示条（无边框，仅极淡色底 + 左侧 3px 细指示条）。
pub fn soft_notice(ui: &mut Ui, text: &str, fg: Color32, bg: Color32) {
    let resp = Frame::new()
        .fill(bg)
        .corner_radius(CornerRadius::same(8))
        .inner_margin(Margin::symmetric(14, 9))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(RichText::new(text).size(12.5).color(fg));
        })
        .response;
    let bar = Rect::from_min_size(resp.rect.min, Vec2::new(3.0, resp.rect.height()));
    ui.painter().rect_filled(bar, CornerRadius::same(2), fg);
}

/// 极轻状态圆点 + 文字。
pub fn status_dot(ui: &mut Ui, color: Color32, text: &str, text_color: Color32) {
    ui.horizontal(|ui| {
        ui.spacing_mut().item_spacing.x = 6.0;
        let (r, _) = ui.allocate_exact_size(Vec2::splat(8.0), Sense::hover());
        ui.painter().circle_filled(r.center(), 3.4, color);
        ui.label(RichText::new(text).size(12.0).color(text_color));
    });
}

/// 顶栏极简文本标签页（选中时底部绘制 2px 精致短线，无厚重背景块）。
pub fn nav_tab(ui: &mut Ui, label: &str, active: bool, p: &Palette) -> bool {
    let text = RichText::new(label)
        .size(13.5)
        .color(if active { p.text } else { p.text_sub });
    let text = if active { text.strong() } else { text };
    let resp = ui.add(
        egui::Button::new(text)
            .fill(Color32::TRANSPARENT)
            .stroke(Stroke::NONE)
            .min_size(Vec2::new(0.0, 32.0)),
    );
    if active {
        let r = resp.rect;
        let line = Rect::from_min_max(
            Pos2::new(r.min.x + 8.0, r.max.y - 2.0),
            Pos2::new(r.max.x - 8.0, r.max.y),
        );
        ui.painter().rect_filled(line, CornerRadius::same(1), p.accent);
    }
    resp.clicked()
}

/// 极轻水平细线 4 步向导（无外框，大留白通透感）。
pub fn draw_light_stepper(
    ui: &mut Ui,
    current: usize,
    done: [bool; 4],
    p: &Palette,
) -> Option<usize> {
    const STEPS: [&str; 4] = ["连接相机", "选择镜像", "预演核对", "执行刷写"];
    let mut clicked = None;

    ui.horizontal(|ui| {
        ui.spacing_mut().item_spacing.x = 10.0;
        for (idx, title) in STEPS.iter().enumerate() {
            let active = idx == current;
            let is_done = done[idx];

            let (dot_r, resp_dot) = ui.allocate_exact_size(Vec2::splat(20.0), Sense::click());
            let painter = ui.painter();
            if active {
                painter.circle_filled(dot_r.center(), 9.5, p.accent);
                painter.text(
                    dot_r.center(),
                    Align2::CENTER_CENTER,
                    format!("{}", idx + 1),
                    FontId::proportional(11.0),
                    Color32::WHITE,
                );
            } else if is_done {
                painter.circle_filled(dot_r.center(), 9.5, p.success_tint);
                painter.circle_stroke(dot_r.center(), 9.5, Stroke::new(1.0_f32, p.success));
                painter.text(
                    dot_r.center(),
                    Align2::CENTER_CENTER,
                    "✓",
                    FontId::proportional(11.0),
                    p.success,
                );
            } else {
                painter.circle_stroke(dot_r.center(), 9.5, Stroke::new(1.0_f32, p.line_strong));
                painter.text(
                    dot_r.center(),
                    Align2::CENTER_CENTER,
                    format!("{}", idx + 1),
                    FontId::proportional(11.0),
                    p.text_muted,
                );
            }

            let lbl_color = if active {
                p.text
            } else if is_done {
                p.text_sub
            } else {
                p.text_muted
            };
            let mut rt = RichText::new(*title).size(13.0).color(lbl_color);
            if active {
                rt = rt.strong();
            }
            let resp_lbl = ui.add(egui::Label::new(rt).sense(Sense::click()));
            if resp_dot.clicked() || resp_lbl.clicked() {
                clicked = Some(idx);
            }

            if idx < STEPS.len() - 1 {
                let (line_r, _) = ui.allocate_exact_size(Vec2::new(28.0, 20.0), Sense::hover());
                let y = line_r.center().y;
                let col = if is_done { p.success } else { p.line };
                ui.painter().line_segment(
                    [Pos2::new(line_r.min.x, y), Pos2::new(line_r.max.x, y)],
                    Stroke::new(1.2_f32, col),
                );
            }
        }
    });

    clicked
}

/// 极简左右对齐的清单行（自动截断超长值并悬停展示全文，绝不与左侧标题重叠或撑破卡片宽度）。
pub fn kv_row(ui: &mut Ui, key: &str, value: &str, value_color: Color32, mono: bool, p: &Palette) {
    ui.horizontal(|ui| {
        ui.label(RichText::new(key).size(12.5).color(p.text_sub));
        ui.add_space(12.0);
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            let mut rt = RichText::new(value).size(12.5).color(value_color);
            if mono {
                rt = rt.monospace();
            }
            let resp = ui.add(egui::Label::new(rt).truncate());
            if value.chars().count() > 28 {
                resp.on_hover_text(value);
            }
        });
    });
}

/// 精致的虚线文件拖放区域（点击即可弹出原生文件选择框）。
pub fn draw_drop_zone(
    ui: &mut Ui,
    primary_text: &str,
    sub_text: &str,
    p: &Palette,
) -> bool {
    let desired = Vec2::new(ui.available_width(), 92.0);
    let (rect, resp) = ui.allocate_exact_size(desired, Sense::click());
    let hovered = resp.hovered();
    let painter = ui.painter();

    let fill = if hovered { p.accent_tint } else { p.surface_muted };
    let border_col = if hovered { p.accent } else { p.line_strong };
    painter.rect_filled(rect, CornerRadius::same(10), fill);
    painter.rect_stroke(
        rect,
        CornerRadius::same(10),
        Stroke::new(1.2_f32, border_col),
        StrokeKind::Inside,
    );

    let center = rect.center();
    painter.text(
        Pos2::new(center.x, center.y - 11.0),
        Align2::CENTER_CENTER,
        primary_text,
        FontId::proportional(14.0),
        if hovered { p.accent } else { p.text },
    );
    painter.text(
        Pos2::new(center.x, center.y + 12.0),
        Align2::CENTER_CENTER,
        sub_text,
        FontId::proportional(12.0),
        p.text_muted,
    );

    resp.clicked()
}

/// 极细 5px 像素级热力进度条（轻盈克制，不再一大片色块）。
pub fn draw_slim_heatmap(ui: &mut Ui, states: &[BlockState], p: &Palette) {
    if states.is_empty() {
        return;
    }
    let avail_w = ui.available_width().max(240.0);
    let n = states.len();
    let cell_w = (avail_w / n as f32).max(1.5);
    let (rect, _) = ui.allocate_exact_size(Vec2::new(avail_w, 6.0), Sense::hover());
    let painter = ui.painter();
    painter.rect_filled(rect, CornerRadius::same(3), p.surface_muted);

    for (i, st) in states.iter().enumerate() {
        let x0 = rect.min.x + i as f32 * cell_w;
        let x1 = (x0 + cell_w - 0.4).max(x0 + 1.0).min(rect.max.x);
        let fill = match st {
            BlockState::Skip => p.line_strong,
            BlockState::Pending => continue,
            BlockState::Active => p.accent,
            BlockState::Written => Color32::from_rgb(76, 134, 240),
            BlockState::Verified => p.success,
            BlockState::Error => p.danger,
        };
        let seg = Rect::from_min_max(Pos2::new(x0, rect.min.y), Pos2::new(x1, rect.max.y));
        painter.rect_filled(seg, CornerRadius::same(1), fill);
    }
}

pub fn primary_btn(text: &str, p: &Palette) -> egui::Button<'static> {
    egui::Button::new(RichText::new(text.to_string()).size(13.0).color(Color32::WHITE).strong())
        .fill(p.accent)
        .stroke(Stroke::NONE)
        .corner_radius(CornerRadius::same(8))
}

pub fn ghost_btn(text: &str, p: &Palette) -> egui::Button<'static> {
    egui::Button::new(RichText::new(text.to_string()).size(12.5).color(p.text_sub))
        .fill(Color32::TRANSPARENT)
        .stroke(Stroke::new(1.0_f32, p.line_strong))
        .corner_radius(CornerRadius::same(8))
}

pub fn danger_btn(text: &str, p: &Palette) -> egui::Button<'static> {
    egui::Button::new(RichText::new(text.to_string()).size(13.0).color(Color32::WHITE).strong())
        .fill(p.danger)
        .stroke(Stroke::NONE)
        .corner_radius(CornerRadius::same(8))
}

pub fn subtle_divider(ui: &mut Ui, p: &Palette) {
    let (rect, _) = ui.allocate_exact_size(Vec2::new(ui.available_width(), 1.0), Sense::hover());
    ui.painter().line_segment(
        [rect.left_center(), rect.right_center()],
        Stroke::new(1.0_f32, p.line),
    );
}
