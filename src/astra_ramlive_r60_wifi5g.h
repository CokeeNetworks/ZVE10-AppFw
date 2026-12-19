#ifndef ASTRA_RAMLIVE_R60_WIFI5G_H
#define ASTRA_RAMLIVE_R60_WIFI5G_H

/*
 * astra_ramlive_r60_wifi5g.h —— R60/R71 纯内存态 Wi-Fi 双频射频解锁、ODL 即时挂钩与无线 Backup 影子存储
 *
 * 这段代码证明什么：
 *   1. 经 ZV-E10 libWlanResource.so (0x6884..0x6d40) 与 bcm4339.bin CLM 国别表 (0x7a7ae..0x7a898) 实测证实：
 *      国行出厂 Backup 0x00a5000b/0x00a5000c 指向单频 NVRAM (09/10, regrev=83/84, 5G locale=02/01/00 彻底禁能 5GHz)，
 *      导致 P2P_GROUP_ADD freq=5745 返回 FAIL 并卡死 CStateP2PProcessingGOActivating (0x87408)，0x01b4 二维码留空；
 *      覆盖 0x00a5000b/0x00a5000c -> 5 (bcm4339_*_05.txt, regrev=79: 2.4G ch1..13 + 5G ch36..48/149..165 全开)
 *      及 0x00a50001 -> 1 (ch1..13)，并挂钩 libObj.so/libMWF.so GOT[dlopen] 在 ODL 装载瞬间完成无线库 GOT 注入；
 *   2. 默认频段设为兼容性最佳的 2.4GHz (band=1, ch=6/2437MHz)，菜单切换 5GHz (band=2, ch=149/5745MHz) 双频皆可原生起热点。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <dlfcn.h>
#include <pthread.h>

typedef int   (*rl_r60_bk_read_fn_t)(uint32_t id, void *buf);
typedef int   (*rl_r60_bk_nread_fn_t)(uint32_t id, void *buf, uint32_t size);
typedef int   (*rl_r60_bk_get_ds_fn_t)(uint32_t id);
typedef void *(*rl_r60_dlopen_fn_t)(const char *file, int mode);

typedef struct {
    uint32_t id;
    uint16_t len;
    uint8_t  used;
    uint8_t  pad;
    uint8_t  data[128];
} rl_r60_bk_slot_t;

#define RL_R60_SHADOW_CAP 48u

static rl_r60_bk_read_fn_t   g_rl_r60_orig_bk_read   = NULL;
static rl_r60_bk_nread_fn_t  g_rl_r60_orig_bk_nread  = NULL;
static rl_r60_bk_get_ds_fn_t g_rl_r60_orig_bk_get_ds = NULL;
static rl_r60_dlopen_fn_t    g_rl_r60_orig_dlopen    = NULL;
static pthread_mutex_t       g_rl_r60_bk_mtx         = PTHREAD_MUTEX_INITIALIZER;
static rl_r60_bk_slot_t      g_rl_r60_shadow[RL_R60_SHADOW_CAP];
static volatile uint8_t      g_rl_r60_wifi_band      = 1u;   /* R71 默认 2.4GHz (1=2.4GHz, 2=5GHz)，全手机秒出二维码 */
static volatile uint8_t      g_rl_r60_wifi_chan      = 0xffu;
static volatile uint8_t      g_rl_r60_go_ch_2g       = 6u;   /* 2.4GHz P2P GO 真实信道 (2437MHz) */
static volatile uint8_t      g_rl_r60_go_ch_5g       = 149u; /* 5GHz P2P GO 真实信道 (5745MHz UNII-3) */
static volatile uint32_t     g_rl_r60_bk_hit_cnt     = 0u;
static volatile uint32_t     g_rl_r60_bk_wr_cnt      = 0u;
static uintptr_t             g_rl_r60_hooked_bases[12];
static inline void rl_r70_mark_cfg_dirty(void);
static void rl_r60_sync_wireless_lib_gots(void);
static void rl_r73_sync_infraremote_ufw_backup_gots(void);

static inline int rl_r60_buf_ok(const void *p)
{
    uintptr_t v = (uintptr_t)p;
    return (v >= 0x10000u && v < 0xc0000000u);
}

static inline void rl_r60_set_wifi_band(uint8_t band, uint8_t ch)
{
    if (band == 1u || band == 2u) __atomic_store_n(&g_rl_r60_wifi_band, band, __ATOMIC_RELEASE);
    if (ch != 0u) __atomic_store_n(&g_rl_r60_wifi_chan, ch, __ATOMIC_RELEASE);
}

static inline uint8_t rl_r60_get_wifi_band(void)
{
    uint8_t b = __atomic_load_n(&g_rl_r60_wifi_band, __ATOMIC_ACQUIRE);
    return (b == 1u || b == 2u) ? b : 1u;
}

static int rl_r60_lookup_override(uint32_t id, void *buf, uint32_t max_len)
{
    if (!rl_r60_buf_ok(buf) || max_len == 0u) return 0;
    uint8_t *dst = (uint8_t *)buf;

    /* 门禁 1&2: 双频UI(0x02cf0005)、AP/WPS总开关(0x02cf1844)、2.4G 1..13信道(0x00a50001) 与 18项5G信道(0x013e003a..4b) */
    if (id == 0x02cf0005u || id == 0x02cf1844u || id == 0x00a50001u || (id >= 0x013e003au && id <= 0x013e004bu)) { dst[0] = 1u; return 1; }
    /* 门禁 2b (R71): libWlanResource get_bcmdhd_insmod_args NVRAM 索引 -> 05 (regrev=79: 2.4G ch1..13 + 5G UNII-1/3 全开) */
    if (id == 0x00a5000bu || id == 0x00a5000cu) { dst[0] = 5u; return 1; }
    /* 门禁 3a: SoftAP/用户频段设置 (0x013e0061: byte[0]=band, byte[1]=0xff 自动选频) */
    if (id == 0x013e0061u && max_len >= 2u) {
        dst[0] = rl_r60_get_wifi_band();
        dst[1] = __atomic_load_n(&g_rl_r60_wifi_chan, __ATOMIC_ACQUIRE);
        return 2;
    }
    /* 门禁 3b: P2P GO 备份信道 (0x013e0022: byte[1] 为真实合法信道) */
    if (id == 0x013e0022u && max_len >= 2u) {
        uint8_t b = rl_r60_get_wifi_band();
        dst[0] = b;
        dst[1] = (b == 2u) ? __atomic_load_n(&g_rl_r60_go_ch_5g, __ATOMIC_ACQUIRE) : __atomic_load_n(&g_rl_r60_go_ch_2g, __ATOMIC_ACQUIRE);
        return 2;
    }
    /* 门禁 4: Gen5 UI setting_wi_fi_frequency_band_t (0=2.4GHz, 1=5GHz) */
    if (id == 0x020005d3u) {
        memset(dst, 0, (max_len < 4u) ? max_len : 4u);
        dst[0] = (rl_r60_get_wifi_band() == 2u) ? 1u : 0u;
        return (max_len >= 4u) ? 4 : 1;
    }

    int matched = 0;
    pthread_mutex_lock(&g_rl_r60_bk_mtx);
    for (unsigned i = 0u; i < RL_R60_SHADOW_CAP; ++i) {
        if (g_rl_r60_shadow[i].used && g_rl_r60_shadow[i].id == id) {
            uint32_t n = g_rl_r60_shadow[i].len;
            if (n > max_len) n = max_len;
            memcpy(dst, g_rl_r60_shadow[i].data, n);
            matched = (int)n;
            break;
        }
    }
    pthread_mutex_unlock(&g_rl_r60_bk_mtx);
    return matched;
}

static void rl_r60_record_shadow_write(uint32_t id, const void *ptr, uint32_t len_hint)
{
    if (!rl_r60_buf_ok(ptr)) return;
    const uint8_t *src = (const uint8_t *)ptr;

    if (id == 0x013e0061u || id == 0x013e0022u) {
        uint8_t b = src[0], c = src[1];
        if (id == 0x013e0061u && (b == 1u || b == 2u)) { rl_r60_set_wifi_band(b, c ? c : 0xffu); rl_r70_mark_cfg_dirty(); }
        if (id == 0x013e0022u) {
            if (b == 1u || b == 2u) rl_r60_set_wifi_band(b, 0xffu);
            if (c >= 1u && c <= 14u) __atomic_store_n(&g_rl_r60_go_ch_2g, c, __ATOMIC_RELEASE);
            else if (c >= 36u && c != 0xffu) __atomic_store_n(&g_rl_r60_go_ch_5g, c, __ATOMIC_RELEASE);
        }
        logf_("RL_R60_WIFI_BAND_WR: id=0x%08x -> band=%u ch=0x%02x", id, (unsigned)b, (unsigned)c);
        return;
    }
    if (id == 0x020005d3u) {
        rl_r60_set_wifi_band((src[0] == 1u) ? 2u : 1u, 0xffu);
        rl_r70_mark_cfg_dirty();
        return;
    }

    uint32_t ds = len_hint;
    if (ds == 0u && g_rl_r60_orig_bk_get_ds) { int q = g_rl_r60_orig_bk_get_ds(id); if (q > 0) ds = (uint32_t)q; }
    if (ds == 0u) ds = 4u;
    if (ds > 128u) ds = 128u;

    pthread_mutex_lock(&g_rl_r60_bk_mtx);
    int free_idx = -1;
    for (unsigned i = 0u; i < RL_R60_SHADOW_CAP; ++i) {
        if (g_rl_r60_shadow[i].used && g_rl_r60_shadow[i].id == id) {
            g_rl_r60_shadow[i].len = (uint16_t)ds;
            memcpy(g_rl_r60_shadow[i].data, src, ds);
            free_idx = -2;
            break;
        }
        if (!g_rl_r60_shadow[i].used && free_idx == -1) free_idx = (int)i;
    }
    if (free_idx >= 0) {
        g_rl_r60_shadow[free_idx].used = 1u;
        g_rl_r60_shadow[free_idx].id   = id;
        g_rl_r60_shadow[free_idx].len  = (uint16_t)ds;
        memcpy(g_rl_r60_shadow[free_idx].data, src, ds);
    }
    pthread_mutex_unlock(&g_rl_r60_bk_mtx);
}

static int rl_r60_hook_backup_read(uint32_t id, void *buf)
{
    int ov = rl_r60_lookup_override(id, buf, 128u);
    if (ov > 0) {
        uint32_t seq = __sync_add_and_fetch(&g_rl_r60_bk_hit_cnt, 1u);
        if (seq <= 28u) {
            const uint8_t *p = (const uint8_t *)buf;
            logf_("RL_R60_BK_READ_OV #%u: id=0x%08x -> rc=%d b0=0x%02x b1=0x%02x",
                  seq, id, ov, p[0], (ov >= 2) ? p[1] : 0u);
        }
        return ov;
    }
    int rc = g_rl_r60_orig_bk_read ? g_rl_r60_orig_bk_read(id, buf) : -1;
    if (rc > 0 && rl_r60_buf_ok(buf) &&
        (id == 0x013e0012u || id == 0x013e0013u || id == 0x003e0005u)) {
        uint32_t seq = __sync_add_and_fetch(&g_rl_r60_bk_hit_cnt, 1u);
        if (seq <= 40u) {
            const uint8_t *p = (const uint8_t *)buf;
            logf_("RL_R61_BLE_BK_RD #%u: id=0x%08x -> rc=%d b=%02x,%02x,%02x,%02x",
                  seq, id, rc, p[0], p[1], p[2], p[3]);
        }
    }
    return rc;
}

static int rl_r60_hook_backup_nread(uint32_t id, void *buf, uint32_t size)
{
    int ov = rl_r60_lookup_override(id, buf, size);
    if (ov > 0) {
        uint32_t seq = __sync_add_and_fetch(&g_rl_r60_bk_hit_cnt, 1u);
        if (seq <= 28u) {
            logf_("RL_R60_BK_NREAD_OV #%u: id=0x%08x sz=%u -> rc=%d b0=0x%02x",
                  seq, id, size, ov, *(const uint8_t *)buf);
        }
        return ov;
    }
    return g_rl_r60_orig_bk_nread ? g_rl_r60_orig_bk_nread(id, buf, size) : -1;
}

static int rl_r60_hook_wlib_backup_write(uintptr_t subsys, uint32_t id, const void *ptr)
{
    rl_r60_record_shadow_write(id, ptr, 0u);
    int ds = g_rl_r60_orig_bk_get_ds ? g_rl_r60_orig_bk_get_ds(id) : 0;
    int rc = (ds > 0) ? ds : 1;
    uint32_t seq = __sync_add_and_fetch(&g_rl_r60_bk_wr_cnt, 1u);
    if (seq <= 24u) {
        logf_("RL_R60_WLIB_BK_WR #%u: sub=0x%lx id=0x%08x -> rc=%d (RAM-only)",
              seq, (unsigned long)subsys, id, rc);
    }
    return rc;
}

static int rl_r60_hook_wlib_sync_noop(uintptr_t a0, uintptr_t a1) { (void)a0; (void)a1; return 0; }

static int rl_r60_hook_app_backup_write(uintptr_t subsys, uintptr_t id, uintptr_t ptr)
{
    rl_r60_record_shadow_write((uint32_t)id, (const void *)ptr, 0u);
    return rl_r27_backup_write_noop(subsys, id, ptr);
}

static int rl_r60_hook_app_backup_write_attr(uintptr_t attr, uintptr_t subsys, uintptr_t id, uintptr_t ptr)
{
    rl_r60_record_shadow_write((uint32_t)id, (const void *)ptr, 0u);
    return rl_r27_backup_write_attr_noop(attr, subsys, id, ptr);
}

static void rl_r60_sync_wireless_lib_gots(void)
{
    static const struct {
        const char *so_name;
        uintptr_t   got_read;
        uintptr_t   got_write;
        uintptr_t   got_nread;
        uintptr_t   got_sync;
    } k_libs[11] = {
        { "libNetService.so",              0x000a865cu, 0x000a93ecu, 0x000a96d0u, 0u          },
        { "libWlanResource.so",            0x00008208u, 0x000082ccu, 0u,          0u          },
        { "libInfraBluetoothLowEnergy.so", 0x00042278u, 0x00042518u, 0u,          0u          },
        { "libInfraBluetooth.so",          0x0001d754u, 0x0001d890u, 0u,          0x0001d7a0u },
        { "libInfraBluetoothCore.so",      0x000305fcu, 0x00030910u, 0u,          0u          },
        { "libInfraDlnaControl.so",        0x0005b364u, 0x0005b974u, 0u,          0u          },
        { "libInfraPtpControl.so",         0x0001b38cu, 0x0001b5b8u, 0u,          0u          },
        { "libNetCommon.so",               0x00023638u, 0u,          0u,          0u          },
        { "libInfraRemote.so",             0x0084afccu, 0u,          0u,          0u          },
        { "libInfraNetDeviceInfo.so",      0x000098f0u, 0x0000991cu, 0u,          0u          },
        { "libInfraNetworkServiceInfo.so", 0x0000fbf0u, 0x0000fd08u, 0u,          0u          },
    };
    for (unsigned i = 0u; i < 11u; ++i) {
        uintptr_t base = get_module_base_maps(k_libs[i].so_name);
        if (!base) { g_rl_r60_hooked_bases[i] = 0u; continue; }
        if (g_rl_r60_hooked_bases[i] == base && k_libs[i].got_read &&
            *(const volatile uintptr_t *)(base + k_libs[i].got_read) == (uintptr_t)rl_r60_hook_backup_read)
            continue;
        g_rl_r60_hooked_bases[i] = base;
        if (k_libs[i].got_read)  hook_got_slot(base, k_libs[i].got_read,  (void *)rl_r60_hook_backup_read,       k_libs[i].so_name);
        if (k_libs[i].got_write) hook_got_slot(base, k_libs[i].got_write, (void *)rl_r60_hook_wlib_backup_write, k_libs[i].so_name);
        if (k_libs[i].got_nread) hook_got_slot(base, k_libs[i].got_nread, (void *)rl_r60_hook_backup_nread,      k_libs[i].so_name);
        if (k_libs[i].got_sync)  hook_got_slot(base, k_libs[i].got_sync,  (void *)rl_r60_hook_wlib_sync_noop,    k_libs[i].so_name);
        logf_("RL_R60_WLIB_HOOKED: %s base=0x%lx", k_libs[i].so_name, (unsigned long)base);
    }
}

static void *rl_r60_hook_dlopen(const char *file, int mode)
{
    void *h = g_rl_r60_orig_dlopen ? g_rl_r60_orig_dlopen(file, mode) : NULL;
    if (h && file) { rl_r60_sync_wireless_lib_gots(); rl_r73_sync_infraremote_ufw_backup_gots(); }
    return h;
}

static inline void rl_r60_install_wifi5g(uintptr_t app_base)
{
    g_rl_r60_orig_bk_read   = (rl_r60_bk_read_fn_t)dlsym(RTLD_DEFAULT, "Backup_read");
    g_rl_r60_orig_bk_nread  = (rl_r60_bk_nread_fn_t)dlsym(RTLD_DEFAULT, "Backup_nread");
    g_rl_r60_orig_bk_get_ds = (rl_r60_bk_get_ds_fn_t)dlsym(RTLD_DEFAULT, "Backup_get_datasize");
    g_rl_r60_orig_dlopen    = (rl_r60_dlopen_fn_t)dlsym(RTLD_DEFAULT, "dlopen");

    if (app_base) {
        if (g_rl_r60_orig_bk_read)  hook_got_slot(app_base, 0x0377b308u, (void *)rl_r60_hook_backup_read,  "appFw GOT[Backup_read:R60]");
        if (g_rl_r60_orig_bk_nread) hook_got_slot(app_base, 0x0377b2e8u, (void *)rl_r60_hook_backup_nread, "appFw GOT[Backup_nread:R60]");
        hook_got_slot(app_base, 0x0377aea0u, (void *)rl_r60_hook_app_backup_write,      "appFw GOT[Backup_write:R60]");
        hook_got_slot(app_base, 0x0377b4e8u, (void *)rl_r60_hook_app_backup_write_attr, "appFw GOT[Backup_write_attr:R60]");
    }
    uintptr_t obj_b = get_module_base_maps("libObj.so"), mwf_b = get_module_base_maps("libMWF.so");
    if (g_rl_r60_orig_dlopen && obj_b) hook_got_slot(obj_b, 0x013d9a44u, (void *)rl_r60_hook_dlopen, "libObj GOT[dlopen:R71]");
    if (g_rl_r60_orig_dlopen && mwf_b) hook_got_slot(mwf_b, 0x00043464u, (void *)rl_r60_hook_dlopen, "libMWF GOT[dlopen:R71]");
    rl_r60_sync_wireless_lib_gots();
    logf_("RL_R71_WIFI5G_INIT: bk_read=%p dlopen=%p obj=0x%lx default_band=%u (2.4GHz+5G_CLM05)",
          (void *)g_rl_r60_orig_bk_read, (void *)g_rl_r60_orig_dlopen, (unsigned long)obj_b, (unsigned)g_rl_r60_wifi_band);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R60_WIFI5G_H */
