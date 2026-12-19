#ifndef ASTRA_RAMLIVE_R79_WAKE_ORIENT_H
#define ASTRA_RAMLIVE_R79_WAKE_ORIENT_H

/*
 * astra_ramlive_r79_wake_orient.h —— R79 五代菜单休眠快门唤醒与自动竖屏跨代归一化/失步自愈模块
 * 这段代码证明什么：
 *   1. 五代实时取景稳态下 scr 常为 0x0，仅能凭 g_rl_r77_panel_sleeping 与 movie_menu 节电标志 g_rl_r79_menu_ps_active
 *      判定休眠态，避免误吞取景态 S1(0x01f1) 半按对焦与 S2(0x00a7) 全按拍照；休眠期仍向 0x00924579 投递 20B 唤醒包并防盲拍。
 *   2. 反汇编 appFw.so (+0x007a6698/+0x007a66bc) 与真机 [RL00000086-157] 实证：实时取景自动竖屏读 ex_info&0xf，拍照 EXIF
 *      CameraOrientation 读 status&0xf，且转回横屏时 status=0x00060001 为新象限 1、ex_info=0x10006 为旧象限 6；
 *      必须优先剥离 status 低 4 位象限 {1,3,6,8} 并同步双写 status 与 ex_info，叠加初值重试与失步重注入根治横竖方向。
 */
#ifdef ZVE10_RAMLIVE
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <dlfcn.h>

#define RL_R79_UPM_WAKE_QID      0x00924579u
#define RL_R79_ROLL_START_QID    0x01170319u
#define RL_R79_RAW_ROLL_CODE     0x13000001u
#define RL_R79_DISP_ORI_OFF      0x0743270cu
#define RL_R79_VERT_SET_OFF      0x07437910u
#define RL_R79_ORI_LOCK_OFF      0x07439764u
#define RL_R79_SUBMODE_OFF       0x0742cc60u

typedef int  (*rl_r79_osal_valloc_fn_t)(uint32_t qid, void **out_msg, uint32_t sz, uint32_t wait_flag);
typedef int  (*rl_r79_osal_snd_fn_t)(uint32_t qid, void *msg);
typedef void (*rl_r79_roll_start_fn_t)(void *self, int *out_err);
typedef void (*rl_r79_seq_mps_fn_t)(void *self);
typedef int  (*rl_r79_get_ev_st_fn_t)(void *in_self, int ch, int code, void *out_ev);

static uintptr_t               g_rl_r79_app_base = 0u, g_rl_r79_ob5_base = 0u;
static rl_r79_osal_valloc_fn_t g_rl_r79_osal_valloc    = NULL;
static rl_r79_osal_snd_fn_t    g_rl_r79_osal_snd       = NULL;
static rl_r79_roll_start_fn_t  g_rl_r79_orig_roll_st   = NULL;
static rl_r79_seq_mps_fn_t     g_rl_r79_orig_start_mps = NULL, g_rl_r79_orig_end_mps = NULL;
static rl_r79_get_ev_st_fn_t   g_rl_r79_get_ev_status  = NULL;
static volatile uint32_t       g_rl_r79_menu_ps_active = 0u;
static volatile uint32_t       g_rl_r79_swallow_s1 = 0u, g_rl_r79_swallow_s2 = 0u;
static volatile uint64_t       g_rl_r79_wake_guard_ms = 0ULL, g_rl_r79_wake_sent_ms = 0ULL, g_rl_r79_wake_fb_due_ms = 0ULL;
static volatile uint32_t       g_rl_r79_roll_valid = 0u, g_rl_r79_roll_probed = 0u, g_rl_r79_last_roll_q = 1u;
static volatile uint32_t       g_rl_r79_prev_scr = 0xffffffffu, g_rl_r79_sync_tries = 0u, g_rl_r79_sync_target = 0xffffffffu;
static volatile uint64_t       g_rl_r79_enter_bb_ms = 0ULL, g_rl_r79_last_sync_ms = 0ULL, g_rl_r79_last_probe_ms = 0ULL;

static void rl_r79_ensure_syms(void) {
    if (!g_rl_r79_osal_valloc) g_rl_r79_osal_valloc = (rl_r79_osal_valloc_fn_t)dlsym(RTLD_DEFAULT, "osal_valloc_msg_wait");
    if (!g_rl_r79_osal_snd)    g_rl_r79_osal_snd    = (rl_r79_osal_snd_fn_t)dlsym(RTLD_DEFAULT, "osal_snd_msg");
    rl_r77_ensure_osal_syms();
}

static inline int rl_r79_is_sleeping(void) {
    return (__atomic_load_n(&g_rl_r77_panel_sleeping, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_rl_r77_panel_dimmed,   __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_rl_r79_menu_ps_active, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

static void rl_r79_trigger_shutter_wake(uint32_t key_code, uint64_t now) {
    uint64_t prev = __atomic_load_n(&g_rl_r79_wake_sent_ms, __ATOMIC_ACQUIRE);
    if (prev != 0ULL && now >= prev && (now - prev) < 220ULL) return;
    __atomic_store_n(&g_rl_r79_wake_sent_ms, now, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r79_wake_fb_due_ms, now + 150ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r79_sync_tries, 0u, __ATOMIC_RELEASE);
    rl_r79_ensure_syms();
    int snd_rc = -1;
    if (g_rl_r79_osal_valloc && g_rl_r79_osal_snd) {
        void *p_msg = NULL;
        if (g_rl_r79_osal_valloc(RL_R79_UPM_WAKE_QID, &p_msg, 20u, 1u) == 0 && p_msg) {
            uint32_t *m = (uint32_t *)p_msg;
            m[0] = 1u; m[1] = 1u; m[2] = 1u; m[3] = 0u; m[4] = 0u;
            snd_rc = g_rl_r79_osal_snd(RL_R79_UPM_WAKE_QID, p_msg);
            if (snd_rc != 0 && g_rl_r77_osal_free_msg) (void)g_rl_r77_osal_free_msg(RL_R79_UPM_WAKE_QID, p_msg);
        }
    }
    (void)g5_send_internal_event(ASTRA_WAKE_EVT_ID);
    logf_("RL_R79_SHUTTER_WAKE: code=0x%04x mps=%u ps=%u dim=%u scr=0x%x upm_rc=%d",
          key_code, __atomic_load_n(&g_rl_r79_menu_ps_active, __ATOMIC_RELAXED),
          __atomic_load_n(&g_rl_r77_panel_sleeping, __ATOMIC_RELAXED),
          __atomic_load_n(&g_rl_r77_panel_dimmed, __ATOMIC_RELAXED),
          __atomic_load_n(&g_rl_vdf_last_scr, __ATOMIC_RELAXED), snd_rc);
}

/* 这段代码证明什么：若 150ms 后仍处息屏或菜单休眠态，在主线程调用原厂面板点亮并自愈 VDF 端口与触控 IC。 */
static inline void rl_r79_check_wake_fallback(void) {
    uint64_t due = __atomic_load_n(&g_rl_r79_wake_fb_due_ms, __ATOMIC_ACQUIRE);
    if (due == 0ULL) return;
    if (!rl_r79_is_sleeping()) {
        __atomic_store_n(&g_rl_r79_wake_fb_due_ms, 0ULL, __ATOMIC_RELEASE);
        return;
    }
    if (g5_msec_now() < due || !__sync_bool_compare_and_swap(&g_rl_r79_wake_fb_due_ms, due, 0ULL)) return;
    __atomic_store_n(&g_rl_r79_menu_ps_active, 0u, __ATOMIC_RELEASE);
    rl_r77_on_usb_jack_wake("shutter_wake_fb");
}

/* 这段代码证明什么：过滤未就绪哨兵 (>=0x7ffffff0)，优先从 status 低 4 位提取当前象限 {1,3,6,8}，必要时回退 ex_info。 */
static inline uint32_t rl_r79_normalize_roll_status(uint32_t raw_st) {
    if (raw_st >= 0x7ffffff0u) return 0u;
    uint32_t q = raw_st & 0xfu;
    return (q == 1u || q == 3u || q == 6u || q == 8u) ? q : 0u;
}

static inline uint32_t rl_r79_pick_roll_q(int32_t st, uint32_t ex) {
    uint32_t q = rl_r79_normalize_roll_status((uint32_t)st);
    return q ? q : rl_r79_normalize_roll_status(ex);
}

static inline void rl_r79_record_roll_q(uint32_t q) {
    if (q == 0u) return;
    uint32_t prev = __atomic_exchange_n(&g_rl_r79_last_roll_q, q, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g_rl_r79_roll_valid, 1u, __ATOMIC_RELEASE);
    if (prev != q) __atomic_store_n(&g_rl_r79_sync_tries, 0u, __ATOMIC_RELEASE);
}

static inline int rl_r79_arm_shutter_wake(uint32_t code, uint64_t now) {
    uint32_t scr = __atomic_load_n(&g_rl_vdf_last_scr, __ATOMIC_RELAXED);
    int in_m = (__atomic_load_n(&g_rl_r79_menu_ps_active, __ATOMIC_ACQUIRE) != 0u || rl_r35_is_menu_scr(scr));
    if (code == 0x00a7u) __atomic_store_n(&g_rl_r79_swallow_s2, 1u, __ATOMIC_RELEASE);
    else if (in_m)       __atomic_store_n(&g_rl_r79_swallow_s1, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r79_wake_guard_ms, now + 480ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r40_s2_held, 0u, __ATOMIC_RELEASE);
    rl_r79_trigger_shutter_wake(code, now);
    return (code == 0x00a7u || in_m) ? 1 : 0;
}

/* 这段代码证明什么：在 InputService 回调入口拦截休眠期 S1/S2 防盲拍，并将 0x13000001 同步双写至 status(EXIF) 与 ex_info(竖屏UI)。 */
static inline int rl_r79_filter_infra_ev(g5_infra_input_ev_t *ev)
{
    if (!ev) return 0;
    rl_r79_check_wake_fallback();
    uint32_t code = ev->event_code;
    if (code == RL_R79_RAW_ROLL_CODE) {
        uint32_t q = rl_r79_pick_roll_q(ev->status, ev->ex_info);
        if (q != 0u) {
            rl_r79_record_roll_q(q);
            ev->status = (int32_t)q; ev->prev_status &= 0xfu; ev->ex_info = q; ev->repeat = 0u;
        }
        return 0;
    }
    if (code != 0x01f1u && code != 0x00a7u) {
        if (ev->status == 1 && __atomic_load_n(&g_rl_r77_panel_sleeping, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_rl_r79_wake_fb_due_ms, __ATOMIC_ACQUIRE) == 0ULL)
            __atomic_store_n(&g_rl_r79_menu_ps_active, 0u, __ATOMIC_RELEASE);
        return 0;
    }

    uint64_t now = g5_msec_now();
    uint64_t g_ms = __atomic_load_n(&g_rl_r79_wake_guard_ms, __ATOMIC_ACQUIRE);
    if (g_ms != 0ULL && now > g_ms + 1500ULL) {
        __atomic_store_n(&g_rl_r79_swallow_s1, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rl_r79_swallow_s2, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rl_r79_wake_guard_ms, 0ULL, __ATOMIC_RELEASE);
        g_ms = 0ULL;
    }
    if (rl_r79_is_sleeping() && ev->status != 0) return rl_r79_arm_shutter_wake(code, now);
    volatile uint32_t *p_sw = (code == 0x01f1u) ? &g_rl_r79_swallow_s1 : &g_rl_r79_swallow_s2;
    if (__atomic_load_n(p_sw, __ATOMIC_ACQUIRE) != 0u || (code == 0x00a7u && g_ms != 0ULL && now < g_ms)) {
        __atomic_store_n(p_sw, (ev->status != 0) ? 1u : 0u, __ATOMIC_RELEASE);
        if (ev->status == 0 && !__atomic_load_n(&g_rl_r79_swallow_s1, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&g_rl_r79_swallow_s2, __ATOMIC_ACQUIRE) && now >= g_ms)
            __atomic_store_n(&g_rl_r79_wake_guard_ms, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rl_r40_s2_held, 0u, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

static void rl_r79_hook_start_menu_ps(void *self) {
    __atomic_store_n(&g_rl_r79_menu_ps_active, 1u, __ATOMIC_RELEASE);
    logf_("RL_R79_MENU_PS: start (self=%p)", self);
    if (g_rl_r79_orig_start_mps) g_rl_r79_orig_start_mps(self);
}
static void rl_r79_hook_end_menu_ps(void *self) {
    __atomic_store_n(&g_rl_r79_menu_ps_active, 0u, __ATOMIC_RELEASE);
    logf_("RL_R79_MENU_PS: end (self=%p)", self);
    if (g_rl_r79_orig_end_mps) g_rl_r79_orig_end_mps(self);
}

/* 这段代码证明什么：接管 appFw:start_orientation_roll_notify (+0x02b3bd44)，对齐四代 0x01170319 启动报文 {0x64,0x80,0x05,0x01}。 */
static void rl_r79_hook_start_roll_notify(void *self, int *out_err)
{
    (void)self;
    rl_r79_ensure_syms();
    int rc = 2;
    if (g_rl_r79_osal_valloc && g_rl_r79_osal_snd) {
        void *p = NULL;
        if (g_rl_r79_osal_valloc(RL_R79_ROLL_START_QID, &p, 4u, 1u) == 0 && p) {
            uint8_t *b = (uint8_t *)p;
            b[0] = 0x64u; b[1] = 0x80u; b[2] = 0x05u; b[3] = 0x01u;
            rc = g_rl_r79_osal_snd(RL_R79_ROLL_START_QID, p);
            if (rc != 0 && g_rl_r77_osal_free_msg) (void)g_rl_r77_osal_free_msg(RL_R79_ROLL_START_QID, p);
        }
    } else if (g_rl_r79_orig_roll_st) {
        g_rl_r79_orig_roll_st(self, out_err);
        return;
    }
    if (out_err) *out_err = rc;
    logf_("RL_R79_ROLL_NOTIFY_START: qid=0x%08x msg={64,80,05,01} rc=%d", RL_R79_ROLL_START_QID, rc);
}

/* 这段代码证明什么：支持 GetEventStatus 初值探测重试，并在 scr==0xbb/0x0 取景稳态且 [+0x0743270c] 失步时经原生回调重同步竖屏。 */
static inline void rl_r79_poll_tick(uint32_t done_cnt, uint32_t scr)
{
    rl_r79_check_wake_fallback();
    uintptr_t app = g_rl_r79_app_base;
    if (done_cnt < 12u || !app) return;

    uint64_t now = g5_msec_now();
    if (__atomic_load_n(&g_rl_r79_roll_valid, __ATOMIC_ACQUIRE) == 0u) {
        uint32_t pn = __atomic_load_n(&g_rl_r79_roll_probed, __ATOMIC_ACQUIRE);
        uint64_t lp = __atomic_load_n(&g_rl_r79_last_probe_ms, __ATOMIC_ACQUIRE);
        if (pn < 10u && (pn == 0u || (now >= lp && (now - lp) >= 400ULL)) &&
            __sync_bool_compare_and_swap(&g_rl_r79_roll_probed, pn, pn + 1u)) {
            __atomic_store_n(&g_rl_r79_last_probe_ms, now, __ATOMIC_RELEASE);
            if (pn == 0u) { int dummy_err = 0; rl_r79_hook_start_roll_notify(NULL, &dummy_err); }
            if (g_rl_r79_get_ev_status && g_real_g5_in_obj) {
                uint8_t ev_buf[64] = {0};
                int grc = g_rl_r79_get_ev_status(g_real_g5_in_obj, 0, (int)RL_R79_RAW_ROLL_CODE, ev_buf);
                const g5_infra_input_ev_t *pev = (const g5_infra_input_ev_t *)ev_buf;
                uint32_t pq = (grc == 0 || grc == 1) ? rl_r79_pick_roll_q(pev->status, pev->ex_info) : 0u;
                if (pq != 0u) rl_r79_record_roll_q(pq);
                logf_("RL_R79_ROLL_INIT_PROBE #%u: rc=%d raw_st=0x%08x ex=0x%08x q=%u",
                      pn + 1u, grc, (uint32_t)pev->status, pev->ex_info,
                      __atomic_load_n(&g_rl_r79_last_roll_q, __ATOMIC_ACQUIRE));
            }
        }
    }

    uint32_t pscr = __atomic_exchange_n(&g_rl_r79_prev_scr, scr, __ATOMIC_ACQ_REL);
    if (scr != pscr) {
        if (scr != 0u && scr != 0xffffffffu) __atomic_store_n(&g_rl_r79_menu_ps_active, 0u, __ATOMIC_RELEASE);
        if (scr == 0xbbu || scr == 0u) {
            __atomic_store_n(&g_rl_r79_enter_bb_ms, now, __ATOMIC_RELEASE);
            __atomic_store_n(&g_rl_r79_sync_tries, 0u, __ATOMIC_RELEASE);
        }
        return;
    }
    if ((scr != 0xbbu && scr != 0u) || rl_r79_is_sleeping()) return;
    if (__atomic_load_n(&g_rl_r38_panel_open, __ATOMIC_ACQUIRE) != 0u) return;
    if (__atomic_load_n(&g_rl_r79_roll_valid, __ATOMIC_ACQUIRE) == 0u) return;
    if (now - __atomic_load_n(&g_rl_r79_enter_bb_ms, __ATOMIC_ACQUIRE) < 200ULL) return;
    if (now - __atomic_load_n(&g_rl_r79_wake_sent_ms, __ATOMIC_ACQUIRE) < 260ULL) return;

    if (*(const volatile uint32_t *)(app + RL_R79_VERT_SET_OFF) == 1u) return;
    if (*(const volatile uint32_t *)(app + RL_R79_ORI_LOCK_OFF) == 1u) return;
    uint32_t subm = *(const volatile uint32_t *)(app + RL_R79_SUBMODE_OFF);
    if (subm == 4u || subm == 5u) return;

    uint32_t q = __atomic_load_n(&g_rl_r79_last_roll_q, __ATOMIC_ACQUIRE);
    uint32_t want_ori = (q == 6u) ? 1u : ((q == 8u) ? 2u : 0u);
    uint32_t cur_ori  = *(const volatile uint32_t *)(app + RL_R79_DISP_ORI_OFF);
    if (cur_ori == want_ori) { __atomic_store_n(&g_rl_r79_sync_tries, 0u, __ATOMIC_RELEASE); return; }
    if (__atomic_load_n(&g_rl_r79_sync_target, __ATOMIC_ACQUIRE) != want_ori) {
        __atomic_store_n(&g_rl_r79_sync_target, want_ori, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rl_r79_sync_tries, 0u, __ATOMIC_RELEASE);
    }
    uint32_t tries = __atomic_load_n(&g_rl_r79_sync_tries, __ATOMIC_ACQUIRE);
    if (tries >= 4u || (now - __atomic_load_n(&g_rl_r79_last_sync_ms, __ATOMIC_ACQUIRE)) < 420ULL) return;

    __atomic_store_n(&g_rl_r79_last_sync_ms, now, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r79_sync_tries, tries + 1u, __ATOMIC_RELEASE);
    int rc = g5_inject_raw_infra_event(RL_R79_RAW_ROLL_CODE, (int32_t)q, (q == 1u) ? 6u : 1u);
    __atomic_store_n(&g_rl_ge_need_present, 2u, __ATOMIC_RELEASE);
    logf_("RL_R79_ORIENT_RESYNC #%u: cur=%u->want=%u q=%u rc=%d", tries + 1u, cur_ori, want_ori, q, rc);
}

static inline void rl_r79_install_wake_orient(uintptr_t app_base, uintptr_t ob5_base)
{
    g_rl_r79_app_base = app_base;
    g_rl_r79_ob5_base = ob5_base;
    rl_r79_ensure_syms();
    static const uint8_t sig_rs[8]  = { 0xb0u, 0xb5u, 0x82u, 0xb0u, 0x00u, 0xafu, 0x01u, 0x23u };
    static const uint8_t sig_mps[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x8au, 0xb0u, 0x04u, 0xafu };
    static const uint8_t sig_mpe[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0xa0u, 0xb0u, 0x04u, 0xafu };
    static const uint8_t sig_ge[8]  = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x8eu, 0xb0u, 0x04u, 0xafu };
    if (app_base) {
        g_rl_r79_orig_roll_st   = (rl_r79_roll_start_fn_t)install_real_tramp8(app_base, 0x02b3bd44u, sig_rs,  (void *)rl_r79_hook_start_roll_notify, "appFw:start_orientation_roll_notify");
        g_rl_r79_orig_start_mps = (rl_r79_seq_mps_fn_t)install_real_tramp8(app_base, 0x02ab4dc4u, sig_mps, (void *)rl_r79_hook_start_menu_ps, "appFw:seq_start_ps_movie_menu");
        g_rl_r79_orig_end_mps   = (rl_r79_seq_mps_fn_t)install_real_tramp8(app_base, 0x02ab49c0u, sig_mpe, (void *)rl_r79_hook_end_menu_ps,   "appFw:seq_end_ps_movie_menu");
    }
    if (ob5_base && memcmp((const void *)(ob5_base + 0x00208790u), sig_ge, 8u) == 0) {
        g_rl_r79_get_ev_status = (rl_r79_get_ev_st_fn_t)((ob5_base + 0x00208790u) | 1u);
    }
    logf_("RL_R79_WAKE_ORIENT_INIT: roll=%p mps=(%p,%p) get_ev=%p",
          (void *)g_rl_r79_orig_roll_st, (void *)g_rl_r79_orig_start_mps,
          (void *)g_rl_r79_orig_end_mps, (void *)g_rl_r79_get_ev_status);
}

static int rl_r79_on_infra_ev(void *ev_ptr) { return rl_r79_filter_infra_ev((g5_infra_input_ev_t *)ev_ptr); }
static void rl_r79_wake_fb_poll(void) { rl_r79_check_wake_fallback(); }
static void rl_r79_on_diag_ev(const void *ev_ptr) {
    const g5_infra_input_ev_t *e = (const g5_infra_input_ev_t *)ev_ptr;
    if (!e) return;
    if (e->event_code == RL_R79_RAW_ROLL_CODE) rl_r79_record_roll_q(rl_r79_pick_roll_q(e->status, e->ex_info));
    else if ((e->event_code == 0x01f1u || e->event_code == 0x00a7u) && e->status != 0 && rl_r79_is_sleeping())
        rl_r79_arm_shutter_wake(e->event_code, g5_msec_now());
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R79_WAKE_ORIENT_H */
