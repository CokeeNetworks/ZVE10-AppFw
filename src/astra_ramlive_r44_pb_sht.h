#ifndef ASTRA_RAMLIVE_R44_PB_SHT_H
#define ASTRA_RAMLIVE_R44_PB_SHT_H
/*
 * astra_ramlive_r44_pb_sht.h —— R55 零死锁回放适配 (SDF mid=3 旋转镜像偏移重映射 + MPR空回执防崩) + 机械/电子快门联动
 *
 * 这段代码证明什么：
 *   1. 反汇编 Gen5 appFw+0x02b29948 与 Gen4 libObj+0x45173c 证实：回放缩放 sdf_resize_rotate(mid=3,len=0x44)
 *      四代与五代字段逐字节同构：pkt[0x24]=clipMode, pkt[0x25]=resizeAreaSelect, pkt[0x30]=rotateDegree(0..3),
 *      pkt[0x31]=outputBgMode, pkt[0x32..0x34]=(colorY,colorU,colorV)=(0x00,0x80,0x80) 纯黑边；保留原生旋转与 YUV 黑边
 *      并修补 clipMode==0&&resizeAreaSelect==0->1，即可根除回放边缘荧光亮绿 (YUV 0,0,0)、旋转压扁与 0x830c err=0x5；
 *   2. 真机 RL000009f3 与 RL000000da 实测证实：+0x1f341b0 ptr[0] 在进菜单或模式切换期间会出现 0x0 与 0x4
 *      非静音瞬态值（def=0x1=“关”，仅 0x2=“开”代表用户显式开启电子静音快门）；严格判定
 *      def_v==1 && cur_v==2，彻底根除 s2d2=0x4 偶发误切电子快门。
 */
#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>
#include <sys/syscall.h>

typedef uint32_t *(*rl_r44_get_u32p_fn_t)(void);
typedef void      (*rl_r44_send_disp9_fn_t)(uint8_t *pkt9);
typedef int       (*rl_r44_sdf_uni_fn_t)(const void *buf, uint32_t len, uint32_t ctx, uint32_t qid, uint32_t flag);
typedef int       (*rl_r45_vdf_recv_fn_t)(void *out_buf, uint32_t len, uint32_t qid);
typedef int       (*rl_r45_dfi_recv_fn_t)(void *self, uint32_t qid, void *msg, uint32_t tmo);
typedef void      (*rl_r44_set_beep_cfg_fn_t)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                              uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const char *);

static uintptr_t                 g_rl_r44_app_base         = 0u;
static volatile uint32_t         g_rl_r23_silent_mode      = 0u, g_rl_r23_drive_mode = 0xffu;
static volatile uint32_t        *g_rl_r44_silent_ptr       = NULL;
static rl_r44_send_disp9_fn_t    g_rl_r44_send_disp9       = NULL;
static rl_r44_set_beep_cfg_fn_t  g_rl_r44_set_beep_cfg     = NULL;
static rl_r45_vdf_recv_fn_t      g_rl_r45_orig_vdf_recv    = NULL, g_rl_r52_orig_vdf_recv_ex = NULL;
static rl_r45_dfi_recv_fn_t      g_rl_r45_orig_dfi_recv    = NULL, g_rl_r50_orig_dfi_recv_ex = NULL;
static volatile long             g_rl_r45_sdf_recv_tid     = 0;
static uint32_t                  g_rl_r52_dummy_mpr_evt[1024];
static volatile uint32_t g_rl_r45_disp_seq = 0u, g_rl_r44_slots_inited = 0u, g_rl_r52_mpr_fb_cnt = 0u;
static volatile uint32_t g_rl_r47_app_e3 = 0u, g_rl_r47_app_05 = 0u, g_rl_r44_last_elec = 0xffffffffu;
static volatile uint32_t g_rl_r44_want_sht_sync = 0u, g_rl_r44_sdf_fix_cnt = 0u, g_rl_r55_bkw_cnt = 0u;
static volatile uint32_t g_rl_r45_sdf_rcv_cnt = 0u, g_rl_r45_sdf_tx_cnt = 0u, g_rl_r44_sht_hw_cnt = 0u;

static inline void rl_r44_ensure_beep_slots_cfg(void)
{
    if (__atomic_load_n(&g_rl_r44_slots_inited, __ATOMIC_ACQUIRE) != 0u || !g_rl_r44_set_beep_cfg) return;
    if (!__sync_bool_compare_and_swap(&g_rl_r44_slots_inited, 0u, 1u)) return;
    static const struct { uint8_t slot, ch, adf, dmm; uint16_t p8, p12; const char *path; } k_slots[12] = {
        {  0u, 6u,  1u, 1u, 0u,     0u,     "/usr/share/avsystemsound/Shutter_Ka.bin" },
        {  1u, 6u,  2u, 1u, 0u,     0u,     "/usr/share/avsystemsound/Shutter_Sha.bin" },
        {  2u, 6u,  3u, 1u, 0u,     0u,     "/usr/share/avsystemsound/10FPS_Kasha.bin" },
        {  3u, 6u,  8u, 1u, 0x720u, 0x4e0u, "/usr/share/avsystemsound/20fps_KaSha.bin" },
        {  4u, 6u,  7u, 1u, 0u,     0u,     "/usr/share/avsystemsound/Shutter_BOF_KaSha.bin" },
        {  5u, 3u,  4u, 1u, 0u,     0u,     "/usr/share/avsystemsound/FocusLock.bin" },
        {  6u, 6u,  5u, 0u, 0u,     0u,     "/usr/share/avsystemsound/Rec_Start.bin" },
        {  7u, 6u,  6u, 0u, 0u,     0u,     "/usr/share/avsystemsound/Rec_Stop.bin" },
        {  8u, 4u, 10u, 0u, 0u,     0u,     "/usr/share/avsystemsound/SelfTimer.bin" },
        {  9u, 4u, 11u, 0u, 0u,     0u,     "/usr/share/avsystemsound/SelfTimer_2sec.bin" },
        { 10u, 6u, 12u, 0u, 0u,     0u,     "/usr/share/avsystemsound/Dsc_Startup.bin" },
        { 11u, 6u, 13u, 0u, 0u,     0u,     "/usr/share/avsystemsound/Dsc_Shutdown.bin" },
    };
    for (unsigned i = 0u; i < 12u; ++i)
        g_rl_r44_set_beep_cfg(NULL, k_slots[i].slot, k_slots[i].ch, k_slots[i].adf,
                              k_slots[i].dmm, 1u, k_slots[i].p8, k_slots[i].p12, 0u, 0u, 0u, k_slots[i].path);
    logf_("RL_R44_BEEP_CFG_OK: 12 slots initialized via +0x288aef8");
}

static inline uint32_t rl_r44_is_elec_shutter_active(void)
{
    if (!g_rl_r44_silent_ptr) return 0u;
    uint32_t cur_v = __atomic_load_n(g_rl_r44_silent_ptr, __ATOMIC_ACQUIRE);
    uint32_t def_v = __atomic_load_n(g_rl_r44_silent_ptr + 2, __ATOMIC_ACQUIRE);
    return (def_v == 1u && cur_v == 2u) ? 1u : 0u;
}

static inline void rl_r44_on_backup_setting_write(uintptr_t id, uintptr_t ptr)
{
    uint32_t n = __sync_add_and_fetch(&g_rl_r55_bkw_cnt, 1u);
    if (n <= 48u && ptr >= 0x10000u && ptr < 0xc0000000u) {
        uint32_t v = ((ptr & 3u) == 0u) ? *(const volatile uint32_t *)ptr : (uint32_t)*(const volatile uint8_t *)ptr;
        logf_("RL_R55_BKW #%u: id=0x%lx ptr=0x%lx val=0x%x", n, (unsigned long)id, (unsigned long)ptr, v);
    }
}

static inline void rl_r44_send_one_disp9(uint16_t cmd, uint8_t val)
{
    if (!g_rl_r44_send_disp9) return;
    uint32_t seq = 0x80007000u | (__sync_add_and_fetch(&g_rl_r45_disp_seq, 1u) & 0x0fffu);
    uint8_t pkt[12] = { 5u, 0u, (uint8_t)(cmd & 0xffu), (uint8_t)(cmd >> 8),
        (uint8_t)(seq & 0xffu), (uint8_t)((seq >> 8) & 0xffu), (uint8_t)((seq >> 16) & 0xffu), (uint8_t)((seq >> 24) & 0xffu), val, 0u, 0u, 0u };
    g_rl_r44_send_disp9(pkt);
}

static inline void rl_r44_apply_shutter_hw_now(uint32_t elec, const char *why)
{
    __atomic_store_n(&g_rl_r23_silent_mode, elec ? 1u : 0u, __ATOMIC_RELEASE);
    if (!g_rl_r44_send_disp9) return;
    if (elec != 0u) { rl_r44_send_one_disp9(0x4099u, 0u); rl_r44_send_one_disp9(0x4105u, 2u); rl_r44_send_one_disp9(0x40e3u, 1u); }
    else            { rl_r44_send_one_disp9(0x40e3u, 0u); rl_r44_send_one_disp9(0x4105u, 0u); rl_r44_send_one_disp9(0x4099u, 1u); }
    uint32_t n = __sync_add_and_fetch(&g_rl_r44_sht_hw_cnt, 1u);
    uint32_t cur_v = g_rl_r44_silent_ptr ? __atomic_load_n(g_rl_r44_silent_ptr, __ATOMIC_ACQUIRE) : 0u;
    uint32_t def_v = g_rl_r44_silent_ptr ? __atomic_load_n(g_rl_r44_silent_ptr + 2, __ATOMIC_ACQUIRE) : 0u;
    if (n <= 48u) logf_("RL_R44_SHT_HW #%u [%s]: elec=%u s2d2=(0x%x,def=0x%x) app=(e3=%u,05=%u) seq=0x%x",
                        n, why ? why : "?", elec, cur_v, def_v,
                        (unsigned)g_rl_r47_app_e3, (unsigned)g_rl_r47_app_05, (unsigned)g_rl_r45_disp_seq);
}

static int rl_r45_wrap_dfi_recv(void *self, uint32_t qid, void *msg, uint32_t tmo)
{
    if (tmo == 0xffffffffu && __atomic_load_n(&g_rl_r45_sdf_recv_tid, __ATOMIC_ACQUIRE) == (long)syscall(224))
        tmo = 350u;
    return g_rl_r45_orig_dfi_recv ? g_rl_r45_orig_dfi_recv(self, qid, msg, tmo) : -1;
}

static int rl_r50_wrap_dfi_recv_ex(void *self, uint32_t qid, void *msg, uint32_t tmo)
{
    if (tmo == 0xffffffffu && __atomic_load_n(&g_rl_r45_sdf_recv_tid, __ATOMIC_ACQUIRE) == (long)syscall(224))
        tmo = 350u;
    return g_rl_r50_orig_dfi_recv_ex ? g_rl_r50_orig_dfi_recv_ex(self, qid, msg, tmo) : -1;
}

static void *rl_r52_mpr_iter_deref(void **it)
{
    uint8_t *pair = (uint8_t *)(*it) + 16u;
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    if (g_rl_r44_app_base && (lr - g_rl_r44_app_base) == 0x02b883c6u && *(void **)(pair + 4u) == NULL) {
        g_rl_r52_dummy_mpr_evt[1] = 2u; /* +0x04: mpr_err = 2，其余枚举域为 0 防断言 */
        *(void **)(pair + 4u) = (void *)g_rl_r52_dummy_mpr_evt;
        uint32_t n = __sync_add_and_fetch(&g_rl_r52_mpr_fb_cnt, 1u);
        if (n <= 32u) {
            logf_("RL_R52_MPR_EVT_FALLBACK #%u: tid=%ld evtid=0x%x -> err=2",
                  n, (long)syscall(224), *(const uint32_t *)pair);
        }
    }
    return pair;
}

static inline int rl_r52_run_sdf_vdf_recv(rl_r45_vdf_recv_fn_t orig_fn, uintptr_t off,
                                          void *out_buf, uint32_t len, uint32_t qid)
{
    long tid = (long)syscall(224);
    uint64_t t0 = g5_msec_now();
    __atomic_store_n(&g_rl_r45_sdf_recv_tid, tid, __ATOMIC_RELEASE);
    int rc = orig_fn ? orig_fn(out_buf, len, qid) : 1;
    __atomic_store_n(&g_rl_r45_sdf_recv_tid, 0, __ATOMIC_RELEASE);
    uint32_t dt = (uint32_t)(g5_msec_now() - t0);
    uint32_t w0 = 0u, w4 = 0u, w8 = 0u;
    if (out_buf && len >= 12u) {
        const uint32_t *u = (const uint32_t *)out_buf;
        w0 = u[0]; w4 = u[1]; w8 = u[2];
    }
    uint32_t n = __sync_add_and_fetch(&g_rl_r45_sdf_rcv_cnt, 1u);
    if (n <= 48u || rc != 0 || w8 != 0u || dt >= 500u) {
        logf_("RL_R45_SDF_RCV #%u: lr=+0x%x qid=0x%x len=%u rc=%d dt=%ums hdr=(0x%08x,0x%08x) err=0x%x",
              n, (unsigned)off, qid, len, rc, dt, w0, w4, w8);
    }
    return rc;
}

static int rl_r45_hook_vdf_recv(void *out_buf, uint32_t len, uint32_t qid)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uintptr_t off = (g_rl_r44_app_base && lr >= g_rl_r44_app_base) ? (lr - g_rl_r44_app_base) : 0u;
    int is_sdf = (off == 0x02b28f12u || off == 0x02b28f24u || off == 0x02b292e6u || off == 0x02b292fau ||
                  off == 0x02b29abcu || off == 0x02b29ad0u || off == 0x02b2a30au || off == 0x02b2a31eu ||
                  off == 0x02b2a7b2u || off == 0x02b2a7c6u);
    if (!is_sdf) return g_rl_r45_orig_vdf_recv ? g_rl_r45_orig_vdf_recv(out_buf, len, qid) : 1;
    return rl_r52_run_sdf_vdf_recv(g_rl_r45_orig_vdf_recv, off, out_buf, len, qid);
}

static int rl_r52_hook_vdf_recv_ex(void *out_buf, uint32_t len, uint32_t qid)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uintptr_t off = (g_rl_r44_app_base && lr >= g_rl_r44_app_base) ? (lr - g_rl_r44_app_base) : 0u;
    if (off != 0x02b29f88u && off != 0x02b29f96u)
        return g_rl_r52_orig_vdf_recv_ex ? g_rl_r52_orig_vdf_recv_ex(out_buf, len, qid) : 1;
    return rl_r52_run_sdf_vdf_recv(g_rl_r52_orig_vdf_recv_ex, off, out_buf, len, qid);
}

static inline void rl_r46_patch_sdf_ack_cmp(uint8_t *p, uint16_t ack_mid, uint16_t cmp_mid)
{
    p[0x0au] = 0x00u; p[0x0bu] = 0x00u;
    p[0x0cu] = 0x00u; p[0x0du] = 0x20u;
    p[0x0eu] = (uint8_t)(ack_mid & 0xffu); p[0x0fu] = (uint8_t)(ack_mid >> 8);
    p[0x10u] = 0x00u; p[0x11u] = 0x20u;
    p[0x12u] = (uint8_t)(cmp_mid & 0xffu); p[0x13u] = (uint8_t)(cmp_mid >> 8);
}

static inline int rl_r44_try_adapt_sdf_cmd(
    rl_r44_sdf_uni_fn_t orig_fn, const void *buf, uint32_t len, uint32_t ctx,
    uint32_t qid, uint32_t flag, uintptr_t lr_raw, uintptr_t app_base, int *handled)
{
    *handled = 0;
    if (!orig_fn || qid != 0x0056000fu || !buf || len < 0x18u || len > 0x60u || !app_base) return 0;
    const uint8_t *b = (const uint8_t *)buf;
    uint16_t cid = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
    uint16_t mid = (uint16_t)b[2] | ((uint16_t)b[3] << 8);
    if (cid != 0x2000u || mid < 1u || mid > 5u) return 0;

    uint8_t pkt[0x60];
    memcpy(pkt, b, len);
    uint16_t ack = 0u, cmp = 0u;
    if (mid == 5u && len == 0x58u) {
        ack = 0x8315u; cmp = 0x8316u; /* Gen4 0x0305 原生 0x58B，保留 pkt[0x14] */
        pkt[0x15u] = 0u; pkt[0x4au] = 0u;
    } else if (mid == 3u && len == 0x44u) {
        ack = 0x830bu; cmp = 0x830cu;
        pkt[0x15u] = 0u;
        if (pkt[0x24u] == 0u && pkt[0x25u] == 0u) pkt[0x25u] = 1u;
        if (pkt[0x30u] > 3u) pkt[0x30u] = 0u;
        pkt[0x31u] = pkt[0x31u] ? 1u : 0u;
        if ((pkt[0x32u] | pkt[0x33u] | pkt[0x34u]) == 0u) {
            pkt[0x33u] = 0x80u;
            pkt[0x34u] = 0x80u;
        }
    } else if (mid == 1u && len == 0x30u) {
        ack = 0x8301u; cmp = 0x8302u; pkt[0x15u] = 0u;
        if ((pkt[0x24u] | pkt[0x25u] | pkt[0x26u]) == 0u) {
            pkt[0x25u] = 0x80u;
            pkt[0x26u] = 0x80u;
        }
    } else if (mid == 2u && len == 0x38u) {
        ack = 0x8306u; cmp = 0x8307u; pkt[0x15u] = 0u;
    } else if (mid == 4u && len == 0x50u) {
        ack = 0x8310u; cmp = 0x8311u; pkt[0x15u] = 0u;
    } else {
        return 0;
    }
    rl_r46_patch_sdf_ack_cmp(pkt, ack, cmp);

    *handled = 1;
    int rc = orig_fn(pkt, len, ctx, qid, flag);
    uint32_t n = __sync_add_and_fetch(&g_rl_r44_sdf_fix_cnt, 1u);
    if (n <= 48u || rc != 0) {
        uintptr_t lr_off = (lr_raw >= app_base) ? ((lr_raw & ~(uintptr_t)1u) - app_base) : 0u;
        logf_("RL_R46_SDF_FIX #%u: lr=+0x%x mid=%u len=0x%x ack=0x%04x cmp=0x%04x ctx=0x%x rc=%d",
              n, (unsigned)lr_off, (unsigned)mid, len, (unsigned)ack, (unsigned)cmp, ctx, rc);
    }
    return rc;
}

static inline void rl_r45_obs_non_vdf_uni(
    const void *buf, uint32_t len, uint32_t ctx, uint32_t qid, uint32_t flag,
    uintptr_t lr_raw, uintptr_t app_base, int rc)
{
    if ((qid != 0x0056000fu && qid != 0x00050395u) || !buf || len < 4u) return;
    uint32_t n = __sync_add_and_fetch(&g_rl_r45_sdf_tx_cnt, 1u);
    if (n > 32u) return;
    const uint8_t *b = (const uint8_t *)buf;
    uint16_t cid = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
    uint16_t mid = (uint16_t)b[2] | ((uint16_t)b[3] << 8);
    uintptr_t off = (app_base && lr_raw >= app_base) ? ((lr_raw & ~(uintptr_t)1u) - app_base) : 0u;
    logf_("RL_R45_SDF_TX #%u: qid=0x%x lr=+0x%x cid=0x%04x mid=0x%04x len=%u ctx=0x%x flg=%u rc=%d",
          n, qid, (unsigned)off, (unsigned)cid, (unsigned)mid, len, ctx, flag, rc);
}

static inline void rl_r44_install_pb_sht(uintptr_t app_base)
{
    if (!app_base) return;
    g_rl_r44_app_base = app_base;
    g_rl_r52_dummy_mpr_evt[1] = 2u;
    static const uint8_t sig_p3[8]   = { 0x03u, 0x48u, 0x80u, 0xb5u, 0x78u, 0x44u, 0x00u, 0xf5u };
    static const uint8_t sig_s9[8]   = { 0x90u, 0xb5u, 0x83u, 0xb0u, 0x04u, 0x46u, 0x21u, 0x46u };
    static const uint8_t sig_rcv[8]  = { 0xf0u, 0xb5u, 0xc9u, 0xb0u, 0x02u, 0xafu, 0x05u, 0x46u };
    static const uint8_t sig_rcvx[8] = { 0xf0u, 0xb5u, 0xdbu, 0xb0u, 0x02u, 0xafu, 0x05u, 0x46u };
    static const uint8_t sig_itd[10] = { 0x00u, 0x68u, 0x80u, 0xb5u, 0x10u, 0x30u, 0x00u, 0xafu, 0x80u, 0xbdu };
    int mpr_it_ok = 0;
    if (memcmp((const void *)(app_base + 0x01f341b0u), sig_p3, 8u) == 0) g_rl_r44_silent_ptr = ((rl_r44_get_u32p_fn_t)(app_base + 0x01f341b0u + 1u))();
    if (memcmp((const void *)(app_base + 0x02b554e4u), sig_s9, 8u) == 0) g_rl_r44_send_disp9 = (rl_r44_send_disp9_fn_t)(app_base + 0x02b554e4u + 1u);
    if (memcmp((const void *)(app_base + 0x02b3a24cu), sig_rcv, 8u) == 0)
        g_rl_r45_orig_vdf_recv = (rl_r45_vdf_recv_fn_t)make_thumb_trampoline_8(app_base + 0x02b3a24cu, (void *)rl_r45_hook_vdf_recv, "appFw:vdf_recv_unified");
    if (memcmp((const void *)(app_base + 0x02b3a3a8u), sig_rcvx, 8u) == 0)
        g_rl_r52_orig_vdf_recv_ex = (rl_r45_vdf_recv_fn_t)make_thumb_trampoline_8(app_base + 0x02b3a3a8u, (void *)rl_r52_hook_vdf_recv_ex, "appFw:vdf_recv_unified_ex");
    if (memcmp((const void *)(app_base + 0x02b81384u), sig_itd, 10u) == 0) {
        patch_thumb_jump((void *)(app_base + 0x02b81384u), (void *)rl_r52_mpr_iter_deref, "appFw:mpr_evt_iter_deref");
        mpr_it_ok = 1;
    }
    g_rl_r45_orig_dfi_recv = (rl_r45_dfi_recv_fn_t)dlsym(RTLD_DEFAULT, "_ZN21DataflowInfraReceiver12ReceiveASyncEjP16DataflowInfraMsgm");
    g_rl_r50_orig_dfi_recv_ex = (rl_r45_dfi_recv_fn_t)dlsym(RTLD_DEFAULT, "_ZN21DataflowInfraReceiver12ReceiveASyncEjP18DataflowInfraMsgExm");
    if (g_rl_r45_orig_dfi_recv) hook_got_slot(app_base, 0x0377ad48u, (void *)rl_r45_wrap_dfi_recv, "appFw:GOT[ReceiveASync]");
    if (g_rl_r50_orig_dfi_recv_ex) hook_got_slot(app_base, 0x0377b534u, (void *)rl_r50_wrap_dfi_recv_ex, "appFw:GOT[ReceiveASyncEx]");
    uint32_t init_e = rl_r44_is_elec_shutter_active();
    __atomic_store_n(&g_rl_r23_silent_mode, init_e, __ATOMIC_RELEASE);
    g_rl_r44_last_elec = init_e;
    logf_("RL_R55_PBSHT_INIT: send9=%p sil2d2=%p rcv=(%p,%p) mpr_it=%d init_e=%u",
          (void *)g_rl_r44_send_disp9, (const void *)g_rl_r44_silent_ptr,
          (void *)g_rl_r45_orig_vdf_recv, (void *)g_rl_r52_orig_vdf_recv_ex, mpr_it_ok, init_e);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R44_PB_SHT_H */
