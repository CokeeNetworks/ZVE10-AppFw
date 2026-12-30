/**
 * @file g4host_bridge_ui60.h
 * @brief UI 60Hz 锁相环、静态菜单防假死与全界面单击直达触控优化
 *
 * 核心机制：
 *   1. appFw 60Hz 帧门限补丁 (+0x0054fa5a/fad4/fae6 -> 9900/9901us)；
 *   2. UI 主循环 [app_base+0x0054f494..0x0054f4a2] 期间在 osal_rcv_msg_tmo 施加 CLOCK_MONOTONIC
 *      16.67ms 锁相调速，并对 tmout_ms < 0 静态菜单无限阻塞钳位至 <=16ms 防假死；
 *   3. 清除触控入队/0x26c 瞬态抑制门控 (+0x0054ebde/+0x0054ec5e/+0x0054f84c)，缩短 MenuTab
 *      定时器 (+0x00780b38/+0x00780d5e -> 80ms)，并优化 libOb5::WidgetSystem 手势识别器。
 */

#ifndef G4HOST_BRIDGE_UI60_H
#define G4HOST_BRIDGE_UI60_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G4UI60_TICK_CHK_OFF      0x0054fa56u
#define G4UI60_TICK_CMP_OFF      0x0054fa5au
#define G4UI60_TICK_UPD_OFF      0x0054fad4u
#define G4UI60_TICK_RST_OFF      0x0054fae6u
#define G4UI60_RCV_LR_MIN_OFF    0x0054f494u
#define G4UI60_RCV_LR_MAX_OFF    0x0054f4a2u
#define G4UI60_FRAME_NS_60HZ     16666667ULL
#define G4UI60_TOUCH_TDOWN_OFF   0x0054dcacu
#define G4UI60_TOUCH_CORNER_OFF  0x0054dd30u
#define G4UI60_TOUCH_RECT_OFF    0x03d53ad0u
#define G4UI60_WS_FRAME_STEP_OFF 0x000004b0u

static uintptr_t         g4ui60_app_base          = 0u;
static volatile int      g4ui60_enabled           = 0;
static volatile int      g4ui60_tick_ok           = 0;
static volatile int      g4ui60_ws_step_applied   = 0;
static volatile uint32_t g4ui60_ws_step_log_cnt   = 0u;
static volatile uint64_t g4ui60_touch_wake_until_ms = 0ULL;
static volatile uint32_t g4ui60_pll_log_cnt       = 0u;
static volatile uint32_t g4ui60_cur_scr           = 0u;

static inline void g4ui60_set_cur_scr(uint32_t scr)
{
    __atomic_store_n(&g4ui60_cur_scr, scr, __ATOMIC_RELEASE);
}

static inline uint32_t g4ui60_get_cur_scr(void)
{
    return __atomic_load_n(&g4ui60_cur_scr, __ATOMIC_ACQUIRE);
}

static inline uint64_t g4ui60_mono_ns(void)
{
    struct timespec ts = { 0, 0 };
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static inline uint64_t g4ui60_mono_ms(void)
{
    return g4ui60_mono_ns() / 1000000ULL;
}

/* 纯函数：计算 UI 主循环有效 osal_rcv_msg_tmo 超时 (ms)
 * 严禁拉长原生短超时 (如 tick_9900 产生的 tmo=9ms 不得被拉长至 16ms 导致帧率跌落至 20-28fps) */
static inline int32_t g4ui60_compute_pll_tmo_ms(
    int32_t tmout_ms, uint64_t now_ns, uint64_t *next_ns_io,
    uint64_t touch_wake_until_ms, uint64_t now_ms)
{
    if (now_ms < touch_wake_until_ms && (tmout_ms < 0 || tmout_ms > 2)) {
        return 2;
    }
    if (tmout_ms < 0) {
        return 16;
    }
    if (tmout_ms > 0 && tmout_ms <= 30 && next_ns_io != NULL && now_ns > 0ULL) {
        uint64_t next_ns = *next_ns_io;
        if (next_ns == 0ULL || now_ns + 2000000ULL >= next_ns) {
            next_ns += G4UI60_FRAME_NS_60HZ;
            if (next_ns < now_ns + 1000000ULL || next_ns > now_ns + 33333334ULL) {
                next_ns = now_ns + G4UI60_FRAME_NS_60HZ;
            }
            *next_ns_io = next_ns;
        }
        uint64_t rem_ns = (next_ns > now_ns) ? (next_ns - now_ns) : 1000000ULL;
        int32_t eff_ms = (int32_t)((rem_ns + 500000ULL) / 1000000ULL);
        if (eff_ms < 1) eff_ms = 1;
        else if (eff_ms > 12) eff_ms = 12;
        if (eff_ms > tmout_ms) eff_ms = tmout_ms;
        return eff_ms;
    }
    return tmout_ms;
}

/* 运行期调用：若调用方 LR 处于 UI 主循环，则施加 60Hz PLL 与静态菜单防假死钳位 */
static inline int32_t g4ui60_adjust_rcv_tmo(uintptr_t caller_lr, int32_t tmout_ms)
{
    if (!__atomic_load_n(&g4ui60_enabled, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&g4ui60_tick_ok, __ATOMIC_ACQUIRE)) {
        return tmout_ms;
    }
    uintptr_t base = g4ui60_app_base;
    if (!base || caller_lr < base + G4UI60_RCV_LR_MIN_OFF || caller_lr > base + G4UI60_RCV_LR_MAX_OFF) {
        return tmout_ms;
    }
    static uint64_t s_next_ns = 0ULL;
    uint64_t now_ns = g4ui60_mono_ns();
    uint64_t wake_ms = __atomic_load_n(&g4ui60_touch_wake_until_ms, __ATOMIC_ACQUIRE);
    int32_t eff = g4ui60_compute_pll_tmo_ms(tmout_ms, now_ns, &s_next_ns, wake_ms, now_ns / 1000000ULL);
    if (tmout_ms > 0 && tmout_ms <= 30) {
        uint32_t n = __sync_add_and_fetch(&g4ui60_pll_log_cnt, 1u);
        if (n <= 8u) {
            logf_("G4UI60_PLL #%u: tmo=%d->%d", n, (int)tmout_ms, (int)eff);
        }
    }
    return eff;
}

static inline void g4ui60_reset_ws_frame_step(void)
{
    __atomic_store_n(&g4ui60_ws_step_applied, 0, __ATOMIC_RELEASE);
}

/* 持续校验 WidgetSystem 60fps 帧步进 ([ws+0x4b0] -> 0)：
 * 每次切屏或唤醒后原厂可能重设 [ws+0x4b0]=1/2，因此改为可重入检查；关闭 60Hz 时恢复 1。 */
static inline int g4ui60_apply_ws_frame_step(void *ws, int enabled)
{
    uintptr_t wp = (uintptr_t)ws;
#if UINTPTR_MAX == 0xffffffffu
    if (wp < 0x10000u || wp >= 0xc0000000u || (wp & 3u) != 0u) return 0;
#else
    if (ws == NULL || (wp & 3u) != 0u) return 0;
#endif
    volatile uint32_t *step = (volatile uint32_t *)(wp + G4UI60_WS_FRAME_STEP_OFF);
    uint32_t prev = *step;
    if (enabled) {
        __atomic_store_n(&g4ui60_ws_step_applied, 1, __ATOMIC_RELEASE);
        if (prev != 0u) {
            *step = 0u;
            uint32_t n = __sync_add_and_fetch(&g4ui60_ws_step_log_cnt, 1u);
            if (n <= 8u) {
                logf_("G4UI60_WS_STEP #%u: WidgetSystem frame step %u -> 0 (60fps, ws=%p)",
                      n, (unsigned)prev, ws);
            }
            return 1;
        }
        return 0;
    }
    __atomic_store_n(&g4ui60_ws_step_applied, 0, __ATOMIC_RELEASE);
    if (prev == 0u) {
        *step = 1u;
        return 1;
    }
    return 0;
}

/* 偶发触摸失效自愈：若同槽距上次触摸 >=3s 仍残留非零 button_down_mask (+0x4e0)，
 * 说明上次抬手因弹窗/切屏丢失，自动清零卡死掩码并重置坐标哨兵，防止 WidgetSystem 永远吞掉后续点击 */
static inline int g4ui60_recover_stuck_ws_slot(
    void *ws, uint8_t id, uint64_t now_ms, uint64_t *last_touch_ms_io)
{
    if (id >= 4u || last_touch_ms_io == NULL) {
        return 0;
    }
    uintptr_t wp = (uintptr_t)ws;
#if UINTPTR_MAX == 0xffffffffu
    if (wp < 0x10000u || wp >= 0xc0000000u || (wp & 3u) != 0u) return 0;
#else
    if (ws == NULL || (wp & 3u) != 0u) return 0;
#endif
    uint64_t prev_ms = *last_touch_ms_io;
    *last_touch_ms_io = now_ms;
    if (prev_ms == 0ULL || now_ms <= prev_ms || (now_ms - prev_ms) < 3000ULL) {
        return 0;
    }
    volatile uint32_t *btn_mask = (volatile uint32_t *)(wp + (uintptr_t)id * 0x14u + 0x4e0u);
    uint32_t stale = *btn_mask;
    if (stale == 0u) {
        return 0;
    }
    *btn_mask = 0u;
    volatile int16_t *slot_xy = (volatile int16_t *)(wp + (uintptr_t)id * 0x14u + 0x4dcu);
    slot_xy[0] = (int16_t)0x7fff;
    slot_xy[1] = (int16_t)0x7fff;
    return 1;
}

/* 优化 WidgetSystem 手势参数，并于抬手时清零 last_x/y 坐标槽 (+0x4dc/+0x4de)，严禁覆写 +0x4e0 按键掩码 */
static inline void g4ui60_clear_ws_slot_xy(void *ws, uint8_t id)
{
    uintptr_t wp = (uintptr_t)ws;
#if UINTPTR_MAX == 0xffffffffu
    if (wp < 0x10000u || wp >= 0xc0000000u || (wp & 3u) != 0u) return;
#else
    if (ws == NULL || (wp & 3u) != 0u) return;
#endif
    if (id < 4u) {
        volatile int16_t *slot_xy = (volatile int16_t *)(wp + (uintptr_t)id * 0x14u + 0x4dcu);
        slot_xy[0] = (int16_t)0x7fff;
        slot_xy[1] = (int16_t)0x7fff;
    }
}

static inline void g4ui60_prep_ws_touch(void *ws, uint8_t id, uint32_t scr, int is_down)
{
    uintptr_t wp = (uintptr_t)ws;
#if UINTPTR_MAX == 0xffffffffu
    if (wp < 0x10000u || wp >= 0xc0000000u || (wp & 3u) != 0u) return;
#else
    if (ws == NULL || (wp & 3u) != 0u) return;
#endif
    if (__atomic_load_n(&g4ui60_enabled, __ATOMIC_ACQUIRE)) {
        (void)g4ui60_apply_ws_frame_step(ws, 1);
    }
    uint64_t until = g4ui60_mono_ms() + 250ULL;
    __atomic_store_n(&g4ui60_touch_wake_until_ms, until, __ATOMIC_RELEASE);

    if (!is_down && id < 4u) {
        volatile int16_t *slot_xy = (volatile int16_t *)((uintptr_t)ws + (uintptr_t)id * 0x14u + 0x4dcu);
        slot_xy[0] = (int16_t)0x7fff;
        slot_xy[1] = (int16_t)0x7fff;
    }
    uint16_t *ga = (uint16_t *)((uintptr_t)ws + 0x20u);
    if (ga[0] >= 200u && ga[0] <= 3000u && ga[5] >= 2u && ga[5] <= 64u) {
        int need_dbl = (scr == 0x25u || scr == 0x70u || scr == 0x71u || scr == 0x1b3u || scr == 0x1b5u);
        uint16_t tap_wait = need_dbl ? 240u : 35u;
        if (ga[0] != 800u)     ga[0] = 800u;
        if (ga[1] != tap_wait) ga[1] = tap_wait;
        if (ga[5] != 24u)      ga[5] = 24u;
        if (ga[6] != 280u)     ga[6] = 280u;
    }
}

typedef int (*g4ui60_touch_down_fn_t)(int slot, int x, int y);
static g4ui60_touch_down_fn_t g4ui60_orig_touch_down = NULL;
static int32_t                g4ui60_orig_touch_rect[6];
static volatile int           g4ui60_orig_touch_rect_saved = 0;
static volatile int           g4ui60_touch_fs_enabled = 1;
static volatile uint32_t      g4ui60_touch_rect_sync_logs = 0u;

/* 纯函数：将 appFw+0x03d53ad0 底层触摸有效区与死区表按全屏触控开关实时同步（首次捕获原厂值） */
static inline int g4ui60_apply_touch_rect_for_buf(
    int32_t rt[6], int enabled, int *io_saved, int32_t saved_orig[6])
{
    if (!rt || !io_saved || !saved_orig) {
        return 0;
    }
    if (*io_saved == 0) {
        /* 仅在 appFw 已初始化出合理屏幕范围时快照原厂表，防止将未初始化全 0 误存为原厂值 */
        if (rt[0] < 0 || rt[1] < 400 || rt[1] > 640 ||
            rt[2] < 0 || rt[3] < 300 || rt[3] > 480 ||
            rt[0] >= rt[1] || rt[2] >= rt[3]) {
            return 0;
        }
        memcpy(saved_orig, rt, sizeof(int32_t) * 6u);
        *io_saved = 1;
    }
    if (enabled != 0) {
        if (rt[0] != 0 || rt[1] != 639 || rt[2] != 0 || rt[3] != 479 ||
            rt[4] != 0 || rt[5] != 0) {
            rt[0] = 0; rt[1] = 639; rt[2] = 0; rt[3] = 479; rt[4] = 0; rt[5] = 0;
            return 1;
        }
        return 0;
    }
    if (memcmp(rt, saved_orig, sizeof(int32_t) * 6u) != 0) {
        memcpy(rt, saved_orig, sizeof(int32_t) * 6u);
        return -1;
    }
    return 0;
}

static inline void g4ui60_sync_touch_rect_live(const char *tag)
{
    if (!g4ui60_app_base) {
        return;
    }
    int32_t *rt = (int32_t *)(g4ui60_app_base + G4UI60_TOUCH_RECT_OFF);
    int en = __atomic_load_n(&g4ui60_touch_fs_enabled, __ATOMIC_ACQUIRE);
    int saved = __atomic_load_n(&g4ui60_orig_touch_rect_saved, __ATOMIC_ACQUIRE);
    int was_saved = saved;
    int32_t raw_snap[6];
    if (!was_saved) {
        memcpy(raw_snap, rt, sizeof(raw_snap));
    }
    int rc = g4ui60_apply_touch_rect_for_buf(rt, en, &saved, g4ui60_orig_touch_rect);
    if (!was_saved && saved) {
        __atomic_store_n(&g4ui60_orig_touch_rect_saved, 1, __ATOMIC_RELEASE);
        logf_("G4UI60_TOUCH_RECT_RAW: rect=[%d,%d,%d,%d] dz=(%d,%d)",
              (int)raw_snap[0], (int)raw_snap[1], (int)raw_snap[2], (int)raw_snap[3],
              (int)raw_snap[4], (int)raw_snap[5]);
    }
    if (rc != 0) {
        __sync_synchronize();
        uint32_t n = __sync_add_and_fetch(&g4ui60_touch_rect_sync_logs, 1u);
        if (n <= 16u) {
            logf_("G4UI60_TOUCH_RECT_SYNC #%u (%s en=%d): rect=[%d,%d,%d,%d] dz=(%d,%d)",
                  n, tag ? tag : "?", en,
                  (int)rt[0], (int)rt[1], (int)rt[2], (int)rt[3], (int)rt[4], (int)rt[5]);
        }
    }
}

static inline int g4ui60_sync_touch_corner_live(uintptr_t app_base);

static inline void g4ui60_set_touch_fullscreen(int enabled)
{
    __atomic_store_n(&g4ui60_touch_fs_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
    if (g4ui60_app_base) {
        if (__atomic_load_n(&g4ui60_orig_touch_rect_saved, __ATOMIC_ACQUIRE) != 0) {
            g4ui60_sync_touch_rect_live("cfg");
        }
        (void)g4ui60_sync_touch_corner_live(g4ui60_app_base);
    }
}

/* ZV-1M2 原生触摸有效区 rect_tbl 随全屏触控开关实时切换：开=[0,639,0,479] dz=(0,0)，关=恢复原厂值 */
static int g4ui60_hook_touch_down(int slot, int x, int y)
{
    g4ui60_sync_touch_rect_live("tdown");
    return g4ui60_orig_touch_down ? g4ui60_orig_touch_down(slot, x, y) : 0;
}

static inline int g4ui60_patch_bytes(uintptr_t va, const uint8_t *exp_b, const uint8_t *new_b, size_t n, const char *tag){
    if (memcmp((const void *)va, exp_b, n) != 0) {
        logf_("G4UI60_PATCH WARN: %s @ 0x%lx sig mismatch", tag, (unsigned long)va);
        return 0;
    }
    uintptr_t page = va & ~(uintptr_t)4095u;
    size_t len = ((va + n) > (page + 4096u)) ? 8192u : 4096u;
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return 0;
    }
    memcpy((void *)va, new_b, n);
    __builtin___clear_cache((char *)va, (char *)(va + n));
    (void)mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    return (memcmp((const void *)va, new_b, n) == 0) ? 1 : 0;
}

static inline int g4ui60_patch_tick_mode(uintptr_t app_base, int enable_60hz)
{
    static const uint8_t ldrd_prefix[4]   = { 0xd0u, 0xe9u, 0x00u, 0x23u };
    static const uint8_t movw_r0_25332[4] = { 0x46u, 0xf2u, 0xf4u, 0x20u };
    static const uint8_t movw_r0_25333[4] = { 0x46u, 0xf2u, 0xf5u, 0x20u };
    static const uint8_t movw_r2_25333[4] = { 0x46u, 0xf2u, 0xf5u, 0x22u };
    static const uint8_t movw_r0_9900[4]  = { 0x42u, 0xf2u, 0xacu, 0x60u };
    static const uint8_t movw_r0_9901[4]  = { 0x42u, 0xf2u, 0xadu, 0x60u };
    static const uint8_t movw_r2_9901[4]  = { 0x42u, 0xf2u, 0xadu, 0x62u };
    static const uint8_t mid_upd[14] = {
        0x00u, 0x21u, 0x80u, 0x1au, 0x61u, 0xebu, 0x03u, 0x01u,
        0xc7u, 0xe9u, 0x08u, 0x01u, 0x04u, 0xe0u
    };

    if (!app_base) {
        return 0;
    }
    const uint8_t *p_chk = (const uint8_t *)(app_base + G4UI60_TICK_CHK_OFF);
    const uint8_t *p_cmp = (const uint8_t *)(app_base + G4UI60_TICK_CMP_OFF);
    const uint8_t *p_upd = (const uint8_t *)(app_base + G4UI60_TICK_UPD_OFF);
    const uint8_t *p_rst = (const uint8_t *)(app_base + G4UI60_TICK_RST_OFF);

    if (memcmp(p_chk, ldrd_prefix, 4u) != 0 || memcmp(p_upd + 4u, mid_upd, sizeof(mid_upd)) != 0) {
        return 0;
    }
    int is_factory = (memcmp(p_cmp, movw_r0_25332, 4u) == 0 &&
                      memcmp(p_upd, movw_r0_25333, 4u) == 0 &&
                      memcmp(p_rst, movw_r2_25333, 4u) == 0);
    int is_60hz    = (memcmp(p_cmp, movw_r0_9900, 4u) == 0 &&
                      memcmp(p_upd, movw_r0_9901, 4u) == 0 &&
                      memcmp(p_rst, movw_r2_9901, 4u) == 0);
    if (!is_factory && !is_60hz) {
        return 0;
    }
    if ((enable_60hz && is_60hz) || (!enable_60hz && is_factory)) {
        return 1;
    }
    uintptr_t page = (app_base + G4UI60_TICK_CHK_OFF) & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 8192u, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return 0;
    }
    memcpy((void *)p_cmp, enable_60hz ? movw_r0_9900 : movw_r0_25332, 4u);
    memcpy((void *)p_upd, enable_60hz ? movw_r0_9901 : movw_r0_25333, 4u);
    memcpy((void *)p_rst, enable_60hz ? movw_r2_9901 : movw_r2_25333, 4u);
    __builtin___clear_cache((char *)p_cmp, (char *)(p_rst + 4u));
    (void)mprotect((void *)page, 8192u, PROT_READ | PROT_EXEC);
    return 1;
}

static inline int g4ui60_patch_bytes_bi(
    uintptr_t va, const uint8_t *fac_b, const uint8_t *opt_b, size_t n, int enable_opt, const char *tag)
{
    const uint8_t *want_b = enable_opt ? opt_b : fac_b;
    const uint8_t *other_b = enable_opt ? fac_b : opt_b;
    if (memcmp((const void *)va, want_b, n) == 0) {
        return 1;
    }
    if (memcmp((const void *)va, other_b, n) != 0) {
        logf_("G4UI60_PATCH WARN: %s @ 0x%lx sig mismatch", tag, (unsigned long)va);
        return 0;
    }
    uintptr_t page = va & ~(uintptr_t)4095u;
    size_t len = ((va + n) > (page + 4096u)) ? 8192u : 4096u;
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return 0;
    }
    memcpy((void *)va, want_b, n);
    __builtin___clear_cache((char *)va, (char *)(va + n));
    (void)mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    return (memcmp((const void *)va, want_b, n) == 0) ? 1 : 0;
}

/* 双向应用/恢复 UI 60Hz 的 6 处触控去节流与 80ms 页签动画补丁，支持开机禁用后在菜单实时开启即完整生效 */
static inline int g4ui60_patch_touch_and_mtab_mode(uintptr_t app_base, int enable_60hz)
{
    static const uint8_t pre_enq1[4] = { 0xf9u, 0xf7u, 0x1eu, 0xfdu };
    static const uint8_t pre_enq2[4] = { 0xf9u, 0xf7u, 0xdeu, 0xfcu };
    static const uint8_t pre_sup[4]  = { 0x35u, 0xd1u, 0x00u, 0x28u };
    static const uint8_t exp_enq1[2] = { 0x1cu, 0xb1u }, pat_nop2[2] = { 0x00u, 0xbfu };
    static const uint8_t exp_enq2[2] = { 0x44u, 0xb9u };
    static const uint8_t exp_sup8[8] = { 0x33u, 0xd1u, 0x40u, 0x46u, 0xffu, 0xf7u, 0x56u, 0xfau };
    static const uint8_t pat_sup8[8] = { 0x00u, 0xbfu, 0x00u, 0x20u, 0x00u, 0xbfu, 0x00u, 0xbfu };
    static const uint8_t exp_mtab[4] = { 0x4fu, 0xf4u, 0x96u, 0x72u };
    static const uint8_t pat_mtab[4] = { 0x4fu, 0xf0u, 0x50u, 0x02u };
    static const uint8_t sig_crn[8]  = { 0xb9u, 0xf1u, 0x02u, 0x0fu, 0x00u, 0xf0u, 0xbeu, 0x80u };
    static const uint8_t pat_crn[8]  = { 0x2au, 0xe0u, 0x00u, 0xbfu, 0x00u, 0xbfu, 0x00u, 0xbfu };

    if (!app_base) {
        return 0;
    }
    int en = enable_60hz ? 1 : 0;
    int cnt = 0;
    if (memcmp((const void *)(app_base + 0x0054ebdau), pre_enq1, 4u) == 0) {
        cnt += g4ui60_patch_bytes_bi(app_base + 0x0054ebdeu, exp_enq1, pat_nop2, 2u, en, "tp_enq1_pass");
    }
    if (memcmp((const void *)(app_base + 0x0054ec5au), pre_enq2, 4u) == 0) {
        cnt += g4ui60_patch_bytes_bi(app_base + 0x0054ec5eu, exp_enq2, pat_nop2, 2u, en, "tp_enq2_pass");
    }
    if (memcmp((const void *)(app_base + 0x0054f848u), pre_sup, 4u) == 0) {
        cnt += g4ui60_patch_bytes_bi(app_base + 0x0054f84cu, exp_sup8, pat_sup8, 8u, en, "tp_26c_unsuppress");
    }
    cnt += g4ui60_patch_bytes_bi(app_base + 0x00780b38u, exp_mtab, pat_mtab, 4u, en, "mtab_80ms_a");
    cnt += g4ui60_patch_bytes_bi(app_base + 0x00780d5eu, exp_mtab, pat_mtab, 4u, en, "mtab_80ms_b");
    cnt += g4ui60_patch_bytes_bi(app_base + G4UI60_TOUCH_CORNER_OFF, sig_crn, pat_crn, 8u, en, "touch_corner_bypass");
    return cnt;
}

/* 全屏触控或 UI 60Hz 任一开启时，均保持 appFw+0x0054dd30 四角死区旁路生效，防止关闭 60Hz 后四角/边缘点击被原厂死区拦截 */
static inline int g4ui60_sync_touch_corner_live(uintptr_t app_base)
{
    static const uint8_t sig_crn[8] = { 0xb9u, 0xf1u, 0x02u, 0x0fu, 0x00u, 0xf0u, 0xbeu, 0x80u };
    static const uint8_t pat_crn[8] = { 0x2au, 0xe0u, 0x00u, 0xbfu, 0x00u, 0xbfu, 0x00u, 0xbfu };
    if (!app_base) {
        return 0;
    }
    int want_crn = (__atomic_load_n(&g4ui60_enabled, __ATOMIC_ACQUIRE) != 0 ||
                    __atomic_load_n(&g4ui60_touch_fs_enabled, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
    return g4ui60_patch_bytes_bi(app_base + G4UI60_TOUCH_CORNER_OFF, sig_crn, pat_crn, 8u, want_crn, "touch_corner_fs");
}

static inline int g4ui60_patch_tick_9900(uintptr_t app_base)
{
    return g4ui60_patch_tick_mode(app_base, 1);
}

/* Cokee 菜单实时热切换 UI 60Hz（同步切换 9900us tick、6 处触控/页签动画补丁与 ws frame_step，无需重启即完整生效） */
static inline int g4ui60_set_enabled_live(int enabled, void *ws)
{
    int en = enabled ? 1 : 0;
    __atomic_store_n(&g4ui60_enabled, en, __ATOMIC_RELEASE);
    int ok_tick = 0;
    int sub_cnt = 0;
    if (g4ui60_app_base != 0u) {
        ok_tick = g4ui60_patch_tick_mode(g4ui60_app_base, en);
        sub_cnt = g4ui60_patch_touch_and_mtab_mode(g4ui60_app_base, en);
        (void)g4ui60_sync_touch_corner_live(g4ui60_app_base);
        __atomic_store_n(&g4ui60_tick_ok, en ? ok_tick : 0, __ATOMIC_RELEASE);
        logf_("G4UI60_LIVE: en=%d tick=%d sub=%d/6 touch_fs=%d ws=%p",
              en, ok_tick, sub_cnt, __atomic_load_n(&g4ui60_touch_fs_enabled, __ATOMIC_ACQUIRE), ws);
    }
    if (ws != NULL) {
        (void)g4ui60_apply_ws_frame_step(ws, en);
    }
    return ok_tick;
}

static inline void g4ui60_install(uintptr_t app_base, int enabled)
{
    g4ui60_app_base = app_base;
    __atomic_store_n(&g4ui60_ws_step_applied, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4ui60_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
    if (!app_base) {
        logf_("G4UI60_INIT: disabled (app=0 en=%d)", enabled);
        return;
    }
    static const uint8_t sig_tdown[8] = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0x2du, 0xedu, 0x04u, 0x8bu };
    int ok_tdown = 0;
    __atomic_store_n(&g4ui60_orig_touch_rect_saved, 0, __ATOMIC_RELEASE);
    if (g4ui60_orig_touch_down == NULL &&
        memcmp((const void *)(app_base + G4UI60_TOUCH_TDOWN_OFF), sig_tdown, 8u) == 0) {
        g4ui60_orig_touch_down = (g4ui60_touch_down_fn_t)make_thumb_trampoline_8(
            app_base + G4UI60_TOUCH_TDOWN_OFF, (void *)g4ui60_hook_touch_down, "appFw:touch_down");
        ok_tdown = (g4ui60_orig_touch_down != NULL);
    } else if (g4ui60_orig_touch_down != NULL) {
        ok_tdown = 1;
    }
    if (!enabled) {
        int crn_ok = g4ui60_sync_touch_corner_live(app_base);
        logf_("G4UI60_INIT: disabled (app=%p en=0 tdown=%d touch_fs=%d crn=%d)",
              (void *)app_base, ok_tdown, __atomic_load_n(&g4ui60_touch_fs_enabled, __ATOMIC_ACQUIRE), crn_ok);
        return;
    }

    int ok_tick = g4ui60_patch_tick_9900(app_base);
    __atomic_store_n(&g4ui60_tick_ok, ok_tick, __ATOMIC_RELEASE);
    int sub_cnt = g4ui60_patch_touch_and_mtab_mode(app_base, 1);

    logf_("G4UI60_INIT: tick_9900=%d sub=%d/6 tdown=%d",
          ok_tick, sub_cnt, ok_tdown);
}

typedef void *(*g4ui60_sym_lookup_fn_t)(void *ctx, const char *sym);

/* 生产版 libOb5.so 混淆符号为 ...MsecTimdf（与 sys_getInstanceFU 同批重命名），兼容回退未混淆名 ...MsecTimeE */
static inline int g4ui60_resolve_ws_mouse_syms(g4ui60_sym_lookup_fn_t lookup_fn,
                                               void *ctx,
                                               void **out_press,
                                               void **out_move,
                                               void **out_rel)
{
    if (out_press) *out_press = NULL;
    if (out_move)  *out_move  = NULL;
    if (out_rel)   *out_rel   = NULL;
    if (!lookup_fn) {
        return 0;
    }
    void *p_press = lookup_fn(ctx, "_ZN2ux6wgtsys12WidgetSystem14postMousePressEhhNS_4core8MsecTimdf");
    if (!p_press) {
        p_press = lookup_fn(ctx, "_ZN2ux6wgtsys12WidgetSystem14postMousePressEhhNS_4core8MsecTimeE");
    }
    void *p_move = lookup_fn(ctx, "_ZN2ux6wgtsys12WidgetSystem13postMouseMoveEhssNS_4core8MsecTimdf");
    if (!p_move) {
        p_move = lookup_fn(ctx, "_ZN2ux6wgtsys12WidgetSystem13postMouseMoveEhssNS_4core8MsecTimeE");
    }
    void *p_rel = lookup_fn(ctx, "_ZN2ux6wgtsys12WidgetSystem16postMouseReleaseEhhNS_4core8MsecTimdf");
    if (!p_rel) {
        p_rel = lookup_fn(ctx, "_ZN2ux6wgtsys12WidgetSystem16postMouseReleaseEhhNS_4core8MsecTimeE");
    }
    if (out_press) *out_press = p_press;
    if (out_move)  *out_move  = p_move;
    if (out_rel)   *out_rel   = p_rel;
    return (p_press != NULL ? 1 : 0) + (p_move != NULL ? 1 : 0) + (p_rel != NULL ? 1 : 0);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_UI60_H */
