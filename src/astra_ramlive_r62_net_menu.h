#ifndef ASTRA_RAMLIVE_R62_NET_MENU_H
#define ASTRA_RAMLIVE_R62_NET_MENU_H

/*
 * astra_ramlive_r62_net_menu.h —— R62/R64 新菜单五表全量同步：无线与流式传输禁能极性修正与原厂 App 兼容层
 *
 * 这段代码证明什么：
 *   1. 经 appFw.so MenuCacheMgr (vt2 @ 0x0368d748, 0x011d6e48 / 0x011f6184) 反汇编实证：
 *      - ZV-E10 运行态 variant_idx == 2，菜单引擎同时校验 Tab[6](0x03908a08)、FUNC_MAP(0x011e5e59)、
 *        SUB_MAP(0x011e58a1)、ITEM_MAP(0x011e603d) 与 MAP4(0x011e61f9, 步长 0x44B)；
 *      - 可见性 (vis / sup_fn) 极性为 1=显示、0=隐藏；禁能门控 (inhibit_fn / .bss +8..+12) 极性为
 *        0=正常可用(白字可点选)、1=禁止置灰(弹窗 0x0200a05d「此功能当前被禁止。」)；
 *   2. 全量隐藏 Creators' App 与 Creators' Cloud，同时将 [传输/远程](0x0218..0x021e)、[USB流式传输]
 *      (0x0279..0x027b)、[Wi-Fi] 完整 6 项菜单及子项(0x0286..0x0292) 的五表 sup_fn 绑定为返回 1、
 *      inhibit_fn 绑定为返回 0，并将 .bss 禁能字节清零，确保全部无线与流式菜单项白字可用。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>

#define RL_R62_TAB6_OFF         0x03908a08u
#define RL_R62_VAR_IDX_FN_OFF   0x011e1bd4u
#define RL_R62_GET_FUNC_OFF     0x011e5e59u
#define RL_R62_GET_SUB_OFF      0x011e58a1u
#define RL_R62_GET_ITEM_OFF     0x011e603du
#define RL_R62_GET_MAP4_OFF     0x011e61f9u

#define RL_R62_FUNC_SENT_OFF    0x0391bd58u
#define RL_R62_ITEM_SENT_OFF    0x0395485cu
#define RL_R62_MAP4_SENT_OFF    0x039354e8u

#define RL_R62_CAP_7140_OFF     0x07497140u
#define RL_R62_CAP_7146_OFF     0x07497146u
#define RL_R62_SM_CTRL_VAL_OFF  0x07436bccu
#define RL_R62_SM_CONN_EN_OFF   0x07a21e36u
#define RL_R62_WIFI_SW_VAL_OFF  0x07436ed8u
#define RL_R62_SSID_RST_EN_OFF  0x07a21f2cu

typedef const uint8_t *(*rl_r62_map_get_fn_t)(void *unused_self, uint32_t id);
typedef uint32_t (*rl_r62_var_idx_fn_t)(void);

static uintptr_t           g_rl_r62_app_base     = 0u;
static rl_r62_var_idx_fn_t g_rl_r62_orig_var_idx = NULL;
static volatile uint32_t   g_rl_r62_maps_synced  = 0u;

static int rl_r62_always_sup(void)    { return 1; }
static int rl_r62_not_inhibited(void) { return 0; }

static int rl_r62_unprot_range(uintptr_t addr, size_t len)
{
    if (!len || addr < 0x10000u || addr >= 0xc0000000u) return 0;
    uintptr_t p0 = addr & ~(uintptr_t)4095u, p1 = (addr + len - 1u) & ~(uintptr_t)4095u;
    return (mprotect((void *)p0, (size_t)((p1 - p0) + 4096u), PROT_READ | PROT_WRITE) == 0) ? 1 : 0;
}

static int rl_r62_write_v10(uintptr_t addr, uint8_t val)
{
    if (!rl_r62_unprot_range(addr, 10u)) return 0;
    memset((void *)addr, (int)val, 10u);
    return 1;
}

static int rl_r62_write_m2(uintptr_t addr)
{
    static const uint8_t m2[2] = { 1u, 1u };
    if (!rl_r62_unprot_range(addr, 2u)) return 0;
    memcpy((void *)addr, m2, 2u);
    return 1;
}

static int rl_r62_write_u32(uintptr_t addr, uint32_t val, int only_nz)
{
    if (addr < 0x10000u || addr >= 0xc0000000u || (only_nz && *(const volatile uint32_t *)addr == 0u)) return 0;
    if (!rl_r62_unprot_range(addr, 4u)) return 0;
    *(volatile uint32_t *)addr = val;
    return 1;
}

static int rl_r62_target_vis(uint32_t id)
{
    if ((id >= 0x0206u && id <= 0x020eu) || id == 0x0245u || (id >= 0x024bu && id <= 0x0253u)) return 0;
    if ((id >= 0x027cu && id <= 0x0282u) || (id >= 0x0269u && id <= 0x0278u)) return 0;
    if (id >= 0x0218u && id <= 0x021eu) return 1;
    if ((id >= 0x0279u && id <= 0x027bu) || id == 0x0296u) return 1;
    return (id >= 0x0286u && id <= 0x0292u) ? 1 : -1;
}

static int rl_r62_patch_m4_entry(uintptr_t m4p, uint8_t val)
{
    if (!m4p || m4p < 0x10000u) return 0;
    int cnt = rl_r62_write_v10(m4p + 0x0eu, val);
    if (val == 1u) {
        cnt += rl_r62_write_m2(m4p + 0x0cu) + rl_r62_write_u32(m4p + 0x28u, (uint32_t)(uintptr_t)rl_r62_always_sup, 0);
        cnt += rl_r62_write_u32(m4p + 0x2cu, (uint32_t)(uintptr_t)rl_r62_not_inhibited, 1);
        cnt += rl_r62_write_u32(m4p + 0x30u, (uint32_t)(uintptr_t)rl_r62_not_inhibited, 1);
    }
    return cnt;
}

static int rl_r62_patch_sub44(uintptr_t app_base, uintptr_t holder)
{
    int cnt = 0;
    uint32_t sc = *(const volatile uint32_t *)(holder + 0x68u);
    uintptr_t sa = (uintptr_t)*(const volatile uint32_t *)(holder + 0x6cu);
    if (sc > 0u && sc <= 32u && sa >= app_base && sa < (app_base + 0x03d50000u))
        for (uint32_t m = 0u; m < sc; ++m) cnt += rl_r62_patch_m4_entry(sa + m * 0x44u, 1u);
    return cnt;
}

static int rl_r62_patch_item_desc(uintptr_t app_base, uintptr_t ip)
{
    if (!ip || ip < 0x10000u) return 0;
    int cnt = rl_r62_write_m2(ip + 0x18u) + rl_r62_write_v10(ip + 0x1bu, 1u);
    cnt += rl_r62_write_u32(ip + 0x38u, (uint32_t)(uintptr_t)rl_r62_always_sup, 0);
    cnt += rl_r62_write_u32(ip + 0x5cu, (uint32_t)(uintptr_t)rl_r62_not_inhibited, 1);
    cnt += rl_r62_write_u32(ip + 0x60u, (uint32_t)(uintptr_t)rl_r62_not_inhibited, 1);
    return cnt + rl_r62_patch_sub44(app_base, ip);
}

static int rl_r62_patch_func_desc(uintptr_t app_base, uint32_t id, uintptr_t fptr, uint8_t val,
                                  rl_r62_map_get_fn_t get_item, uintptr_t item_sent,
                                  rl_r62_map_get_fn_t get_map4, uintptr_t map4_sent)
{
    if (!fptr || fptr < 0x10000u) return 0;
    int cnt = rl_r62_write_v10(fptr + 0x2bu, val);
    if (val != 1u) return cnt;
    cnt += rl_r62_write_m2(fptr + 0x28u);
    if (id == 0x0290u) cnt += rl_r61_bind_band_func_desc(app_base, fptr);
    else {
        cnt += rl_r62_write_u32(fptr + 0x4cu, (uint32_t)(uintptr_t)rl_r62_always_sup, 0);
        cnt += rl_r62_write_u32(fptr + 0x68u, (uint32_t)(uintptr_t)rl_r62_not_inhibited, 1);
        cnt += rl_r65_bind_sm_func_desc(app_base, id, fptr);
    }
    cnt += rl_r62_write_u32(fptr + 0x6cu, (uint32_t)(uintptr_t)rl_r62_not_inhibited, 1);
    uint32_t ch_cnt = *(const volatile uint32_t *)(fptr + 0x38u);
    uintptr_t ch_p = (uintptr_t)*(const volatile uint32_t *)(fptr + 0x3cu);
    if (ch_p >= 0x10000u && ch_cnt > 0u && ch_cnt <= 32u) {
        for (uint32_t k = 0u; k < ch_cnt; ++k) {
            uintptr_t ip = ch_p + k * 0x70u, mp = get_item ? (uintptr_t)get_item(NULL, *(const volatile uint32_t *)ip) : 0u;
            uint32_t cid = *(const volatile uint32_t *)ip;
            cnt += rl_r62_patch_item_desc(app_base, ip);
            if (mp && mp != item_sent && mp != ip) cnt += rl_r62_patch_item_desc(app_base, mp);
            if (get_map4) {
                uintptr_t m4c = (uintptr_t)get_map4(NULL, cid);
                if (m4c && m4c != map4_sent) cnt += rl_r62_patch_m4_entry(m4c, 1u);
            }
        }
    }
    return cnt;
}

static int rl_r62_patch_menu_sub(uintptr_t app_base, uintptr_t sptr, uint8_t val, rl_r62_map_get_fn_t get_func,
                                 uintptr_t func_sent, rl_r62_map_get_fn_t get_item, uintptr_t item_sent,
                                 rl_r62_map_get_fn_t get_map4, uintptr_t map4_sent)
{
    if (!sptr || sptr < 0x10000u) return 0;
    int cnt = rl_r62_write_v10(sptr + 0x29u, val);
    if (val == 1u) {
        cnt += rl_r62_write_m2(sptr + 0x14u);
        cnt += rl_r62_write_u32(sptr + 0x1cu, (uint32_t)(uintptr_t)rl_r62_always_sup, 0);
        cnt += rl_r62_write_u32(sptr + 0x24u, (uint32_t)(uintptr_t)rl_r62_not_inhibited, 1);
    }
    uint32_t scnt = *(const volatile uint32_t *)(sptr + 0x34u);
    if (scnt > 0u && scnt <= 32u) {
        for (uint32_t i = 0u; i < scnt; ++i) {
            uint32_t  sid = *(const volatile uint32_t *)(sptr + 0x40u + i * 8u);
            uintptr_t sfp = (uintptr_t)*(const volatile uint32_t *)(sptr + 0x44u + i * 8u);
            int sv = (val == 0u) ? 0 : rl_r62_target_vis(sid);
            if (sv < 0) continue;
            cnt += rl_r62_patch_func_desc(app_base, sid, sfp, (uint8_t)sv, get_item, item_sent, get_map4, map4_sent);
            if (get_func) {
                uintptr_t mfp = (uintptr_t)get_func(NULL, sid);
                if (mfp && mfp != func_sent && mfp != sfp)
                    cnt += rl_r62_patch_func_desc(app_base, sid, mfp, (uint8_t)sv, get_item, item_sent, get_map4, map4_sent);
            }
            if (get_map4) {
                uintptr_t m4s = (uintptr_t)get_map4(NULL, sid);
                if (m4s && m4s != map4_sent) cnt += rl_r62_patch_m4_entry(m4s, (uint8_t)sv);
            }
        }
    }
    return cnt;
}

static int rl_r62_apply_tab6_and_maps(uintptr_t app_base, int query_maps)
{
    rl_r62_map_get_fn_t get_func = query_maps ? (rl_r62_map_get_fn_t)(app_base + RL_R62_GET_FUNC_OFF) : NULL;
    rl_r62_map_get_fn_t get_sub  = query_maps ? (rl_r62_map_get_fn_t)(app_base + RL_R62_GET_SUB_OFF)  : NULL;
    rl_r62_map_get_fn_t get_item = query_maps ? (rl_r62_map_get_fn_t)(app_base + RL_R62_GET_ITEM_OFF) : NULL;
    rl_r62_map_get_fn_t get_map4 = query_maps ? (rl_r62_map_get_fn_t)(app_base + RL_R62_GET_MAP4_OFF) : NULL;
    uintptr_t func_sent = app_base + RL_R62_FUNC_SENT_OFF, item_sent = app_base + RL_R62_ITEM_SENT_OFF, map4_sent = app_base + RL_R62_MAP4_SENT_OFF;
    int total = 0;
    uintptr_t tab6 = app_base + RL_R62_TAB6_OFF;
    uint32_t  gcnt = *(const volatile uint32_t *)(tab6 + 0x0cu);
    if (gcnt <= 16u) {
        for (uint32_t g = 0u; g < gcnt; ++g) {
            uintptr_t gb   = tab6 + 0x10u + g * 0x120u;
            uint32_t  icnt = *(const volatile uint32_t *)(gb + 0x08u);
            if (icnt > 22u) continue;
            for (uint32_t i = 0u; i < icnt; ++i) {
                uintptr_t ent = gb + 0x0cu + i * 12u;
                uint32_t  iid = *(const volatile uint32_t *)(ent + 0u);
                uintptr_t fp  = (uintptr_t)*(const volatile uint32_t *)(ent + 4u);
                uintptr_t sp  = (uintptr_t)*(const volatile uint32_t *)(ent + 8u);
                int tv = rl_r62_target_vis(iid);
                if (tv < 0) continue;
                if (fp) total += rl_r62_patch_func_desc(app_base, iid, fp, (uint8_t)tv, get_item, item_sent, get_map4, map4_sent);
                if (sp) total += rl_r62_patch_menu_sub(app_base, sp, (uint8_t)tv, get_func, func_sent, get_item, item_sent, get_map4, map4_sent);
            }
        }
    }
    if (query_maps) {
        for (uint32_t id = 0x0206u; id <= 0x029bu; ++id) {
            int tv = rl_r62_target_vis(id);
            if (tv < 0) continue;
            uintptr_t mfp = (uintptr_t)get_func(NULL, id), msp = (uintptr_t)get_sub(NULL, id), m4p = (uintptr_t)get_map4(NULL, id);
            if (mfp && mfp != func_sent) total += rl_r62_patch_func_desc(app_base, id, mfp, (uint8_t)tv, get_item, item_sent, get_map4, map4_sent);
            if (msp) total += rl_r62_patch_menu_sub(app_base, msp, (uint8_t)tv, get_func, func_sent, get_item, item_sent, get_map4, map4_sent);
            if (m4p && m4p != map4_sent) total += rl_r62_patch_m4_entry(m4p, (uint8_t)tv);
        }
    }
    return total;
}

static inline void rl_r62_refresh_enable_models(uintptr_t app_base)
{
    *(volatile uint8_t *)(app_base + RL_R62_CAP_7140_OFF) = 1u;
    *(volatile uint8_t *)(app_base + RL_R62_CAP_7146_OFF) = 0u;
    rl_r61_force_band_model_enable();
    static const uint32_t k_en3[6] = { 0x07436b38u, 0x07436bd0u, 0x07436be0u, 0x07436edcu, 0x07436f10u, 0x07436f20u };
    for (unsigned i = 0u; i < 6u; ++i) {
        volatile uint8_t *p = (volatile uint8_t *)(app_base + k_en3[i]);
        p[8] = 0u; p[9] = 0u; p[10] = 0u;
    }
    memset((void *)(app_base + 0x07436bf0u + 8u), 0, 4u);
    *(volatile uint8_t *)(app_base + 0x07436f40u + 8u)       = 0u;
    *(volatile uint8_t *)(app_base + RL_R62_SSID_RST_EN_OFF) = 0u;
    *(volatile uint8_t *)(app_base + RL_R62_SM_CONN_EN_OFF)  = 0u;
    *(volatile uint8_t *)(app_base + 0x07436eecu + 8u)       = 0u;
    memset((void *)(app_base + 0x07436efcu + 8u), 0, 5u);
    static const uint32_t k_ap_en[7] = { 0x07a220beu, 0x07a220bfu, 0x07a220c3u, 0x07a220c9u, 0x07a220cau, 0x07a220ceu, 0x07a220d4u };
    for (unsigned j = 0u; j < 7u; ++j) *(volatile uint8_t *)(app_base + k_ap_en[j]) = 0u;
}

static uint32_t rl_r62_hook_variant_idx(void)
{
    uintptr_t base = g_rl_r62_app_base;
    uint32_t vidx = g_rl_r62_orig_var_idx ? g_rl_r62_orig_var_idx() : 2u;
    if (base) {
        if (__atomic_load_n(&g_rl_r62_maps_synced, __ATOMIC_ACQUIRE) == 0u) {
            rl_r62_map_get_fn_t gf = (rl_r62_map_get_fn_t)(base + RL_R62_GET_FUNC_OFF);
            uintptr_t probe = (uintptr_t)gf(NULL, 0x0290u);
            if (probe && probe != (base + RL_R62_FUNC_SENT_OFF) &&
                __atomic_exchange_n(&g_rl_r62_maps_synced, 1u, __ATOMIC_ACQ_REL) == 0u) {
                int n = rl_r62_apply_tab6_and_maps(base, 1);
                int m = rl_r64_sync_mymenu_maps(base);
                int h = rl_r76_sync_hw_menu_maps(base);
                logf_("RL_R63_NET_MAPS_SYNC: vidx=%u synced_writes=%d mymenu_writes=%d hw_writes=%d sm_sw=%u wifi_sw=%u",
                      vidx, n, m, h,
                      *(const volatile uint32_t *)(base + RL_R62_SM_CTRL_VAL_OFF),
                      *(const volatile uint32_t *)(base + RL_R62_WIFI_SW_VAL_OFF));
            }
        }
        rl_r62_refresh_enable_models(base);
    }
    return vidx;
}

static inline void rl_r62_install_net_menu(uintptr_t app_base)
{
    if (!app_base) return;
    g_rl_r62_app_base = app_base;

    *(volatile uint8_t *)(app_base + RL_R62_CAP_7140_OFF) = 1u;
    *(volatile uint8_t *)(app_base + RL_R62_CAP_7146_OFF) = 0u;

    int tab_patched = rl_r62_apply_tab6_and_maps(app_base, 0);

    static const uint8_t sig_vidx[8] = { 0x90u, 0xb5u, 0x83u, 0xb0u, 0x00u, 0xafu, 0x38u, 0x1du };
    int ok_vidx = 0;
    if (memcmp((const void *)(app_base + RL_R62_VAR_IDX_FN_OFF), sig_vidx, 8u) == 0) {
        g_rl_r62_orig_var_idx = (rl_r62_var_idx_fn_t)make_thumb_trampoline_8(
            app_base + RL_R62_VAR_IDX_FN_OFF, (void *)rl_r62_hook_variant_idx, "appFw:menu_var_idx_1bd4");
        ok_vidx = (g_rl_r62_orig_var_idx != NULL) ? 1 : 0;
    }

    logf_("RL_R62_NET_MENU_INIT: tab_writes=%d vidx_hook=%d cap7140=%u cap7146=%u",
          tab_patched, ok_vidx,
          (unsigned)*(const volatile uint8_t *)(app_base + RL_R62_CAP_7140_OFF),
          (unsigned)*(const volatile uint8_t *)(app_base + RL_R62_CAP_7146_OFF));
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R62_NET_MENU_H */
