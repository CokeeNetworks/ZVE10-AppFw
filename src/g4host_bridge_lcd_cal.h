#ifndef G4HOST_BRIDGE_LCD_CAL_H
#define G4HOST_BRIDGE_LCD_CAL_H

/* =========================================================================
 * g4host_bridge_lcd_cal.h —— 机背 LCD VPH Slot0 实时硬件校色引擎
 *
 * 核心机制：
 *   1. 通过 /dev/mem 只读备份 ZV-E10 VPH PanelOut Slot0 (MTX=0x044be732+0x2a, LUT=0x044c0eec)
 *      与 av-cam.bin .data 段 16 组单位矩阵源模板；先更新 Slot0 并置位 DIRTY_SLOT(0x0441bb6c)=0 /
 *      DIRTY_FLAG(0x0441bb68)=1，再按 memcmp 去重同步 16 组源模板；
 *   2. 支持 80ms 短延迟补刷与每 64 帧 Slot0 双特征自愈 (MTX[9] + LUT[0][1])；
 *   3. 零 <math.h> / libm 依赖，仅作用于机背 LCD，不影响 HDMI 与照片/视频成片。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <pthread.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    G4CAL_PRESET_OFF    = 0,
    G4CAL_PRESET_D65    = 1,
    G4CAL_PRESET_P3     = 2,
    G4CAL_PRESET_COOL   = 3,
    G4CAL_PRESET_HICON  = 4,
    G4CAL_PRESET_LOWSAT = 5,
    G4CAL_PRESET_COUNT  = 6
};

enum {
    G4CAL_GAMMA_ASSIST_OFF      = 0,
    G4CAL_GAMMA_ASSIST_SLOG2    = 1, /* S-Log2 -> 709(800%) */
    G4CAL_GAMMA_ASSIST_SLOG3    = 2, /* S-Log3 -> 709(800%) */
    G4CAL_GAMMA_ASSIST_HLG_2020 = 3, /* HLG(BT.2020) */
    G4CAL_GAMMA_ASSIST_HLG_709  = 4, /* HLG(709) */
    G4CAL_GAMMA_ASSIST_COUNT    = 5
};

#define G4CAL_PA_SLOT0_MTX   0x044BE732u
#define G4CAL_PA_SLOT0_LUT   0x044C0EECu
#define G4CAL_PA_DIRTY_FLAG  0x0441BB68u
#define G4CAL_PA_DIRTY_SLOT  0x0441BB6Cu
#define G4CAL_PA_ACTIVE_SEL  0x0441FD50u

typedef struct {
    int8_t temp;
    int8_t tint;
    int8_t sat;
    int8_t contrast;
    int8_t gamma;
} g4cal_prm_t;

typedef struct {
    uint16_t mtx_a[9];
    uint16_t lut_ch[3][33];
} g4cal_hw_t;

typedef struct {
    uint32_t mtx_pa;
    uint32_t lut_pa;
} g4cal_vph_pair_t;

typedef struct {
    int (*phys_read)(void *ud, uint32_t paddr, void *out, size_t len);
    int (*phys_write_verify)(void *ud, uint32_t paddr, const void *data, size_t len);
} g4cal_phys_ops_t;

static const g4cal_prm_t g4cal_presets[G4CAL_PRESET_COUNT] = {
    {  0, 0,   0,  0, 0 }, /* 0: 原厂默认 */
    {  6, 2,   0,  2, 0 }, /* 1: D65 标准 */
    { 10, 3,   5,  4, 4 }, /* 2: P3 暖艳 */
    { -8, 0,   4,  6, 2 }, /* 3: 冷白监看 */
    {  2, 0,   6, 12, 5 }, /* 4: 户外高对比 */
    {  0, 0, -14,  2, 0 }, /* 5: 低饱和 */
};

static const g4cal_vph_pair_t g4cal_vph_srcs[16] = {
    {0x044BC9F4u, 0x044B93C0u}, {0x044BCA64u, 0x044BFE4Au},
    {0x044BCAD4u, 0x044BFF4Au}, {0x044BCB44u, 0x044C004Au},
    {0x044BF364u, 0x044B94C2u}, {0x044BF3D4u, 0x044C014Au},
    {0x044BFCFAu, 0x044C024Au}, {0x044BFD6Au, 0x044C034Au},
    {0x044BFDDAu, 0x044C044Au}, {0x044C054Au, 0x044C07EAu},
    {0x044C05BAu, 0x044B9726u}, {0x044BDE9Cu, 0x044C08EAu},
    {0x044C062Au, 0x044C09EAu}, {0x044C069Au, 0x044C0AEAu},
    {0x044C070Au, 0x044C0BEAu}, {0x044C077Au, 0x044C0CEAu},
};

static g4cal_phys_ops_t  g4cal_custom_ops   = { NULL, NULL };
static void             *g4cal_custom_ud    = NULL;
static volatile uint32_t g4cal_preset_idx   = G4CAL_PRESET_OFF;
static volatile int32_t  g4cal_temp_adj     = 0;
static volatile uint32_t g4cal_gamma_assist_mode = G4CAL_GAMMA_ASSIST_OFF;
static volatile int32_t  g4cal_last_rc      = 0;
static volatile uint32_t g4cal_settle_pend  = 0u;
static volatile uint64_t g4cal_settle_due   = 0ULL;
static volatile uint32_t g4cal_resume_pend  = 0u;
static int               g4cal_cap_done     = 0;
static int               g4cal_src_probed   = 0;
static int               g4cal_was_active   = 0;
static volatile int      g4cal_src_patched  = 0;
static uint8_t           g4cal_src_ok[16];
static g4cal_hw_t        g4cal_slot0_orig;
static g4cal_hw_t        g4cal_slot0_exp;
static g4cal_hw_t        g4cal_src_orig[16];
static g4cal_hw_t        g4cal_src_exp[16];

static inline int32_t g4cal_clamp_temp(int32_t v)
{
    return (v < -30) ? -30 : ((v > 30) ? 30 : v);
}

static inline uint32_t g4cal_clamp_preset(uint32_t idx)
{
    return (idx < G4CAL_PRESET_COUNT) ? idx : G4CAL_PRESET_OFF;
}

static inline uint32_t g4cal_clamp_gamma_assist(uint32_t mode)
{
    return (mode < G4CAL_GAMMA_ASSIST_COUNT) ? mode : G4CAL_GAMMA_ASSIST_OFF;
}

static inline int32_t g4cal_round(double v)
{
    return (v >= 0.0) ? (int32_t)(v + 0.5) : (int32_t)(v - 0.5);
}

static inline double g4cal_exp(double x)
{
    const double ln2 = 0.69314718055994530942;
    if (x < -20.0) return 0.0;
    if (x > 20.0)  x = 20.0;
    int32_t k = g4cal_round(x / ln2);
    double r = x - (double)k * ln2, term = 1.0, sum = 1.0;
    for (int n = 1; n <= 12; ++n) {
        term *= r / (double)n;
        sum += term;
    }
    while (k > 0) { sum *= 2.0; k--; }
    while (k < 0) { sum *= 0.5; k++; }
    return sum;
}

static inline double g4cal_pow(double base, double ex)
{
    const double ln2 = 0.69314718055994530942;
    if (base <= 0.0) return 0.0;
    if (base == 1.0 || ex == 0.0) return 1.0;
    int32_t e = 0;
    while (base >= 1.4142135623730951) { base *= 0.5; e++; }
    while (base <  0.7071067811865475) { base *= 2.0; e--; }
    double u = (base - 1.0) / (base + 1.0), u2 = u * u, p = u, s = 0.0;
    for (int n = 1; n <= 15; n += 2) {
        s += p / (double)n;
        p *= u2;
    }
    return g4cal_exp(ex * (2.0 * s + (double)e * ln2));
}

static inline double g4cal_rec709_oetf(double l709)
{
    if (l709 <= 0.0) return 0.0;
    if (l709 >= 1.0) return 1.0;
    if (l709 < 0.018) return 4.5 * l709;
    double v = 1.099 * g4cal_pow(l709, 0.45) - 0.099;
    return (v < 0.0) ? 0.0 : ((v > 1.0) ? 1.0 : v);
}

/* C1 连续软拐点映射: [0, 0.45] 保持 1:1 线性曝光 (18% 灰 -> 41% IRE)，
 * (0.45, max_l] 平滑滚降至 1.0 (S-Log 90% 白 -> 84.1% IRE, 800% 峰值 -> 100% IRE) */
static inline double g4cal_soft_knee_709(double l_scene, double max_l)
{
    const double knee = 0.45;
    if (l_scene <= 0.0) return 0.0;
    if (l_scene <= knee) return l_scene;
    if (l_scene >= max_l) return 1.0;
    double d_max = max_l - knee;
    double a = (1.0 / (1.0 - knee)) - (1.0 / d_max);
    double d = l_scene - knee;
    double y = knee + d / (1.0 + a * d);
    return (y > 1.0) ? 1.0 : y;
}

static inline double g4cal_gamma_assist_curve(uint32_t mode, double u)
{
    if (u <= 0.0) return 0.0;
    if (u >= 1.0) return 1.0;
    if (mode == G4CAL_GAMMA_ASSIST_SLOG2) {
        /* Sony S-Log2 White Paper (u 为限幅 YUV->RGB 后的 IRE 域 0..1: 0% 黑=3.0% IRE, 100% IRE=627.8% 反射率) */
        double l = 0.0;
        if (u >= 0.030001222851889303) {
            l = (g4cal_pow(10.0, (u - 0.646596) / 0.432699) - 0.037584) / 1.0385;
        } else {
            l = (u - 0.030001222851889303) / (3.53881278538813 * 1.0385);
        }
        return g4cal_rec709_oetf(g4cal_soft_knee_709(l, 6.278));
    }
    if (mode == G4CAL_GAMMA_ASSIST_SLOG3) {
        /* Sony S-Log3 Technical Summary: 10-bit CV = 64 + 876*u (黑=95, 18%灰=420, 90%白=598, 800%=866) */
        double c10 = 64.0 + u * 876.0;
        double l = 0.0;
        if (c10 >= 171.2102946929) {
            l = g4cal_pow(10.0, (c10 - 420.0) / 261.5) * 0.19 - 0.01;
        } else {
            l = (c10 - 95.0) * 0.01125 / (171.2102946929 - 95.0);
        }
        return g4cal_rec709_oetf(g4cal_soft_knee_709(l, 8.0));
    }
    if (mode == G4CAL_GAMMA_ASSIST_HLG_2020 || mode == G4CAL_GAMMA_ASSIST_HLG_709) {
        /* ITU-R BT.2100 / BT.2408 HLG 逆 OETF (38% IRE = 18% 灰, 75% IRE = SDR 参考白) */
        const double a = 0.17883277;
        const double b = 0.28466892;
        const double c = 0.55991073;
        double e = (u <= 0.5) ? (u * u / 3.0) : ((g4cal_exp((u - c) / a) + b) / 12.0);
        return g4cal_rec709_oetf(g4cal_soft_knee_709(e * 3.75, 3.75));
    }
    return u;
}

static inline double g4cal_interp_base_lut(const uint16_t lut[33], double v)
{
    if (v <= 0.0) return (double)(lut[0] & 2047u) / 2047.0;
    if (v >= 1.0) return (double)(lut[32] & 2047u) / 2047.0;
    double pos = v * 32.0;
    uint32_t k0 = (pos >= 32.0) ? 32u : (uint32_t)pos;
    uint32_t k1 = (k0 < 32u) ? (k0 + 1u) : 32u;
    double frac = pos - (double)k0;
    double b0 = (double)(lut[k0] & 2047u);
    double b1 = (double)(lut[k1] & 2047u);
    double x = (b0 + (b1 - b0) * frac) / 2047.0;
    return (x < 0.0) ? 0.0 : ((x > 1.0) ? 1.0 : x);
}

static inline void g4cal_build_hw_ex(
    const g4cal_hw_t *base, g4cal_prm_t p, uint32_t assist_mode, g4cal_hw_t *out)
{
    if (!base || !out) {
        return;
    }
    uint32_t am = g4cal_clamp_gamma_assist(assist_mode);
    int has_prm = (p.temp != 0 || p.tint != 0 || p.sat != 0 || p.contrast != 0 || p.gamma != 0);
    if (!has_prm && am == G4CAL_GAMMA_ASSIST_OFF) {
        *out = *base;
        return;
    }
    double g_exp = (p.gamma != 0) ? g4cal_pow(2.0, -(double)p.gamma * 0.015) : 1.0;
    double ck = (double)p.contrast * 0.035;
    for (uint32_t ch = 0u; ch < 3u; ++ch) {
        uint16_t prev_q = 0u;
        for (uint32_t i = 0u; i < 33u; ++i) {
            double x;
            if (am == G4CAL_GAMMA_ASSIST_OFF) {
                x = (double)(base->lut_ch[ch][i] & 2047u) / 2047.0;
                if (x < 0.0) x = 0.0;
                else if (x > 1.0) x = 1.0;
            } else {
                double u = (double)i / 32.0;
                double v = g4cal_gamma_assist_curve(am, u);
                x = g4cal_interp_base_lut(base->lut_ch[ch], v);
            }
            double y = (p.gamma != 0) ? g4cal_pow(x, g_exp) : x;
            if (ck > 0.0) {
                y += ck * 4.0 * y * (1.0 - y) * (y - 0.5);
            } else if (ck < 0.0) {
                double s_cv = y * y * (3.0 - 2.0 * y);
                y += (s_cv - y) * (4.0 * y * (1.0 - y)) * ck * 1.4;
            }
            if (y < 0.0) y = 0.0;
            else if (y > 1.0) y = 1.0;
            int32_t q = g4cal_round(y * 2047.0);
            uint16_t uq = (uint16_t)(q < 0 ? 0 : (q > 2047 ? 2047 : q));
            if (i > 0u && uq < prev_q) uq = prev_q;
            out->lut_ch[ch][i] = uq;
            prev_q = uq;
        }
    }
    double wr = 1.0 + (double)p.temp * 0.011 + (double)p.tint * 0.004;
    double wg = 1.0 - (double)p.tint * 0.010;
    double wb = 1.0 - (double)p.temp * 0.011 + (double)p.tint * 0.004;
    if (wr < 0.25) wr = 0.25;
    if (wg < 0.25) wg = 0.25;
    if (wb < 0.25) wb = 0.25;
    double ln = 0.299 * wr + 0.587 * wg + 0.114 * wb;
    if (ln > 0.01) { wr /= ln; wg /= ln; wb /= ln; }
    double sat = 1.0 + (double)p.sat * 0.025;
    const double lw[3] = { 0.299, 0.587, 0.114 };
    const double gn[3] = { wr, wg, wb };
    double ur[3][3], gm[3][3], ug[3][3], or_m[3][3];
    /* 宽色域 -> Rec.709 监看矩阵 (每行严格归一 row_sum=1.0000，确保中性灰白点零偏色且适配 S1.9 [-2.0,+1.998] 硬件位宽) */
    static const double k_gamut_mtx[G4CAL_GAMMA_ASSIST_COUNT][3][3] = {
        { {  1.00,  0.00,  0.00 }, {  0.00,  1.00,  0.00 }, {  0.00,  0.00,  1.00 } }, /* OFF */
        { {  1.38, -0.31, -0.07 }, { -0.12,  1.25, -0.13 }, { -0.03, -0.27,  1.30 } }, /* S-Gamut -> 709 */
        { {  1.34, -0.28, -0.06 }, { -0.10,  1.23, -0.13 }, { -0.03, -0.22,  1.25 } }, /* S-Gamut3.Cine -> 709 */
        { {  1.36, -0.30, -0.06 }, { -0.08,  1.16, -0.08 }, { -0.01, -0.07,  1.08 } }, /* BT.2020 -> 709 */
        { {  1.00,  0.00,  0.00 }, {  0.00,  1.00,  0.00 }, {  0.00,  0.00,  1.00 } }, /* HLG(709) */
    };
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            ur[r][c] = gn[r] * ((1.0 - sat) * lw[c] + (r == c ? sat : 0.0));
            gm[r][c] = k_gamut_mtx[am][r][c];
            uint16_t raw = base->mtx_a[c * 3 + r] & 0x7FFu;
            int32_t sv = (raw & 0x400u) ? ((int32_t)raw - 2048) : (int32_t)raw;
            or_m[r][c] = (double)sv / 512.0;
        }
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            ug[r][c] = ur[r][0] * gm[0][c] + ur[r][1] * gm[1][c] + ur[r][2] * gm[2][c];
        }
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            double acc = ug[r][0] * or_m[0][c] + ug[r][1] * or_m[1][c] + ug[r][2] * or_m[2][c];
            int32_t q = g4cal_round(acc * 512.0);
            if (q < -1024) q = -1024;
            else if (q > 1023) q = 1023;
            out->mtx_a[c * 3 + r] = (uint16_t)((uint32_t)q & 0x7FFu);
        }
    }
}

static inline void g4cal_build_hw(const g4cal_hw_t *base, g4cal_prm_t p, g4cal_hw_t *out)
{
    g4cal_build_hw_ex(base, p, G4CAL_GAMMA_ASSIST_OFF, out);
}

static inline void g4cal_set_phys_ops(const g4cal_phys_ops_t *ops, void *ud)
{
    if (ops != NULL && ops->phys_read != NULL && ops->phys_write_verify != NULL) {
        g4cal_custom_ops = *ops;
        g4cal_custom_ud  = ud;
    } else {
        g4cal_custom_ops.phys_read = NULL;
        g4cal_custom_ops.phys_write_verify = NULL;
        g4cal_custom_ud = NULL;
    }
}

static inline void g4cal_reset_for_test(void)
{
    g4cal_set_phys_ops(NULL, NULL);
    __atomic_store_n(&g4cal_preset_idx, G4CAL_PRESET_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_temp_adj, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_gamma_assist_mode, G4CAL_GAMMA_ASSIST_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_last_rc, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_settle_pend, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_settle_due, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_resume_pend, 0u, __ATOMIC_RELEASE);
    g4cal_cap_done    = 0;
    g4cal_src_probed  = 0;
    g4cal_was_active  = 0;
    __atomic_store_n(&g4cal_src_patched, 0, __ATOMIC_RELEASE);
    memset(g4cal_src_ok, 0, sizeof(g4cal_src_ok));
    memset(&g4cal_slot0_orig, 0, sizeof(g4cal_slot0_orig));
    memset(&g4cal_slot0_exp, 0, sizeof(g4cal_slot0_exp));
    memset(g4cal_src_orig, 0, sizeof(g4cal_src_orig));
    memset(g4cal_src_exp, 0, sizeof(g4cal_src_exp));
}

static inline void g4cal_set_config(uint32_t preset, int32_t temp_adj)
{
    __atomic_store_n(&g4cal_preset_idx, g4cal_clamp_preset(preset), __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_temp_adj,   g4cal_clamp_temp(temp_adj), __ATOMIC_RELEASE);
}

static inline void g4cal_set_gamma_assist_mode(uint32_t mode)
{
    __atomic_store_n(&g4cal_gamma_assist_mode, g4cal_clamp_gamma_assist(mode), __ATOMIC_RELEASE);
}

static inline uint32_t g4cal_get_gamma_assist_mode(void)
{
    return g4cal_clamp_gamma_assist(__atomic_load_n(&g4cal_gamma_assist_mode, __ATOMIC_ACQUIRE));
}

/* WBI 唤醒后清掉 16 个 VPH 源槽缓存标志并预约首帧立即全量回写，防止 RT-OS 复位源表后校准失效 */
static inline void g4cal_request_resume(void)
{
    __atomic_store_n(&g4cal_src_patched, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_resume_pend, 1u, __ATOMIC_RELEASE);
}

static inline int g4cal_phys_rw(uint32_t pa, void *buf, size_t len, int wr)
{
    if (g4cal_custom_ops.phys_read != NULL && g4cal_custom_ops.phys_write_verify != NULL) {
        return wr ? g4cal_custom_ops.phys_write_verify(g4cal_custom_ud, pa, buf, len)
                  : g4cal_custom_ops.phys_read(g4cal_custom_ud, pa, buf, len);
    }
    int rc;
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    rc = wr ? g4liro_phys_write_verify_locked(pa, buf, len)
            : g4liro_phys_read_locked(pa, buf, len);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

static inline int g4cal_rw_at(uint32_t mtx_pa, uint32_t lut_pa, g4cal_hw_t *p, int wr)
{
    if (g4cal_phys_rw(mtx_pa + 0x2Au, p->mtx_a, 18u, wr) != 0) {
        return -1;
    }
    for (uint32_t ch = 0u; ch < 3u; ++ch) {
        if (g4cal_phys_rw(lut_pa + ch * 0x50u, p->lut_ch[ch], 66u, wr) != 0) {
            return -1;
        }
    }
    return 0;
}

static inline int g4cal_trigger_slot0(const g4cal_hw_t *exp)
{
    int rc = g4cal_rw_at(G4CAL_PA_SLOT0_MTX, G4CAL_PA_SLOT0_LUT, (g4cal_hw_t *)(uintptr_t)exp, 1);
    if (rc == 0) {
        uint32_t slot = 0u;
        uint8_t dirty = 1u;
        (void)g4cal_phys_rw(G4CAL_PA_DIRTY_SLOT, &slot,  4u, 1);
        (void)g4cal_phys_rw(G4CAL_PA_DIRTY_FLAG, &dirty, 1u, 1);
    }
    return rc;
}

static inline int g4cal_ensure_factory(void)
{
    if (!g4cal_cap_done) {
        g4cal_hw_t s0;
        if (g4cal_rw_at(G4CAL_PA_SLOT0_MTX, G4CAL_PA_SLOT0_LUT, &s0, 0) != 0 ||
            s0.lut_ch[0][32] < 1024u || s0.lut_ch[1][32] < 1024u || s0.lut_ch[2][32] < 1024u) {
            return -2;
        }
        g4cal_slot0_orig = s0;
        g4cal_cap_done = 1;
    }
    if (!g4cal_src_probed) {
        uint32_t ok_n = 0u;
        for (uint32_t i = 0u; i < 16u; ++i) {
            g4cal_hw_t sn;
            int id_ok = (g4cal_rw_at(g4cal_vph_srcs[i].mtx_pa, g4cal_vph_srcs[i].lut_pa, &sn, 0) == 0);
            for (int k = 0; id_ok && k < 9; ++k) {
                if (sn.mtx_a[k] != ((k % 4 == 0) ? 512u : 0u)) id_ok = 0;
            }
            for (int c = 0; id_ok && c < 3; ++c) {
                if (sn.lut_ch[c][0] != 0u || sn.lut_ch[c][16] == 0u || sn.lut_ch[c][32] < 1024u) id_ok = 0;
            }
            g4cal_src_ok[i] = (uint8_t)id_ok;
            if (id_ok) {
                g4cal_src_orig[i] = sn;
                g4cal_src_exp[i]  = sn;
                ok_n++;
            }
        }
        if (ok_n > 0u) {
            g4cal_src_probed = 1;
        }
        logf_("G4CAL_CAPTURE: slot0_ok=1 vph_srcs=%u/16", ok_n);
    }
    return 0;
}

static inline int g4cal_apply_now(uint64_t now_ms)
{
    uint32_t idx    = g4cal_clamp_preset(__atomic_load_n(&g4cal_preset_idx, __ATOMIC_ACQUIRE));
    int32_t  t_adj  = g4cal_clamp_temp(__atomic_load_n(&g4cal_temp_adj, __ATOMIC_ACQUIRE));
    uint32_t assist = g4cal_get_gamma_assist_mode();
    int active = (idx != G4CAL_PRESET_OFF || t_adj != 0 || assist != G4CAL_GAMMA_ASSIST_OFF) ? 1 : 0;
    if (!active && !g4cal_was_active) {
        return 0;
    }

    int rc = g4cal_ensure_factory();
    if (rc != 0) {
        __atomic_store_n(&g4cal_last_rc, rc, __ATOMIC_RELEASE);
        return rc;
    }

    g4cal_prm_t p = g4cal_presets[idx];
    p.temp = (int8_t)g4cal_clamp_temp((int32_t)p.temp + t_adj);

    uint32_t sel = 16u;
    (void)g4cal_phys_rw(G4CAL_PA_ACTIVE_SEL, &sel, 4u, 0);
    const g4cal_hw_t *base = (sel < 16u && g4cal_src_ok[sel]) ? &g4cal_src_orig[sel] : &g4cal_slot0_orig;
    if (active) g4cal_build_hw_ex(base, p, assist, &g4cal_slot0_exp);
    else        g4cal_slot0_exp = *base;

    rc = g4cal_trigger_slot0(&g4cal_slot0_exp);

    uint32_t ok_src = 0u;
    for (uint32_t i = 0u; i < 16u; ++i) {
        if (!g4cal_src_ok[i]) continue;
        g4cal_hw_t pay;
        if (active) g4cal_build_hw_ex(&g4cal_src_orig[i], p, assist, &pay);
        else        pay = g4cal_src_orig[i];
        if (g4cal_was_active && __atomic_load_n(&g4cal_src_patched, __ATOMIC_ACQUIRE) == active &&
            memcmp(&g4cal_src_exp[i], &pay, sizeof(pay)) == 0) {
            ok_src++;
            continue;
        }
        if (g4cal_rw_at(g4cal_vph_srcs[i].mtx_pa, g4cal_vph_srcs[i].lut_pa, &pay, 1) == 0) {
            g4cal_src_exp[i] = pay;
            ok_src++;
        }
    }
    __atomic_store_n(&g4cal_src_patched, (active && ok_src > 0u) ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4cal_resume_pend, 0u, __ATOMIC_RELEASE);
    if (rc == 0) {
        g4cal_was_active = active;
        __atomic_store_n(&g4cal_settle_due,  now_ms + 80ULL, __ATOMIC_RELAXED);
        __atomic_store_n(&g4cal_settle_pend, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g4cal_last_rc, rc, __ATOMIC_RELEASE);
    logf_("G4CAL_APPLY: preset=%u temp_adj=%d assist=%u active=%d sel=%u srcs=%u rc=%d",
          idx, (int)t_adj, assist, active, sel, ok_src, rc);
    return rc;
}

static inline int g4cal_slot0_matches_exp(const uint16_t mtx[9], uint16_t pt1)
{
    if (memcmp(mtx, g4cal_slot0_exp.mtx_a, 18u) == 0 && pt1 == g4cal_slot0_exp.lut_ch[0][1]) {
        return 1;
    }
    if (__atomic_load_n(&g4cal_src_patched, __ATOMIC_ACQUIRE)) {
        for (uint32_t i = 0u; i < 16u; ++i) {
            if (g4cal_src_ok[i] &&
                memcmp(mtx, g4cal_src_exp[i].mtx_a, 18u) == 0 &&
                pt1 == g4cal_src_exp[i].lut_ch[0][1]) {
                return 1;
            }
        }
    }
    return 0;
}

static inline void g4cal_poll_frame_tick(uint32_t done_cnt, uint64_t now_ms)
{
    if (__atomic_load_n(&g4cal_settle_pend, __ATOMIC_ACQUIRE) != 0u &&
        now_ms >= __atomic_load_n(&g4cal_settle_due, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g4cal_settle_pend, 0u, __ATOMIC_RELEASE);
        (void)g4cal_trigger_slot0(&g4cal_slot0_exp);
    }
    if (__atomic_exchange_n(&g4cal_resume_pend, 0u, __ATOMIC_ACQ_REL) != 0u) {
        if (__atomic_load_n(&g4cal_preset_idx, __ATOMIC_ACQUIRE) != G4CAL_PRESET_OFF ||
            __atomic_load_n(&g4cal_temp_adj, __ATOMIC_ACQUIRE) != 0 ||
            g4cal_get_gamma_assist_mode() != G4CAL_GAMMA_ASSIST_OFF ||
            g4cal_was_active) {
            (void)g4cal_apply_now(now_ms);
        }
        return;
    }
    if (done_cnt < 12u || (done_cnt & 63u) != 0u) {
        return;
    }
    if (__atomic_load_n(&g4cal_preset_idx, __ATOMIC_ACQUIRE) == G4CAL_PRESET_OFF &&
        __atomic_load_n(&g4cal_temp_adj, __ATOMIC_ACQUIRE) == 0 &&
        g4cal_get_gamma_assist_mode() == G4CAL_GAMMA_ASSIST_OFF) {
        if (g4cal_was_active) {
            (void)g4cal_apply_now(now_ms);
        }
        return;
    }
    if (!g4cal_was_active) {
        (void)g4cal_apply_now(now_ms);
        return;
    }
    uint16_t cur[9] = {0}, pt1 = 0u;
    if (g4cal_phys_rw(0x044BE75Cu, cur, 18u, 0) == 0 &&
        g4cal_phys_rw(0x044C0EEEu, &pt1, 2u, 0) == 0 &&
        !g4cal_slot0_matches_exp(cur, pt1)) {
        (void)g4cal_apply_now(now_ms);
    }
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_LCD_CAL_H */
