#ifndef ASTRA_RAMLIVE_R40_CAL_H
#define ASTRA_RAMLIVE_R40_CAL_H

/*
 * astra_ramlive_r40_cal.h —— R72 纯 RAM 机背屏幕实时校色优化版 (同步 ZVE10-Plugin 0f9524b / a0471cf)
 *
 * 这段代码证明什么：
 *   1. 通过 /dev/mem 只读备份 ZV-E10 VPH PanelOut Slot0 (MTX=0x044be732+0x2a, LUT=0x044c0eec)
 *      与 av-cam.bin .data 段 16 对单位矩阵源模板，先行更新 Slot0 并置位 DIRTY_SLOT(0x0441bb6c)=0 /
 *      DIRTY_FLAG(0x0441bb68)=1，再按 memcmp 去重同步 16 组源模板，缩短与 VPH 主循环的竞态窗口；
 *   2. 新增 80ms settle_due_ms 单次短延迟写补刷机制与 (mtx_a[9] + lut_ch[0][1]) 双特征校验，防止 VPH
 *      并发清脏标记吞触发，且仅调节对比度/Gamma 时绝不漏检；负对比度引入 4v(1-v) 端区保护包络防黑位起雾；
 *   3. 全程零写入 /setting 与 /usr，零外部 libm 符号依赖，仅作用于机背 LCD，不影响成片与 HDMI。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum {
    RL_R40_CAL_OFF    = 0,
    RL_R40_CAL_D65    = 1,
    RL_R40_CAL_P3     = 2,
    RL_R40_CAL_COOL   = 3,
    RL_R40_CAL_HICON  = 4,
    RL_R40_CAL_LOWSAT = 5,
    RL_R40_CAL_COUNT  = 6
};

typedef struct { int8_t temp, tint, sat, contrast, gamma; } rl_r40_cal_prm_t;
typedef struct { uint16_t mtx_a[9]; uint16_t lut_ch[3][33]; } rl_r40_cal_hw_t;
typedef struct { uint32_t mtx_pa, lut_pa; } rl_r40_vph_pair_t;

static const rl_r40_cal_prm_t g_rl_r40_cal_presets[RL_R40_CAL_COUNT] = {
    {  0, 0,   0,  0, 0 }, /* 0: 原厂默认 */
    {  6, 2,   0,  2, 0 }, /* 1: D65 标准 */
    { 10, 3,   5,  4, 4 }, /* 2: 苹果 P3  */
    { -8, 0,   4,  6, 2 }, /* 3: 冷白监看 */
    {  2, 0,   6, 12, 5 }, /* 4: 户外高对比 */
    {  0, 0, -14,  2, 0 }, /* 5: 低饱和   */
};

static const rl_r40_vph_pair_t g_rl_r40_vph_srcs[16] = {
    {0x044BC9F4u,0x044B93C0u}, {0x044BCA64u,0x044BFE4Au}, {0x044BCAD4u,0x044BFF4Au}, {0x044BCB44u,0x044C004Au},
    {0x044BF364u,0x044B94C2u}, {0x044BF3D4u,0x044C014Au}, {0x044BFCFAu,0x044C024Au}, {0x044BFD6Au,0x044C034Au},
    {0x044BFDDAu,0x044C044Au}, {0x044C054Au,0x044C07EAu}, {0x044C05BAu,0x044B9726u}, {0x044BDE9Cu,0x044C08EAu},
    {0x044C062Au,0x044C09EAu}, {0x044C069Au,0x044C0AEAu}, {0x044C070Au,0x044C0BEAu}, {0x044C077Au,0x044C0CEAu},
};

static volatile uint32_t g_rl_r40_cal_preset    = RL_R40_CAL_OFF;
static volatile int32_t  g_rl_r40_cal_temp      = 0;
static volatile int32_t  g_rl_r40_cal_rc        = 0;
static volatile uint32_t g_rl_r40_settle_pend   = 0u;
static volatile uint64_t g_rl_r40_settle_due_ms = 0ULL;
static int               g_rl_r40_cal_cap       = 0;
static int               g_rl_r40_src_probed    = 0;
static int               g_rl_r40_was_active    = 0;
static int               g_rl_r40_src_patched   = 0;
static uint8_t           g_rl_r40_src_ok[16];
static rl_r40_cal_hw_t   g_rl_r40_slot0_orig;
static rl_r40_cal_hw_t   g_rl_r40_slot0_exp;
static rl_r40_cal_hw_t   g_rl_r40_src_orig[16];
static rl_r40_cal_hw_t   g_rl_r40_src_exp[16];

static inline int32_t rl_r40_clamp_p(int32_t v) { return v < -30 ? -30 : (v > 30 ? 30 : v); }
static inline int32_t rl_r40_round(double v) { return (v >= 0.0) ? (int32_t)(v + 0.5) : (int32_t)(v - 0.5); }

static double rl_r40_exp(double x)
{
    const double ln2 = 0.69314718055994530942;
    if (x < -20.0) return 0.0;
    if (x > 20.0) x = 20.0;
    int32_t k = rl_r40_round(x / ln2);
    double r = x - (double)k * ln2, term = 1.0, sum = 1.0;
    for (int n = 1; n <= 12; ++n) { term *= r / (double)n; sum += term; }
    while (k > 0) { sum *= 2.0; k--; }
    while (k < 0) { sum *= 0.5; k++; }
    return sum;
}

static double rl_r40_pow(double base, double ex)
{
    const double ln2 = 0.69314718055994530942;
    if (base <= 0.0) return 0.0;
    if (base == 1.0 || ex == 0.0) return 1.0;
    int32_t e = 0;
    while (base >= 1.4142135623730951) { base *= 0.5; e++; }
    while (base <  0.7071067811865475) { base *= 2.0; e--; }
    double u = (base - 1.0) / (base + 1.0), u2 = u * u, p = u, s = 0.0;
    for (int n = 1; n <= 15; n += 2) { s += p / (double)n; p *= u2; }
    return rl_r40_exp(ex * (2.0 * s + (double)e * ln2));
}

static void rl_r40_build_cal_hw(const rl_r40_cal_hw_t *base, rl_r40_cal_prm_t p, rl_r40_cal_hw_t *out)
{
    if (!p.temp && !p.tint && !p.sat && !p.contrast && !p.gamma) { *out = *base; return; }
    double g_exp = rl_r40_pow(2.0, -(double)p.gamma * 0.015);
    double ck = (double)p.contrast * 0.035;
    for (uint32_t ch = 0u; ch < 3u; ++ch) {
        uint16_t prev_q = 0u;
        for (uint32_t i = 0u; i < 33u; ++i) {
            double x = (double)(base->lut_ch[ch][i] & 2047u) / 2047.0;
            if (x < 0.0) x = 0.0; else if (x > 1.0) x = 1.0;
            double y = rl_r40_pow(x, g_exp);
            if (ck > 0.0) {
                y += ck * 4.0 * y * (1.0 - y) * (y - 0.5);
            } else if (ck < 0.0) {
                double s_cv = y * y * (3.0 - 2.0 * y);
                y += (s_cv - y) * (4.0 * y * (1.0 - y)) * ck * 1.4;
            }
            if (y < 0.0) y = 0.0; else if (y > 1.0) y = 1.0;
            int32_t q = rl_r40_round(y * 2047.0);
            uint16_t uq = (uint16_t)(q < 0 ? 0 : (q > 2047 ? 2047 : q));
            if (i > 0u && uq < prev_q) uq = prev_q;
            out->lut_ch[ch][i] = uq;
            prev_q = uq;
        }
    }
    double wr = 1.0 + (double)p.temp * 0.011 + (double)p.tint * 0.004;
    double wg = 1.0 - (double)p.tint * 0.010;
    double wb = 1.0 - (double)p.temp * 0.011 + (double)p.tint * 0.004;
    if (wr < 0.25) wr = 0.25; if (wg < 0.25) wg = 0.25; if (wb < 0.25) wb = 0.25;
    double ln = 0.299 * wr + 0.587 * wg + 0.114 * wb;
    if (ln > 0.01) { wr /= ln; wg /= ln; wb /= ln; }
    double sat = 1.0 + (double)p.sat * 0.025;
    const double lw[3] = {0.299, 0.587, 0.114}, gn[3] = {wr, wg, wb};
    double ur[3][3], or_m[3][3];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            ur[r][c] = gn[r] * ((1.0 - sat) * lw[c] + (r == c ? sat : 0.0));
            uint16_t raw = base->mtx_a[c * 3 + r] & 0x7FFu;
            int32_t sv = (raw & 0x400u) ? ((int32_t)raw - 2048) : (int32_t)raw;
            or_m[r][c] = (double)sv / 512.0;
        }
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            double acc = ur[r][0] * or_m[0][c] + ur[r][1] * or_m[1][c] + ur[r][2] * or_m[2][c];
            int32_t q = rl_r40_round(acc * 512.0);
            if (q < -1024) q = -1024; else if (q > 1023) q = 1023;
            out->mtx_a[c * 3 + r] = (uint16_t)((uint32_t)q & 0x7FFu);
        }
    }
}

static int rl_r40_cal_rw_at(uint32_t mtx_pa, uint32_t lut_pa, rl_r40_cal_hw_t *p, int wr)
{
    if (rl_r38_phys_rw(mtx_pa + 0x2Au, p->mtx_a, 18u, wr) != 0) return -1;
    for (uint32_t ch = 0u; ch < 3u; ++ch)
        if (rl_r38_phys_rw(lut_pa + ch * 0x50u, p->lut_ch[ch], 66u, wr) != 0) return -1;
    return 0;
}

static int rl_r40_trigger_slot0(const rl_r40_cal_hw_t *exp)
{
    int rc = rl_r40_cal_rw_at(0x044BE732u, 0x044C0EECu, (rl_r40_cal_hw_t *)(uintptr_t)exp, 1);
    if (rc == 0) {
        uint32_t slot = 0u; uint8_t dirty = 1u;
        (void)rl_r38_phys_rw(0x0441BB6Cu, &slot, 4u, 1);
        (void)rl_r38_phys_rw(0x0441BB68u, &dirty, 1u, 1);
    }
    return rc;
}

static int rl_r40_cal_ensure_factory(void)
{
    if (!g_rl_r40_cal_cap) {
        rl_r40_cal_hw_t s0;
        if (rl_r40_cal_rw_at(0x044BE732u, 0x044C0EECu, &s0, 0) != 0 ||
            s0.lut_ch[0][32] < 1024u || s0.lut_ch[1][32] < 1024u || s0.lut_ch[2][32] < 1024u) return -2;
        g_rl_r40_slot0_orig = s0;
        g_rl_r40_cal_cap = 1;
    }
    if (!g_rl_r40_src_probed) {
        uint32_t ok_n = 0u;
        for (uint32_t i = 0u; i < 16u; ++i) {
            rl_r40_cal_hw_t sn;
            int id_ok = (rl_r40_cal_rw_at(g_rl_r40_vph_srcs[i].mtx_pa, g_rl_r40_vph_srcs[i].lut_pa, &sn, 0) == 0);
            for (int k = 0; id_ok && k < 9; ++k) if (sn.mtx_a[k] != ((k % 4 == 0) ? 512u : 0u)) id_ok = 0;
            for (int c = 0; id_ok && c < 3; ++c)
                if (sn.lut_ch[c][0] != 0u || sn.lut_ch[c][16] == 0u || sn.lut_ch[c][32] < 1024u) id_ok = 0;
            g_rl_r40_src_ok[i] = (uint8_t)id_ok;
            if (id_ok) { g_rl_r40_src_orig[i] = sn; g_rl_r40_src_exp[i] = sn; ok_n++; }
        }
        if (ok_n > 0u) g_rl_r40_src_probed = 1;
        logf_("RL_R40_CAL_CAPTURE: slot0_ok=1 vph_srcs=%u/16", ok_n);
    }
    return 0;
}

static int rl_r40_cal_apply_now(void)
{
    uint32_t idx = __atomic_load_n(&g_rl_r40_cal_preset, __ATOMIC_ACQUIRE);
    int32_t  t_adj = __atomic_load_n(&g_rl_r40_cal_temp, __ATOMIC_ACQUIRE);
    int active = (idx != RL_R40_CAL_OFF || t_adj != 0);
    if (!active && !g_rl_r40_was_active) return 0;
    int rc = rl_r40_cal_ensure_factory();
    if (rc != 0) { __atomic_store_n(&g_rl_r40_cal_rc, rc, __ATOMIC_RELEASE); return rc; }

    rl_r40_cal_prm_t p = g_rl_r40_cal_presets[(idx < RL_R40_CAL_COUNT) ? idx : 0u];
    p.temp = (int8_t)rl_r40_clamp_p((int32_t)p.temp + t_adj);

    uint32_t sel = 16u;
    (void)rl_r38_phys_rw(0x0441FD50u, &sel, 4u, 0);
    const rl_r40_cal_hw_t *base = (sel < 16u && g_rl_r40_src_ok[sel]) ? &g_rl_r40_src_orig[sel] : &g_rl_r40_slot0_orig;
    if (active) rl_r40_build_cal_hw(base, p, &g_rl_r40_slot0_exp);
    else        g_rl_r40_slot0_exp = *base;

    /* 1. 先更新 Slot0 并触发脏标记，缩短与 VPH 主循环的竞态窗口 */
    rc = rl_r40_trigger_slot0(&g_rl_r40_slot0_exp);

    /* 2. 再按 memcmp 去重同步 16 组源模板 */
    uint32_t ok_src = 0u;
    for (uint32_t i = 0u; i < 16u; ++i) {
        if (!g_rl_r40_src_ok[i]) continue;
        rl_r40_cal_hw_t pay;
        if (active) rl_r40_build_cal_hw(&g_rl_r40_src_orig[i], p, &pay);
        else        pay = g_rl_r40_src_orig[i];
        if (g_rl_r40_was_active && g_rl_r40_src_patched == active &&
            memcmp(&g_rl_r40_src_exp[i], &pay, sizeof(pay)) == 0) {
            ok_src++;
            continue;
        }
        if (rl_r40_cal_rw_at(g_rl_r40_vph_srcs[i].mtx_pa, g_rl_r40_vph_srcs[i].lut_pa, &pay, 1) == 0) {
            g_rl_r40_src_exp[i] = pay;
            ok_src++;
        }
    }
    g_rl_r40_src_patched = (active && ok_src > 0u) ? 1 : 0;
    if (rc == 0) {
        g_rl_r40_was_active = active;
        __atomic_store_n(&g_rl_r40_settle_due_ms, g5_msec_now() + 80ULL, __ATOMIC_RELAXED);
        __atomic_store_n(&g_rl_r40_settle_pend, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_rl_r40_cal_rc, rc, __ATOMIC_RELEASE);
    logf_("RL_R40_CAL_APPLY: preset=%u temp_adj=%d active=%d sel=%u srcs=%u rc=%d",
          idx, (int)t_adj, active, sel, ok_src, rc);
    return rc;
}

static inline int rl_r40_slot0_matches_exp(const uint16_t mtx[9], uint16_t pt1)
{
    if (memcmp(mtx, g_rl_r40_slot0_exp.mtx_a, 18u) == 0 && pt1 == g_rl_r40_slot0_exp.lut_ch[0][1]) return 1;
    if (g_rl_r40_src_patched) {
        for (uint32_t i = 0u; i < 16u; ++i)
            if (g_rl_r40_src_ok[i] && memcmp(mtx, g_rl_r40_src_exp[i].mtx_a, 18u) == 0 &&
                pt1 == g_rl_r40_src_exp[i].lut_ch[0][1]) return 1;
    }
    return 0;
}

static inline void rl_r40_cal_tick(uint32_t done_cnt)
{
    if (__atomic_load_n(&g_rl_r40_settle_pend, __ATOMIC_ACQUIRE) != 0u &&
        g5_msec_now() >= __atomic_load_n(&g_rl_r40_settle_due_ms, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g_rl_r40_settle_pend, 0u, __ATOMIC_RELEASE);
        (void)rl_r40_trigger_slot0(&g_rl_r40_slot0_exp);
    }
    if ((done_cnt & 63u) != 0u || !g_rl_r40_was_active) return;
    if (__atomic_load_n(&g_rl_r40_cal_preset, __ATOMIC_ACQUIRE) == RL_R40_CAL_OFF &&
        __atomic_load_n(&g_rl_r40_cal_temp, __ATOMIC_ACQUIRE) == 0) return;
    uint16_t cur[9] = {0}, pt1 = 0u;
    if (rl_r38_phys_rw(0x044BE75Cu, cur, 18u, 0) == 0 &&
        rl_r38_phys_rw(0x044C0EEEu, &pt1, 2u, 0) == 0 &&
        !rl_r40_slot0_matches_exp(cur, pt1)) {
        (void)rl_r40_cal_apply_now();
    }
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R40_CAL_H */
