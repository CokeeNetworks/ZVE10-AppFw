#ifndef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
#define G4HOST_BRIDGE_ISP_LIRO_PACKS_H

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * g4host_bridge_isp_liro_packs.h —— 多滤镜包流式扫描与 10+2 创意外观槽位动态映射引擎
 *
 * 支持两种 SD 卡滤镜包格式（均零 malloc 按需 pread 单条流式读取）：
 *   1. Dino `ZVLOOK01` v1 (2156B) / v2 (2204B) —— `.bin` / `.zvlook`
 *   2. Nolan `ZPLOOK01` v1 (2600B / 2604B 含条目 CRC32) / v2 (2656B) —— `.zplook`
 *
 * 扫描目录顺序：<sd>/ASTRA/luts → <sd>/ASTRA/looks → <sd>/ZVC
 * 第 0 组固定为「原厂五代创意外观」(12 款 ST..SE + FL2 + FL3)；
 * 超过 26 款的滤镜包自动按 26 款/组分页（最多 12 组 = 1 原厂 + 11 SD 分页）。
 */

#include <dirent.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G4LIRO_ZPLOOK_ENTRY_V1_CRC  2604u
#define G4LIRO_PACK_MAX_GROUPS      12u
#define G4LIRO_PACK_MAX_LOOKS       26u
#define G4LIRO_PACK_MAX_FILE_BYTES  (4u * 1024u * 1024u)
#define G4LIRO_PACK_MAX_DIR_FILES   32u
#define G4LIRO_PACK_MAX_ENTRY_BYTES 2660u

#define G4LIRO_PACK_FMT_BUILTIN     0u
#define G4LIRO_PACK_FMT_ZPLOOK      1u
#define G4LIRO_PACK_FMT_ZVLOOK      2u

typedef struct {
    uint8_t  fmt;
    uint32_t ver;
    uint32_t stride;
    uint32_t hdr_size;
    uint32_t entry_base;
    uint32_t look_cnt;
    char     path[256];
    char     title[40];
    char     names[G4LIRO_PACK_MAX_LOOKS][40];
} g4liro_pack_group_t;

typedef struct {
    int (*is_mounted)(uint8_t drv);
    int (*find_first)(const char *pattern, uint32_t attr, void *dstat);
    int (*find_next)(void *dstat);
    int (*f_open)(const char *path, uint32_t *out_fd, uint32_t mode);
    int (*f_read)(uint32_t fd, void *buf, uint32_t len);
    int (*f_close)(uint32_t fd);
} g4liro_pf2_ops_t;

static g4liro_pack_group_t g_g4liro_pack_grps[G4LIRO_PACK_MAX_GROUPS];
static volatile uint32_t   g_g4liro_pack_grp_cnt   = 0u;
static volatile uint32_t   g_g4liro_pack_cur_grp   = 0u;
static volatile uint32_t   g_g4liro_pack_cur_look  = 0u;
static char                g_g4liro_slot_display_names[G4LIRO_PRESET_COUNT][40];
static g4liro_pf2_ops_t    g_g4liro_pf2_ops        = {0};

static inline void g4liro_set_pf2_ops(const g4liro_pf2_ops_t *ops)
{
    if (ops) {
        g_g4liro_pf2_ops = *ops;
    } else {
        memset(&g_g4liro_pf2_ops, 0, sizeof(g_g4liro_pf2_ops));
    }
}

static inline int g4liro_path_is_pf2(const char *path)
{
    return (path != NULL &&
            (path[0] == 'A' || path[0] == 'a') &&
            path[1] == ':' && path[2] == '/');
}

static inline int g4liro_pack_has_ext_ci(const char *name)
{
    if (!name || name[0] == '\0' || name[0] == '.') {
        return 0;
    }
    const char *dot = strrchr(name, '.');
    if (!dot) {
        return 0;
    }
    return (g4liro_str_eq_ci(dot, ".zplook") ||
            g4liro_str_eq_ci(dot, ".zvlook") ||
            g4liro_str_eq_ci(dot, ".bin") ||
            g4liro_str_eq_ci(dot, ".zpl") ||
            g4liro_str_eq_ci(dot, ".zvl"));
}

static inline void g4liro_pack_copy_label(char dst[40], const char *src, size_t max_src)
{
    size_t i = 0u;
    if (src != NULL) {
        while (i < 39u && i < max_src && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static inline void g4liro_pack_make_title(const char *fname, uint32_t page, uint32_t total_pages, char out[40])
{
    const char *base = strrchr(fname, '/');
    base = base ? (base + 1) : fname;
    char stem[40];
    size_t n = 0u;
    while (n < 32u && base[n] != '\0') {
        stem[n] = base[n];
        n++;
    }
    stem[n] = '\0';
    char *dot = strrchr(stem, '.');
    if (dot != NULL) {
        *dot = '\0';
    }
    if (total_pages > 1u) {
        (void)snprintf(out, 40u, "%.28s(%u/%u)", stem, (unsigned)page, (unsigned)total_pages);
    } else {
        (void)snprintf(out, 40u, "%.39s", stem);
    }
}

static inline void g4liro_packs_init_builtin_locked(void)
{
    g4liro_ensure_presets_inited();
    if (__atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE) > 0u) {
        return;
    }
    memset(&g_g4liro_pack_grps[0], 0, sizeof(g_g4liro_pack_grps[0]));
    g_g4liro_pack_grps[0].fmt = G4LIRO_PACK_FMT_BUILTIN;
    g_g4liro_pack_grps[0].look_cnt = G4LIRO_PRESET_COUNT;
    (void)snprintf(g_g4liro_pack_grps[0].title, sizeof(g_g4liro_pack_grps[0].title), "%s", "原厂五代创意外观");
    for (uint32_t i = 0u; i < G4LIRO_PRESET_COUNT; i++) {
        const char *nm = g_g4liro_builtin_presets[i].name ? g_g4liro_builtin_presets[i].name : "?";
        g4liro_pack_copy_label(g_g4liro_pack_grps[0].names[i], nm, 39u);
    }
    __atomic_store_n(&g_g4liro_pack_grp_cnt, 1u, __ATOMIC_RELEASE);
}

static inline int g4liro_decode_zplook_entry(
    const uint8_t *e, uint32_t ver, uint32_t stride,
    g4liro_preset_t *dst, char out_ident[32], char out_name[64])
{
    if (!e || !dst) {
        return -EINVAL;
    }
    if (!((ver == 1u && (stride == G4LIRO_ZPLOOK_ENTRY_V1 || stride == G4LIRO_ZPLOOK_ENTRY_V1_CRC)) ||
          (ver == 2u && stride == G4LIRO_ZPLOOK_ENTRY_V2))) {
        return -EINVAL;
    }
    if (ver >= 2u) {
        if (g4liro_crc32(e, (size_t)stride - 4u) != g4liro_rd32(e + stride - 4u)) {
            return -EBADMSG;
        }
    } else if (stride == G4LIRO_ZPLOOK_ENTRY_V1_CRC) {
        uint32_t ecrc = g4liro_rd32(e + 2600u);
        if (ecrc != 0u && g4liro_crc32(e, 2600u) != ecrc) {
            return -EBADMSG;
        }
    }

    char ident[32];
    char name[64];
    memcpy(ident, e, 32u);
    ident[31] = '\0';
    memcpy(name, e + 32u, 64u);
    name[63] = '\0';

    uint8_t exps0[9], exps1[9];
    memcpy(exps0, e + 2580u, 9u);
    memcpy(exps1, e + 2589u, 9u);
    if (g4liro_validate_ec_exps(exps0) != 0 || g4liro_validate_ec_exps(exps1) != 0) {
        return -EBADMSG;
    }

    uint8_t saved_wire = dst->g5_wire;
    const char *saved_name = dst->name;
    dst->g5_wire = saved_wire;
    dst->name    = saved_name;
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
    if (is_mono) {
        memcpy(dst->live_mat, dst->photo_mat, sizeof(dst->live_mat));
        memcpy(dst->live_coef, dst->photo_coef, sizeof(dst->live_coef));
        dst->flags &= ~ZVP_COLOR_FLAG_DYN_CHROMA;
    } else if (ver >= 2u && stride >= G4LIRO_ZPLOOK_ENTRY_V2 &&
               (g4liro_rd32(e + 2600u) & 1u) != 0u) {
        for (uint32_t i = 0u; i < 8u; i++) {
            dst->dyn_d1[i] = g4liro_rd16s(e + 2604u + i * 2u);
            dst->dyn_d2[i] = g4liro_rd16s(e + 2620u + i * 2u);
            dst->dyn_ref_offset[i] = g4liro_rd16s(e + 2636u + i * 2u);
        }
        dst->flags |= ZVP_COLOR_FLAG_DYN_CHROMA;
    }
    if (out_ident) memcpy(out_ident, ident, 32u);
    if (out_name)  memcpy(out_name, name, 64u);
    return 0;
}

static inline int g4liro_decode_zvlook_entry(
    const uint8_t *e, uint32_t ver, uint32_t stride,
    g4liro_preset_t *dst, char out_ident[32], char out_name[64])
{
    if (!e || !dst) {
        return -EINVAL;
    }
    if (!((ver == 1u && stride == G4LIRO_ZVLOOK_ENTRY_V1) ||
          (ver == 2u && stride == G4LIRO_ZVLOOK_ENTRY_V2))) {
        return -EINVAL;
    }
    if (g4liro_crc32(e, (size_t)stride - 4u) != g4liro_rd32(e + stride - 4u)) {
        return -EBADMSG;
    }

    char ident[32];
    char name[64];
    memcpy(ident, e, 32u);
    ident[31] = '\0';
    memcpy(name, e + 32u, 64u);
    name[63] = '\0';

    uint32_t flags_raw = g4liro_rd32(e + 100u);
    uint32_t grid_enabled = flags_raw & 1u;
    uint32_t gamma_std[96], gamma_g0s1[96];
    uint32_t prev_g = 0u;
    for (uint32_t i = 0u; i < 96u; i++) {
        uint32_t y = g4liro_rd32(e + 148u + i * 4u);
        if (y > 1023u || (i > 0u && y < prev_g)) {
            return -EBADMSG;
        }
        gamma_std[i] = y;
        prev_g = y;
    }
    if (!g4liro_zvlook_resample_g0s1(gamma_std, gamma_g0s1)) {
        return -EBADMSG;
    }

    static const uint8_t k_std_exps[9]  = { 2u, 2u, 3u, 4u, 4u, 4u, 4u, 3u, 3u };
    static const uint8_t k_g0s1_exps[9] = { 2u, 2u, 3u, 4u, 4u, 4u, 3u, 3u, 4u };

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
    if (out_ident) memcpy(out_ident, ident, 32u);
    if (out_name)  memcpy(out_name, name, 64u);
    return 0;
}

static inline int g4liro_pf2_read_exact(uint32_t pfd, void *dst, size_t len)
{
    uint8_t *out = (uint8_t *)dst;
    size_t done = 0u;
    while (done < len) {
        uint32_t chunk = (uint32_t)(len - done);
        if (chunk > 4096u) chunk = 4096u;
        int n = g_g4liro_pf2_ops.f_read(pfd, out + done, chunk);
        if (n <= 0) {
            return -EIO;
        }
        done += (size_t)n;
    }
    return 0;
}

static inline int g4liro_pf2_skip_exact(uint32_t pfd, size_t skip_bytes)
{
    uint8_t scratch[512];
    size_t left = skip_bytes;
    while (left > 0u) {
        uint32_t chunk = (left > sizeof(scratch)) ? (uint32_t)sizeof(scratch) : (uint32_t)left;
        int n = g_g4liro_pf2_ops.f_read(pfd, scratch, chunk);
        if (n <= 0) {
            return -EIO;
        }
        left -= (size_t)n;
    }
    return 0;
}

static inline int g4liro_pf2_read_at(const char *path, size_t off, void *dst, size_t len)
{
    if (!g_g4liro_pf2_ops.f_open || !g_g4liro_pf2_ops.f_read || !g_g4liro_pf2_ops.f_close) {
        return -ENOSYS;
    }
    uint32_t pfd = 0u;
    if (g_g4liro_pf2_ops.f_open(path, &pfd, 0x1u) != 0) {
        return -ENOENT;
    }
    int rc = 0;
    if (off > 0u) {
        rc = g4liro_pf2_skip_exact(pfd, off);
    }
    if (rc == 0 && len > 0u) {
        rc = g4liro_pf2_read_exact(pfd, dst, len);
    }
    (void)g_g4liro_pf2_ops.f_close(pfd);
    return rc;
}

static inline int g4liro_pack_read_entry_locked(
    const g4liro_pack_group_t *g, uint32_t local_idx,
    g4liro_preset_t *dst, char out_ident[32], char out_name[64])
{
    if (!g || !dst || local_idx >= g->look_cnt) {
        return -EINVAL;
    }
    if (g->fmt == G4LIRO_PACK_FMT_BUILTIN) {
        if (local_idx >= G4LIRO_PRESET_COUNT) return -EINVAL;
        *dst = g_g4liro_builtin_presets[local_idx];
        if (out_ident) {
            (void)snprintf(out_ident, 32u, "%s", dst->name ? dst->name : "");
        }
        if (out_name) {
            (void)snprintf(out_name, 64u, "%s", dst->name ? dst->name : "");
        }
        return 0;
    }
    if (g->stride == 0u || g->stride > G4LIRO_PACK_MAX_ENTRY_BYTES) {
        return -EINVAL;
    }
    uint8_t ebuf[G4LIRO_PACK_MAX_ENTRY_BYTES];
    size_t off_sz = (size_t)(g->hdr_size + (g->entry_base + local_idx) * g->stride);
    if (g4liro_path_is_pf2(g->path)) {
        int prc = g4liro_pf2_read_at(g->path, off_sz, ebuf, (size_t)g->stride);
        if (prc != 0) {
            return prc;
        }
    } else {
        int sd_tok = 0;
#ifdef G4HOST_ASTRA_CONFIG_H
        if (strncmp(g->path, G4ASTRA_SD_MNT_DIR "/", sizeof(G4ASTRA_SD_MNT_DIR)) == 0 ||
            strncmp(g->path, "/mnt/sd/", 8u) == 0) {
            sd_tok = g4astra_sd_mount_ro_acquire("liro_pack");
        }
#endif
        int fd = open(g->path, O_RDONLY);
        if (fd < 0) {
            int err = -errno;
#ifdef G4HOST_ASTRA_CONFIG_H
            g4astra_sd_mount_ro_release(sd_tok, "liro_pack");
#else
            (void)sd_tok;
#endif
            return err;
        }
        off_t off = (off_t)off_sz;
        size_t done = 0u;
        while (done < (size_t)g->stride) {
            ssize_t n = pread(fd, ebuf + done, (size_t)g->stride - done, off + (off_t)done);
            if (n <= 0) {
                close(fd);
#ifdef G4HOST_ASTRA_CONFIG_H
                g4astra_sd_mount_ro_release(sd_tok, "liro_pack");
#endif
                return -EIO;
            }
            done += (size_t)n;
        }
        close(fd);
#ifdef G4HOST_ASTRA_CONFIG_H
        g4astra_sd_mount_ro_release(sd_tok, "liro_pack");
#endif
    }

    if (g->fmt == G4LIRO_PACK_FMT_ZPLOOK) {
        return g4liro_decode_zplook_entry(ebuf, g->ver, g->stride, dst, out_ident, out_name);
    }
    if (g->fmt == G4LIRO_PACK_FMT_ZVLOOK) {
        return g4liro_decode_zvlook_entry(ebuf, g->ver, g->stride, dst, out_ident, out_name);
    }
    return -EINVAL;
}

static inline int g4liro_pack_add_file_locked(const char *full_path, const char *base_name)
{
    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (gcnt >= G4LIRO_PACK_MAX_GROUPS) {
        return 0;
    }
    struct stat st;
    if (stat(full_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return 0;
    }
    if (st.st_size < 28 || (uint64_t)st.st_size > G4LIRO_PACK_MAX_FILE_BYTES) {
        return 0;
    }
    int fd = open(full_path, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    uint8_t hdr[24];
    ssize_t hn = pread(fd, hdr, sizeof(hdr), 0);
    if (hn < 20) {
        close(fd);
        return 0;
    }

    uint8_t  fmt = 0u;
    uint32_t ver = 0u, count = 0u, stride = 0u, hdr_sz = 0u;
    if (memcmp(hdr, "ZPLOOK01", 8) == 0 && hn == 24) {
        ver    = g4liro_rd32(hdr + 8u);
        count  = g4liro_rd32(hdr + 12u);
        stride = g4liro_rd32(hdr + 16u);
        hdr_sz = G4LIRO_ZPLOOK_HDR_SIZE;
        if ((ver == 1u && (stride == G4LIRO_ZPLOOK_ENTRY_V1 || stride == G4LIRO_ZPLOOK_ENTRY_V1_CRC)) ||
            (ver == 2u && stride == G4LIRO_ZPLOOK_ENTRY_V2)) {
            fmt = G4LIRO_PACK_FMT_ZPLOOK;
        }
    } else if (memcmp(hdr, "ZVLOOK01", 8) == 0) {
        ver    = g4liro_rd32(hdr + 8u);
        count  = g4liro_rd32(hdr + 12u);
        stride = g4liro_rd32(hdr + 16u);
        hdr_sz = G4LIRO_ZVLOOK_HDR_SIZE;
        if ((ver == 1u && stride == G4LIRO_ZVLOOK_ENTRY_V1) ||
            (ver == 2u && stride == G4LIRO_ZVLOOK_ENTRY_V2)) {
            fmt = G4LIRO_PACK_FMT_ZVLOOK;
        }
    }
    if (fmt == 0u || count == 0u ||
        (uint64_t)hdr_sz + (uint64_t)count * (uint64_t)stride + 4u != (uint64_t)st.st_size) {
        close(fd);
        return 0;
    }

    uint32_t total_pages = (count + G4LIRO_PACK_MAX_LOOKS - 1u) / G4LIRO_PACK_MAX_LOOKS;
    int added = 0;
    for (uint32_t p = 0u; p < total_pages && gcnt < G4LIRO_PACK_MAX_GROUPS; p++) {
        uint32_t base_idx = p * G4LIRO_PACK_MAX_LOOKS;
        uint32_t page_cnt = count - base_idx;
        if (page_cnt > G4LIRO_PACK_MAX_LOOKS) {
            page_cnt = G4LIRO_PACK_MAX_LOOKS;
        }
        g4liro_pack_group_t *g = &g_g4liro_pack_grps[gcnt];
        memset(g, 0, sizeof(*g));
        g->fmt = fmt;
        g->ver = ver;
        g->stride = stride;
        g->hdr_size = hdr_sz;
        g->entry_base = base_idx;
        g->look_cnt = page_cnt;
        (void)snprintf(g->path, sizeof(g->path), "%s", full_path);
        g4liro_pack_make_title(base_name, p + 1u, total_pages, g->title);

        for (uint32_t k = 0u; k < page_cnt; k++) {
            uint8_t meta[96];
            off_t off = (off_t)(hdr_sz + (base_idx + k) * stride);
            if (pread(fd, meta, sizeof(meta), off) != (ssize_t)sizeof(meta)) {
                (void)snprintf(g->names[k], sizeof(g->names[k]), "Look %u", (unsigned)(base_idx + k + 1u));
            } else {
                const char *ident = (const char *)meta;
                const char *name  = (const char *)(meta + 32u);
                if (name[0] != '\0') {
                    g4liro_pack_copy_label(g->names[k], name, 63u);
                } else if (ident[0] != '\0') {
                    g4liro_pack_copy_label(g->names[k], ident, 31u);
                } else {
                    (void)snprintf(g->names[k], sizeof(g->names[k]), "Look %u", (unsigned)(base_idx + k + 1u));
                }
            }
        }
        gcnt++;
        added++;
    }
    close(fd);
    __atomic_store_n(&g_g4liro_pack_grp_cnt, gcnt, __ATOMIC_RELEASE);
    return added;
}

static inline int g4liro_pack_basename_seen_locked(const char seen[][64], uint32_t seen_cnt, const char *name)
{
    for (uint32_t i = 0u; i < seen_cnt; i++) {
        if (g4liro_str_eq_ci(seen[i], name)) {
            return 1;
        }
    }
    return 0;
}

static inline int g4liro_pack_add_pf2_file_locked(const char *pf2_path, const char *base_name)
{
    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (gcnt >= G4LIRO_PACK_MAX_GROUPS) {
        return 0;
    }
    if (!g_g4liro_pf2_ops.f_open || !g_g4liro_pf2_ops.f_read || !g_g4liro_pf2_ops.f_close) {
        return 0;
    }
    uint32_t pfd = 0u;
    if (g_g4liro_pf2_ops.f_open(pf2_path, &pfd, 0x1u) != 0) {
        return 0;
    }
    uint8_t hdr[24];
    int hn = g_g4liro_pf2_ops.f_read(pfd, hdr, sizeof(hdr));
    if (hn < 20) {
        (void)g_g4liro_pf2_ops.f_close(pfd);
        return 0;
    }

    uint8_t  fmt = 0u;
    uint32_t ver = 0u, count = 0u, stride = 0u, hdr_sz = 0u;
    if (memcmp(hdr, "ZPLOOK01", 8) == 0 && hn == 24) {
        ver    = g4liro_rd32(hdr + 8u);
        count  = g4liro_rd32(hdr + 12u);
        stride = g4liro_rd32(hdr + 16u);
        hdr_sz = G4LIRO_ZPLOOK_HDR_SIZE;
        if ((ver == 1u && (stride == G4LIRO_ZPLOOK_ENTRY_V1 || stride == G4LIRO_ZPLOOK_ENTRY_V1_CRC)) ||
            (ver == 2u && stride == G4LIRO_ZPLOOK_ENTRY_V2)) {
            fmt = G4LIRO_PACK_FMT_ZPLOOK;
        }
    } else if (memcmp(hdr, "ZVLOOK01", 8) == 0) {
        ver    = g4liro_rd32(hdr + 8u);
        count  = g4liro_rd32(hdr + 12u);
        stride = g4liro_rd32(hdr + 16u);
        hdr_sz = G4LIRO_ZVLOOK_HDR_SIZE;
        if ((ver == 1u && stride == G4LIRO_ZVLOOK_ENTRY_V1) ||
            (ver == 2u && stride == G4LIRO_ZVLOOK_ENTRY_V2)) {
            fmt = G4LIRO_PACK_FMT_ZVLOOK;
        }
    }
    uint64_t expected_sz = (uint64_t)hdr_sz + (uint64_t)count * (uint64_t)stride + 4u;
    if (fmt == 0u || count == 0u || stride < 96u || expected_sz > G4LIRO_PACK_MAX_FILE_BYTES) {
        (void)g_g4liro_pf2_ops.f_close(pfd);
        return 0;
    }

    /* 顺序单遍读取：若 hdr_sz==20 而初次读入 24B，先将多读出的 4B 拼入第 0 条 meta */
    uint32_t max_store = (G4LIRO_PACK_MAX_GROUPS - gcnt) * G4LIRO_PACK_MAX_LOOKS;
    uint32_t total_pages = (count + G4LIRO_PACK_MAX_LOOKS - 1u) / G4LIRO_PACK_MAX_LOOKS;
    uint32_t base_gcnt = gcnt;
    uint32_t pages_to_add = total_pages;
    if (pages_to_add > (G4LIRO_PACK_MAX_GROUPS - base_gcnt)) {
        pages_to_add = G4LIRO_PACK_MAX_GROUPS - base_gcnt;
    }
    for (uint32_t p = 0u; p < pages_to_add; p++) {
        uint32_t base_idx = p * G4LIRO_PACK_MAX_LOOKS;
        uint32_t page_cnt = count - base_idx;
        if (page_cnt > G4LIRO_PACK_MAX_LOOKS) page_cnt = G4LIRO_PACK_MAX_LOOKS;
        g4liro_pack_group_t *g = &g_g4liro_pack_grps[base_gcnt + p];
        memset(g, 0, sizeof(*g));
        g->fmt = fmt;
        g->ver = ver;
        g->stride = stride;
        g->hdr_size = hdr_sz;
        g->entry_base = base_idx;
        g->look_cnt = page_cnt;
        (void)snprintf(g->path, sizeof(g->path), "%s", pf2_path);
        g4liro_pack_make_title(base_name, p + 1u, total_pages, g->title);
    }

    uint32_t carry = (uint32_t)hn - hdr_sz; /* 0 (ZPLOOK) 或 4 (ZVLOOK) */
    int io_ok = 1;
    for (uint32_t idx = 0u; idx < count; idx++) {
        uint8_t meta[96];
        size_t have = 0u;
        if (idx == 0u && carry > 0u) {
            memcpy(meta, hdr + hdr_sz, carry);
            have = carry;
        }
        if (g4liro_pf2_read_exact(pfd, meta + have, sizeof(meta) - have) != 0) {
            io_ok = 0;
            break;
        }
        if (idx < max_store) {
            uint32_t p = idx / G4LIRO_PACK_MAX_LOOKS;
            uint32_t k = idx % G4LIRO_PACK_MAX_LOOKS;
            g4liro_pack_group_t *g = &g_g4liro_pack_grps[base_gcnt + p];
            const char *ident = (const char *)meta;
            const char *name  = (const char *)(meta + 32u);
            if (name[0] != '\0') {
                g4liro_pack_copy_label(g->names[k], name, 63u);
            } else if (ident[0] != '\0') {
                g4liro_pack_copy_label(g->names[k], ident, 31u);
            } else {
                (void)snprintf(g->names[k], sizeof(g->names[k]), "Look %u", (unsigned)(idx + 1u));
            }
        }
        if (g4liro_pf2_skip_exact(pfd, (size_t)(stride - 96u)) != 0) {
            io_ok = 0;
            break;
        }
    }
    if (io_ok) {
        uint8_t tail[5];
        if (g4liro_pf2_read_exact(pfd, tail, 4u) != 0) {
            io_ok = 0;
        } else {
            /* 严格核对文件精确结束（不允许尾部多余字节） */
            int extra = g_g4liro_pf2_ops.f_read(pfd, tail + 4u, 1u);
            if (extra > 0) {
                io_ok = 0;
            }
        }
    }
    (void)g_g4liro_pf2_ops.f_close(pfd);
    if (!io_ok) {
        return 0;
    }
    __atomic_store_n(&g_g4liro_pack_grp_cnt, base_gcnt + pages_to_add, __ATOMIC_RELEASE);
    logf_("DG7_PACK groups=%u looks=%u fmt=%u ver=%u path=%s",
          (unsigned)pages_to_add, (unsigned)count, (unsigned)fmt, (unsigned)ver, pf2_path);
    return (int)pages_to_add;
}

static const char *const k_g4liro_scan_dirs[12] = {
    "ASTRA/luts", "ASTRA/looks", "ZVC",
    "ZVP", "PRIVATE/SONY/PRO/LUT", "ASTRA",
    "LUT", "LUTS", "LOOKS", "ZVP/LUT", "ZVP/LUTS", ""
};

/* DG7-LUT: 通过四代 PrFILE2 (A:/) 直接枚举 12 个标准目录并加载滤镜包，兼容 exFAT SDXC 与零挂载竞争 */
static inline int g4liro_scan_pf2_packs(void)
{
    if (!g_g4liro_pf2_ops.is_mounted || !g_g4liro_pf2_ops.find_first ||
        !g_g4liro_pf2_ops.find_next || !g_g4liro_pf2_ops.f_open ||
        !g_g4liro_pf2_ops.f_read || !g_g4liro_pf2_ops.f_close) {
        return -ENOSYS;
    }
    if (!g_g4liro_pf2_ops.is_mounted((uint8_t)'A')) {
        return -EAGAIN;
    }
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    __atomic_store_n(&g_g4liro_pack_grp_cnt, 0u, __ATOMIC_RELEASE);
    g4liro_packs_init_builtin_locked();

    char seen[G4LIRO_PACK_MAX_DIR_FILES][64];
    uint32_t seen_cnt = 0u;
    int sd_added = 0;
    uint8_t dstat[0x828];

    for (uint32_t di = 0u; di < 12u; di++) {
        const char *dir_rel = k_g4liro_scan_dirs[di];
        char pat[128];
        if (dir_rel[0] != '\0') {
            (void)snprintf(pat, sizeof(pat), "A:/%s/*.*", dir_rel);
        } else {
            (void)snprintf(pat, sizeof(pat), "A:/*.*");
        }
        memset(dstat, 0, sizeof(dstat));
        int frc = g_g4liro_pf2_ops.find_first(pat, 0x80u, dstat);
        if (frc != 0 && dir_rel[0] != '\0') {
            (void)snprintf(pat, sizeof(pat), "A:/%s/*.ZPL*", dir_rel);
            memset(dstat, 0, sizeof(dstat));
            frc = g_g4liro_pf2_ops.find_first(pat, 0x80u, dstat);
        }
        if (frc != 0) {
            continue;
        }

        char fnames[G4LIRO_PACK_MAX_DIR_FILES][64];
        uint32_t fcnt = 0u;
        for (uint32_t guard = 0u; guard < 512u && fcnt < G4LIRO_PACK_MAX_DIR_FILES; guard++) {
            const char *nm = NULL;
            memcpy(&nm, dstat, sizeof(nm));
            uint8_t attr = dstat[0x26u];
            if (nm != NULL && nm[0] != '\0' && (attr & 0x18u) == 0u &&
                g4liro_pack_has_ext_ci(nm) &&
                !g4liro_pack_basename_seen_locked(seen, seen_cnt, nm)) {
                (void)snprintf(fnames[fcnt], sizeof(fnames[fcnt]), "%s", nm);
                fcnt++;
            }
            if (g_g4liro_pf2_ops.find_next(dstat) != 0) {
                break;
            }
        }

        for (uint32_t i = 1u; i < fcnt; i++) {
            char tmp[64];
            memcpy(tmp, fnames[i], sizeof(tmp));
            int j = (int)i - 1;
            while (j >= 0 && strcmp(fnames[j], tmp) > 0) {
                memcpy(fnames[j + 1], fnames[j], sizeof(tmp));
                j--;
            }
            memcpy(fnames[j + 1], tmp, sizeof(tmp));
        }

        uint32_t dir_groups = 0u;
        for (uint32_t i = 0u; i < fcnt; i++) {
            char fpath[256];
            int nw = (dir_rel[0] != '\0')
                ? snprintf(fpath, sizeof(fpath), "A:/%s/%s", dir_rel, fnames[i])
                : snprintf(fpath, sizeof(fpath), "A:/%s", fnames[i]);
            if (nw >= (int)sizeof(fpath)) {
                continue;
            }
            int added = g4liro_pack_add_pf2_file_locked(fpath, fnames[i]);
            if (added > 0) {
                sd_added += added;
                dir_groups += (uint32_t)added;
                if (seen_cnt < G4LIRO_PACK_MAX_DIR_FILES) {
                    (void)snprintf(seen[seen_cnt], sizeof(seen[seen_cnt]), "%s", fnames[i]);
                    seen_cnt++;
                }
            }
            if (__atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE) >= G4LIRO_PACK_MAX_GROUPS) {
                break;
            }
        }
        if (dir_groups > 0u) {
            logf_("DG7_SCAN dir=%s groups=%u", dir_rel[0] ? dir_rel : "/", (unsigned)dir_groups);
        }
        if (__atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE) >= G4LIRO_PACK_MAX_GROUPS) {
            break;
        }
    }

    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_g4liro_pack_cur_grp, __ATOMIC_ACQUIRE) >= gcnt) {
        __atomic_store_n(&g_g4liro_pack_cur_grp, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4liro_pack_cur_look, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4liro_custom_active, 0, __ATOMIC_RELEASE);
    }
    logf_("G4LIRO_PACKS: PF2 scanned %u groups (sd=%d) from A:/", gcnt, sd_added);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return (int)gcnt;
}

static inline int g4liro_scan_sd_packs(const char *sd_root)
{
    if (!sd_root || !*sd_root) {
        return 0;
    }
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    __atomic_store_n(&g_g4liro_pack_grp_cnt, 0u, __ATOMIC_RELEASE);
    g4liro_packs_init_builtin_locked();

    char seen[G4LIRO_PACK_MAX_DIR_FILES][64];
    uint32_t seen_cnt = 0u;
    int sd_added = 0;

    for (uint32_t di = 0u; di < 12u; di++) {
        char dpath[256];
        int nw = (k_g4liro_scan_dirs[di][0] != '\0')
            ? snprintf(dpath, sizeof(dpath), "%s/%s", sd_root, k_g4liro_scan_dirs[di])
            : snprintf(dpath, sizeof(dpath), "%s", sd_root);
        if (nw >= (int)sizeof(dpath)) {
            continue;
        }
        DIR *dir = opendir(dpath);
        if (!dir) {
            continue;
        }
        char fnames[G4LIRO_PACK_MAX_DIR_FILES][64];
        uint32_t fcnt = 0u;
        struct dirent *de;
        while ((de = readdir(dir)) != NULL && fcnt < G4LIRO_PACK_MAX_DIR_FILES) {
            if (!g4liro_pack_has_ext_ci(de->d_name)) {
                continue;
            }
            if (g4liro_pack_basename_seen_locked(seen, seen_cnt, de->d_name)) {
                continue;
            }
            (void)snprintf(fnames[fcnt], sizeof(fnames[fcnt]), "%s", de->d_name);
            fcnt++;
        }
        closedir(dir);

        /* 字典序插入排序，保证跨文件系统分页顺序稳定 */
        for (uint32_t i = 1u; i < fcnt; i++) {
            char tmp[64];
            memcpy(tmp, fnames[i], sizeof(tmp));
            int j = (int)i - 1;
            while (j >= 0 && strcmp(fnames[j], tmp) > 0) {
                memcpy(fnames[j + 1], fnames[j], sizeof(tmp));
                j--;
            }
            memcpy(fnames[j + 1], tmp, sizeof(tmp));
        }

        for (uint32_t i = 0u; i < fcnt; i++) {
            char fpath[256];
            if (snprintf(fpath, sizeof(fpath), "%s/%s", dpath, fnames[i]) >= (int)sizeof(fpath)) {
                continue;
            }
            int added = g4liro_pack_add_file_locked(fpath, fnames[i]);
            if (added > 0) {
                sd_added += added;
                if (seen_cnt < G4LIRO_PACK_MAX_DIR_FILES) {
                    (void)snprintf(seen[seen_cnt], sizeof(seen[seen_cnt]), "%s", fnames[i]);
                    seen_cnt++;
                }
            }
            if (__atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE) >= G4LIRO_PACK_MAX_GROUPS) {
                break;
            }
        }
        if (__atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE) >= G4LIRO_PACK_MAX_GROUPS) {
            break;
        }
    }

    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_g4liro_pack_cur_grp, __ATOMIC_ACQUIRE) >= gcnt) {
        __atomic_store_n(&g_g4liro_pack_cur_grp, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4liro_pack_cur_look, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4liro_custom_active, 0, __ATOMIC_RELEASE);
    }
    logf_("G4LIRO_PACKS: scanned %u groups (sd=%d) from '%s'", gcnt, sd_added, sd_root);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return (int)gcnt;
}

static inline int g4liro_pack_load_group_to_slots_locked(uint32_t grp)
{
    g4liro_packs_init_builtin_locked();
    memcpy(g_g4liro_presets, g_g4liro_builtin_presets, sizeof(g_g4liro_presets));
    for (uint32_t s = 0u; s < G4LIRO_PRESET_COUNT; s++) {
        g_g4liro_slot_display_names[s][0] = '\0';
    }
    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (grp == 0u || grp >= gcnt) {
        g_g4liro_ctx.preset_revision++;
        return 0;
    }

    const g4liro_pack_group_t *g = &g_g4liro_pack_grps[grp];
    uint8_t filled[G4LIRO_PRESET_COUNT];
    uint8_t used_entry[G4LIRO_PACK_MAX_LOOKS];
    memset(filled, 0, sizeof(filled));
    memset(used_entry, 0, sizeof(used_entry));
    int mapped = 0;

    /* 第一遍：同名 Sony 创意外观精确落入原槽位 (ST..SE, FL2, FL3) */
    for (uint32_t k = 0u; k < g->look_cnt; k++) {
        g4liro_preset_t tmp;
        char ident[32], name[64];
        memset(&tmp, 0, sizeof(tmp));
        if (g4liro_pack_read_entry_locked(g, k, &tmp, ident, name) != 0) {
            continue;
        }
        int slot = g4liro_slot_from_look_id(ident);
        if (slot >= 0 && slot < (int)G4LIRO_PRESET_COUNT && !filled[slot]) {
            uint8_t wire = g_g4liro_builtin_presets[slot].g5_wire;
            g_g4liro_presets[slot] = tmp;
            g_g4liro_presets[slot].g5_wire = wire;
            g4liro_pack_copy_label(g_g4liro_slot_display_names[slot],
                                   (name[0] != '\0') ? name : g->names[k], 63u);
            g_g4liro_presets[slot].name = g_g4liro_slot_display_names[slot];
            filled[slot] = 1u;
            used_entry[k] = 1u;
            mapped++;
        }
    }

    /* 第二遍：非 Sony 胶片包顺序填入剩余空槽位 (ST..FL3) */
    uint32_t next_slot = 0u;
    for (uint32_t k = 0u; k < g->look_cnt; k++) {
        if (used_entry[k]) {
            continue;
        }
        while (next_slot < G4LIRO_PRESET_COUNT && filled[next_slot]) {
            next_slot++;
        }
        if (next_slot >= G4LIRO_PRESET_COUNT) {
            break;
        }
        g4liro_preset_t tmp;
        char ident[32], name[64];
        memset(&tmp, 0, sizeof(tmp));
        if (g4liro_pack_read_entry_locked(g, k, &tmp, ident, name) != 0) {
            continue;
        }
        uint8_t wire = g_g4liro_builtin_presets[next_slot].g5_wire;
        g_g4liro_presets[next_slot] = tmp;
        g_g4liro_presets[next_slot].g5_wire = wire;
        g4liro_pack_copy_label(g_g4liro_slot_display_names[next_slot],
                               (name[0] != '\0') ? name : g->names[k], 63u);
        g_g4liro_presets[next_slot].name = g_g4liro_slot_display_names[next_slot];
        filled[next_slot] = 1u;
        next_slot++;
        mapped++;
    }

    g_g4liro_ctx.preset_revision++;
    logf_("G4LIRO_PACKS: mapped %d looks from grp=%u '%s' into 12 Creative Look slots",
          mapped, (unsigned)grp, g->title);
    return mapped;
}

static inline int g4liro_pack_load_custom_locked(uint32_t grp, uint32_t look_1based)
{
    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (look_1based == 0u || grp >= gcnt) {
        __atomic_store_n(&g_g4liro_custom_active, 0, __ATOMIC_RELEASE);
        return 0;
    }
    const g4liro_pack_group_t *g = &g_g4liro_pack_grps[grp];
    if (look_1based > g->look_cnt) {
        __atomic_store_n(&g_g4liro_custom_active, 0, __ATOMIC_RELEASE);
        return -EINVAL;
    }
    g4liro_preset_t tmp;
    char ident[32], name[64];
    memset(&tmp, 0, sizeof(tmp));
    int rc = g4liro_pack_read_entry_locked(g, look_1based - 1u, &tmp, ident, name);
    if (rc != 0) {
        __atomic_store_n(&g_g4liro_custom_active, 0, __ATOMIC_RELEASE);
        return rc;
    }
    const char *label = (name[0] != '\0') ? name : g->names[look_1based - 1u];
    g4liro_pack_copy_label(g_g4liro_custom_name, label, 63u);
    g_g4liro_custom_preset = tmp;
    g_g4liro_custom_preset.name = g_g4liro_custom_name;
    __atomic_store_n(&g_g4liro_custom_active, 1, __ATOMIC_RELEASE);
    return 1;
}

static inline int g4liro_pack_set_group(int grp)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    g4liro_packs_init_builtin_locked();
    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    uint32_t target = (grp < 0) ? 0u : ((uint32_t)grp >= gcnt ? (gcnt - 1u) : (uint32_t)grp);
    __atomic_store_n(&g_g4liro_pack_cur_grp, target, __ATOMIC_RELEASE);
    (void)g4liro_pack_load_group_to_slots_locked(target);

    uint32_t cur_look = __atomic_load_n(&g_g4liro_pack_cur_look, __ATOMIC_ACQUIRE);
    if (cur_look > 0u) {
        uint32_t lcnt = g_g4liro_pack_grps[target].look_cnt;
        if (cur_look > lcnt) {
            cur_look = (lcnt > 0u) ? 1u : 0u;
            __atomic_store_n(&g_g4liro_pack_cur_look, cur_look, __ATOMIC_RELEASE);
        }
        (void)g4liro_pack_load_custom_locked(target, cur_look);
        g_g4liro_ctx.preset_revision++;
    }

    uint8_t wire = g_g4liro_ctx.last_valid ? g_g4liro_ctx.last_wire : 0x00u;
    g4liro_adjust_t adj = g_g4liro_ctx.last_adj;
    int rc = g4liro_apply_look_locked(wire, adj, 0, 1, "pack_grp");
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

static inline int g4liro_pack_set_look(int look_1based)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    g4liro_packs_init_builtin_locked();
    uint32_t grp = __atomic_load_n(&g_g4liro_pack_cur_grp, __ATOMIC_ACQUIRE);
    uint32_t gcnt = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (grp >= gcnt) {
        grp = 0u;
        __atomic_store_n(&g_g4liro_pack_cur_grp, 0u, __ATOMIC_RELEASE);
    }
    uint32_t lcnt = g_g4liro_pack_grps[grp].look_cnt;
    uint32_t target = (look_1based <= 0) ? 0u : ((uint32_t)look_1based > lcnt ? lcnt : (uint32_t)look_1based);
    __atomic_store_n(&g_g4liro_pack_cur_look, target, __ATOMIC_RELEASE);
    if (target == 0u) {
        __atomic_store_n(&g_g4liro_custom_active, 0, __ATOMIC_RELEASE);
    } else {
        (void)g4liro_pack_load_custom_locked(grp, target);
    }
    g_g4liro_ctx.preset_revision++;
    uint8_t wire = g_g4liro_ctx.last_valid ? g_g4liro_ctx.last_wire : 0x00u;
    g4liro_adjust_t adj = g_g4liro_ctx.last_adj;
    int rc = g4liro_apply_look_locked(wire, adj, 0, 1, (target == 0u) ? "pack_follow" : "pack_look");
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

static inline int g4liro_pack_get_grp_cnt(void)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    g4liro_packs_init_builtin_locked();
    int n = (int)__atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return (n > 0) ? n : 1;
}

static inline int g4liro_pack_get_cur_grp(void)
{
    uint32_t g = __atomic_load_n(&g_g4liro_pack_cur_grp, __ATOMIC_ACQUIRE);
    uint32_t n = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    return (n > 0u && g < n) ? (int)g : 0;
}

static inline const char *g4liro_pack_get_grp_name(int grp)
{
    uint32_t n = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (grp >= 0 && (uint32_t)grp < n) {
        return g_g4liro_pack_grps[grp].title;
    }
    return (grp == 0) ? "原厂五代创意外观" : "未加载滤镜包";
}

static inline int g4liro_pack_get_look_cnt(int grp)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    g4liro_packs_init_builtin_locked();
    uint32_t n = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    int rc = (grp >= 0 && (uint32_t)grp < n) ? (int)g_g4liro_pack_grps[grp].look_cnt : 0;
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
    return rc;
}

static inline int g4liro_pack_get_cur_look(void)
{
    return (int)__atomic_load_n(&g_g4liro_pack_cur_look, __ATOMIC_ACQUIRE);
}

static inline const char *g4liro_pack_get_look_name(int grp, int idx_0based)
{
    uint32_t n = __atomic_load_n(&g_g4liro_pack_grp_cnt, __ATOMIC_ACQUIRE);
    if (grp >= 0 && (uint32_t)grp < n &&
        idx_0based >= 0 && (uint32_t)idx_0based < g_g4liro_pack_grps[grp].look_cnt) {
        return g_g4liro_pack_grps[grp].names[idx_0based];
    }
    return "未加载滤镜";
}

static inline const char *g4liro_pack_get_slot_label(int slot)
{
    if (slot >= 0 && slot < (int)G4LIRO_PRESET_COUNT &&
        g_g4liro_slot_display_names[slot][0] != '\0') {
        return g_g4liro_slot_display_names[slot];
    }
    return NULL;
}

static inline void g4liro_packs_reset_for_test(void)
{
    pthread_mutex_lock(&g_g4liro_ctx.mu);
    memset(g_g4liro_pack_grps, 0, sizeof(g_g4liro_pack_grps));
    memset(g_g4liro_slot_display_names, 0, sizeof(g_g4liro_slot_display_names));
    memset(&g_g4liro_custom_preset, 0, sizeof(g_g4liro_custom_preset));
    g_g4liro_custom_name[0] = '\0';
    __atomic_store_n(&g_g4liro_custom_active, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4liro_pack_grp_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4liro_pack_cur_grp, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4liro_pack_cur_look, 0u, __ATOMIC_RELEASE);
    g4liro_packs_init_builtin_locked();
    pthread_mutex_unlock(&g_g4liro_ctx.mu);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_ISP_LIRO_PACKS_H */
