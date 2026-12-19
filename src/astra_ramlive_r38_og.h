#ifndef ASTRA_RAMLIVE_R38_OG_H
#define ASTRA_RAMLIVE_R38_OG_H

/*
 * astra_ramlive_r38_og.h —— R72 纯 RAM 33 位点超采样引擎 + Gen5 libmp5 容器宽高修正 (已彻底移除 OpenGate)
 *
 * 这段代码证明什么：
 *   1. 按需求彻底移除全部 OpenGate 位点、画幅互斥改写与状态机，避免无关传感器时序干预；
 *   2. 同步 ZVE10-Plugin 最新 33 位点超采样引擎（含第 32 号 RecInfo+0x6EA/0x6EC 42B 位点与 .bss SSYC HD
 *      按需预检），并在切回拍照/回放 (sys_mode != 3) 时 100% 原子回滚为原厂字节；
 *   3. 挂钩 Gen5 libmp5.so GOT[XavcsMovieWriter::ConvertVPCToResolution] (0x00285bac -> 0x001016c9)，
 *      在 4.9K->1080p 超采激活时将 MP4/NRT XML 分辨率由 3840x2160 同步修正为 1920x1080，根除机内回放解码卡死。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include "astra_ramlive_r72_hires_tbl.h"

#define RL_R38_AVCAM_PA           0x035C6000u
#define RL_R72_MP5_VPC_RES_FN     0x001016c8u
#define RL_R72_MP5_VPC_RES_GOT    0x00285bacu

typedef void (*rl_r72_vpc_res_fn_t)(void *self, uint32_t vpc, uint16_t *out_w, uint16_t *out_h);

typedef struct {
    uint8_t is_hd, is_4k_out, is_10b, is_422, tier;
} rl_r72_hr_desc_t;

static volatile uint32_t   g_rl_r38_oversample = RL_R38_OS_AUTO;
static volatile uint32_t   g_rl_r40_hw_os      = 0u;
static volatile int32_t    g_rl_r38_last_rc    = 0;
static volatile uint32_t   g_rl_r38_last_wr    = 0u;
static uint8_t             g_rl_r38_last_4000[24];
static volatile uint32_t   g_rl_r38_has_4000   = 0u;
static rl_r72_vpc_res_fn_t g_rl_r72_orig_vpc_res = NULL;

static int rl_r38_phys_rw(uint32_t pa, void *buf, size_t len, int is_wr)
{
    static int s_mem_fd = -1;
    if (len == 0u || !buf) return -1;
    int fd = __atomic_load_n(&s_mem_fd, __ATOMIC_ACQUIRE);
    if (fd < 0) {
        int nfd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
        if (nfd < 0) return -2;
        int exp = -1;
        if (!__atomic_compare_exchange_n(&s_mem_fd, &exp, nfd, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            close(nfd);
            fd = exp;
        } else {
            fd = nfd;
        }
    }
    int rc = 0;
    size_t done = 0u;
    uint8_t *p = (uint8_t *)buf;
    while (done < len) {
        uint32_t cur = pa + (uint32_t)done;
        uint32_t pg  = cur & ~0xFFFu;
        uint32_t off = cur & 0xFFFu;
        size_t chunk = 4096u - off;
        if (chunk > len - done) chunk = len - done;
        void *va = mmap(NULL, 4096u, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)pg);
        if (va == MAP_FAILED) { rc = -3; break; }
        volatile uint8_t *vp = (volatile uint8_t *)va + off;
        if (is_wr) {
            __sync_synchronize();
            for (size_t i = 0u; i < chunk; ++i) vp[i] = p[done + i];
            __sync_synchronize();
        } else {
            for (size_t i = 0u; i < chunk; ++i) p[done + i] = vp[i];
        }
        munmap(va, 4096u);
        done += chunk;
    }
    return rc;
}

static inline int rl_r72_describe_os(uint32_t os_mode, rl_r72_hr_desc_t *out)
{
    switch (os_mode) {
    case RL_R38_OS_49K_100M:    *out = (rl_r72_hr_desc_t){ 0u, 0u, 1u, 1u, 1u }; return 1;
    case RL_R38_OS_49K_150M:    *out = (rl_r72_hr_desc_t){ 0u, 0u, 1u, 1u, 2u }; return 1;
    case RL_R38_OS_49K_200M:    *out = (rl_r72_hr_desc_t){ 0u, 0u, 1u, 1u, 3u }; return 1;
    case RL_R38_OS_49K_8B_100M: *out = (rl_r72_hr_desc_t){ 0u, 0u, 0u, 1u, 1u }; return 1;
    case RL_R38_OS_4K_150M:     *out = (rl_r72_hr_desc_t){ 0u, 1u, 0u, 0u, 2u }; return 1;
    case RL_R38_OS_HD_10B_100M: *out = (rl_r72_hr_desc_t){ 1u, 0u, 1u, 1u, 1u }; return 1;
    default:                    *out = (rl_r72_hr_desc_t){ 0u, 0u, 0u, 0u, 0u }; return 0;
    }
}

static inline uint32_t rl_r40_os_to_hr(uint32_t os_mode)
{
    rl_r72_hr_desc_t d;
    return rl_r72_describe_os(os_mode, &d) ? os_mode : 0u;
}

static inline int rl_r72_is_49k_1080_mode(uint32_t os_mode)
{
    rl_r72_hr_desc_t d;
    return rl_r72_describe_os(os_mode, &d) && !d.is_hd && !d.is_4k_out;
}

static inline const uint8_t *rl_r72_r200_bytes(uint32_t idx)
{
    return (idx == 7u) ? k_rl_r72_r200_s7 : (idx == 8u) ? k_rl_r72_r200_s8 : (idx == 9u) ? k_rl_r72_r200_s9 : NULL;
}

static int rl_r72_site_valid(const rl_r72_hr_site_t *s, uint32_t idx, const uint8_t *b)
{
    if (memcmp(b, s->stock, s->len) == 0 || memcmp(b, s->patched, s->len) == 0) return 1;
    if (idx == 6u || idx == 17u || idx == 20u || idx == 23u || idx == 26u || idx == 29u)
        return memcmp(b, k_rl_r72_prof_8b, 6u) == 0 || memcmp(b, k_rl_r72_prof_420, 6u) == 0 || memcmp(b, k_rl_r72_prof_10b, 6u) == 0;
    if (idx == 10u || idx == 19u || idx == 22u || idx == 25u || idx == 28u || idx == 31u)
        return memcmp(b, k_rl_r72_sub_8b, 6u) == 0 || memcmp(b, k_rl_r72_sub_10b, 6u) == 0;
    const uint8_t *r200 = rl_r72_r200_bytes(idx);
    if (r200 && memcmp(b, r200, s->len) == 0) return 1;
    if (idx == 18u || idx == 21u || idx == 24u || idx == 27u || idx == 30u) {
        for (uint32_t t = 0u; t < 4u; ++t) if (memcmp(b, k_rl_r72_rate20[t], 20u) == 0) return 1;
    }
    return 0;
}

static const uint8_t *rl_r72_want_hr_bytes(const rl_r72_hr_site_t *s, uint32_t idx, uint32_t hr_mode)
{
    rl_r72_hr_desc_t d;
    if (!rl_r72_describe_os(hr_mode, &d)) return s->stock;
    if (!d.is_hd && d.is_4k_out) return (idx >= 7u && idx <= 9u) ? s->patched : s->stock;
    if (!d.is_hd) {
        if (idx >= RL_R72_HR_CORE_COUNT && idx != RL_R72_HR_DIM_SITE) return s->stock;
        if (idx >= 7u && idx <= 9u) {
            if (d.tier == 3u) return rl_r72_r200_bytes(idx);
            return (d.tier == 2u) ? s->patched : s->stock;
        }
        if (!d.is_10b && idx == 6u)  return k_rl_r72_prof_8b;
        if (!d.is_10b && idx == 10u) return k_rl_r72_sub_8b;
        return s->patched;
    }
    uint8_t k4_tier = (d.tier == 0u) ? 1u : d.tier;
    if (idx <= 5u || idx == RL_R72_HR_DIM_SITE || (idx >= 11u && idx <= 16u)) return s->patched;
    if (idx == 6u || idx == 17u || idx == 20u || idx == 23u || idx == 26u || idx == 29u)
        return d.is_10b ? k_rl_r72_prof_10b : k_rl_r72_prof_8b;
    if (idx == 10u || idx == 19u || idx == 22u || idx == 25u || idx == 28u || idx == 31u)
        return d.is_10b ? k_rl_r72_sub_10b : k_rl_r72_sub_8b;
    if (idx >= 7u && idx <= 9u) return (k4_tier == 3u) ? rl_r72_r200_bytes(idx) : ((k4_tier == 2u) ? s->patched : s->stock);
    if (idx == 18u || idx == 21u || idx == 24u) return k_rl_r72_rate20[d.tier];
    if (idx == 27u || idx == 30u)               return k_rl_r72_rate20[k4_tier];
    return s->stock;
}

static int rl_r72_write_hw_hires(uint32_t hw_hr)
{
    uint32_t h0[3] = {0}, hb[2] = {0};
    if (rl_r38_phys_rw(RL_R38_AVCAM_PA, h0, sizeof(h0), 0) != 0 ||
        rl_r38_phys_rw(RL_R38_AVCAM_PA + 0xB8u, hb, sizeof(hb), 0) != 0 ||
        h0[0] != 0xEA00000Au || h0[1] != 0x4C49524Fu || h0[2] != 4u ||
        hb[0] != 0x64560700u || hb[1] != 0x000D7A20u) {
        __atomic_store_n(&g_rl_r38_last_rc, -2, __ATOMIC_RELEASE);
        return -2;
    }
    uint32_t prev_hr = __atomic_load_n(&g_rl_r40_hw_os, __ATOMIC_ACQUIRE);
    int touch_ssyc = (hw_hr == RL_R38_OS_HD_10B_100M) || (prev_hr == RL_R38_OS_HD_10B_100M);
    uint8_t snap[RL_R72_HR_SITE_COUNT][RL_R72_HR_MAX_BYTES];
    uint8_t chk[RL_R72_HR_SITE_COUNT];
    memset(chk, 0, sizeof(chk));

    for (uint32_t i = 0u; i < RL_R72_HR_SITE_COUNT; ++i) {
        if (i >= 11u && i <= 16u && !touch_ssyc) continue;
        const rl_r72_hr_site_t *s = &k_rl_r72_hr_sites[i];
        if (rl_r38_phys_rw(s->pa, snap[i], s->len, 0) != 0 || !rl_r72_site_valid(s, i, snap[i])) {
            logf_("RL_R72_HIRES ERR: preflight site=%u pa=0x%08x mismatch", i, s->pa);
            __atomic_store_n(&g_rl_r38_last_rc, -3, __ATOMIC_RELEASE);
            return -3;
        }
        chk[i] = 1u;
    }

    uint32_t wr = 0u;
    for (uint32_t i = 0u; i < RL_R72_HR_SITE_COUNT; ++i) {
        if (!chk[i]) continue;
        const rl_r72_hr_site_t *s = &k_rl_r72_hr_sites[i];
        const uint8_t *want = rl_r72_want_hr_bytes(s, i, hw_hr);
        if (memcmp(snap[i], want, s->len) == 0) continue;
        uint8_t rb[RL_R72_HR_MAX_BYTES] = {0};
        if (rl_r38_phys_rw(s->pa, (void *)(uintptr_t)want, s->len, 1) != 0 ||
            rl_r38_phys_rw(s->pa, rb, s->len, 0) != 0 || memcmp(rb, want, s->len) != 0) {
            for (uint32_t j = 0u; j <= i; ++j)
                if (chk[j]) (void)rl_r38_phys_rw(k_rl_r72_hr_sites[j].pa, snap[j], k_rl_r72_hr_sites[j].len, 1);
            __atomic_store_n(&g_rl_r38_last_rc, -4, __ATOMIC_RELEASE);
            return -4;
        }
        wr++;
    }
    __atomic_store_n(&g_rl_r40_hw_os,  hw_hr, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r38_last_wr, wr,   __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r38_last_rc, 0,    __ATOMIC_RELEASE);
    if (wr > 0u) logf_("RL_R72_HIRES_HW: hw_hr=%u wr=%u", hw_hr, wr);
    return 0;
}

static inline void rl_r38_sync_hw_for_sys_mode(uint32_t sys_mode)
{
    uint32_t want_hr = (sys_mode == 3u) ? rl_r40_os_to_hr(__atomic_load_n(&g_rl_r38_oversample, __ATOMIC_ACQUIRE)) : 0u;
    if (__atomic_load_n(&g_rl_r40_hw_os, __ATOMIC_ACQUIRE) != want_hr)
        (void)rl_r72_write_hw_hires(want_hr);
}

static inline int rl_r40_apply_oversample(uint32_t os_mode)
{
    if (os_mode >= RL_R38_OS_COUNT) return -1;
    __atomic_store_n(&g_rl_r38_oversample, os_mode, __ATOMIC_RELEASE);
    uint32_t sm = __atomic_load_n(&g_rl_r39_sys_mode, __ATOMIC_ACQUIRE);
    return rl_r72_write_hw_hires((sm == 3u) ? rl_r40_os_to_hr(os_mode) : 0u);
}

static inline uint8_t rl_r38_effective_40de(uint8_t orig_val, uint8_t rate_code)
{
    (void)rate_code;
    if (__atomic_load_n(&g_rl_r39_sys_mode, __ATOMIC_ACQUIRE) != 3u) return orig_val;
    return (__atomic_load_n(&g_rl_r38_oversample, __ATOMIC_ACQUIRE) != RL_R38_OS_OFF) ? 1u : 0u;
}

static void rl_r72_wrap_convert_vpc_to_res(void *self, uint32_t vpc, uint16_t *out_w, uint16_t *out_h)
{
    if (g_rl_r72_orig_vpc_res) g_rl_r72_orig_vpc_res(self, vpc, out_w, out_h);
    uint32_t hw = __atomic_load_n(&g_rl_r40_hw_os, __ATOMIC_ACQUIRE);
    if (rl_r72_is_49k_1080_mode(hw) && out_w && out_h && *out_w == 3840u && *out_h == 2160u) {
        *out_w = 1920u;
        *out_h = 1080u;
        logf_("RL_R72_MP5_VPC_CLAMP: vpc=%u 3840x2160 -> 1920x1080 (hw_os=%u)", vpc, hw);
    }
}

static inline void rl_r72_install_mp5_hires_hook(uintptr_t mp5_base)
{
    static const uint8_t sig_vpc[8] = { 0x0bu, 0x29u, 0x80u, 0xb5u, 0x00u, 0xafu, 0x1fu, 0xd8u };
    if (!mp5_base || memcmp((const void *)(mp5_base + RL_R72_MP5_VPC_RES_FN), sig_vpc, 8u) != 0) return;
    g_rl_r72_orig_vpc_res = (rl_r72_vpc_res_fn_t)(mp5_base + RL_R72_MP5_VPC_RES_FN + 1u);
    hook_got_slot(mp5_base, RL_R72_MP5_VPC_RES_GOT, (void *)rl_r72_wrap_convert_vpc_to_res,
                  "libmp5 GOT[ConvertVPCToResolution:R72]");
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R38_OG_H */
