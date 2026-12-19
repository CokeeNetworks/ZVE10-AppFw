#ifndef ASTRA_RAMLIVE_R70_SDCORE_H
#define ASTRA_RAMLIVE_R70_SDCORE_H

/*
 * astra_ramlive_r70_sdcore.h —— 双引擎 (SD 卡优先 + /log 兜底) 零锁争抢与单线程 UI 同步总控
 *
 * 这段代码证明什么：
 *   1. 严格隔离 USB 模式 / 回放 / 录像：仅在拍摄待机 (sys_mode==2/3)、未录像且无 USB 数据线挂载时访问 PrFILE2 (B:/)，
 *      彻底消除五代 USB 大容量存储 Fsys_Unmount 卸载 B:/ 期间的并发争抢与误判拔卡；
 *   2. 后台子线程 rl_r70_worker_thread 绝不跨线程调用 appFw 内部函数 (rl_r64_sync_mymenu_maps / notify_dirty)，
 *      统一通过原子标志交由 THREAD_APP 主渲染帧边界 (rl_r70_ui_tick) 同步刷新菜单与脏标记。
 */

#ifdef ZVE10_RAMLIVE

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#define RL_R70_SD_ROOT       "/mnt/sd/ASTRA"
#define RL_R70_CFG_PATH      "/mnt/sd/ASTRA/config.ini"
#define RL_R70_FSYS_CFG      "B:/ASTRA/config.ini"
#define RL_R70_RAM_PLUG_DIR  "/tmp/astra_ramlive/plugins"
#include "astra_ramlive_r70_seed.h"

typedef struct astra_plugin_api_v1 {
    uint32_t abi_version; uintptr_t app_base, ob5_base, mp5_base; const char *sd_root, *ram_work_dir;
    void (*logf)(const char *fmt, ...); void (*hook_got)(uintptr_t, uintptr_t, void *, const char *);
    void *(*hook_thumb8)(uintptr_t, void *, const char *); void (*notify_dirty)(uint32_t);
} astra_plugin_api_t;
typedef int (*astra_plugin_init_fn_t)(const astra_plugin_api_t *api);

static uintptr_t g_rl_r70_app_base = 0u, g_rl_r70_ob5_base = 0u, g_rl_r70_mp5_base = 0u;
static volatile uint32_t g_rl_r70_loading_cfg = 0u, g_rl_r70_cfg_dirty = 0u, g_rl_r70_killswitch = 0u;
static volatile uint32_t g_rl_r70_sd_inited = 0u, g_rl_r70_want_ui_sync = 0u;
static volatile int32_t  g_rl_r70_pend_mss = -1, g_rl_r70_pend_msa = -1, g_rl_r70_pend_band = -1;
static volatile uint64_t g_rl_r70_dirty_ts_ms = 0ULL;

static inline void rl_r70_mark_cfg_dirty(void)
{
    if (__atomic_load_n(&g_rl_r70_loading_cfg, __ATOMIC_ACQUIRE) != 0u) return;
    __atomic_store_n(&g_rl_r70_dirty_ts_ms, g5_msec_now(), __ATOMIC_RELAXED);
    __atomic_store_n(&g_rl_r70_cfg_dirty, 1u, __ATOMIC_RELEASE);
}

static inline void rl_r70_ui_tick(uint32_t done_cnt)
{
    if (done_cnt < 6u || !g_rl_r70_app_base ||
        __atomic_exchange_n(&g_rl_r70_want_ui_sync, 0u, __ATOMIC_ACQ_REL) == 0u) return;
    int32_t mss  = __atomic_exchange_n(&g_rl_r70_pend_mss, -1, __ATOMIC_ACQ_REL);
    int32_t msa  = __atomic_exchange_n(&g_rl_r70_pend_msa, -1, __ATOMIC_ACQ_REL);
    int32_t band = __atomic_exchange_n(&g_rl_r70_pend_band, -1, __ATOMIC_ACQ_REL);
    if (mss >= 0 || msa >= 0) {
        rl_r74_apply_minss(mss >= 0 ? (int)mss : rl_r74_get_minss_val(),
                           msa >= 0 ? (int)msa : rl_r74_get_minss_auto());
    }
    if (band == 0 || band == 1) (void)rl_r61_hook_band_set((int)band);
    (void)rl_r64_sync_mymenu_maps(g_rl_r70_app_base);
    static const uint16_t sids[7] = { 0x04dau, 0x0455u, 0x058bu, 0x0437u, 0x046cu, 0x046du, 0x049fu };
    for (int i = 0; i < 7; ++i) rl_r64_notify_dirty(sids[i]);
}

static void rl_r70_prewarm_ui_cache(void)
{
    static const char *const k_uxc[5] = { "/usr/share/app/global.xdb", "/usr/share/app/style_cmn.uxc",
        "/usr/share/app/lang.uxb", "/usr/share/app/string_simplifiedchinese.uxc", "/usr/share/app/string_simplifiedchinese_f.uxc" };
    uint8_t *buf = (uint8_t *)malloc(32768u);
    if (!buf) return;
    unsigned files = 0u; unsigned long bytes = 0ul;
    for (unsigned i = 0u; i < 5u; ++i) {
        int fd = open(k_uxc[i], O_RDONLY); if (fd < 0) continue;
        ++files; ssize_t n; while ((n = read(fd, buf, 32768u)) > 0) bytes += (unsigned long)n;
        close(fd);
    }
    free(buf); logf_("RL_R70_PREWARM_UXC: files=%u bytes=%lu", files, bytes);
}

static int rl_r70_write_cfg_file(void)
{
    if (__atomic_load_n(&g_rl_r70_killswitch, __ATOMIC_ACQUIRE) || rl_r70_is_usb_busy()) return -1;
    char txt[448];
    int len = snprintf(txt, sizeof(txt),
        "# ZV-E10 ASTRA Pure-RAM SD Configuration (create ASTRA_OFF to disable all extensions)\n"
        "cfg_ver=4\nwifi_band=%u\noversample=%d\nmin_ss=%d\nmin_ss_auto=%d\n"
        "lut_group=%d\nlut_look=%d\nlut_style=%d\nshutter_sound=%d\nlcd_cal_preset=%d\nlcd_cal_temp=%d\n",
        (unsigned)rl_r60_get_wifi_band(), rl_r64_get_osm(), rl_r74_get_minss_val(), rl_r74_get_minss_auto(),
        rl_r64_get_lgrp(), rl_r64_get_look(), rl_r64_get_lsty(), rl_r64_get_snd(), rl_r64_get_cal(), rl_r64_get_tmp());
    if (len <= 0) return -1;
    if (rl_r70_is_fsys_b() && rl_r70_fsys_write_all(RL_R70_FSYS_CFG, txt, (size_t)len) == 0) return 0;
    if (!rl_r70_is_posix_sd()) return -1;
    (void)mkdir(RL_R70_SD_ROOT, 0777);
    FILE *fp = fopen(RL_R70_CFG_PATH ".tmp", "w");
    if (!fp) return -1;
    (void)fwrite(txt, 1u, (size_t)len, fp); fclose(fp);
    return rename(RL_R70_CFG_PATH ".tmp", RL_R70_CFG_PATH);
}

static void rl_r70_load_or_init_cfg(void)
{
    if (rl_r70_is_usb_busy()) return;
    char raw[512] = { 0 }; size_t got = 0u; int ok = 0;
    if (rl_r70_is_fsys_b() && rl_r70_fsys_read_all(RL_R70_FSYS_CFG, raw, sizeof(raw) - 1u, &got) == 0 && got > 8u) ok = 1;
    else if (rl_r70_is_posix_sd()) {
        int fd = open(RL_R70_CFG_PATH, O_RDONLY);
        if (fd >= 0) { ssize_t r = read(fd, raw, sizeof(raw) - 1u); close(fd); if (r > 8) ok = 1; }
    }
    if (!ok) { if (rl_r70_write_cfg_file() == 0) logf_("RL_R72_CFG_CREATED: B:/ASTRA/config.ini"); return; }
    __atomic_store_n(&g_rl_r70_loading_cfg, 1u, __ATOMIC_RELEASE);
    int cfg_ver = 1, raw_band = 0, want_grp = 0, want_lk = 0, want_sty = 0, want_mss = -1, want_msa = -1;
    char *savep = NULL;
    for (char *ln = strtok_r(raw, "\r\n", &savep); ln != NULL; ln = strtok_r(NULL, "\r\n", &savep)) {
        char *eq = (ln[0] == '#' || ln[0] == ';') ? NULL : strchr(ln, '=');
        if (!eq) continue;
        *eq = '\0'; int v = atoi(eq + 1);
        if (strcmp(ln, "cfg_ver") == 0)             cfg_ver = v;
        else if (strcmp(ln, "wifi_band") == 0)      raw_band = v;
        else if (strcmp(ln, "oversample") == 0)     (void)rl_r40_apply_oversample((uint32_t)v % RL_R38_OS_COUNT);
        else if (strcmp(ln, "min_ss") == 0)         want_mss = v;
        else if (strcmp(ln, "min_ss_auto") == 0)    want_msa = v;
        else if (strcmp(ln, "lut_group") == 0)      want_grp = v;
        else if (strcmp(ln, "lut_look") == 0)       want_lk = v;
        else if (strcmp(ln, "lut_style") == 0)      want_sty = v;
        else if (strcmp(ln, "shutter_sound") == 0)  { uint32_t mx = rl_r64_snd_opt_cnt(); rl_r40_apply_shutter_sound((v >= 0 && (uint32_t)v < mx) ? (uint32_t)v : 0u, 0); }
        else if (strcmp(ln, "lcd_cal_preset") == 0) { __atomic_store_n(&g_rl_r40_cal_preset, (uint32_t)v % 6u, __ATOMIC_RELEASE); (void)rl_r40_cal_apply_now(); }
        else if (strcmp(ln, "lcd_cal_temp") == 0)   { int k = v < 0 ? 0 : (v > 6 ? 6 : v); __atomic_store_n(&g_rl_r40_cal_temp, (int32_t)((k - 3) * 4), __ATOMIC_RELEASE); (void)rl_r40_cal_apply_now(); }
    }
    __atomic_store_n(&g_rl_r72_cur_style, (uint32_t)want_sty % RL_R72_STYLE_COUNT, __ATOMIC_RELEASE);
    { uint32_t mx = rl_r64_lgrp_cnt(); __atomic_store_n(&g_rl_r72_cur_grp, (want_grp >= 0 && (uint32_t)want_grp < mx) ? (uint32_t)want_grp : 0u, __ATOMIC_RELEASE); }
    if (want_lk > 0) {
        uint32_t lmx = rl_r64_look_cnt();
        __atomic_store_n(&g_rl_r72_cur_look, ((uint32_t)want_lk < lmx) ? (uint32_t)want_lk : 1u, __ATOMIC_RELEASE);
        (void)rl_r72_lut_apply_now();
    }
    if (want_mss >= 0) __atomic_store_n(&g_rl_r70_pend_mss, want_mss, __ATOMIC_RELEASE);
    if (want_msa >= 0) __atomic_store_n(&g_rl_r70_pend_msa, want_msa, __ATOMIC_RELEASE);
    if (cfg_ver >= 2 && (raw_band == 1 || raw_band == 2)) __atomic_store_n(&g_rl_r70_pend_band, (raw_band == 2) ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r70_loading_cfg, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r70_want_ui_sync, 1u, __ATOMIC_RELEASE);
    if (cfg_ver < 4) (void)rl_r70_write_cfg_file();
    logf_("RL_R72_CFG_LOADED: ver=%d band=%u osm=%d lut=(%d,%d,%d) snd=%d cal=%d tmp=%d",
          cfg_ver, (unsigned)rl_r60_get_wifi_band(), rl_r64_get_osm(),
          rl_r64_get_lgrp(), rl_r64_get_look(), rl_r64_get_lsty(), rl_r64_get_snd(), rl_r64_get_cal(), rl_r64_get_tmp());
}

static void rl_r70_load_sd_plugins(void)
{
    DIR *dp = opendir(RL_R70_SD_ROOT "/plugins");
    if (!dp) return;
    (void)mkdir("/tmp/astra_ramlive", 0755); (void)mkdir(RL_R70_RAM_PLUG_DIR, 0755);
    astra_plugin_api_t api = { 1u, g_rl_r70_app_base, g_rl_r70_ob5_base, g_rl_r70_mp5_base,
                               RL_R70_SD_ROOT, "/tmp/astra_ramlive", logf_, hook_got_slot, make_thumb_trampoline_8, rl_r64_notify_dirty };
    unsigned loaded = 0u, faulted = 0u; long my_tid = (long)syscall(SYS_gettid); struct dirent *de;
    while ((de = readdir(dp)) != NULL && (loaded + faulted) < 8u) {
        size_t len = strlen(de->d_name);
        if (len < 4u || de->d_name[0] == '.' || strcmp(de->d_name + len - 3u, ".so") != 0) continue;
        char sp[192], tp[192]; struct stat st;
        snprintf(sp, sizeof(sp), RL_R70_SD_ROOT "/plugins/%s", de->d_name);
        snprintf(tp, sizeof(tp), RL_R70_RAM_PLUG_DIR "/%s", de->d_name);
        if (stat(sp, &st) != 0 || st.st_size <= 64 || st.st_size > 524288) continue;
        int sfd = open(sp, O_RDONLY), dfd = (sfd >= 0) ? open(tp, O_WRONLY | O_CREAT | O_TRUNC, 0755) : -1;
        if (sfd < 0 || dfd < 0) { if (sfd >= 0) close(sfd); continue; }
        uint8_t cbuf[8192]; ssize_t n; int cerr = 0;
        while ((n = read(sfd, cbuf, sizeof(cbuf))) > 0) if (write(dfd, cbuf, (size_t)n) != n) { cerr = 1; break; }
        close(dfd); close(sfd); if (cerr) continue;
        void *volatile h = NULL; g_rl_plugin_sb_sig = 0;
        if (sigsetjmp(g_rl_plugin_sb_jmp, 1) == 0) {
            __atomic_store_n(&g_rl_plugin_sb_tid, my_tid, __ATOMIC_RELEASE);
            h = dlopen(tp, RTLD_NOW | RTLD_LOCAL);
            astra_plugin_init_fn_t fn = h ? (astra_plugin_init_fn_t)dlsym(h, "astra_plugin_init") : NULL;
            int rc = fn ? fn(&api) : -1;
            __atomic_store_n(&g_rl_plugin_sb_tid, 0, __ATOMIC_RELEASE);
            if (h && rc == 0) { ++loaded; logf_("RL_R70_PLUGIN_OK: %s -> 0", de->d_name); }
            else { if (h) dlclose(h); (void)unlink(tp); }
        } else {
            __atomic_store_n(&g_rl_plugin_sb_tid, 0, __ATOMIC_RELEASE);
            ++faulted; if (h) dlclose(h); (void)unlink(tp);
            logf_("RL_R70_PLUGIN_ISOLATED_FAULT: %s sig=%d", de->d_name, g_rl_plugin_sb_sig);
        }
    }
    closedir(dp);
}

static void rl_r70_rescan_dual_assets_bg(void)
{
    __atomic_store_n(&g_rl_r40_sd_cnt, 0u, __ATOMIC_RELEASE); __atomic_store_n(&g_rl_r40_sd_scanned, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r72_grp_cnt, 0u, __ATOMIC_RELEASE); __atomic_store_n(&g_rl_r72_lut_scanned, 0, __ATOMIC_RELEASE);
    rl_r40_scan_sd_wavs(); rl_r72_scan_lut_packs();
    __atomic_store_n(&g_rl_r70_want_ui_sync, 1u, __ATOMIC_RELEASE);
    rl_r40_wake_worker(0u, 1u);
}

static void rl_r70_try_init_sd_once(void)
{
    if (rl_r70_is_usb_busy()) return;
    int has_b = rl_r70_is_fsys_b(), has_p = rl_r70_is_posix_sd();
    if (__atomic_load_n(&g_rl_r70_sd_inited, __ATOMIC_ACQUIRE) || (!has_b && !has_p)) return;
    __atomic_store_n(&g_rl_r70_sd_inited, 1u, __ATOMIC_RELEASE);
    if (rl_r70_fsys_exists("B:/ASTRA_OFF") || rl_r70_fsys_exists("B:/ASTRA/ASTRA_OFF") ||
        access("/mnt/sd/ASTRA_OFF", F_OK) == 0 || access(RL_R70_SD_ROOT "/ASTRA_OFF", F_OK) == 0) {
        __atomic_store_n(&g_rl_r70_killswitch, 1u, __ATOMIC_RELEASE);
        logf_("RL_R70_KILLSWITCH: ASTRA_OFF detected -> SD extensions bypassed"); return;
    }
    if (has_b && !rl_r70_is_usb_busy()) {
        if (g_rl_r70_fs.mkd) {
            (void)g_rl_r70_fs.mkd("B:/ASTRA"); (void)g_rl_r70_fs.mkd("B:/ASTRA/luts");
            (void)g_rl_r70_fs.mkd("B:/ASTRA/sounds"); (void)g_rl_r70_fs.mkd("B:/ASTRA/plugins");
        }
        rl_r70_seed_dir_from_log("B:/ASTRA/luts", "/log/astra_g5/luts", rl_r72_is_zplook_name, "lut");
        rl_r70_seed_dir_from_log("B:/ASTRA/sounds", "/log/astra_g5/sounds", rl_r40_is_wav_name, "wav");
    }
    if (has_p) {
        (void)mkdir(RL_R70_SD_ROOT, 0777); (void)mkdir(RL_R70_SD_ROOT "/plugins", 0777);
        (void)mkdir(RL_R70_SD_ROOT "/sounds", 0777); (void)mkdir(RL_R70_SD_ROOT "/luts", 0777);
    }
    if (!rl_r70_is_usb_busy()) {
        rl_r70_rescan_dual_assets_bg();
        rl_r70_load_or_init_cfg();
        if (has_p) rl_r70_load_sd_plugins();
    }
}

static void *rl_r70_worker_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < 120 && __atomic_load_n(&g_real_drawfb_done_cnt, __ATOMIC_ACQUIRE) < 4u; ++i) usleep(100000u);
    usleep(400000u);
    rl_r70_prewarm_ui_cache();
    if (!rl_r70_is_usb_busy()) { rl_r40_scan_sd_wavs(); rl_r72_scan_lut_packs(); }
    __atomic_store_n(&g_rl_r70_want_ui_sync, 1u, __ATOMIC_RELEASE);
    for (;;) {
        uint32_t sm = __atomic_load_n(&g_rl_r39_sys_mode, __ATOMIC_ACQUIRE);
        int rec_busy = (__atomic_load_n(&g_rl_r28_start_cnt, __ATOMIC_ACQUIRE) != __atomic_load_n(&g_rl_r28_stop_cnt, __ATOMIC_ACQUIRE));
        if ((sm == 2u || sm == 3u) && !rec_busy && !rl_r70_is_usb_busy()) {
            if (__atomic_load_n(&g_rl_r70_sd_inited, __ATOMIC_ACQUIRE) &&
                !rl_r70_is_fsys_b() && !rl_r70_is_posix_sd() && !rl_r78_is_phys_card_present(1)) {
                __atomic_store_n(&g_rl_r70_sd_inited, 0u, __ATOMIC_RELEASE);
                rl_r70_rescan_dual_assets_bg();
                logf_("RL_R72_SD_UNMOUNTED: 物理拔卡已确认，无缝回退机身 /log 兜底滤镜与快门音");
            }
            if (!__atomic_load_n(&g_rl_r70_sd_inited, __ATOMIC_ACQUIRE)) rl_r70_try_init_sd_once();
            if (__atomic_load_n(&g_rl_r70_cfg_dirty, __ATOMIC_ACQUIRE) != 0u &&
                (g5_msec_now() - __atomic_load_n(&g_rl_r70_dirty_ts_ms, __ATOMIC_RELAXED)) >= 1500ULL) {
                __atomic_store_n(&g_rl_r70_cfg_dirty, 0u, __ATOMIC_RELEASE);
                (void)rl_r70_write_cfg_file();
            }
        }
        sleep(1);
    }
    return NULL;
}

static inline void rl_r70_install_sdcore(uintptr_t app_base, uintptr_t ob5_base, uintptr_t mp5_base)
{
    g_rl_r70_app_base = app_base; g_rl_r70_ob5_base = ob5_base; g_rl_r70_mp5_base = mp5_base;
    rl_r70_fsys_init_once();
    pthread_attr_t at; pthread_t th; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 128u * 1024u); int rc = pthread_create(&th, &at, rl_r70_worker_thread, NULL);
    pthread_attr_destroy(&at); logf_("RL_R70_SDCORE_INIT: worker_rc=%d fsys_b_supported=1", rc);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R70_SDCORE_H */
