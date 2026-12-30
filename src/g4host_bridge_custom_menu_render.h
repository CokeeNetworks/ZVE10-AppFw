#ifndef G4HOST_BRIDGE_CUSTOM_MENU_RENDER_H
#define G4HOST_BRIDGE_CUSTOM_MENU_RENDER_H

/* Astra 内置自定义菜单的轻量软件渲染器。
 * 640x480 RGBA4444 静态缓冲；无 malloc、无动态字体、无 LVGL 依赖。
 * 只在菜单状态/秒数/采点进度变化时重绘；静态页面只上传一次纹理。 */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "g4host_bridge_custom_menu.h"
#include "g4host_bridge_custom_menu_font.h"
#include "g4host_bridge_power_stats.h"

#define G4CM_W G4CUSTOM_MENU_W
#define G4CM_H G4CUSTOM_MENU_H
#define G4CM_RGBA(r,g,b,a) ((uint16_t)((((uint32_t)(r) & 15u) << 12) | (((uint32_t)(g) & 15u) << 8) | (((uint32_t)(b) & 15u) << 4) | ((uint32_t)(a) & 15u)))

#define G4CM_C_BG_DIM     G4CM_RGBA(0,0,0,6)
#define G4CM_C_PANEL      G4CM_RGBA(1,1,2,15)
#define G4CM_C_PANEL2     G4CM_RGBA(2,2,3,15)
#define G4CM_C_WHITE      G4CM_RGBA(15,15,15,15)
#define G4CM_C_DIMTEXT    G4CM_RGBA(12,12,12,15)
#define G4CM_C_ACCENT     G4CM_RGBA(15,10,10,14)
#define G4CM_C_ACCENT_OP  G4CM_RGBA(15,10,10,15)
#define G4CM_C_GREEN      G4CM_RGBA(6,15,6,15)
#define G4CM_C_RED        G4CM_RGBA(15,4,4,15)

static uint16_t g_g4cm_pixels[G4CM_W * G4CM_H];
static uint32_t g_g4cm_render_sig = 0xffffffffu;
static int      g_g4cm_render_has_sig = 0;
static int      g_g4cm_texture_dirty = 1;
static int      g_g4cm_last_was_open = 0;

static inline void g4cm_px(int32_t x, int32_t y, uint16_t c)
{
    if (x < 0 || y < 0 || x >= (int32_t)G4CM_W || y >= (int32_t)G4CM_H) return;
    g_g4cm_pixels[(uint32_t)y * G4CM_W + (uint32_t)x] = c;
}

static void g4cm_fill_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint16_t c)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)G4CM_W) x1 = (int32_t)G4CM_W;
    if (y1 > (int32_t)G4CM_H) y1 = (int32_t)G4CM_H;
    if (x1 <= x0 || y1 <= y0) return;
    for (int32_t y = y0; y < y1; ++y) {
        uint16_t *row = &g_g4cm_pixels[(uint32_t)y * G4CM_W];
        for (int32_t x = x0; x < x1; ++x) row[x] = c;
    }
}

static void g4cm_frame_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t t, uint16_t c)
{
    g4cm_fill_rect(x0, y0, x1, y0 + t, c);
    g4cm_fill_rect(x0, y1 - t, x1, y1, c);
    g4cm_fill_rect(x0, y0, x0 + t, y1, c);
    g4cm_fill_rect(x1 - t, y0, x1, y1, c);
}

static void g4cm_fill_circle(int32_t cx, int32_t cy, int32_t r, uint16_t c)
{
    int32_t r2 = r * r;
    for (int32_t dy = -r; dy <= r; ++dy) {
        for (int32_t dx = -r; dx <= r; ++dx) {
            if (dx * dx + dy * dy <= r2) g4cm_px(cx + dx, cy + dy, c);
        }
    }
}

static void g4cm_ring_circle(int32_t cx, int32_t cy, int32_t r_out, int32_t r_in, uint16_t c)
{
    int32_t ro2 = r_out * r_out, ri2 = r_in * r_in;
    for (int32_t dy = -r_out; dy <= r_out; ++dy) {
        for (int32_t dx = -r_out; dx <= r_out; ++dx) {
            int32_t d = dx * dx + dy * dy;
            if (d <= ro2 && d >= ri2) g4cm_px(cx + dx, cy + dy, c);
        }
    }
}

static uint32_t g4cm_utf8_next(const char **pp)
{
    const uint8_t *p = (const uint8_t *)*pp;
    uint32_t cp = *p++;
    if (cp >= 0x80u) {
        if ((cp & 0xe0u) == 0xc0u) {
            cp = ((cp & 0x1fu) << 6) | (p[0] & 0x3fu); p += 1;
        } else if ((cp & 0xf0u) == 0xe0u) {
            cp = ((cp & 0x0fu) << 12) | ((p[0] & 0x3fu) << 6) | (p[1] & 0x3fu); p += 2;
        } else {
            cp = '?'; p += 1;
        }
    }
    *pp = (const char *)p;
    return cp;
}

static const g4cm_glyph_t *g4cm_find_glyph(uint32_t cp, int large)
{
    const g4cm_glyph_t *g = large ? g4cm_font_large : g4cm_font_small;
    uint32_t n = large ? G4CM_FONT_LARGE_COUNT : G4CM_FONT_SMALL_COUNT;
    for (uint32_t i = 0u; i < n; ++i) {
        if (g[i].cp == cp) return &g[i];
    }
    return NULL;
}

static int32_t g4cm_text_width(const char *s, int large)
{
    if (!s) return 0;
    int32_t x = 0;
    while (*s) {
        uint32_t cp = g4cm_utf8_next(&s);
        const g4cm_glyph_t *g = g4cm_find_glyph(cp, large);
        if (g) x += g->adv;
        else x += large ? 12 : 8;
    }
    return x;
}

static void g4cm_draw_text(int32_t x, int32_t y, const char *s, int large, uint16_t c)
{
    if (!s) return;
    const uint8_t *bits = large ? g4cm_font_large_bits : g4cm_font_small_bits;
    while (*s) {
        uint32_t cp = g4cm_utf8_next(&s);
        const g4cm_glyph_t *g = g4cm_find_glyph(cp, large);
        if (!g) { x += large ? 12 : 8; continue; }
        int32_t row_bytes = (g->w + 7) / 8;
        for (uint32_t gy = 0u; gy < g->h; ++gy) {
            const uint8_t *row = bits + g->off + gy * (uint32_t)row_bytes;
            for (uint32_t gx = 0u; gx < g->w; ++gx) {
                if (row[gx >> 3] & (uint8_t)(0x80u >> (gx & 7u))) {
                    g4cm_px(x + (int32_t)gx, y + (int32_t)gy, c);
                }
            }
        }
        x += g->adv;
    }
}

static void g4cm_draw_text_centered(int32_t cx, int32_t y, const char *s, int large, uint16_t c)
{
    int32_t w = g4cm_text_width(s, large);
    g4cm_draw_text(cx - w / 2, y, s, large, c);
}

static void g4cm_render_home(void)
{
    g4cm_fill_rect(0, 0, G4CM_W, G4CM_H, G4CM_C_BG_DIM);
    g4cm_fill_rect(0, 0, G4CM_W, 64, G4CM_C_PANEL);
    g4cm_fill_rect(0, 64, G4CM_W, 68, G4CM_C_ACCENT_OP);
    g4cm_draw_text(24, 18, "Astra 设置", 1, G4CM_C_WHITE);

    /* close button */
    g4cm_fill_rect((int32_t)G4CUSTOM_MENU_CLOSE_X0, (int32_t)G4CUSTOM_MENU_CLOSE_Y0,
                   (int32_t)G4CUSTOM_MENU_CLOSE_X1, (int32_t)G4CUSTOM_MENU_CLOSE_Y1, G4CM_C_PANEL2);
    g4cm_frame_rect((int32_t)G4CUSTOM_MENU_CLOSE_X0, (int32_t)G4CUSTOM_MENU_CLOSE_Y0,
                    (int32_t)G4CUSTOM_MENU_CLOSE_X1, (int32_t)G4CUSTOM_MENU_CLOSE_Y1, 2, G4CM_C_ACCENT_OP);
    g4cm_draw_text_centered((int32_t)(G4CUSTOM_MENU_CLOSE_X0 + G4CUSTOM_MENU_CLOSE_X1) / 2,
                            22, "返回", 0, G4CM_C_WHITE);

    /* first item: touch calibration */
    int32_t x0 = (int32_t)G4CUSTOM_MENU_ITEM_X0, y0 = (int32_t)G4CUSTOM_MENU_ITEM_Y0;
    int32_t x1 = (int32_t)G4CUSTOM_MENU_ITEM_X1, y1 = (int32_t)G4CUSTOM_MENU_ITEM_Y1;
    g4cm_fill_rect(x0, y0, x1, y1, G4CM_C_PANEL2);
    g4cm_frame_rect(x0, y0, x1, y1, 2, G4CM_C_ACCENT_OP);
    g4cm_fill_rect(x0 + 8, y0 + 12, x0 + 14, y1 - 12, G4CM_C_ACCENT_OP);
    g4cm_draw_text(x0 + 34, y0 + 16, "触控校准", 1, G4CM_C_WHITE);
    g4cm_draw_text(x0 + 34, y0 + 58, "四点引导校准", 0, G4CM_C_DIMTEXT);

    /* second item: battery / power monitor */
    int32_t bx0 = (int32_t)G4CUSTOM_MENU_ITEM2_X0, by0 = (int32_t)G4CUSTOM_MENU_ITEM2_Y0;
    int32_t bx1 = (int32_t)G4CUSTOM_MENU_ITEM2_X1, by1 = (int32_t)G4CUSTOM_MENU_ITEM2_Y1;
    g4cm_fill_rect(bx0, by0, bx1, by1, G4CM_C_PANEL2);
    g4cm_frame_rect(bx0, by0, bx1, by1, 2, G4CM_C_PANEL2);
    g4cm_fill_rect(bx0 + 8, by0 + 12, bx0 + 14, by1 - 12, G4CM_C_GREEN);
    g4cm_draw_text(bx0 + 34, by0 + 16, "电池与功耗", 1, G4CM_C_WHITE);
    g4cm_draw_text(bx0 + 34, by0 + 58, "电量 / 耗电 / 续航预计", 0, G4CM_C_DIMTEXT);

    g4cm_draw_text(32, 430, "点击开始 | MENU 退出", 0, G4CM_C_DIMTEXT);
}

static void g4cm_render_tpcal(uint64_t now_ms)
{
    g4cm_fill_rect(0, 0, G4CM_W, G4CM_H, G4CM_C_BG_DIM);
    g4cm_fill_rect(0, 0, G4CM_W, 56, G4CM_C_PANEL);
    g4cm_fill_rect(0, 56, G4CM_W, 60, G4CM_C_ACCENT_OP);
    g4cm_draw_text(24, 12, "触控校准", 1, G4CM_C_WHITE);

    uint32_t progress = g4custommenu_tpcal_progress();
    uint32_t target = g4custommenu_tpcal_target_corner();
    uint32_t remaining_ms = g4custommenu_tpcal_remaining_ms(now_ms);
    uint32_t remain_sec = (remaining_ms + 999u) / 1000u;

    char buf[64];
    snprintf(buf, sizeof(buf), "进度 %u/4", (unsigned)progress);
    g4cm_draw_text((int32_t)(G4CM_W - 24u - (uint32_t)g4cm_text_width(buf, 0)), 20, buf, 0, G4CM_C_DIMTEXT);

    /* 必须落在 DG7-TP 的 inset_lim=56 (raw 0..255) 有效角落内：
     * UI(72,62) -> raw 约(29,33)，整个半径34圆都在角内；
     * 旧中心(84,122) 的 y 已超出角落，用户按圆环会被 DG7_TAP_IGNORE。 */
    static const int32_t cxs[4] = { 72, 568, 568, 72 };
    static const int32_t cys[4] = { 62, 62, 418, 418 };
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (i == target) {
            g4cm_fill_circle(cxs[i], cys[i], 34, G4CM_C_ACCENT_OP);
            g4cm_fill_circle(cxs[i], cys[i], 24, G4CM_C_PANEL);
            g4cm_fill_rect(cxs[i] - 16, cys[i] - 2, cxs[i] + 17, cys[i] + 3, G4CM_C_WHITE);
            g4cm_fill_rect(cxs[i] - 2, cys[i] - 16, cxs[i] + 3, cys[i] + 17, G4CM_C_WHITE);
        } else {
            g4cm_ring_circle(cxs[i], cys[i], 16, 12, G4CM_C_DIMTEXT);
        }
    }

    snprintf(buf, sizeof(buf), "请点击%s", g4custommenu_tpcal_corner_name(target));
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 208, buf, 1, G4CM_C_WHITE);

    snprintf(buf, sizeof(buf), "缺: %s", g4custommenu_tpcal_missing_text());
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 258, buf, 0, G4CM_C_DIMTEXT);

    snprintf(buf, sizeof(buf), "剩余 %u 秒", (unsigned)remain_sec);
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 300, buf, 0, G4CM_C_ACCENT_OP);
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 434, "MENU 退出", 0, G4CM_C_DIMTEXT);
}

static void g4cm_render_done(void)
{
    g4cm_fill_rect(0, 0, G4CM_W, G4CM_H, G4CM_C_BG_DIM);
    g4cm_fill_rect(0, 0, G4CM_W, 56, G4CM_C_PANEL);
    g4cm_fill_rect(0, 56, G4CM_W, 60, G4CM_C_ACCENT_OP);
    g4cm_draw_text(24, 12, "触控校准", 1, G4CM_C_WHITE);

    int ok = (g_g4custom_menu.tpcal_result == G4CM_TPCAL_OK);
    const char *msg = ok ? "校准完成，已保存" : "校准未完成，请重试";
    uint16_t col = ok ? G4CM_C_GREEN : G4CM_C_RED;
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 204, msg, 1, col);
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 270, ok ? "点击任意处返回" : "点击重试", 0, G4CM_C_WHITE);
}

static void g4cm_render_battery(void)
{
    g4cm_fill_rect(0, 0, G4CM_W, G4CM_H, G4CM_C_BG_DIM);
    g4cm_fill_rect(0, 0, G4CM_W, 56, G4CM_C_PANEL);
    g4cm_fill_rect(0, 56, G4CM_W, 60, G4CM_C_ACCENT_OP);
    g4cm_draw_text(24, 12, "电池与功耗", 1, G4CM_C_WHITE);

    int32_t cur_pct = -1;
    uint32_t samples = 0u, span_s = 0u;
    int32_t rate_x10 = 0, remain_min = -1;
    (void)g4pwr_stats_summary(&cur_pct, &samples, &span_s, &rate_x10, &remain_min);
    int32_t btyp = g4batt_get_upm_btyp();
    char buf[80];

    if (cur_pct >= 0) snprintf(buf, sizeof(buf), "电量 %d%%", (int)cur_pct);
    else snprintf(buf, sizeof(buf), "电量 --%%");
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 104, buf, 1, G4CM_C_WHITE);

    /* battery bar */
    int32_t bar_x0 = 90, bar_y0 = 152, bar_x1 = 550, bar_y1 = 176;
    g4cm_fill_rect(bar_x0, bar_y0, bar_x1, bar_y1, G4CM_C_PANEL);
    g4cm_frame_rect(bar_x0, bar_y0, bar_x1, bar_y1, 2, G4CM_C_DIMTEXT);
    int32_t pct = (cur_pct >= 0) ? cur_pct : 0;
    if (pct > 100) pct = 100;
    int32_t fill_x1 = bar_x0 + 4 + ((bar_x1 - bar_x0 - 8) * pct) / 100;
    if (fill_x1 > bar_x0 + 4) g4cm_fill_rect(bar_x0 + 4, bar_y0 + 4, fill_x1, bar_y1 - 4, (pct <= 15) ? G4CM_C_RED : G4CM_C_GREEN);

    snprintf(buf, sizeof(buf), "电池类型: %s", (btyp == 2) ? "InfoLITHIUM" : "未知");
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 200, buf, 0, G4CM_C_DIMTEXT);
    snprintf(buf, sizeof(buf), "采样 %u 次 / %u 分钟", (unsigned)samples, (unsigned)(span_s / 60u));
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 240, buf, 0, G4CM_C_DIMTEXT);
    if (rate_x10 > 0) {
        snprintf(buf, sizeof(buf), "耗电约 %d.%d%%/小时", (int)(rate_x10 / 10), (int)(rate_x10 % 10));
    } else {
        snprintf(buf, sizeof(buf), "耗电: 采样中");
    }
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 280, buf, 0, G4CM_C_WHITE);
    if (remain_min >= 0) {
        snprintf(buf, sizeof(buf), "预计剩余 %d小时%d分", (int)(remain_min / 60), (int)(remain_min % 60));
    } else {
        snprintf(buf, sizeof(buf), "预计剩余: 采样中");
    }
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 320, buf, 0, G4CM_C_ACCENT_OP);
    g4cm_draw_text_centered((int32_t)G4CM_W / 2, 434, "点击任意处返回", 0, G4CM_C_DIMTEXT);
}

static uint32_t g4cm_make_render_sig(uint64_t now_ms)
{
    uint32_t h = 2166136261u;
    #define G4CM_SIG_MIX(v) do { h ^= (uint32_t)(v); h *= 16777619u; } while (0)
    G4CM_SIG_MIX(g_g4custom_menu.open);
    G4CM_SIG_MIX(g_g4custom_menu.screen);
    G4CM_SIG_MIX(g_g4custom_menu.selected);
    G4CM_SIG_MIX(g_g4custom_menu.tpcal_result);
    if (g_g4custom_menu.open && g_g4custom_menu.screen == G4CM_SCREEN_TPCAL) {
        G4CM_SIG_MIX(g4custommenu_tpcal_progress());
        G4CM_SIG_MIX(g4custommenu_tpcal_target_corner());
        G4CM_SIG_MIX((uint32_t)g4input_tp_cal_get_missing_mask());
        G4CM_SIG_MIX((g4custommenu_tpcal_remaining_ms(now_ms) + 999u) / 1000u);
    }
    if (g_g4custom_menu.open && g_g4custom_menu.screen == G4CM_SCREEN_DONE) {
        G4CM_SIG_MIX(g4custommenu_tpcal_saved());
    }
    if (g_g4custom_menu.open && g_g4custom_menu.screen == G4CM_SCREEN_BATTERY) {
        G4CM_SIG_MIX(g4pwr_stats_current_pct());
        G4CM_SIG_MIX(g4pwr_stats_count());
        int32_t rate = 0, remain = -1;
        (void)g4pwr_stats_summary(NULL, NULL, NULL, &rate, &remain);
        G4CM_SIG_MIX((uint32_t)rate);
        G4CM_SIG_MIX((uint32_t)remain);
    }
    #undef G4CM_SIG_MIX
    return h;
}

/* 每帧在 GL 绘制前调用；仅在状态/秒数变化时重绘软件缓冲。 */
static void g4custommenu_render_update(uint64_t now_ms)
{
    int open = g4custommenu_is_open();
    if (!open) {
        g_g4cm_last_was_open = 0;
        return;
    }
    g_g4cm_last_was_open = 1;
    uint32_t sig = g4cm_make_render_sig(now_ms);
    if (g_g4cm_render_has_sig && sig == g_g4cm_render_sig) return;
    g_g4cm_render_sig = sig;
    g_g4cm_render_has_sig = 1;
    if (g_g4custom_menu.screen == G4CM_SCREEN_HOME) g4cm_render_home();
    else if (g_g4custom_menu.screen == G4CM_SCREEN_TPCAL) g4cm_render_tpcal(now_ms);
    else if (g_g4custom_menu.screen == G4CM_SCREEN_BATTERY) g4cm_render_battery();
    else g4cm_render_done();
    g_g4cm_texture_dirty = 1;
}

static const uint16_t *g4custommenu_render_pixels(void)
{
    return g_g4cm_pixels;
}

static int g4custommenu_render_texture_dirty(void)
{
    return g_g4cm_texture_dirty;
}

static void g4custommenu_render_texture_clean(void)
{
    g_g4cm_texture_dirty = 0;
}

#endif /* G4HOST_BRIDGE_CUSTOM_MENU_RENDER_H */
