#ifndef G4HOST_BRIDGE_EXTRAS_H
#define G4HOST_BRIDGE_EXTRAS_H

/* =========================================================================
 * g4host_bridge_extras.h —— Phase 3 扩展聚合入口（多语言/真实电量%/LCD VPH 校色）
 * ========================================================================= */

#include <time.h>
#include "g4host_bridge_lang.h"
#include "g4host_bridge_batt.h"
#include "g4host_bridge_lcd_cal.h"

static inline uint64_t g4extras_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000l);
}

static inline int g4extras_get_yap_grain(void)
{
#ifdef G4HOST_ASTRA_CONFIG_H
    int v = g4astra_cfg_get_yap_grain();
    return (v < 0) ? 0 : (v > 4 ? 4 : v);
#else
    return 0;
#endif
}

static inline void g4extras_set_yap_grain(int lv)
{
    int v = (lv < 0) ? 0 : (lv > 4 ? 4 : lv);
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_yap_grain(v);
    (void)g4astra_cfg_persist_key_to_internal("yap_grain", v);
#endif
#ifdef G4HOST_BRIDGE_ISP_LIRO_H
    (void)g4liro_apply_yap_grain((uint8_t)v);
#endif
}

static inline int g4extras_get_lcd_cal_preset(void)
{
#ifdef G4HOST_ASTRA_CONFIG_H
    int v = g4astra_cfg_get_lcd_cal_preset();
    return (v < 0) ? 0 : (v > 5 ? 5 : v);
#else
    return 0;
#endif
}

static inline void g4extras_set_lcd_cal_preset(int preset)
{
    int p = (preset < 0) ? 0 : (preset > 5 ? 5 : preset);
    int t = 0;
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_lcd_cal_preset(p);
    t = g4astra_cfg_get_lcd_cal_temp();
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_preset", p);
#endif
    g4cal_set_config((uint32_t)p, (int32_t)t);
    (void)g4cal_apply_now(g4extras_now_ms());
}

static inline int g4extras_get_lcd_cal_temp_idx(void)
{
    int t = 0;
#ifdef G4HOST_ASTRA_CONFIG_H
    t = g4astra_cfg_get_lcd_cal_temp();
#endif
    return (t <= -10) ? 0 : ((t >= 10) ? 6 : (int)((t + 14) / 4));
}

static inline void g4extras_set_lcd_cal_temp_idx(int idx)
{
    int k = (idx < 0) ? 0 : (idx > 6 ? 6 : idx);
    int t = (k - 3) * 4;
    int p = 0;
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_lcd_cal_temp(t);
    p = g4astra_cfg_get_lcd_cal_preset();
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_temp", t);
#endif
    g4cal_set_config((uint32_t)p, (int32_t)t);
    (void)g4cal_apply_now(g4extras_now_ms());
}

static inline int g4extras_get_lut_grp_cnt(void)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_grp_cnt();
#else
    return 1;
#endif
}

static inline int g4extras_get_lut_grp(void)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_cur_grp();
#else
    return 0;
#endif
}

static inline void g4extras_set_lut_grp(int grp)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    (void)g4liro_pack_set_group(grp);
#else
    (void)grp;
#endif
}

static inline const char *g4extras_get_lut_grp_name(int grp)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_grp_name(grp);
#else
    return (grp == 0) ? "原厂五代创意外观" : "未加载滤镜包";
#endif
}

static inline int g4extras_get_lut_look_cnt(int grp)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_look_cnt(grp);
#else
    (void)grp;
    return 12;
#endif
}

static inline int g4extras_get_lut_look(void)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_cur_look();
#else
    return 0;
#endif
}

static inline void g4extras_set_lut_look(int look_1based)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    (void)g4liro_pack_set_look(look_1based);
#else
    (void)look_1based;
#endif
}

static inline const char *g4extras_get_lut_look_name(int grp, int idx_0based)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_look_name(grp, idx_0based);
#else
    (void)grp;
    (void)idx_0based;
    return "未加载滤镜";
#endif
}

static inline void g4extras_reset_defaults(void)
{
    g4extras_set_yap_grain(0);
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    (void)g4liro_pack_set_look(0);
    (void)g4liro_pack_set_group(0);
#endif
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_lcd_cal_preset(0);
    g4astra_cfg_set_lcd_cal_temp(0);
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_preset", 0);
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_temp", 0);
#endif
    g4cal_set_config(0u, 0);
    (void)g4cal_apply_now(g4extras_now_ms());
#ifdef G4HOST_BRIDGE_INPUT_H
    g4input_tp_cal_reset_default();
#endif
}

/* =========================================================================
 * S-Log / HLG Gamma 监看辅助 (0x02b15332) 与用户态 B 门定时器 (0x02b198ae / 0x02b198d2)
 * ========================================================================= */
#define G4EXTRAS_APPFW_OFF_SET_GAMMA_ASSIST_LEAF  0x02b15332u
#define G4EXTRAS_APPFW_OFF_SET_BULB_TIMER_LEAF    0x02b198aeu
#define G4EXTRAS_APPFW_OFF_CANCEL_BULB_TIMER_LEAF 0x02b198d2u
#define G4EXTRAS_APPFW_OFF_BULB_EXP_GETTER        0x01f5afe8u
#define G4EXTRAS_APPFW_OFF_BULB_SHOOTING_STATE    0x07434cbcu
#define G4EXTRAS_APPFW_OFF_SETTING_BULB_TIMER     0x07435f60u
#define G4EXTRAS_EVT_BULB_S2_STOP                 0x020f004au

enum {
    G4BULB_ACT_NONE          = 0,
    G4BULB_ACT_SEND_STOP_EVT = 1,
    G4BULB_ACT_FALLBACK_S2   = 2
};

typedef struct {
    uint32_t configured_sec;
    int      configured_on;
    int      exposing;
    int      cancel_latched;
    int      stop_stage;
    uint64_t deadline_ms;
    uint64_t stop_sent_ms;
} g4bulb_timer_state_t;

static pthread_mutex_t      g4bulb_mu = PTHREAD_MUTEX_INITIALIZER;
static g4bulb_timer_state_t g4bulb_st = { 0u, 0, 0, 0, 0, 0ULL, 0ULL };
static volatile int         g4bulb_exposing_fast = 0;
static volatile int         g4extras_leaf_hooks_installed = 0;

typedef void (*g4extras_leaf_io_fn_t)(const uint32_t *in_p, uint32_t *out_err);
static g4extras_leaf_io_fn_t g4extras_orig_set_gamma_assist  = NULL;
static g4extras_leaf_io_fn_t g4extras_orig_set_bulb_timer    = NULL;
static g4extras_leaf_io_fn_t g4extras_orig_cancel_bulb_timer = NULL;

static inline void g4bulb_reset_for_test(void)
{
    pthread_mutex_lock(&g4bulb_mu);
    memset(&g4bulb_st, 0, sizeof(g4bulb_st));
    __atomic_store_n(&g4bulb_exposing_fast, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g4bulb_mu);
}

static inline void g4bulb_disarm_active(void)
{
    pthread_mutex_lock(&g4bulb_mu);
    g4bulb_st.exposing       = 0;
    g4bulb_st.cancel_latched = 0;
    g4bulb_st.stop_stage     = 0;
    g4bulb_st.deadline_ms    = 0ULL;
    g4bulb_st.stop_sent_ms   = 0ULL;
    __atomic_store_n(&g4bulb_exposing_fast, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g4bulb_mu);
}

static inline int g4bulb_is_exposing(void)
{
    return __atomic_load_n(&g4bulb_exposing_fast, __ATOMIC_ACQUIRE);
}

static inline void g4bulb_on_set_timer(uint32_t setting_val, uint32_t duration_sec)
{
    pthread_mutex_lock(&g4bulb_mu);
    g4bulb_st.configured_on = (setting_val == 0u) ? 1 : 0;
    if (duration_sec >= 1u && duration_sec <= 3600u) {
        g4bulb_st.configured_sec = duration_sec;
    }
    if (setting_val != 0u) {
        g4bulb_st.deadline_ms = 0ULL;
        g4bulb_st.stop_stage  = 0;
    }
    pthread_mutex_unlock(&g4bulb_mu);
}

static inline void g4bulb_on_cancel_timer(void)
{
    pthread_mutex_lock(&g4bulb_mu);
    if (g4bulb_st.exposing) {
        g4bulb_st.cancel_latched = 1;
    }
    g4bulb_st.deadline_ms = 0ULL;
    g4bulb_st.stop_stage  = 0;
    pthread_mutex_unlock(&g4bulb_mu);
}

static inline uint32_t g4bulb_read_model_exp_sec(uintptr_t app_base)
{
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (app_base != 0u) {
        static const uint8_t sig_get[4] = { 0x04u, 0x48u, 0x80u, 0xb5u };
        const void *fn_va = (const void *)(app_base + G4EXTRAS_APPFW_OFF_BULB_EXP_GETTER);
        if (memcmp(fn_va, sig_get, sizeof(sig_get)) == 0) {
            typedef const uint32_t *(*g4bulb_get_ptr_fn_t)(void);
            const uint32_t *p = ((g4bulb_get_ptr_fn_t)(app_base + G4EXTRAS_APPFW_OFF_BULB_EXP_GETTER + 1u))();
            if ((uintptr_t)p > 0x10000u) {
                uint32_t v = *p;
                if (v >= 1u && v <= 3600u) {
                    return v;
                }
            }
        }
    }
#else
    (void)app_base;
#endif
    return 0u;
}

static inline int g4bulb_poll_tick(
    uint32_t bulb_shooting_state,
    uint32_t setting_bulb_timer_val,
    uint32_t model_exp_sec,
    uint64_t now_ms)
{
    int act = G4BULB_ACT_NONE;
    uint32_t armed_sec = 0u;
    pthread_mutex_lock(&g4bulb_mu);
    if (bulb_shooting_state == 0u) {
        g4bulb_st.exposing       = 0;
        g4bulb_st.cancel_latched = 0;
        g4bulb_st.stop_stage     = 0;
        g4bulb_st.deadline_ms    = 0ULL;
        g4bulb_st.stop_sent_ms   = 0ULL;
        __atomic_store_n(&g4bulb_exposing_fast, 0, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g4bulb_mu);
        return G4BULB_ACT_NONE;
    }
    if (setting_bulb_timer_val != 0u) {
        g4bulb_st.deadline_ms = 0ULL;
        g4bulb_st.stop_stage  = 0;
        pthread_mutex_unlock(&g4bulb_mu);
        return G4BULB_ACT_NONE;
    }
    if (!g4bulb_st.exposing) {
        g4bulb_st.exposing       = 1;
        g4bulb_st.cancel_latched = 0;
        g4bulb_st.stop_stage     = 0;
        g4bulb_st.stop_sent_ms   = 0ULL;
        __atomic_store_n(&g4bulb_exposing_fast, 1, __ATOMIC_RELEASE);
        uint32_t dur = (model_exp_sec >= 1u && model_exp_sec <= 3600u)
            ? model_exp_sec : g4bulb_st.configured_sec;
        if (dur >= 1u && dur <= 3600u) {
            g4bulb_st.deadline_ms = now_ms + (uint64_t)dur * 1000ULL;
            armed_sec = dur;
        } else {
            g4bulb_st.deadline_ms = 0ULL;
        }
        pthread_mutex_unlock(&g4bulb_mu);
        if (armed_sec != 0u) {
            logf_("G4BULB_ARMED: state=%u dur=%us now=%llu",
                  bulb_shooting_state, armed_sec, (unsigned long long)now_ms);
        }
        return G4BULB_ACT_NONE;
    }
    if (!g4bulb_st.cancel_latched && g4bulb_st.deadline_ms != 0ULL) {
        if (g4bulb_st.stop_stage == 0 && now_ms >= g4bulb_st.deadline_ms) {
            g4bulb_st.stop_stage   = 1;
            g4bulb_st.stop_sent_ms = now_ms;
            act = G4BULB_ACT_SEND_STOP_EVT;
        } else if (g4bulb_st.stop_stage == 1 && now_ms >= (g4bulb_st.stop_sent_ms + 450ULL)) {
            g4bulb_st.stop_stage = 2;
            act = G4BULB_ACT_FALLBACK_S2;
        }
    }
    pthread_mutex_unlock(&g4bulb_mu);
    return act;
}

/* appFw.so gamma_disp_assist_state 枚举 (0x034e3588 表 + 0x02b27210 TBB 实证):
 *   0 = GAMMA_DISP_ASSIST_STATE_SLOG2   (VDF 0x2001/0x011d wire 1) -> G4CAL_GAMMA_ASSIST_SLOG2    (1)
 *   1 = GAMMA_DISP_ASSIST_STATE_SLOG3   (VDF 0x2001/0x011d wire 2) -> G4CAL_GAMMA_ASSIST_SLOG3    (2)
 *   2 = GAMMA_DISP_ASSIST_STATE_HLG2020 (VDF 0x2001/0x011d wire 4) -> G4CAL_GAMMA_ASSIST_HLG_2020 (3)
 *   3 = GAMMA_DISP_ASSIST_STATE_HLG709  (VDF 0x2001/0x011d wire 3) -> G4CAL_GAMMA_ASSIST_HLG_709  (4)
 *   4 = GAMMA_DISP_ASSIST_STATE_INVALID (VDF 0x2001/0x011d wire 0) -> G4CAL_GAMMA_ASSIST_OFF      (0)
 */
static inline uint32_t g4extras_map_appfw_gamma_assist_state(uint32_t appfw_state)
{
    switch (appfw_state) {
    case 0u: return G4CAL_GAMMA_ASSIST_SLOG2;
    case 1u: return G4CAL_GAMMA_ASSIST_SLOG3;
    case 2u: return G4CAL_GAMMA_ASSIST_HLG_2020;
    case 3u: return G4CAL_GAMMA_ASSIST_HLG_709;
    case 4u:
    default: return G4CAL_GAMMA_ASSIST_OFF;
    }
}

static __attribute__((unused)) void g4extras_hook_set_gamma_disp_assist(
    const uint32_t *in_mode, uint32_t *out_err)
{
    /* 拦截五代专属 VDF 0x2001/0x011d 调用，改由 ZV-E10 VPH PanelOut 硬件 LUT+3x3 矩阵实时渲染 */
    (void)g4extras_orig_set_gamma_assist;
    if (out_err != NULL) {
        *out_err = 0u;
    }
    uint32_t raw_state = (in_mode != NULL) ? in_mode[0] : 4u;
    uint32_t next_mode = g4extras_map_appfw_gamma_assist_state(raw_state);
    uint32_t prev_mode = g4cal_get_gamma_assist_mode();
    g4cal_set_gamma_assist_mode(next_mode);
    if (next_mode != prev_mode || (next_mode != G4CAL_GAMMA_ASSIST_OFF && !g4cal_was_active)) {
        int rc = g4cal_apply_now(g4extras_now_ms());
        logf_("G4CAL_GAMMA_ASSIST: raw=%u mode %u -> %u (vph_rc=%d)", raw_state, prev_mode, next_mode, rc);
    }
}

static __attribute__((unused)) void g4extras_hook_set_bulb_timer(
    const uint32_t *in_p, uint32_t *out_err)
{
    (void)g4extras_orig_set_bulb_timer;
    if (out_err != NULL) {
        *out_err = 0u;
    }
    if (in_p != NULL) {
        g4bulb_on_set_timer(in_p[1], in_p[2]);
        logf_("G4BULB_SET: cam=%u enable_val=%u dur=%us", in_p[0], in_p[1], in_p[2]);
    }
}

static __attribute__((unused)) void g4extras_hook_cancel_bulb_timer(
    const uint32_t *in_p, uint32_t *out_err)
{
    (void)in_p;
    (void)g4extras_orig_cancel_bulb_timer;
    if (out_err != NULL) {
        *out_err = 0u;
    }
    g4bulb_on_cancel_timer();
}

static inline void g4extras_install_hooks(
    uintptr_t app_base, int enable_batt_pct, int lcd_preset, int lcd_temp)
{
    g4lang_install_hooks(app_base);
    g4batt_install_hooks(app_base, enable_batt_pct);
    g4cal_set_config((uint32_t)lcd_preset, (int32_t)lcd_temp);
#ifdef G4HOST_BRIDGE_MENU_H
    (void)g4menu_patch_iso_ui_masks(app_base);
    (void)g4menu_install_fl23_look_ui(app_base);
#endif
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (app_base != 0u && __atomic_exchange_n(&g4extras_leaf_hooks_installed, 1, __ATOMIC_ACQ_REL) == 0) {
        static const uint8_t sig_gamma[12] = {
            0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x00u, 0x20u, 0x3bu, 0x21u
        };
        static const uint8_t sig_bulb_set[12] = {
            0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x0au, 0x20u, 0xfcu, 0x21u
        };
        static const uint8_t sig_bulb_cancel[12] = {
            0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x0au, 0x20u, 0xfdu, 0x21u
        };
        uintptr_t p_gamma = app_base + G4EXTRAS_APPFW_OFF_SET_GAMMA_ASSIST_LEAF;
        if (memcmp((const void *)p_gamma, sig_gamma, sizeof(sig_gamma)) == 0) {
            g4extras_orig_set_gamma_assist = (g4extras_leaf_io_fn_t)g4hook_make_thumb_trampoline_unaligned12(
                p_gamma, (void *)g4extras_hook_set_gamma_disp_assist, "appFw:set_gamma_disp_assist_leaf");
        } else {
            logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 set_gamma_disp_assist hook",
                  (unsigned)G4EXTRAS_APPFW_OFF_SET_GAMMA_ASSIST_LEAF);
        }
        uintptr_t p_bset = app_base + G4EXTRAS_APPFW_OFF_SET_BULB_TIMER_LEAF;
        if (memcmp((const void *)p_bset, sig_bulb_set, sizeof(sig_bulb_set)) == 0) {
            g4extras_orig_set_bulb_timer = (g4extras_leaf_io_fn_t)g4hook_make_thumb_trampoline_unaligned12(
                p_bset, (void *)g4extras_hook_set_bulb_timer, "appFw:set_bulb_timer_leaf");
        } else {
            logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 set_bulb_timer hook",
                  (unsigned)G4EXTRAS_APPFW_OFF_SET_BULB_TIMER_LEAF);
        }
        uintptr_t p_bcan = app_base + G4EXTRAS_APPFW_OFF_CANCEL_BULB_TIMER_LEAF;
        if (memcmp((const void *)p_bcan, sig_bulb_cancel, sizeof(sig_bulb_cancel)) == 0) {
            g4extras_orig_cancel_bulb_timer = (g4extras_leaf_io_fn_t)g4hook_make_thumb_trampoline_unaligned12(
                p_bcan, (void *)g4extras_hook_cancel_bulb_timer, "appFw:cancel_bulb_timer_leaf");
        } else {
            logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 cancel_bulb_timer hook",
                  (unsigned)G4EXTRAS_APPFW_OFF_CANCEL_BULB_TIMER_LEAF);
        }
    }
#endif
}

#endif /* G4HOST_BRIDGE_EXTRAS_H */
