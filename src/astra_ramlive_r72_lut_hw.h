#ifndef ASTRA_RAMLIVE_R72_LUT_HW_H
#define ASTRA_RAMLIVE_R72_LUT_HW_H

/*
 * astra_ramlive_r72_lut_hw.h —— R72 LIRO 硬件 3D LUT / 24-Coef 色彩引擎与 YAP 胶片颗粒底层驱动
 *
 * 这段代码证明什么：
 *   1. 在零修改机身 /usr 与 /setting 的前提下，通过 /dev/mem 校验 LIRO CC VTable A(7槽)/B(17槽) 与
 *      EC_Dir(72槽) 原厂基线，按需部署 3516B freestanding Thumb-2 钩子至 PA 0x04724000 并在 PA 0x04720000
 *      建立无锁 Ping-Pong SHM；zvp_cc_post 每帧检测 generation 变更自动置位 lut_write_flag=1 实时刷新取景；
 *   2. 完整合入 ZVE10-Plugin 最新黑白单色实时取景矩阵同步修复 (6bc357b)、负对比度 4v(1-v) 防起雾包络 (a0471cf)、
 *      休眠唤醒自动探活自愈 (ad84c77) 以及 YAP PA 0x044AAAA6 五档硬件胶片颗粒引擎。
 */

#ifdef ZVE10_RAMLIVE

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "astra_ramlive_r72_lut_blob.h"

#define RL_R72_YAP_BASE_PA    0x044AAAA6u
#define RL_R72_YAP_BLK_SZ     0x190u
#define RL_R72_CH_ALL4        0x0Fu
#define RL_R72_FLG_MAT_MUL    0x02u
#define RL_R72_FLG_DYN_CHR    0x04u

typedef struct { uint16_t apgain; uint8_t apc_mask[4]; uint8_t yld_base; } rl_r72_yap_cfg_t;

static const int16_t k_rl_r72_id_mat[9]  = { 1024, 0, 0, 0, 1024, 0, 0, 0, 1024 };
static const int16_t k_rl_r72_st_coef[8] = { -30, -45, -107, 11, 95, 90, 141, 89 };
static const int16_t k_rl_r72_dyn_d1[8]  = { -20, 21, -33, 26, 1, -22, -5, -3 };
static const int16_t k_rl_r72_dyn_d2[8]  = { -34, 22, -11, -18, 20, -33, 6, -11 };
static const int16_t k_rl_r72_dyn_ref[8] = { -59, -5, -76, 2, 129, 99, 121, 124 };
static const rl_r72_yap_cfg_t k_rl_r72_yap[5] = {
    { 100u, { 0x08u, 0x10u, 0x08u, 0x10u }, 144u }, { 140u, { 0x10u, 0x18u, 0x10u, 0x18u }, 156u },
    { 180u, { 0x14u, 0x20u, 0x14u, 0x20u }, 168u }, { 220u, { 0x18u, 0x24u, 0x18u, 0x24u }, 176u },
    { 256u, { 0x1Eu, 0x2Au, 0x1Eu, 0x2Au }, 192u },
};

static volatile int     g_rl_r72_hook_ok   = 0;
static volatile uint8_t g_rl_r72_cur_grain = 0u;

static inline uint32_t rl_r72_le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline int16_t  rl_r72_le16s(const uint8_t *p) { return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }
static inline int8_t   rl_r72_sext7(uint32_t v) { uint32_t b = v & 0x7Fu; return (b & 0x40u) ? (int8_t)(b | 0xFFFFFF80u) : (int8_t)b; }

static uint32_t rl_r72_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = ~0u;
    for (size_t i = 0u; i < len; ++i) {
        c ^= p[i];
        for (uint32_t j = 0u; j < 8u; ++j) c = (c >> 1) ^ ((0u - (c & 1u)) & 0xEDB88320u);
    }
    return ~c;
}

static int rl_r72_phys_wr_vfy(uint32_t pa, const void *buf, size_t len)
{
    if (rl_r38_phys_rw(pa, (void *)(uintptr_t)buf, len, 1) != 0) return -1;
    uint8_t stk[256], *rb = (len <= sizeof(stk)) ? stk : (uint8_t *)malloc(len);
    if (!rb) return -2;
    int ok = (rl_r38_phys_rw(pa, rb, len, 0) == 0 && memcmp(rb, buf, len) == 0) ? 0 : -3;
    if (rb != stk) free(rb);
    return ok;
}

static inline int rl_r72_phys_wr32(uint32_t pa, uint32_t v) { return rl_r72_phys_wr_vfy(pa, &v, 4u); }
static inline int rl_r72_phys_rd32(uint32_t pa, uint32_t *out) { return rl_r38_phys_rw(pa, out, 4u, 0); }

static int rl_r72_is_monochrome(const char *id, const int16_t pm[9])
{
    if (id && (strstr(id, "mono") || strstr(id, "sepia") || strstr(id, "-bw") || strstr(id, "_bw") || strstr(id, "-se"))) return 1;
    int32_t md = 0;
    for (int c = 0; c < 3; ++c) {
        int32_t r0 = pm[c], r1 = pm[3 + c], r2 = pm[6 + c];
        int32_t d0 = (r0 > r1) ? (r0 - r1) : (r1 - r0), d1 = (r0 > r2) ? (r0 - r2) : (r2 - r0), d2 = (r1 > r2) ? (r1 - r2) : (r2 - r1);
        if (d0 > md) md = d0; if (d1 > md) md = d1; if (d2 > md) md = d2;
    }
    return (md <= 48) ? 1 : 0;
}

static void rl_r72_fill_stock_bank(rl_r72_color_bank_t *b)
{
    memset(b, 0, sizeof(*b));
    b->ch_mask = RL_R72_CH_ALL4;
    b->flags   = RL_R72_FLG_MAT_MUL | RL_R72_FLG_DYN_CHR;
    memcpy(b->photo_mat3x3, k_rl_r72_id_mat, 18u);  memcpy(b->live_mat3x3, k_rl_r72_id_mat, 18u);
    memcpy(b->photo_coef8,  k_rl_r72_st_coef, 16u); memcpy(b->live_coef8,  k_rl_r72_st_coef, 16u);
    b->lut_blend_y = 32u; b->lut_blend_c = 32u; b->lut_mode_flag = 1u;
    memcpy(b->ec_rec_sub0.y, g_rl_r72_ec_sub0, 96u * 4u);
    memcpy(b->ec_rec_sub1.y, g_rl_r72_ec_sub1, 96u * 4u);
    for (uint32_t i = 0u; i < 9u; ++i) {
        b->ec_rec_sub0.exps[i] = (uint8_t)g_rl_r72_ec_sub0[96u + i];
        b->ec_rec_sub1.exps[i] = (uint8_t)g_rl_r72_ec_sub1[96u + i];
    }
    b->ec_rec_sub0.bit_depth = 12u; b->ec_rec_sub0.flag1 = 1u; b->ec_rec_sub0.flag2 = 1u;
    b->ec_rec_sub1.bit_depth = 12u; b->ec_rec_sub1.flag1 = 0u; b->ec_rec_sub1.flag2 = 1u;
    memcpy(b->dyn_d1, k_rl_r72_dyn_d1, 16u); memcpy(b->dyn_d2, k_rl_r72_dyn_d2, 16u);
    memcpy(b->dyn_ref_offset, k_rl_r72_dyn_ref, 16u);
    b->dyn_sat_mul_q10 = 1024u;
}

static void rl_r72_apply_curve_adj(uint32_t y[96], int8_t c_adj, int8_t h_adj, int8_t d_adj, uint8_t fade)
{
    if (!c_adj && !h_adj && !d_adj && !fade) return;
    double cw = (double)c_adj * 0.055, hw = (double)h_adj * 0.055, dw = (double)d_adj * 0.065, fl = (double)fade * 0.015;
    uint32_t prv = 0u;
    for (uint32_t i = 0u; i < 96u; ++i) {
        double u = (double)y[i] / 65500.0;
        if (u < 0.0) u = 0.0; else if (u > 1.0) u = 1.0;
        double v = u, sc = v * v * (3.0 - 2.0 * v);
        if (c_adj > 0)      v += (sc - v) * cw * 1.4;
        else if (c_adj < 0) v += (sc - v) * (4.0 * v * (1.0 - v)) * cw * 1.4;
        if (h_adj) v += (u * u) * (1.0 - u) * hw;
        if (d_adj) v += ((1.0 - u) * (1.0 - u)) * u * dw;
        if (fade)  v = fl + v * (1.0 - fl);
        if (v < 0.0) v = 0.0; else if (v > 1.0) v = 1.0;
        int32_t q = rl_r40_round(v * 65500.0);
        uint32_t uq = (uint32_t)(q < 0 ? 0 : (q > 65500 ? 65500 : q));
        if (i > 0u && uq < prv) uq = prv;
        y[i] = prv = uq;
    }
}

static int rl_r72_decode_zplook_entry(const uint8_t e[2604], int32_t ovr_str10, uint32_t gen, rl_r72_color_bank_t *b)
{
    if (rl_r72_crc32(e, 2600u) != rl_r72_le32(e + 2600u)) return -1;
    rl_r72_fill_stock_bank(b);
    b->generation = gen; b->ch_mask = rl_r72_le32(e + 112u); b->flags = rl_r72_le32(e + 116u);
    for (uint32_t i = 0u; i < 9u; ++i) {
        b->photo_mat3x3[i] = rl_r72_le16s(e + 120u + i * 2u); b->live_mat3x3[i] = rl_r72_le16s(e + 138u + i * 2u);
        b->ec_rec_sub0.exps[i] = e[2580u + i];                b->ec_rec_sub1.exps[i] = e[2589u + i];
    }
    for (uint32_t i = 0u; i < 8u; ++i) {
        b->photo_coef8[i] = rl_r72_le16s(e + 156u + i * 2u); b->live_coef8[i] = rl_r72_le16s(e + 172u + i * 2u);
    }
    b->lut_blend_y = e[188]; b->lut_blend_c = e[189]; b->lut_mode_flag = e[190]; b->reserved0 = e[191];
    for (uint32_t i = 0u; i < 405u; ++i) b->lut3d_hw[i] = rl_r72_le32(e + 192u + i * 4u);
    for (uint32_t i = 0u; i < 96u; ++i) {
        b->ec_rec_sub0.y[i] = rl_r72_le32(e + 1812u + i * 4u); b->ec_rec_sub1.y[i] = rl_r72_le32(e + 2196u + i * 4u);
    }
    if (rl_r72_is_monochrome((const char *)e, b->photo_mat3x3)) {
        memcpy(b->live_mat3x3, b->photo_mat3x3, 18u); memcpy(b->live_coef8, b->photo_coef8, 16u);
        b->flags &= ~RL_R72_FLG_DYN_CHR;
    } else if (b->ch_mask & 2u) {
        b->flags |= RL_R72_FLG_DYN_CHR;
    }
    int32_t str10 = (ovr_str10 > 0) ? ovr_str10 : (int32_t)e[109];
    if (str10 != 10) {
        double s = (double)str10 / 10.0;
        for (uint32_t i = 0u; i < 9u; ++i) {
            int32_t pm = rl_r40_round((double)k_rl_r72_id_mat[i] + ((double)b->photo_mat3x3[i] - (double)k_rl_r72_id_mat[i]) * s);
            int32_t lm = rl_r40_round((double)k_rl_r72_id_mat[i] + ((double)b->live_mat3x3[i]  - (double)k_rl_r72_id_mat[i]) * s);
            b->photo_mat3x3[i] = (int16_t)(pm < -4096 ? -4096 : (pm > 4096 ? 4096 : pm));
            b->live_mat3x3[i]  = (int16_t)(lm < -4096 ? -4096 : (lm > 4096 ? 4096 : lm));
        }
        for (uint32_t i = 0u; i < 8u; ++i) {
            int32_t pc = rl_r40_round((double)k_rl_r72_st_coef[i] + ((double)b->photo_coef8[i] - (double)k_rl_r72_st_coef[i]) * s);
            int32_t lc = rl_r40_round((double)k_rl_r72_st_coef[i] + ((double)b->live_coef8[i]  - (double)k_rl_r72_st_coef[i]) * s);
            int32_t lo = (i < 4u) ? -127 : 0;
            b->photo_coef8[i] = (int16_t)(pc < lo ? lo : (pc > 255 ? 255 : pc));
            b->live_coef8[i]  = (int16_t)(lc < lo ? lc : (lc > 255 ? 255 : lc));
        }
        for (uint32_t i = 0u; i < 405u; ++i) {
            uint32_t w = b->lut3d_hw[i];
            int32_t dy = rl_r40_round((double)rl_r72_sext7(w >> 16) * s);
            int32_t cb = rl_r40_round((double)rl_r72_sext7(w >> 8)  * s);
            int32_t cr = rl_r40_round((double)rl_r72_sext7(w)       * s);
            dy = dy < -64 ? -64 : (dy > 63 ? 63 : dy); cb = cb < -64 ? -64 : (cb > 63 ? 63 : cb); cr = cr < -64 ? -64 : (cr > 63 ? 63 : cr);
            b->lut3d_hw[i] = (((uint32_t)dy & 0x7Fu) << 16) | (((uint32_t)cb & 0x7Fu) << 8) | ((uint32_t)cr & 0x7Fu);
        }
        for (uint32_t i = 0u; i < 96u; ++i) {
            int32_t y0 = rl_r40_round((double)g_rl_r72_ec_sub0[i] + ((double)b->ec_rec_sub0.y[i] - (double)g_rl_r72_ec_sub0[i]) * s);
            int32_t y1 = rl_r40_round((double)g_rl_r72_ec_sub1[i] + ((double)b->ec_rec_sub1.y[i] - (double)g_rl_r72_ec_sub1[i]) * s);
            y0 = y0 < 0 ? 0 : (y0 > 65500 ? 65500 : y0); y1 = y1 < 0 ? 0 : (y1 > 65500 ? 65500 : y1);
            if (i > 0u && (uint32_t)y0 < b->ec_rec_sub0.y[i - 1u]) y0 = (int32_t)b->ec_rec_sub0.y[i - 1u];
            if (i > 0u && (uint32_t)y1 < b->ec_rec_sub1.y[i - 1u]) y1 = (int32_t)b->ec_rec_sub1.y[i - 1u];
            b->ec_rec_sub0.y[i] = (uint32_t)y0; b->ec_rec_sub1.y[i] = (uint32_t)y1;
        }
    }
    rl_r72_apply_curve_adj(b->ec_rec_sub0.y, (int8_t)e[104], (int8_t)e[106], (int8_t)e[107], e[108]);
    rl_r72_apply_curve_adj(b->ec_rec_sub1.y, (int8_t)e[104], (int8_t)e[106], (int8_t)e[107], e[108]);
    if (e[104] || e[106] || e[107] || e[108]) b->ch_mask |= 4u;
    return 0;
}

static int rl_r72_lut_hw_ensure_ready(void)
{
    rl_r72_color_hdr_t hdr;
    memcpy(&hdr, g_rl_r72_color_blob, sizeof(hdr));
    if (hdr.hdr_magic != RL_R72_COLOR_HDR_MAGIC || hdr.proto_ver != 1u) return -1;
    int all_stock = 1, all_hook = 1;
    for (uint32_t i = 0u; i < 7u; ++i) {
        uint32_t v = 0u;
        if (rl_r72_phys_rd32(RL_R72_VMA_TO_PA(g_rl_r72_cap_vas[i]), &v) != 0) return -2;
        if (v != g_rl_r72_cap_orig[i]) all_stock = 0;
        if (v != hdr.cap_thunks[i])    all_hook = 0;
        if (v != g_rl_r72_cap_orig[i] && v != hdr.cap_thunks[i]) return -3;
    }
    for (uint32_t i = 0u; i < 17u; ++i) {
        uint32_t v = 0u, th = hdr.live_thunks[g_rl_r72_live_hidx[i]];
        if (rl_r72_phys_rd32(RL_R72_VMA_TO_PA(g_rl_r72_live_vas[i]), &v) != 0) return -2;
        if (v != g_rl_r72_live_orig[i]) all_stock = 0;
        if (v != th)                    all_hook = 0;
        if (v != g_rl_r72_live_orig[i] && v != th) return -3;
    }
    if (all_hook) {
        uint32_t ch[2] = {0}, sh[2] = {0};
        if (rl_r38_phys_rw(RL_R72_COLOR_CODE_PA, ch, 8u, 0) == 0 && rl_r38_phys_rw(RL_R72_COLOR_SHM_PA, sh, 8u, 0) == 0 &&
            ch[0] == RL_R72_COLOR_HDR_MAGIC && sh[0] == RL_R72_COLOR_MAGIC) { g_rl_r72_hook_ok = 1; return 0; }
    }
    if (!all_stock) {
        for (uint32_t i = 0u; i < 7u; ++i)  (void)rl_r72_phys_wr32(RL_R72_VMA_TO_PA(g_rl_r72_cap_vas[i]), g_rl_r72_cap_orig[i]);
        for (uint32_t i = 0u; i < 17u; ++i) (void)rl_r72_phys_wr32(RL_R72_VMA_TO_PA(g_rl_r72_live_vas[i]), g_rl_r72_live_orig[i]);
    }
    for (uint32_t i = 0u; i < 72u; ++i) {
        uint32_t ev = 0u;
        if (rl_r72_phys_rd32(RL_R72_VMA_TO_PA(RL_R72_EC_DIR_VA + i * 4u), &ev) != 0) return -2;
        if (ev != g_rl_r72_ec_dir_orig[i]) {
            if (ev >= RL_R72_COLOR_SHM_VMA && ev < RL_R72_COLOR_SHM_VMA + 0x4000u)
                (void)rl_r72_phys_wr32(RL_R72_VMA_TO_PA(RL_R72_EC_DIR_VA + i * 4u), g_rl_r72_ec_dir_orig[i]);
            else return -4;
        }
    }
    if (rl_r72_phys_wr_vfy(RL_R72_COLOR_CODE_PA, g_rl_r72_color_blob, sizeof(g_rl_r72_color_blob)) != 0) return -5;
    rl_r72_color_shm_t *shm = (rl_r72_color_shm_t *)calloc(1u, sizeof(*shm));
    if (!shm) return -6;
    shm->proto_ver = 1u;
    memcpy(shm->orig_cap_fn,  g_rl_r72_cap_orig,  sizeof(shm->orig_cap_fn));
    memcpy(shm->orig_live_fn, g_rl_r72_live_unq,  sizeof(shm->orig_live_fn));
    memcpy(shm->orig_ec_dir,  g_rl_r72_ec_dir_orig, sizeof(shm->orig_ec_dir));
    rl_r72_fill_stock_bank(&shm->banks[0]); rl_r72_fill_stock_bank(&shm->banks[1]);
    int rc = rl_r72_phys_wr_vfy(RL_R72_COLOR_SHM_PA, shm, sizeof(*shm));
    free(shm);
    if (rc == 0) rc = rl_r72_phys_wr32(RL_R72_COLOR_SHM_PA, RL_R72_COLOR_MAGIC);
    for (uint32_t i = 0u; rc == 0 && i < 7u; ++i)  rc = rl_r72_phys_wr32(RL_R72_VMA_TO_PA(g_rl_r72_cap_vas[i]), hdr.cap_thunks[i]);
    for (uint32_t i = 0u; rc == 0 && i < 17u; ++i) rc = rl_r72_phys_wr32(RL_R72_VMA_TO_PA(g_rl_r72_live_vas[i]), hdr.live_thunks[g_rl_r72_live_hidx[i]]);
    g_rl_r72_hook_ok = (rc == 0) ? 1 : 0;
    logf_("RL_R72_LUT_HOOK_INSTALL: rc=%d code=0x%x shm=0x%x", rc, RL_R72_COLOR_CODE_PA, RL_R72_COLOR_SHM_PA);
    return rc;
}

static int rl_r72_lut_hw_publish_entry(const uint8_t e[2604], int32_t ovr_str10, int activate)
{
    if (!activate) return g_rl_r72_hook_ok ? rl_r72_phys_wr32(RL_R72_COLOR_SHM_PA + (uint32_t)offsetof(rl_r72_color_shm_t, mode), 0u) : 0;
    int rc = rl_r72_lut_hw_ensure_ready();
    if (rc != 0) return rc;
    uint32_t cur_b = 0u, cur_g = 0u;
    if (rl_r72_phys_rd32(RL_R72_COLOR_SHM_PA + (uint32_t)offsetof(rl_r72_color_shm_t, active_bank), &cur_b) != 0 ||
        rl_r72_phys_rd32(RL_R72_COLOR_SHM_PA + (uint32_t)offsetof(rl_r72_color_shm_t, generation),  &cur_g) != 0) return -2;
    uint32_t nxt_b = (cur_b ^ 1u) & 1u, nxt_g = cur_g + 1u;
    rl_r72_color_bank_t bank;
    if (rl_r72_decode_zplook_entry(e, ovr_str10, nxt_g, &bank) != 0) return -7;
    uint32_t bpa = RL_R72_COLOR_SHM_PA + (uint32_t)offsetof(rl_r72_color_shm_t, banks[0]) + nxt_b * (uint32_t)sizeof(bank);
    if (rl_r72_phys_wr_vfy(bpa, &bank, sizeof(bank)) != 0) return -8;
    if (rl_r72_phys_wr32(RL_R72_COLOR_SHM_PA + (uint32_t)offsetof(rl_r72_color_shm_t, active_bank), nxt_b) != 0) return -8;
    if (rl_r72_phys_wr32(RL_R72_COLOR_SHM_PA + (uint32_t)offsetof(rl_r72_color_shm_t, generation),  nxt_g) != 0) return -8;
    return rl_r72_phys_wr32(RL_R72_COLOR_SHM_PA + (uint32_t)offsetof(rl_r72_color_shm_t, mode), 1u);
}

static int rl_r72_apply_yap_grain(uint8_t lv)
{
    if (lv > 5u) lv = 0u;
    if (lv == 0u && g_rl_r72_cur_grain == 0u) return 0;
    uint8_t cur[RL_R72_YAP_BLK_SZ];
    if (rl_r38_phys_rw(RL_R72_YAP_BASE_PA, cur, sizeof(cur), 0) != 0) return -1;
    if (cur[0x26] != 1u || cur[0x27] != 1u || cur[0x2c] != 1u || cur[0x2d] != 1u ||
        cur[0xe4] != 8u || cur[0x110] != 0x40u || cur[0x13c] != 0xd5u || cur[0x15c] != 1u) return -2;
    uint8_t apg[22], apm[6] = {0,0,0,0,1,1}, cor0[22] = {2,0,2,0,2,0,3,0,4,0,4,0,5,0,6,0,8,0,12,0,12,0}, cor1[4] = {16,0,24,0}, acm[12], yld = 0x80u;
    uint16_t gv = (lv == 0u) ? 0x40u : k_rl_r72_yap[lv - 1u].apgain, av = (lv == 0u) ? 2u : 1u;
    for (int i = 0; i < 11; ++i) { apg[i * 2] = (uint8_t)gv; apg[i * 2 + 1] = (uint8_t)(gv >> 8); }
    for (int i = 0; i < 6;  ++i) { acm[i * 2] = (uint8_t)av; acm[i * 2 + 1] = 0u; }
    if (lv > 0u) {
        memcpy(apm, k_rl_r72_yap[lv - 1u].apc_mask, 4u);
        memset(cor0, 0, sizeof(cor0)); memset(cor1, 0, sizeof(cor1)); yld = k_rl_r72_yap[lv - 1u].yld_base;
    }
    const struct { uint32_t off; const void *p; size_t n; } ops[8] = {
        {0x000u, apg, 22u}, {0x028u, apm, 6u}, {0x03cu, cor0, 22u}, {0x06cu, cor1, 4u},
        {0x07cu, cor0, 22u}, {0x0a0u, cor1, 4u}, {0x0b4u, &yld, 1u}, {0x17au, acm, 12u}
    };
    for (int i = 0; i < 8; ++i)
        if (memcmp(cur + ops[i].off, ops[i].p, ops[i].n) != 0 && rl_r72_phys_wr_vfy(RL_R72_YAP_BASE_PA + ops[i].off, ops[i].p, ops[i].n) != 0) return -3;
    g_rl_r72_cur_grain = lv;
    return 0;
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R72_LUT_HW_H */
