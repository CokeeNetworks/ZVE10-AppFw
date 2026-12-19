#ifndef ASTRA_RAMLIVE_R76_DIAL_H
#define ASTRA_RAMLIVE_R76_DIAL_H

/*
 * astra_ramlive_r76_dial.h —— R76v3 五代自定义转盘/拨轮/我的转盘/自定键可分配功能表纯内存解锁
 *
 * 这段代码证明什么：
 *   1. 经 appFw.so scr7001_1006 (0x01958928) -> 0x011d9d9c -> vt[+0x320](0x011d7b9c) / vt[+0x31c](0x011f3a18)
 *      及过滤函数 vt[+0x334](0x011d9928) / vt[+0x32c](0x011d9a68) 反汇编实证：
 *      转盘/我的转盘功能选择界面不读 MenuTabTable 子项，而是按 vt[+0x22c] (ZV-1M2 返回 vidx=2，ZV-E1 返回 vidx=4)
 *      检索独立矩阵表 0x02ddaf7c (我的转盘表) 与 0x02deb890 (自定键/转盘表)；ZV-1M2 在两表的转盘列与我的转盘行全为 0，
 *      导致候选数为 0、界面显示哨兵值 2055/0 (0x0807/0)；
 *   2. 纯内存将 ZV-E1 (vidx=4) 在 0x02ddaf7c 的 17 项 (Tv/Av/ISO/曝光补偿/白平衡/创意外观/对焦区域/未设定等)
 *      与 0x02deb890 的 4 个转盘/拨轮列 (18 项)、我的转盘切换/按住按键项 (0x049f..0x04a5) 及原生硬件自定键项同步至 vidx=2，
 *      并加固 0x01958984 页签标题表空指针分支，实现我的转盘与自定键/转盘端到端可配置、可激活、可调参。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>

#define RL_R76_MYDIAL_TBL_OFF   0x02ddaf7cu
#define RL_R76_KEYDIAL_TBL_OFF  0x02deb890u

static int rl_r76_dial_unprot(uintptr_t addr, size_t len)
{
    if (!len || addr < 0x10000u || addr >= 0xc0000000u) return 0;
    uintptr_t p0 = addr & ~(uintptr_t)4095u, p1 = (addr + len - 1u) & ~(uintptr_t)4095u;
    return (mprotect((void *)p0, (size_t)((p1 - p0) + 4096u), PROT_READ | PROT_WRITE) == 0) ? 1 : 0;
}

static int rl_r76_patch_rx4(uintptr_t va, const uint8_t exp_b[4], const uint8_t new_b[4])
{
    if (memcmp((const void *)va, new_b, 4u) == 0) return 1;
    if (memcmp((const void *)va, exp_b, 4u) != 0) return 0;
    uintptr_t page = va & ~(uintptr_t)4095u;
    size_t len = ((va + 4u) > (page + 4096u)) ? 8192u : 4096u;
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    memcpy((void *)va, new_b, 4u);
    __builtin___clear_cache((char *)va, (char *)(va + 4u));
    (void)mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    return (memcmp((const void *)va, new_b, 4u) == 0) ? 1 : 0;
}

/* ZV-E10 有原生硬件支持的自定键绑定项 (含切换/按住我的转盘 1..3、转盘锁定、热靴闪光、AF/MF 等，排除 AI 自动取景) */
static int rl_r76_want_zve1_key_fid(uint32_t fid)
{
    if (fid >= 0x049fu && fid <= 0x04a5u) return 1;
    if (fid >= 0x047fu && fid <= 0x0482u) return 1;
    if (fid >= 0x0462u && fid <= 0x0466u) return 1;
    switch (fid) {
    case 0x008du: case 0x0093u:
    case 0x0133u: case 0x0134u: case 0x0137u: case 0x0138u: case 0x013cu: case 0x013du:
    case 0x017fu: case 0x0185u:
    case 0x019fu: case 0x01a1u: case 0x01bbu: case 0x01bcu: case 0x01bfu:
    case 0x039au: case 0x0499u:
        return 1;
    default:
        return 0;
    }
}

static int rl_r76_patch_mydial_assign_tbl(uintptr_t app_base)
{
    uintptr_t tbl = app_base + RL_R76_MYDIAL_TBL_OFF;
    uint32_t top_cnt = *(const volatile uint32_t *)tbl;
    if (top_cnt == 0u || top_cnt > 8u) return 0;
    int patched = 0;
    for (uint32_t outer = 0u; outer < top_cnt; ++outer) {
        uintptr_t obase = tbl + 4u + outer * 0x9a8u;
        uint32_t gcnt = *(const volatile uint32_t *)(obase + 8u);
        if (gcnt > 12u) continue;
        for (uint32_t g = 0u; g < gcnt; ++g) {
            uint32_t icnt = *(const volatile uint32_t *)(obase + g * 0x1ecu + 0x14u);
            if (icnt > 24u) continue;
            for (uint32_t i = 0u; i < icnt; ++i) {
                uintptr_t ient = tbl + 0x1cu + outer * 0x9a8u + g * 0x1ecu + i * 0x3cu;
                const uint8_t *v4 = (const uint8_t *)(ient + 28u);
                if (!(v4[0] | v4[1] | v4[2] | v4[3] | v4[4])) continue;
                if (rl_r76_dial_unprot(ient + 18u, 5u)) {
                    memcpy((void *)(ient + 18u), v4, 5u);
                    ++patched;
                }
            }
        }
    }
    return patched;
}

static void rl_r76_patch_keydial_assign_tbl(uintptr_t app_base, int *out_dial, int *out_key)
{
    uintptr_t tbl = app_base + RL_R76_KEYDIAL_TBL_OFF;
    uint32_t top_cnt = *(const volatile uint32_t *)tbl;
    int d_cnt = 0, k_cnt = 0;
    if (top_cnt > 0u && top_cnt <= 8u) {
        for (uint32_t outer = 0u; outer < top_cnt; ++outer) {
            uintptr_t obase = tbl + 4u + outer * 0xa8d8u;
            uint32_t gcnt = *(const volatile uint32_t *)(obase + 8u);
            if (gcnt > 20u) continue;
            for (uint32_t g = 0u; g < gcnt; ++g) {
                uint32_t icnt = *(const volatile uint32_t *)(obase + g * 0xcfcu + 0x14u);
                if (icnt > 40u) continue;
                for (uint32_t i = 0u; i < icnt; ++i) {
                    uintptr_t ient = tbl + 0x1cu + outer * 0xa8d8u + g * 0xcfcu + i * 0x90u;
                    uint32_t fid = *(const volatile uint32_t *)ient;
                    const uint8_t *v4 = (const uint8_t *)(ient + 60u);
                    uint8_t *v2 = (uint8_t *)(ient + 32u);
                    int has_dial = (v4[2] | v4[4] | v4[8] | v4[10]) != 0u;
                    int want_key = rl_r76_want_zve1_key_fid(fid);
                    int any_v2 = 0;
                    for (unsigned c = 0u; c < 12u; ++c) any_v2 |= (int)v2[c];
                    int has_lens = any_v2 && ((v4[12] | v4[13]) != 0u);
                    if (!has_dial && !want_key && !has_lens) continue;
                    if (!rl_r76_dial_unprot(ient + 32u, 14u)) continue;
                    if (has_dial) {
                        v2[2] = v4[2]; v2[4] = v4[4]; v2[8] = v4[8]; v2[10] = v4[10];
                        ++d_cnt;
                    }
                    if (want_key) {
                        for (unsigned c = 0u; c < 14u; ++c) v2[c] = (uint8_t)(v2[c] | v4[c]);
                        ++k_cnt;
                    } else if (has_lens) {
                        v2[12] = (uint8_t)(v2[12] | v4[12]); v2[13] = (uint8_t)(v2[13] | v4[13]);
                    }
                }
            }
        }
    }
    *out_dial = d_cnt; *out_key = k_cnt;
}

static void rl_r76_patch_dial_model(uintptr_t app_base)
{
    static const uint8_t exp_dt[4] = { 0x02u,0x00u,0x00u,0x00u }, pat_dt[4] = { 0x03u,0x00u,0x00u,0x00u };
    static const uint8_t exp_md[4] = { 0x73u,0xf7u,0xfau,0xd6u }, pat_m5[4] = { 0x4fu,0xf0u,0x05u,0x00u };
    static const uint8_t exp_m1[4] = { 0xceu,0xf0u,0x70u,0xefu }, exp_m2[4] = { 0xccu,0xf0u,0x90u,0xecu };
    static const uint8_t exp_w1[4] = { 0xa5u,0xf5u,0x30u,0xffu }, exp_w2[4] = { 0xa5u,0xf5u,0x05u,0xffu };
    static const uint8_t exp_wl[4] = { 0xa4u,0xf5u,0x0fu,0xf9u }, pat_z0[4] = { 0x4fu,0xf0u,0x00u,0x00u };
    static const uint8_t exp_tb[4] = { 0x01u,0x2bu,0x03u,0xd1u }, pat_tb[4] = { 0x01u,0x2bu,0x00u,0xbfu };
    int d0 = rl_r76_patch_rx4(app_base + 0x02ceba50u, exp_dt, pat_dt);
    int d1 = rl_r76_patch_rx4(app_base + 0x011da2bcu, exp_md, pat_m5);
    int d2 = rl_r76_patch_rx4(app_base + 0x01840970u, exp_m1, pat_m5);
    int d3 = rl_r76_patch_rx4(app_base + 0x01842f30u, exp_m2, pat_m5);
    int w1 = rl_r76_patch_rx4(app_base + 0x007a82dcu, exp_w1, pat_z0);
    int w2 = rl_r76_patch_rx4(app_base + 0x007a8332u, exp_w2, pat_z0);
    int wl = rl_r76_patch_rx4(app_base + 0x007a9f1eu, exp_wl, pat_z0);
    int tb = rl_r76_patch_rx4(app_base + 0x01958984u, exp_tb, pat_tb);
    int md_cnt = rl_r76_patch_mydial_assign_tbl(app_base), kd_cnt = 0, kk_cnt = 0;
    rl_r76_patch_keydial_assign_tbl(app_base, &kd_cnt, &kk_cnt);
    logf_("RL_R76_DIAL_PATCH: dt=%d md=%d map=(%d,%d) whl=(%d,%d,%d) tb=%d", d0, d1, d2, d3, w1, w2, wl, tb);
    logf_("RL_R76_ASSIGN_TBL: mydial=%d dial=%d key=%d", md_cnt, kd_cnt, kk_cnt);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R76_DIAL_H */
