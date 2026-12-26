/**
 * @file g4host_astra_config.h
 * @brief ZV-E10 Gen4->Gen5 ASTRA 热配置 (/setting/astra/astra.ini)、SD 卡同步与自动日志导出 (F8-A)
 *
 * 设计要点：
 * 1. 冷启动期零阻塞读取机身持久区 /setting/astra/astra.ini（约 <1ms，不等待 SD 卡挂载）；
 * 2. 运行期检测到 SD 卡挂载（如 /mnt/sd）后后台同步：
 *    - 若 <sd>/ASTRA/astra.ini 存在且与机身版本不同，原子写入机身并刷新运行时配置；
 *    - 若 <sd>/ASTRA/astra.ini 尚不存在，自动生成带中文/英文说明的标准模板供用户用电脑或手机修改；
 *    - 若 auto_export_logs=1，将 /log/astra/ 下 version.txt / boot*.log / failcnt / crash*
 *      自动拷出至 <sd>/ASTRA/logs/（单文件有界复制，单原子 .tmp + rename，绝不阻塞主线程）。
 * 3. 严格仅依赖 GLIBC_2.4 基础 POSIX 符号，所有函数加 static inline 以避免编译警告与符号污染。
 */

#ifndef G4HOST_ASTRA_CONFIG_H
#define G4HOST_ASTRA_CONFIG_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/mount.h>

#ifdef __cplusplus
extern "C" {
#endif

static void logf_(const char *fmt, ...);

#define G4ASTRA_CFG_MAX_INI_BYTES    (16u * 1024u)
#define G4ASTRA_CFG_MAX_LOG_BYTES    (4u * 1024u * 1024u)

typedef struct {
    int      efcs;
    int      silent_shutter;
    int      cont_hi_plus;
    int      force_photo;
    int      no_fallback;
    int      auto_export_logs;
    int      kv_debounce_ms;
    int      enter_rec_synth_on_err;
    int      usb_conflict_wait_ms;
    int      boot_still_guard;
    int      disp_histogram;
    int      vlog_hw_keys;
    uint32_t mode_key_code;
    int      selfie_osd_xor;
    int      selfie_tp_xor;
    int      unlock_emount;
    int      lens_comp_auto;
    int      model_wait_ms;
    int      allow_in_camera_format;
    int      creative_look_pp;
    int      creative_look_liro;
    int      anti_flicker;
    int      uvc_streaming;
    int      usb_spoof_zv1m2;
    int      ble_spoof_u0;
    int      bt_debug;
    int      hdmi_clean_output;
    int      hide_iem_nag;
    int      oobe_on_fresh_kv;
    int      ui60_touch_opt;
    int      touch_fullscreen;
    int      yap_grain;
    int      wifi_5ghz_unlock;
    int      wake_orient_fix;
    int      battery_pct;
    int      lcd_cal_preset;
    int      lcd_cal_temp;
    int      verbose_diag;
    uint32_t loaded_from_internal;
    uint32_t synced_from_sd;
} g4astra_cfg_t;

static pthread_mutex_t g4astra_cfg_lock = PTHREAD_MUTEX_INITIALIZER;
static g4astra_cfg_t   g4astra_cfg = {
    1,       /* efcs */
    0,       /* silent_shutter */
    0,       /* cont_hi_plus */
    0,       /* force_photo */
    0,       /* no_fallback */
    1,       /* auto_export_logs */
    500,     /* kv_debounce_ms */
    0,       /* enter_rec_synth_on_err */
    3000,    /* usb_conflict_wait_ms */
    1,       /* boot_still_guard */
    1,       /* disp_histogram */
    1,       /* vlog_hw_keys */
    0x01c0u, /* mode_key_code */
    1,       /* selfie_osd_xor */
    0,       /* selfie_tp_xor */
    1,       /* unlock_emount */
    0,       /* lens_comp_auto */
    6000,    /* model_wait_ms */
    1,       /* allow_in_camera_format */
    1,       /* creative_look_pp */
    1,       /* creative_look_liro */
    0,       /* anti_flicker */
    1,       /* uvc_streaming */
    1,       /* usb_spoof_zv1m2 */
    1,       /* ble_spoof_u0 */
    0,       /* bt_debug */
    0,       /* hdmi_clean_output */
    1,       /* hide_iem_nag */
    1,       /* oobe_on_fresh_kv */
    1,       /* ui60_touch_opt */
    1,       /* touch_fullscreen */
    0,       /* yap_grain */
    1,       /* wifi_5ghz_unlock */
    1,       /* wake_orient_fix */
    1,       /* battery_pct */
    0,       /* lcd_cal_preset */
    0,       /* lcd_cal_temp */
    0,       /* verbose_diag */
    0u,      /* loaded_from_internal */
    0u       /* synced_from_sd */
};
static volatile int g4astra_sd_synced = 0;
#ifdef STATE_DIR
static char         g4astra_cfg_internal_path[256] = STATE_DIR "/astra.ini";
#else
static char         g4astra_cfg_internal_path[256] = "/setting/astra/astra.ini";
#endif

/* =========================================================================
 * SD 卡危险功能开关（safe gate）与临时只读挂载管理
 *
 * 4 代原厂 UI 已删除，ASTRA_FALLBACK 的“回退四代 UI”路径早已无效，
 * 一旦新功能在启动早期崩溃就会无限重启（变砖）。
 *
 * Normal mode needs no card. risky_on permits high-risk diagnostics only.
 *
 * 关键硬件约束：4 代系统仅由用户态 IFsys (PrFILE2) 直接读写裸分区 /dev/mmca1，
 * Linux VFS 不应长期挂载 /mnt/sd！若长期保持 vfat 挂载，热拔卡会锁死内核
 * mmca10p1 (250:11) 节点，重插卡后 mmca10p1 消失导致 IFsys 报 ENXIO（「操作禁止」）。
 * 因此所有 /mnt/sd 访问必须采用引用计数式「按需临时只读挂载 -> 用完立即 MNT_DETACH 卸载」。
 * ========================================================================= */
#define G4ASTRA_SD_MNT_DIR        "/tmp/astra_sd"
#define G4ASTRA_SD_MNT_PARENT     "/tmp"
#define G4ASTRA_SD_LEGACY_MNT_DIR "/mnt/sd"
#define G4ASTRA_SD_GATE_FILE      "/tmp/astra_sd/ASTRA/cfg/risky_on"
#define G4ASTRA_SD_LEGACY_GATE    "/mnt/sd/ASTRA/cfg/risky_on"
#ifndef MNT_DETACH
#define MNT_DETACH 2
#endif

typedef struct {
    int (*is_mounted)(void);
    int (*dev_present)(void);
    int (*mount_ro)(void);
    int (*umount_detach)(void);
    int (*mount_id)(void);
} g4astra_sd_mnt_ops_t;

static volatile int              g4astra_sd_gate_state = -1; /* -1=未判定, 0=off, 1=on */
static pthread_mutex_t           g4astra_sd_mnt_mu     = PTHREAD_MUTEX_INITIALIZER;
static int                       g4astra_sd_mnt_refcnt = 0;
static int                       g4astra_sd_we_mounted = 0;
static const g4astra_sd_mnt_ops_t *g4astra_sd_mnt_ops  = NULL;

/* mountinfo 的前五列为 ID、父 ID、设备、根、挂载点。0 表示没有挂载，
 * -1 表示无法唯一确认。相同设备重新挂载也必须重新核对 ID。 */
static int g4astra_sd_owned_id;

static inline int g4astra_sd_parse_mounts(FILE *fp)
{
    char line[1024];
    int found = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (!strchr(line, '\n')) return -1;
        char *end;
        long id = strtol(line, &end, 10);
        if (id <= 0 || id > 0x7fffffffL || *end != ' ') return -1;
        const char *field = end + 1;
        for (int i = 0; i < 3; ++i) {
            field = strchr(field, ' ');
            if (!field) return -1;
            ++field;
        }
        size_t mnt_len = 0u;
        if (strncmp(field, G4ASTRA_SD_MNT_DIR " ", sizeof(G4ASTRA_SD_MNT_DIR)) == 0) {
            mnt_len = sizeof(G4ASTRA_SD_MNT_DIR);
        } else if (strncmp(field, G4ASTRA_SD_LEGACY_MNT_DIR " ", sizeof(G4ASTRA_SD_LEGACY_MNT_DIR)) == 0) {
            mnt_len = sizeof(G4ASTRA_SD_LEGACY_MNT_DIR);
        } else {
            continue;
        }
        if (found || (strncmp(field + mnt_len, "ro,", 3) && strncmp(field + mnt_len, "ro ", 3)) ||
            !strstr(field, " - vfat /dev/mmca1 ")) return -1;
        found = (int)id;
    }
    return ferror(fp) ? -1 : found;
}

static inline int g4astra_sd_mount_id(void)
{
    if (g4astra_sd_mnt_ops)
        return g4astra_sd_mnt_ops->mount_id ? g4astra_sd_mnt_ops->mount_id() : -1;
    FILE *fp = fopen("/proc/self/mountinfo", "r");
    if (!fp) return -1;
    int id = g4astra_sd_parse_mounts(fp);
    fclose(fp);
    return id;
}

static inline int g4astra_sd_is_mounted_raw(void)
{
    if (g4astra_sd_mnt_ops && g4astra_sd_mnt_ops->is_mounted) {
        return g4astra_sd_mnt_ops->is_mounted();
    }
    struct stat sd, parent;
    if (stat(G4ASTRA_SD_MNT_DIR, &sd) == 0 && stat(G4ASTRA_SD_MNT_PARENT, &parent) == 0 &&
        sd.st_dev != parent.st_dev) {
        return 1;
    }
    if (stat(G4ASTRA_SD_LEGACY_MNT_DIR, &sd) == 0 && stat("/mnt", &parent) == 0 &&
        sd.st_dev != parent.st_dev) {
        return 1;
    }
    return 0;
}

static inline int g4astra_sd_dev_present_raw(void)
{
    if (g4astra_sd_mnt_ops && g4astra_sd_mnt_ops->dev_present) {
        return g4astra_sd_mnt_ops->dev_present();
    }
    return (access("/dev/mmca1", F_OK) == 0) ? 1 : 0;
}

static inline int g4astra_sd_do_mount_ro_raw(void)
{
    if (g4astra_sd_mnt_ops && g4astra_sd_mnt_ops->mount_ro) {
        return g4astra_sd_mnt_ops->mount_ro();
    }
    if (mkdir(G4ASTRA_SD_MNT_DIR, 0777) != 0 && errno != EEXIST) {
        int err = errno;
        logf_("ASTRA_SD_MNT: mkdir %s failed errno=%d", G4ASTRA_SD_MNT_DIR, err);
        errno = err;
        return -1;
    }
    struct stat target;
    int sr = stat(G4ASTRA_SD_MNT_DIR, &target);
    if (sr || !S_ISDIR(target.st_mode)) {
        int err = sr ? errno : ENOTDIR;
        logf_("ASTRA_SD_MNT: invalid %s target errno=%d", G4ASTRA_SD_MNT_DIR, err);
        errno = err;
        return -1;
    }
    errno = 0;
    return mount("/dev/mmca1", G4ASTRA_SD_MNT_DIR, "vfat",
                 MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOATIME, NULL);
}

static inline int g4astra_sd_do_umount_detach_raw(void)
{
    if (g4astra_sd_mnt_ops && g4astra_sd_mnt_ops->umount_detach) {
        return g4astra_sd_mnt_ops->umount_detach();
    }
    errno = 0;
    int rc = umount2(G4ASTRA_SD_MNT_DIR, MNT_DETACH);
    if (rc != 0 && (errno == EINVAL || errno == ENOENT)) {
        rc = 0; /* 已未挂载 */
    }
    return rc;
}

/* 引用计数式临时只读挂载 /dev/mmca1 -> /mnt/sd:
 * 返回正数挂载 ID = 由本层持有临时挂载（调用方用完必须配对调用 g4astra_sd_mount_ro_release）
 * 返回 0 = 外部已挂载（无需本层卸载）
 * 返回 -1 = 设备不存在或挂载失败
 */
static inline int g4astra_sd_mount_ro_acquire(const char *tag)
{
    pthread_mutex_lock(&g4astra_sd_mnt_mu);
    if (g4astra_sd_we_mounted) {
        int id = g4astra_sd_mount_id();
        if (id > 0 && id == g4astra_sd_owned_id) {
            g4astra_sd_mnt_refcnt++;
            pthread_mutex_unlock(&g4astra_sd_mnt_mu);
            return id;
        }
        if (g4astra_sd_mnt_refcnt || id < 0) {
            pthread_mutex_unlock(&g4astra_sd_mnt_mu);
            logf_("ASTRA_SD_MNT: ownership uncertain, skip acquire id=%d", id);
            return -1;
        }
        g4astra_sd_we_mounted = g4astra_sd_owned_id = 0;
    }
    if (g4astra_sd_is_mounted_raw()) {
        pthread_mutex_unlock(&g4astra_sd_mnt_mu);
        return 0;
    }
    if (!g4astra_sd_dev_present_raw()) {
        pthread_mutex_unlock(&g4astra_sd_mnt_mu);
        return -1;
    }
    if (g4astra_sd_mount_id() != 0) {
        pthread_mutex_unlock(&g4astra_sd_mnt_mu);
        logf_("ASTRA_SD_MNT: cannot confirm empty mountpoint, skip temp mount");
        return -1;
    }
    int mrc = g4astra_sd_do_mount_ro_raw();
    int me = errno;
    if (mrc == 0) {
        g4astra_sd_owned_id = g4astra_sd_mount_id();
        if (g4astra_sd_owned_id <= 0) {
            pthread_mutex_unlock(&g4astra_sd_mnt_mu);
            logf_("ASTRA_SD_MNT: new mount unverified, retained tag=%s", tag ? tag : "?");
            return -1;
        }
        g4astra_sd_we_mounted = 1;
        g4astra_sd_mnt_refcnt = 1;
        int id = g4astra_sd_owned_id;
        pthread_mutex_unlock(&g4astra_sd_mnt_mu);
        logf_("ASTRA_SD_MNT: temp RO mount /dev/mmca1 -> %s ok (tag=%s)",
              G4ASTRA_SD_MNT_DIR, tag ? tag : "?");
        return id;
    }
    pthread_mutex_unlock(&g4astra_sd_mnt_mu);
    logf_("ASTRA_SD_MNT: temp RO mount /dev/mmca1 failed rc=%d errno=%d (tag=%s)",
          mrc, me, tag ? tag : "?");
    return -1;
}

/* 普通释放和 Fsys_Unmount 共用归属检查。回调不能消耗读取者的引用。 */
static inline void g4astra_sd_cleanup(int token, const char *tag)
{
    pthread_mutex_lock(&g4astra_sd_mnt_mu);
    if (token) {
        if (token != g4astra_sd_owned_id || !g4astra_sd_mnt_refcnt) {
            pthread_mutex_unlock(&g4astra_sd_mnt_mu);
            return;
        }
        --g4astra_sd_mnt_refcnt;
    }
    int refs = g4astra_sd_mnt_refcnt;
    int owned = g4astra_sd_we_mounted ? g4astra_sd_owned_id : 0;
    int current = owned && !refs ? g4astra_sd_mount_id() : -1;
    int detach = owned > 0 && current == owned;
    int rc = detach ? g4astra_sd_do_umount_detach_raw() : 0;
    int err = rc ? errno : 0;
    /* 卸载失败时保留归属，后续回调可在重新验证后重试。 */
    if (!refs && current >= 0 && !rc)
        g4astra_sd_we_mounted = g4astra_sd_owned_id = 0;
    pthread_mutex_unlock(&g4astra_sd_mnt_mu);
    if (!refs || !token)
        logf_("ASTRA_SD_UMOUNT: detach=%d owned=%d current=%d refs=%d rc=%d errno=%d tag=%s",
              detach, owned, current, refs, rc, err, tag ? tag : "?");
}

static inline void g4astra_sd_mount_ro_release(int token, const char *tag)
{
    if (token > 0) g4astra_sd_cleanup(token, tag);
}

static inline void g4astra_sd_release_kernel_mount(const char *reason)
{
    g4astra_sd_cleanup(0, reason);
}

static inline int g4astra_sd_gate_init(void)
{
    int on = 0;
    int a0 = (access(G4ASTRA_SD_GATE_FILE, F_OK) == 0 ||
              access(G4ASTRA_SD_LEGACY_GATE, F_OK) == 0) ? 0 : -1;
    if (a0 == 0) {
        on = 1;
    } else {
        int tok = g4astra_sd_mount_ro_acquire("sd_gate");
        if (tok >= 0) {
            int a1 = (access(G4ASTRA_SD_GATE_FILE, F_OK) == 0 ||
                      access(G4ASTRA_SD_LEGACY_GATE, F_OK) == 0) ? 0 : -1;
            if (a1 == 0) {
                on = 1;
            }
            g4astra_sd_mount_ro_release(tok, "sd_gate");
            logf_("ASTRA_SDGATE: temp_tok=%d file_after=%d", tok, a1);
        } else {
            logf_("ASTRA_SDGATE: /dev/mmca1 unavailable");
        }
    }
    __atomic_store_n(&g4astra_sd_gate_state, on, __ATOMIC_RELEASE);
    logf_("ASTRA_SDGATE: SD switch %s -> %s", G4ASTRA_SD_GATE_FILE,
          on ? "ON (debug permitted)" : "OFF (normal mode)");
    return on;
}

static inline int g4astra_sd_gate_enabled(void)
{
    int v = __atomic_load_n(&g4astra_sd_gate_state, __ATOMIC_ACQUIRE);
    if (v < 0) {
        return g4astra_sd_gate_init();
    }
    return v;
}

static inline void g4astra_cfg_set_defaults(g4astra_cfg_t *cfg)
{
    if (!cfg) return;
    cfg->efcs                   = 1;
    cfg->silent_shutter         = 0;
    cfg->cont_hi_plus           = 0;
    cfg->force_photo            = 0;
    cfg->no_fallback            = 0;
    cfg->auto_export_logs       = 1;
    cfg->kv_debounce_ms         = 500;
    cfg->enter_rec_synth_on_err = 0;
    cfg->usb_conflict_wait_ms   = 3000;
    cfg->boot_still_guard       = 1;
    cfg->disp_histogram         = 1;
    cfg->vlog_hw_keys           = 1;
    cfg->mode_key_code          = 0x01c0u;
    cfg->selfie_osd_xor         = 1;
    cfg->selfie_tp_xor          = 0;
    cfg->unlock_emount          = 1;
    cfg->lens_comp_auto         = 0;
    cfg->model_wait_ms          = 6000;
    cfg->allow_in_camera_format = 1;
    cfg->creative_look_pp       = 1;
    cfg->creative_look_liro     = 1;
    cfg->anti_flicker           = 0;
    cfg->uvc_streaming          = 1;
    cfg->usb_spoof_zv1m2        = 1;
    cfg->ble_spoof_u0           = 1;
    cfg->bt_debug               = 0;
    cfg->hdmi_clean_output      = 0;
    cfg->hide_iem_nag           = 1;
    cfg->oobe_on_fresh_kv       = 1;
    cfg->ui60_touch_opt         = 1;
    cfg->touch_fullscreen       = 1;
    cfg->yap_grain              = 0;
    cfg->wifi_5ghz_unlock       = 1;
    cfg->wake_orient_fix        = 1;
    cfg->battery_pct            = 1;
    cfg->lcd_cal_preset         = 0;
    cfg->lcd_cal_temp           = 0;
    cfg->verbose_diag           = 0;
    cfg->loaded_from_internal   = 0u;
    cfg->synced_from_sd         = 0u;
}

static inline char g4astra_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline int g4astra_ascii_strieq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (g4astra_ascii_lower(*a) != g4astra_ascii_lower(*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static inline int g4astra_is_space(char c)
{
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

static inline char *g4astra_trim_inplace(char *s)
{
    if (!s) return s;
    while (*s && g4astra_is_space(*s)) {
        s++;
    }
    size_t n = strlen(s);
    while (n > 0u && g4astra_is_space(s[n - 1u])) {
        s[--n] = '\0';
    }
    return s;
}

static inline void g4astra_strip_inline_comment(char *s)
{
    if (!s) return;
    for (size_t i = 0u; s[i] != '\0'; i++) {
        if (s[i] == '#' || s[i] == ';') {
            s[i] = '\0';
            break;
        }
    }
}

static inline int g4astra_parse_bool(const char *val, int def_val)
{
    if (!val || *val == '\0') return def_val;
    if (strcmp(val, "1") == 0 || g4astra_ascii_strieq(val, "true") ||
        g4astra_ascii_strieq(val, "on") || g4astra_ascii_strieq(val, "yes")) {
        return 1;
    }
    if (strcmp(val, "0") == 0 || g4astra_ascii_strieq(val, "false") ||
        g4astra_ascii_strieq(val, "off") || g4astra_ascii_strieq(val, "no")) {
        return 0;
    }
    return def_val;
}

static inline int g4astra_parse_int_clamped(const char *val, int min_v, int max_v, int def_val)
{
    if (!val || *val == '\0') return def_val;
    int v = 0;
    size_t digits = 0u;
    for (size_t i = 0u; val[i] != '\0'; i++) {
        if (val[i] < '0' || val[i] > '9') {
            return def_val;
        }
        digits++;
        if (v > (max_v - (val[i] - '0')) / 10) {
            v = max_v;
            /* 继续校验剩余字符是否全为数字 */
            for (size_t j = i + 1u; val[j] != '\0'; j++) {
                if (val[j] < '0' || val[j] > '9') return def_val;
            }
            return v;
        }
        v = v * 10 + (val[i] - '0');
    }
    if (digits == 0u) return def_val;
    if (v < min_v) return min_v;
    if (v > max_v) return max_v;
    return v;
}

static inline int g4astra_parse_signed_int_clamped(const char *val, int min_v, int max_v, int def_val)
{
    if (!val || *val == '\0') return def_val;
    int neg = 0;
    const char *p = val;
    if (*p == '-') { neg = 1; p++; }
    else if (*p == '+') { p++; }
    if (*p == '\0') return def_val;
    int v = 0;
    for (; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return def_val;
        int d = *p - '0';
        if (v > (100000 - d) / 10) v = 100000;
        else v = v * 10 + d;
    }
    if (neg) v = -v;
    if (v < min_v) return min_v;
    if (v > max_v) return max_v;
    return v;
}

static inline uint32_t g4astra_parse_u32_clamped(const char *val, uint32_t min_v, uint32_t max_v, uint32_t def_val)
{
    if (!val || *val == '\0') return def_val;
    int base = 10;
    const char *p = val;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    if (*p == '\0') return def_val;
    char *end = NULL;
    errno = 0;
    unsigned long parsed = strtoul(val, &end, base);
    if (errno != 0 || end == val || (end != NULL && *end != '\0')) {
        return def_val;
    }
    if (parsed < (unsigned long)min_v) return min_v;
    if (parsed > (unsigned long)max_v) return max_v;
    return (uint32_t)parsed;
}

static inline void g4astra_cfg_apply_kv(g4astra_cfg_t *cfg, const char *key, const char *val)
{
    if (!cfg || !key || !val) return;
    if (g4astra_ascii_strieq(key, "efcs")) {
        cfg->efcs = g4astra_parse_bool(val, cfg->efcs);
    } else if (g4astra_ascii_strieq(key, "silent_shutter")) {
        cfg->silent_shutter = g4astra_parse_bool(val, cfg->silent_shutter);
    } else if (g4astra_ascii_strieq(key, "cont_hi_plus")) {
        cfg->cont_hi_plus = g4astra_parse_bool(val, cfg->cont_hi_plus);
    } else if (g4astra_ascii_strieq(key, "force_photo")) {
        cfg->force_photo = g4astra_parse_bool(val, cfg->force_photo);
    } else if (g4astra_ascii_strieq(key, "no_fallback")) {
        cfg->no_fallback = g4astra_parse_bool(val, cfg->no_fallback);
    } else if (g4astra_ascii_strieq(key, "auto_export_logs")) {
        cfg->auto_export_logs = g4astra_parse_bool(val, cfg->auto_export_logs);
    } else if (g4astra_ascii_strieq(key, "kv_debounce_ms")) {
        cfg->kv_debounce_ms = g4astra_parse_int_clamped(val, 0, 5000, cfg->kv_debounce_ms);
    } else if (g4astra_ascii_strieq(key, "enter_rec_synth_on_err")) {
        cfg->enter_rec_synth_on_err = g4astra_parse_bool(val, cfg->enter_rec_synth_on_err);
    } else if (g4astra_ascii_strieq(key, "usb_conflict_wait_ms")) {
        cfg->usb_conflict_wait_ms = g4astra_parse_int_clamped(val, 80, 10000, cfg->usb_conflict_wait_ms);
    } else if (g4astra_ascii_strieq(key, "boot_still_guard")) {
        cfg->boot_still_guard = g4astra_parse_bool(val, cfg->boot_still_guard);
    } else if (g4astra_ascii_strieq(key, "disp_histogram")) {
        cfg->disp_histogram = g4astra_parse_bool(val, cfg->disp_histogram);
    } else if (g4astra_ascii_strieq(key, "vlog_hw_keys")) {
        cfg->vlog_hw_keys = g4astra_parse_bool(val, cfg->vlog_hw_keys);
    } else if (g4astra_ascii_strieq(key, "mode_key_code")) {
        cfg->mode_key_code = g4astra_parse_u32_clamped(val, 0u, 0xffffu, cfg->mode_key_code);
    } else if (g4astra_ascii_strieq(key, "selfie_osd_xor")) {
        cfg->selfie_osd_xor = g4astra_parse_bool(val, cfg->selfie_osd_xor);
    } else if (g4astra_ascii_strieq(key, "selfie_tp_xor")) {
        cfg->selfie_tp_xor = g4astra_parse_bool(val, cfg->selfie_tp_xor);
    } else if (g4astra_ascii_strieq(key, "unlock_emount")) {
        cfg->unlock_emount = g4astra_parse_bool(val, cfg->unlock_emount);
    } else if (g4astra_ascii_strieq(key, "lens_comp_auto")) {
        cfg->lens_comp_auto = g4astra_parse_bool(val, cfg->lens_comp_auto);
    } else if (g4astra_ascii_strieq(key, "model_wait_ms")) {
        cfg->model_wait_ms = g4astra_parse_int_clamped(val, 2000, 30000, cfg->model_wait_ms);
    } else if (g4astra_ascii_strieq(key, "allow_in_camera_format")) {
        cfg->allow_in_camera_format = g4astra_parse_bool(val, cfg->allow_in_camera_format);
    } else if (g4astra_ascii_strieq(key, "creative_look_pp")) {
        cfg->creative_look_pp = g4astra_parse_bool(val, cfg->creative_look_pp);
    } else if (g4astra_ascii_strieq(key, "creative_look_liro")) {
        cfg->creative_look_liro = g4astra_parse_bool(val, cfg->creative_look_liro);
    } else if (g4astra_ascii_strieq(key, "anti_flicker")) {
        cfg->anti_flicker = g4astra_parse_bool(val, cfg->anti_flicker);
    } else if (g4astra_ascii_strieq(key, "uvc_streaming")) {
        cfg->uvc_streaming = g4astra_parse_bool(val, cfg->uvc_streaming);
    } else if (g4astra_ascii_strieq(key, "usb_spoof_zv1m2")) {
        cfg->usb_spoof_zv1m2 = g4astra_parse_bool(val, cfg->usb_spoof_zv1m2);
    } else if (g4astra_ascii_strieq(key, "ble_spoof_u0")) {
        cfg->ble_spoof_u0 = g4astra_parse_bool(val, cfg->ble_spoof_u0);
    } else if (g4astra_ascii_strieq(key, "bt_debug")) {
        cfg->bt_debug = g4astra_parse_bool(val, cfg->bt_debug);
    } else if (g4astra_ascii_strieq(key, "hdmi_clean_output")) {
        cfg->hdmi_clean_output = g4astra_parse_bool(val, cfg->hdmi_clean_output);
    } else if (g4astra_ascii_strieq(key, "hide_iem_nag")) {
        cfg->hide_iem_nag = g4astra_parse_bool(val, cfg->hide_iem_nag);
    } else if (g4astra_ascii_strieq(key, "oobe_on_fresh_kv")) {
        cfg->oobe_on_fresh_kv = g4astra_parse_bool(val, cfg->oobe_on_fresh_kv);
    } else if (g4astra_ascii_strieq(key, "touch_fullscreen")) {
        cfg->touch_fullscreen = g4astra_parse_bool(val, cfg->touch_fullscreen);
    } else if (g4astra_ascii_strieq(key, "ui60_touch_opt")) {
        cfg->ui60_touch_opt = g4astra_parse_bool(val, cfg->ui60_touch_opt);
    } else if (g4astra_ascii_strieq(key, "yap_grain")) {
        cfg->yap_grain = g4astra_parse_int_clamped(val, 0, 5, cfg->yap_grain);
    } else if (g4astra_ascii_strieq(key, "wifi_5ghz_unlock")) {
        cfg->wifi_5ghz_unlock = g4astra_parse_bool(val, cfg->wifi_5ghz_unlock);
    } else if (g4astra_ascii_strieq(key, "wake_orient_fix")) {
        cfg->wake_orient_fix = g4astra_parse_bool(val, cfg->wake_orient_fix);
    } else if (g4astra_ascii_strieq(key, "battery_pct")) {
        cfg->battery_pct = g4astra_parse_bool(val, cfg->battery_pct);
    } else if (g4astra_ascii_strieq(key, "lcd_cal_preset")) {
        cfg->lcd_cal_preset = g4astra_parse_int_clamped(val, 0, 5, cfg->lcd_cal_preset);
    } else if (g4astra_ascii_strieq(key, "lcd_cal_temp")) {
        cfg->lcd_cal_temp = g4astra_parse_signed_int_clamped(val, -30, 30, cfg->lcd_cal_temp);
    } else if (g4astra_ascii_strieq(key, "verbose_diag")) {
        cfg->verbose_diag = g4astra_parse_bool(val, cfg->verbose_diag);
    }
}

static inline void g4astra_cfg_parse_buf(g4astra_cfg_t *cfg, const char *buf, size_t len)
{
    if (!cfg || !buf || len == 0u) return;

    size_t pos = 0u;
    /* 跳过 UTF-8 BOM */
    if (len >= 3u && (uint8_t)buf[0] == 0xEFu && (uint8_t)buf[1] == 0xBBu && (uint8_t)buf[2] == 0xBFu) {
        pos = 3u;
    }

    char line[256];
    while (pos < len) {
        size_t lpos = 0u;
        while (pos < len && buf[pos] != '\n' && buf[pos] != '\r') {
            if (lpos + 1u < sizeof(line)) {
                line[lpos++] = buf[pos];
            }
            pos++;
        }
        while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r')) {
            pos++;
        }
        line[lpos] = '\0';

        g4astra_strip_inline_comment(line);
        char *p = g4astra_trim_inplace(line);
        if (*p == '\0' || *p == '[') {
            continue;
        }

        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = g4astra_trim_inplace(p);
        char *val = g4astra_trim_inplace(eq + 1);
        if (*key != '\0') {
            g4astra_cfg_apply_kv(cfg, key, val);
        }
    }
}

static inline int g4astra_read_file_bounded(const char *path, char *out_buf, size_t cap, size_t *out_len)
{
    if (!path || !out_buf || cap == 0u) return -1;
    int flags = O_RDONLY;
#ifdef O_BINARY
    flags |= O_BINARY;
#endif
    int fd = open(path, flags);
    if (fd < 0) return -1;

    size_t total = 0u;
    while (total < cap) {
        ssize_t n = read(fd, out_buf + total, cap - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    close(fd);
    if (out_len) *out_len = total;
    return 0;
}

static inline int g4astra_write_atomic_buf(const char *path, const void *data, size_t len)
{
    if (!path || (!data && len > 0u)) return -1;
    char tmp[320];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return -1;

    int flags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_BINARY
    flags |= O_BINARY;
#endif
    int fd = open(tmp, flags, 0644);
    if (fd < 0) return -1;

    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0u;
    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            close(fd);
            (void)unlink(tmp);
            return -1;
        }
        off += (size_t)w;
    }
#ifndef _WIN32
    if (fsync(fd) != 0) {
        close(fd);
        (void)unlink(tmp);
        return -1;
    }
#endif
    if (close(fd) != 0) {
        (void)unlink(tmp);
        return -1;
    }
#ifdef _WIN32
    (void)unlink(path);
#endif
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return -1;
    }
    return 0;
}

static inline int g4astra_cfg_load_file(g4astra_cfg_t *cfg, const char *path)
{
    if (!cfg || !path) return -1;
    char buf[G4ASTRA_CFG_MAX_INI_BYTES];
    size_t len = 0u;
    if (g4astra_read_file_bounded(path, buf, sizeof(buf), &len) != 0) {
        return -1;
    }
    g4astra_cfg_parse_buf(cfg, buf, len);
    return 0;
}

static inline void g4astra_cfg_set_internal_path(const char *internal_path)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    if (internal_path && internal_path[0] != '\0' && strlen(internal_path) < sizeof(g4astra_cfg_internal_path)) {
        strcpy(g4astra_cfg_internal_path, internal_path);
    }
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static int g4astra_reset_applied;
static inline void g4astra_cfg_init(const char *internal_path)
{
    __atomic_store_n(&g4astra_reset_applied, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g4astra_cfg_lock);
    if (internal_path && internal_path[0] != '\0' && strlen(internal_path) < sizeof(g4astra_cfg_internal_path)) {
        strcpy(g4astra_cfg_internal_path, internal_path);
    }
    g4astra_cfg_set_defaults(&g4astra_cfg);
    if (internal_path && g4astra_cfg_load_file(&g4astra_cfg, internal_path) == 0) {
        g4astra_cfg.loaded_from_internal = 1u;
    }
    g4astra_cfg_t snap = g4astra_cfg;
    pthread_mutex_unlock(&g4astra_cfg_lock);

    logf_("ASTRA_CFG: loaded=%u path=%s efcs=%d silent=%d hi_plus=%d force_photo=%d no_fallback=%d auto_logs=%d kv_deb=%dms rec_synth=%d usb_wait=%dms boot_still=%d hist=%d vlog_keys=%d mode_key=0x%04x osd_xor=%d tp_xor=%d emount=%d lcomp=%d model_wait=%dms fmt=%d look_pp=%d look_liro=%d flk=%d uvc=%d usb_spoof=%d ble_spoof=%d bt_debug=%d hdmi_clean=%d hide_iem=%d oobe_fresh=%d ui60=%d touch_fs=%d yap=%d wifi5g=%d wake_ori=%d batt_pct=%d lcd_cal=%d/%d verbose=%d",
          snap.loaded_from_internal,
          internal_path ? internal_path : "(null)",
          snap.efcs, snap.silent_shutter, snap.cont_hi_plus, snap.force_photo, snap.no_fallback,
          snap.auto_export_logs, snap.kv_debounce_ms,
          snap.enter_rec_synth_on_err, snap.usb_conflict_wait_ms,
          snap.boot_still_guard, snap.disp_histogram,
          snap.vlog_hw_keys, (unsigned)snap.mode_key_code,
          snap.selfie_osd_xor, snap.selfie_tp_xor,
          snap.unlock_emount, snap.lens_comp_auto, snap.model_wait_ms,
          snap.allow_in_camera_format, snap.creative_look_pp, snap.creative_look_liro,
          snap.anti_flicker, snap.uvc_streaming, snap.usb_spoof_zv1m2, snap.ble_spoof_u0, snap.bt_debug, snap.hdmi_clean_output,
          snap.hide_iem_nag, snap.oobe_on_fresh_kv, snap.ui60_touch_opt, snap.touch_fullscreen, snap.yap_grain,
          snap.wifi_5ghz_unlock, snap.wake_orient_fix, snap.battery_pct, snap.lcd_cal_preset, snap.lcd_cal_temp, snap.verbose_diag);
}

static inline int g4astra_cfg_write_template(const char *path, const g4astra_cfg_t *cfg)
{
    g4astra_cfg_t c;
    if (cfg) {
        c = *cfg;
    } else {
        pthread_mutex_lock(&g4astra_cfg_lock);
        c = g4astra_cfg;
        pthread_mutex_unlock(&g4astra_cfg_lock);
    }

    char txt[6144];
    int n = snprintf(
        txt, sizeof(txt),
        "# Sony ZV-E10 ASTRA Hot-Config (SD: /ASTRA/astra.ini)\n"
        "# Modify on PC/phone and boot with SD card inserted; synced automatically to /setting/astra/astra.ini\n\n"
        "[astra]\n"
        "# 1=Enable EFCS (0x4099=0), 0=Mechanical/Off\n"
        "efcs=%d\n"
        "# 1=Force silent shutter mode (0x40e3=1, full electronic shutter/electronic rear curtain), 0=Respect Gen5/KV\n"
        "silent_shutter=%d\n"
        "# 1=Upgrade Gen5 Cont. Shooting Hi -> Gen4 ZV-E10 Hi+ (11fps, cont_speed 0->3), 0=Keep Hi (8fps)\n"
        "cont_hi_plus=%d\n"
        "# 1=Force static photo entry bypass (0x01d6eb5a), 0=Disabled\n"
        "force_photo=%d\n"
        "# 1=Keep booting Gen5 even if fail count reaches limit, 0=Safe auto-fallback to Gen4\n"
        "no_fallback=%d\n"
        "# 1=Auto copy /log/astra logs to /ASTRA/logs on SD sync, 0=Disabled\n"
        "auto_export_logs=%d\n"
        "# Backup KV async coalesce debounce window in ms (0=sync write-through, 0..5000)\n"
        "kv_debounce_ms=%d\n"
        "# 1=Synthesize 0x1030 on non-benign EnterRec error (debug only), 0=Propagate real card/codec errors\n"
        "enter_rec_synth_on_err=%d\n"
        "# Max wait ms for USB MSC ConflictLock release before stale bypass (80..10000)\n"
        "usb_conflict_wait_ms=%d\n"
        "# 1=One-shot clamp Movie/S&Q -> STILL_P on boot, 0=Allow Movie/S&Q across clean boots\n"
        "boot_still_guard=%d\n"
        "# 1=Enable DISP live histogram default (BKID 0x02cf0cb0=0 VALID), 0=Factory default\n"
        "disp_histogram=%d\n"
        "# 1=Enable ZV-E10 top Still/Movie/S&Q mode key & W/T zoom lever forwarding, 0=Disabled\n"
        "vlog_hw_keys=%d\n"
        "# Raw InfraInput code for top Still/Movie/S&Q key (0=Disabled, default 0x01c0)\n"
        "mode_key_code=0x%04x\n"
        "# 1=Adaptive 180-deg selfie OSD XOR rotation relative to baseline, 0=Force clear OSD rot bits\n"
        "selfie_osd_xor=%d\n"
        "# 1=Also XOR InfraTp dir0/dir1 bits with computed OSD rotation, 0=Keep native libOb5 touch dir\n"
        "selfie_tp_xor=%d\n"
        "# 1=Whitelist unlock E-mount shutter type (PRM 0x0bd) & lens mount (PRM 0x235), 0=Stock ZV-1M2\n"
        "unlock_emount=%d\n"
        "# 1=Force lens shading/CA/distortion comp AUTO (0x40a1..a3=1) in 0x4074, 0=Respect Gen5/KV\n"
        "lens_comp_auto=%d\n"
        "# Timeout budget in ms for model_future::get waits (2000..30000, default 6000)\n"
        "model_wait_ms=%d\n"
        "# 1=Allow bridged Fsys_FormatV2 SD format on drive 'A', 0=Block in-camera format\n"
        "allow_in_camera_format=%d\n"
        "# 1=Synthesize Gen5 FL/VV2/IN/SH Creative Look via Gen4 0x4066 Picture Profile, 0=COLOR_MODE only\n"
        "creative_look_pp=%d\n"
        "# 1=Drive real-device BIONZ X 4-pipeline Creative Look via /dev/mem LIRO hook (0x64720000), 0=Fallback to PP/COLOR_MODE\n"
        "creative_look_liro=%d\n"
        "# 1=Force anti-flicker shooting ON (PID 0x4116=1) in 0x4074, 0=Respect Gen5/KV\n"
        "anti_flicker=%d\n"
        "# 1=Enable USB UVC/UAC streaming wrapper bridge (Category 0x21 + BusPower handoff), 0=Bypass\n"
        "uvc_streaming=%d\n"
        "# 1=Spoof USB PTP/MTP Model as ZV-1M2 for Creators' App, 0=Native ZV-E10\n"
        "usb_spoof_zv1m2=%d\n"
        "# 1=Spoof BLE 0x012D adv mModelCode=U0 + PairingSupported(0x80) (preserving native PairingEnabled 0x40) & ScanRsp ZV-1M2, 0=Native Gen4\n"
        "ble_spoof_u0=%d\n"
        "# 1=Arm /tmp_bt/DEBUG before bsa_server start to capture /tmp_bt/snoop.cfa & bsa_log.txt, 0=Disabled\n"
        "bt_debug=%d\n"
        "# 1=Default Clean HDMI output (BKID 0x02cf049a=0 HDMI Info Display OFF), 0=Factory default\n"
        "hdmi_clean_output=%d\n"
        "# 1=Suppress Creators'/Imaging Edge Mobile install nag (BKID 0x02cf0b71/0b8a=1), 0=Factory default\n"
        "hide_iem_nag=%d\n"
        "# 1=Show Gen5 OOBE setup wizard when /setting/astra/g5_backup.kv is absent at boot, 0=Always bypass wizard\n"
        "oobe_on_fresh_kv=%d\n"
        "# 1=Enable 60Hz UI PLL + static menu anti-freeze + single-tap touch responsiveness, 0=Stock UI cadence\n"
        "ui60_touch_opt=%d\n"
        "# 1=Use the entire shooting touch area, 0=Keep native edge margins\n"
        "touch_fullscreen=%d\n"
        "# Hardware YAP film grain level (0=Off, 1..5=Light..Strong; applied on real hardware)\n"
        "yap_grain=%d\n"
        "# 1=Unlock 5GHz Wi-Fi NVRAM + Band Menu + Gen5 ODL/BLE/NetService bridge, 0=2.4GHz only\n"
        "wifi_5ghz_unlock=%d\n"
        "# 1=Enable sleep S1/S2 anti-blind-shoot wake guard + gravity sensor dual-write, 0=Disabled\n"
        "wake_orient_fix=%d\n"
        "# 1=Force show InfoLITHIUM remaining battery percentage (0..100%%), 0=Factory icon only\n"
        "battery_pct=%d\n"
        "# Rear LCD hardware calibration preset (0=Off, 1=D65, 2=P3, 3=Cool, 4=HiCon, 5=LowSat)\n"
        "lcd_cal_preset=%d\n"
        "# Rear LCD temperature offset (-30..30, default 0)\n"
        "lcd_cal_temp=%d\n"
        "# 1=Verbose diagnostics, 0=Normal\n"
        "verbose_diag=%d\n",
        c.efcs, c.silent_shutter, c.cont_hi_plus, c.force_photo, c.no_fallback, c.auto_export_logs,
        c.kv_debounce_ms, c.enter_rec_synth_on_err,
        c.usb_conflict_wait_ms, c.boot_still_guard, c.disp_histogram,
        c.vlog_hw_keys, (unsigned)c.mode_key_code,
        c.selfie_osd_xor, c.selfie_tp_xor,
        c.unlock_emount, c.lens_comp_auto, c.model_wait_ms,
        c.allow_in_camera_format, c.creative_look_pp, c.creative_look_liro, c.anti_flicker,
        c.uvc_streaming, c.usb_spoof_zv1m2, c.ble_spoof_u0, c.bt_debug, c.hdmi_clean_output, c.hide_iem_nag,
        c.oobe_on_fresh_kv, c.ui60_touch_opt, c.touch_fullscreen, c.yap_grain, c.wifi_5ghz_unlock, c.wake_orient_fix,
        c.battery_pct, c.lcd_cal_preset, c.lcd_cal_temp, c.verbose_diag);
    if (n <= 0 || (size_t)n >= sizeof(txt)) return -1;
    return g4astra_write_atomic_buf(path, txt, (size_t)n);
}

static inline int g4astra_cfg_copy_file_bounded(const char *src, const char *dst, size_t max_bytes)
{
    if (!src || !dst || max_bytes == 0u) return -1;
    if (max_bytes > G4ASTRA_CFG_MAX_LOG_BYTES) {
        max_bytes = G4ASTRA_CFG_MAX_LOG_BYTES;
    }

    int rflags = O_RDONLY;
#ifdef O_BINARY
    rflags |= O_BINARY;
#endif
    int rfd = open(src, rflags);
    if (rfd < 0) return -1;

    char tmp[320];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) {
        close(rfd);
        return -1;
    }

    int wflags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_BINARY
    wflags |= O_BINARY;
#endif
    int wfd = open(tmp, wflags, 0644);
    if (wfd < 0) {
        close(rfd);
        return -1;
    }

    char buf[4096];
    size_t copied = 0u;
    int err = 0;
    while (copied < max_bytes) {
        size_t want = max_bytes - copied;
        if (want > sizeof(buf)) want = sizeof(buf);
        ssize_t n = read(rfd, buf, want);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = -1;
            break;
        }
        if (n == 0) break;
        size_t off = 0u;
        while (off < (size_t)n) {
            ssize_t w = write(wfd, buf + off, (size_t)n - off);
            if (w <= 0) {
                if (w < 0 && errno == EINTR) continue;
                err = -1;
                break;
            }
            off += (size_t)w;
        }
        if (err != 0) break;
        copied += (size_t)n;
    }
    close(rfd);
#ifndef _WIN32
    if (err == 0) (void)fsync(wfd);
#endif
    close(wfd);

    if (err != 0) {
        (void)unlink(tmp);
        return -1;
    }
#ifdef _WIN32
    (void)unlink(dst);
#endif
    if (rename(tmp, dst) != 0) {
        (void)unlink(tmp);
        return -1;
    }
    return 0;
}

static inline int g4astra_cfg_export_logs_to_sd(const char *log_dir, const char *sd_logs_dir)
{
    if (!log_dir || !sd_logs_dir) return 0;
    struct stat st_src;
    if (stat(log_dir, &st_src) != 0 || !S_ISDIR(st_src.st_mode)) {
        return 0;
    }
    if (mkdir(sd_logs_dir, 0755) != 0 && errno != EEXIST) {
        return -1;
    }

    static const char * const fixed_files[] = {
        "version.txt",
        "boot.log",
        "boot.prev.log",
        "boot.prev2.log",
        "boot.prev3.log",
        "failcnt"
    };
    int exported = 0;
    for (size_t i = 0u; i < sizeof(fixed_files) / sizeof(fixed_files[0]); i++) {
        char sp[320], dp[320];
        int sn = snprintf(sp, sizeof(sp), "%s/%s", log_dir, fixed_files[i]);
        int dn = snprintf(dp, sizeof(dp), "%s/%s", sd_logs_dir, fixed_files[i]);
        if (sn > 0 && (size_t)sn < sizeof(sp) && dn > 0 && (size_t)dn < sizeof(dp)) {
            if (g4astra_cfg_copy_file_bounded(sp, dp, G4ASTRA_CFG_MAX_LOG_BYTES) == 0) {
                exported++;
            }
        }
    }

    DIR *d = opendir(log_dir);
    if (d != NULL) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "crash", 5) == 0) {
                size_t namelen = strlen(ent->d_name);
                if (namelen >= 4u && strcmp(ent->d_name + namelen - 4u, ".tmp") == 0) {
                    continue;
                }
                char sp[320], dp[320];
                int sn = snprintf(sp, sizeof(sp), "%s/%s", log_dir, ent->d_name);
                int dn = snprintf(dp, sizeof(dp), "%s/%s", sd_logs_dir, ent->d_name);
                if (sn > 0 && (size_t)sn < sizeof(sp) && dn > 0 && (size_t)dn < sizeof(dp)) {
                    if (g4astra_cfg_copy_file_bounded(sp, dp, G4ASTRA_CFG_MAX_LOG_BYTES) == 0) {
                        exported++;
                    }
                }
            }
        }
        closedir(d);
    }
    return exported;
}

static volatile int g4astra_safe_mode = 0;

static inline int g4astra_is_safe_mode(void)
{
    return __atomic_load_n(&g4astra_safe_mode, __ATOMIC_ACQUIRE);
}

static inline void g4astra_check_safe_flag(const char *root)
{
    const char *suffix[] = { "/ASTRA_SAFE", "/ASTRA/cfg/ASTRA_SAFE" };
    char path[320];
    for (unsigned i = 0; i < 2; ++i) {
        int n = snprintf(path, sizeof(path), "%s%s", root, suffix[i]);
        if (n > 0 && n < (int)sizeof(path) && access(path, F_OK) == 0) {
            __atomic_store_n(&g4astra_safe_mode, 1, __ATOMIC_RELEASE);
            logf_("ASTRA_ESCAPE: %s -> reduced mode", path);
            return;
        }
    }
}

static inline int g4astra_check_sd_escape_flags(const char *sd_root, const char *internal_ini, const char *log_dir)
{
    if (!sd_root) return 0;
    const char *rst_suffix[] = { "/ASTRA_RESET", "/ASTRA/cfg/ASTRA_RESET" };
    char rst_p[320];
    int did_reset = 0;
    g4astra_check_safe_flag(sd_root);
    /* The early boot pass precedes the new failure marker. Never delete that
     * marker or import stale SD settings on the later heartbeat pass. */
    if (__atomic_load_n(&g4astra_reset_applied, __ATOMIC_ACQUIRE)) return 1;
    for (unsigned i = 0u; i < 2u; ++i) {
        int n = snprintf(rst_p, sizeof(rst_p), "%s%s", sd_root, rst_suffix[i]);
        if (n <= 0 || n >= (int)sizeof(rst_p) || access(rst_p, F_OK) != 0) {
            continue;
        }
        if (__atomic_exchange_n(&g4astra_reset_applied, 1, __ATOMIC_ACQ_REL)) return 1;
        if (log_dir != NULL) {
            char fail_p[320];
            if (snprintf(fail_p, sizeof(fail_p), "%s/failcnt", log_dir) < (int)sizeof(fail_p)) {
                (void)unlink(fail_p);
            }
        }
        if (internal_ini != NULL) {
            const char *sep = strrchr(internal_ini, '/');
            if (sep != NULL && sep > internal_ini) {
                size_t dir_len = (size_t)(sep - internal_ini);
                char state_fail[320];
                if (dir_len + 16u < sizeof(state_fail)) {
                    memcpy(state_fail, internal_ini, dir_len);
                    strcpy(state_fail + dir_len, "/fail_v2");
                    (void)unlink(state_fail);
                    strcpy(state_fail + dir_len, "/fail_count");
                    (void)unlink(state_fail);
                }
            }
        }
        pthread_mutex_lock(&g4astra_cfg_lock);
        g4astra_cfg_set_defaults(&g4astra_cfg);
        pthread_mutex_unlock(&g4astra_cfg_lock);
        if (internal_ini != NULL) {
            (void)g4astra_cfg_write_template(internal_ini, NULL);
        }
        logf_("ASTRA_ESCAPE: detected %s -> reset failcnt/fail_v2 and restored default astra.ini", rst_p);
        did_reset = 1;
        break;
    }
    return did_reset;
}

static inline int g4astra_cfg_sync_with_sd_root(const char *sd_root,
                                                const char *internal_ini,
                                                const char *log_dir)
{
    if (!sd_root || !internal_ini) return -1;
    struct stat st_sd;
    if (stat(sd_root, &st_sd) != 0 || !S_ISDIR(st_sd.st_mode)) {
        return -1;
    }
    int did_reset = g4astra_check_sd_escape_flags(sd_root, internal_ini, log_dir);

    char astra_dir[288];
    char sd_ini[320];
    char sd_logs[320];
    if (snprintf(astra_dir, sizeof(astra_dir), "%s/ASTRA", sd_root) >= (int)sizeof(astra_dir) ||
        snprintf(sd_ini, sizeof(sd_ini), "%s/ASTRA/astra.ini", sd_root) >= (int)sizeof(sd_ini) ||
        snprintf(sd_logs, sizeof(sd_logs), "%s/ASTRA/logs", sd_root) >= (int)sizeof(sd_logs)) {
        return -1;
    }

    struct stat st_astra;
    if (!(stat(astra_dir, &st_astra) == 0 && S_ISDIR(st_astra.st_mode))) {
        if (mkdir(astra_dir, 0755) != 0 && errno != EEXIST) {
            if (errno != EROFS) {
                logf_("ASTRA_CFG_WARN: mkdir('%s') 失败 errno=%d", astra_dir, errno);
            }
            return -1;
        }
    }

    if (!did_reset) {
        char sd_buf[G4ASTRA_CFG_MAX_INI_BYTES];
        size_t sd_len = 0u;
        int did_sync = 0;
        if (g4astra_read_file_bounded(sd_ini, sd_buf, sizeof(sd_buf), &sd_len) == 0) {
            char int_buf[G4ASTRA_CFG_MAX_INI_BYTES];
            size_t int_len = 0u;
            int has_int = (g4astra_read_file_bounded(internal_ini, int_buf, sizeof(int_buf), &int_len) == 0);
            if (!has_int || int_len != sd_len || memcmp(int_buf, sd_buf, sd_len) != 0) {
                int wrc = g4astra_write_atomic_buf(internal_ini, sd_buf, sd_len);
                if (wrc == 0) {
                    did_sync = 1;
                    logf_("ASTRA_CFG: synced SD %s -> %s (%u B)", sd_ini, internal_ini, (unsigned)sd_len);
                } else {
                    logf_("ASTRA_CFG_WARN: failed syncing SD %s -> %s errno=%d", sd_ini, internal_ini, errno);
                }
            }
            pthread_mutex_lock(&g4astra_cfg_lock);
            g4astra_cfg_set_defaults(&g4astra_cfg);
            g4astra_cfg_parse_buf(&g4astra_cfg, sd_buf, sd_len);
            g4astra_cfg.loaded_from_internal = has_int || did_sync ? 1u : 0u;
            g4astra_cfg.synced_from_sd = 1u;
            pthread_mutex_unlock(&g4astra_cfg_lock);
        } else {
            if (g4astra_cfg_write_template(sd_ini, NULL) == 0) {
                logf_("ASTRA_CFG: generated default template -> %s", sd_ini);
            }
        }
    }

    int auto_logs = 1;
    pthread_mutex_lock(&g4astra_cfg_lock);
    auto_logs = g4astra_cfg.auto_export_logs;
    pthread_mutex_unlock(&g4astra_cfg_lock);

    if (auto_logs && log_dir) {
        int exp_cnt = g4astra_cfg_export_logs_to_sd(log_dir, sd_logs);
        if (exp_cnt > 0) {
            logf_("ASTRA_CFG: exported %d diagnostic log files -> %s", exp_cnt, sd_logs);
        }
    }
    return 0;
}

static inline void g4astra_cfg_reset_sd_sync_flag(void)
{
    __atomic_store_n(&g4astra_sd_synced, 0, __ATOMIC_RELEASE);
}

static inline void g4astra_cfg_get_snapshot(g4astra_cfg_t *out)
{
    if (!out) return;
    pthread_mutex_lock(&g4astra_cfg_lock);
    *out = g4astra_cfg;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline int g4astra_cfg_get_efcs(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.efcs;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_silent_shutter(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.silent_shutter;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_cont_hi_plus(void)
{
    if (g4astra_is_safe_mode()) return 0;
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.cont_hi_plus;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_force_photo(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.force_photo;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_no_fallback(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.no_fallback;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_kv_debounce_ms(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.kv_debounce_ms;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_enter_rec_synth_on_err(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.enter_rec_synth_on_err;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_usb_conflict_wait_ms(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.usb_conflict_wait_ms;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_boot_still_guard(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.boot_still_guard;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_disp_histogram(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.disp_histogram;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_vlog_hw_keys(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.vlog_hw_keys;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline uint32_t g4astra_cfg_get_mode_key_code(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    uint32_t v = g4astra_cfg.mode_key_code;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_selfie_osd_xor(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.selfie_osd_xor;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_selfie_tp_xor(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.selfie_tp_xor;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_unlock_emount(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.unlock_emount;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_lens_comp_auto(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.lens_comp_auto;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_model_wait_ms(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.model_wait_ms;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_allow_in_camera_format(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.allow_in_camera_format;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_creative_look_pp(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.creative_look_pp;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_creative_look_liro(void)
{
    if (g4astra_is_safe_mode()) return 0;
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.creative_look_liro;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_anti_flicker(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.anti_flicker;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_uvc_streaming(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.uvc_streaming;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_usb_spoof_zv1m2(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.usb_spoof_zv1m2;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline void g4astra_cfg_set_usb_spoof_zv1m2(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.usb_spoof_zv1m2 = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline int g4astra_cfg_get_ble_spoof_u0(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.ble_spoof_u0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline void g4astra_cfg_set_ble_spoof_u0(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.ble_spoof_u0 = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline int g4astra_cfg_get_bt_debug(void)
{
    if (g4astra_is_safe_mode() || !g4astra_sd_gate_enabled()) return 0;
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.bt_debug;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_hdmi_clean_output(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.hdmi_clean_output;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_hide_iem_nag(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.hide_iem_nag;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_oobe_on_fresh_kv(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.oobe_on_fresh_kv;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline void g4astra_cfg_set_oobe_on_fresh_kv(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.oobe_on_fresh_kv = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline int g4astra_cfg_get_touch_fullscreen(void)
{
    if (g4astra_is_safe_mode()) return 0;
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.touch_fullscreen;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline void g4astra_cfg_set_touch_fullscreen(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.touch_fullscreen = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline int g4astra_cfg_get_ui60_touch_opt(void)
{
    if (g4astra_is_safe_mode()) return 0;
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.ui60_touch_opt;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline void g4astra_cfg_set_ui60_touch_opt(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.ui60_touch_opt = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline int g4astra_cfg_get_yap_grain(void)
{
    if (g4astra_is_safe_mode()) return 0;
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.yap_grain;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_wifi_5ghz_unlock(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.wifi_5ghz_unlock;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_wake_orient_fix(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.wake_orient_fix;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_battery_pct(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.battery_pct;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_lcd_cal_preset(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.lcd_cal_preset;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline int g4astra_cfg_get_lcd_cal_temp(void)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    int v = g4astra_cfg.lcd_cal_temp;
    pthread_mutex_unlock(&g4astra_cfg_lock);
    return v;
}

static inline void g4astra_cfg_set_creative_look_liro(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.creative_look_liro = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline void g4astra_cfg_set_cont_hi_plus(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.cont_hi_plus = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline void g4astra_cfg_set_anti_flicker(int enabled)
{
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.anti_flicker = enabled ? 1 : 0;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline void g4astra_cfg_set_yap_grain(int lv)
{
    int v = (lv < 0) ? 0 : (lv > 5 ? 5 : lv);
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.yap_grain = v;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline void g4astra_cfg_set_lcd_cal_preset(int preset)
{
    int v = (preset < 0) ? 0 : (preset > 5 ? 5 : preset);
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.lcd_cal_preset = v;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

static inline void g4astra_cfg_set_lcd_cal_temp(int temp_adj)
{
    int v = (temp_adj < -30) ? -30 : (temp_adj > 30 ? 30 : temp_adj);
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg.lcd_cal_temp = v;
    pthread_mutex_unlock(&g4astra_cfg_lock);
}

/* 原子覆写或追加单一布尔配置项到机身 internal astra.ini，供机内 Cokee 菜单即时持久化 */
static inline int g4astra_cfg_persist_key_to_internal(const char *key, int val)
{
    if (!key || key[0] == '\0') return -1;
    char path[256];
    pthread_mutex_lock(&g4astra_cfg_lock);
    snprintf(path, sizeof(path), "%s", g4astra_cfg_internal_path);
    pthread_mutex_unlock(&g4astra_cfg_lock);
    if (path[0] == '\0') return -1;

    char *in_buf = (char *)malloc(G4ASTRA_CFG_MAX_INI_BYTES);
    char *out_buf = (char *)malloc(G4ASTRA_CFG_MAX_INI_BYTES);
    if (!in_buf || !out_buf) {
        free(in_buf);
        free(out_buf);
        return -1;
    }

    size_t in_len = 0u;
    int has_in = (g4astra_read_file_bounded(path, in_buf, G4ASTRA_CFG_MAX_INI_BYTES, &in_len) == 0);
    size_t out_len = 0u;
    size_t klen = strlen(key);
    int replaced = 0;

    if (has_in && in_len > 0u) {
        size_t pos = 0u;
        while (pos < in_len) {
            size_t eol = pos;
            while (eol < in_len && in_buf[eol] != '\n') {
                eol++;
            }
            size_t line_len = eol - pos;
            int has_nl = (eol < in_len && in_buf[eol] == '\n');

            char line_tmp[512];
            size_t copy_len = (line_len < sizeof(line_tmp) - 1u) ? line_len : (sizeof(line_tmp) - 1u);
            memcpy(line_tmp, in_buf + pos, copy_len);
            line_tmp[copy_len] = '\0';
            char *trim = g4astra_trim_inplace(line_tmp);

            int match = 0;
            if (trim[0] != '#' && trim[0] != ';' && trim[0] != '[') {
                char *eq = strchr(trim, '=');
                if (eq != NULL) {
                    *eq = '\0';
                    char *k_trim = g4astra_trim_inplace(trim);
                    if (strlen(k_trim) == klen && g4astra_ascii_strieq(k_trim, key)) {
                        match = 1;
                    }
                }
            }

            if (match) {
                char rep[160];
                int rn = snprintf(rep, sizeof(rep), "%s=%d\n", key, val ? 1 : 0);
                if (rn <= 0 || out_len + (size_t)rn >= G4ASTRA_CFG_MAX_INI_BYTES) {
                    free(in_buf); free(out_buf);
                    return -1;
                }
                memcpy(out_buf + out_len, rep, (size_t)rn);
                out_len += (size_t)rn;
                replaced = 1;
            } else {
                size_t chunk = line_len + (has_nl ? 1u : 0u);
                if (out_len + chunk + 64u >= G4ASTRA_CFG_MAX_INI_BYTES) {
                    free(in_buf); free(out_buf);
                    return -1;
                }
                if (chunk > 0u) {
                    memcpy(out_buf + out_len, in_buf + pos, chunk);
                    out_len += chunk;
                }
                if (!has_nl && !replaced) {
                    out_buf[out_len++] = '\n';
                }
            }
            pos = eol + (has_nl ? 1u : 0u);
        }
    }

    if (!replaced) {
        char app_line[160];
        int an = snprintf(app_line, sizeof(app_line), "%s=%d\n", key, val ? 1 : 0);
        if (an <= 0 || out_len + (size_t)an >= G4ASTRA_CFG_MAX_INI_BYTES) {
            free(in_buf); free(out_buf);
            return -1;
        }
        memcpy(out_buf + out_len, app_line, (size_t)an);
        out_len += (size_t)an;
    }

    int rc = g4astra_write_atomic_buf(path, out_buf, out_len);
    free(in_buf);
    free(out_buf);
    return rc;
}

/* 从只读 SD 同步根检测受控一次性 ASTRA/cfg/make_wbi 标志：
 * 以 "<build_stamp>:<token>" 记录至 done_stamp_path，防止用户未删 SD 标志导致每次关机重复写 nflasha5 */
static inline int g4astra_arm_make_wbi_from_sd_once(const char *sd_root,
                                                    const char *build_stamp,
                                                    const char *make_wbi_path,
                                                    const char *done_stamp_path)
{
    if (!sd_root || !make_wbi_path || !done_stamp_path) {
        return 0;
    }
    char flag_path[320];
    if (snprintf(flag_path, sizeof(flag_path), "%s/ASTRA/cfg/make_wbi", sd_root) >= (int)sizeof(flag_path)) {
        return 0;
    }
    int fd = open(flag_path, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    char raw_tok[64];
    memset(raw_tok, 0, sizeof(raw_tok));
    ssize_t rn = read(fd, raw_tok, sizeof(raw_tok) - 1u);
    close(fd);
    if (rn > 0) {
        raw_tok[rn] = '\0';
    }
    char *tok = g4astra_trim_inplace(raw_tok);
    if (tok[0] == '\0') {
        tok = (char *)"1";
    }
    char stamp[160];
    int sn = snprintf(stamp, sizeof(stamp), "%s:%s\n",
                      (build_stamp && build_stamp[0]) ? build_stamp : "astra", tok);
    if (sn <= 0 || sn >= (int)sizeof(stamp)) {
        return 0;
    }
    int dfd = open(done_stamp_path, O_RDONLY);
    if (dfd >= 0) {
        char prev[160];
        memset(prev, 0, sizeof(prev));
        ssize_t pn = read(dfd, prev, sizeof(prev) - 1u);
        close(dfd);
        if (pn == (ssize_t)sn && memcmp(prev, stamp, (size_t)sn) == 0) {
            logf_("ASTRA_MAKE_WBI: SD 标志已在本版本消费过 (%s)，跳过重复布防防循环触发",
                  done_stamp_path);
            return 0;
        }
    }
    if (g4astra_write_atomic_buf(done_stamp_path, stamp, (size_t)sn) != 0 ||
        g4astra_write_atomic_buf(make_wbi_path, stamp, (size_t)sn) != 0) {
        (void)unlink(make_wbi_path);
        return -1;
    }
    logf_("ASTRA_MAKE_WBI: 检测到 SD 受控标志 %s，已一次性布防 %s", flag_path, make_wbi_path);
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_ASTRA_CONFIG_H */
