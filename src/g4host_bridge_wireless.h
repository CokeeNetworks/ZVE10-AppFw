#ifndef G4HOST_BRIDGE_WIRELESS_H
#define G4HOST_BRIDGE_WIRELESS_H

/* =========================================================================
 * g4host_bridge_wireless.h —— Sony ZV-E10 宿主移植 Gen5 ASTRA 无线跨代桥接层
 *
 * 核心职责 (Creators' App 100% 兼容版):
 *   1. 5GHz Wi-Fi NVRAM 读覆写层: 0x00a5000b/0c -> 5 (regrev=79),
 *      0x02cf0005 / 0x02cf1844 / 0x00a50001 / 0x013e003a..4b -> 1,
 *      并与 0x013e0061 / 0x013e0022 / 0x020005d3 双向同步 RAM 频段状态 (绝不写 /setting/BACKUP.BIN);
 *   2. 无线动态库 GOT 懒加载同步 (libNetService / libWlanResource / BLE / Bluetooth 等);
 *   3. 缺失五代 ODL PRG 虚拟化 ({0x0171,0x0172,0x0176,0x019f,0x01ac,0x01af,0x01b0,0x02d8,0x02f5,0x0300}),
 *      含 appFw 异步等待器 (0x02bb6244)、BTClassic NOOP (0x02b35540/56bc)、PRM1038 (0x02bbc57a) 及 CCPF/Cert 桩;
 *   4. NetService (0x013e8402) MAC/ifname/频段重映射 + BLE (0x01a00581) 放行 SeStartAdv;
 *   5. 原生「Wi-Fi 频带 (2.4GHz / 5GHz)」菜单使能极性与确认回调绑定。
 *
 * 严格约束:
 *   - 零 RTLD_DEFAULT, 零 __thread / PT_TLS;
 *   - 严禁触碰 Creators' App 配对模式、扫码/SSDP 链路或 PTP/MTP 伪装 GOT 槽。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <setjmp.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>
#if !defined(_WIN32)
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef RTLD_NOLOAD
#define RTLD_NOLOAD 0x00004
#endif

#define G4WLS_FAKE_MSG_MAGIC      0x5236304du
#define G4WLS_SHADOW_CAP          48u
#define G4WLS_MAX_BK_VAL_SZ       4096u

#define G4WLS_APPFW_GOT_DYN_ID    0x0377ae1cu
#define G4WLS_APPFW_GOT_VALLOC    0x0377b5e4u
#define G4WLS_APPFW_GOT_FREE      0x0377b62cu
#define G4WLS_APPFW_GOT_SND_SYNC  0x0377b578u
#define G4WLS_APPFW_GOT_REG_SYNC  0x0377b43cu
#define G4WLS_APPFW_GOT_PUBKEY    0x0377acb0u
#define G4WLS_APPFW_GOT_CCPF_GET  0x0377add4u
#define G4WLS_APPFW_GOT_CCPF_DEL  0x0377b110u
#define G4WLS_APPFW_GOT_CERT_C1   0x0377b0b4u
#define G4WLS_APPFW_GOT_CERT_D1   0x0377ad68u

#define G4WLS_ASYNC_WAIT_OFF      0x02bb6244u
#define G4WLS_ASYNC_WAIT_RCV_LO   0x02bb6254u
#define G4WLS_ASYNC_WAIT_RCV_HI   0x02bb6268u
#define G4WLS_ASYNC_WAIT_TMO_MS   5000
#define G4WLS_BTC_ASYNC_OFF       0x02b35540u
#define G4WLS_BTC_SYNC_OFF        0x02b356bcu
#define G4WLS_PRM1038_INIT_OFF    0x02bbc57au
#define G4WLS_START_REMOCON_OFF   0x02b1da4cu
#define G4WLS_START_REM_AVOID_OFF 0x02b1da70u
#define G4WLS_START_FUNC_MODE5_OFF 0x02fd489cu /* StartFunctionCmd(0x3a4a,0x1000) 映射表[5]: 5代模式4 -> 4代InfraRemoteIP模式1 */
#define G4WLS_G4_OBJREM_UNREG_OFF 0x003a1d2cu
#define G4WLS_REMOTE_GOT_UFW_RD   0x00850ec4u
#define G4WLS_REMOTE_GOT_UFW_WR   0x00851c18u

#define G4WLS_BAND_SUP_FN_OFF     0x012526a0u
#define G4WLS_BAND_EN1_FN_OFF     0x012261eau
#define G4WLS_BAND_GET_FN_OFF     0x0122620eu
#define G4WLS_BAND_SET_FN_OFF     0x0126e102u
#define G4WLS_BAND_CFM_FN_OFF     0x013d85f5u
#define G4WLS_CHILD_VAL_FN_OFF    0x011e5e31u
#define G4WLS_NOTIFY_DIRTY_OFF    0x01c1f70du

#define G4WLS_WIFI_BAND_VAL_OFF   0x07436f2cu
#define G4WLS_WIFI_BAND_OBJ_OFF   0x07436f30u
#define G4WLS_WIFI_BAND_DST_OFF   0x0747cf7cu

typedef int   (*g4wls_bk_read_fn_t)(uint32_t id, void *buf);
typedef int   (*g4wls_bk_nread_fn_t)(uint32_t id, void *buf, uint32_t size);
typedef int   (*g4wls_bk_get_ds_fn_t)(uint32_t id);
typedef int   (*g4wls_osal_dyn_id_fn_t)(uint32_t cmd, uint32_t prg_id, uintptr_t arg2);
typedef int   (*g4wls_osal_valloc_fn_t)(uint32_t qid, void **out_msg, uint32_t size, uint32_t flag);
typedef int   (*g4wls_osal_free_fn_t)(uint32_t qid, void *msg);
typedef int   (*g4wls_osal_sync_fn_t)(uint32_t qid, void *msg);
typedef int   (*g4wls_pub_key_fn_t)(uint32_t arg0);
typedef int   (*g4wls_async_wait_fn_t)(void *out_resp, uint32_t resp_size, uint32_t waiter_id);
typedef int   (*g4wls_get_int_fn_t)(void);
typedef int   (*g4wls_set_int_fn_t)(int val);
typedef int   (*g4wls_child_val_fn_t)(uint32_t cid);
typedef void  (*g4wls_cfm_fn_t)(uint32_t cid);
typedef void  (*g4wls_notify_fn_t)(uint32_t setting_id);
typedef int   (*g4wls_ns_if_fn_t)(char *out_name);
typedef int   (*g4wls_mwf_get_inst_fn_t)(const char *name, int idx, void **out_obj);
typedef int   (*g4wls_reg_sync_cb_fn_t)(uint32_t qid, void **out_hdl, void *cb, void *arg);
typedef int   (*g4wls_unreg_cb_fn_t)(uint32_t qid, void *hdl);
typedef int   (*g4wls_sync_cb_fn_t)(void *msg, void *arg, uintptr_t a2, uintptr_t a3);
typedef int   (*g4wls_ufw_bk_rd_fn_t)(uint32_t id, void *buf, int sz);
typedef uint32_t (*g4wls_objmsg_u32_fn_t)(const void *objmsg);
typedef int   (*g4wls_start_remocon_fn_t)(void *fixed, int *out_err);

typedef struct {
    uint32_t id;
    uint16_t len;
    uint8_t  used;
    uint8_t  pad;
    uint8_t  data[G4WLS_MAX_BK_VAL_SZ];
} g4wls_bk_slot_t;

static pthread_mutex_t       g4wls_bk_mtx         = PTHREAD_MUTEX_INITIALIZER;
static g4wls_bk_slot_t       g4wls_shadow[G4WLS_SHADOW_CAP];
static volatile int          g4wls_wifi5g_enabled = 1;
static volatile int          g4wls_ble_spoof_u0   = 1;
static volatile uint8_t      g4wls_wifi_band      = 1u;   /* 默认 2.4GHz (1=2.4GHz, 2=5GHz) */
static volatile uint8_t      g4wls_wifi_chan      = 0xffu;
static volatile uint8_t      g4wls_go_ch_2g       = 6u;   /* 2.4GHz P2P GO 信道 */
static volatile uint8_t      g4wls_go_ch_5g       = 149u; /* 5GHz P2P GO 信道 (5745MHz) */

static uintptr_t             g4wls_app_base       = 0u;
static uintptr_t             g4wls_hooked_bases[10];
static uintptr_t             g4wls_hooked_got_rd[10];
static uintptr_t             g4wls_ir_ufw_hooked_base = 0u;
static struct { uintptr_t tid; uint32_t tag; uint32_t last_qid; uint32_t last_cmd; } g4wls_async_tbl[32];

static g4wls_bk_read_fn_t       g4wls_orig_bk_read        = NULL;
static g4wls_bk_nread_fn_t      g4wls_orig_bk_nread       = NULL;
static g4wls_bk_get_ds_fn_t     g4wls_orig_bk_get_ds      = NULL;
static g4wls_osal_dyn_id_fn_t   g4wls_orig_dyn_id         = NULL;
static g4wls_osal_valloc_fn_t   g4wls_orig_valloc         = NULL;
static g4wls_osal_free_fn_t     g4wls_orig_free           = NULL;
static g4wls_osal_sync_fn_t     g4wls_orig_sync           = NULL;
static g4wls_reg_sync_cb_fn_t   g4wls_orig_reg_sync_cb    = NULL;
static g4wls_sync_cb_fn_t       g4wls_g5_0169_cb          = NULL;
static g4wls_ufw_bk_rd_fn_t     g4wls_orig_ufw_bk_rd      = NULL;
static g4wls_objmsg_u32_fn_t    g4wls_msg_cat_fn          = NULL;
static g4wls_objmsg_u32_fn_t    g4wls_msg_id_fn           = NULL;
static g4wls_start_remocon_fn_t g4wls_orig_start_remocon  = NULL;
static g4wls_start_remocon_fn_t g4wls_orig_start_rem_av   = NULL;
static g4wls_pub_key_fn_t       g4wls_orig_pubkey         = NULL;
static g4wls_async_wait_fn_t    g4wls_orig_async_wait     = NULL;
static g4wls_get_int_fn_t       g4wls_orig_band_get       = NULL;
static g4wls_set_int_fn_t       g4wls_orig_band_set       = NULL;

static volatile uint32_t g4wls_bk_hit_cnt     = 0u;
static volatile uint32_t g4wls_bk_wr_cnt      = 0u;
static volatile uint32_t g4wls_odl_virt_cnt   = 0u;
static volatile uint32_t g4wls_odl_real_cnt   = 0u;
static volatile uint32_t g4wls_ns_cnt         = 0u;
static volatile uint32_t g4wls_ble_cnt        = 0u;
static volatile uint32_t g4wls_async_virt_cnt = 0u;
static volatile uint32_t g4wls_async_tmo_cnt  = 0u;
static volatile uint32_t g4wls_ns_async_cnt   = 0u;
static volatile uint32_t g4wls_ns_err_cnt     = 0u;
static volatile uint32_t g4wls_bk_ap_log_cnt  = 0u;
static volatile uint32_t g4wls_btc_noop_cnt   = 0u;
static volatile uint32_t g4wls_menu_band_cnt  = 0u;
static volatile uint32_t g4wls_band_val_init  = 0u;
static volatile uint32_t g4wls_016a_cmd_cnt   = 0u;
static volatile uint32_t g4wls_0169_cb_cnt    = 0u;
static volatile uint32_t g4wls_1052_poll_cnt  = 0u;
static volatile int      g4wls_g4_rem_rel     = 0;
static volatile int      g4wls_hooks_inited   = 0;

static void g4wls_sync_wireless_lib_gots(void);

static inline int g4wls_buf_ok(const void *p)
{
    uintptr_t v = (uintptr_t)p;
    if (v < 0x10000u) {
        return 0;
    }
#if UINTPTR_MAX == 0xffffffffu
    if (v >= 0xc0000000u) {
        return 0;
    }
#endif
    return 1;
}

static inline void g4wls_set_wifi5g_enabled(int enabled)
{
    __atomic_store_n(&g4wls_wifi5g_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

static inline void g4wls_set_ble_spoof_u0(int enabled)
{
    __atomic_store_n(&g4wls_ble_spoof_u0, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

static inline int g4wls_get_ble_spoof_u0(void)
{
    return (__atomic_load_n(&g4wls_ble_spoof_u0, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static inline void g4wls_set_wifi_band(uint8_t band, uint8_t ch)
{
    if (band == 1u || band == 2u) {
        __atomic_store_n(&g4wls_wifi_band, band, __ATOMIC_RELEASE);
    }
    if (ch != 0u) {
        __atomic_store_n(&g4wls_wifi_chan, ch, __ATOMIC_RELEASE);
    }
}

static inline uint8_t g4wls_get_wifi_band(void)
{
    uint8_t b = __atomic_load_n(&g4wls_wifi_band, __ATOMIC_ACQUIRE);
    return (b == 1u || b == 2u) ? b : 1u;
}

static inline void g4wls_reset_state_for_test(void)
{
    __atomic_store_n(&g4wls_wifi5g_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_ble_spoof_u0, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_wifi_band, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_wifi_chan, 0xffu, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_go_ch_2g, 6u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_go_ch_5g, 149u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_016a_cmd_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_0169_cb_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_1052_poll_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_g4_rem_rel, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_async_tmo_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_ns_async_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_ns_err_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4wls_bk_ap_log_cnt, 0u, __ATOMIC_RELEASE);
    g4wls_ir_ufw_hooked_base = 0u;
    memset(g4wls_hooked_bases, 0, sizeof(g4wls_hooked_bases));
    memset(g4wls_hooked_got_rd, 0, sizeof(g4wls_hooked_got_rd));
    pthread_mutex_lock(&g4wls_bk_mtx);
    memset(g4wls_shadow, 0, sizeof(g4wls_shadow));
    pthread_mutex_unlock(&g4wls_bk_mtx);
    memset((void *)g4wls_async_tbl, 0, sizeof(g4wls_async_tbl));
}

/* ========================================================================= */
/* 1. 5GHz NVRAM 读覆写层 + BLE U0 覆写 + 4096B 隔离 KV 持久缓存               */
/* ========================================================================= */

static inline int g4wls_lookup_nvram_override_ex(uint32_t id, void *buf, uint32_t max_len, int is_wlib_read)
{
    if (!g4wls_buf_ok(buf) || max_len == 0u) {
        return 0;
    }
    uint8_t *dst = (uint8_t *)buf;

    /* BLE Creators' App 机型码伪装 (mModelCode = "U0", ScanRsp 设备名 = "ZV-1M2") */
    if (g4wls_get_ble_spoof_u0() != 0) {
        if (id == 0x013e0012u) {
            dst[0] = (uint8_t)'U';
            return 1;
        }
        if (id == 0x013e0013u) {
            dst[0] = (uint8_t)'0';
            return 1;
        }
        if (is_wlib_read != 0 && id == 0x003e0005u && max_len >= 7u) {
            int do_spoof = 1;
#ifdef G4HOST_BRIDGE_USB_H
            do_spoof = (g4usb_get_usb_spoof_zv1m2() != 0 || g4wls_get_ble_spoof_u0() != 0);
#endif
            if (do_spoof) {
                memcpy(dst, "ZV-1M2", 7u);
                return 7;
            }
        }
    }

    if (__atomic_load_n(&g4wls_wifi5g_enabled, __ATOMIC_ACQUIRE) != 0) {
        /* 门禁 1&2: 双频UI(0x02cf0005)、AP/WPS(0x02cf1844)、2.4G ch1..13(0x00a50001) 与 5G 信道(0x013e003a..4b) */
        if (id == 0x02cf0005u || id == 0x02cf1844u || id == 0x00a50001u ||
            (id >= 0x013e003au && id <= 0x013e004bu)) {
            dst[0] = 1u;
            return 1;
        }
        /* 门禁 2b: CLM/NVRAM 索引 0x00a5000b/0c -> 5 (regrev=79, 2.4G + 5G 全开) */
        if (id == 0x00a5000bu || id == 0x00a5000cu) {
            dst[0] = 5u;
            return 1;
        }
        /* 门禁 3a: SoftAP/频段 (0x013e0061: byte[0]=band, byte[1]=chan) */
        if (id == 0x013e0061u && max_len >= 2u) {
            dst[0] = g4wls_get_wifi_band();
            dst[1] = __atomic_load_n(&g4wls_wifi_chan, __ATOMIC_ACQUIRE);
            return 2;
        }
        /* 门禁 3b: P2P GO 备份信道 (0x013e0022: byte[1] 为当前频段合法信道) */
        if (id == 0x013e0022u && max_len >= 2u) {
            uint8_t b = g4wls_get_wifi_band();
            dst[0] = b;
            dst[1] = (b == 2u) ? __atomic_load_n(&g4wls_go_ch_5g, __ATOMIC_ACQUIRE)
                               : __atomic_load_n(&g4wls_go_ch_2g, __ATOMIC_ACQUIRE);
            return 2;
        }
        /* 门禁 4: Gen5 UI setting_wi_fi_frequency_band_t (0=2.4GHz, 1=5GHz) */
        if (id == 0x020005d3u) {
            memset(dst, 0, (max_len < 4u) ? max_len : 4u);
            dst[0] = (g4wls_get_wifi_band() == 2u) ? 1u : 0u;
            return (max_len >= 4u) ? 4 : 1;
        }
    }

#ifdef G4HOST_BRIDGE_BACKUP_H
    /* 避免对常规五代 0x02cf/0x02f9 键重复加锁查询 */
    if (is_wlib_read != 0 || ((id >> 16) != 0x02cfu && (id >> 16) != 0x02f9u)) {
        int kv_n = g4backup_wls_kv_get(id, dst, max_len);
        if (kv_n > 0) {
            return kv_n;
        }
    }
#endif

    int matched = 0;
    pthread_mutex_lock(&g4wls_bk_mtx);
    for (unsigned i = 0u; i < G4WLS_SHADOW_CAP; ++i) {
        if (g4wls_shadow[i].used && g4wls_shadow[i].id == id) {
            uint32_t n = g4wls_shadow[i].len;
            if (n > max_len) n = max_len;
            memcpy(dst, g4wls_shadow[i].data, n);
            matched = (int)n;
            break;
        }
    }
    pthread_mutex_unlock(&g4wls_bk_mtx);
    return matched;
}

static inline int g4wls_lookup_nvram_override(uint32_t id, void *buf, uint32_t max_len)
{
    return g4wls_lookup_nvram_override_ex(id, buf, max_len, 0);
}

static inline int g4wls_record_band_or_shadow_write(
    uint32_t id, const void *ptr, uint32_t len_hint, int record_non_band_shadow)
{
    if (!g4wls_buf_ok(ptr)) {
        return 0;
    }
    const uint8_t *src = (const uint8_t *)ptr;

    if (__atomic_load_n(&g4wls_wifi5g_enabled, __ATOMIC_ACQUIRE) != 0) {
        if (id == 0x013e0061u || id == 0x013e0022u) {
            uint8_t b = src[0], c = src[1];
            if (id == 0x013e0061u && (b == 1u || b == 2u)) {
                g4wls_set_wifi_band(b, c ? c : 0xffu);
            }
            if (id == 0x013e0022u) {
                if (b == 1u || b == 2u) {
                    g4wls_set_wifi_band(b, 0xffu);
                }
                if (c >= 1u && c <= 14u) {
                    __atomic_store_n(&g4wls_go_ch_2g, c, __ATOMIC_RELEASE);
                } else if (c >= 36u && c != 0xffu) {
                    __atomic_store_n(&g4wls_go_ch_5g, c, __ATOMIC_RELEASE);
                }
            }
            uint32_t seq = __sync_add_and_fetch(&g4wls_bk_wr_cnt, 1u);
            if (seq <= 24u) {
                logf_("G4WLS_BAND_WR #%u: id=0x%08x -> band=%u ch=0x%02x",
                      seq, id, (unsigned)b, (unsigned)c);
            }
            return 1;
        }
        if (id == 0x020005d3u) {
            g4wls_set_wifi_band((src[0] == 1u) ? 2u : 1u, 0xffu);
            return 1;
        }
    }

    if (!record_non_band_shadow) {
        return 0;
    }

    uint32_t ds = len_hint;
    if (ds == 0u && g4wls_orig_bk_get_ds != NULL) {
        int q = g4wls_orig_bk_get_ds(id);
        if (q > 0) ds = (uint32_t)q;
    }
    if (ds == 0u) ds = 4u;
    if (ds > G4WLS_MAX_BK_VAL_SZ) ds = G4WLS_MAX_BK_VAL_SZ;

#ifdef G4HOST_BRIDGE_BACKUP_H
    if (g4backup_wls_kv_put(id, src, (uint16_t)ds) == 0) {
        return 1;
    }
#endif

    pthread_mutex_lock(&g4wls_bk_mtx);
    int free_idx = -1;
    for (unsigned i = 0u; i < G4WLS_SHADOW_CAP; ++i) {
        if (g4wls_shadow[i].used && g4wls_shadow[i].id == id) {
            g4wls_shadow[i].len = (uint16_t)ds;
            memcpy(g4wls_shadow[i].data, src, ds);
            free_idx = -2;
            break;
        }
        if (!g4wls_shadow[i].used && free_idx == -1) {
            free_idx = (int)i;
        }
    }
    if (free_idx >= 0) {
        g4wls_shadow[free_idx].used = 1u;
        g4wls_shadow[free_idx].id   = id;
        g4wls_shadow[free_idx].len  = (uint16_t)ds;
        memcpy(g4wls_shadow[free_idx].data, src, ds);
    }
    pthread_mutex_unlock(&g4wls_bk_mtx);
    return 1;
}

static int g4wls_backup_read_overlay_cb(uint32_t id, void *buf, uint32_t size, int *out_rc)
{
    uint32_t max_len = (size > 0u) ? size : G4WLS_MAX_BK_VAL_SZ;
    int ov = g4wls_lookup_nvram_override_ex(id, buf, max_len, 0);
    if (ov > 0) {
        if (out_rc != NULL) {
            *out_rc = ov;
        }
        uint32_t seq = __sync_add_and_fetch(&g4wls_bk_hit_cnt, 1u);
        if (seq <= 28u) {
            const uint8_t *p = (const uint8_t *)buf;
            logf_("G4WLS_BK_READ_OV #%u: id=0x%08x sz=%u -> rc=%d b0=0x%02x b1=0x%02x",
                  seq, id, size, ov, p[0], (ov >= 2) ? p[1] : 0u);
        }
        return 1;
    }
    return 0;
}

static int g4wls_backup_write_overlay_cb(uint32_t id, const void *data, uint32_t size, int *out_rc)
{
    if (g4wls_record_band_or_shadow_write(id, data, size, 0) != 0) {
        if (out_rc != NULL) {
            *out_rc = 0;
        }
        return 1;
    }
    return 0;
}

static int g4wls_hook_wlib_backup_read(uint32_t id, void *buf)
{
    uint32_t max_len = G4WLS_MAX_BK_VAL_SZ;
    int q = 0;
    if (g4wls_orig_bk_get_ds != NULL) {
        q = g4wls_orig_bk_get_ds(id);
        if (q > 0 && (uint32_t)q <= G4WLS_MAX_BK_VAL_SZ) {
            max_len = (uint32_t)q;
        }
    }
    int is_ap_key = (id == 0x013e0002u || id == 0x013e0003u || id == 0x013e005cu || id == 0x013e005du);
    int ov = g4wls_lookup_nvram_override_ex(id, buf, max_len, 1);
    if (ov > 0) {
        if (q > 0 && (uint32_t)ov < (uint32_t)q && id != 0x003e0005u) {
            logf_("G4WLS_WLIB_BK_RD_SHORT: id=0x%08x ov=%d < ds=%d (fallback orig)", id, ov, q);
        } else {
            if (is_ap_key) {
                uint32_t n = __sync_add_and_fetch(&g4wls_bk_ap_log_cnt, 1u);
                if (n <= 24u) {
                    logf_("G4WLS_BK_AP_RD #%u: id=0x%08x ov=%d ds=%d (kv)", n, id, ov, q);
                }
            }
            return ov;
        }
    }
    int rc = g4wls_orig_bk_read ? g4wls_orig_bk_read(id, buf) : -1;
    if (is_ap_key) {
        uint32_t n = __sync_add_and_fetch(&g4wls_bk_ap_log_cnt, 1u);
        if (n <= 24u) {
            logf_("G4WLS_BK_AP_RD #%u: id=0x%08x orig_rc=%d ds=%d", n, id, rc, q);
        }
    }
    return rc;
}

static int g4wls_hook_wlib_backup_nread(uint32_t id, void *buf, uint32_t size)
{
    int ov = g4wls_lookup_nvram_override_ex(id, buf, size, 1);
    if (ov > 0) {
        return ov;
    }
    return g4wls_orig_bk_nread ? g4wls_orig_bk_nread(id, buf, size) : -1;
}

static int g4wls_hook_wlib_backup_write(uintptr_t subsys, uint32_t id, const void *ptr)
{
    int ds = g4wls_orig_bk_get_ds ? g4wls_orig_bk_get_ds(id) : 0;
    uint32_t len_hint = (ds > 0) ? (uint32_t)ds : 0u;
    (void)g4wls_record_band_or_shadow_write(id, ptr, len_hint, 1);
    int rc = (ds > 0) ? ds : 1;
    uint32_t seq = __sync_add_and_fetch(&g4wls_bk_wr_cnt, 1u);
    if (seq <= 24u) {
        logf_("G4WLS_WLIB_BK_WR #%u: sub=0x%lx id=0x%08x ds=%d -> rc=%d (KV)",
              seq, (unsigned long)subsys, id, ds, rc);
    }
    return rc;
}

static int g4wls_hook_ufw_bk_read(uint32_t id, void *buf, int sz)
{
    if (sz > 0) {
        int ov = g4wls_lookup_nvram_override_ex(id, buf, (uint32_t)sz, 1);
        if (ov > 0) {
            return ov;
        }
    }
    return g4wls_orig_ufw_bk_rd ? g4wls_orig_ufw_bk_rd(id, buf, sz)
                                : g4wls_hook_wlib_backup_nread(id, buf, (sz > 0) ? (uint32_t)sz : 0u);
}

static int g4wls_hook_ufw_bk_write(uint32_t subsys, uint32_t id, const void *ptr, int sz)
{
    (void)subsys;
    (void)g4wls_record_band_or_shadow_write(id, ptr, (sz > 0) ? (uint32_t)sz : 0u, 1);
    return (sz > 0) ? sz : 1;
}

static int g4wls_hook_wlib_sync_noop(uintptr_t a0, uintptr_t a1)
{
    (void)a0;
    (void)a1;
    return 0;
}

static void g4wls_sync_wireless_lib_gots(void)
{
    /* 严格保留 PTP/MTP 伪装模块独立 GOT 钩子，此处仅接管无线网络与蓝牙共享库 */
    static const struct {
        const char *so_name;
        uintptr_t   got_read;
        uintptr_t   got_write;
        uintptr_t   got_nread;
        uintptr_t   got_sync;
    } k_libs[10] = {
        { "libNetService.so",              0x000a865cu, 0x000a93ecu, 0x000a96d0u, 0u          },
        { "libWlanResource.so",            0x00008208u, 0x000082ccu, 0u,          0u          },
        { "libInfraBluetoothLowEnergy.so", 0x00042278u, 0x00042518u, 0u,          0u          },
        { "libInfraBluetooth.so",          0x0001d754u, 0x0001d890u, 0u,          0x0001d7a0u },
        { "libInfraBluetoothCore.so",      0x000305fcu, 0x00030910u, 0u,          0u          },
        { "libInfraDlnaControl.so",        0x0005b364u, 0x0005b974u, 0u,          0u          },
        { "libNetCommon.so",               0x00023638u, 0u,          0u,          0u          },
        { "libInfraRemote.so",             0x0084afccu, 0u,          0u,          0u          },
        { "libInfraNetDeviceInfo.so",      0x000098f0u, 0x0000991cu, 0u,          0u          },
        { "libInfraNetworkServiceInfo.so", 0x0000fbf0u, 0x0000fd08u, 0u,          0u          },
    };
    for (unsigned i = 0u; i < 10u; ++i) {
        uintptr_t base = g4hook_find_module_base_live(k_libs[i].so_name);
        if (base == 0u) {
            g4wls_hooked_bases[i] = 0u;
            g4wls_hooked_got_rd[i] = 0u;
            if (i == 7u) g4wls_ir_ufw_hooked_base = 0u;
            continue;
        }
        uintptr_t rd_off = (k_libs[i].got_read != 0u)
            ? g4hook_resolve_got_or_fallback(base, "Backup_read", k_libs[i].got_read, 0) : 0u;
        uintptr_t wr_off = (k_libs[i].got_write != 0u)
            ? g4hook_resolve_got_or_fallback(base, "Backup_write", k_libs[i].got_write, 0) : 0u;
        uintptr_t nr_off = (k_libs[i].got_nread != 0u)
            ? g4hook_resolve_got_or_fallback(base, "Backup_nread", k_libs[i].got_nread, 0) : 0u;
        uintptr_t sy_off = (k_libs[i].got_sync != 0u)
            ? g4hook_resolve_got_or_fallback(base, "Backup_sync", k_libs[i].got_sync, 0) : 0u;
        if (g4wls_hooked_bases[i] == base && rd_off != 0u && g4wls_hooked_got_rd[i] == rd_off &&
            *(const volatile uintptr_t *)(base + rd_off) == (uintptr_t)g4wls_hook_wlib_backup_read) {
            continue;
        }
        g4wls_hooked_bases[i] = base;
        g4wls_hooked_got_rd[i] = rd_off;
        if (rd_off != 0u) {
            hook_got_slot(base, rd_off, (void *)g4wls_hook_wlib_backup_read, k_libs[i].so_name);
        }
        if (wr_off != 0u) {
            hook_got_slot(base, wr_off, (void *)g4wls_hook_wlib_backup_write, k_libs[i].so_name);
        }
        if (nr_off != 0u) {
            hook_got_slot(base, nr_off, (void *)g4wls_hook_wlib_backup_nread, k_libs[i].so_name);
        }
        if (sy_off != 0u) {
            hook_got_slot(base, sy_off, (void *)g4wls_hook_wlib_sync_noop, k_libs[i].so_name);
        }
        if (i == 7u && g4wls_ir_ufw_hooked_base != base) {
            g4wls_ir_ufw_hooked_base = base;
            if (g4wls_orig_ufw_bk_rd == NULL) {
                void *h_ufw = dlopen("libUFW.so", RTLD_NOLOAD | RTLD_LAZY);
                if (h_ufw == NULL) h_ufw = dlopen("libInfraRemote.so", RTLD_NOLOAD | RTLD_LAZY);
                if (h_ufw != NULL) {
                    g4wls_orig_ufw_bk_rd = (g4wls_ufw_bk_rd_fn_t)dlsym(h_ufw, "_ZN3UFW6Backup4ReadEmPvi");
                    dlclose(h_ufw);
                }
            }
            uintptr_t ufw_rd_off = g4hook_resolve_got_or_fallback(
                base, "_ZN3UFW6Backup4ReadEmPvi", G4WLS_REMOTE_GOT_UFW_RD, 0);
            uintptr_t ufw_wr_off = g4hook_resolve_got_or_fallback(
                base, "_ZN3UFW6Backup5WriteEtmPKvi", G4WLS_REMOTE_GOT_UFW_WR, 0);
            hook_got_slot(base, ufw_rd_off, (void *)g4wls_hook_ufw_bk_read,  "libInfraRemote GOT[UFW::Backup::Read]");
            hook_got_slot(base, ufw_wr_off, (void *)g4wls_hook_ufw_bk_write, "libInfraRemote GOT[UFW::Backup::Write]");
        }
        logf_("G4WLS_WLIB_HOOKED: %s base=0x%lx rd=0x%lx wr=0x%lx nr=0x%lx",
              k_libs[i].so_name, (unsigned long)base, (unsigned long)rd_off,
              (unsigned long)wr_off, (unsigned long)nr_off);
    }
}

static void g4wls_on_ondemand_dlopen(const char *filename)
{
    if (filename == NULL) {
        return;
    }
    if (strstr(filename, "Net") != NULL ||
        strstr(filename, "Wlan") != NULL ||
        strstr(filename, "Bluetooth") != NULL ||
        strstr(filename, "Dlna") != NULL ||
        strstr(filename, "Remote") != NULL) {
        g4wls_sync_wireless_lib_gots();
    }
}

/* ========================================================================= */
/* 2. 缺失五代 ODL 虚拟化 + NetService 0x013e8402 + BLE 0x01a00581          */
/* ========================================================================= */

static inline void g4wls_set_virt_async(uint32_t tag)
{
    uintptr_t me = (uintptr_t)pthread_self();
    int free_i = 0;
    for (int i = 0; i < 32; ++i) {
        uintptr_t cur = __atomic_load_n(&g4wls_async_tbl[i].tid, __ATOMIC_RELAXED);
        if (cur == me) {
            __atomic_store_n(&g4wls_async_tbl[i].tag, tag, __ATOMIC_RELEASE);
            return;
        }
        if (cur == 0u) {
            free_i = i;
        }
    }
    if (tag != 0u) {
        __atomic_store_n(&g4wls_async_tbl[free_i].tid, me, __ATOMIC_RELAXED);
        __atomic_store_n(&g4wls_async_tbl[free_i].tag, tag, __ATOMIC_RELEASE);
    }
}

static inline uint32_t g4wls_take_virt_async(void)
{
    uintptr_t me = (uintptr_t)pthread_self();
    for (int i = 0; i < 32; ++i) {
        if (__atomic_load_n(&g4wls_async_tbl[i].tid, __ATOMIC_RELAXED) == me) {
            return __atomic_exchange_n(&g4wls_async_tbl[i].tag, 0u, __ATOMIC_ACQ_REL);
        }
    }
    return 0u;
}

static inline void g4wls_record_thread_ipc(uint32_t qid, const void *msg)
{
    uintptr_t me = (uintptr_t)pthread_self();
    uint32_t cmd = g4wls_buf_ok(msg) ? ((const uint32_t *)msg)[0] : 0u;
    int free_i = -1;
    for (int i = 0; i < 32; ++i) {
        uintptr_t cur = __atomic_load_n(&g4wls_async_tbl[i].tid, __ATOMIC_RELAXED);
        if (cur == me) {
            __atomic_store_n(&g4wls_async_tbl[i].last_qid, qid, __ATOMIC_RELAXED);
            __atomic_store_n(&g4wls_async_tbl[i].last_cmd, cmd, __ATOMIC_RELEASE);
            return;
        }
        if (cur == 0u && free_i < 0) {
            free_i = i;
        }
    }
    if (free_i < 0) {
        free_i = 0;
    }
    __atomic_store_n(&g4wls_async_tbl[free_i].tid, me, __ATOMIC_RELAXED);
    __atomic_store_n(&g4wls_async_tbl[free_i].tag, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g4wls_async_tbl[free_i].last_qid, qid, __ATOMIC_RELAXED);
    __atomic_store_n(&g4wls_async_tbl[free_i].last_cmd, cmd, __ATOMIC_RELEASE);
}

static inline int32_t g4wls_adjust_async_rcv_tmo(uintptr_t lr, uint32_t qid, int32_t tmo)
{
    (void)qid;
    if (tmo < 0 && g4wls_app_base != 0u &&
        lr >= (g4wls_app_base + G4WLS_ASYNC_WAIT_RCV_LO) &&
        lr <= (g4wls_app_base + G4WLS_ASYNC_WAIT_RCV_HI)) {
        return (int32_t)G4WLS_ASYNC_WAIT_TMO_MS;
    }
    return tmo;
}

static inline void g4wls_on_async_rcv_tmo(uintptr_t lr, uint32_t qid, int32_t eff_tmo, int rc)
{
    if (g4wls_app_base == 0u ||
        lr < (g4wls_app_base + G4WLS_ASYNC_WAIT_RCV_LO) ||
        lr > (g4wls_app_base + G4WLS_ASYNC_WAIT_RCV_HI)) {
        return;
    }
    uintptr_t me = (uintptr_t)pthread_self();
    uint32_t last_qid = 0u, last_cmd = 0u;
    for (int i = 0; i < 32; ++i) {
        if (__atomic_load_n(&g4wls_async_tbl[i].tid, __ATOMIC_RELAXED) == me) {
            last_qid = __atomic_load_n(&g4wls_async_tbl[i].last_qid, __ATOMIC_RELAXED);
            last_cmd = __atomic_load_n(&g4wls_async_tbl[i].last_cmd, __ATOMIC_ACQUIRE);
            break;
        }
    }
    uint32_t n = __sync_add_and_fetch(&g4wls_async_tmo_cnt, 1u);
    if (n <= 32u) {
        uintptr_t rel_lr = (g4wls_app_base != 0u && lr >= g4wls_app_base) ? (lr - g4wls_app_base) : lr;
        logf_("G4WLS_ASYNC_WAIT_TMO #%u: wid=0x%08x tmo=%d rc=%d lr=+0x%lx last_qid=0x%08x last_cmd=0x%x",
              n, qid, (int)eff_tmo, rc, (unsigned long)rel_lr, last_qid, last_cmd);
    }
}

static inline int g4wls_is_missing_odl_prg(uint32_t prg_id)
{
    switch (prg_id & 0xffffu) {
    case 0x0171u: case 0x0172u: case 0x0176u:
    case 0x019fu: case 0x01acu: case 0x01afu: case 0x01b0u:
    case 0x02d8u: case 0x02d9u: case 0x02f5u: case 0x0300u:
        return 1;
    default:
        return 0;
    }
}

static int g4wls_hook_osal_dynamic_id(uint32_t cmd, uint32_t prg_id, uintptr_t arg2)
{
    if ((cmd & 0x40u) != 0u && (arg2 & 0xffff0000u) == 0x7f600000u) {
        return 0;
    }
    int rc = g4wls_orig_dyn_id ? g4wls_orig_dyn_id(cmd, prg_id, arg2) : -1;
    if (rc != 0 && (cmd & 0x20u) != 0u &&
        ((prg_id & 0xffffu) == 0x0169u || g4wls_is_missing_odl_prg(prg_id)) &&
        g4wls_buf_ok((const void *)arg2)) {
        *(uint32_t *)arg2 = 0x7f600000u | (prg_id & 0xffffu);
        return 0;
    }
    return rc;
}

static int g4wls_hook_osal_valloc(uint32_t qid, void **out_msg, uint32_t size, uint32_t flag)
{
    if (g4wls_is_missing_odl_prg(qid >> 16) && g4wls_buf_ok(out_msg)) {
        uint32_t alloc_sz = (size > 0u && size < 65536u) ? size : 64u;
        uint32_t *raw = (uint32_t *)calloc(1u, (size_t)alloc_sz + 64u);
        if (raw == NULL) {
            return -1;
        }
        raw[0] = G4WLS_FAKE_MSG_MAGIC;
        raw[1] = alloc_sz;
        *out_msg = (void *)((uint8_t *)raw + 32u);
        return 0;
    }
    return g4wls_orig_valloc ? g4wls_orig_valloc(qid, out_msg, size, flag) : -1;
}

static inline int g4wls_try_free_fake_msg(void *msg)
{
    if (!g4wls_buf_ok(msg)) {
        return 0;
    }
    uint32_t *raw = (uint32_t *)((uint8_t *)msg - 32u);
    if (raw[0] != G4WLS_FAKE_MSG_MAGIC) {
        return 0;
    }
    raw[0] = 0u;
    free(raw);
    return 1;
}

static int g4wls_hook_osal_free(uint32_t qid, void *msg)
{
    if (g4wls_try_free_fake_msg(msg)) {
        return 0;
    }
    if (g4wls_is_missing_odl_prg(qid >> 16)) {
        return 0;
    }
    return g4wls_orig_free ? g4wls_orig_free(qid, msg) : 0;
}

/* 供 appFwBoot_g4host.c 共享 osal_snd_msg GOT 入口前置调用: 返回 1 表示已虚拟化消费 */
static inline int g4wls_try_handle_osal_snd_msg(uint32_t qid, void *msg)
{
    if (g4wls_is_missing_odl_prg(qid >> 16)) {
        (void)g4wls_try_free_fake_msg(msg);
        g4wls_set_virt_async((qid >> 16) ? (qid >> 16) : 1u);
        return 1;
    }
    g4wls_set_virt_async(0u);
    g4wls_record_thread_ipc(qid, msg);
    if (qid == 0x013e8401u) {
        uint32_t n = __sync_add_and_fetch(&g4wls_ns_async_cnt, 1u);
        if (n <= 32u) {
            uint32_t cmd = g4wls_buf_ok(msg) ? ((const uint32_t *)msg)[0] : 0u;
            logf_("G4WLS_NS_ASYNC_TX #%u: cmd=0x%x", n, cmd);
        }
    }
    return 0;
}

static inline int g4wls_resolve_p2p_if_ip(char out_if[16], char out_ip[16])
{
    if (out_if) memset(out_if, 0, 16u);
    if (out_ip) memset(out_ip, 0, 16u);
    if (!out_if || !out_ip) {
        return 0;
    }
    char ns_if[20];
    memset(ns_if, 0, sizeof(ns_if));
    g4wls_ns_if_fn_t ns_fn = NULL;
    void *h_ns = dlopen("libNetService.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_ns != NULL) {
        ns_fn = (g4wls_ns_if_fn_t)dlsym(h_ns, "NsMiscGetInterfaceName");
        dlclose(h_ns);
    }
#if !defined(_WIN32)
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        struct ifreq devs[12];
        struct ifconf ifc;
        memset(devs, 0, sizeof(devs));
        ifc.ifc_len = (int)sizeof(devs);
        ifc.ifc_req = devs;
        if (ioctl(fd, SIOCGIFCONF, &ifc) == 0) {
            int cnt = ifc.ifc_len / (int)sizeof(struct ifreq);
            int pick = -1;
            for (int i = 0; i < cnt; ++i) {
                const uint8_t *ip = (const uint8_t *)&devs[i].ifr_addr.sa_data[2];
                if ((ip[0] | ip[1] | ip[2] | ip[3]) == 0u || ip[0] == 127u) {
                    continue;
                }
                if (strncmp(devs[i].ifr_name, "p2p", 3u) == 0) {
                    pick = i;
                    break;
                }
                if (pick < 0) {
                    pick = i;
                }
            }
            if (pick >= 0) {
                const uint8_t *ip = (const uint8_t *)&devs[pick].ifr_addr.sa_data[2];
                snprintf(out_if, 16u, "%s", devs[pick].ifr_name);
                snprintf(out_ip, 16u, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
                close(fd);
                return 1;
            }
        }
        if (ns_fn != NULL && ns_fn(ns_if) == 0 && ns_if[0] != '\0' && strcmp(ns_if, "lo") != 0) {
            struct ifreq ifr;
            memset(&ifr, 0, sizeof(ifr));
            snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ns_if);
            if (ioctl(fd, SIOCGIFADDR, &ifr) == 0) {
                const uint8_t *ip = (const uint8_t *)&ifr.ifr_addr.sa_data[2];
                if ((ip[0] | ip[1] | ip[2] | ip[3]) != 0u && ip[0] != 127u) {
                    snprintf(out_if, 16u, "%s", ns_if);
                    snprintf(out_ip, 16u, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
                    close(fd);
                    return 1;
                }
            }
        }
        close(fd);
    }
#else
    (void)ns_fn;
#endif
    if (ns_if[0] != '\0' && strcmp(ns_if, "lo") != 0) {
        snprintf(out_if, 16u, "%s", ns_if);
    } else {
        memcpy(out_if, "wlan0", 6u);
    }
    return 0;
}

static inline int g4wls_should_bypass_ble_01a00581(uint32_t ct_id, uint32_t info_type)
{
    if ((ct_id == 3u && info_type > 7u) ||
        ct_id == 9u ||
        ct_id == 0x00020000u ||
        ct_id == 0x1000000cu) {
        return 1;
    }
    return 0;
}

static inline int g4wls_handle_netservice_013e8402(
    uint32_t *u32, uint8_t *b, g4wls_osal_sync_fn_t orig_sync)
{
    uint32_t cmd = u32[0];
    if (cmd == 0x06u || cmd == 0x1eu || cmd == 0x26u) {
        char mcol[18];
        memset(mcol, 0, sizeof(mcol));
        memset(b + 8, 0, 20u);
        g4net_resolve_active_wifi_mac(NULL, mcol);
        if (mcol[0] != '\0') {
            memcpy(b + 8, mcol, 18u);
        }
        u32[1] = 0u;
        uint32_t n = __sync_add_and_fetch(&g4wls_ns_cnt, 1u);
        if (n <= 32u) {
            logf_("G4WLS_NS_MAC #%u: cmd=0x%x -> '%s'", n, cmd, (const char *)(b + 8));
        }
        return 0;
    }
    if (cmd == 0x25u) {
        u32[1] = 0u;
        uint32_t n = __sync_add_and_fetch(&g4wls_ns_cnt, 1u);
        if (n <= 32u) {
            logf_("G4WLS_NS_BYPASS #%u: cmd=0x25 (set_ap_dns_type) dns=%u -> 0", n, (unsigned)b[8]);
        }
        return 0;
    }
    if (cmd >= 0x23u) {
        u32[1] = 0u;
    }
    if (cmd == 0x1fu) {
        u32[0] = 0x1bu;
    }
    if (cmd == 0x21u) {
        uint32_t g5_band = u32[3];
        uint8_t  ch      = b[8] ? b[8] : 0xffu;
        if (g5_band == 1u || g5_band == 2u) {
            b[8] = ch;
            b[9] = (uint8_t)g5_band;
            g4wls_set_wifi_band((uint8_t)g5_band, ch);
        }
    }
    int rc = orig_sync ? orig_sync(0x013e8402u, (void *)u32) : -1;
    if (cmd == 0x1bu || cmd == 0x1fu) {
        u32[0] = cmd;
        if (rc != 0 || u32[1] != 0u || b[8] == '\0' || strcmp((const char *)(b + 8), "lo") == 0) {
            char ifb[16], ipb[16];
            (void)g4wls_resolve_p2p_if_ip(ifb, ipb);
            memset(b + 8, 0, 16u);
            snprintf((char *)(b + 8), 16u, "%s", ifb[0] ? ifb : "wlan0");
            u32[1] = 0u;
            rc = 0;
        }
    }
    if (cmd == 0x22u && rc == 0) {
        uint8_t g4_band = b[9];
        if (g4_band != 1u && g4_band != 2u) {
            g4_band = g4wls_get_wifi_band();
        }
        u32[3] = (uint32_t)g4_band;
    }
    if (cmd == 0x24u && rc == 0 && u32[1] != 0u) {
        u32[1] = 0u;
        b[8] = 0u;
    }
    if (cmd == 0x21u || cmd == 0x22u || cmd == 0x1bu || cmd == 0x1fu) {
        uint32_t n = __sync_add_and_fetch(&g4wls_ns_cnt, 1u);
        if (n <= 32u) {
            logf_("G4WLS_NS_SYNC #%u: cmd=0x%x str='%.15s' b9=%u u32_3=%u rc=%d err=0x%x",
                  n, cmd, (cmd == 0x1bu || cmd == 0x1fu) ? (const char *)(b + 8) : "",
                  (unsigned)b[9], u32[3], rc, u32[1]);
        }
    } else if (rc != 0 || u32[1] != 0u) {
        uint32_t ne = __sync_add_and_fetch(&g4wls_ns_err_cnt, 1u);
        if (ne <= 32u) {
            logf_("G4WLS_NS_SYNC_ERR #%u: cmd=0x%x rc=%d err=0x%x", ne, cmd, rc, u32[1]);
        }
    }
    return rc;
}

static inline int g4wls_process_ble_01a00581(uint32_t *u32, g4wls_osal_sync_fn_t orig_sync)
{
    uint32_t ct_id     = u32[0];
    uint32_t info_type = u32[3];
    if (g4wls_should_bypass_ble_01a00581(ct_id, info_type) != 0) {
        u32[1] = 0u;
        if (ct_id == 0x1000000cu) {
            g4wls_set_virt_async(0x01a0u);
        }
        uint32_t n = __sync_add_and_fetch(&g4wls_ble_cnt, 1u);
        if (n <= 40u) {
            logf_("G4WLS_BLE_BYPASS #%u: ct=0x%x info=%u -> 0", n, ct_id, info_type);
        }
        return 0;
    }
    int rc = orig_sync ? orig_sync(0x01a00581u, (void *)u32) : -1;
    uint32_t raw_err = u32[1];
    if (rc == 0 && raw_err != 0u && ct_id < 0x10000000u) {
        /* 容忍五代新增 GATT 子属性在四代返回不支持错误，防止中断 SeStartAdv */
        u32[1] = 0u;
    }
    uint32_t n = __sync_add_and_fetch(&g4wls_ble_cnt, 1u);
    if (n <= 48u || rc != 0 || raw_err != 0u) {
        logf_("G4WLS_BLE_REAL #%u: ct=0x%x info=%u -> rc=%d raw_err=0x%x",
              n, ct_id, info_type, rc, raw_err);
    }
    return rc;
}

static inline void g4wls_decode_objmsg(const void *msg, uint32_t *out_cat, uint32_t *out_mid)
{
    *out_cat = 0u;
    *out_mid = 0u;
    if (!g4wls_buf_ok(msg)) {
        return;
    }
    const void *obj = *(const void *const *)msg;
    if (!g4wls_buf_ok(obj)) {
        return;
    }
    if (g4wls_msg_cat_fn != NULL) *out_cat = g4wls_msg_cat_fn(obj);
    if (g4wls_msg_id_fn != NULL)  *out_mid = g4wls_msg_id_fn(obj);
}

static inline void g4wls_release_g4_objremote(void)
{
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (!__sync_bool_compare_and_swap(&g4wls_g4_rem_rel, 0, 1)) {
        return;
    }
    uintptr_t g4_obj_base = g4hook_find_module_base_live("libObj.so");
    g4wls_mwf_get_inst_fn_t get_inst = NULL;
    g4wls_unreg_cb_fn_t unreg_fn = NULL;
    void *h_mwf = dlopen("libMWF.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_mwf != NULL) {
        get_inst = (g4wls_mwf_get_inst_fn_t)dlsym(h_mwf, "_ZN3MWF5ObjIf11GetInstanceEPKciPPv");
        dlclose(h_mwf);
    }
    void *h_uipc = dlopen("libosal_uipc.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_uipc != NULL) {
        unreg_fn = (g4wls_unreg_cb_fn_t)dlsym(h_uipc, "osal_unreg_msg_queue_cb");
        dlclose(h_uipc);
    }
    void *pObj = NULL;
    int gi_rc = get_inst ? get_inst("ObjRemote", 0, &pObj) : -1;
    if (gi_rc != 0 || !g4wls_buf_ok(pObj)) {
        logf_("G4WLS_G4_OBJREM_REL: GetInstance rc=%d obj=%p (skip)", gi_rc, pObj);
        return;
    }
    uintptr_t pProxy = *(const volatile uintptr_t *)((uintptr_t)pObj + 0xa4u);
    if (!g4wls_buf_ok((const void *)pProxy)) {
        logf_("G4WLS_G4_OBJREM_REL: obj=%p bad_proxy=0x%lx (skip)", pObj, (unsigned long)pProxy);
        return;
    }
    uint32_t q_rcv  = *(const volatile uint32_t *)(pProxy + 0x08u);
    uint32_t q_snd  = *(const volatile uint32_t *)(pProxy + 0x0cu);
    uint32_t dyn_id = *(const volatile uint32_t *)(pProxy + 0x18u);
    void    *cb_hdl = *(void *const volatile *)(pProxy + 0x1cu);
    if (q_rcv != 0x01690472u || q_snd != 0x016a8471u) {
        logf_("G4WLS_G4_OBJREM_REL: WARN q_rcv=0x%08x q_snd=0x%08x mismatch", q_rcv, q_snd);
        return;
    }
    int rc = 0, mode = 0;
    static const uint8_t exp_unreg8[8] = { 0xb0u, 0xb5u, 0x86u, 0xb0u, 0x04u, 0x46u, 0x02u, 0xafu };
    if (cb_hdl != NULL || dyn_id != 0u) {
        uintptr_t unreg_va = g4_obj_base ? (g4_obj_base + G4WLS_G4_OBJREM_UNREG_OFF) : 0u;
        if (unreg_va != 0u && memcmp((const void *)unreg_va, exp_unreg8, 8u) == 0) {
            mode = 1;
            rc = ((int (*)(void *))(unreg_va | 1u))((void *)pProxy);
            *(void *volatile *)(pProxy + 0x1cu) = NULL;
        } else if (cb_hdl != NULL && unreg_fn != NULL) {
            mode = 2;
            rc = unreg_fn(0x01690472u, cb_hdl);
            *(void *volatile *)(pProxy + 0x1cu) = NULL;
        }
    }
    logf_("G4WLS_G4_OBJREM_REL: obj=%p proxy=0x%lx mode=%d dyn=0x%x hdl=%p -> rc=%d",
          pObj, (unsigned long)pProxy, mode, dyn_id, cb_hdl, rc);
#endif
}

static int g4wls_wrap_0169_cb(void *msg, void *arg, uintptr_t a2, uintptr_t a3)
{
    uint32_t cat = 0u, mid = 0u;
    g4wls_decode_objmsg(msg, &cat, &mid);
    int rc = g4wls_g5_0169_cb ? g4wls_g5_0169_cb(msg, arg, a2, a3) : 0;
    uint32_t n = __sync_add_and_fetch(&g4wls_0169_cb_cnt, 1u);
    if (n <= 48u || rc != 0) {
        logf_("G4WLS_0169_CB #%u: cat=0x%x msg=0x%x -> rc=%d", n, cat, mid, rc);
    }
    return rc;
}

static int g4wls_hook_reg_sync_cb(uint32_t qid, void **out_hdl, void *cb, void *arg)
{
    void *use_cb = cb;
    if (qid == 0x01690472u) {
        g4wls_release_g4_objremote();
        if (cb != NULL) {
            g4wls_g5_0169_cb = (g4wls_sync_cb_fn_t)cb;
            use_cb = (void *)g4wls_wrap_0169_cb;
        }
    }
    int rc = g4wls_orig_reg_sync_cb ? g4wls_orig_reg_sync_cb(qid, out_hdl, use_cb, arg) : -1;
    if (qid == 0x01690472u || rc != 0) {
        uintptr_t cb_rva = (g4wls_app_base && (uintptr_t)cb > g4wls_app_base)
                           ? ((uintptr_t)cb - g4wls_app_base) : (uintptr_t)cb;
        logf_("G4WLS_REG_SYNC_CB: qid=0x%08x rc=%d hdl=%p cb=+0x%lx",
              qid, rc, (out_hdl && g4wls_buf_ok(out_hdl)) ? *out_hdl : NULL, (unsigned long)cb_rva);
    }
    return rc;
}

static inline int g4wls_forward_016a_sync(void *msg, g4wls_osal_sync_fn_t orig_sync)
{
    uint32_t cat = 0u, mid = 0u, rcat = 0u, rmid = 0u;
    g4wls_decode_objmsg(msg, &cat, &mid);
    if (g4wls_buf_ok(msg) && ((const uint32_t *)msg)[-1] == 0u) {
        ((uint32_t *)msg)[-1] = 0x01690472u;
    }
    int rc = orig_sync ? orig_sync(0x016a8471u, msg) : -1;
    if (g4wls_buf_ok(msg)) {
        g4wls_decode_objmsg((const void *)((const uintptr_t *)msg + 1), &rcat, &rmid);
    }
    if (cat == 0x3a4au && mid == 0x1052u && rc == 0) {
        if (__sync_add_and_fetch(&g4wls_1052_poll_cnt, 1u) > 2u) {
            return rc;
        }
    }
    uint32_t n = __sync_add_and_fetch(&g4wls_016a_cmd_cnt, 1u);
    if (n <= 32u || rc != 0) {
        logf_("G4WLS_016A_CMD #%u: cat=0x%x msg=0x%x -> rc=%d rsp=(0x%x,0x%x)",
              n, cat, mid, rc, rcat, rmid);
    }
    return rc;
}

/* appFw+0x02b1da4c/0x02b1da70 -> 0x02bb3d00/0x02bb39ac 反汇编实证:
 *   参数为 (fixed, out_err); fixed[+0]=const char* ifname, fixed[+4]=const char* mac,
 *   fixed[+0x16]/[+0x17] 为布尔标志。此处仅做只读诊断日志，严禁改写结构体字段。 */
static int g4wls_remocon_common(const void *fixed_p, int *out_err, int was_avoid)
{
    const g4wls_start_remocon_fn_t orig_lo = was_avoid ? g4wls_orig_start_rem_av : g4wls_orig_start_remocon;
    if (!fixed_p || g4wls_orig_start_remocon == NULL) {
        return orig_lo ? orig_lo((void *)fixed_p, out_err) : 0;
    }
    uint32_t fixed_u32[7];
    memcpy(fixed_u32, fixed_p, 28u);
    uint8_t *fixed = (uint8_t *)fixed_u32;
    if (fixed[23] != 0u) {
        return orig_lo ? orig_lo((void *)fixed_p, out_err) : 0;
    }
    char ifbuf[16], ipbuf[16], mac_col[18];
    memset(ifbuf, 0, sizeof(ifbuf));
    memset(ipbuf, 0, sizeof(ipbuf));
    memset(mac_col, 0, sizeof(mac_col));
    int has_ip = g4wls_resolve_p2p_if_ip(ifbuf, ipbuf);
    g4net_resolve_active_wifi_mac(NULL, mac_col);
    const char *cur_if = *(const char *const *)(fixed + 0);
    if (has_ip || fixed[22] != 0u || !cur_if || cur_if[0] == '\0' || strcmp(cur_if, "lo") == 0) {
        *(const char **)(fixed + 0) = ifbuf;
    }
    if (mac_col[0] != '\0') {
        *(const char **)(fixed + 4) = mac_col;
    }
    if (was_avoid) {
        fixed_u32[3] = 1u;   /* fixed[0x0c] = 1 ; +0x14=0 */
        fixed[0x14u] = 0u;
    }
    fixed[22] = 0u;
    fixed[23] = 0u;
    /* hgong r67: was_avoid 也转交 StartRemocon(0x02b1da4c) —— 让 SSDP ScalarWebAPI 广播开启 */
    int rc = g4wls_orig_start_remocon ? g4wls_orig_start_remocon(fixed_u32, out_err) : 0;
    logf_("G4WLS_START_REMOCON(avoid=%d->ssdp_on): if='%s' ip='%s'(ok=%d) mac='%s' rc=%d err=%d",
          was_avoid, *(const char *const *)(fixed + 0), ipbuf, has_ip, mac_col,
          rc, out_err ? *out_err : -1);
    return rc;
}

static int g4wls_hook_start_remocon(void *fixed, int *out_err)
{
    return g4wls_remocon_common(fixed, out_err, 0);
}

static int g4wls_hook_start_remocon_avoid(void *fixed, int *out_err)
{
    return g4wls_remocon_common(fixed, out_err, 1);
}

static inline int g4wls_handle_osal_snd_sync_msg_with_orig(
    uint32_t qid, void *msg, g4wls_osal_sync_fn_t orig_sync)
{
    if (!g4wls_buf_ok(msg)) {
        return orig_sync ? orig_sync(qid, msg) : -1;
    }
    uint32_t *u32 = (uint32_t *)msg;
    uint8_t  *b   = (uint8_t *)msg;

    /* 1. ODL 动态模块加载器 (0x0094016a) */
    if (qid == 0x0094016au) {
        uint32_t cmd = u32[0], prg_id = u32[1];
        if ((cmd == 0x00940021u || cmd == 0x00940022u) && g4wls_is_missing_odl_prg(prg_id)) {
            u32[0] = 0u;
            u32[1] = 0u;
            u32[2] = 0u;
            u32[3] = 0u;
            uint32_t n = __sync_add_and_fetch(&g4wls_odl_virt_cnt, 1u);
            if (n <= 24u) {
                logf_("G4WLS_ODL_VIRT #%u: cmd=0x%08x prg=0x%04x -> 0", n, cmd, prg_id);
            }
            return 0;
        }
        int rc = orig_sync ? orig_sync(qid, msg) : -1;
        if (cmd == 0x00940021u) {
            g4wls_sync_wireless_lib_gots();
#ifdef G4HOST_BRIDGE_USB_H
            g4usb_try_install_ble_adv_spoof_hook();
            g4usb_try_install_ptp_model_spoof_hooks();
#endif
            uint32_t n = __sync_add_and_fetch(&g4wls_odl_real_cnt, 1u);
            if (n <= 24u) {
                logf_("G4WLS_ODL_LOAD #%u: prg=0x%04x -> rc=%d err=0x%x", n, prg_id, rc, u32[1]);
            }
        }
        return rc;
    }

    /* 2. 缺失 Gen5 专属模块队列统一回执 0 并标记同线程异步等待免阻塞 */
    if (g4wls_is_missing_odl_prg(qid >> 16)) {
        u32[1] = 0u;
        g4wls_set_virt_async((qid >> 16) ? (qid >> 16) : 1u);
        return 0;
    }
    g4wls_set_virt_async(0u);
    g4wls_record_thread_ipc(qid, msg);

    /* 2.5 libInfraRemote 同步命令队列 (0x016a8471): 补齐回复队列 ID 0x01690472 */
    if (qid == 0x016a8471u) {
        return g4wls_forward_016a_sync(msg, orig_sync);
    }

    /* 3. NetService 同步队列 (0x013e8402) */
    if (qid == 0x013e8402u) {
        return g4wls_handle_netservice_013e8402(u32, b, orig_sync);
    }

    /* 4. BLE 队列 (0x01a00581) */
    if (qid == 0x01a00581u) {
        return g4wls_process_ble_01a00581(u32, orig_sync);
    }

    return orig_sync ? orig_sync(qid, msg) : -1;
}

static int g4wls_hook_osal_snd_sync_msg(uint32_t qid, void *msg)
{
    return g4wls_handle_osal_snd_sync_msg_with_orig(qid, msg, g4wls_orig_sync);
}

static int g4wls_hook_ccpf_get_reg_info(void *out_info)
{
    if (g4wls_buf_ok(out_info)) {
        memset(out_info, 0, 16u);
    }
    return 0;
}

static int g4wls_hook_ccpf_del_reg_info(void) { return 0; }
static void *g4wls_hook_cert_ctor_dtor(void *self) { return self; }
static int g4wls_hook_publish_public_key(uint32_t arg0)
{
    return g4wls_orig_pubkey ? g4wls_orig_pubkey(arg0) : 0;
}

/* ========================================================================= */
/* 3. 异步等待器 + BTClassic + Wi-Fi 频带菜单极性与确认回调                 */
/* ========================================================================= */

static int g4wls_hook_async_wait(void *out_resp, uint32_t resp_size, uint32_t waiter_id)
{
    uint32_t vtag = g4wls_take_virt_async();
    if (vtag != 0u) {
        if (g4wls_buf_ok(out_resp) && resp_size > 0u && resp_size <= 0x10000u) {
            memset(out_resp, 0, (size_t)resp_size);
        }
        uint32_t n = __sync_add_and_fetch(&g4wls_async_virt_cnt, 1u);
        if (n <= 32u) {
            logf_("G4WLS_ASYNC_VIRT_OK #%u: prg=0x%04x sz=0x%x wid=0x%x -> 0",
                  n, vtag, resp_size, waiter_id);
        }
        return 0;
    }
    return g4wls_orig_async_wait ? g4wls_orig_async_wait(out_resp, resp_size, waiter_id) : 0;
}

static int g4wls_btclassic_async_noop(void *req, void *out_resp)
{
    g4wls_set_virt_async(0u);
    if (g4wls_buf_ok(req)) ((uint32_t *)req)[1] = 0u;
    if (g4wls_buf_ok(out_resp)) memset(out_resp, 0, 0x48u);
    uint32_t n = __sync_add_and_fetch(&g4wls_btc_noop_cnt, 1u);
    if (n <= 16u) {
        uint32_t cmd = g4wls_buf_ok(req) ? ((const uint32_t *)req)[0] : 0u;
        logf_("G4WLS_BTC_ASYNC_NOOP #%u: cmd=0x%x -> 0", n, cmd);
    }
    return 0;
}

static int g4wls_btclassic_sync_noop(void *req)
{
    g4wls_set_virt_async(0u);
    if (g4wls_buf_ok(req)) ((uint32_t *)req)[1] = 0u;
    uint32_t n = __sync_add_and_fetch(&g4wls_btc_noop_cnt, 1u);
    if (n <= 16u) {
        uint32_t cmd = g4wls_buf_ok(req) ? ((const uint32_t *)req)[0] : 0u;
        logf_("G4WLS_BTC_SYNC_NOOP #%u: cmd=0x%x -> 0", n, cmd);
    }
    return 0;
}

static inline void g4wls_force_band_model_enable(void)
{
    if (g4wls_app_base == 0u) {
        return;
    }
    *(volatile uint32_t *)(g4wls_app_base + G4WLS_WIFI_BAND_DST_OFF) = 1u;
    volatile uint8_t *obj = (volatile uint8_t *)(g4wls_app_base + G4WLS_WIFI_BAND_OBJ_OFF);
    obj[8]  = 0u; /* 0 = 未禁能: 菜单行可点选 */
    obj[9]  = 0u; /* 0 = 2.4GHz 可选 */
    obj[10] = 0u; /* 0 = 5GHz 可选 */
}

static int g4wls_hook_band_supported(void)
{
    g4wls_force_band_model_enable();
    return 1;
}

static int g4wls_hook_band_enabled(void)
{
    g4wls_force_band_model_enable();
    return 0;
}

static int g4wls_hook_band_get(void)
{
    g4wls_force_band_model_enable();
    if (g4wls_app_base != 0u &&
        __atomic_exchange_n(&g4wls_band_val_init, 1u, __ATOMIC_ACQ_REL) == 0u) {
        uint32_t init_v = (g4wls_get_wifi_band() == 2u) ? 1u : 0u;
        *(volatile uint32_t *)(g4wls_app_base + G4WLS_WIFI_BAND_VAL_OFF) = init_v;
    }
    if (g4wls_orig_band_get != NULL) {
        int v = g4wls_orig_band_get();
        if (v == 0 || v == 1) {
            return v;
        }
    }
    return (g4wls_get_wifi_band() == 2u) ? 1 : 0;
}

static int g4wls_hook_band_set(int val)
{
    int norm = (val == 1) ? 1 : 0;
    uint8_t band = (norm == 1) ? 2u : 1u;
    g4wls_set_wifi_band(band, 0xffu);
    g4wls_force_band_model_enable();
    __atomic_store_n(&g4wls_band_val_init, 1u, __ATOMIC_RELEASE);
    if (g4wls_app_base != 0u) {
        *(volatile uint32_t *)(g4wls_app_base + G4WLS_WIFI_BAND_VAL_OFF) = (uint32_t)norm;
    }
    int rc = g4wls_orig_band_set ? g4wls_orig_band_set(norm) : 0;
    if (g4wls_app_base != 0u) {
        ((g4wls_notify_fn_t)(g4wls_app_base + G4WLS_NOTIFY_DIRTY_OFF))(0x05d3u);
    }
    uint32_t n = __sync_add_and_fetch(&g4wls_menu_band_cnt, 1u);
    if (n <= 24u) {
        logf_("G4WLS_MENU_BAND_SET #%u: ui_val=%d -> band=%u (%s)",
              n, norm, (unsigned)band, (band == 2u) ? "5GHz" : "2.4GHz");
    }
    return rc;
}

static void g4wls_hook_band_confirm(uint32_t cid)
{
    int q = g4wls_app_base ? ((g4wls_child_val_fn_t)(g4wls_app_base + G4WLS_CHILD_VAL_FN_OFF))(cid) : -1;
    int val = (q == 0 || q == 1) ? q : ((cid == 0x097bu || cid == 0x1ba2u) ? 1 : 0);
    (void)g4wls_hook_band_set(val);
    if (g4wls_app_base != 0u) {
        ((g4wls_cfm_fn_t)(g4wls_app_base + G4WLS_BAND_CFM_FN_OFF))(cid);
        ((g4wls_notify_fn_t)(g4wls_app_base + G4WLS_NOTIFY_DIRTY_OFF))(0x05d3u);
    }
}

static inline int g4wls_patch_relro_fn_slot(
    uintptr_t app_base, uintptr_t slot_vma, uintptr_t expect_rva, void *new_fn)
{
    uintptr_t addr = app_base + slot_vma;
    uintptr_t cur  = (uintptr_t)(*(const volatile uint32_t *)addr);
    if (expect_rva != 0u && cur != (app_base + expect_rva) && cur != (uintptr_t)new_fn) {
        return 0;
    }
    uintptr_t page = addr & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        return 0;
    }
    *(volatile uint32_t *)addr = (uint32_t)(uintptr_t)new_fn;
    return 1;
}

static inline int g4wls_bind_band_func_desc(uintptr_t app_base, uintptr_t fptr)
{
    if (!app_base || fptr < app_base) {
        return 0;
    }
    uintptr_t rva = fptr - app_base;
    int cnt = 0;
    cnt += g4wls_patch_relro_fn_slot(app_base, rva + 0x4cu, 0u, (void *)g4wls_hook_band_supported);
    cnt += g4wls_patch_relro_fn_slot(app_base, rva + 0x50u, 0u, (void *)g4wls_hook_band_get);
    cnt += g4wls_patch_relro_fn_slot(app_base, rva + 0x54u, 0u, (void *)g4wls_hook_band_set);
    cnt += g4wls_patch_relro_fn_slot(app_base, rva + 0x58u, 0u, (void *)g4wls_hook_band_confirm);
    cnt += g4wls_patch_relro_fn_slot(app_base, rva + 0x68u, 0u, (void *)g4wls_hook_band_enabled);
    return cnt;
}


/* ===== hgong r67: W01 原厂二维码 snprintf GOT 0x0377b0e4 钩子 ===== */
typedef int (*g4wls_snprintf_fn_t)(char *, size_t, const char *, ...);
static g4wls_snprintf_fn_t g4wls_orig_snprintf = NULL;
static volatile uint32_t   g4wls_w01_qr_cnt = 0u;

static void g4wls_w01_extract_s4(const char *raw, char s4[8])
{
    memset(s4, 0, 8u);
    if (!raw || raw[0] == '\0') return;
    const char *p = (strncmp(raw, "DIRECT-", 7u) == 0) ? (raw + 7u) : raw;
    size_t j = 0u;
    while (p[j] != '\0' && p[j] != ':' && j < 4u) { s4[j] = p[j]; ++j; }
    s4[j] = '\0';
}

static void g4wls_w01_escape(const char *src, char *dst, size_t cap)
{
    if (!cap) return;
    size_t j = 0u;
    for (size_t i = 0u; src && src[i] != '\0' && (j + 2u) < cap; ++i) {
        char c = src[i];
        if (c == '\\' || c == ';' || c == ',' || c == ':') dst[j++] = '\\';
        dst[j++] = c;
    }
    dst[j] = '\0';
}

static int g4wls_hook_snprintf(char *buf, size_t sz, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    if (!fmt || strcmp(fmt, "W01:S:%s;P:%s;C:%s;M:%s;") != 0) {
        int rc = vsnprintf(buf, sz, fmt, ap); va_end(ap); return rc;
    }
    const char *s_in = va_arg(ap, const char *), *p_in = va_arg(ap, const char *);
    const char *c_in = va_arg(ap, const char *), *m_in = va_arg(ap, const char *);
    va_end(ap); (void)c_in;
    if ((!s_in || s_in[0] == '\0') && g4wls_app_base) s_in = (const char *)(g4wls_app_base + 0x0742cfb8u);
    if ((!p_in || p_in[0] == '\0') && g4wls_app_base) p_in = (const char *)(g4wls_app_base + 0x0742cffbu);
    if (!s_in || s_in[0] == '\0') { if (buf && sz) buf[0] = '\0'; return 0; }
    char s4[8], s_esc[16], p_esc[136], mac_col[18], mac12[13];
    memset(mac_col, 0, sizeof(mac_col)); memset(mac12, 0, sizeof(mac12));
    g4wls_w01_extract_s4(s_in, s4);
    g4wls_w01_escape(s4, s_esc, sizeof(s_esc));
    g4wls_w01_escape(p_in ? p_in : "", p_esc, sizeof(p_esc));
    g4net_resolve_active_wifi_mac(NULL, mac_col);
    { size_t j=0; for (size_t i=0; mac_col[i] && j<12u; ++i) { char c=mac_col[i]; if (c!=':') mac12[j++]=(c>='a'&&c<='f')?(char)(c-32):c; } mac12[j]='\0'; }
    if (mac12[0] == '\0' && m_in && m_in[0] != '\0') { strncpy(mac12, m_in, 12u); mac12[12] = '\0'; }
    int rc = snprintf(buf, sz, "W01:S:%s;P:%s;C:%s;M:%s;", s_esc, p_esc, "ZV-E10", mac12);
    uint32_t n = __sync_add_and_fetch(&g4wls_w01_qr_cnt, 1u);
    if (n <= 24u) logf_("G4WLS_W01_QR #%u: S='%s' pwd_len=%u M='%s' len=%d", n, s_esc, (unsigned)strlen(p_esc), mac12, rc);
    return rc;
}

static void rl_r77_handoff_quiesce_g4_upm(uintptr_t g4base);
static int rl_r77_filter_grm_chk(int orig_rc);
static int rl_r79_on_infra_ev(void *ev_ptr);
static void rl_r79_wake_fb_poll(void);
static void rl_r79_on_diag_ev(const void *ev_ptr);
static inline void rl_r65_install_sm_remote(uintptr_t app_base);
static inline void rl_r62_install_net_menu(uintptr_t app_base);
static inline void rl_r76_install_hw_menu(uintptr_t app_base);
static inline void rl_r36_install_batt(uintptr_t app_base);
static inline void g4wls_install_hooks(uintptr_t app_base, int enable_wifi_5ghz)
{
    if (__atomic_exchange_n(&g4wls_hooks_inited, 1, __ATOMIC_ACQ_REL) != 0) {
        return;
    }
    g4wls_set_wifi5g_enabled(enable_wifi_5ghz);
    g4wls_app_base = app_base;

    /* 1. 接入 g4backup 覆写层与 g4usb 按需装载回调 (均不触碰 /setting/BACKUP.BIN) */
    g4backup_set_nvram_overlay_cbs(g4wls_backup_read_overlay_cb, g4wls_backup_write_overlay_cb);
    g4usb_set_ondemand_dlopen_cb(g4wls_on_ondemand_dlopen);

    /* 2. 通过 RTLD_NOLOAD 解析底层符号 (严禁 RTLD_DEFAULT) */
    void *h_bk = dlopen("libbackup.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_bk != NULL) {
        g4wls_orig_bk_read   = (g4wls_bk_read_fn_t)dlsym(h_bk, "Backup_read");
        g4wls_orig_bk_nread  = (g4wls_bk_nread_fn_t)dlsym(h_bk, "Backup_nread");
        g4wls_orig_bk_get_ds = (g4wls_bk_get_ds_fn_t)dlsym(h_bk, "Backup_get_datasize");
        dlclose(h_bk);
    }

    void *h_uipc = dlopen("libosal_uipc.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_uipc != NULL) {
        g4wls_orig_dyn_id      = (g4wls_osal_dyn_id_fn_t)dlsym(h_uipc, "osal_dynamic_id");
        g4wls_orig_valloc      = (g4wls_osal_valloc_fn_t)dlsym(h_uipc, "osal_valloc_msg_wait");
        g4wls_orig_free        = (g4wls_osal_free_fn_t)dlsym(h_uipc, "osal_free_msg");
        g4wls_orig_sync        = (g4wls_osal_sync_fn_t)dlsym(h_uipc, "osal_snd_sync_msg");
        g4wls_orig_reg_sync_cb = (g4wls_reg_sync_cb_fn_t)dlsym(h_uipc, "osal_reg_sync_msg_queue_cb");
        dlclose(h_uipc);
    }

    void *h_mwf = dlopen("libMWF.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_mwf != NULL) {
        g4wls_msg_cat_fn = (g4wls_objmsg_u32_fn_t)dlsym(h_mwf, "_ZNK3MWF6ObjMsg13GetCategoryIdEv");
        g4wls_msg_id_fn  = (g4wls_objmsg_u32_fn_t)dlsym(h_mwf, "_ZNK3MWF6ObjMsg12GetMessageIdEv");
        dlclose(h_mwf);
    }

    void *h_mp5 = dlopen("libmp5.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_mp5 != NULL) {
        g4wls_orig_pubkey = (g4wls_pub_key_fn_t)dlsym(h_mp5, "_ZN3mpr16PublishPublicKeyEj");
        dlclose(h_mp5);
    }
    if (g4wls_orig_pubkey == NULL) {
        uintptr_t mp5_base = g4hook_find_module_base("libmp5.so");
        if (mp5_base != 0u) {
            g4wls_orig_pubkey = (g4wls_pub_key_fn_t)(mp5_base + 0x002389c9u);
        }
    }

    g4wls_sync_wireless_lib_gots();
    if (app_base == 0u) {
        return;
    }

    /* hgong r73: StartFunctionCmd(0x3a4a,0x1000) 映射表 0x02fd489c[5] 4->1
     * (5代 Creators' App 模式 4 归一化为 4代 InfraRemoteIP 模式 1；set_ap_dns_type 链前置) */
    {
        uintptr_t fm_va = app_base + G4WLS_START_FUNC_MODE5_OFF + 5u;
        uintptr_t fm_pg = fm_va & ~(uintptr_t)4095u;
        if (*(const volatile uint8_t *)fm_va == 4u &&
            mprotect((void *)fm_pg, 4096u, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            *(volatile uint8_t *)fm_va = 1u;
            (void)mprotect((void *)fm_pg, 4096u, PROT_READ | PROT_EXEC);
            logf_("G4WLS_FM5_CLAMP: 0x02fd489c[5] 4 -> 1 (StartFunctionCmd mode)");
        }
    }

    /* hgong r67: W01 原厂二维码 snprintf GOT 0x0377b0e4 钩子 */
    if (g4wls_orig_snprintf == NULL && *(void *const volatile *)(app_base + 0x0377b0e4u) != NULL) {
        g4wls_orig_snprintf = (g4wls_snprintf_fn_t)(*(void *const volatile *)(app_base + 0x0377b0e4u));
        hook_got_slot(app_base, 0x0377b0e4u, (void *)g4wls_hook_snprintf, "appFw GOT[snprintf:W01]");
    }

    /* 3. 挂载 appFw.so 空闲 GOT (osal_snd_msg 0x0377b3b0 由 appFwBoot_g4host.c 前置分流) */
    if (g4wls_orig_dyn_id != NULL) {
        hook_got_slot(app_base, G4WLS_APPFW_GOT_DYN_ID, (void *)g4wls_hook_osal_dynamic_id, "appFw GOT[osal_dynamic_id]");
    }
    if (g4wls_orig_valloc != NULL) {
        hook_got_slot(app_base, G4WLS_APPFW_GOT_VALLOC, (void *)g4wls_hook_osal_valloc, "appFw GOT[osal_valloc_msg_wait]");
    }
    if (g4wls_orig_free != NULL) {
        hook_got_slot(app_base, G4WLS_APPFW_GOT_FREE, (void *)g4wls_hook_osal_free, "appFw GOT[osal_free_msg]");
    }
    if (g4wls_orig_sync != NULL) {
        hook_got_slot(app_base, G4WLS_APPFW_GOT_SND_SYNC, (void *)g4wls_hook_osal_snd_sync_msg, "appFw GOT[osal_snd_sync_msg]");
    }
    if (g4wls_orig_reg_sync_cb != NULL) {
        hook_got_slot(app_base, G4WLS_APPFW_GOT_REG_SYNC, (void *)g4wls_hook_reg_sync_cb, "appFw GOT[osal_reg_sync_msg_queue_cb]");
    }
    hook_got_slot(app_base, G4WLS_APPFW_GOT_PUBKEY,   (void *)g4wls_hook_publish_public_key, "appFw GOT[mpr::PublishPublicKey]");
    hook_got_slot(app_base, G4WLS_APPFW_GOT_CCPF_GET, (void *)g4wls_hook_ccpf_get_reg_info,  "appFw GOT[CCPF::GetRegInfo]");
    hook_got_slot(app_base, G4WLS_APPFW_GOT_CCPF_DEL, (void *)g4wls_hook_ccpf_del_reg_info,  "appFw GOT[CCPF::DelRegInfo]");
    hook_got_slot(app_base, G4WLS_APPFW_GOT_CERT_C1,  (void *)g4wls_hook_cert_ctor_dtor,     "appFw GOT[CertificateManager::C1]");
    hook_got_slot(app_base, G4WLS_APPFW_GOT_CERT_D1,  (void *)g4wls_hook_cert_ctor_dtor,     "appFw GOT[CertificateManager::D1]");

    /* 4. 异步等待、BTClassic、PRM1038 与 StartRemocon* (严格保持 Creators' App 模式 4 不变) */
    static const uint8_t sig_wait[8]    = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x84u, 0xb0u, 0x02u, 0xafu };
    static const uint8_t sig_btca[8]    = { 0xb0u, 0xb5u, 0x82u, 0xb0u, 0x01u, 0x23u, 0x00u, 0x93u };
    static const uint8_t sig_btcs[8]    = { 0x90u, 0xb5u, 0x85u, 0xb0u, 0x02u, 0xafu, 0x04u, 0x46u };
    static const uint8_t sig_prm1038[8] = { 0x23u, 0xb9u, 0x02u, 0x33u, 0x00u, 0xe0u, 0x03u, 0x23u };
    static const uint8_t sig_sup_en[8]  = { 0x90u, 0xb5u, 0x83u, 0xb0u, 0x00u, 0xafu, 0x38u, 0x1du };
    static const uint8_t sig_rem[8]     = { 0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u };

    int ok_wait = 0, ok_btca = 0, ok_btcs = 0, ok_prm = 0, ok_rem = 0, ok_rem_av = 0, ok_txt = 0, relro_cnt = 0;

    if (memcmp((const void *)(app_base + G4WLS_START_REMOCON_OFF), sig_rem, 8u) == 0) {
        g4wls_orig_start_remocon = (g4wls_start_remocon_fn_t)make_thumb_trampoline_8(
            app_base + G4WLS_START_REMOCON_OFF, (void *)g4wls_hook_start_remocon, "appFw:StartRemocon_da4c");
        ok_rem = (g4wls_orig_start_remocon != NULL) ? 1 : 0;
    }
    if (memcmp((const void *)(app_base + G4WLS_START_REM_AVOID_OFF), sig_rem, 8u) == 0) {
        g4wls_orig_start_rem_av = (g4wls_start_remocon_fn_t)make_thumb_trampoline_8(
            app_base + G4WLS_START_REM_AVOID_OFF, (void *)g4wls_hook_start_remocon_avoid, "appFw:StartRemoconAvoid_da70");
        ok_rem_av = (g4wls_orig_start_rem_av != NULL) ? 1 : 0;
    }

    if (memcmp((const void *)(app_base + G4WLS_ASYNC_WAIT_OFF), sig_wait, 8u) == 0) {
        g4wls_orig_async_wait = (g4wls_async_wait_fn_t)make_thumb_trampoline_8(
            app_base + G4WLS_ASYNC_WAIT_OFF, (void *)g4wls_hook_async_wait, "appFw:ipc_async_wait_6244");
        ok_wait = (g4wls_orig_async_wait != NULL) ? 1 : 0;
    }
    if (memcmp((const void *)(app_base + G4WLS_BTC_ASYNC_OFF), sig_btca, 8u) == 0) {
        patch_thumb_jump((void *)(app_base + G4WLS_BTC_ASYNC_OFF),
                         (void *)g4wls_btclassic_async_noop, "appFw:btclassic_async_5540");
        ok_btca = 1;
    }
    if (memcmp((const void *)(app_base + G4WLS_BTC_SYNC_OFF), sig_btcs, 8u) == 0) {
        patch_thumb_jump((void *)(app_base + G4WLS_BTC_SYNC_OFF),
                         (void *)g4wls_btclassic_sync_noop, "appFw:btclassic_sync_56bc");
        ok_btcs = 1;
    }
    if (memcmp((const void *)(app_base + G4WLS_PRM1038_INIT_OFF), sig_prm1038, 8u) == 0) {
        uintptr_t p_ins = app_base + G4WLS_PRM1038_INIT_OFF + 2u;
        uintptr_t page  = p_ins & ~(uintptr_t)4095u;
        if (mprotect((void *)page, 8192u, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            *(volatile uint8_t *)p_ins = 0x01u;
            __builtin___clear_cache((char *)p_ins, (char *)p_ins + 4);
            (void)mprotect((void *)page, 8192u, PROT_READ | PROT_EXEC);
            ok_prm = 1;
        }
    }

    /* 5. Wi-Fi 频带菜单极性与回调 (仅在 enable_wifi_5ghz != 0 时启用) */
    if (enable_wifi_5ghz != 0) {
        g4wls_orig_band_get = (g4wls_get_int_fn_t)(app_base + (G4WLS_BAND_GET_FN_OFF | 1u));
        g4wls_orig_band_set = (g4wls_set_int_fn_t)(app_base + (G4WLS_BAND_SET_FN_OFF | 1u));
        g4wls_force_band_model_enable();
        *(volatile uint32_t *)(app_base + G4WLS_WIFI_BAND_VAL_OFF) = (g4wls_get_wifi_band() == 2u) ? 1u : 0u;

        if (memcmp((const void *)(app_base + G4WLS_BAND_SUP_FN_OFF), sig_sup_en, 8u) == 0) {
            patch_thumb_jump((void *)(app_base + G4WLS_BAND_SUP_FN_OFF),
                             (void *)g4wls_hook_band_supported, "appFw:wifi_band_sup_26a0");
            ++ok_txt;
        }
        if (memcmp((const void *)(app_base + G4WLS_BAND_EN1_FN_OFF), sig_sup_en, 8u) == 0) {
            g4hook_patch_thumb_jump_unaligned12(app_base + G4WLS_BAND_EN1_FN_OFF,
                                                (void *)g4wls_hook_band_enabled, "appFw:wifi_band_en1_61ea");
            ++ok_txt;
        }
#if UINTPTR_MAX == 0xffffffffu
        relro_cnt += g4wls_bind_band_func_desc(app_base, app_base + 0x038c1a60u);
        relro_cnt += g4wls_patch_relro_fn_slot(app_base, 0x038eaeecu, 0x012161bdu, (void *)g4wls_hook_band_enabled);
        relro_cnt += g4wls_patch_relro_fn_slot(app_base, 0x038eaf5cu, 0x01216199u, (void *)g4wls_hook_band_enabled);
        relro_cnt += g4wls_patch_relro_fn_slot(app_base, 0x0391a9e4u, 0x0121b869u, (void *)g4wls_hook_band_enabled);
        relro_cnt += g4wls_patch_relro_fn_slot(app_base, 0x0391aa54u, 0x0121b845u, (void *)g4wls_hook_band_enabled);
#else
        (void)g4wls_bind_band_func_desc;
#endif
    }

    rl_r65_install_sm_remote(app_base);
    rl_r62_install_net_menu(app_base);
    rl_r76_install_hw_menu(app_base);
    rl_r36_install_batt(app_base);
    (void)rl_r77_handoff_quiesce_g4_upm; (void)rl_r77_filter_grm_chk;
    (void)rl_r79_on_infra_ev; (void)rl_r79_wake_fb_poll; (void)rl_r79_on_diag_ev;

    logf_("G4WLS_INIT: wifi5g=%d ble_u0=%d sync=%p reg_cb=%p valloc=%p dyn=%p wait=%d btc=(%d,%d) prm1038=%d rem=(%d,%d) band_txt=%d/2 relro=%d/9",
          enable_wifi_5ghz, g4wls_get_ble_spoof_u0(), (void *)g4wls_orig_sync,
          (void *)g4wls_orig_reg_sync_cb, (void *)g4wls_orig_valloc,
          (void *)g4wls_orig_dyn_id, ok_wait, ok_btca, ok_btcs, ok_prm,
          ok_rem, ok_rem_av, ok_txt, relro_cnt);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_WIRELESS_H */


/* ==== hgong r65/r67: 0x01b5->0x01b4 智能手机连接/W01 QR 屏绑定（拷自 hgong hgong-zve-10） ==== */
#ifndef G4WLS_HGONG_SM_INCLUDED
#define G4WLS_HGONG_SM_INCLUDED
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER 1
#endif
#define rl_r60_get_wifi_band g4wls_get_wifi_band
#define rl_r60_sync_wireless_lib_gots g4wls_sync_wireless_lib_gots
#define rl_r61_hook_band_confirm g4wls_hook_band_confirm
#include "astra_ramlive_r65_sm_remote.h"
#undef rl_r60_get_wifi_band
#undef rl_r60_sync_wireless_lib_gots
#undef rl_r61_hook_band_confirm
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER
#endif
#endif

/* ==== hgong r62_net_menu: 无线/流式菜单五表解灰 (拷自 hgong) ==== */
#ifndef G4WLS_HGONG_R62_INCLUDED
#define G4WLS_HGONG_R62_INCLUDED
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER2 1
#endif
/* r61/r64/r76 模块未搬：提供等价空桩，避免链接缺符号 */
static inline int  rl_r61_bind_band_func_desc(uintptr_t app_base, uintptr_t fptr);
static inline void rl_r61_force_band_model_enable(void);
static inline int  rl_r64_sync_mymenu_maps(uintptr_t app_base);
static inline int  rl_r76_sync_hw_menu_maps(uintptr_t app_base);
#include "astra_ramlive_r62_net_menu.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER2
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER2
#endif
#endif






/* r72/r38 依赖的 r39/r40 桩 (r40_snd/cal 尚未搬) */
static volatile uint32_t g_rl_r39_sys_mode = 0u;

/* ==== hgong r74_minss ISO AUTO 最小快门 ==== */
#ifndef G4WLS_HGONG_R74_INCLUDED
#define G4WLS_HGONG_R74_INCLUDED
static inline void rl_r70_mark_cfg_dirty(void);
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER11 1
#endif
#include "astra_ramlive_r74_minss.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER11
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER11
#endif
#endif

/* ==== hgong r40_cal 机背 LCD 校色 ==== */
#ifndef G4WLS_HGONG_R40CAL_INCLUDED
#define G4WLS_HGONG_R40CAL_INCLUDED
static int rl_r38_phys_rw(uint32_t pa, void *buf, size_t len, int is_wr);
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER12 1
#endif
#include "astra_ramlive_r40_cal.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER12
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER12
#endif
#endif

/* ==== hgong r72_lut + r38_og + r72_hires_tbl ==== */
#ifndef G4WLS_HGONG_R72_INCLUDED
#define G4WLS_HGONG_R72_INCLUDED
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER8 1
#endif
#include "astra_ramlive_r72_hires_tbl.h"
#include "astra_ramlive_r38_og.h"
#include "astra_ramlive_r72_lut.h"
#include "astra_ramlive_r72_lut_hw.h"
#include "astra_ramlive_r72_lut_blob.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER8
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER8
#endif
#endif


/* r40_snd/r75 依赖的 r78/r44 桩 (r78_shutter/r44未搬) */
typedef void (*rl_r44_set_beep_cfg_fn_t)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const char *);
static volatile uint32_t g_rl_r23_drive_mode = 0xffu;
static rl_r44_set_beep_cfg_fn_t g_rl_r44_set_beep_cfg = NULL;
static volatile uint32_t g_rl_r78_ready=0u, g_rl_r78_applied_cfg=0xffffffffu, g_rl_r78_loaded_vol=0xffffffffu, g_rl_r78_want_vol_reload=0u, g_rl_r44_want_sht_sync=0u;
static inline uint32_t rl_r78_is_silent_mode_on(void) { return 0u; }
static inline uint32_t rl_r78_get_menu_volume(void) { return 16u; }
static inline uint32_t rl_r78_get_shutter_hw_cfg(uint8_t *a, uint8_t *b, uint8_t *c) { (void)a;(void)b;(void)c; return 0u; }
static inline void rl_r78_apply_shutter_hw_now(const char *why) { (void)why; }
static inline void rl_r78_scale_f0_inplace(uint8_t *buf, size_t n, uint32_t *out_vol) { (void)buf; (void)n; if (out_vol) *out_vol = 16u; }
static inline void rl_r78_poll_tick(uint32_t done, uint32_t scr) { (void)done;(void)scr; }
static inline void rl_r44_ensure_beep_slots_cfg(void) {}
/* ==== hgong r40_snd / r43_sdwav / r75_touch_snd 自定义WAV快门音 ==== */
#ifndef G4WLS_HGONG_R40SND_INCLUDED
#define G4WLS_HGONG_R40SND_INCLUDED
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER9 1
#endif
#include "astra_ramlive_r40_snd.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER9
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER9
#endif
#endif

/* ==== hgong r64_mymenu: ★ 我的菜单 9 项拓展 (拷自 hgong) ==== */
#ifndef G4WLS_HGONG_R64_INCLUDED
#define G4WLS_HGONG_R64_INCLUDED
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER3 1
#endif
#include "astra_ramlive_r64_mymenu.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER3
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER3
#endif
#endif

/* ==== hgong r76_hw_menu + r76_dial: 106项原生隐藏菜单 + 双编码器/我的转盘 ==== */
#ifndef G4WLS_HGONG_R76_INCLUDED
#define G4WLS_HGONG_R76_INCLUDED
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER4 1
#endif
#include "astra_ramlive_r76_hw_menu.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER4
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER4
#endif
#endif

/* ==== hgong r60_wifi5g + r60_ble_app + r61_wireless ==== */
#ifndef G4WLS_HGONG_R60_INCLUDED
#define G4WLS_HGONG_R60_INCLUDED
static inline void rl_r73_sync_infraremote_ufw_backup_gots(void) {}
static inline int  rl_r73_forward_016a_sync(void *msg) { return g4wls_forward_016a_sync(msg, g4wls_orig_sync); }
static inline int rl_r27_backup_write_noop(uintptr_t s, uintptr_t i, uintptr_t p) { (void)s;(void)i;(void)p; return 0; }
static inline int rl_r27_backup_write_attr_noop(uintptr_t a, uintptr_t s, uintptr_t i, uintptr_t p) { (void)a;(void)s;(void)i;(void)p; return 0; }
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER5 1
#endif
#include "astra_ramlive_r60_wifi5g.h"
#include "astra_ramlive_r60_ble_app.h"
#include "astra_ramlive_r61_wireless.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER5
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER5
#endif
#endif

/* ==== hgong r36_batt: 真实电量% ==== */
#ifndef G4WLS_HGONG_R36_INCLUDED
#define G4WLS_HGONG_R36_INCLUDED
static inline int rl_ptr_ok(uintptr_t v) { return v >= 0x10000u && v < 0xc0000000u; }
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER6 1
#endif
#include "astra_ramlive_r36_batt.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER6
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER6
#endif
#endif

/* ==== hgong r77_pwrsave + r79_wake_orient ==== */
#ifndef G4WLS_HGONG_R77_INCLUDED
#define G4WLS_HGONG_R77_INCLUDED
typedef struct { uint32_t event_code; int16_t tp_y; int16_t tp_x; int32_t status; uint32_t prev_status; uint32_t ex_info; uint32_t repeat; } g5_infra_input_ev_t;
static volatile uint32_t g_rl_vdf_force_once=0u, g_rl_ge_need_present=0u, g_rl_vdf_pcm_burst=0u, g_rl_vdf_last_scr=0u;
static inline void g5_rearm_tp_hw(const char *s) { (void)s; }
static inline void rl_r22_arm_ee_rebuild(void) {}
static void *install_real_tramp8(uintptr_t ob5_base, uint32_t off, const unsigned char exp[8], void *hook_fn, const char *name);
static void (*g_g4usb_wake_panel_cb)(const char *why) = NULL;
static inline int rl_r35_is_menu_scr(uint32_t scr) { (void)scr; return 0; }
static uint64_t g5_msec_now(void);
static int g5_send_internal_event(uint32_t event_id);
static int g5_inject_raw_infra_event(uint32_t raw_code, int32_t status, uint32_t prev_status);
static void * volatile g_real_g5_in_obj;
static volatile uint32_t g_rl_r38_panel_open = 0u;
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER7 1
#endif
#include "astra_ramlive_r77_pwrsave.h"
#include "astra_ramlive_r79_wake_orient.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER7
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER7
#endif
#endif

/* r70 依赖桩 */
static volatile uint32_t g_g4usb_msc_unmounted = 0u;
static volatile long g_rl_plugin_sb_tid = 0;
static volatile int  g_rl_plugin_sb_sig = 0;
static sigjmp_buf    g_rl_plugin_sb_jmp;
static volatile uint32_t g_real_drawfb_done_cnt;
static volatile uint32_t g_rl_r28_start_cnt = 0u, g_rl_r28_stop_cnt = 0u;
static inline int  rl_r78_is_phys_card_present(int force_probe) { (void)force_probe; return 1; }

/* ==== hgong r70_sdcore / r70_seed SD资产调度 ==== */
#ifndef G4WLS_HGONG_R70_INCLUDED
#define G4WLS_HGONG_R70_INCLUDED
#ifndef ZVE10_RAMLIVE
#define ZVE10_RAMLIVE 1
#define G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER10 1
#endif
#include "astra_ramlive_r70_sdcore.h"
#ifdef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER10
#undef ZVE10_RAMLIVE
#undef G4WLS_UNDEF_ZVE10_RAMLIVE_AFTER10
#endif
#endif
