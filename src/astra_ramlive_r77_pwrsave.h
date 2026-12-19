#ifndef ASTRA_RAMLIVE_R77_PWRSAVE_H
#define ASTRA_RAMLIVE_R77_PWRSAVE_H

/*
 * astra_ramlive_r77_pwrsave.h —— R77 自动息屏/背光调光/点亮唤醒自愈与四代 UPM 队列隔离模块
 * 这段代码证明什么：
 *   1. 注销四代残留 UPM 队列回调并禁止在共享队列 0x00924579 四代桩内抢先 free 广播唤醒包；
 *   2. 覆盖面板 mode!=1 (含 mode=2 自动关屏) 与背光节电 (+0x02b1d558/+0x02b1d57c/+0x02b25ca0)，保障快门必亮屏且自愈 VDF。
 */
#ifdef ZVE10_RAMLIVE
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/time.h>
#ifndef ASTRA_WAKE_EVT_ID
#define ASTRA_WAKE_EVT_ID 0x5a564551u
#endif

typedef int  (*rl_r77_osal_free_msg_fn_t)(uint32_t qid, void *msg);
typedef int  (*rl_r77_osal_unreg_cb_fn_t)(uint32_t qid, uint32_t cb_id);
typedef void (*rl_r77_g5_pwrsave_cb_fn_t)(uint32_t *msg, void *arg);
typedef void (*rl_r77_g5_upm_reload_fn_t)(const uint32_t *in_arg, uint32_t *out_err);
typedef void (*rl_r77_g5_panel_ps_fn_t)(const uint8_t *p_ps, int *out_err);
typedef void (*rl_r77_g5_panel_out_fn_t)(const uint32_t *p_mode, int *out_err);
typedef void (*rl_r77_g5_disp_ps_fn_t)(uint32_t *a0, uint32_t *a1);
typedef void (*rl_r77_g5_vdf_010d_fn_t)(const uint32_t *req, uint32_t *out_err);

static uintptr_t                 g_rl_r77_app_base = 0u, g_rl_r77_ob5_base = 0u;
static rl_r77_osal_free_msg_fn_t g_rl_r77_osal_free_msg  = NULL;
static rl_r77_osal_unreg_cb_fn_t g_rl_r77_osal_unreg_cb  = NULL;
static rl_r77_g5_pwrsave_cb_fn_t g_rl_r77_orig_pwrsave   = NULL;
static rl_r77_g5_upm_reload_fn_t g_rl_r77_orig_reload    = NULL;
static rl_r77_g5_panel_ps_fn_t   g_rl_r77_orig_panel_ps  = NULL;
static rl_r77_g5_panel_out_fn_t  g_rl_r77_orig_panel_out = NULL;
static rl_r77_g5_disp_ps_fn_t    g_rl_r77_orig_disp_dim  = NULL, g_rl_r77_orig_disp_on = NULL;
static rl_r77_g5_vdf_010d_fn_t   g_rl_r77_orig_vdf_010d  = NULL;
static void *volatile            g_rl_r77_last_stdosd    = NULL;
static volatile uint64_t         g_rl_r77_last_upd_ms = 0ULL, g_rl_r77_busy_since_ms = 0ULL;
static volatile uint32_t         g_rl_r77_panel_sleeping = 0u, g_rl_r77_panel_dimmed = 0u;
static volatile uint32_t         g_rl_r77_port_heal_cnt  = 0u, g_rl_r77_cond_heal_cnt = 0u, g_rl_r77_g4_drop_cnt = 0u;

static void rl_r77_ensure_osal_syms(void) {
    if (!g_rl_r77_osal_free_msg) g_rl_r77_osal_free_msg = (rl_r77_osal_free_msg_fn_t)dlsym(RTLD_DEFAULT, "osal_free_msg");
    if (!g_rl_r77_osal_unreg_cb) g_rl_r77_osal_unreg_cb = (rl_r77_osal_unreg_cb_fn_t)dlsym(RTLD_DEFAULT, "osal_unreg_msg_queue_cb");
}

static void rl_r77_g4_drop_and_unreg(uint32_t qid, void *msg, void *arg, uint32_t cb_off) {
    rl_r77_ensure_osal_syms();
    if (msg && qid != 0x00924579u && g_rl_r77_osal_free_msg) (void)g_rl_r77_osal_free_msg(qid, msg);
    uintptr_t p = (uintptr_t)arg;
    if (cb_off != 0u && g_rl_r77_osal_unreg_cb && p > 0x10000u && p < 0xc0000000u && (p & 3u) == 0u) {
        uint32_t id = __atomic_exchange_n((uint32_t *)(p + cb_off), 0u, __ATOMIC_ACQ_REL);
        if (id != 0u) (void)g_rl_r77_osal_unreg_cb(qid, id);
    }
    uint32_t n = __sync_add_and_fetch(&g_rl_r77_g4_drop_cnt, 1u);
    if (n <= 12u) logf_("RL_R77_G4_UPM_DROP #%u: qid=0x%08x msg=%p arg=%p", n, qid, msg, arg);
}

static void rl_r77_g4_disp_stub_924579(void *msg, void *arg) { rl_r77_g4_drop_and_unreg(0x00924579u, msg, arg, 0u); }
static void rl_r77_g4_cam_stub_924579(void *msg, void *arg)  { rl_r77_g4_drop_and_unreg(0x00924579u, msg, arg, 0x200u); }
static void rl_r77_g4_cam_stub_924126(void *msg, void *arg)  { rl_r77_g4_drop_and_unreg(0x00924126u, msg, arg, 0x1fcu); }

static void rl_r77_handoff_quiesce_g4_upm(uintptr_t g4base)
{
    if (!g4base) return;
    rl_r77_ensure_osal_syms();
    static const uint8_t sig_disp5[8] = { 0x21u, 0x4bu, 0x90u, 0xb5u, 0x83u, 0xb0u, 0x21u, 0x4au };
    static const uint8_t sig_disp6[8] = { 0x2fu, 0x4bu, 0xf0u, 0xb5u, 0x85u, 0xb0u, 0x2fu, 0x4au };
    static const uint8_t sig_upm_u[8] = { 0x80u, 0xb5u, 0x01u, 0x46u, 0x00u, 0xafu, 0x02u, 0x48u };
    static const uint8_t sig_dcb[8]   = { 0x2du, 0xe9u, 0xf0u, 0x43u, 0x8du, 0xb0u, 0x02u, 0xafu };
    static const uint8_t sig_ccb1[8]  = { 0xb0u, 0xb5u, 0x04u, 0x46u, 0x00u, 0xafu, 0x59u, 0xb1u };
    static const uint8_t sig_ccb2[8]  = { 0xb0u, 0xb5u, 0x04u, 0x46u, 0x00u, 0xafu, 0x29u, 0xb9u };
    static const uint32_t disp_offs[5]= { 0x00e2a0dcu, 0x00e283d0u, 0x00e2846cu, 0x00e28508u, 0x00e285a4u };
    static const struct { uint32_t fn_off; uint32_t lit_off; } upm_slots[4] = {
        { 0x00400780u, 0x00400848u }, { 0x00400794u, 0x00400868u },
        { 0x004007a8u, 0x00400888u }, { 0x004007bcu, 0x004007e8u },
    };

    int disp_ok = 0, upm_ok = 0, stub_ok = 0;
    for (unsigned i = 0u; i < 5u; i++) {
        uintptr_t va = g4base + disp_offs[i];
        if (memcmp((const void *)va, sig_disp5, 8u) == 0) { ((int (*)(void))(va | 1u))(); disp_ok++; }
    }
    if (memcmp((const void *)(g4base + 0x00e28640u), sig_disp6, 8u) == 0) {
        ((int (*)(void))((g4base + 0x00e28640u) | 1u))();
        disp_ok++;
    }
    for (unsigned i = 0u; i < 4u; i++) {
        uintptr_t fva = g4base + upm_slots[i].fn_off;
        uintptr_t p_slot = *(const uintptr_t *)(g4base + upm_slots[i].lit_off);
        if (memcmp((const void *)fva, sig_upm_u, 8u) == 0 &&
            p_slot >= g4base + 0x01300000u && p_slot < g4base + 0x01600000u && (p_slot & 3u) == 0u) {
            uint32_t cid = __atomic_exchange_n((uint32_t *)p_slot, 0u, __ATOMIC_ACQ_REL);
            if (cid != 0u) { ((int (*)(uint32_t))(fva | 1u))(cid); upm_ok++; }
        }
    }
    if (memcmp((const void *)(g4base + 0x00e271bcu), sig_dcb, 8u) == 0)  { patch_thumb_jump((void *)(g4base + 0x00e271bcu), (void *)rl_r77_g4_disp_stub_924579, "libObj:ObjDisplay_PowerSave_cb"); stub_ok++; }
    if (memcmp((const void *)(g4base + 0x00af6370u), sig_ccb1, 8u) == 0) { patch_thumb_jump((void *)(g4base + 0x00af6370u), (void *)rl_r77_g4_cam_stub_924126,  "libObj:ObjCamera_UPM_924126_cb"); stub_ok++; }
    if (memcmp((const void *)(g4base + 0x00af6704u), sig_ccb2, 8u) == 0) { patch_thumb_jump((void *)(g4base + 0x00af6704u), (void *)rl_r77_g4_cam_stub_924579,  "libObj:ObjCamera_UPM_924579_cb"); stub_ok++; }
    logf_("RL_R77_G4_UPM_QUIESCE: disp_unreg=%d/6 infra_unreg=%d/4 cb_stubs=%d/3", disp_ok, upm_ok, stub_ok);
}

static inline void rl_r77_on_stdosd_upd(void *stdosd) {
    if (stdosd) __atomic_store_n(&g_rl_r77_last_stdosd, stdosd, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r77_last_upd_ms, g5_msec_now(), __ATOMIC_RELEASE);
}

static int rl_r77_heal_vdf_port(const char *why) {
    uintptr_t ob5 = g_rl_r77_ob5_base;
    if (!ob5) return 0;
    static const uint8_t sig_gp[8]  = { 0xf8u, 0xb5u, 0x00u, 0xafu, 0x10u, 0x4cu, 0x11u, 0x4bu };
    static const uint8_t sig_lk[8]  = { 0x80u, 0xb5u, 0x08u, 0x30u, 0x00u, 0xafu, 0xbdu, 0xe8u };
    static const uint8_t sig_ud[8]  = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x00u, 0xafu, 0x04u, 0x46u };
    static const uint8_t sig_cas[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x82u, 0xb0u, 0x04u, 0x46u };
    if (memcmp((const void *)(ob5 + 0x0011f6e0u), sig_gp, 8u) != 0) return 0;
    void *port = ((void *(*)(void))((ob5 + 0x0011f6e0u) | 1u))();
    if (!port) return 0;
    uint32_t st_pre = *(const volatile uint32_t *)((uintptr_t)port + 0x58u);
    if (st_pre == 0u) return 0;
    void *stdosd = __atomic_load_n(&g_rl_r77_last_stdosd, __ATOMIC_ACQUIRE);
    if (stdosd && memcmp((const void *)(ob5 + 0x00122786u), sig_lk, 8u) == 0 && memcmp((const void *)(ob5 + 0x00122964u), sig_ud, 8u) == 0) {
        ((void (*)(void *))((ob5 + 0x00122786u) | 1u))(stdosd);
        ((void (*)(void *))((ob5 + 0x00122964u) | 1u))(stdosd);
    }
    uint32_t st_mid = *(const volatile uint32_t *)((uintptr_t)port + 0x58u);
    if (st_mid != 0u && memcmp((const void *)(ob5 + 0x00125a30u), sig_cas, 8u) == 0)
        ((void (*)(void *, uint32_t, uint32_t))((ob5 + 0x00125a30u) | 1u))(port, st_mid, 0u);
    uint32_t st_post = *(const volatile uint32_t *)((uintptr_t)port + 0x58u);
    __atomic_store_n(&g_rl_vdf_force_once, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_ge_need_present, 3u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_vdf_pcm_burst, 2u, __ATOMIC_RELEASE);
    uint32_t n = __sync_add_and_fetch(&g_rl_r77_port_heal_cnt, 1u);
    if (n <= 32u || (n % 50u) == 0u)
        logf_("RL_R77_VDF_PORT_HEAL #%u [%s]: port=%p stdosd=%p state=%u->%u", n, why ? why : "?", port, stdosd, st_pre, st_post);
    return 1;
}

static int rl_r77_filter_grm_chk(int orig_rc) {
    if (orig_rc == 0) { __atomic_store_n(&g_rl_r77_busy_since_ms, 0ULL, __ATOMIC_RELAXED); return 0; }
    uint64_t now = g5_msec_now(), since = __atomic_load_n(&g_rl_r77_busy_since_ms, __ATOMIC_RELAXED);
    uint64_t last_u = __atomic_load_n(&g_rl_r77_last_upd_ms, __ATOMIC_RELAXED);
    if (since == 0ULL || (last_u > since && last_u <= now)) {
        __atomic_store_n(&g_rl_r77_busy_since_ms, (last_u > 0ULL && last_u <= now) ? last_u : now, __ATOMIC_RELAXED);
        return orig_rc;
    }
    if (now > since && (now - since) >= 180ULL) {
        __atomic_store_n(&g_rl_r77_busy_since_ms, 0ULL, __ATOMIC_RELAXED);
        if (rl_r77_heal_vdf_port("grm_chk_180ms")) return 0;
    }
    return orig_rc;
}

static int rl_r77_hook_ob5_cond_wait(void *sync) {
    if (!sync) return 0;
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    struct timeval tv; gettimeofday(&tv, NULL); struct timespec ts;
    uint64_t nsec = (uint64_t)tv.tv_usec * 1000ULL + 120000000ULL;
    ts.tv_sec = tv.tv_sec + (time_t)(nsec / 1000000000ULL); ts.tv_nsec = (long)(nsec % 1000000000ULL);
    int rc = pthread_cond_timedwait((pthread_cond_t *)((uintptr_t)sync + 0x20u), (pthread_mutex_t *)((uintptr_t)sync + 0x04u), &ts);
    if (rc == ETIMEDOUT) {
        uintptr_t ob5 = g_rl_r77_ob5_base, loff = (ob5 && lr >= ob5 && lr < ob5 + 0x500000u) ? (lr - ob5) : lr;
        const char *slot = "other";
        if (loff >= 0x0012283cu && loff <= 0x0012284cu)      { *(volatile uint32_t *)((uintptr_t)sync - 8u + 0x68u) = 1u; slot = "stdosd_mute"; }
        else if (loff >= 0x0012551au && loff <= 0x00125528u) { *(volatile uint32_t *)((uintptr_t)sync - 8u + 0x58u) = 0u; slot = "vdf_port_wait"; }
        else if (loff >= 0x00127084u && loff <= 0x001270acu) { *(volatile uint8_t *)((uintptr_t)sync - 8u + 0x5cu) = 1u;  slot = "vdf_aux_5c"; }
        uint32_t n = __sync_add_and_fetch(&g_rl_r77_cond_heal_cnt, 1u);
        if (n <= 24u) logf_("RL_R77_VDF_COND_HEAL #%u: slot=%s lr=+0x%lx sync=%p", n, slot, (unsigned long)loff, sync);
    }
    return 0;
}

static void rl_r77_kick_wake_refresh(const char *why) {
    __atomic_store_n(&g_rl_r77_busy_since_ms, 0ULL, __ATOMIC_RELAXED);
    (void)rl_r77_heal_vdf_port(why);
    __atomic_store_n(&g_rl_vdf_force_once, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_ge_need_present, 3u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_vdf_pcm_burst, 3u, __ATOMIC_RELEASE);
    g5_rearm_tp_hw(why); (void)g5_send_internal_event(ASTRA_WAKE_EVT_ID);
}

static void rl_r77_on_usb_jack_wake(const char *why)
{
    uint32_t was_slp = __atomic_exchange_n(&g_rl_r77_panel_sleeping, 0u, __ATOMIC_ACQ_REL);
    uint32_t was_dim = __atomic_exchange_n(&g_rl_r77_panel_dimmed, 0u, __ATOMIC_ACQ_REL);
    if (was_slp != 0u || was_dim != 0u) {
        uint8_t ps0 = 0u; uint32_t md1 = 1u, d0 = 0u, d1 = 0u, e2 = 0u, r_on[4] = { 1u, 0u, 0u, 0u };
        int e0 = 0, e1 = 0;
        if (was_dim != 0u && g_rl_r77_orig_disp_on) g_rl_r77_orig_disp_on(&d0, &d1);
        if (was_dim != 0u && g_rl_r77_orig_vdf_010d) g_rl_r77_orig_vdf_010d(r_on, &e2);
        if (g_rl_r77_orig_panel_ps) g_rl_r77_orig_panel_ps(&ps0, &e0);
        if (g_rl_r77_orig_panel_out) g_rl_r77_orig_panel_out(&md1, &e1);
        logf_("RL_R77_USB_WAKE [%s]: slp=%u dim=%u (ps_e=%d out_e=%d e010d=0x%x)", why ? why : "?", was_slp, was_dim, e0, e1, e2);
    }
    rl_r77_kick_wake_refresh(why ? why : "usb_wake");
}

static void rl_r77_hook_g5_cb_pwrsave(uint32_t *msg, void *arg)
{
    uint32_t m0 = msg ? msg[0] : 0u, m1 = msg ? msg[1] : 0u;
    uint32_t m2 = msg ? msg[2] : 0u, m3 = msg ? msg[3] : 0u, m4 = msg ? msg[4] : 0u;
    if (msg && m0 == 2u && (g_g4usb_jack_state[1] != 0 || g4usb_query_g4_jack_status(1u) != 0)) {
        logf_("RL_R77_UPM_PWRSAVE_SKIP_USB: m=[%u,%u,%u,%u,%u] (USB 连接期间保持屏幕常亮)", m0, m1, m2, m3, m4);
        return;
    }
    int clamped = 0;
    if (msg && m0 == 2u) {
        uint32_t lv = (m1 >= 1u && m1 <= 3u) ? msg[1u + m1] : 0u;
        if (m1 == 4u || lv == 0u || lv >= 4u) { msg[1] = 1u; msg[2] = 1u; clamped = 1; }
    }
    logf_("RL_R77_UPM_PWRSAVE: m=[%u,%u,%u,%u,%u] clamped_disp_only=%d", m0, m1, m2, m3, m4, clamped);
    if (g_rl_r77_orig_pwrsave) g_rl_r77_orig_pwrsave(msg, arg);
    if (m0 == 1u) rl_r77_kick_wake_refresh("upm_wake");
}

static void rl_r77_hook_g5_upm_reload(const uint32_t *in_arg, uint32_t *out_err)
{
    if (g_rl_r77_orig_reload) g_rl_r77_orig_reload(in_arg, out_err);
    if (out_err && *out_err != 0u) {
        uint32_t raw_err = *out_err; *out_err = 0u;
        static volatile uint32_t s_rl_cnt = 0u;
        uint32_t n = __sync_add_and_fetch(&s_rl_cnt, 1u);
        if (n <= 16u) logf_("RL_R77_UPM_RELOAD_COMPAT #%u: factor=%u mode=%u err=0x%x->0",
                           n, in_arg ? in_arg[0] : 0u, in_arg ? in_arg[1] : 0u, raw_err);
    }
}

static void rl_r77_hook_g5_disp_dim(uint32_t *a0, uint32_t *a1) {
    __atomic_store_n(&g_rl_r77_panel_dimmed, 1u, __ATOMIC_RELEASE); rl_r22_arm_ee_rebuild();
    if (g_rl_r77_orig_disp_dim) g_rl_r77_orig_disp_dim(a0, a1);
    logf_("RL_R77_DISP_DIM: active=1");
}
static void rl_r77_hook_g5_disp_on(uint32_t *a0, uint32_t *a1) {
    __atomic_store_n(&g_rl_r77_panel_dimmed, 0u, __ATOMIC_RELEASE);
    if (g_rl_r77_orig_disp_on) g_rl_r77_orig_disp_on(a0, a1);
    logf_("RL_R77_DISP_DIM: active=0"); rl_r77_kick_wake_refresh("disp_ps_on");
}
static void rl_r77_hook_g5_vdf_010d(const uint32_t *req, uint32_t *out_err) {
    uint32_t on = req ? req[0] : 1u;
    __atomic_store_n(&g_rl_r77_panel_dimmed, (on == 0u) ? 1u : 0u, __ATOMIC_RELEASE);
    if (on == 0u) rl_r22_arm_ee_rebuild();
    if (g_rl_r77_orig_vdf_010d) g_rl_r77_orig_vdf_010d(req, out_err);
    logf_("RL_R77_VDF_010D: on=%u err=0x%x", on, out_err ? *out_err : 0u);
    if (on != 0u) rl_r77_kick_wake_refresh("vdf_010d_on");
}
static void rl_r77_hook_g5_panel_ps(const uint8_t *p_ps, int *out_err) {
    uint32_t ps = p_ps ? (uint32_t)(*p_ps) : 0u;
    if (ps != 0u) { __atomic_store_n(&g_rl_r77_panel_sleeping, 1u, __ATOMIC_RELEASE); rl_r22_arm_ee_rebuild(); }
    if (g_rl_r77_orig_panel_ps) g_rl_r77_orig_panel_ps(p_ps, out_err);
    logf_("RL_R77_PANEL_PS: ps=%u err=%d", ps, out_err ? *out_err : 0);
    if (ps == 0u) { __atomic_store_n(&g_rl_r77_panel_sleeping, 0u, __ATOMIC_RELEASE); rl_r77_kick_wake_refresh("panel_ps_wake"); }
}
static void rl_r77_hook_g5_panel_out(const uint32_t *p_mode, int *out_err) {
    uint32_t mode = p_mode ? *p_mode : 1u;
    if (mode != 1u) { __atomic_store_n(&g_rl_r77_panel_sleeping, 1u, __ATOMIC_RELEASE); rl_r22_arm_ee_rebuild(); }
    if (g_rl_r77_orig_panel_out) g_rl_r77_orig_panel_out(p_mode, out_err);
    logf_("RL_R77_PANEL_OUT: mode=%u err=%d", mode, out_err ? *out_err : 0);
    if (mode == 1u) {
        __atomic_store_n(&g_rl_r77_panel_sleeping, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rl_r77_panel_dimmed, 0u, __ATOMIC_RELEASE);
        rl_r77_kick_wake_refresh("panel_out_on");
    }
}
static inline void rl_r77_install_pwrsave(uintptr_t app_base, uintptr_t ob5_base) {
    g_rl_r77_app_base = app_base; g_rl_r77_ob5_base = ob5_base; rl_r77_ensure_osal_syms();
    static const unsigned char sig_cv8[8]  = { 0x01u, 0x46u, 0x00u, 0xf1u, 0x20u, 0x00u, 0x80u, 0xb5u };
    static const unsigned char sig_ps8[8]  = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0x83u, 0xb0u, 0x04u, 0x46u };
    static const unsigned char sig_rl8[8]  = { 0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u };
    static const unsigned char sig_po8[8]  = { 0xb0u, 0xb5u, 0x86u, 0xb0u, 0x05u, 0x46u, 0x00u, 0xafu };
    static const unsigned char sig_10d[8]  = { 0xb0u, 0xb5u, 0x88u, 0xb0u, 0x05u, 0x46u, 0x02u, 0xafu };
    int ok_cv = 0;
    if (ob5_base && memcmp((const void *)(ob5_base + 0x0011fff0u), sig_cv8, 8u) == 0) {
        patch_thumb_jump((void *)(ob5_base + 0x0011fff0u), (void *)rl_r77_hook_ob5_cond_wait, "libOb5:CondVar::wait_timed");
        ok_cv = 1;
    }
    if (app_base) {
        g_rl_r77_orig_pwrsave   = (rl_r77_g5_pwrsave_cb_fn_t)install_real_tramp8(app_base, 0x02bbc9d8u, sig_ps8, (void *)rl_r77_hook_g5_cb_pwrsave, "appFw:callback_power_save");
        g_rl_r77_orig_reload    = (rl_r77_g5_upm_reload_fn_t)install_real_tramp8(app_base, 0x02b1e450u, sig_rl8, (void *)rl_r77_hook_g5_upm_reload, "appFw:upm_power_save_reload");
        g_rl_r77_orig_panel_ps  = (rl_r77_g5_panel_ps_fn_t)install_real_tramp8(app_base, 0x02b2cbf0u, sig_po8, (void *)rl_r77_hook_g5_panel_ps, "appFw:vdf_set_panel_out_ps");
        g_rl_r77_orig_panel_out = (rl_r77_g5_panel_out_fn_t)install_real_tramp8(app_base, 0x02b2cc60u, sig_po8, (void *)rl_r77_hook_g5_panel_out, "appFw:vdf_set_panel_out");
        g_rl_r77_orig_disp_dim  = (rl_r77_g5_disp_ps_fn_t)install_real_tramp8(app_base, 0x02b1d558u, sig_rl8, (void *)rl_r77_hook_g5_disp_dim, "appFw:disp_ps_dim");
        g_rl_r77_orig_disp_on   = (rl_r77_g5_disp_ps_fn_t)install_real_tramp8(app_base, 0x02b1d57cu, sig_rl8, (void *)rl_r77_hook_g5_disp_on,  "appFw:disp_ps_on");
        g_rl_r77_orig_vdf_010d  = (rl_r77_g5_vdf_010d_fn_t)install_real_tramp8(app_base, 0x02b25ca0u, sig_10d, (void *)rl_r77_hook_g5_vdf_010d, "appFw:vdf_disp_ps_010d");
    }
    g_g4usb_wake_panel_cb = rl_r77_on_usb_jack_wake;
    logf_("RL_R77_PWRSAVE_INIT: ob5_cv=%d cb_ps=%p reload=%p panel_ps=%p panel_out=%p dim=%p v10d=%p",
          ok_cv, (void *)g_rl_r77_orig_pwrsave, (void *)g_rl_r77_orig_reload,
          (void *)g_rl_r77_orig_panel_ps, (void *)g_rl_r77_orig_panel_out,
          (void *)g_rl_r77_orig_disp_dim, (void *)g_rl_r77_orig_vdf_010d);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R77_PWRSAVE_H */
