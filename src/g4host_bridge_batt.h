#ifndef G4HOST_BRIDGE_BATT_H
#define G4HOST_BRIDGE_BATT_H

/* =========================================================================
 * g4host_bridge_batt.h —— 真实 InfoLITHIUM 电池剩余百分比强制显示桥接层
 *
 *   1. 旁路 appFw.so + 0x0054e274 (batt_remain_disp_spec) 与 0x0054e2ac (batt_type_mode_spec)；
 *   2. 挂钩 callback_battery_level (+0x02bb7a28) 缓存真实 UPM 百分比 (0..100%)；
 *   3. 挂钩 translator_battery_using::translate (+0x01bb794c) 以 disp_mode=2, show_pct=1
 *      输出真实剩余百分比（零伪造数据、零写闪存）。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G4BATT_DISP_SPEC_OFF   0x0054e274u
#define G4BATT_TYPE_SPEC_OFF   0x0054e2acu
#define G4BATT_TR_OFF          0x01bb794cu
#define G4BATT_CB_OFF          0x02bb7a28u
#define G4BATT_MODEL_IDX_OFF   0x037e39ecu

typedef void (*g4batt_cb_fn_t)(void *msg);
typedef void (*g4batt_tr_fn_t)(void *self, uint8_t *out_vm, const void *param, const uint8_t *model);

static uintptr_t         g4batt_app_base    = 0u;
static g4batt_cb_fn_t    g4batt_orig_cb     = NULL;
static g4batt_tr_fn_t    g4batt_orig_tr     = NULL;
static volatile int      g4batt_enabled     = 1;
static volatile int32_t  g4batt_upm_pct     = -1;
static volatile int32_t  g4batt_upm_btyp    = -1;
static volatile uint32_t g4batt_cb_log_cnt  = 0u;
static volatile uint32_t g4batt_tr_log_cnt  = 0u;

static inline int g4batt_ptr_ok(const void *p)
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

static inline void g4batt_install_hooks(uintptr_t app_base, int enabled);

static inline void g4batt_set_enabled(int enabled)
{
    int en = enabled ? 1 : 0;
    __atomic_store_n(&g4batt_enabled, en, __ATOMIC_RELEASE);
    if (en && g4batt_app_base != 0u && g4batt_orig_cb == NULL && g4batt_orig_tr == NULL) {
        g4batt_install_hooks(g4batt_app_base, 1);
    }
}

static uint32_t g4batt_ret_zero(void)
{
    return 0u;
}

static inline int g4batt_extract_upm_pct(const uint8_t *msg, int32_t *out_pct)
{
    if (!g4batt_ptr_ok(msg) || out_pct == NULL) {
        return 0;
    }
    uint16_t pct  = *(const uint16_t *)(msg + 0x10u);
    int16_t  btyp = *(const int16_t  *)(msg + 0x12u);
    int8_t   b1c  = *(const int8_t   *)(msg + 0x1cu);
    int8_t   b1e  = *(const int8_t   *)(msg + 0x1eu);
    if (pct > 0u && pct <= 100u && (btyp == 2 || b1e == 1 || b1e == 2)) {
        *out_pct = (int32_t)pct;
        return 1;
    }
    if (btyp == 2 && (b1e == 1 || b1e == 2) && pct == 0u && b1c == 0) {
        *out_pct = 0;
        return 1;
    }
    return 0;
}

static inline int g4batt_apply_pct_to_vm(uint8_t *out_vm, int32_t model_pct, int32_t upm_pct, int enabled)
{
    if (!enabled || !g4batt_ptr_ok(out_vm)) {
        return 0;
    }
    int32_t bars = *(const int32_t *)(out_vm + 0x28u);
    int32_t pct  = (model_pct > 0 && model_pct <= 100) ? model_pct
                 : ((upm_pct > 0 && upm_pct <= 100) ? upm_pct : -1);
    if (pct > 0 && pct <= 100 && bars > 0) {
        *(int32_t *)(out_vm + 0x34u) = 2;
        *(int32_t *)(out_vm + 0x3cu) = pct;
        out_vm[0x42u] = 1u;
        return 1;
    }
    /* 无有效 >0 百分比时禁止伪装显示 0%，回退原生电量格模式 */
    if (bars > 0 &&
        (*(const int32_t *)(out_vm + 0x34u) == 2 || out_vm[0x42u] != 0u) &&
        *(const int32_t *)(out_vm + 0x3cu) <= 0) {
        *(int32_t *)(out_vm + 0x34u) = 0;
        out_vm[0x42u] = 0u;
    }
    return 0;
}

static void g4batt_hook_cb(void *msg)
{
    if (g4batt_ptr_ok(msg)) {
        const uint8_t *p = (const uint8_t *)msg;
        uint16_t pct  = *(const uint16_t *)(p + 0x10u);
        int16_t  btyp = *(const int16_t  *)(p + 0x12u);
        int8_t   b1c  = *(const int8_t   *)(p + 0x1cu);
        int8_t   b1e  = *(const int8_t   *)(p + 0x1eu);
        int32_t  ext_pct = -1;
        int      accepted = g4batt_extract_upm_pct(p, &ext_pct);
        if (accepted != 0) {
            __atomic_store_n(&g4batt_upm_pct, ext_pct, __ATOMIC_RELEASE);
            __atomic_store_n(&g4batt_upm_btyp, (int32_t)btyp, __ATOMIC_RELEASE);
        }
        uint32_t n = __sync_add_and_fetch(&g4batt_cb_log_cnt, 1u);
        if (n <= 10u) {
            logf_("G4BATT_CB #%u: pct=%u btyp=%d b1c=%d b1e=%d acc=%d",
                  n, (unsigned)pct, (int)btyp, (int)b1c, (int)b1e, accepted);
        }
    }
    if (g4batt_orig_cb != NULL) {
        g4batt_orig_cb(msg);
    }
}

static void g4batt_hook_tr(void *self, uint8_t *out_vm, const void *param, const uint8_t *model)
{
    if (g4batt_orig_tr != NULL) {
        g4batt_orig_tr(self, out_vm, param, model);
    }
    if (!g4batt_ptr_ok(out_vm) || !g4batt_ptr_ok(model)) {
        return;
    }
    int32_t m_pct   = *(const int32_t *)(model + 0x00u);
    int32_t upm_pct = __atomic_load_n(&g4batt_upm_pct, __ATOMIC_ACQUIRE);
    int32_t disp0   = *(const int32_t *)(out_vm + 0x34u);
    int32_t pct0    = *(const int32_t *)(out_vm + 0x3cu);
    int forced = g4batt_apply_pct_to_vm(
        out_vm, m_pct, upm_pct, __atomic_load_n(&g4batt_enabled, __ATOMIC_ACQUIRE));

    uint32_t n = __sync_add_and_fetch(&g4batt_tr_log_cnt, 1u);
    if (n <= 12u) {
        uint32_t midx = g4batt_app_base
            ? *(const volatile uint32_t *)(g4batt_app_base + G4BATT_MODEL_IDX_OFF) : 99u;
        logf_("G4BATT_TR #%u: midx=%u m_pct=%d upm=%d disp=%d->%d pct=%d->%d show=%u forced=%d",
              n, midx, (int)m_pct, (int)upm_pct,
              (int)disp0, (int)*(const int32_t *)(out_vm + 0x34u),
              (int)pct0,  (int)*(const int32_t *)(out_vm + 0x3cu),
              (unsigned)out_vm[0x42u], forced);
    }
}

static inline void g4batt_install_hooks(uintptr_t app_base, int enabled)
{
    if (app_base != 0u) {
        g4batt_app_base = app_base;
    }
    __atomic_store_n(&g4batt_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
    if (app_base == 0u || enabled == 0) {
        return;
    }

    static const uint8_t sig_spec[16] = {
        0x04u, 0x4bu, 0x05u, 0x4au, 0x7bu, 0x44u, 0x7au, 0x44u,
        0x12u, 0x68u, 0x80u, 0xb5u, 0x00u, 0xafu, 0x53u, 0xf8u
    };
    static const uint8_t sig_cb[8] = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x86u, 0xb0u, 0x04u, 0x46u };
    static const uint8_t sig_tr[8] = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x1du, 0x46u, 0x00u, 0x23u };

    int ok_disp = 0, ok_type = 0;
    if (memcmp((const void *)(app_base + G4BATT_DISP_SPEC_OFF), sig_spec, 16u) == 0) {
        patch_thumb_jump((void *)(app_base + G4BATT_DISP_SPEC_OFF),
                         (void *)g4batt_ret_zero, "appFw:batt_remain_disp_spec");
        ok_disp = 1;
    }
    if (memcmp((const void *)(app_base + G4BATT_TYPE_SPEC_OFF), sig_spec, 16u) == 0) {
        patch_thumb_jump((void *)(app_base + G4BATT_TYPE_SPEC_OFF),
                         (void *)g4batt_ret_zero, "appFw:batt_type_mode_spec");
        ok_type = 1;
    }
    if (memcmp((const void *)(app_base + G4BATT_CB_OFF), sig_cb, 8u) == 0 && g4batt_orig_cb == NULL) {
        g4batt_orig_cb = (g4batt_cb_fn_t)make_thumb_trampoline_8(
            app_base + G4BATT_CB_OFF, (void *)g4batt_hook_cb, "appFw:callback_battery_level");
    }
    if (memcmp((const void *)(app_base + G4BATT_TR_OFF), sig_tr, 8u) == 0 && g4batt_orig_tr == NULL) {
        g4batt_orig_tr = (g4batt_tr_fn_t)make_thumb_trampoline_8(
            app_base + G4BATT_TR_OFF, (void *)g4batt_hook_tr, "appFw:translator_battery_using");
    }
    logf_("G4BATT_INIT: disp_spec=%d type_spec=%d cb=%p tr=%p",
          ok_disp, ok_type, (void *)g4batt_orig_cb, (void *)g4batt_orig_tr);
}

static inline int32_t g4batt_get_upm_pct(void)
{
    return __atomic_load_n(&g4batt_upm_pct, __ATOMIC_ACQUIRE);
}

static inline int32_t g4batt_get_upm_btyp(void)
{
    return __atomic_load_n(&g4batt_upm_btyp, __ATOMIC_ACQUIRE);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_BATT_H */
