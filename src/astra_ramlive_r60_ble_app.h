#ifndef ASTRA_RAMLIVE_R60_BLE_APP_H
#define ASTRA_RAMLIVE_R60_BLE_APP_H

/*
 * astra_ramlive_r60_ble_app.h —— R60 原生连接手机 App (BLE 广播配对 + Wi-Fi Direct 5GHz 传图遥控) 跨代桥接层
 *
 * 这段代码证明什么：
 *   1. 经 ZV-E10 libIMDB.so 全表与 Gen5 appFw.so (0x2bb60bc / 0x2bb6394) 反汇编对比证实：
 *      ZV-E10 原生具备 libNetService.so(0x013e)、libInfraBluetoothLowEnergy.so(0x01a0)、
 *      libInfraRemote.so(0x016a)、libInfraDlnaControl.so(0x0141)、libInfraNetConnectionManager.so(0x0188)、
 *      libInfraMtpServer.so(0x00e0)，但缺失五代新增模块 BTClassic(0x019f)、CCPF(0x0300)、
 *      FtpClient(0x01af)、InfraCertificate(0x01b0)、StreamingServer(0x0171)、0x02f5；
 *      对缺失模块在 osal_dynamic_id / ODL(0x0094016a) / osal_valloc_msg_wait / osal_snd_sync_msg
 *      完成零泄漏虚拟化回执，彻底消除蓝牙与智能手机连接状态机前置装载中断；
 *   2. 经 Gen5 appFw.so (0x2b9a4e4) 与 Gen4 libNetService.so (0x4e0c4 / 0x4e0ea) 实测证实：
 *      0x013e8402 cmd=0x21/0x22 (set/get_wifi_frequency) 在五代将 band 置于 msg+12 (uint32_t)，
 *      而四代读取 msg+9 (uint8_t)；双向重映射后五代菜单切换 2.4GHz/5GHz 实时生效；
 *   3. 经 Gen5 appFw.so 与 Gen4 libInfraBluetoothLowEnergy.so (osal_cb 0x15fb8 / jobServerSetInfo 0x1d0b8) 证实：
 *      0x01a00581 CT_ID=3 在 info_type>7 时被四代拒绝返回 err=4 导致 SeStartAdv 被中止；
 *      拦截五代扩展 info_type>7 返回 0 后，四代 BLE 广播与配对服务完整启动。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <pthread.h>

#define RL_R60_FAKE_MSG_MAGIC 0x5236304du

typedef int (*rl_r60_osal_dyn_id_fn_t)(uint32_t cmd, uint32_t prg_id, uintptr_t arg2);
typedef int (*rl_r60_osal_valloc_fn_t)(uint32_t qid, void **out_msg, uint32_t size, uint32_t flag);
typedef int (*rl_r60_osal_free_fn_t)(uint32_t qid, void *msg);
typedef int (*rl_r60_osal_snd_fn_t)(uint32_t qid, void *msg);
typedef int (*rl_r60_osal_sync_fn_t)(uint32_t qid, void *msg);
typedef int (*rl_r60_pub_key_fn_t)(uint32_t arg0);

static rl_r60_osal_dyn_id_fn_t g_rl_r60_orig_dyn_id = NULL;
static rl_r60_osal_valloc_fn_t g_rl_r60_orig_valloc = NULL;
static rl_r60_osal_free_fn_t   g_rl_r60_orig_free   = NULL;
static rl_r60_osal_snd_fn_t    g_rl_r60_orig_snd    = NULL;
static rl_r60_osal_sync_fn_t   g_rl_r60_orig_sync   = NULL;
static rl_r60_pub_key_fn_t     g_rl_r60_orig_pubkey = NULL;
static volatile uint32_t g_rl_r60_odl_virt_cnt = 0u, g_rl_r60_odl_real_cnt = 0u;
static volatile uint32_t g_rl_r60_ble_msg_cnt  = 0u, g_rl_r60_ns_freq_cnt  = 0u;
static struct { uintptr_t tid; uint32_t tag; } g_rl_r61_async_tbl[32];
static void rl_r67_resolve_wifi_mac(uintptr_t base, char out_colon[18], char out_hex12[13]);
static int  rl_r68_resolve_p2p_if_ip(char out_if[16], char out_ip[16], int tries);
static void rl_r73_sync_infraremote_ufw_backup_gots(void);
static int  rl_r73_forward_016a_sync(void *msg);

static inline void rl_r61_set_virt_async(uint32_t tag)
{
    uintptr_t me = (uintptr_t)pthread_self();
    int free_i = 0;
    for (int i = 0; i < 32; ++i) {
        uintptr_t cur = __atomic_load_n(&g_rl_r61_async_tbl[i].tid, __ATOMIC_RELAXED);
        if (cur == me) {
            __atomic_store_n(&g_rl_r61_async_tbl[i].tag, tag, __ATOMIC_RELEASE);
            return;
        }
        if (cur == 0u) free_i = i;
    }
    if (tag != 0u) {
        __atomic_store_n(&g_rl_r61_async_tbl[free_i].tid, me, __ATOMIC_RELAXED);
        __atomic_store_n(&g_rl_r61_async_tbl[free_i].tag, tag, __ATOMIC_RELEASE);
    }
}

static inline uint32_t rl_r61_take_virt_async(void)
{
    uintptr_t me = (uintptr_t)pthread_self();
    for (int i = 0; i < 32; ++i) {
        if (__atomic_load_n(&g_rl_r61_async_tbl[i].tid, __ATOMIC_RELAXED) == me)
            return __atomic_exchange_n(&g_rl_r61_async_tbl[i].tag, 0u, __ATOMIC_ACQ_REL);
    }
    return 0u;
}

static inline int rl_r60_is_missing_odl_prg(uint32_t prg_id)
{
    switch (prg_id & 0xffffu) {
    case 0x0171u: case 0x0172u: case 0x0176u:
    case 0x019fu: case 0x01acu: case 0x01afu: case 0x01b0u:
    case 0x02d8u: case 0x02f5u: case 0x0300u:
        return 1;
    default:
        return 0;
    }
}

static int rl_r60_hook_osal_dynamic_id(uint32_t cmd, uint32_t prg_id, uintptr_t arg2)
{
    if ((cmd & 0x40u) != 0u && (arg2 & 0xffff0000u) == 0x7f600000u) return 0;
    int rc = g_rl_r60_orig_dyn_id ? g_rl_r60_orig_dyn_id(cmd, prg_id, arg2) : -1;
    if (rc != 0 && (cmd & 0x20u) != 0u &&
        ((prg_id & 0xffffu) == 0x0169u || rl_r60_is_missing_odl_prg(prg_id)) &&
        rl_r60_buf_ok((const void *)arg2)) {
        *(uint32_t *)arg2 = 0x7f600000u | (prg_id & 0xffffu);
        return 0;
    }
    return rc;
}

static int rl_r60_hook_osal_valloc(uint32_t qid, void **out_msg, uint32_t size, uint32_t flag)
{
    if (rl_r60_is_missing_odl_prg(qid >> 16) && rl_r60_buf_ok(out_msg)) {
        uint32_t alloc_sz = (size > 0u && size < 65536u) ? size : 64u;
        uint32_t *raw = (uint32_t *)calloc(1u, (size_t)alloc_sz + 64u);
        if (!raw) return -1;
        raw[0] = RL_R60_FAKE_MSG_MAGIC;
        raw[1] = alloc_sz;
        *out_msg = (void *)((uint8_t *)raw + 32u);
        return 0;
    }
    return g_rl_r60_orig_valloc ? g_rl_r60_orig_valloc(qid, out_msg, size, flag) : -1;
}

static int rl_r60_try_free_fake_msg(void *msg)
{
    if (!rl_r60_buf_ok(msg)) return 0;
    uint32_t *raw = (uint32_t *)((uint8_t *)msg - 32u);
    if (raw[0] != RL_R60_FAKE_MSG_MAGIC) return 0;
    raw[0] = 0u;
    free(raw);
    return 1;
}

static int rl_r60_hook_osal_free(uint32_t qid, void *msg)
{
    if (rl_r60_try_free_fake_msg(msg)) return 0;
    if (rl_r60_is_missing_odl_prg(qid >> 16)) return 0;
    return g_rl_r60_orig_free ? g_rl_r60_orig_free(qid, msg) : 0;
}

static int rl_r60_hook_osal_snd_msg(uint32_t qid, void *msg)
{
    if (rl_r60_is_missing_odl_prg(qid >> 16)) {
        (void)rl_r60_try_free_fake_msg(msg);
        rl_r61_set_virt_async((qid >> 16) ? (qid >> 16) : 1u);
        return 0;
    }
    rl_r61_set_virt_async(0u);
    return g_rl_r60_orig_snd ? g_rl_r60_orig_snd(qid, msg) : -1;
}

static int rl_r60_hook_osal_snd_sync_msg(uint32_t qid, void *msg)
{
    if (!rl_r60_buf_ok(msg)) return g_rl_r60_orig_sync ? g_rl_r60_orig_sync(qid, msg) : -1;
    uint32_t *u32 = (uint32_t *)msg;
    uint8_t  *b   = (uint8_t *)msg;

    /* 1. ODL 动态模块加载器 (0x0094016a) */
    if (qid == 0x0094016au) {
        uint32_t cmd = u32[0], prg_id = u32[1];
        if ((cmd == 0x00940021u || cmd == 0x00940022u) && rl_r60_is_missing_odl_prg(prg_id)) {
            u32[0] = 0u; u32[1] = 0u; u32[2] = 0u; u32[3] = 0u;
            uint32_t n = __sync_add_and_fetch(&g_rl_r60_odl_virt_cnt, 1u);
            if (n <= 24u) logf_("RL_R60_ODL_VIRT #%u: cmd=0x%08x prg=0x%04x -> 0 (virtualized)", n, cmd, prg_id);
            return 0;
        }
        int rc = g_rl_r60_orig_sync ? g_rl_r60_orig_sync(qid, msg) : -1;
        if (cmd == 0x00940021u) {
            rl_r60_sync_wireless_lib_gots();
            rl_r73_sync_infraremote_ufw_backup_gots();
            uint32_t n = __sync_add_and_fetch(&g_rl_r60_odl_real_cnt, 1u);
            if (n <= 24u) logf_("RL_R60_ODL_LOAD #%u: prg=0x%04x -> rc=%d err=0x%x", n, prg_id, rc, u32[1]);
        }
        return rc;
    }

    /* 2. 缺失 Gen5 专属模块队列统一回执 0 并标记同线程紧邻异步等待免阻塞 */
    if (rl_r60_is_missing_odl_prg(qid >> 16)) {
        u32[1] = 0u;
        rl_r61_set_virt_async((qid >> 16) ? (qid >> 16) : 1u);
        return 0;
    }
    rl_r61_set_virt_async(0u);

    /* 3. NetService 同步队列 (0x013e8402): 桥接跨代 MAC(0x06/0x1e/0x26)、ifname(0x1b/0x1f) 与频段(0x21/0x22) */
    if (qid == 0x013e8402u) {
        uint32_t cmd = u32[0];
        if (cmd == 0x06u || cmd == 0x1eu || cmd == 0x26u) {
            char mcol[18], m12[13];
            memset(b + 8, 0, 20u);
            rl_r67_resolve_wifi_mac(g_appfw_base, mcol, m12);
            if (mcol[0] != '\0') memcpy(b + 8, mcol, 18u);
            u32[1] = 0u;
            uint32_t n = __sync_add_and_fetch(&g_rl_r60_ns_freq_cnt, 1u);
            if (n <= 32u) logf_("RL_R72_NS_MAC #%u: cmd=0x%x -> '%s'", n, cmd, (const char *)(b + 8));
            return 0;
        }
        if (cmd == 0x1fu) u32[0] = 0x1bu;
        if (cmd == 0x21u) {
            uint32_t g5_band = u32[3];
            uint8_t  ch      = b[8] ? b[8] : 0xffu;
            if (g5_band == 1u || g5_band == 2u) {
                b[8] = ch;
                b[9] = (uint8_t)g5_band;
                rl_r60_set_wifi_band((uint8_t)g5_band, ch);
            }
        }
        int rc = g_rl_r60_orig_sync ? g_rl_r60_orig_sync(qid, msg) : -1;
        if (cmd == 0x1bu || cmd == 0x1fu) {
            u32[0] = cmd;
            if (rc != 0 || u32[1] != 0u || b[8] == '\0' || strcmp((const char *)(b + 8), "lo") == 0) {
                char ifb[16], ipb[16];
                (void)rl_r68_resolve_p2p_if_ip(ifb, ipb, 1);
                memset(b + 8, 0, 16u);
                strncpy((char *)(b + 8), ifb[0] ? ifb : "wlan0", 15u);
                u32[1] = 0u;
                rc = 0;
            }
        }
        if (cmd == 0x22u && rc == 0) {
            uint8_t g4_band = b[9];
            if (g4_band != 1u && g4_band != 2u) g4_band = rl_r60_get_wifi_band();
            u32[3] = (uint32_t)g4_band;
        }
        if (cmd == 0x21u || cmd == 0x22u || cmd == 0x1bu || cmd == 0x1fu) {
            uint32_t n = __sync_add_and_fetch(&g_rl_r60_ns_freq_cnt, 1u);
            if (n <= 32u)
                logf_("RL_R72_NS_SYNC #%u: cmd=0x%x str='%.15s' b9=%u u32_3=%u rc=%d err=0x%x",
                      n, cmd, (cmd == 0x1bu || cmd == 0x1fu) ? (const char *)(b + 8) : "",
                      (unsigned)b[9], u32[3], rc, u32[1]);
        }
        return rc;
    }

    /* 4. BLE 队列 (0x01a00581): 放行四代真实 Init/GATT/SeStartAdv，仅虚拟化五代独有指令 */
    if (qid == 0x01a00581u) {
        uint32_t ct_id     = u32[0];
        uint32_t info_type = u32[3];
        if ((ct_id == 3u && info_type > 7u) || ct_id == 9u ||
            ct_id == 0x00020000u || ct_id == 0x1000000cu) {
            u32[1] = 0u;
            if (ct_id == 0x1000000cu) rl_r61_set_virt_async(0x01a0u);
            uint32_t n = __sync_add_and_fetch(&g_rl_r60_ble_msg_cnt, 1u);
            if (n <= 40u) logf_("RL_R61_BLE_BYPASS #%u: ct=0x%x info=%u -> 0", n, ct_id, info_type);
            return 0;
        }
        int rc = g_rl_r60_orig_sync ? g_rl_r60_orig_sync(qid, msg) : -1;
        uint32_t raw_err = u32[1];
        if (rc == 0 && raw_err != 0u && ct_id < 0x10000000u) {
            u32[1] = 0u; /* 容忍五代新增 GATT 子属性在四代返回不支持错误，防止中断 SeStartAdv */
        }
        uint32_t n = __sync_add_and_fetch(&g_rl_r60_ble_msg_cnt, 1u);
        if (n <= 48u || rc != 0 || raw_err != 0u) {
            logf_("RL_R61_BLE_REAL #%u: ct=0x%x info=%u -> rc=%d raw_err=0x%x",
                  n, ct_id, info_type, rc, raw_err);
        }
        return rc;
    }

    if (qid == 0x016a8471u) return rl_r73_forward_016a_sync(msg);
    return g_rl_r60_orig_sync ? g_rl_r60_orig_sync(qid, msg) : -1;
}

static int rl_r60_hook_ccpf_get_reg_info(void *out_info) { if (rl_r60_buf_ok(out_info)) memset(out_info, 0, 16u); return 0; }
static int rl_r60_hook_ccpf_del_reg_info(void) { return 0; }
static void *rl_r60_hook_cert_ctor_dtor(void *self) { return self; }
static int rl_r60_hook_publish_public_key(uint32_t arg0) { return g_rl_r60_orig_pubkey ? g_rl_r60_orig_pubkey(arg0) : 0; }

static inline void rl_r60_install_ble_app(uintptr_t app_base, uintptr_t mp5_base)
{
    if (!app_base) return;
    g_rl_r60_orig_dyn_id = (rl_r60_osal_dyn_id_fn_t)dlsym(RTLD_DEFAULT, "osal_dynamic_id");
    g_rl_r60_orig_valloc = (rl_r60_osal_valloc_fn_t)dlsym(RTLD_DEFAULT, "osal_valloc_msg_wait");
    g_rl_r60_orig_free   = (rl_r60_osal_free_fn_t)dlsym(RTLD_DEFAULT, "osal_free_msg");
    g_rl_r60_orig_snd    = (rl_r60_osal_snd_fn_t)dlsym(RTLD_DEFAULT, "osal_snd_msg");
    g_rl_r60_orig_sync   = (rl_r60_osal_sync_fn_t)dlsym(RTLD_DEFAULT, "osal_snd_sync_msg");
    void *s_pk = dlsym(RTLD_DEFAULT, "_ZN3mpr16PublishPublicKeyEj");
    if (!s_pk && mp5_base) s_pk = (void *)(mp5_base + 0x002389c9u);
    g_rl_r60_orig_pubkey = (rl_r60_pub_key_fn_t)s_pk;
    if (g_rl_r60_orig_dyn_id) hook_got_slot(app_base, 0x0377ae1cu, (void *)rl_r60_hook_osal_dynamic_id,   "appFw GOT[osal_dynamic_id:R60]");
    if (g_rl_r60_orig_valloc) hook_got_slot(app_base, 0x0377b5e4u, (void *)rl_r60_hook_osal_valloc,       "appFw GOT[osal_valloc_msg_wait:R60]");
    if (g_rl_r60_orig_free)   hook_got_slot(app_base, 0x0377b62cu, (void *)rl_r60_hook_osal_free,         "appFw GOT[osal_free_msg:R60]");
    if (g_rl_r60_orig_snd)    hook_got_slot(app_base, 0x0377b3b0u, (void *)rl_r60_hook_osal_snd_msg,      "appFw GOT[osal_snd_msg:R60]");
    if (g_rl_r60_orig_sync)   hook_got_slot(app_base, 0x0377b578u, (void *)rl_r60_hook_osal_snd_sync_msg, "appFw GOT[osal_snd_sync_msg:R60]");
    hook_got_slot(app_base, 0x0377acb0u, (void *)rl_r60_hook_publish_public_key, "appFw GOT[mpr::PublishPublicKey:R60]");
    hook_got_slot(app_base, 0x0377add4u, (void *)rl_r60_hook_ccpf_get_reg_info,  "appFw GOT[CCPF::GetRegInfo:R60]");
    hook_got_slot(app_base, 0x0377b110u, (void *)rl_r60_hook_ccpf_del_reg_info,  "appFw GOT[CCPF::DelRegInfo:R60]");
    hook_got_slot(app_base, 0x0377b0b4u, (void *)rl_r60_hook_cert_ctor_dtor,     "appFw GOT[CertificateManager::C1:R60]");
    hook_got_slot(app_base, 0x0377ad68u, (void *)rl_r60_hook_cert_ctor_dtor,     "appFw GOT[CertificateManager::D1:R60]");
    logf_("RL_R60_BLE_APP_INIT: sync=%p valloc=%p dyn=%p pubkey=%p",
          (void *)g_rl_r60_orig_sync, (void *)g_rl_r60_orig_valloc, (void *)g_rl_r60_orig_dyn_id, (void *)g_rl_r60_orig_pubkey);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R60_BLE_APP_H */
