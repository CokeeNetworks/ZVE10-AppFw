#ifndef G4HOST_BRIDGE_CUSTOM_MENU_H
#define G4HOST_BRIDGE_CUSTOM_MENU_H

/* =========================================================================
 * g4host_bridge_custom_menu.h — Astra 内置自定义菜单（渲染无关状态机）
 *
 * 第一版页面：
 *   HOME  : 640×480 菜单壳，第一项「触控校准」
 *   TPCAL : 复用 DG7-TP 四点校准状态机；本模块只负责 UI 状态/提示/目标角
 *   DONE  : 成功/取消/超时结果页
 *
 * 本模块不直接绘制、不注册钩子；由内置 LVGL/OSD overlay 后端读取 view
 * 并调用 touch/tick。所有状态静态存储、无 malloc、无锁，可在 UI 主线程调用。
 * ========================================================================= */

#include <stdint.h>
#include <stddef.h>
#include "g4host_astra_config.h"
#include "g4host_bridge_input.h"

#ifdef __cplusplus
extern "C" {
#endif

#define G4CUSTOM_MENU_W            640u
#define G4CUSTOM_MENU_H            480u
#define G4CUSTOM_MENU_ITEM_X0      32u
#define G4CUSTOM_MENU_ITEM_Y0      120u
#define G4CUSTOM_MENU_ITEM_X1      608u
#define G4CUSTOM_MENU_ITEM_Y1      232u
#define G4CUSTOM_MENU_ITEM2_X0     32u
#define G4CUSTOM_MENU_ITEM2_Y0     244u
#define G4CUSTOM_MENU_ITEM2_X1     608u
#define G4CUSTOM_MENU_ITEM2_Y1     356u
#define G4CUSTOM_MENU_CLOSE_X0     544u
#define G4CUSTOM_MENU_CLOSE_Y0     12u
#define G4CUSTOM_MENU_CLOSE_X1     624u
#define G4CUSTOM_MENU_CLOSE_Y1     60u
#define G4CUSTOM_MENU_TPCAL_MS     G4INPUT_TP_CAL_ARM_MS

typedef enum {
    G4CM_SCREEN_HOME = 0,
    G4CM_SCREEN_TPCAL = 1,
    G4CM_SCREEN_DONE = 2,
    G4CM_SCREEN_BATTERY = 3
} g4custom_menu_screen_t;

typedef enum {
    G4CM_TPCAL_IDLE = 0,
    G4CM_TPCAL_RUNNING = 1,
    G4CM_TPCAL_OK = 2,
    G4CM_TPCAL_FAILED = 3
} g4custom_menu_tpcal_result_t;

typedef struct {
    int      open;
    int      screen;
    int      selected;
    int      tpcal_started;
    int      tpcal_result;
    uint32_t tpcal_seq_start;
    uint64_t tpcal_arm_ms;
    uint64_t done_ms;
    uint64_t open_ms;
    uint32_t open_count;
} g4custom_menu_state_t;

static g4custom_menu_state_t g_g4custom_menu = {
    0, G4CM_SCREEN_HOME, 0, 0, G4CM_TPCAL_IDLE, 0u, 0ULL, 0ULL, 0ULL, 0u
};

static inline int g4custommenu_is_open(void)
{
    return g_g4custom_menu.open;
}

static inline uint64_t g4custommenu_get_open_ms(void)
{
    return g_g4custom_menu.open_ms;
}

static inline int g4custommenu_get_screen(void)
{
    return g_g4custom_menu.screen;
}

static inline int g4custommenu_get_tpcal_result(void)
{
    return g_g4custom_menu.tpcal_result;
}

static inline int g4custommenu_tpcal_is_running(void)
{
    return g_g4custom_menu.open &&
           g_g4custom_menu.screen == G4CM_SCREEN_TPCAL &&
           g4input_tp_cal_is_armed();
}

static inline int g4custommenu_tpcal_saved(void)
{
    return g4input_tp_cal_get_status() == G4INPUT_TPCAL_SAVED;
}

static inline uint32_t g4custommenu_tpcal_progress(void)
{
    uint32_t m = (uint32_t)g4input_tp_cal_get_corner_mask();
    uint32_t n = 0u;
    while (m != 0u) {
        n += (m & 1u);
        m >>= 1u;
    }
    return n;
}

/* 目标角索引: 0=左上, 1=右上, 2=右下, 3=左下 */
static inline uint32_t g4custommenu_tpcal_target_corner(void)
{
    uint32_t missing = (uint32_t)g4input_tp_cal_get_missing_mask();
    if ((missing & 0x01u) != 0u) return 0u;
    if ((missing & 0x02u) != 0u) return 1u;
    if ((missing & 0x04u) != 0u) return 2u;
    if ((missing & 0x08u) != 0u) return 3u;
    return 0u;
}

static inline const char *g4custommenu_tpcal_corner_name(uint32_t corner)
{
    switch (corner & 3u) {
        case 0u: return "左上";
        case 1u: return "右上";
        case 2u: return "右下";
        default: return "左下";
    }
}

/* 把当前缺角 mask 变成直接可显示的提示，例如“缺左上+右下”。 */
static inline const char *g4custommenu_tpcal_missing_text(void)
{
    switch ((uint32_t)g4input_tp_cal_get_missing_mask() & 0x0fu) {
        case 0x0u: return "无";
        case 0x1u: return "左上";
        case 0x2u: return "右上";
        case 0x3u: return "左上+右上";
        case 0x4u: return "右下";
        case 0x5u: return "左上+右下";
        case 0x6u: return "右上+右下";
        case 0x7u: return "左上+右上+右下";
        case 0x8u: return "左下";
        case 0x9u: return "左上+左下";
        case 0xau: return "右上+左下";
        case 0xbu: return "左上+右上+左下";
        case 0xcu: return "右下+左下";
        case 0xdu: return "左上+右下+左下";
        case 0xeu: return "右上+右下+左下";
        default:   return "四角";
    }
}

static inline uint32_t g4custommenu_tpcal_remaining_ms(uint64_t now_ms)
{
    if (!g4custommenu_tpcal_is_running()) return 0u;
    if (now_ms < g_g4custom_menu.tpcal_arm_ms) return 0u;
    uint64_t elapsed = now_ms - g_g4custom_menu.tpcal_arm_ms;
    if (elapsed >= G4CUSTOM_MENU_TPCAL_MS) return 0u;
    return (uint32_t)(G4CUSTOM_MENU_TPCAL_MS - elapsed);
}

static inline const char *g4custommenu_tpcal_prompt(uint64_t now_ms)
{
    if (g_g4custom_menu.screen == G4CM_SCREEN_DONE) {
        if (g_g4custom_menu.tpcal_result == G4CM_TPCAL_OK) {
            return g4custommenu_tpcal_saved() ? "校准完成，已保存" : "校准完成（仅本次有效）";
        }
        return "校准未完成，请重试";
    }
    if (g_g4custom_menu.screen == G4CM_SCREEN_TPCAL) {
        if (!g4input_tp_cal_is_armed()) {
            return "校准已结束";
        }
        if (g4custommenu_tpcal_remaining_ms(now_ms) == 0u) {
            return "校准超时，请重试";
        }
        uint32_t captured = g4custommenu_tpcal_progress();
        if (captured >= 4u) return "校准完成";
        return g4custommenu_tpcal_corner_name(g4custommenu_tpcal_target_corner());
    }
    return "触控校准";
}

static inline void g4custommenu_reset_home(void)
{
    g_g4custom_menu.screen = G4CM_SCREEN_HOME;
    g_g4custom_menu.selected = 0;
    g_g4custom_menu.tpcal_started = 0;
    g_g4custom_menu.tpcal_result = G4CM_TPCAL_IDLE;
    g_g4custom_menu.tpcal_seq_start = 0u;
    g_g4custom_menu.tpcal_arm_ms = 0ULL;
    g_g4custom_menu.done_ms = 0ULL;
}

static inline void g4custommenu_close(void)
{
    if (g_g4custom_menu.screen == G4CM_SCREEN_TPCAL &&
        g4input_tp_cal_is_armed()) {
        g4input_tp_cal_cancel();
    }
    g_g4custom_menu.open = 0;
    g4custommenu_reset_home();
}

static inline int g4custommenu_open(uint64_t now_ms)
{
    if (g4astra_is_safe_mode()) {
        return 0;
    }
    g_g4custom_menu.open = 1;
    g_g4custom_menu.open_ms = now_ms;
    g_g4custom_menu.open_count++;
    g4custommenu_reset_home();
    return 1;
}

static inline int g4custommenu_start_tpcal(uint64_t now_ms)
{
    if (!g_g4custom_menu.open) return 0;
    if (g_g4custom_menu.screen == G4CM_SCREEN_TPCAL &&
        g4input_tp_cal_is_armed()) {
        return 1;
    }
    g_g4custom_menu.tpcal_seq_start = g4input_tp_cal_get_complete_seq();
    g_g4custom_menu.tpcal_arm_ms = now_ms;
    g_g4custom_menu.tpcal_started = 1;
    g_g4custom_menu.tpcal_result = G4CM_TPCAL_RUNNING;
    g_g4custom_menu.screen = G4CM_SCREEN_TPCAL;
    g4input_tp_cal_arm(now_ms);
    return g4input_tp_cal_is_armed() ? 1 : 0;
}

static inline void g4custommenu_retry_tpcal(uint64_t now_ms)
{
    g_g4custom_menu.screen = G4CM_SCREEN_TPCAL;
    g_g4custom_menu.tpcal_started = 0;
    g_g4custom_menu.tpcal_result = G4CM_TPCAL_IDLE;
    (void)g4custommenu_start_tpcal(now_ms);
}

/* 每帧/事件驱动调用；必须只在 UI 主线程调用。 */
static inline void g4custommenu_tick(uint64_t now_ms)
{
    if (!g_g4custom_menu.open) return;
    if (g_g4custom_menu.screen != G4CM_SCREEN_TPCAL) return;
    if (!g_g4custom_menu.tpcal_started) return;

    if (g_g4custom_menu.tpcal_result == G4CM_TPCAL_RUNNING) {
        if (g4input_tp_cal_is_armed() &&
            now_ms >= g_g4custom_menu.tpcal_arm_ms &&
            (now_ms - g_g4custom_menu.tpcal_arm_ms) >= G4CUSTOM_MENU_TPCAL_MS) {
            /* 让 DG7-TP 现有超时分支清 armed/状态，再走下面的失败分支。 */
            (void)g4input_tp_cal_get_title(now_ms);
        }
        uint32_t seq = g4input_tp_cal_get_complete_seq();
        if (seq != g_g4custom_menu.tpcal_seq_start) {
            g_g4custom_menu.tpcal_result = G4CM_TPCAL_OK;
            g_g4custom_menu.screen = G4CM_SCREEN_DONE;
            g_g4custom_menu.done_ms = now_ms;
            return;
        }
        if (!g4input_tp_cal_is_armed()) {
            /* 非成功完成：自动取消或 45s 超时 */
            g_g4custom_menu.tpcal_result = G4CM_TPCAL_FAILED;
            g_g4custom_menu.screen = G4CM_SCREEN_DONE;
            g_g4custom_menu.done_ms = now_ms;
            return;
        }
    }
}

static inline int g4custommenu_hit_rect(uint32_t x, uint32_t y,
                                        uint32_t x0, uint32_t y0,
                                        uint32_t x1, uint32_t y1)
{
    return x >= x0 && x < x1 && y >= y0 && y < y1;
}

/* 普通 UI 触摸入口（仅菜单可见时调用）。返回 1 表示消费此触摸。 */
static inline int g4custommenu_touch_down(uint32_t x, uint32_t y, uint64_t now_ms)
{
    if (!g_g4custom_menu.open) return 0;

    if (g_g4custom_menu.screen == G4CM_SCREEN_HOME) {
        if (g4custommenu_hit_rect(x, y, G4CUSTOM_MENU_CLOSE_X0,
                                  G4CUSTOM_MENU_CLOSE_Y0,
                                  G4CUSTOM_MENU_CLOSE_X1,
                                  G4CUSTOM_MENU_CLOSE_Y1)) {
            g4custommenu_close();
            return 1;
        }
        if (g4custommenu_hit_rect(x, y, G4CUSTOM_MENU_ITEM_X0,
                                  G4CUSTOM_MENU_ITEM_Y0,
                                  G4CUSTOM_MENU_ITEM_X1,
                                  G4CUSTOM_MENU_ITEM_Y1)) {
            g_g4custom_menu.selected = 0;
            (void)g4custommenu_start_tpcal(now_ms);
            return 1;
        }
        if (g4custommenu_hit_rect(x, y, G4CUSTOM_MENU_ITEM2_X0,
                                  G4CUSTOM_MENU_ITEM2_Y0,
                                  G4CUSTOM_MENU_ITEM2_X1,
                                  G4CUSTOM_MENU_ITEM2_Y1)) {
            g_g4custom_menu.selected = 1;
            g_g4custom_menu.screen = G4CM_SCREEN_BATTERY;
            return 1;
        }
        return 1; /* 模态菜单：吞掉背景点击 */
    }

    if (g_g4custom_menu.screen == G4CM_SCREEN_TPCAL) {
        /* 校准采点由 DG7-TP 原始包状态机处理；此处不消费。 */
        return 0;
    }

    if (g_g4custom_menu.screen == G4CM_SCREEN_DONE) {
        if (g_g4custom_menu.tpcal_result == G4CM_TPCAL_FAILED) {
            g4custommenu_retry_tpcal(now_ms);
        } else {
            g4custommenu_close();
        }
        return 1;
    }
    if (g_g4custom_menu.screen == G4CM_SCREEN_BATTERY) {
        g4custommenu_reset_home();
        return 1;
    }
    return 0;
}

/* DG7 raw 16B 触控包 -> 640x480 UI 坐标（仅用于菜单按钮/结果页，校准采点仍由 DG7-TP 原状态机处理）。 */
static inline void g4custommenu_raw_to_ui(uint32_t raw_x, uint32_t raw_y,
                                          uint8_t dir0, uint8_t dir1,
                                          uint32_t *out_x, uint32_t *out_y)
{
    uint32_t lx = (dir0 & 1u) ? raw_x : (255u - raw_x);
    uint32_t ly = (dir1 & 1u) ? raw_y : (255u - raw_y);
    if (out_x) *out_x = (lx * (G4CUSTOM_MENU_W - 1u) + 127u) / 255u;
    if (out_y) *out_y = (ly * (G4CUSTOM_MENU_H - 1u) + 127u) / 255u;
}

/* 在 DG7-TP 原始包回调中调用；仅处理 HOME/DONE，TPCAL 采点仍交给原 DG7-TP。 */
static inline int g4custommenu_raw_packet(const uint32_t *pkt, uint8_t dir0, uint8_t dir1,
                                          uint64_t now_ms)
{
    if (!g_g4custom_menu.open || g_g4custom_menu.screen == G4CM_SCREEN_TPCAL) {
        return 0;
    }
    if (pkt == NULL || pkt[0] != 0x01000000u) return 0;
    if (pkt[2] != 0u) return 0; /* 只在抬手 state==0 触发一次点击 */
    uint32_t xy = pkt[1];
    if (xy == 0xffffffffu || (xy >> 16u) > 255u || (xy & 0xffffu) > 255u) return 0;
    uint32_t raw_x = (xy >> 16u) & 0xffu;
    uint32_t raw_y = xy & 0xffu;
    uint32_t x = 0u, y = 0u;
    g4custommenu_raw_to_ui(raw_x, raw_y, dir0, dir1, &x, &y);
    return g4custommenu_touch_down(x, y, now_ms);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_CUSTOM_MENU_H */
