#ifndef ASTRA_RAMLIVE_R43_SDWAV_H
#define ASTRA_RAMLIVE_R43_SDWAV_H
/*
 * astra_ramlive_r43_sdwav.h —— 自定义快门音「SD 卡优先挂载 + 机身 /log/astra_g5/sounds 只读兜底」核心框架
 *
 * 这段代码证明什么：
 *   1. 严格执行两级优先级：先扫描 SD 卡 (Fsys B:/ASTRA/sounds、B:/SOUNDS 与 POSIX /mnt/sd/...)，
 *      后扫描机身 /log/astra_g5/sounds 兜底目录；单目录内按字典序稳定排序，跨目录按文件名不区分大小写去重
 *      （SD 卡同名 WAV 100% 优先覆盖机身兜底，格式化 SD 卡或无卡时自动无缝回退机身兜底）；
 *   2. 按需流式读取选定 WAV 转码为 Sony F0 落入 /tmp/astra_ramlive/shutter_active.bin 供双槽 DMM 硬件瞬发。
 */
#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include "astra_ramlive_r40_snd_data.h"

#define RL_R40_SND_BIN_PATH      "/tmp/astra_ramlive/shutter_active.bin"
#define RL_R40_LOG_SND_FALLBACK  "/log/astra_g5/sounds"
#define RL_R40_SND_MAX_SD        12u

typedef uint32_t (*rl_r40_fs_mnt_t)(void);
typedef int      (*rl_r40_fs_ff_t)(const char *, uint32_t, void *);
typedef int      (*rl_r40_fs_fn_t)(void *);
typedef int      (*rl_r40_fs_op_t)(const char *, int *, int);
typedef int      (*rl_r40_fs_rd_t)(int, void *, uint32_t);
typedef int      (*rl_r40_fs_cl_t)(int);
typedef struct { char fname[40]; char label[32]; char path[128]; uint8_t is_fsys; uint8_t is_sd; } rl_r40_sd_wav_t;

static volatile uint32_t g_rl_r40_sd_cnt = 0u, g_rl_r40_file_ready = 0u;
static volatile int      g_rl_r40_sd_scanned = 0, g_rl_r40_fs_inited = 0;
static rl_r40_sd_wav_t   g_rl_r40_sd_wavs[RL_R40_SND_MAX_SD];
static rl_r40_fs_mnt_t   g_rl_r40_f_mnt = NULL;
static rl_r40_fs_ff_t    g_rl_r40_f_ff  = NULL;
static rl_r40_fs_fn_t    g_rl_r40_f_fn  = NULL;
static rl_r40_fs_op_t    g_rl_r40_f_op  = NULL;
static rl_r40_fs_rd_t    g_rl_r40_f_rd  = NULL;
static rl_r40_fs_cl_t    g_rl_r40_f_cl  = NULL;

static void rl_r40_fsys_init_once(void)
{
    if (__atomic_load_n(&g_rl_r40_fs_inited, __ATOMIC_ACQUIRE)) return;
    g_rl_r40_f_mnt = (rl_r40_fs_mnt_t)dlsym(RTLD_DEFAULT, "Fsys_GetMountDrives");
    g_rl_r40_f_ff  = (rl_r40_fs_ff_t)dlsym(RTLD_DEFAULT, "Fsys_FindFirst");
    g_rl_r40_f_fn  = (rl_r40_fs_fn_t)dlsym(RTLD_DEFAULT, "Fsys_FindNext");
    g_rl_r40_f_op  = (rl_r40_fs_op_t)dlsym(RTLD_DEFAULT, "Fsys_Open");
    g_rl_r40_f_rd  = (rl_r40_fs_rd_t)dlsym(RTLD_DEFAULT, "Fsys_Read");
    g_rl_r40_f_cl  = (rl_r40_fs_cl_t)dlsym(RTLD_DEFAULT, "Fsys_Close");
    __atomic_store_n(&g_rl_r40_fs_inited, 1, __ATOMIC_RELEASE);
}

static int rl_r40_is_wav_name(const char *s)
{
    if (!s || s[0] == '.' || s[0] == ' ') return 0;
    size_t n = strlen(s);
    return (n >= 5u && s[n - 4u] == '.' && (s[n - 3u] == 'w' || s[n - 3u] == 'W') &&
            (s[n - 2u] == 'a' || s[n - 2u] == 'A') && (s[n - 1u] == 'v' || s[n - 1u] == 'V'));
}

static void rl_r40_sort_names(char names[][40], int n)
{
    for (int i = 1; i < n; ++i) {
        char key[40];
        memcpy(key, names[i], 40u);
        int j = i - 1;
        while (j >= 0 && strcasecmp(names[j], key) > 0) {
            memcpy(names[j + 1], names[j], 40u);
            --j;
        }
        memcpy(names[j + 1], key, 40u);
    }
}

static void rl_r40_format_wav_label(const char *fname, uint8_t is_sd, char out[32])
{
    const char *pfx = is_sd ? "SD:" : "机内:";
    if (strncasecmp(fname, "01_suha", 7u) == 0 || strcasecmp(fname, "suha.wav") == 0) {
        snprintf(out, 32u, "%s苏哈", pfx);
        return;
    }
    if (strncasecmp(fname, "02_burst", 8u) == 0 || strcasecmp(fname, "burst.wav") == 0) {
        snprintf(out, 32u, "%s连拍王", pfx);
        return;
    }
    char stem[20];
    memset(stem, 0, sizeof(stem));
    size_t n = strlen(fname), sl = (n > 4u) ? (n - 4u) : n;
    if (sl > 14u) sl = 14u;
    memcpy(stem, fname, sl);
    snprintf(out, 32u, "%s%s", pfx, stem);
}

static void rl_r40_add_sd_wav(const char *fname, const char *full, uint8_t is_fsys, uint8_t is_sd)
{
    uint32_t cnt = __atomic_load_n(&g_rl_r40_sd_cnt, __ATOMIC_ACQUIRE);
    if (cnt >= RL_R40_SND_MAX_SD) return;
    for (uint32_t i = 0u; i < cnt; ++i) {
        if (strcasecmp(g_rl_r40_sd_wavs[i].fname, fname) == 0) return;
    }
    snprintf(g_rl_r40_sd_wavs[cnt].fname, sizeof(g_rl_r40_sd_wavs[cnt].fname), "%s", fname);
    rl_r40_format_wav_label(fname, is_sd, g_rl_r40_sd_wavs[cnt].label);
    snprintf(g_rl_r40_sd_wavs[cnt].path, sizeof(g_rl_r40_sd_wavs[cnt].path), "%s", full);
    g_rl_r40_sd_wavs[cnt].is_fsys = is_fsys;
    g_rl_r40_sd_wavs[cnt].is_sd = is_sd;
    __atomic_store_n(&g_rl_r40_sd_cnt, cnt + 1u, __ATOMIC_RELEASE);
}

static void rl_r40_scan_posix_dir(const char *dir_path, uint8_t is_sd)
{
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    char names[24][40];
    int n = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL && n < 24) {
        if (rl_r40_is_wav_name(de->d_name) && strlen(de->d_name) < 40u) {
            snprintf(names[n++], 40u, "%s", de->d_name);
        }
    }
    closedir(dp);
    rl_r40_sort_names(names, n);
    for (int i = 0; i < n; ++i) {
        char full[128];
        snprintf(full, sizeof(full), "%s/%s", dir_path, names[i]);
        rl_r40_add_sd_wav(names[i], full, 0u, is_sd);
    }
}

static void rl_r40_scan_sd_wavs(void)
{
    if (__atomic_exchange_n(&g_rl_r40_sd_scanned, 1, __ATOMIC_ACQ_REL)) return;
    /* 第一优先级：SD 卡 (PrFILE2 B:/ 与 POSIX /mnt/sd) */
    rl_r40_fsys_init_once();
    rl_r40_fs_mnt_t f_mnt = g_rl_r40_f_mnt;
    rl_r40_fs_ff_t  f_ff  = g_rl_r40_f_ff;
    rl_r40_fs_fn_t  f_fn  = g_rl_r40_f_fn;
    if (f_mnt && f_ff && f_fn && (f_mnt() & 2u)) {
        static const char *const fdirs[4] = {
            "B:/ASTRA/sounds", "B:/SOUNDS", "B:/PRIVATE/M4ROOT/GENERAL/SOUNDS", "B:/PRIVATE/SONY/PRO/SOUNDS"
        };
        uint8_t *fi = (uint8_t *)calloc(1u, 2088u);
        if (fi) {
            for (int d = 0; d < 4; ++d) {
                char pat[64], names[24][40];
                int n = 0, guard = 0;
                snprintf(pat, sizeof(pat), "%s/*.*", fdirs[d]);
                memset(fi, 0, 2088u);
                if (f_ff(pat, 0x80u, fi) != 0) continue;
                do {
                    const char *fn = *(const char *const *)fi;
                    if (fn && (fi[38u] & 0x10u) == 0u && rl_r40_is_wav_name(fn) && strlen(fn) < 40u && n < 24) {
                        snprintf(names[n++], 40u, "%s", fn);
                    }
                } while (++guard < 24 && f_fn(fi) == 0);
                rl_r40_sort_names(names, n);
                for (int i = 0; i < n; ++i) {
                    char full[128];
                    snprintf(full, sizeof(full), "%s/%s", fdirs[d], names[i]);
                    rl_r40_add_sd_wav(names[i], full, 1u, 1u);
                }
            }
            free(fi);
        }
    }
    static const char *const pdirs_sd[4] = {
        "/mnt/sd/ASTRA/sounds", "/mnt/sd/SOUNDS", "/mnt/sd/PRIVATE/M4ROOT/GENERAL/SOUNDS", "/mnt/sd/PRIVATE/SONY/PRO/SOUNDS"
    };
    for (int d = 0; d < 4; ++d) rl_r40_scan_posix_dir(pdirs_sd[d], 1u);

    uint32_t sd_only = __atomic_load_n(&g_rl_r40_sd_cnt, __ATOMIC_ACQUIRE);
    /* 第二优先级：机身 /log/astra_g5/sounds 只读兜底（同名文件自动让位于已入表的 SD 卡版本） */
    rl_r40_scan_posix_dir(RL_R40_LOG_SND_FALLBACK, 0u);
    rl_r40_scan_posix_dir("/tmp/astra_ramlive/sounds", 0u);
    logf_("RL_R40_SND_SCAN: total=%u (sd=%u fallback=%u) src0='%s'",
          (unsigned)g_rl_r40_sd_cnt, (unsigned)sd_only, (unsigned)(g_rl_r40_sd_cnt - sd_only),
          g_rl_r40_sd_cnt ? g_rl_r40_sd_wavs[0].path : "NONE");
}

static int rl_r42_write_f0_for_idx(uint32_t idx)
{
    if (idx == 0u) { __atomic_store_n(&g_rl_r40_file_ready, 0u, __ATOMIC_RELEASE); return 0; }
    if (!__atomic_load_n(&g_rl_r40_sd_scanned, __ATOMIC_ACQUIRE)) rl_r40_scan_sd_wavs();
    uint32_t si = idx - 1u;
    if (si >= __atomic_load_n(&g_rl_r40_sd_cnt, __ATOMIC_ACQUIRE)) return -2;
    (void)mkdir("/tmp/astra_ramlive", 0755);
    uint8_t *buf = (uint8_t *)malloc(768u * 1024u);
    if (!buf) return -3;
    size_t got = 0u;
    if (g_rl_r40_sd_wavs[si].is_fsys) {
        rl_r40_fsys_init_once();
        rl_r40_fs_op_t f_op = g_rl_r40_f_op;
        rl_r40_fs_rd_t f_rd = g_rl_r40_f_rd;
        rl_r40_fs_cl_t f_cl = g_rl_r40_f_cl;
        int h = -1;
        if (f_op && f_rd && f_cl &&
            (f_op(g_rl_r40_sd_wavs[si].path, &h, 0) == 0 || f_op(g_rl_r40_sd_wavs[si].path, &h, 1) == 0) && h >= 0) {
            while (got < 768u * 1024u) {
                int r = f_rd(h, buf + got, (uint32_t)((768u * 1024u - got > 32768u) ? 32768u : (768u * 1024u - got)));
                if (r <= 0) break;
                got += (size_t)r;
            }
            f_cl(h);
        }
    } else {
        int fd = open(g_rl_r40_sd_wavs[si].path, O_RDONLY);
        if (fd >= 0) { ssize_t r = read(fd, buf, 768u * 1024u); if (r > 0) got = (size_t)r; close(fd); }
    }
    int wrc = (got > 44u) ? rl_r40_wav_to_f0_file(buf, got, RL_R40_SND_BIN_PATH) : -4;
    free(buf);
    if (wrc != 0) return wrc;
    __atomic_store_n(&g_rl_r40_file_ready, 1u, __ATOMIC_RELEASE);
    return 0;
}

static size_t rl_r45_read_f0_into_buf(uint8_t *va, size_t max_sz)
{
    int fd = open(RL_R40_SND_BIN_PATH, O_RDONLY);
    if (fd < 0) return 0u;
    size_t got = 0u;
    while (got < max_sz) {
        ssize_t r = read(fd, va + got, max_sz - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got < max_sz) memset(va + got, 0, max_sz - got);
    return got;
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R43_SDWAV_H */
