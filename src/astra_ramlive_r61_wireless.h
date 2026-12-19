#ifndef ASTRA_RAMLIVE_R61_WIRELESS_H
#define ASTRA_RAMLIVE_R61_WIRELESS_H

/*
 * astra_ramlive_r61_wireless.h —— R61/R65 新菜单原生「Wi-Fi 频带(2.4GHz/5GHz)」启用极性修正与实时确认回调绑定层
 *
 * 这段代码证明什么：
 *   1. 经 appFw.so MenuCacheMgr (vt2 @ 0x0368d748, 0x011d6e48 / 0x011e5c84 / 0x011f6b10) 反汇编实证：
 *      - 菜单可见性 (vis/+0x4c sup_fn) 极性为 1=支持显示、0=隐藏；禁能门控 (+0x68/+0x6c inhibit_fn 及
 *        .bss +8..+10 标志) 极性为 0=正常可用(白字)、1=禁止置灰；
 *      - PopupChoice(scr=0x0297) 通过 FuncDesc[+0x58] 提交子项 (0x0290 原厂 +0x58=0x013d85f5 直调 0x01db6882)，
 *        将 +0x4c/+0x50/+0x54/+0x58/+0x68 全量绑定并在设值后调用 0x01c1f70d(0x05d3) 刷新脏标记，
 *        即可默认选中 5GHz(1) 且支持菜单实时切换 2.4GHz(0) / 5GHz(1)；
 *   2. 经 appFw.so (0x02b35540 / 0x02bb6244) 反汇编实证：直通旁路 BTClassic(0x019f) 并在通用异步等待器
 *      0x02bb6244 消费同线程虚拟化标记，根治跨代异步死锁，保障四代 BLE 广播与 5GHz Wi-Fi Direct 正常连接。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>

#define RL_R61_ASYNC_WAIT_OFF     0x02bb6244u
#define RL_R61_BTC_ASYNC_OFF      0x02b35540u
#define RL_R61_BTC_SYNC_OFF       0x02b356bcu
#define RL_R61_PRM1038_INIT_OFF   0x02bbc57au

#define RL_R61_BAND_SUP_FN_OFF    0x012526a0u
#define RL_R61_BAND_EN1_FN_OFF    0x012261eau
#define RL_R61_BAND_GET_FN_OFF    0x0122620eu
#define RL_R61_BAND_SET_FN_OFF    0x0126e102u
#define RL_R61_BAND_CFM_FN_OFF    0x013d85f5u
#define RL_R61_CHILD_VAL_FN_OFF   0x011e5e31u
#define RL_R61_NOTIFY_DIRTY_OFF   0x01c1f70du

#define RL_R61_WIFI_BAND_VAL_OFF  0x07436f2cu
#define RL_R61_WIFI_BAND_OBJ_OFF  0x07436f30u
#define RL_R61_WIFI_BAND_DST_OFF  0x0747cf7cu

typedef int  (*rl_r61_async_wait_fn_t)(void *out_resp, uint32_t resp_size, uint32_t waiter_id);
typedef int  (*rl_r61_get_int_fn_t)(void);
typedef int  (*rl_r61_set_int_fn_t)(int val);
typedef int  (*rl_r61_child_val_fn_t)(uint32_t cid);
typedef void (*rl_r61_cfm_fn_t)(uint32_t cid);
typedef void (*rl_r61_notify_fn_t)(uint32_t setting_id);

static uintptr_t              g_rl_r61_app_base        = 0u;
static rl_r61_async_wait_fn_t g_rl_r61_orig_async_wait = NULL;
static rl_r61_get_int_fn_t    g_rl_r61_orig_band_get   = NULL;
static rl_r61_set_int_fn_t    g_rl_r61_orig_band_set   = NULL;
static volatile uint32_t      g_rl_r61_band_val_inited = 0u;
static volatile uint32_t      g_rl_r61_async_virt_cnt  = 0u;
static volatile uint32_t      g_rl_r61_btc_noop_cnt    = 0u;
static volatile uint32_t      g_rl_r61_menu_band_cnt   = 0u;

static inline void rl_r61_force_band_model_enable(void)
{
    if (!g_rl_r61_app_base) return;
    *(volatile uint32_t *)(g_rl_r61_app_base + RL_R61_WIFI_BAND_DST_OFF) = 1u;
    volatile uint8_t *obj = (volatile uint8_t *)(g_rl_r61_app_base + RL_R61_WIFI_BAND_OBJ_OFF);
    obj[8]  = 0u; /* 0 = 未禁能：菜单行 Wi-Fi 频带 可点选(白字) */
    obj[9]  = 0u; /* 0 = 未禁能：子选项 2.4GHz 可选 */
    obj[10] = 0u; /* 0 = 未禁能：子选项 5GHz 可选 */
}

static int rl_r61_hook_async_wait(void *out_resp, uint32_t resp_size, uint32_t waiter_id)
{
    uint32_t vtag = rl_r61_take_virt_async();
    if (vtag != 0u) {
        if (rl_r60_buf_ok(out_resp) && resp_size > 0u && resp_size <= 0x10000u) {
            memset(out_resp, 0, (size_t)resp_size);
        }
        uint32_t n = __sync_add_and_fetch(&g_rl_r61_async_virt_cnt, 1u);
        if (n <= 32u) {
            logf_("RL_R61_ASYNC_VIRT_OK #%u: prg=0x%04x sz=0x%x wid=0x%x -> 0",
                  n, vtag, resp_size, waiter_id);
        }
        return 0;
    }
    return g_rl_r61_orig_async_wait ? g_rl_r61_orig_async_wait(out_resp, resp_size, waiter_id) : 0;
}

static int rl_r61_btclassic_async_noop(void *req, void *out_resp)
{
    rl_r61_set_virt_async(0u);
    if (rl_r60_buf_ok(req)) ((uint32_t *)req)[1] = 0u;
    if (rl_r60_buf_ok(out_resp)) memset(out_resp, 0, 0x48u);
    uint32_t n = __sync_add_and_fetch(&g_rl_r61_btc_noop_cnt, 1u);
    if (n <= 16u) {
        uint32_t cmd = rl_r60_buf_ok(req) ? ((const uint32_t *)req)[0] : 0u;
        logf_("RL_R61_BTC_ASYNC_NOOP #%u: cmd=0x%x -> 0", n, cmd);
    }
    return 0;
}

static int rl_r61_btclassic_sync_noop(void *req)
{
    rl_r61_set_virt_async(0u);
    if (rl_r60_buf_ok(req)) ((uint32_t *)req)[1] = 0u;
    uint32_t n = __sync_add_and_fetch(&g_rl_r61_btc_noop_cnt, 1u);
    if (n <= 16u) {
        uint32_t cmd = rl_r60_buf_ok(req) ? ((const uint32_t *)req)[0] : 0u;
        logf_("RL_R61_BTC_SYNC_NOOP #%u: cmd=0x%x -> 0", n, cmd);
    }
    return 0;
}

static int rl_r61_hook_band_supported(void)
{
    rl_r61_force_band_model_enable();
    return 1;
}

static int rl_r61_hook_band_enabled(void)
{
    rl_r61_force_band_model_enable();
    return 0; /* MenuCacheMgr 禁能极性：0 = 未被禁止(白字可点选) */
}

static int rl_r61_hook_band_get(void)
{
    rl_r61_force_band_model_enable();
    if (g_rl_r61_app_base &&
        __atomic_exchange_n(&g_rl_r61_band_val_inited, 1u, __ATOMIC_ACQ_REL) == 0u) {
        uint32_t init_v = (rl_r60_get_wifi_band() == 2u) ? 1u : 0u;
        *(volatile uint32_t *)(g_rl_r61_app_base + RL_R61_WIFI_BAND_VAL_OFF) = init_v;
    }
    if (g_rl_r61_orig_band_get) {
        int v = g_rl_r61_orig_band_get();
        if (v == 0 || v == 1) return v;
    }
    return (rl_r60_get_wifi_band() == 2u) ? 1 : 0;
}

static int rl_r61_hook_band_set(int val)
{
    int norm = (val == 1) ? 1 : 0;
    uint8_t band = (norm == 1) ? 2u : 1u;
    rl_r60_set_wifi_band(band, 0xffu);
    rl_r61_force_band_model_enable();
    __atomic_store_n(&g_rl_r61_band_val_inited, 1u, __ATOMIC_RELEASE);
    if (g_rl_r61_app_base) {
        *(volatile uint32_t *)(g_rl_r61_app_base + RL_R61_WIFI_BAND_VAL_OFF) = (uint32_t)norm;
    }
    int rc = g_rl_r61_orig_band_set ? g_rl_r61_orig_band_set(norm) : 0;
    if (g_rl_r61_app_base) {
        ((rl_r61_notify_fn_t)(g_rl_r61_app_base + RL_R61_NOTIFY_DIRTY_OFF))(0x05d3u);
    }
    rl_r70_mark_cfg_dirty();
    uint32_t n = __sync_add_and_fetch(&g_rl_r61_menu_band_cnt, 1u);
    if (n <= 24u) {
        logf_("RL_R61_MENU_BAND_SET #%u: ui_val=%d -> band=%u (%s)",
              n, norm, (unsigned)band, (band == 2u) ? "5GHz" : "2.4GHz");
    }
    return rc;
}

static inline void rl_r61_hook_band_confirm(uint32_t cid)
{
    int q = g_rl_r61_app_base ? ((rl_r61_child_val_fn_t)(g_rl_r61_app_base + RL_R61_CHILD_VAL_FN_OFF))(cid) : -1;
    int val = (q == 0 || q == 1) ? q : ((cid == 0x097bu || cid == 0x1ba2u) ? 1 : 0);
    (void)rl_r61_hook_band_set(val);
    if (g_rl_r61_app_base) {
        ((rl_r61_cfm_fn_t)(g_rl_r61_app_base + RL_R61_BAND_CFM_FN_OFF))(cid);
        ((rl_r61_notify_fn_t)(g_rl_r61_app_base + RL_R61_NOTIFY_DIRTY_OFF))(0x05d3u);
    }
}

static int rl_r61_patch_relro_fn_slot(uintptr_t app_base, uintptr_t slot_vma,
                                      uintptr_t expect_rva, void *new_fn, void **out_orig)
{
    uintptr_t addr = app_base + slot_vma;
    uintptr_t cur  = *(const volatile uintptr_t *)addr;
    if (expect_rva != 0u && cur != (app_base + expect_rva) && cur != (uintptr_t)new_fn) return 0;
    uintptr_t page = addr & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) return 0;
    if (out_orig && cur == (app_base + expect_rva)) *out_orig = (void *)cur;
    *(volatile uintptr_t *)addr = (uintptr_t)new_fn;
    return 1;
}

static inline int rl_r61_bind_band_func_desc(uintptr_t app_base, uintptr_t fptr)
{
    if (!app_base || fptr < app_base) return 0;
    uintptr_t rva = fptr - app_base;
    int cnt = 0;
    cnt += rl_r61_patch_relro_fn_slot(app_base, rva + 0x4cu, 0u, (void *)rl_r61_hook_band_supported, NULL);
    cnt += rl_r61_patch_relro_fn_slot(app_base, rva + 0x50u, 0u, (void *)rl_r61_hook_band_get, NULL);
    cnt += rl_r61_patch_relro_fn_slot(app_base, rva + 0x54u, 0u, (void *)rl_r61_hook_band_set, NULL);
    cnt += rl_r61_patch_relro_fn_slot(app_base, rva + 0x58u, 0u, (void *)rl_r61_hook_band_confirm, NULL);
    cnt += rl_r61_patch_relro_fn_slot(app_base, rva + 0x68u, 0u, (void *)rl_r61_hook_band_enabled, NULL);
    return cnt;
}

static inline void rl_r61_install_wireless(uintptr_t app_base)
{
    if (!app_base) return;
    g_rl_r61_app_base      = app_base;
    g_rl_r61_orig_band_get = (rl_r61_get_int_fn_t)(app_base + (RL_R61_BAND_GET_FN_OFF | 1u));
    g_rl_r61_orig_band_set = (rl_r61_set_int_fn_t)(app_base + (RL_R61_BAND_SET_FN_OFF | 1u));
    rl_r61_force_band_model_enable();
    *(volatile uint32_t *)(app_base + RL_R61_WIFI_BAND_VAL_OFF) = (rl_r60_get_wifi_band() == 2u) ? 1u : 0u;

    static const uint8_t sig_wait[8]    = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x84u, 0xb0u, 0x02u, 0xafu };
    static const uint8_t sig_btca[8]    = { 0xb0u, 0xb5u, 0x82u, 0xb0u, 0x01u, 0x23u, 0x00u, 0x93u };
    static const uint8_t sig_btcs[8]    = { 0x90u, 0xb5u, 0x85u, 0xb0u, 0x02u, 0xafu, 0x04u, 0x46u };
    static const uint8_t sig_prm1038[8] = { 0x23u, 0xb9u, 0x02u, 0x33u, 0x00u, 0xe0u, 0x03u, 0x23u };
    static const uint8_t sig_sup_en[8]  = { 0x90u, 0xb5u, 0x83u, 0xb0u, 0x00u, 0xafu, 0x38u, 0x1du };

    int ok_wait = 0, ok_btca = 0, ok_btcs = 0, ok_prm = 0, ok_txt = 0, relro_cnt = 0;

    if (memcmp((const void *)(app_base + RL_R61_ASYNC_WAIT_OFF), sig_wait, 8u) == 0) {
        g_rl_r61_orig_async_wait = (rl_r61_async_wait_fn_t)make_thumb_trampoline_8(
            app_base + RL_R61_ASYNC_WAIT_OFF, (void *)rl_r61_hook_async_wait, "appFw:ipc_async_wait_6244");
        ok_wait = (g_rl_r61_orig_async_wait != NULL) ? 1 : 0;
    }
    if (memcmp((const void *)(app_base + RL_R61_BTC_ASYNC_OFF), sig_btca, 8u) == 0) {
        patch_thumb_jump((void *)(app_base + RL_R61_BTC_ASYNC_OFF),
                         (void *)rl_r61_btclassic_async_noop, "appFw:btclassic_async_5540");
        ok_btca = 1;
    }
    if (memcmp((const void *)(app_base + RL_R61_BTC_SYNC_OFF), sig_btcs, 8u) == 0) {
        patch_thumb_jump((void *)(app_base + RL_R61_BTC_SYNC_OFF),
                         (void *)rl_r61_btclassic_sync_noop, "appFw:btclassic_sync_56bc");
        ok_btcs = 1;
    }
    if (memcmp((const void *)(app_base + RL_R61_PRM1038_INIT_OFF), sig_prm1038, 8u) == 0) {
        uintptr_t p_ins = app_base + RL_R61_PRM1038_INIT_OFF + 2u;
        uintptr_t page  = p_ins & ~(uintptr_t)4095u;
        if (mprotect((void *)page, 8192u, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            *(volatile uint8_t *)p_ins = 0x01u;
            __builtin___clear_cache((char *)p_ins, (char *)p_ins + 4);
            ok_prm = 1;
        }
    }
    if (memcmp((const void *)(app_base + RL_R61_BAND_SUP_FN_OFF), sig_sup_en, 8u) == 0) {
        patch_thumb_jump((void *)(app_base + RL_R61_BAND_SUP_FN_OFF),
                         (void *)rl_r61_hook_band_supported, "appFw:wifi_band_sup_26a0");
        ++ok_txt;
    }
    if (memcmp((const void *)(app_base + RL_R61_BAND_EN1_FN_OFF), sig_sup_en, 8u) == 0) {
        patch_thumb_jump((void *)(app_base + RL_R61_BAND_EN1_FN_OFF),
                         (void *)rl_r61_hook_band_enabled, "appFw:wifi_band_en1_61ea");
        ++ok_txt;
    }

    relro_cnt += rl_r61_bind_band_func_desc(app_base, app_base + 0x038c1a60u);
    relro_cnt += rl_r61_patch_relro_fn_slot(app_base, 0x038eaeecu, 0x012161bdu, (void *)rl_r61_hook_band_enabled, NULL);
    relro_cnt += rl_r61_patch_relro_fn_slot(app_base, 0x038eaf5cu, 0x01216199u, (void *)rl_r61_hook_band_enabled, NULL);
    relro_cnt += rl_r61_patch_relro_fn_slot(app_base, 0x0391a9e4u, 0x0121b869u, (void *)rl_r61_hook_band_enabled, NULL);
    relro_cnt += rl_r61_patch_relro_fn_slot(app_base, 0x0391aa54u, 0x0121b845u, (void *)rl_r61_hook_band_enabled, NULL);

    logf_("RL_R61_WIRELESS_INIT: wait=%d btca=%d btcs=%d prm1038=%d txt=%d/2 relro=%d/9",
          ok_wait, ok_btca, ok_btcs, ok_prm, ok_txt, relro_cnt);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R61_WIRELESS_H */
