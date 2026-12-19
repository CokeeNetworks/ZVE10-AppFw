#ifndef ASTRA_RAMLIVE_R74_MINSS_H
#define ASTRA_RAMLIVE_R74_MINSS_H

/*
 * astra_ramlive_r74_minss.h —— R74 移植 dino2048/ZV-E10-Mods 最小快门速度 (ISO AUTO最小速度) 至 ASTRA 拓展菜单
 *
 * 这段代码证明什么：
 *   1. 经 appFw.so 原生菜单表 (FuncDesc @ 0x039538e4, iid=0x0164, scr=0xbb, sid=0x0505)、
 *      23 项子表 (0x038d0ec8, 步长 0x70)、5 项自动偏移子表 (0x038d84d4, 步长 0x44, sid=0x0730)
 *      与 infra_wrapper_imaging::detail::set_iso_auto_min_shut_speed_i (0x02b3ef1c) 反汇编实证：
 *      - ZV-1M2 运行态 (variant_idx==2) 原厂将 0x056a..0x057f 手动最小快门的 vis[2] (+0x1a) 置 0 隐藏；
 *      - 对齐 ZV-E10 快门上限 (1/4000s)，保持 0x056a..0x056d (1/64000..1/8000) 隐藏，全量解锁
 *        0x0569 (自动: 更慢/低速/标准/高速/更快) 与 0x056e..0x057f (1/4000 .. 30" 共 18 档) 的五表可见性
 *        及手动档子项禁能位，同时保留父项 0x0164 原生曝光模式禁能判据 (0x0122860f, P/A/ISO AUTO 可用)；
 *   2. 挂钩原厂确认入口 0x013db3b4 (minss_cfm) 与 0x013db504 (minss_sub_cfm)，在原厂序列 0x1d9c/0x1d9d
 *      下发 CAMLIRO 硬件 AE 后标记 B:/ASTRA/config.ini 脏写持久化，并支持一键恢复原厂 (自动: 标准)。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>

#define RL_R74_MINSS_IID          0x00000164u
#define RL_R74_MINSS_FP_OFF       0x039538e4u
#define RL_R74_MINSS_CP_OFF       0x038d0ec8u
#define RL_R74_MINSS_SUB_OFF      0x038d84d4u
#define RL_R74_MINSS_CFM_OFF      0x013db3b4u
#define RL_R74_MINSS_SUB_CFM_OFF  0x013db504u

#define RL_R74_GET_FUNC_OFF       0x011e5e59u
#define RL_R74_GET_ITEM_OFF       0x011e603du
#define RL_R74_GET_MAP4_OFF       0x011e61f9u
#define RL_R74_FUNC_SENT_OFF      0x0391bd58u
#define RL_R74_ITEM_SENT_OFF      0x0395485cu
#define RL_R74_MAP4_SENT_OFF      0x039354e8u
#define RL_R74_NOTIFY_DIRTY_OFF   0x01c1f70du

#define RL_R74_VAL_BSS_OFF        0x07436000u
#define RL_R74_INH_BSS_OFF        0x07436004u
#define RL_R74_AUTO_VAL_BSS_OFF   0x07438a14u

typedef const uint8_t *(*rl_r74_map_get_fn_t)(void *, uint32_t);
typedef void (*rl_r74_cfm_fn_t)(uint32_t);
typedef void (*rl_r74_notify_fn_t)(uint32_t);

static uintptr_t       g_rl_r74_app_base     = 0u;
static rl_r74_cfm_fn_t g_rl_r74_orig_cfm     = NULL;
static rl_r74_cfm_fn_t g_rl_r74_orig_sub_cfm = NULL;
static volatile uint32_t g_rl_r74_cfm_cnt    = 0u;

static inline void rl_r70_mark_cfg_dirty(void);
static int rl_r74_always_sup(void)    { return 1; }
static int rl_r74_never_sup(void)     { return 0; }
static int rl_r74_not_inhibited(void) { return 0; }

static int rl_r74_unprot(uintptr_t addr, size_t len)
{
    if (!len || addr < 0x10000u || addr >= 0xc0000000u) return 0;
    uintptr_t p0 = addr & ~(uintptr_t)4095u, p1 = (addr + len - 1u) & ~(uintptr_t)4095u;
    return mprotect((void *)p0, (size_t)((p1 - p0) + 4096u), PROT_READ | PROT_WRITE) == 0;
}

static inline int rl_r74_get_minss_val(void)
{
    if (!g_rl_r74_app_base) return 0;
    uint32_t v = *(const volatile uint32_t *)(g_rl_r74_app_base + RL_R74_VAL_BSS_OFF);
    return (v >= 5u && v <= 22u) ? (int)v : 0;
}

static inline int rl_r74_get_minss_auto(void)
{
    if (!g_rl_r74_app_base) return 2;
    uint32_t v = *(const volatile uint32_t *)(g_rl_r74_app_base + RL_R74_AUTO_VAL_BSS_OFF);
    return (v <= 4u) ? (int)v : 2;
}

static inline void rl_r74_clear_manual_inh_bss(uintptr_t app_base)
{
    if (!app_base) return;
    /* 清零 1/4000..30" (child[5..22]) 的机型级子项禁能字节，保留 +8/+9 原生曝光模式禁能判据 */
    memset((void *)(app_base + RL_R74_INH_BSS_OFF + 0x0eu), 0, 18u);
}

static void rl_r74_hook_cfm(uint32_t cid)
{
    if (g_rl_r74_app_base) rl_r74_clear_manual_inh_bss(g_rl_r74_app_base);
    if (g_rl_r74_orig_cfm) g_rl_r74_orig_cfm(cid);
    rl_r70_mark_cfg_dirty();
    uint32_t n = __sync_add_and_fetch(&g_rl_r74_cfm_cnt, 1u);
    if (n <= 48u)
        logf_("RL_R74_MINSS_SET #%u: cid=0x%04x val=%d auto=%d", n, cid, rl_r74_get_minss_val(), rl_r74_get_minss_auto());
}

static void rl_r74_hook_sub_cfm(uint32_t sub_id)
{
    if (g_rl_r74_app_base) rl_r74_clear_manual_inh_bss(g_rl_r74_app_base);
    if (g_rl_r74_orig_sub_cfm) g_rl_r74_orig_sub_cfm(sub_id);
    rl_r70_mark_cfg_dirty();
    uint32_t n = __sync_add_and_fetch(&g_rl_r74_cfm_cnt, 1u);
    if (n <= 48u)
        logf_("RL_R74_MINSS_AUTO_SET #%u: sub=0x%04x val=%d auto=%d", n, sub_id, rl_r74_get_minss_val(), rl_r74_get_minss_auto());
}

static inline void rl_r74_apply_minss(int val, int auto_val)
{
    uintptr_t base = g_rl_r74_app_base;
    if (!base) return;
    uint32_t nv = (val >= 5 && val <= 22) ? (uint32_t)val : 0u;
    uint32_t na = (auto_val >= 0 && auto_val <= 4) ? (uint32_t)auto_val : 2u;
    rl_r74_clear_manual_inh_bss(base);
    if (g_rl_r74_orig_sub_cfm) g_rl_r74_orig_sub_cfm(0x01bbu + na);
    if (nv >= 5u && g_rl_r74_orig_cfm) g_rl_r74_orig_cfm(0x0569u + nv);
    rl_r74_notify_fn_t nf = (rl_r74_notify_fn_t)(base + RL_R74_NOTIFY_DIRTY_OFF);
    nf(0x0505u);
    nf(0x0730u);
}

static inline void rl_r74_reset_minss_default(void) { rl_r74_apply_minss(0, 2); }

static void rl_r74_patch_func(uintptr_t fp)
{
    if (!fp || !rl_r74_unprot(fp, 0x74u)) return;
    memset((void *)(fp + 0x28u), 1, 13u);
    *(volatile uint32_t *)(fp + 0x4cu) = (uint32_t)(uintptr_t)rl_r74_always_sup;
}

static void rl_r74_patch_child(uintptr_t ip, uint32_t k)
{
    if (!ip || !rl_r74_unprot(ip, 0x70u)) return;
    int en = (k == 0u || (k >= 5u && k <= 22u)) ? 1 : 0; /* 隐藏 1/64000..1/8000 (k=1..4) */
    memset((void *)(ip + 0x18u), en ? 1 : 0, 13u);
    *(volatile uint32_t *)(ip + 0x38u) = (uint32_t)(uintptr_t)(en ? rl_r74_always_sup : rl_r74_never_sup);
    if (k >= 5u && k <= 22u) {
        *(volatile uint32_t *)(ip + 0x5cu) = (uint32_t)(uintptr_t)rl_r74_not_inhibited;
        *(volatile uint32_t *)(ip + 0x60u) = 0u;
    }
}

static void rl_r74_patch_sub44(uintptr_t sp)
{
    if (!sp || !rl_r74_unprot(sp, 0x44u)) return;
    memset((void *)(sp + 0x0cu), 1, 12u); /* +0x18 为 w6 图标资源 ID，严格仅写 12B vis */
    *(volatile uint32_t *)(sp + 0x28u) = (uint32_t)(uintptr_t)rl_r74_always_sup;
    if (*(const volatile uint32_t *)(sp + 0x2cu)) *(volatile uint32_t *)(sp + 0x2cu) = (uint32_t)(uintptr_t)rl_r74_not_inhibited;
    if (*(const volatile uint32_t *)(sp + 0x30u)) *(volatile uint32_t *)(sp + 0x30u) = (uint32_t)(uintptr_t)rl_r74_not_inhibited;
}

static inline int rl_r74_sync_minss_maps(uintptr_t app_base, int query_maps)
{
    if (!app_base) return 0;
    rl_r74_clear_manual_inh_bss(app_base);
    rl_r74_map_get_fn_t gf = query_maps ? (rl_r74_map_get_fn_t)(app_base + RL_R74_GET_FUNC_OFF) : NULL;
    rl_r74_map_get_fn_t gi = query_maps ? (rl_r74_map_get_fn_t)(app_base + RL_R74_GET_ITEM_OFF) : NULL;
    rl_r74_map_get_fn_t gm = query_maps ? (rl_r74_map_get_fn_t)(app_base + RL_R74_GET_MAP4_OFF) : NULL;
    uintptr_t f_sent = app_base + RL_R74_FUNC_SENT_OFF, i_sent = app_base + RL_R74_ITEM_SENT_OFF, m_sent = app_base + RL_R74_MAP4_SENT_OFF;
    int cnt = 0;
    uintptr_t fp = app_base + RL_R74_MINSS_FP_OFF, cp = app_base + RL_R74_MINSS_CP_OFF, sub_base = app_base + RL_R74_MINSS_SUB_OFF;
    rl_r74_patch_func(fp); ++cnt;
    uintptr_t mfp = gf ? (uintptr_t)gf(NULL, RL_R74_MINSS_IID) : 0u;
    if (mfp && mfp != f_sent && mfp != fp) { rl_r74_patch_func(mfp); ++cnt; }
    for (uint32_t k = 0u; k < 23u; ++k) {
        uintptr_t ip = cp + k * 0x70u;
        uint32_t cid = 0x0569u + k;
        rl_r74_patch_child(ip, k); ++cnt;
        uintptr_t mip = gi ? (uintptr_t)gi(NULL, cid) : 0u;
        if (mip && mip != i_sent && mip != ip) { rl_r74_patch_child(mip, k); ++cnt; }
    }
    for (uint32_t s = 0u; s < 5u; ++s) {
        uintptr_t sp = sub_base + s * 0x44u;
        uint32_t sid = 0x01bbu + s;
        rl_r74_patch_sub44(sp); ++cnt;
        uintptr_t msp = gm ? (uintptr_t)gm(NULL, sid) : 0u;
        if (msp && msp != m_sent && msp != sp) { rl_r74_patch_sub44(msp); ++cnt; }
    }
    return cnt;
}

static inline void rl_r74_install_minss(uintptr_t app_base)
{
    if (!app_base) return;
    g_rl_r74_app_base = app_base;
    static const uint8_t sig_cfm8[8] = { 0x2du, 0xe9u, 0xf0u, 0x43u, 0x85u, 0xb0u, 0x00u, 0xafu };
    if (memcmp((const void *)(app_base + RL_R74_MINSS_CFM_OFF), sig_cfm8, 8u) == 0)
        g_rl_r74_orig_cfm = (rl_r74_cfm_fn_t)make_thumb_trampoline_8(
            app_base + RL_R74_MINSS_CFM_OFF, (void *)rl_r74_hook_cfm, "appFw:minss_cfm_3b3b4");
    if (memcmp((const void *)(app_base + RL_R74_MINSS_SUB_CFM_OFF), sig_cfm8, 8u) == 0)
        g_rl_r74_orig_sub_cfm = (rl_r74_cfm_fn_t)make_thumb_trampoline_8(
            app_base + RL_R74_MINSS_SUB_CFM_OFF, (void *)rl_r74_hook_sub_cfm, "appFw:minss_sub_cfm_3b504");
    int wr = rl_r74_sync_minss_maps(app_base, 0);
    logf_("RL_R74_MINSS_INIT: cfm=%d sub_cfm=%d writes=%d val=%d auto=%d",
          g_rl_r74_orig_cfm != NULL, g_rl_r74_orig_sub_cfm != NULL, wr,
          rl_r74_get_minss_val(), rl_r74_get_minss_auto());
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R74_MINSS_H */
