#ifndef G4HOST_BRIDGE_ISP_LIRO_H
#define G4HOST_BRIDGE_ISP_LIRO_H

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * g4host_bridge_isp_liro.h —— Sony ZV-E10 (FW 2.03) 纯用户态 /dev/mem LIRO 4 管线硬件色彩引擎
 *
 * 致谢与上游引用 (GPL-3.0):
 *   - nolan2628/ZVE10-Plugin: /dev/mem -> av-cam.bin Ping-Pong SHM (0x64720000) 与
 *     Thumb-2 LIRO Hook (0x64724000) 架构、24-Coef 动态色度及实时滑块曲线算法;
 *   - dino2048/ZV-E10-Custom-LUT: RTOS 原生 PP/PE 硬件旁路守卫 (0x6448E5CC / 0x6448E528)
 *     与 ZVLOOK01 v2 校准包解码规范。
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "liro/g4isp_liro_shm.h"
#include "g4host_bridge_isp_liro_blob.h"
#include "g4host_bridge_isp_liro_tables.h"
#include "g4host_bridge_isp_liro_looks.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef G4HOST_TOOL_DECLS
#define G4HOST_TOOL_DECLS
static void logf_(const char *fmt, ...);
static void patch_thumb_jump(void *target, void *replacement, const char *name);
static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name);
#endif

#define G4LIRO_PAGE_SIZE            4096u
#define G4LIRO_PAGE_MASK            (~(uint32_t)(G4LIRO_PAGE_SIZE - 1u))
#define G4LIRO_ZPLOOK_HDR_SIZE      24u
#define G4LIRO_ZPLOOK_ENTRY_V1      2600u
#define G4LIRO_ZPLOOK_ENTRY_V2      2656u
#define G4LIRO_ZVLOOK_HDR_SIZE      20u
#define G4LIRO_ZVLOOK_ENTRY_V1      2156u
#define G4LIRO_ZVLOOK_ENTRY_V2      2204u
#define G4LIRO_MAX_BUNDLE_BYTES     (1024u * 1024u)

typedef struct {
    int8_t  contrast;   /* -9..+9 */
    int8_t  highlight;  /* -9..+9 */
    int8_t  shadow;     /* -9..+9 */
    int8_t  fade;       /*  0..+9 */
    int8_t  saturation; /* -9..+9 */
} g4liro_adjust_t;

typedef struct {
    int (*phys_read)(void *ud, uint32_t paddr, void *out, size_t len);
    int (*phys_write_verify)(void *ud, uint32_t paddr, const void *data, size_t len);
} g4liro_phys_ops_t;

typedef struct {
    pthread_mutex_t mu;
    int             has_custom_ops;
    g4liro_phys_ops_t ops;
    void           *ops_ud;

    int             installed;
    int             failed;
    uint32_t        active_bank;
    uint32_t        generation;
    uint32_t        preset_revision;

    /* 幂等下发去重快照 */
    int             last_valid;
    int             last_mode_active;
    uint8_t         last_wire;
    g4liro_adjust_t last_adj;
    uint32_t        last_preset_rev;

    /* 诊断计数 */
    uint32_t        install_count;
    uint32_t        apply_count;
    uint32_t        bypass_count;
    uint32_t        sd_override_count;
    uint8_t         cur_yap_grain;
    uint32_t        wake_heal_count;
    uint32_t        last_applied_wake_epoch;
} g4liro_context_t;

static g4liro_context_t g_g4liro_ctx = {
    PTHREAD_MUTEX_INITIALIZER,
    0, { NULL, NULL }, NULL,
    0, 0, 0u, 0u, 0u,
    0, 0, 0xffu, { 0, 0, 0, 0, 0 }, 0u,
    0u, 0u, 0u, 0u,
    0u, 0u, 0u
};

static uint32_t g4liro_wake_epoch;

#define G4LIRO_YAP_BASE_PA    0x044AAAA6u
#define G4LIRO_YAP_BLK_SZ     0x190u

typedef struct {
    uint16_t apgain;
    uint8_t  apc_mask[4];
    uint8_t  yld_base;
} g4liro_yap_cfg_t;

static const g4liro_yap_cfg_t k_g4liro_yap[5] = {
    { 100u, { 0x08u, 0x10u, 0x08u, 0x10u }, 144u },
    { 140u, { 0x10u, 0x18u, 0x10u, 0x18u }, 156u },
    { 180u, { 0x14u, 0x20u, 0x14u, 0x20u }, 168u },
    { 220u, { 0x18u, 0x24u, 0x18u, 0x24u }, 176u },
    { 256u, { 0x1Eu, 0x2Au, 0x1Eu, 0x2Au }, 192u },
};

static g4liro_preset_t g_g4liro_presets[G4LIRO_PRESET_COUNT];
static int g_g4liro_presets_inited = 0;
static volatile int    g_g4liro_custom_active = 0;
static g4liro_preset_t g_g4liro_custom_preset;
static char            g_g4liro_custom_name[64];

/* -------------------------------------------------------------------------
 * 基础无 libm 数学与编解码辅助
 * ------------------------------------------------------------------------- */

static inline int32_t g4liro_clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline double g4liro_clamp_d(double v, double lo, double hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline double g4liro_fabs_d(double v)
{
    return (v < 0.0) ? -v : v;
}

static inline int32_t g4liro_round_i32(double v)
{
    return (v >= 0.0) ? (int32_t)(v + 0.5) : (int32_t)(v - 0.5);
}

static inline int32_t g4liro_asr8(int32_t v)
{
    return (v >= 0) ? (v >> 8) : -(((-v) + 255) >> 8);
}

static inline int32_t g4liro_sign_ext7(uint32_t v)
{
    v &= 0x7fu;
    return (v & 0x40u) ? (int32_t)(v | ~0x7fu) : (int32_t)v;
}

static inline uint32_t g4liro_pack_lut3d(int32_t dy, int32_t dcb, int32_t dcr)
{
    dy  = g4liro_clamp_i32(dy,  -64, 63);
    dcb = g4liro_clamp_i32(dcb, -64, 63);
    dcr = g4liro_clamp_i32(dcr, -64, 63);
    return (((uint32_t)dy & 0x7fu) << 16) |
           (((uint32_t)dcb & 0x7fu) << 8) |
           ((uint32_t)dcr & 0x7fu);
}

static inline uint32_t g4liro_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int16_t g4liro_rd16s(const uint8_t *p)
{
    uint16_t u = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
    return (int16_t)u;
}

static inline uint32_t g4liro_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0u; i < len; i++) {
        crc ^= data[i];
        for (uint32_t b = 0u; b < 8u; b++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
        }
    }
    return ~crc;
}

static inline char g4liro_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline int g4liro_str_contains_ci(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle) return 0;
    for (size_t i = 0u; hay[i] != '\0'; i++) {
        size_t j = 0u;
        while (needle[j] != '\0' && hay[i + j] != '\0' &&
               g4liro_ascii_lower(hay[i + j]) == needle[j]) {
            j++;
        }
        if (needle[j] == '\0') return 1;
    }
    return 0;
}

static inline int g4liro_str_eq_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (g4liro_ascii_lower(*a) != g4liro_ascii_lower(*b)) return 0;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static inline int g4liro_has_token_ci(const char *s, const char *tok)
{
    if (!s || !tok || !*tok) return 0;
    size_t tl = strlen(tok);
    for (size_t i = 0u; s[i] != '\0'; i++) {
        size_t j = 0u;
        while (j < tl && s[i + j] != '\0' && g4liro_ascii_lower(s[i + j]) == tok[j]) {
            j++;
        }
        if (j == tl) {
            int l_ok = (i == 0u) || (s[i - 1u] == '-' || s[i - 1u] == '_' || s[i - 1u] == ' ');
            char rc = s[i + tl];
            int r_ok = (rc == '\0') || (rc == '-' || rc == '_' || rc == ' ');
            if (l_ok && r_ok) return 1;
        }
    }
    return 0;
}

static inline int g4liro_is_monochrome(const char *id, const int16_t mat[9])
{
    if (id && *id) {
        if (g4liro_str_contains_ci(id, "mono") ||
            g4liro_str_contains_ci(id, "sepia") ||
            g4liro_str_contains_ci(id, "acros") ||
            g4liro_has_token_ci(id, "bw") ||
            g4liro_has_token_ci(id, "se")) {
            return 1;
        }
    }
    if (mat) {
        int32_t max_diff = 0;
        for (uint32_t c = 0u; c < 3u; c++) {
            int32_t r0 = mat[c], r1 = mat[3u + c], r2 = mat[6u + c];
            int32_t d01 = (r0 > r1) ? (r0 - r1) : (r1 - r0);
            int32_t d02 = (r0 > r2) ? (r0 - r2) : (r2 - r0);
            int32_t d12 = (r1 > r2) ? (r1 - r2) : (r2 - r1);
            if (d01 > max_diff) max_diff = d01;
            if (d02 > max_diff) max_diff = d02;
            if (d12 > max_diff) max_diff = d12;
        }
        if (max_diff <= 48) return 1;
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * 预设表管理与线码映射
 * ------------------------------------------------------------------------- */

static inline void g4liro_ensure_presets_inited(void)
{
    if (!g_g4liro_presets_inited) {
        memcpy(g_g4liro_presets, g_g4liro_builtin_presets, sizeof(g_g4liro_presets));
        g_g4liro_presets_inited = 1;
    }
}

static inline void g4liro_reset_presets(void)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    memcpy(g_g4liro_presets, g_g4liro_builtin_presets, sizeof(g_g4liro_presets));
    g_g4liro_presets_inited = 1;
    g_g4liro_ctx.preset_revision++;
    g_g4liro_ctx.last_valid = 0;
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
}

static inline int g4liro_slot_from_g5_wire(uint8_t g5_wire)
{
    switch (g5_wire) {
        case 0x00u: return 0; /* ST */
        case 0x01u: return 1; /* VV */
        case 0x10u: return 2; /* VV2 */
        case 0x02u: return 3; /* NT */
        case 0x03u: return 4; /* PT */
        case 0x0fu: return 5; /* FL */
        case 0x11u: return 6; /* IN */
        case 0x12u: return 7; /* SH */
        case 0x05u: return 8; /* BW */
        case 0x0du: return 9; /* SE */
        case 0x13u: return 10; /* FL2 */
        case 0x14u: return 11; /* FL3 */
        default:    return -1;
    }
}

static inline const char *g4liro_name_from_g5_wire(uint8_t g5_wire)
{
    int slot = g4liro_slot_from_g5_wire(g5_wire);
    if (slot >= 0 && slot < (int)G4LIRO_PRESET_COUNT) {
        g4liro_ensure_presets_inited();
        return g_g4liro_presets[slot].name ? g_g4liro_presets[slot].name : "?";
    }
    return (g5_wire == 0xffu) ? "OFF" : "UNKNOWN";
}

static inline int g4liro_slot_from_look_id(const char *ident)
{
    if (!ident || !*ident) return -1;
    static const struct { const char *alias; int slot; } k_map[] = {
        { "zve10m2-st",  0 }, { "zv1m2-st",  0 }, { "sony-st",  0 }, { "st",  0 },
        { "zve10m2-vv",  1 }, { "zv1m2-vv",  1 }, { "sony-vv",  1 }, { "vv",  1 },
        { "zve10m2-vv2", 2 }, { "zv1m2-vv2", 2 }, { "sony-vv2", 2 }, { "vv2", 2 },
        { "zve10m2-nt",  3 }, { "zv1m2-nt",  3 }, { "sony-nt",  3 }, { "nt",  3 },
        { "zve10m2-pt",  4 }, { "zv1m2-pt",  4 }, { "sony-pt",  4 }, { "pt",  4 },
        { "zve10m2-fl",  5 }, { "zv1m2-fl",  5 }, { "sony-fl",  5 }, { "fl",  5 },
        { "zve10m2-in",  6 }, { "zv1m2-in",  6 }, { "sony-in",  6 }, { "in",  6 },
        { "zve10m2-sh",  7 }, { "zv1m2-sh",  7 }, { "sony-sh",  7 }, { "sh",  7 },
        { "zve10m2-bw",  8 }, { "zv1m2-bw",  8 }, { "sony-bw",  8 }, { "bw",  8 },
        { "zve10m2-se",  9 }, { "zv1m2-se",  9 }, { "sony-se",  9 }, { "se",  9 },
        { "zve10m2-fl2", 10 }, { "zv1m2-fl2", 10 }, { "fx2-fl2", 10 }, { "a7m4-fl2", 10 }, { "sony-fl2", 10 }, { "fl2", 10 },
        { "zve10m2-fl3", 11 }, { "zv1m2-fl3", 11 }, { "fx2-fl3", 11 }, { "a7m4-fl3", 11 }, { "sony-fl3", 11 }, { "fl3", 11 },
    };
    for (size_t i = 0u; i < sizeof(k_map) / sizeof(k_map[0]); i++) {
        if (g4liro_str_eq_ci(ident, k_map[i].alias)) {
            return k_map[i].slot;
        }
    }
    return -1;
}

/* -------------------------------------------------------------------------
 * 物理内存 (/dev/mem) 与可插拔测试后端
 * ------------------------------------------------------------------------- */

static inline int g4liro_devmem_phys_read(void *ud, uint32_t paddr, void *out, size_t len)
{
    (void)ud;
    if (!out || len == 0u) return 0;
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) return -errno;

    uint8_t *dst = (uint8_t *)out;
    size_t done = 0u;
    int rc = 0;
    while (done < len) {
        uint32_t cur = paddr + (uint32_t)done;
        uint32_t page = cur & G4LIRO_PAGE_MASK;
        uint32_t off = cur - page;
        size_t chunk = G4LIRO_PAGE_SIZE - off;
        if (chunk > len - done) chunk = len - done;
        void *map = mmap(NULL, G4LIRO_PAGE_SIZE, PROT_READ, MAP_SHARED, fd, (off_t)page);
        if (map == MAP_FAILED) {
            rc = -errno;
            break;
        }
        const volatile uint8_t *src = (const volatile uint8_t *)map + off;
        for (size_t i = 0u; i < chunk; i++) {
            dst[done + i] = src[i];
        }
        munmap(map, G4LIRO_PAGE_SIZE);
        done += chunk;
    }
    close(fd);
    return rc;
}

static inline int g4liro_devmem_phys_write_verify(void *ud, uint32_t paddr, const void *data, size_t len)
{
    (void)ud;
    if (!data || len == 0u) return 0;
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) return -errno;

    const uint8_t *src = (const uint8_t *)data;
    uint8_t verify[G4LIRO_PAGE_SIZE];
    size_t done = 0u;
    int rc = 0;
    while (done < len) {
        uint32_t cur = paddr + (uint32_t)done;
        uint32_t page = cur & G4LIRO_PAGE_MASK;
        uint32_t off = cur - page;
        size_t chunk = G4LIRO_PAGE_SIZE - off;
        if (chunk > len - done) chunk = len - done;
        void *map = mmap(NULL, G4LIRO_PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)page);
        if (map == MAP_FAILED) {
            rc = -errno;
            break;
        }
        if (((off & 3u) == 0u) && ((chunk & 3u) == 0u)) {
            volatile uint32_t *dst32 = (volatile uint32_t *)((uint8_t *)map + off);
            size_t words = chunk / 4u;
            for (size_t i = 0u; i < words; i++) {
                uint32_t w;
                memcpy(&w, src + done + i * 4u, 4u);
                dst32[i] = w;
            }
        } else {
            volatile uint8_t *dst8 = (volatile uint8_t *)map + off;
            for (size_t i = 0u; i < chunk; i++) {
                dst8[i] = src[done + i];
            }
        }
        __sync_synchronize();
        const volatile uint8_t *chk = (const volatile uint8_t *)map + off;
        for (size_t i = 0u; i < chunk; i++) {
            verify[i] = chk[i];
        }
        munmap(map, G4LIRO_PAGE_SIZE);
        if (memcmp(verify, src + done, chunk) != 0) {
            rc = -EIO;
            break;
        }
        done += chunk;
    }
    close(fd);
    return rc;
}

static inline int g4liro_backend_available_locked(void)
{
    if (g_g4liro_ctx.has_custom_ops) return 1;
#ifdef ZVE10_REAL_DEVICE
    return 1;
#else
    return 0;
#endif
}

static inline int g4liro_phys_read_locked(uint32_t paddr, void *out, size_t len)
{
    if (g_g4liro_ctx.has_custom_ops && g_g4liro_ctx.ops.phys_read) {
        return g_g4liro_ctx.ops.phys_read(g_g4liro_ctx.ops_ud, paddr, out, len);
    }
#ifdef ZVE10_REAL_DEVICE
    return g4liro_devmem_phys_read(NULL, paddr, out, len);
#else
    (void)paddr; (void)out; (void)len;
    return -ENOSYS;
#endif
}

static inline int g4liro_phys_write_verify_locked(uint32_t paddr, const void *data, size_t len)
{
    if (g_g4liro_ctx.has_custom_ops && g_g4liro_ctx.ops.phys_write_verify) {
        return g_g4liro_ctx.ops.phys_write_verify(g_g4liro_ctx.ops_ud, paddr, data, len);
    }
#ifdef ZVE10_REAL_DEVICE
    return g4liro_devmem_phys_write_verify(NULL, paddr, data, len);
#else
    (void)paddr; (void)data; (void)len;
    return -ENOSYS;
#endif
}

static inline int g4liro_phys_read32_locked(uint32_t paddr, uint32_t *out_val)
{
    if ((paddr & 3u) != 0u || !out_val) return -EINVAL;
    return g4liro_phys_read_locked(paddr, out_val, sizeof(*out_val));
}

static inline int g4liro_phys_write32_verify_locked(uint32_t paddr, uint32_t val)
{
    if ((paddr & 3u) != 0u) return -EINVAL;
    return g4liro_phys_write_verify_locked(paddr, &val, sizeof(val));
}

static inline void g4liro_set_phys_ops(const g4liro_phys_ops_t *ops, void *ud)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    if (ops && ops->phys_read && ops->phys_write_verify) {
        g_g4liro_ctx.ops = *ops;
        g_g4liro_ctx.ops_ud = ud;
        g_g4liro_ctx.has_custom_ops = 1;
    } else {
        memset(&g_g4liro_ctx.ops, 0, sizeof(g_g4liro_ctx.ops));
        g_g4liro_ctx.ops_ud = NULL;
        g_g4liro_ctx.has_custom_ops = 0;
    }
    g_g4liro_ctx.installed = 0;
    g_g4liro_ctx.failed = 0;
    g_g4liro_ctx.install_count = 0u;
    g_g4liro_ctx.active_bank = 0u;
    g_g4liro_ctx.generation = 0u;
    g_g4liro_ctx.last_valid = 0;
    g_g4liro_ctx.last_applied_wake_epoch = __atomic_load_n(&g4liro_wake_epoch, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
}

/* -------------------------------------------------------------------------
 * 固件 2.03 签名校验与幂等 LIRO 安装/卸载
 * ------------------------------------------------------------------------- */

static inline int g4liro_parse_blob_header(zvp_color_header_t *hdr)
{
    if (!hdr || G4LIRO_COLOR_BLOB_SIZE < sizeof(*hdr) || G4LIRO_COLOR_BLOB_SIZE > ZVP_COLOR_CODE_SIZE) {
        return -EINVAL;
    }
    memcpy(hdr, g_g4liro_color_hook_blob, sizeof(*hdr));
    if (hdr->hdr_magic != ZVP_COLOR_HDR_MAGIC ||
        hdr->proto_ver != ZVP_COLOR_PROTO_VER ||
        hdr->code_vma != ZVP_COLOR_CODE_VMA ||
        hdr->shm_vma != ZVP_COLOR_SHM_VMA) {
        return -EINVAL;
    }
    uint32_t hi = ZVP_COLOR_CODE_VMA + G4LIRO_COLOR_BLOB_SIZE;
    if ((hdr->sync_ec_dir_fn & 1u) == 0u || hdr->sync_ec_dir_fn < ZVP_COLOR_CODE_VMA || hdr->sync_ec_dir_fn >= hi) {
        return -EINVAL;
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_CAP_HOOK_CNT; i++) {
        uint32_t fn = hdr->cap_thunks[i];
        if ((fn & 1u) == 0u || fn < ZVP_COLOR_CODE_VMA || fn >= hi) return -EINVAL;
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_LIVE_HOOK_CNT; i++) {
        uint32_t fn = hdr->live_thunks[i];
        if ((fn & 1u) == 0u || fn < ZVP_COLOR_CODE_VMA || fn >= hi) return -EINVAL;
    }
    return 0;
}

static inline void g4liro_init_stock_bank(zvp_color_bank_t *bank, uint32_t gen)
{
    memset(bank, 0, sizeof(*bank));
    bank->generation = gen;
    bank->ch_mask = ZVP_COLOR_CH_MATRIX | ZVP_COLOR_CH_COEF8 | ZVP_COLOR_CH_GAMMA96 | ZVP_COLOR_CH_LUT3D;
    bank->flags = ZVP_COLOR_FLAG_MATRIX_MUL | ZVP_COLOR_FLAG_DYN_CHROMA | ZVP_COLOR_FLAG_RTOS_PP_PE_GUARD;
    memcpy(bank->photo_mat3x3, g_zvp_stock_identity_mat3x3, sizeof(bank->photo_mat3x3));
    memcpy(bank->live_mat3x3, g_zvp_stock_identity_mat3x3, sizeof(bank->live_mat3x3));
    memcpy(bank->photo_coef8, k_g4liro_stock_coef8_6500k, sizeof(bank->photo_coef8));
    memcpy(bank->live_coef8, k_g4liro_stock_coef8_6500k, sizeof(bank->live_coef8));
    bank->lut_blend_y = 32u;
    bank->lut_blend_c = 32u;
    bank->lut_mode_flag = 1u;
    bank->lut_bypass_hi = 0u;
    memcpy(bank->ec_rec_sub0.y, g_zvp_stock_ec_gamma_sub0, sizeof(bank->ec_rec_sub0.y));
    memcpy(bank->ec_rec_sub1.y, g_zvp_stock_ec_gamma_sub1, sizeof(bank->ec_rec_sub1.y));
    for (uint32_t i = 0u; i < 9u; i++) {
        bank->ec_rec_sub0.exps[i] = g_zvp_stock_ec_gamma_sub0[96u + i];
        bank->ec_rec_sub1.exps[i] = g_zvp_stock_ec_gamma_sub1[96u + i];
    }
    bank->ec_rec_sub0.bit_depth = 12u;
    bank->ec_rec_sub0.flag0 = 0u;
    bank->ec_rec_sub0.flag1 = 1u;
    bank->ec_rec_sub0.flag2 = 1u;
    bank->ec_rec_sub1.bit_depth = 12u;
    bank->ec_rec_sub1.flag0 = 0u;
    bank->ec_rec_sub1.flag1 = 0u;
    bank->ec_rec_sub1.flag2 = 1u;
    memcpy(bank->dyn_d1, k_g4liro_st_chroma_d1, sizeof(bank->dyn_d1));
    memcpy(bank->dyn_d2, k_g4liro_st_chroma_d2, sizeof(bank->dyn_d2));
    memcpy(bank->dyn_ref_offset, k_g4liro_st_dyn_ref_6500k, sizeof(bank->dyn_ref_offset));
    bank->dyn_sat_mul_q10 = 1024u;
}

static inline int g4liro_restore_stock_vtables_locked(void)
{
    for (uint32_t i = 0u; i < ZVP_COLOR_CAP_ACTIVE_SLOTS; i++) {
        int rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_VMA_TO_PA(g_zvp_stock_cap_slot_vas[i]), g_zvp_stock_cap_orig_fn[i]);
        if (rc != 0) return rc;
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_LIVE_ACTIVE_SLOTS; i++) {
        int rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_VMA_TO_PA(g_zvp_stock_live_slot_vas[i]), g_zvp_stock_live_slot_orig_fn[i]);
        if (rc != 0) return rc;
    }
    return 0;
}

static inline int g4liro_restore_stock_ec_dir_locked(void)
{
    for (uint32_t i = 0u; i < ZVP_COLOR_EC_DIR_SLOTS; i++) {
        int rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_VMA_TO_PA(ZVP_COLOR_EC_DIR_VA + i * 4u), g_zvp_stock_ec_dir_orig[i]);
        if (rc != 0) return rc;
    }
    return 0;
}

static inline int g4liro_ensure_installed_locked(void)
{
    if (g_g4liro_ctx.installed) return 0;
    if (g_g4liro_ctx.failed || !g4liro_backend_available_locked()) return -ENOSYS;

    zvp_color_header_t hdr;
    int rc = g4liro_parse_blob_header(&hdr);
    if (rc != 0) {
        g_g4liro_ctx.failed = 1;
        logf_("G4LIRO: blob 头部校验失败 rc=%d -> safe bypass", rc);
        return rc;
    }

    /* 1. 强校验 ChromaCorr (0x63B024B5) 函数序言，确保为 ZV-E10 FW 2.03 */
    uint32_t prologue = 0u;
    int verified_before = (g_g4liro_ctx.install_count > 0u) ? 1 : 0;
    rc = g4liro_phys_read32_locked(ZVP_COLOR_VMA_TO_PA(ZVP_COLOR_CHROMA_CORR_FN_VA & ~1u), &prologue);
    if (rc != 0) return rc; /* A transient wake read is not a signature mismatch. */
    if (prologue == 0u || prologue == 0xffffffffu) {
        logf_("G4LIRO: transient uninitialized ChromaCorr=0x%08x during wake -> retry later", prologue);
        return -EAGAIN;
    }
    if (prologue != ZVP_COLOR_CHROMA_CORR_PROLOGUE) {
        if (!verified_before) {
            g_g4liro_ctx.failed = 1;
        }
        logf_("G4LIRO: signature mismatch ChromaCorr=0x%08x (exp=0x%08x, verified_before=%d) -> %s",
              prologue, (unsigned)ZVP_COLOR_CHROMA_CORR_PROLOGUE, verified_before,
              verified_before ? "retry later" : "safe bypass");
        return verified_before ? -EAGAIN : -EBUSY;
    }

    /* 2. 检查 VTable A (7 槽) 与 VTable B (17 槽)：必须全为原厂值或我方 thunk */
    int all_stock = 1;
    int all_ours = 1;
    for (uint32_t i = 0u; i < ZVP_COLOR_CAP_ACTIVE_SLOTS; i++) {
        uint32_t v = 0u;
        rc = g4liro_phys_read32_locked(ZVP_COLOR_VMA_TO_PA(g_zvp_stock_cap_slot_vas[i]), &v);
        if (rc != 0) return rc;
        if (v != g_zvp_stock_cap_orig_fn[i]) all_stock = 0;
        if (v != hdr.cap_thunks[i]) all_ours = 0;
        if (v != g_zvp_stock_cap_orig_fn[i] && v != hdr.cap_thunks[i]) {
            if (!verified_before && v != 0u && v != 0xffffffffu) g_g4liro_ctx.failed = 1;
            logf_("G4LIRO: signature mismatch VTableA[%u]@0x%08x=0x%08x (verified_before=%d)",
                  i, g_zvp_stock_cap_slot_vas[i], v, verified_before);
            return (verified_before || v == 0u || v == 0xffffffffu) ? -EAGAIN : -EBUSY;
        }
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_LIVE_ACTIVE_SLOTS; i++) {
        uint32_t v = 0u;
        uint8_t hi = g_zvp_stock_live_slot_hook_idx[i];
        rc = g4liro_phys_read32_locked(ZVP_COLOR_VMA_TO_PA(g_zvp_stock_live_slot_vas[i]), &v);
        if (rc != 0) return rc;
        if (v != g_zvp_stock_live_slot_orig_fn[i]) all_stock = 0;
        if (v != hdr.live_thunks[hi]) all_ours = 0;
        if (v != g_zvp_stock_live_slot_orig_fn[i] && v != hdr.live_thunks[hi]) {
            if (!verified_before && v != 0u && v != 0xffffffffu) g_g4liro_ctx.failed = 1;
            logf_("G4LIRO: signature mismatch VTableB[%u]@0x%08x=0x%08x (verified_before=%d)",
                  i, g_zvp_stock_live_slot_vas[i], v, verified_before);
            return (verified_before || v == 0u || v == 0xffffffffu) ? -EAGAIN : -EBUSY;
        }
    }

    /* 3. 幂等重挂载：若代码/SHM/VTable 均已是当前版本，直接复用 */
    if (all_ours) {
        uint8_t cur_code_head[64];
        uint32_t shm_magic = 0u, shm_ver = 0u, cur_bank = 0u, cur_gen = 0u;
        if (g4liro_phys_read_locked(ZVP_COLOR_CODE_PA, cur_code_head, sizeof(cur_code_head)) == 0 &&
            memcmp(cur_code_head, g_g4liro_color_hook_blob, sizeof(cur_code_head)) == 0 &&
            g4liro_phys_read32_locked(ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, magic), &shm_magic) == 0 &&
            g4liro_phys_read32_locked(ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, proto_ver), &shm_ver) == 0 &&
            shm_magic == ZVP_COLOR_MAGIC && shm_ver == ZVP_COLOR_PROTO_VER) {
            (void)g4liro_phys_read32_locked(ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, active_bank), &cur_bank);
            (void)g4liro_phys_read32_locked(ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, generation), &cur_gen);
            g_g4liro_ctx.active_bank = cur_bank & 1u;
            g_g4liro_ctx.generation = cur_gen;
            g_g4liro_ctx.installed = 1;
            g_g4liro_ctx.install_count++;
            logf_("G4LIRO: reattached existing hook (bank=%u gen=%u)", g_g4liro_ctx.active_bank, g_g4liro_ctx.generation);
            return 0;
        }
    }

    if (!all_stock) {
        rc = g4liro_restore_stock_vtables_locked();
        if (rc != 0) {
            if (!verified_before) g_g4liro_ctx.failed = 1;
            return rc;
        }
    }

    /* 4. 校验 72 项 EC_Dir：允许原厂值或我方 SHM 残留地址（先恢复） */
    int need_ec_restore = 0;
    for (uint32_t i = 0u; i < ZVP_COLOR_EC_DIR_SLOTS; i++) {
        uint32_t ec_v = 0u;
        rc = g4liro_phys_read32_locked(ZVP_COLOR_VMA_TO_PA(ZVP_COLOR_EC_DIR_VA + i * 4u), &ec_v);
        if (rc != 0) {
            return rc;
        }
        if (ec_v != g_zvp_stock_ec_dir_orig[i]) {
            if (ec_v >= ZVP_COLOR_SHM_VMA && ec_v < (ZVP_COLOR_SHM_VMA + ZVP_COLOR_SHM_SIZE)) {
                need_ec_restore = 1;
            } else {
                if (!verified_before && ec_v != 0u && ec_v != 0xffffffffu) g_g4liro_ctx.failed = 1;
                logf_("G4LIRO: EC_Dir[%u]=0x%08x mismatch (verified_before=%d)", i, ec_v, verified_before);
                return (verified_before || ec_v == 0u || ec_v == 0xffffffffu) ? -EAGAIN : -EBUSY;
            }
        }
    }
    if (need_ec_restore) {
        rc = g4liro_restore_stock_ec_dir_locked();
        if (rc != 0) {
            if (!verified_before) g_g4liro_ctx.failed = 1;
            return rc;
        }
    }

    /* 5. 写入 Thumb-2 Hook 代码段至 0x64724000 (PA 0x04724000) */
    rc = g4liro_phys_write_verify_locked(ZVP_COLOR_CODE_PA, g_g4liro_color_hook_blob, G4LIRO_COLOR_BLOB_SIZE);
    if (rc != 0) {
        if (!verified_before) g_g4liro_ctx.failed = 1;
        logf_("G4LIRO: write code blob failed rc=%d (verified_before=%d)", rc, verified_before);
        return rc;
    }

    /* 6. 初始化 Ping-Pong SHM 至 0x64720000 (PA 0x04720000)，最后原子写入 magic */
    zvp_color_shm_t *shm = (zvp_color_shm_t *)calloc(1u, sizeof(*shm));
    if (!shm) {
        if (!verified_before) g_g4liro_ctx.failed = 1;
        return -ENOMEM;
    }
    shm->magic = 0u;
    shm->proto_ver = ZVP_COLOR_PROTO_VER;
    shm->mode = ZVP_COLOR_MODE_BYPASS;
    shm->active_bank = 0u;
    shm->generation = 0u;
    memcpy(shm->orig_cap_fn, g_zvp_stock_cap_orig_fn, sizeof(shm->orig_cap_fn));
    memcpy(shm->orig_live_fn, g_zvp_stock_live_unique_orig, sizeof(shm->orig_live_fn));
    memcpy(shm->orig_ec_dir, g_zvp_stock_ec_dir_orig, sizeof(shm->orig_ec_dir));
    g4liro_init_stock_bank(&shm->banks[0], 0u);
    g4liro_init_stock_bank(&shm->banks[1], 0u);

    rc = g4liro_phys_write_verify_locked(ZVP_COLOR_SHM_PA, shm, sizeof(*shm));
    free(shm);
    if (rc == 0) {
        rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, magic), ZVP_COLOR_MAGIC);
    }
    if (rc != 0) {
        if (!verified_before) g_g4liro_ctx.failed = 1;
        return rc;
    }

    /* 7. 原子接管 VTable A (7 槽) 与 VTable B (17 槽) */
    for (uint32_t i = 0u; i < ZVP_COLOR_CAP_ACTIVE_SLOTS; i++) {
        rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_VMA_TO_PA(g_zvp_stock_cap_slot_vas[i]), hdr.cap_thunks[i]);
        if (rc != 0) {
            (void)g4liro_restore_stock_vtables_locked();
            if (!verified_before) g_g4liro_ctx.failed = 1;
            return rc;
        }
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_LIVE_ACTIVE_SLOTS; i++) {
        uint8_t hi = g_zvp_stock_live_slot_hook_idx[i];
        rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_VMA_TO_PA(g_zvp_stock_live_slot_vas[i]), hdr.live_thunks[hi]);
        if (rc != 0) {
            (void)g4liro_restore_stock_vtables_locked();
            if (!verified_before) g_g4liro_ctx.failed = 1;
            return rc;
        }
    }

    g_g4liro_ctx.installed = 1;
    g_g4liro_ctx.active_bank = 0u;
    g_g4liro_ctx.generation = 0u;
    g_g4liro_ctx.install_count++;
    logf_("G4LIRO: installed Thumb-2 LIRO (%uB @0x%08x, SHM @0x%08x, VTableA=7, VTableB=17)",
          (unsigned)G4LIRO_COLOR_BLOB_SIZE, (unsigned)ZVP_COLOR_CODE_VMA, (unsigned)ZVP_COLOR_SHM_VMA);
    return 0;
}

static inline int g4liro_uninstall(void)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    if (!g_g4liro_ctx.installed && !g_g4liro_ctx.has_custom_ops) {
        pthread_mutex_unlock(&g_g4liro_ctx.mu);
        return 0;
    }
    int rc = 0;
    if (g4liro_backend_available_locked()) {
        (void)g4liro_phys_write32_verify_locked(
            ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, mode), ZVP_COLOR_MODE_BYPASS);
        int rc_vt = g4liro_restore_stock_vtables_locked();
        int rc_ec = g4liro_restore_stock_ec_dir_locked();
        int rc_mg = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, magic), 0u);
        if (rc_vt != 0) rc = rc_vt;
        else if (rc_ec != 0) rc = rc_ec;
        else if (rc_mg != 0) rc = rc_mg;
    }
    g_g4liro_ctx.installed = 0;
    g_g4liro_ctx.last_valid = 0;
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

/* -------------------------------------------------------------------------
 * 无 libm 实时滑块调色计算与 Ping-Pong 银行构造
 * ------------------------------------------------------------------------- */

static inline int g4liro_validate_ec_exps(const uint8_t exps[9])
{
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < 9u; i++) {
        if (exps[i] > 6u) return -EINVAL;
        sum += (1u << exps[i]);
    }
    return (sum == 96u) ? 0 : -EINVAL;
}

static inline double g4liro_eval_ec_curve(const double x_phys[96], const double y_vals[96], double x)
{
    if (x <= 0.0) return 0.0;
    if (x <= x_phys[0]) return (x_phys[0] > 0.0) ? (y_vals[0] * (x / x_phys[0])) : y_vals[0];
    if (x >= x_phys[95]) return y_vals[95];
    for (uint32_t i = 0u; i < 95u; i++) {
        if (x <= x_phys[i + 1u]) {
            double dx = x_phys[i + 1u] - x_phys[i];
            if (dx <= 1e-9) return y_vals[i + 1u];
            double t = (x - x_phys[i]) / dx;
            return y_vals[i] + (y_vals[i + 1u] - y_vals[i]) * t;
        }
    }
    return y_vals[95];
}

static inline void g4liro_apply_tone_curve(uint32_t y96[96], const uint8_t exps[9], g4liro_adjust_t adj)
{
    double c_w = (double)adj.contrast * 0.055;
    double h_w = (double)adj.highlight * 0.055;
    double d_w = (double)adj.shadow * 0.065;
    double fade_lift = (double)adj.fade * 0.015;
    double x_phys[96];
    double y_orig[96];
    double y_work[96];

    if (exps && g4liro_validate_ec_exps(exps) == 0) {
        uint32_t idx = 0u;
        for (uint32_t s = 0u; s < 9u; s++) {
            uint32_t n = 1u << exps[s];
            double step = (double)g_zvp_stock_ec_seg_width[s] / (double)n;
            for (uint32_t j = 0u; j < n; j++) {
                x_phys[idx++] = (double)g_zvp_stock_ec_seg_start[s] + step * (double)(j + 1u);
            }
        }
    } else {
        for (uint32_t i = 0u; i < 96u; i++) {
            x_phys[i] = ((double)(i + 1u) / 96.0) * 8192.0;
        }
    }

    for (uint32_t i = 0u; i < 96u; i++) {
        y_orig[i] = g4liro_clamp_d((double)y96[i] / 65500.0, 0.0, 1.0);
        y_work[i] = y_orig[i];
    }

    /* 压高光 (highlights < 0) 解锁 x in (4096, 8192] 动态余量，做 Filmic Shoulder 软滚落 */
    if (adj.highlight < 0) {
        double h_amt = g4liro_clamp_d(-(double)adj.highlight / 9.0, 0.0, 1.0);
        uint32_t k_sat = 95u;
        double y_top = (double)y96[95];
        for (uint32_t i = 0u; i < 95u; i++) {
            if (y96[i] >= 65450u || (y_top > 32768.0 && y96[i] == y96[95])) {
                k_sat = i;
                break;
            }
        }
        double x_sat = x_phys[k_sat];
        if (x_sat < 8192.0 - 1.0) {
            double x_knee = x_sat * 0.25;
            double x_end = x_sat + (8192.0 - x_sat) * h_amt;
            double span_in = x_sat - x_knee;
            double span_out = x_end - x_knee;
            if (span_in > 1.0 && span_out > span_in) {
                for (uint32_t i = 0u; i < 96u; i++) {
                    double xi = x_phys[i];
                    if (xi > x_knee) {
                        double s = (xi - x_knee) / span_out;
                        if (s >= 1.0) {
                            y_work[i] = y_orig[k_sat];
                        } else {
                            double alpha = span_out / span_in;
                            double g = (alpha * s) / (1.0 + (alpha - 1.0) * s);
                            double x_src = x_knee + span_in * g;
                            y_work[i] = g4liro_eval_ec_curve(x_phys, y_orig, x_src);
                        }
                    }
                }
            }
        }
    }

    uint32_t prev_g = 0u;
    for (uint32_t i = 0u; i < 96u; i++) {
        double u = y_work[i];
        double v = u;
        if (adj.contrast > 0) {
            double s_curve = v * v * (3.0 - 2.0 * v);
            v = g4liro_clamp_d(v + (s_curve - v) * c_w * 1.4, 0.0, 1.0);
        } else if (adj.contrast < 0) {
            double s_curve = v * v * (3.0 - 2.0 * v);
            double toe_env = 4.0 * v * (1.0 - v);
            v = g4liro_clamp_d(v + (s_curve - v) * toe_env * c_w * 1.4, 0.0, 1.0);
        }
        if (adj.highlight != 0) {
            v = g4liro_clamp_d(v + (u * u) * (1.0 - u) * h_w, 0.0, 1.0);
        }
        if (adj.shadow != 0) {
            v = g4liro_clamp_d(v + ((1.0 - u) * (1.0 - u)) * u * d_w, 0.0, 1.0);
        }
        if (adj.fade > 0) {
            v = fade_lift + v * (1.0 - fade_lift);
        }
        int32_t q = g4liro_clamp_i32(g4liro_round_i32(g4liro_clamp_d(v, 0.0, 1.0) * 65500.0), 0, 65500);
        if (i > 0u && (uint32_t)q < prev_g) {
            q = (int32_t)prev_g;
        }
        y96[i] = (uint32_t)q;
        prev_g = (uint32_t)q;
    }
}

static inline int32_t g4liro_desat_lut3d_axis(int16_t c_axis, int32_t cur_delta, double pull)
{
    static const double k_c_scale = 0.75;
    double c_eff = (double)c_axis + (double)cur_delta * k_c_scale;
    if (g4liro_fabs_d(c_eff) <= 1e-6) return cur_delta;
    double c_target = c_eff * (1.0 - pull);
    if ((c_eff > 0.0 && c_target < 0.0) || (c_eff < 0.0 && c_target > 0.0)) {
        c_target = 0.0;
    }
    int32_t next_delta = g4liro_round_i32((c_target - (double)c_axis) / k_c_scale);
    double c_next = (double)c_axis + (double)next_delta * k_c_scale;
    if ((c_eff > 0.0 && c_next < 0.0) || (c_eff < 0.0 && c_next > 0.0)) {
        next_delta = (c_axis == 0) ? 0 : g4liro_round_i32(-(double)c_axis / k_c_scale);
        if ((c_eff > 0.0 && (double)c_axis + (double)next_delta * k_c_scale < 0.0) ||
            (c_eff < 0.0 && (double)c_axis + (double)next_delta * k_c_scale > 0.0)) {
            next_delta += (c_eff > 0.0) ? 1 : -1;
        }
    }
    return g4liro_clamp_i32(next_delta, -64, 63);
}

static inline void g4liro_build_adjusted_bank(
    const g4liro_preset_t *preset, g4liro_adjust_t raw_adj, uint32_t generation, zvp_color_bank_t *out_bank)
{
    g4liro_adjust_t adj;
    adj.contrast   = (int8_t)g4liro_clamp_i32((int32_t)raw_adj.contrast,   -9, 9);
    adj.highlight  = (int8_t)g4liro_clamp_i32((int32_t)raw_adj.highlight,  -9, 9);
    adj.shadow     = (int8_t)g4liro_clamp_i32((int32_t)raw_adj.shadow,     -9, 9);
    adj.fade       = (int8_t)g4liro_clamp_i32((int32_t)raw_adj.fade,        0, 9);
    adj.saturation = (int8_t)g4liro_clamp_i32((int32_t)raw_adj.saturation, -9, 9);

    memset(out_bank, 0, sizeof(*out_bank));
    out_bank->generation = generation;
    out_bank->ch_mask = preset->ch_mask;
    out_bank->flags = preset->flags | ZVP_COLOR_FLAG_RTOS_PP_PE_GUARD;
    memcpy(out_bank->photo_mat3x3, preset->photo_mat, sizeof(out_bank->photo_mat3x3));
    memcpy(out_bank->live_mat3x3, preset->live_mat, sizeof(out_bank->live_mat3x3));
    memcpy(out_bank->photo_coef8, preset->photo_coef, sizeof(out_bank->photo_coef8));
    memcpy(out_bank->live_coef8, preset->live_coef, sizeof(out_bank->live_coef8));
    out_bank->lut_blend_y = (preset->lut_blend_y > 0u) ? preset->lut_blend_y : 32u;
    out_bank->lut_blend_c = (preset->lut_blend_c > 0u) ? preset->lut_blend_c : 32u;
    out_bank->lut_mode_flag = (preset->lut_mode_flag > 0u) ? preset->lut_mode_flag : 1u;
    out_bank->lut_bypass_hi = preset->lut_bypass_hi;
    memcpy(out_bank->lut3d_hw, preset->lut3d_hw, sizeof(out_bank->lut3d_hw));
    memcpy(out_bank->ec_rec_sub0.y, preset->ec_sub0_y96, sizeof(out_bank->ec_rec_sub0.y));
    memcpy(out_bank->ec_rec_sub1.y, preset->ec_sub1_y96, sizeof(out_bank->ec_rec_sub1.y));
    for (uint32_t i = 0u; i < 9u; i++) {
        out_bank->ec_rec_sub0.exps[i] = preset->ec_sub0_exps[i];
        out_bank->ec_rec_sub1.exps[i] = preset->ec_sub1_exps[i];
    }
    out_bank->ec_rec_sub0.bit_depth = 12u;
    out_bank->ec_rec_sub0.flag0 = 0u;
    out_bank->ec_rec_sub0.flag1 = 1u;
    out_bank->ec_rec_sub0.flag2 = 1u;
    out_bank->ec_rec_sub1.bit_depth = 12u;
    out_bank->ec_rec_sub1.flag0 = 0u;
    out_bank->ec_rec_sub1.flag1 = 0u;
    out_bank->ec_rec_sub1.flag2 = 1u;

    int is_mono = g4liro_is_monochrome(preset->name, preset->photo_mat);
    if (is_mono) {
        memcpy(out_bank->live_mat3x3, preset->photo_mat, sizeof(out_bank->live_mat3x3));
        memcpy(out_bank->live_coef8, preset->photo_coef, sizeof(out_bank->live_coef8));
        out_bank->flags &= ~ZVP_COLOR_FLAG_DYN_CHROMA;
        out_bank->dyn_sat_mul_q10 = 1024u;
    } else if ((out_bank->ch_mask & ZVP_COLOR_CH_COEF8) != 0u) {
        int has_dyn = 0;
        for (uint32_t i = 0u; i < 8u; i++) {
            if (preset->dyn_d1[i] != 0 || preset->dyn_d2[i] != 0 || preset->dyn_ref_offset[i] != 0) {
                has_dyn = 1;
                break;
            }
        }
        if (has_dyn) {
            memcpy(out_bank->dyn_d1, preset->dyn_d1, sizeof(out_bank->dyn_d1));
            memcpy(out_bank->dyn_d2, preset->dyn_d2, sizeof(out_bank->dyn_d2));
            memcpy(out_bank->dyn_ref_offset, preset->dyn_ref_offset, sizeof(out_bank->dyn_ref_offset));
        } else {
            double r_diag_sum = 0.0;
            double ratio_diag[4];
            for (uint32_t i = 0u; i < 4u; i++) {
                ratio_diag[i] = g4liro_clamp_d(
                    (double)preset->photo_coef[4u + i] / (double)k_g4liro_stock_coef8_6500k[4u + i],
                    0.25, 1.85);
                r_diag_sum += ratio_diag[i];
            }
            double r_cross = g4liro_clamp_d(r_diag_sum * 0.25, 0.75, 1.25);
            for (uint32_t i = 0u; i < 8u; i++) {
                double si = (i < 4u) ? r_cross : ratio_diag[i - 4u];
                out_bank->dyn_d1[i] = (int16_t)g4liro_round_i32((double)k_g4liro_st_chroma_d1[i] * si);
                out_bank->dyn_d2[i] = (int16_t)g4liro_round_i32((double)k_g4liro_st_chroma_d2[i] * si);
                out_bank->dyn_ref_offset[i] = (int16_t)(
                    k_g4liro_st_corr_6500k[i] + g4liro_asr8((int32_t)out_bank->dyn_d1[i] * 337));
            }
        }
        out_bank->flags |= ZVP_COLOR_FLAG_DYN_CHROMA;
        out_bank->dyn_sat_mul_q10 = 1024u;
    }

    if (adj.contrast != 0 || adj.highlight != 0 || adj.shadow != 0 || adj.fade > 0) {
        g4liro_apply_tone_curve(out_bank->ec_rec_sub0.y, preset->ec_sub0_exps, adj);
        g4liro_apply_tone_curve(out_bank->ec_rec_sub1.y, preset->ec_sub1_exps, adj);
        out_bank->ch_mask |= ZVP_COLOR_CH_GAMMA96;
    }

    if (!is_mono && (adj.saturation != 0 || adj.contrast > 0)) {
        double sat_mul = 1.0;
        if (adj.saturation != 0) {
            sat_mul = g4liro_clamp_d(1.0 + (double)adj.saturation * 0.07, 0.25, 2.0);
        }
        if (adj.contrast > 0) {
            sat_mul *= g4liro_clamp_d(1.0 - 0.014 * (double)adj.contrast, 0.25, 1.0);
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            out_bank->photo_coef8[i] = (int16_t)g4liro_clamp_i32(
                g4liro_round_i32((double)out_bank->photo_coef8[i] * sat_mul), -255, 255);
            out_bank->live_coef8[i] = (int16_t)g4liro_clamp_i32(
                g4liro_round_i32((double)out_bank->live_coef8[i] * sat_mul), -255, 255);
        }
        for (uint32_t i = 4u; i < 8u; i++) {
            out_bank->photo_coef8[i] = (int16_t)g4liro_clamp_i32(
                g4liro_round_i32((double)out_bank->photo_coef8[i] * sat_mul), 0, 255);
            out_bank->live_coef8[i] = (int16_t)g4liro_clamp_i32(
                g4liro_round_i32((double)out_bank->live_coef8[i] * sat_mul), 0, 255);
        }
        if ((out_bank->flags & ZVP_COLOR_FLAG_DYN_CHROMA) != 0u) {
            out_bank->dyn_sat_mul_q10 = (uint16_t)g4liro_clamp_i32(
                g4liro_round_i32(1024.0 * sat_mul), 0, 2048);
        }
        if (sat_mul < 1.0 && (out_bank->ch_mask & ZVP_COLOR_CH_LUT3D) != 0u) {
            if (adj.highlight < 0) {
                for (uint32_t i = 0u; i < ZVP_COLOR_LUT3D_ENTRIES; i++) {
                    uint32_t w = out_bank->lut3d_hw[i];
                    int32_t dy  = g4liro_sign_ext7(w >> 16);
                    int32_t dcb = g4liro_round_i32((double)g4liro_sign_ext7(w >> 8) * sat_mul);
                    int32_t dcr = g4liro_round_i32((double)g4liro_sign_ext7(w) * sat_mul);
                    out_bank->lut3d_hw[i] = g4liro_pack_lut3d(dy, dcb, dcr);
                }
            } else {
                out_bank->lut_blend_c = (uint8_t)g4liro_clamp_i32(
                    g4liro_round_i32((double)out_bank->lut_blend_c * sat_mul), 1, 32);
            }
        }
    }

    if (!is_mono && adj.highlight < 0) {
        double max_pull = 0.12 * (g4liro_clamp_d(-(double)adj.highlight, 0.0, 9.0) / 9.0);
        if (max_pull > 1e-6 && (out_bank->ch_mask & ZVP_COLOR_CH_LUT3D) != 0u) {
            for (uint32_t iy = 3u; iy <= 4u; iy++) {
                double y_w = (iy == 4u) ? 1.0 : 0.50;
                for (uint32_t icb = 0u; icb < 9u; icb++) {
                    for (uint32_t icr = 0u; icr < 9u; icr++) {
                        int32_t dcbi = (int32_t)icb - 4;
                        int32_t dcri = (int32_t)icr - 4;
                        double sat_w = g4liro_clamp_d(((double)(dcbi * dcbi + dcri * dcri) - 2.0) / 16.0, 0.0, 1.0);
                        if (sat_w <= 0.0) continue;
                        uint16_t hw_idx = g_zvp_stock_lut3d_perm[iy * 81u + icb * 9u + icr];
                        if (hw_idx >= ZVP_COLOR_LUT3D_ENTRIES) continue;
                        double pull = max_pull * y_w * sat_w;
                        uint32_t w = out_bank->lut3d_hw[hw_idx];
                        int32_t dy  = g4liro_sign_ext7(w >> 16);
                        int32_t dcb = g4liro_desat_lut3d_axis(g_zvp_stock_lut3d_c_axis[icb], g4liro_sign_ext7(w >> 8), pull);
                        int32_t dcr = g4liro_desat_lut3d_axis(g_zvp_stock_lut3d_c_axis[icr], g4liro_sign_ext7(w), pull);
                        out_bank->lut3d_hw[hw_idx] = g4liro_pack_lut3d(dy, dcb, dcr);
                    }
                }
            }
        }
    }
}

/* -------------------------------------------------------------------------
 * 无锁 Ping-Pong SHM 发布与动态重同步
 * 返回值: 1 = LIRO 已激活接管; 0 = 已切至 BYPASS (OFF / 用户原生 PP); <0 = 硬件不可用/签名不符
 * ------------------------------------------------------------------------- */

static inline int g4liro_apply_look_locked(
    uint8_t g5_look_wire, g4liro_adjust_t adj, int user_pp_active, int enabled, const char *reason)
{
    g4liro_ensure_presets_inited();
    int slot = g4liro_slot_from_g5_wire(g5_look_wire);
    int custom_on = __atomic_load_n(&g_g4liro_custom_active, __ATOMIC_ACQUIRE);
    int want_active = (enabled != 0 && user_pp_active == 0 && (custom_on != 0 || slot >= 0));

    if (!want_active) {
        if (g_g4liro_ctx.last_valid && g_g4liro_ctx.last_mode_active == 0 &&
            g_g4liro_ctx.last_wire == g5_look_wire) {
            return 0;
        }
        if (g_g4liro_ctx.installed) {
            int rc = g4liro_phys_write32_verify_locked(
                ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, mode), ZVP_COLOR_MODE_BYPASS);
            if (rc != 0) return rc;
            g_g4liro_ctx.bypass_count++;
            logf_("G4LIRO: mode=BYPASS #%u reason=%s look=%s(0x%02x) pp=%d",
                  g_g4liro_ctx.bypass_count, reason ? reason : "?",
                  g4liro_name_from_g5_wire(g5_look_wire), (unsigned)g5_look_wire, user_pp_active);
        }
        g_g4liro_ctx.last_valid = 1;
        g_g4liro_ctx.last_mode_active = 0;
        g_g4liro_ctx.last_wire = g5_look_wire;
        g_g4liro_ctx.last_adj = adj;
        g_g4liro_ctx.last_preset_rev = g_g4liro_ctx.preset_revision;
        return 0;
    }

    /* If a WBI wake occurred since last apply, force reinstall even if 0x4074
     * arrives before the first drawFramebuffer tick. */
    uint32_t cur_wake_epoch = __atomic_load_n(&g4liro_wake_epoch, __ATOMIC_ACQUIRE);
    int wake_dirty = (cur_wake_epoch != g_g4liro_ctx.last_applied_wake_epoch) ? 1 : 0;
    if (wake_dirty) {
        g_g4liro_ctx.installed = 0;
        if (g_g4liro_ctx.install_count > 0u) {
            g_g4liro_ctx.failed = 0;
        }
    }

    int rc = g4liro_ensure_installed_locked();
    if (rc != 0) {
        return rc;
    }

    if (!wake_dirty && g_g4liro_ctx.last_valid && g_g4liro_ctx.last_mode_active == 1 &&
        g_g4liro_ctx.last_wire == g5_look_wire &&
        g_g4liro_ctx.last_preset_rev == g_g4liro_ctx.preset_revision &&
        memcmp(&g_g4liro_ctx.last_adj, &adj, sizeof(adj)) == 0) {
        return 1;
    }

    uint32_t next_bank = (g_g4liro_ctx.active_bank ^ 1u) & 1u;
    uint32_t next_gen  = g_g4liro_ctx.generation + 1u;
    zvp_color_bank_t *bank = (zvp_color_bank_t *)malloc(sizeof(*bank));
    if (!bank) return -ENOMEM;

    const g4liro_preset_t *preset = (custom_on != 0) ? &g_g4liro_custom_preset : &g_g4liro_presets[slot];
    g4liro_build_adjusted_bank(preset, adj, next_gen, bank);

    uint32_t bank_pa = ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, banks) +
                       next_bank * (uint32_t)sizeof(zvp_color_bank_t);
    rc = g4liro_phys_write_verify_locked(bank_pa, bank, sizeof(*bank));
    uint32_t ch_mask = bank->ch_mask;
    uint32_t flags = bank->flags;
    free(bank);
    if (rc != 0) return rc;

    rc = g4liro_phys_write32_verify_locked(
        ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, active_bank), next_bank);
    if (rc == 0) {
        rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, generation), next_gen);
    }
    if (rc == 0) {
        rc = g4liro_phys_write32_verify_locked(
            ZVP_COLOR_SHM_PA + (uint32_t)offsetof(zvp_color_shm_t, mode), ZVP_COLOR_MODE_ACTIVE);
    }
    if (rc != 0) return rc;

    g_g4liro_ctx.active_bank = next_bank;
    g_g4liro_ctx.generation = next_gen;
    g_g4liro_ctx.last_valid = 1;
    g_g4liro_ctx.last_mode_active = 1;
    g_g4liro_ctx.last_wire = g5_look_wire;
    g_g4liro_ctx.last_adj = adj;
    g_g4liro_ctx.last_preset_rev = g_g4liro_ctx.preset_revision;
    g_g4liro_ctx.last_applied_wake_epoch = cur_wake_epoch;
    g_g4liro_ctx.apply_count++;
    logf_("G4LIRO: apply #%u reason=%s look=%s(0x%02x) bank=%u gen=%u ch=0x%x flg=0x%x sliders=[c=%d h=%d s=%d f=%d sat=%d]",
          g_g4liro_ctx.apply_count, reason ? reason : "?",
          preset->name, (unsigned)g5_look_wire, next_bank, next_gen, ch_mask, flags,
          (int)adj.contrast, (int)adj.highlight, (int)adj.shadow, (int)adj.fade, (int)adj.saturation);
    return 1;
}

static inline int g4liro_apply_look(
    uint8_t g5_look_wire, g4liro_adjust_t adj, int user_pp_active, int enabled, const char *reason)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    int rc = g4liro_apply_look_locked(g5_look_wire, adj, user_pp_active, enabled, reason);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

static inline int g4liro_is_active_now(void)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    int act = (g_g4liro_ctx.installed && g_g4liro_ctx.last_valid && g_g4liro_ctx.last_mode_active);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return act;
}

static inline int g4liro_resync_if_active(const char *reason)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    int rc = 0;
    if (g_g4liro_ctx.last_valid && g_g4liro_ctx.last_mode_active) {
        /* The ISP loses its bank on resume even if the saved selection is unchanged. */
        g_g4liro_ctx.last_preset_rev = g_g4liro_ctx.preset_revision - 1u;
        rc = g4liro_apply_look_locked(
            g_g4liro_ctx.last_wire, g_g4liro_ctx.last_adj, 0, 1, reason ? reason : "resync");
    }
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

static inline int g4liro_apply_yap_grain_locked(uint8_t lv)
{
    if (lv > 5u) lv = 0u;
    if (lv == 0u && g_g4liro_ctx.cur_yap_grain == 0u) {
        return 0;
    }
    if (!g4liro_backend_available_locked()) {
        return -ENODEV;
    }
    uint8_t cur[G4LIRO_YAP_BLK_SZ];
    if (g4liro_phys_read_locked(G4LIRO_YAP_BASE_PA, cur, sizeof(cur)) != 0) {
        return -1;
    }
    if (cur[0x26] != 1u || cur[0x27] != 1u || cur[0x2c] != 1u || cur[0x2d] != 1u ||
        cur[0xe4] != 8u || cur[0x110] != 0x40u || cur[0x13c] != 0xd5u || cur[0x15c] != 1u) {
        return -2;
    }
    uint8_t apg[22], apm[6] = { 0u, 0u, 0u, 0u, 1u, 1u };
    uint8_t cor0[22] = {
        2u, 0u, 2u, 0u, 2u, 0u, 3u, 0u, 4u, 0u, 4u, 0u,
        5u, 0u, 6u, 0u, 8u, 0u, 12u, 0u, 12u, 0u
    };
    uint8_t cor1[4] = { 16u, 0u, 24u, 0u }, acm[12], yld = 0x80u;
    uint16_t gv = (lv == 0u) ? 0x40u : k_g4liro_yap[lv - 1u].apgain;
    uint16_t av = (lv == 0u) ? 2u : 1u;
    for (int i = 0; i < 11; ++i) {
        apg[i * 2] = (uint8_t)(gv & 0xffu);
        apg[i * 2 + 1] = (uint8_t)(gv >> 8);
    }
    for (int i = 0; i < 6; ++i) {
        acm[i * 2] = (uint8_t)(av & 0xffu);
        acm[i * 2 + 1] = 0u;
    }
    if (lv > 0u) {
        memcpy(apm, k_g4liro_yap[lv - 1u].apc_mask, 4u);
        memset(cor0, 0, sizeof(cor0));
        memset(cor1, 0, sizeof(cor1));
        yld = k_g4liro_yap[lv - 1u].yld_base;
    }
    const struct { uint32_t off; const void *p; size_t n; } ops[8] = {
        { 0x000u, apg, 22u }, { 0x028u, apm, 6u }, { 0x03cu, cor0, 22u }, { 0x06cu, cor1, 4u },
        { 0x07cu, cor0, 22u }, { 0x0a0u, cor1, 4u }, { 0x0b4u, &yld, 1u }, { 0x17au, acm, 12u }
    };
    for (int i = 0; i < 8; ++i) {
        if (memcmp(cur + ops[i].off, ops[i].p, ops[i].n) != 0 &&
            g4liro_phys_write_verify_locked(G4LIRO_YAP_BASE_PA + ops[i].off, ops[i].p, ops[i].n) != 0) {
            return -3;
        }
    }
    g_g4liro_ctx.cur_yap_grain = lv;
    return 0;
}

static inline int g4liro_apply_yap_grain(uint8_t lv)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    int rc = g4liro_apply_yap_grain_locked(lv);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

/* 128 帧只读 SHM 探活自愈：休眠唤醒后若 LIRO SHM 掉电清零或强制重放则自动重建并同步 YAP 颗粒 */
static uint32_t g4liro_resume_pending;

static inline void g4liro_request_resume(void)
{
    /* 递增 wake_epoch 阻断 0x4074 抢跑缓存短路，并保留有限重试预算 */
    (void)__atomic_add_fetch(&g4liro_wake_epoch, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g4liro_resume_pending, 16u, __ATOMIC_RELEASE);
}

static inline void g4liro_retry_resume(uint32_t budget)
{
    uint32_t empty = 0u;
    if (budget > 1u)
        (void)__atomic_compare_exchange_n(&g4liro_resume_pending, &empty, budget - 1u,
                                          0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

static inline int g4liro_poll_frame_tick(uint32_t frame_cnt, uint8_t want_yap_grain)
{
    uint32_t resume = __atomic_load_n(&g4liro_resume_pending, __ATOMIC_ACQUIRE);
    if ((frame_cnt & 127u) != 0u && !resume) return 0;
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    /* Own this request only. A concurrent wake retains its full budget. */
    resume = __atomic_exchange_n(&g4liro_resume_pending, 0u, __ATOMIC_ACQ_REL);
    int healed = 0;
    /* WBI 暖启动恢复 Linux DRAM 快照（SHM magic 可能仍在），但 RT-OS 协处理器冷重启会丢弃 LIRO 钩子；
     * 因此只要收到 resume，必须无条件清零 installed，强制后续重装 RT-OS 钩子。 */
    if (resume != 0u) {
        g_g4liro_ctx.installed = 0;
        if (g_g4liro_ctx.install_count > 0u) {
            g_g4liro_ctx.failed = 0;
        }
    }
    if (!g_g4liro_ctx.last_valid || !g_g4liro_ctx.last_mode_active) {
        if (resume != 0u) {
            g4liro_retry_resume(resume);
        }
        if (g4liro_backend_available_locked() && want_yap_grain != g_g4liro_ctx.cur_yap_grain) {
            (void)g4liro_apply_yap_grain_locked(want_yap_grain);
        }
        pthread_mutex_unlock(&g_g4liro_ctx.mu);
        return 0;
    }
    if (!g4liro_backend_available_locked()) {
        g4liro_retry_resume(resume);
        pthread_mutex_unlock(&g_g4liro_ctx.mu);
        return 0;
    }
    zvp_color_shm_t hdr;
    int read_rc = g4liro_phys_read_locked(ZVP_COLOR_SHM_PA, &hdr, offsetof(zvp_color_shm_t, orig_cap_fn));
    if (read_rc != 0) {
        g4liro_retry_resume(resume);
        pthread_mutex_unlock(&g_g4liro_ctx.mu);
        return 0;
    }
    int lost = (hdr.magic != ZVP_COLOR_MAGIC ||
                hdr.mode != ZVP_COLOR_MODE_ACTIVE || hdr.generation == 0u);
    /* A late RT-OS restart can restore the dispatch tables without clearing
     * Linux SHM. Sample one slot per table on each existing 128-frame tick.
     * Only a known stock entry triggers replay; the installer still validates
     * every slot before writing. A failed probe is not evidence of a reset. */
    if (!lost && !resume && (!g_g4liro_ctx.failed || g_g4liro_ctx.install_count > 0u)) {
        uint32_t tick = frame_cnt >> 7;
        uint32_t a = tick % ZVP_COLOR_CAP_ACTIVE_SLOTS;
        uint32_t b = tick % ZVP_COLOR_LIVE_ACTIVE_SLOTS;
        uint32_t cap, live;
        if (g4liro_phys_read32_locked(ZVP_COLOR_VMA_TO_PA(g_zvp_stock_cap_slot_vas[a]), &cap) == 0 &&
            g4liro_phys_read32_locked(ZVP_COLOR_VMA_TO_PA(g_zvp_stock_live_slot_vas[b]), &live) == 0 &&
            (cap == g_zvp_stock_cap_orig_fn[a] || live == g_zvp_stock_live_slot_orig_fn[b])) {
            lost = 1;
            if (g_g4liro_ctx.install_count > 0u) g_g4liro_ctx.failed = 0;
            logf_("G4LIRO: stock dispatch after wake cap[%u]=%08x live[%u]=%08x", a, cap, b, live);
        }
    }
    if (lost || resume) {
        if (lost) g_g4liro_ctx.installed = 0;
        g_g4liro_ctx.cur_yap_grain = 0u;
        g_g4liro_ctx.last_preset_rev = g_g4liro_ctx.preset_revision - 1u;
        int rc = g4liro_apply_look_locked(
            g_g4liro_ctx.last_wire, g_g4liro_ctx.last_adj, 0, 1, "wake_heal");
        if (rc != 1) {
            g4liro_retry_resume(resume);
            logf_("G4LIRO: wake replay failed rc=%d (retries_left=%u)", rc, resume > 0u ? (resume - 1u) : 0u);
            pthread_mutex_unlock(&g_g4liro_ctx.mu);
            return 0;
        }
        if (want_yap_grain > 0u) {
            (void)g4liro_apply_yap_grain_locked(want_yap_grain);
        }
        g_g4liro_ctx.wake_heal_count++;
        logf_("G4LIRO: wake_heal #%u restored active look (rc=%d yap=%u)",
              g_g4liro_ctx.wake_heal_count, rc, (unsigned)want_yap_grain);
        healed = 1;
    }
    if (want_yap_grain != g_g4liro_ctx.cur_yap_grain) {
        (void)g4liro_apply_yap_grain_locked(want_yap_grain);
    }
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return healed;
}

/* -------------------------------------------------------------------------
 * SD 卡运行时滤镜包覆盖加载：ZPLOOK01 v1/v2 & ZVLOOK01 v2 (02-sony-creative-11.bin)
 * ------------------------------------------------------------------------- */

static inline int g4liro_zvlook_build_ec_axis(const uint8_t exps[9], uint16_t x_out[96])
{
    static const uint16_t k_start[9] = { 0u, 32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u };
    static const uint16_t k_width[9] = { 32u, 32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u };
    uint32_t pos = 0u;
    for (uint32_t k = 0u; k < 9u; k++) {
        uint8_t e = exps[k];
        if (e > 6u) return 0;
        uint32_t n = 1u << e;
        if (pos + n > 96u) return 0;
        uint32_t step = (uint32_t)k_width[k] >> e;
        for (uint32_t j = 0u; j < n; j++) {
            uint32_t v = (uint32_t)k_start[k] + step * (j + 1u);
            x_out[pos++] = (uint16_t)((v > 8191u) ? 8191u : v);
        }
    }
    return (pos == 96u) ? 1 : 0;
}

static inline int g4liro_zvlook_resample_g0s1(const uint32_t src_10[96], uint32_t dst_10[96])
{
    static const uint8_t k_std_exps[9]  = { 2u, 2u, 3u, 4u, 4u, 4u, 4u, 3u, 3u };
    static const uint8_t k_g0s1_exps[9] = { 2u, 2u, 3u, 4u, 4u, 4u, 3u, 3u, 4u };
    uint16_t src_x[96], dst_x[96];
    if (!g4liro_zvlook_build_ec_axis(k_std_exps, src_x) ||
        !g4liro_zvlook_build_ec_axis(k_g0s1_exps, dst_x)) {
        return 0;
    }
    uint32_t j = 0u, prev = 0u;
    for (uint32_t i = 0u; i < 96u; i++) {
        uint16_t x = dst_x[i];
        while (j + 1u < 96u && src_x[j] < x) j++;
        uint32_t y;
        if (x <= src_x[0]) {
            y = src_10[0];
        } else if (x >= src_x[95]) {
            y = src_10[95];
        } else if (src_x[j] == x) {
            y = src_10[j];
        } else {
            uint32_t x0 = src_x[j - 1u], x1 = src_x[j];
            uint32_t y0 = src_10[j - 1u], y1 = src_10[j];
            uint32_t dx = x1 - x0;
            y = dx ? (y0 + ((y1 - y0) * (uint32_t)(x - x0) + (dx >> 1)) / dx) : y1;
        }
        if (y < prev) y = prev;
        if (y > 1023u) y = 1023u;
        dst_10[i] = y;
        prev = y;
    }
    return 1;
}

static inline int g4liro_parse_zplook_buf_locked(const uint8_t *buf, size_t size, int *out_updated)
{
    if (out_updated) *out_updated = 0;
    if (!buf || size < G4LIRO_ZPLOOK_HDR_SIZE + 4u) return -EINVAL;
    if (memcmp(buf, "ZPLOOK01", 8) != 0) return -EINVAL;

    uint32_t ver    = g4liro_rd32(buf + 8u);
    uint32_t count  = g4liro_rd32(buf + 12u);
    uint32_t stride = g4liro_rd32(buf + 16u);
    if (!((ver == 1u && (stride == G4LIRO_ZPLOOK_ENTRY_V1 || stride == 2604u)) ||
          (ver == 2u && stride == G4LIRO_ZPLOOK_ENTRY_V2))) {
        return -EINVAL;
    }
    if (count == 0u || (size_t)G4LIRO_ZPLOOK_HDR_SIZE + (size_t)count * (size_t)stride + 4u != size) {
        return -EINVAL;
    }
    if (g4liro_crc32(buf, size - 4u) != g4liro_rd32(buf + size - 4u)) {
        return -EBADMSG;
    }

    int updated = 0;
    for (uint32_t idx = 0u; idx < count; idx++) {
        const uint8_t *e = buf + G4LIRO_ZPLOOK_HDR_SIZE + (size_t)idx * (size_t)stride;
        if (ver >= 2u && g4liro_crc32(e, (size_t)stride - 4u) != g4liro_rd32(e + stride - 4u)) {
            return -EBADMSG;
        }
        if (ver == 1u && stride == 2604u) {
            uint32_t ecrc = g4liro_rd32(e + 2600u);
            if (ecrc != 0u && g4liro_crc32(e, 2600u) != ecrc) {
                return -EBADMSG;
            }
        }
        char ident[32];
        memcpy(ident, e, 32u);
        ident[31] = '\0';
        int slot = g4liro_slot_from_look_id(ident);
        if (slot < 0) continue;

        uint8_t exps0[9], exps1[9];
        memcpy(exps0, e + 2580u, 9u);
        memcpy(exps1, e + 2589u, 9u);
        if (g4liro_validate_ec_exps(exps0) != 0 || g4liro_validate_ec_exps(exps1) != 0) {
            continue;
        }

        g4liro_preset_t *dst = &g_g4liro_presets[slot];
        dst->ch_mask = g4liro_rd32(e + 112u);
        dst->flags   = g4liro_rd32(e + 116u);
        for (uint32_t i = 0u; i < 9u; i++) {
            dst->photo_mat[i] = g4liro_rd16s(e + 120u + i * 2u);
            dst->live_mat[i]  = g4liro_rd16s(e + 138u + i * 2u);
        }
        for (uint32_t i = 0u; i < 8u; i++) {
            dst->photo_coef[i] = g4liro_rd16s(e + 156u + i * 2u);
            dst->live_coef[i]  = g4liro_rd16s(e + 172u + i * 2u);
        }
        dst->lut_blend_y   = e[188] ? e[188] : 32u;
        dst->lut_blend_c   = e[189] ? e[189] : 32u;
        dst->lut_mode_flag = e[190] ? e[190] : 1u;
        dst->lut_bypass_hi = e[191];
        for (uint32_t i = 0u; i < ZVP_COLOR_LUT3D_ENTRIES; i++) {
            dst->lut3d_hw[i] = g4liro_rd32(e + 192u + i * 4u) & 0x007f7f7fu;
        }
        for (uint32_t i = 0u; i < 96u; i++) {
            dst->ec_sub0_y96[i] = g4liro_rd32(e + 1812u + i * 4u);
            dst->ec_sub1_y96[i] = g4liro_rd32(e + 2196u + i * 4u);
        }
        memcpy(dst->ec_sub0_exps, exps0, 9u);
        memcpy(dst->ec_sub1_exps, exps1, 9u);
        memset(dst->dyn_d1, 0, sizeof(dst->dyn_d1));
        memset(dst->dyn_d2, 0, sizeof(dst->dyn_d2));
        memset(dst->dyn_ref_offset, 0, sizeof(dst->dyn_ref_offset));

        int is_mono = g4liro_is_monochrome(ident, dst->photo_mat);
        if (!is_mono && ver >= 2u && stride >= G4LIRO_ZPLOOK_ENTRY_V2 &&
            (g4liro_rd32(e + 2600u) & 1u) != 0u) {
            for (uint32_t i = 0u; i < 8u; i++) {
                dst->dyn_d1[i] = g4liro_rd16s(e + 2604u + i * 2u);
                dst->dyn_d2[i] = g4liro_rd16s(e + 2620u + i * 2u);
                dst->dyn_ref_offset[i] = g4liro_rd16s(e + 2636u + i * 2u);
            }
            dst->flags |= ZVP_COLOR_FLAG_DYN_CHROMA;
        } else if (is_mono) {
            dst->flags &= ~ZVP_COLOR_FLAG_DYN_CHROMA;
        }
        updated++;
    }
    if (updated > 0) {
        g_g4liro_ctx.preset_revision++;
        g_g4liro_ctx.sd_override_count += (uint32_t)updated;
    }
    if (out_updated) *out_updated = updated;
    return 0;
}

static inline int g4liro_parse_zvlook_buf_locked(const uint8_t *buf, size_t size, int *out_updated)
{
    if (out_updated) *out_updated = 0;
    if (!buf || size < G4LIRO_ZVLOOK_HDR_SIZE + 4u) return -EINVAL;
    if (memcmp(buf, "ZVLOOK01", 8) != 0) return -EINVAL;

    uint32_t ver    = g4liro_rd32(buf + 8u);
    uint32_t count  = g4liro_rd32(buf + 12u);
    uint32_t stride = g4liro_rd32(buf + 16u);
    if (!((ver == 1u && stride == G4LIRO_ZVLOOK_ENTRY_V1) ||
          (ver == 2u && stride == G4LIRO_ZVLOOK_ENTRY_V2))) {
        return -EINVAL;
    }
    if (count == 0u || (size_t)G4LIRO_ZVLOOK_HDR_SIZE + (size_t)count * (size_t)stride + 4u != size) {
        return -EINVAL;
    }
    if (g4liro_crc32(buf, size - 4u) != g4liro_rd32(buf + size - 4u)) {
        return -EBADMSG;
    }

    static const uint8_t k_std_exps[9]  = { 2u, 2u, 3u, 4u, 4u, 4u, 4u, 3u, 3u };
    static const uint8_t k_g0s1_exps[9] = { 2u, 2u, 3u, 4u, 4u, 4u, 3u, 3u, 4u };
    int updated = 0;

    for (uint32_t idx = 0u; idx < count; idx++) {
        const uint8_t *e = buf + G4LIRO_ZVLOOK_HDR_SIZE + (size_t)idx * (size_t)stride;
        if (g4liro_crc32(e, (size_t)stride - 4u) != g4liro_rd32(e + stride - 4u)) {
            return -EBADMSG;
        }
        char ident[32];
        memcpy(ident, e, 32u);
        ident[31] = '\0';
        int slot = g4liro_slot_from_look_id(ident);
        if (slot < 0) continue;

        uint32_t flags_raw = g4liro_rd32(e + 100u);
        uint32_t grid_enabled = flags_raw & 1u;
        uint32_t gamma_std[96], gamma_g0s1[96];
        uint32_t prev_g = 0u;
        int bad_gamma = 0;
        for (uint32_t i = 0u; i < 96u; i++) {
            uint32_t y = g4liro_rd32(e + 148u + i * 4u);
            if (y > 1023u || (i > 0u && y < prev_g)) {
                bad_gamma = 1;
                break;
            }
            gamma_std[i] = y;
            prev_g = y;
        }
        if (bad_gamma || !g4liro_zvlook_resample_g0s1(gamma_std, gamma_g0s1)) {
            continue;
        }

        g4liro_preset_t *dst = &g_g4liro_presets[slot];
        dst->ch_mask = ZVP_COLOR_CH_MATRIX | ZVP_COLOR_CH_COEF8 | ZVP_COLOR_CH_GAMMA96 |
                       (grid_enabled ? ZVP_COLOR_CH_LUT3D : 0u);
        for (uint32_t i = 0u; i < 9u; i++) {
            int16_t m = g4liro_rd16s(e + 112u + i * 2u);
            dst->photo_mat[i] = m;
            dst->live_mat[i]  = m;
        }
        dst->lut_blend_y   = 32u;
        dst->lut_blend_c   = 32u;
        dst->lut_mode_flag = 1u;
        dst->lut_bypass_hi = 0u;
        for (uint32_t i = 0u; i < ZVP_COLOR_LUT3D_ENTRIES; i++) {
            dst->lut3d_hw[i] = grid_enabled ? (g4liro_rd32(e + 532u + i * 4u) & 0x007f7f7fu) : 0u;
        }
        memcpy(dst->ec_sub0_exps, k_std_exps, 9u);
        memcpy(dst->ec_sub1_exps, k_g0s1_exps, 9u);
        for (uint32_t i = 0u; i < 96u; i++) {
            uint32_t y0 = gamma_std[i] << 6;
            uint32_t y1 = gamma_g0s1[i] << 6;
            dst->ec_sub0_y96[i] = (y0 > 65500u) ? 65500u : y0;
            dst->ec_sub1_y96[i] = (y1 > 65500u) ? 65500u : y1;
        }

        int is_mono = g4liro_is_monochrome(ident, dst->photo_mat);
        if (ver == 2u) {
            const uint8_t *c24 = e + 2152u;
            for (uint32_t i = 0u; i < 8u; i++) {
                int16_t base = g4liro_rd16s(c24 + i * 2u);
                int16_t d1   = g4liro_rd16s(c24 + 16u + i * 2u);
                int16_t d2   = g4liro_rd16s(c24 + 32u + i * 2u);
                int32_t ref  = (int32_t)k_g4liro_st_corr_6500k[i] + g4liro_asr8((int32_t)d1 * 337);
                int32_t lo   = (i < 4u) ? -255 : 0;
                int16_t src  = (int16_t)g4liro_clamp_i32((int32_t)base + ref, lo, 255);
                dst->photo_coef[i] = src;
                dst->live_coef[i]  = src;
                dst->dyn_d1[i]     = is_mono ? 0 : d1;
                dst->dyn_d2[i]     = is_mono ? 0 : d2;
                dst->dyn_ref_offset[i] = is_mono ? 0 : (int16_t)ref;
            }
            dst->flags = is_mono ? 0u : ZVP_COLOR_FLAG_DYN_CHROMA;
        } else {
            for (uint32_t i = 0u; i < 8u; i++) {
                int32_t lo = (i < 4u) ? -255 : 0;
                int16_t src = (int16_t)g4liro_clamp_i32((int32_t)g4liro_rd16s(e + 132u + i * 2u), lo, 255);
                dst->photo_coef[i] = src;
                dst->live_coef[i]  = src;
                dst->dyn_d1[i] = 0;
                dst->dyn_d2[i] = 0;
                dst->dyn_ref_offset[i] = 0;
            }
            dst->flags = 0u;
        }
        updated++;
    }
    if (updated > 0) {
        g_g4liro_ctx.preset_revision++;
        g_g4liro_ctx.sd_override_count += (uint32_t)updated;
    }
    if (out_updated) *out_updated = updated;
    return 0;
}

static inline int g4liro_load_bundle_file_locked(const char *path, int is_zplook)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    off_t sz = lseek(fd, 0, SEEK_END);
    if (sz <= 24 || sz > (off_t)G4LIRO_MAX_BUNDLE_BYTES || lseek(fd, 0, SEEK_SET) != 0) {
        close(fd);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        close(fd);
        return -ENOMEM;
    }
    size_t rd_total = 0u;
    while (rd_total < (size_t)sz) {
        ssize_t n = read(fd, buf + rd_total, (size_t)sz - rd_total);
        if (n <= 0) break;
        rd_total += (size_t)n;
    }
    close(fd);
    if (rd_total != (size_t)sz) {
        free(buf);
        return -EIO;
    }
    int updated = 0;
    int rc = is_zplook
        ? g4liro_parse_zplook_buf_locked(buf, rd_total, &updated)
        : g4liro_parse_zvlook_buf_locked(buf, rd_total, &updated);
    free(buf);
    if (rc == 0 && updated > 0) {
        logf_("G4LIRO: 从 SD 包 '%s' (%s) 覆写 %d 档五代创意外观预设",
              path, is_zplook ? "ZPLOOK01" : "ZVLOOK01", updated);
        return updated;
    }
    if (rc != 0) {
        logf_("G4LIRO: SD 包 '%s' 校验失败 rc=%d，保持默认预设", path, rc);
    }
    return 0;
}

static inline int g4liro_load_sd_overrides(const char *sd_root)
{
    if (!sd_root || !*sd_root) return 0;
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    g4liro_ensure_presets_inited();
    int total = 0;
    char path[256];
    /* 先加载 Dino ZVLOOK01 v2 (02-sony-creative-11.bin)，再由 Nolan ZPLOOK01 (creative_looks.zplook) 补充或覆写 */
    if (snprintf(path, sizeof(path), "%s/ASTRA/looks/02-sony-creative-11.bin", sd_root) > 0) {
        int n = g4liro_load_bundle_file_locked(path, 0);
        if (n > 0) total += n;
    }
    if (snprintf(path, sizeof(path), "%s/ASTRA/looks/creative_looks.zplook", sd_root) > 0) {
        int n = g4liro_load_bundle_file_locked(path, 1);
        if (n > 0) total += n;
    }
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return total;
}

#include "g4host_bridge_isp_liro_packs.h"

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_ISP_LIRO_H */
