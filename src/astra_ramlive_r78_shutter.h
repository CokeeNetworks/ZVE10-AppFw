#ifndef ASTRA_RAMLIVE_R78_SHUTTER_H
#define ASTRA_RAMLIVE_R78_SHUTTER_H
/*
 * astra_ramlive_r78_shutter.h —— R78v3 快门/静音五项硬件联动 + 物理S2独立自定义快门音 + 16档菜单音量缩放 (<= 300 行)
 *
 * 这段代码证明什么：
 *   1. 经 Gen5 appFw.so MenuFunc/MenuItem 与 Gen4 libObj.so +0x00b15950(SetFrontEShutterModeForLiro) 反汇编实证：
 *      - 静音模式(+0x074359cc): 0=开(0x0200a024), 1=关(0x0200a00f)；
 *      - 快门类型(+0x07435a2c): 0=机械快门(0x0200a6e1), 1=电子快门(0x0200a890)；
 *      - 电子前帘快门(+0x07435a4c): 0=开(0x0200a024), 1=关(0x0200a00f)；四代 Liro 0x4099 编码器中
 *        VALUEID_FRONT_ESHUTTER_ON(0x02b4)->byte[8]=0、OFF(0x02b5)->byte[8]=1，故 EFCS=开(0)->(1,0,0)，EFCS=关(1)->(0,1,0)；
 *      - 无镜头时释放快门(+0x07435a5c): 0=允许(0x0200a84f), 1=禁止(0x0200a84b)；
 *      - 无存储卡时释放快门(+0x07435a6c): 0=允许(0x0200a84f), 1=禁止(0x0200a84b)；
 *      且 appFw+0x02b3ff74 证实 +0x0742a0f4(sid=0xc1) 为原生镜头在位 Model (0x2053 src[8]==4 -> 0 无镜头, src[8]==1 -> 1 在位)；
 *   2. 自定义快门音唯一受拓展菜单 g_rl_r40_snd_idx 控制，彻底解耦机械/电子快门与静音模式，绑定物理 S2 按下边沿零延迟直发；
 *   3. 经 appFw+0x01f3d698/+0x0195c11a(+键边界 raw==0)/+0x0195c178(-键边界 raw==15) 实证，音量设置(+0x07437a3c)
 *      raw=0..15 对应 UI 数字 15..0 (ui_vol = 15 - raw)：UI 0(raw=15) 静音，UI 1..15(raw=14..0) 单调递增重缩放 F0 槽位。
 */
#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define RL_R78_SILENT_OFF      0x074359ccu
#define RL_R78_SHT_TYPE2_OFF   0x07435a2cu
#define RL_R78_EFCS_OFF        0x07435a4cu
#define RL_R78_REL_WOLENS_OFF  0x07435a5cu
#define RL_R78_REL_WOCARD_OFF  0x07435a6cu
#define RL_R78_REL_INNER_OFF   0x07431618u
#define RL_R78_LENS_MNT_OFF    0x0742a0f4u
#define RL_R78_VOL_SET_OFF     0x07437a3cu

static uintptr_t         g_rl_r78_app_base        = 0u;
static volatile uint32_t g_rl_r78_ready           = 0u, g_rl_r78_def_inited = 0u;
static volatile uint32_t g_rl_r78_applied_cfg     = 0xffffffffu;
static volatile uint32_t g_rl_r78_loaded_vol      = 0xffffffffu;
static volatile uint32_t g_rl_r78_want_vol_reload = 0u;
static volatile uint32_t g_rl_r78_liro_lens_mnt   = 0xffu;
static volatile uint64_t g_rl_r78_card_chk_ms     = 0ULL;
static volatile uint32_t g_rl_r78_card_present    = 1u;
static volatile uint32_t g_rl_r78_blk_log_cnt     = 0u;
static volatile uint32_t g_rl_r78_hw_log_cnt      = 0u;

static void rl_r40_wake_worker(uint32_t do_sht, uint32_t do_vol_rel);
static void rl_r40_fire_phys_s2_snd(void);

static inline uint32_t rl_r78_read_u32(uint32_t off, uint32_t def_v)
{
    uintptr_t b = g_rl_r78_app_base;
    return b ? *(const volatile uint32_t *)(b + off) : def_v;
}

static inline int rl_r78_models_ready(void)
{
    if (__atomic_load_n(&g_rl_r78_ready, __ATOMIC_ACQUIRE) != 0u) return 1;
    uintptr_t b = g_rl_r78_app_base;
    return (b && *(const volatile uint32_t *)(b + RL_R78_REL_INNER_OFF) != 0u) ? 1 : 0;
}

/* 0x0105 静音模式: val==0 为开, val==1 为关 */
static inline uint32_t rl_r78_is_silent_mode_on(void)
{
    if (!rl_r78_models_ready()) return 0u;
    return (rl_r78_read_u32(RL_R78_SILENT_OFF, 1u) == 0u) ? 1u : 0u;
}

/* 0x0396 音量设置(+0x07437a3c): raw=0..15 对应 UI 显示 15..0 (raw=15 为 UI 0 静音, raw=0 为 UI 15 最大) */
static inline uint32_t rl_r78_get_menu_volume(void)
{
    if (!rl_r78_models_ready()) return 11u;
    uint32_t raw = rl_r78_read_u32(RL_R78_VOL_SET_OFF, 4u);
    return (raw <= 15u) ? (15u - raw) : 11u;
}

/*
 * 合成四代 ZV-E10 AV-CAM 快门硬件三元组 (0x4105, 0x4099, 0x40e3):
 *   - 静音模式=开(val==0) 或 快门类型=电子(val==1) -> (2, 0, 1) 纯电子快门
 *   - 静音模式=关(val==1) 且 快门类型=机械(val==0):
 *       * 电子前帘=开(val==0) -> (1, 0, 0) 电子前帘开启 (0x4099=0: FRONT_ESHUTTER_ON) + 机械后帘
 *       * 电子前帘=关(val==1) -> (0, 1, 0) 电子前帘关闭 (0x4099=1: FRONT_ESHUTTER_OFF) 双帘机械快门
 */
static inline uint32_t rl_r78_get_shutter_hw_cfg(uint8_t *out_05, uint8_t *out_99, uint8_t *out_e3)
{
    uint8_t w05 = 1u, w99 = 0u, we3 = 0u;
    uint32_t sil = 0u;
    if (rl_r78_models_ready()) {
        sil = rl_r78_is_silent_mode_on();
        uint32_t st2  = rl_r78_read_u32(RL_R78_SHT_TYPE2_OFF, 0u);
        uint32_t efcs = rl_r78_read_u32(RL_R78_EFCS_OFF, 0u);
        if (sil != 0u || st2 == 1u) {
            w05 = 2u; w99 = 0u; we3 = 1u;
        } else if (efcs == 0u) {
            w05 = 1u; w99 = 0u; we3 = 0u;
        } else {
            w05 = 0u; w99 = 1u; we3 = 0u;
        }
    }
    if (out_05) *out_05 = w05;
    if (out_99) *out_99 = w99;
    if (out_e3) *out_e3 = we3;
    return (sil << 24) | ((uint32_t)w05 << 16) | ((uint32_t)w99 << 8) | (uint32_t)we3;
}

static inline void rl_r78_apply_shutter_hw_now(const char *why)
{
    uint8_t w05 = 1u, w99 = 0u, we3 = 0u;
    uint32_t pack = rl_r78_get_shutter_hw_cfg(&w05, &w99, &we3);
    __atomic_store_n(&g_rl_r23_silent_mode, (uint32_t)we3, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r78_applied_cfg, pack, __ATOMIC_RELEASE);
    if (!g_rl_r44_send_disp9) return;
    if (we3 != 0u) {
        rl_r44_send_one_disp9(0x4099u, 0u);
        rl_r44_send_one_disp9(0x4105u, w05);
        rl_r44_send_one_disp9(0x40e3u, 1u);
    } else {
        rl_r44_send_one_disp9(0x40e3u, 0u);
        rl_r44_send_one_disp9(0x4105u, w05);
        rl_r44_send_one_disp9(0x4099u, w99);
    }
    uint32_t n = __sync_add_and_fetch(&g_rl_r78_hw_log_cnt, 1u);
    if (n <= 64u) {
        logf_("RL_R78_SHT_HW #%u [%s]: sil_on=%u st2=%u efcs_raw=%u -> (05=%u,99=%u,e3=%u)",
              n, why ? why : "?", rl_r78_is_silent_mode_on(),
              rl_r78_read_u32(RL_R78_SHT_TYPE2_OFF, 0u),
              rl_r78_read_u32(RL_R78_EFCS_OFF, 0u),
              (unsigned)w05, (unsigned)w99, (unsigned)we3);
    }
}

/* appFw+0x02b3ff74: 0x2053 src[8] (或 0x204e src[0x272]) == 4 为物理无电子镜头，== 1 为电子镜头已挂载 */
static inline void rl_r78_on_liro_lens_pkt(const uint8_t *src, uint16_t cmd)
{
    if (!src) return;
    if (cmd == 0x204eu) __atomic_store_n(&g_rl_r78_liro_lens_mnt, (uint32_t)src[0x272u], __ATOMIC_RELEASE);
    else if (cmd == 0x2053u) __atomic_store_n(&g_rl_r78_liro_lens_mnt, (uint32_t)src[8u], __ATOMIC_RELEASE);
}

static inline int rl_r78_is_lens_mounted(void)
{
    uint32_t raw = __atomic_load_n(&g_rl_r78_liro_lens_mnt, __ATOMIC_ACQUIRE);
    if (raw != 0xffu) return (raw == 4u) ? 0 : 1;
    if (rl_r78_models_ready()) return (rl_r78_read_u32(RL_R78_LENS_MNT_OFF, 1u) != 0u) ? 1 : 0;
    return 1;
}

static inline int rl_r78_is_phys_card_present(int force_probe)
{
    uint64_t now = g5_msec_now();
    uint64_t prv = __atomic_load_n(&g_rl_r78_card_chk_ms, __ATOMIC_ACQUIRE);
    if (force_probe || prv == 0ULL || (now - prv) >= 220ULL) {
        uint8_t drv = 0u;
        int ok = g4media_probe_phys_card_present_in_g4(g4media_get_slot1_media_id(), NULL, 0u, &drv) ? 1 : 0;
        __atomic_store_n(&g_rl_r78_card_present, (uint32_t)ok, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rl_r78_card_chk_ms, now, __ATOMIC_RELEASE);
        return ok;
    }
    return (__atomic_load_n(&g_rl_r78_card_present, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

/* 返回: 0=允许释放, 1=无镜头且禁止释放, 2=无存储卡且禁止释放 */
static inline int rl_r78_check_release_block(int force_probe)
{
    if (!rl_r78_models_ready()) return 0;
    if (rl_r78_read_u32(RL_R78_REL_WOLENS_OFF, 1u) == 1u && !rl_r78_is_lens_mounted()) return 1;
    if (rl_r78_read_u32(RL_R78_REL_WOCARD_OFF, 0u) == 1u && !rl_r78_is_phys_card_present(force_probe)) return 2;
    return 0;
}

static inline void rl_r78_scale_f0_inplace(uint8_t *buf, size_t nbytes, uint32_t *out_vol)
{
    static const uint16_t k_vol_q10[16] = {
        0u, 24u, 44u, 72u, 108u, 156u, 216u, 292u,
        384u, 492u, 616u, 752u, 888u, 1024u, 1180u, 1360u
    };
    uint32_t vol = rl_r78_get_menu_volume();
    if (out_vol) *out_vol = vol;
    if (!buf || nbytes < 32u) return;
    uint32_t g_q10 = k_vol_q10[vol & 15u];
    if (g_q10 == 0u) { memset(buf, 0, nbytes); return; }
    if (g_q10 == 1024u) return;
    size_t blks = nbytes >> 5;
    for (size_t b = 0u; b < blks; ++b) {
        uint8_t *p = buf + (b << 5);
        uint8_t sh = p[0];
        if (sh > 7u) { memset(p, 0, 32u); continue; }
        int32_t smp[31], max_a = 0;
        for (unsigned k = 0u; k < 31u; ++k) {
            int32_t s = ((int32_t)(int8_t)p[1u + k]) << sh;
            s = (s * (int32_t)g_q10 + 512) >> 10;
            if (s > 16128) s = 16128;
            else if (s < -16256) s = -16256;
            smp[k] = s;
            int32_t a = (s < 0) ? -s : s;
            if (a > max_a) max_a = a;
        }
        if (max_a == 0) { memset(p, 0, 32u); continue; }
        uint8_t nsh = 0u;
        while (nsh < 7u && ((max_a + ((1 << nsh) >> 1)) >> nsh) > 127) ++nsh;
        p[0] = nsh;
        int32_t half = nsh ? (1 << (nsh - 1u)) : 0;
        for (unsigned k = 0u; k < 31u; ++k) {
            int32_t v = smp[k], q = (v >= 0) ? ((v + half) >> nsh) : -(((-v) + half) >> nsh);
            p[1u + k] = (uint8_t)(int8_t)(q < -128 ? -128 : (q > 127 ? 127 : q));
        }
    }
}

/* 物理快门全按 S2 按下边沿处理：永远返回 0 透传按键给 appFw，仅在非息屏/非菜单休眠且允许释放时触发自定义快门音 */
static volatile uint32_t g_rl_r77_panel_sleeping;
static volatile uint32_t g_rl_r79_menu_ps_active;
static inline int rl_r78_on_phys_s2_press(int in_menu, uint32_t scr)
{
    if (__atomic_load_n(&g_rl_r77_panel_sleeping, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_rl_r79_menu_ps_active, __ATOMIC_ACQUIRE) != 0u) return 0;
    if (in_menu || scr == 0x22u || scr == 0x2edu || scr == 0x2eeu) { rl_r40_wake_worker(0u, 2u); return 0; }
    int blk = rl_r78_check_release_block(1);
    if (blk != 0) {
        rl_r40_wake_worker(0u, 2u);
        if (__sync_add_and_fetch(&g_rl_r78_blk_log_cnt, 1u) <= 32u)
            logf_("RL_R78_S2_BLOCK: reason=%d lens_mnt=%d card=%d", blk, rl_r78_is_lens_mounted(), rl_r78_is_phys_card_present(0));
        return 0;
    }
    rl_r40_fire_phys_s2_snd();
    return 0;
}

static inline void rl_r78_sync_rel_wolens_inner(void)
{
    uintptr_t b = g_rl_r78_app_base;
    if (!b || !rl_r78_models_ready()) return;
    uint32_t raw = __atomic_load_n(&g_rl_r78_liro_lens_mnt, __ATOMIC_ACQUIRE);
    if (raw != 0xffu) {
        uint32_t wm = (raw == 4u) ? 0u : 1u;
        volatile uint32_t *pm = (volatile uint32_t *)(b + RL_R78_LENS_MNT_OFF);
        if (pm[0] != wm) { pm[0] = wm; pm[1] = wm; }
    }
    int mnt = rl_r78_is_lens_mounted();
    uint32_t wi = (!mnt && rl_r78_read_u32(RL_R78_REL_WOLENS_OFF, 1u) == 1u) ? 2u : 3u;
    volatile uint32_t *pi = (volatile uint32_t *)(b + RL_R78_REL_INNER_OFF);
    if (pi[0] != wi) { pi[0] = wi; pi[1] = wi; }
}

static inline void rl_r78_poll_tick(uint32_t done_cnt, uint32_t scr)
{
    (void)scr;
    uintptr_t b = g_rl_r78_app_base;
    if (done_cnt < 10u || !b) return;
    if (__atomic_load_n(&g_rl_r78_ready, __ATOMIC_ACQUIRE) == 0u)
        __atomic_store_n(&g_rl_r78_ready, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_rl_r78_def_inited, __ATOMIC_ACQUIRE) == 0u &&
        __sync_bool_compare_and_swap(&g_rl_r78_def_inited, 0u, 1u)) {
        *(volatile uint32_t *)(b + RL_R78_SHT_TYPE2_OFF)      = 0u;
        *(volatile uint32_t *)(b + RL_R78_SHT_TYPE2_OFF + 4u) = 0u;
        *(volatile uint32_t *)(b + RL_R78_EFCS_OFF)           = 0u;
        *(volatile uint32_t *)(b + RL_R78_EFCS_OFF + 4u)      = 0u;
    }
    rl_r78_sync_rel_wolens_inner();
    uint32_t cfg = rl_r78_get_shutter_hw_cfg(NULL, NULL, NULL);
    if (cfg != __atomic_load_n(&g_rl_r78_applied_cfg, __ATOMIC_ACQUIRE)) rl_r40_wake_worker(1u, 0u);
    uint32_t vol = rl_r78_get_menu_volume();
    uint32_t lvol = __atomic_load_n(&g_rl_r78_loaded_vol, __ATOMIC_ACQUIRE);
    if (lvol != 0xffffffffu && vol != lvol &&
        __atomic_load_n(&g_rl_r78_want_vol_reload, __ATOMIC_ACQUIRE) == 0u) rl_r40_wake_worker(0u, 1u);
}

static inline void rl_r78_install_shutter(uintptr_t app_base)
{
    if (!app_base) return;
    static const uint8_t s_2053[8] = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x82u, 0x46u, 0x03u, 0x7au };
    int sig_ok = (memcmp((const void *)(app_base + 0x02b3ff74u), s_2053, 8u) == 0) ? 1 : 0;
    g_rl_r78_app_base = app_base;
    logf_("RL_R78_SHUTTER_INIT: r78v3 sig2053=%d lens_mnt=+0x%x rel_inner=+0x%x",
          sig_ok, RL_R78_LENS_MNT_OFF, RL_R78_REL_INNER_OFF);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R78_SHUTTER_H */
