#ifndef ASTRA_RAMLIVE_R36_BATT_H
#define ASTRA_RAMLIVE_R36_BATT_H

/*
 * 这段代码证明什么：
 *   1. 对四代 libObj.so (UpmWrapper::GetAcBatteryCheckInfo +0x0093b04c) 与五代 appFw.so
 *      (callback_battery_level +0x02bb7a28) 反汇编对比证实，两代 UPM 电量通知结构偏移完全一致
 *      (+0x10=uint16_t 剩余百分比 0..100, +0x12=int16_t 电池类型 2=InfoLITHIUM)；
 *   2. 五代 view_battery::0x00729b0c 与 translator_battery_using::translate (+0x01bb794c) 原生内建
 *      百分比文本控件 (child #2)，仅当 disp_mode(+0x34)==2 且 show_pct(+0x42)==1 且 percent(+0x3c)∈[0..100]
 *      时绘制 "XX%"，但受机型表 0x0054e274/0x0054e2ac 与 setting_battery_remain_display 门控关闭；
 *   3. 本模块在纯内存态 (ZVE10_RAMLIVE) 旁路 0x0054e274/0x0054e2ac 返回 0 (启用 InfoLITHIUM 百分比规格)，
 *      观测 callback_battery_level (+0x02bb7a28) 缓存真实 UPM 百分比，并在 translator_battery_using::translate
 *      (+0x01bb794c) 将有效真实百分比 (0..100) 强制以 disp_mode=2, show_pct=1 输出，零伪造数据、零写闪存。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define RL_R36_BATT_DISP_SPEC_OFF 0x0054e274u
#define RL_R36_BATT_TYPE_SPEC_OFF 0x0054e2acu
#define RL_R36_BATT_TR_OFF        0x01bb794cu
#define RL_R36_BATT_CB_OFF        0x02bb7a28u
#define RL_R36_MODEL_IDX_OFF      0x037e39ecu

typedef void (*rl_r36_batt_cb_fn_t)(void *msg);
typedef void (*rl_r36_batt_tr_fn_t)(void *self, uint8_t *out_vm, const void *param, const uint8_t *model);

static uintptr_t           g_rl_r36_app_base    = 0u;
static rl_r36_batt_cb_fn_t g_rl_r36_orig_cb     = NULL;
static rl_r36_batt_tr_fn_t g_rl_r36_orig_tr     = NULL;
static volatile int32_t    g_rl_r36_upm_pct     = -1;
static volatile uint32_t   g_rl_r36_cb_log_cnt  = 0u;
static volatile uint32_t   g_rl_r36_tr_log_cnt  = 0u;

static uint32_t rl_r36_ret_zero(void)
{
    return 0u;
}

static void rl_r36_hook_batt_cb(void *msg)
{
    if (rl_ptr_ok((uintptr_t)msg)) {
        const uint8_t *p = (const uint8_t *)msg;
        uint16_t pct  = *(const uint16_t *)(p + 0x10u);
        int16_t  btyp = *(const int16_t  *)(p + 0x12u);
        int32_t  w14  = *(const int32_t  *)(p + 0x14u);
        int32_t  w18  = *(const int32_t  *)(p + 0x18u);
        int8_t   b1c  = *(const int8_t   *)(p + 0x1cu);
        int8_t   b1e  = *(const int8_t   *)(p + 0x1eu);
        int8_t   b20  = *(const int8_t   *)(p + 0x20u);
        if (pct <= 100u) {
            __atomic_store_n(&g_rl_r36_upm_pct, (int32_t)pct, __ATOMIC_RELEASE);
        }
        uint32_t n = __sync_add_and_fetch(&g_rl_r36_cb_log_cnt, 1u);
        if (n <= 10u) {
            logf_("RL_R36_BATT_CB #%u: pct=%u btyp=%d w14=%d w18=%d b1c=%d b1e=%d b20=%d",
                  n, (unsigned)pct, (int)btyp, (int)w14, (int)w18, (int)b1c, (int)b1e, (int)b20);
        }
    }
    if (g_rl_r36_orig_cb) g_rl_r36_orig_cb(msg);
}

static void rl_r36_hook_batt_translate(void *self, uint8_t *out_vm, const void *param, const uint8_t *model)
{
    if (g_rl_r36_orig_tr) g_rl_r36_orig_tr(self, out_vm, param, model);
    if (!rl_ptr_ok((uintptr_t)out_vm) || !rl_ptr_ok((uintptr_t)model)) return;

    int32_t m_pct   = *(const int32_t *)(model + 0x00u);
    uint8_t m_hide  = model[0x24u];
    int32_t bars    = *(const int32_t *)(out_vm + 0x28u);
    int32_t disp0   = *(const int32_t *)(out_vm + 0x34u);
    int32_t pct0    = *(const int32_t *)(out_vm + 0x3cu);
    uint8_t show0   = out_vm[0x42u];
    int32_t upm_pct = __atomic_load_n(&g_rl_r36_upm_pct, __ATOMIC_ACQUIRE);

    int32_t pct = (m_pct >= 0 && m_pct <= 100) ? m_pct : upm_pct;
    int forced = 0;
    if (pct >= 0 && pct <= 100 && bars > 0) {
        *(int32_t *)(out_vm + 0x34u) = 2;
        *(int32_t *)(out_vm + 0x3cu) = pct;
        out_vm[0x42u] = 1u;
        forced = 1;
    }

    uint32_t n = __sync_add_and_fetch(&g_rl_r36_tr_log_cnt, 1u);
    if (n <= 12u) {
        uint32_t midx = g_rl_r36_app_base
                      ? *(const volatile uint32_t *)(g_rl_r36_app_base + RL_R36_MODEL_IDX_OFF) : 99u;
        logf_("RL_R36_BATT_TR #%u: midx=%u m_pct=%d m_hide=%u upm=%d bars=%d disp=%d->%d pct=%d->%d show=%u->%u forced=%d",
              n, midx, (int)m_pct, (unsigned)m_hide, (int)upm_pct, (int)bars,
              (int)disp0, (int)*(const int32_t *)(out_vm + 0x34u),
              (int)pct0, (int)*(const int32_t *)(out_vm + 0x3cu),
              (unsigned)show0, (unsigned)out_vm[0x42u], forced);
    }
}

static inline void rl_r36_install_batt(uintptr_t app_base)
{
    if (!app_base) return;
    g_rl_r36_app_base = app_base;

    static const uint8_t sig_spec[16] = {
        0x04u, 0x4bu, 0x05u, 0x4au, 0x7bu, 0x44u, 0x7au, 0x44u,
        0x12u, 0x68u, 0x80u, 0xb5u, 0x00u, 0xafu, 0x53u, 0xf8u
    };
    static const uint8_t sig_cb[8] = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x86u, 0xb0u, 0x04u, 0x46u };
    static const uint8_t sig_tr[8] = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x1du, 0x46u, 0x00u, 0x23u };

    int ok_disp = 0, ok_type = 0;
    if (memcmp((const void *)(app_base + RL_R36_BATT_DISP_SPEC_OFF), sig_spec, 16u) == 0) {
        patch_thumb_jump((void *)(app_base + RL_R36_BATT_DISP_SPEC_OFF),
                         (void *)rl_r36_ret_zero, "appFw:batt_remain_disp_spec");
        ok_disp = 1;
    }
    if (memcmp((const void *)(app_base + RL_R36_BATT_TYPE_SPEC_OFF), sig_spec, 16u) == 0) {
        patch_thumb_jump((void *)(app_base + RL_R36_BATT_TYPE_SPEC_OFF),
                         (void *)rl_r36_ret_zero, "appFw:batt_type_mode_spec");
        ok_type = 1;
    }
    if (memcmp((const void *)(app_base + RL_R36_BATT_CB_OFF), sig_cb, 8u) == 0) {
        g_rl_r36_orig_cb = (rl_r36_batt_cb_fn_t)make_thumb_trampoline_8(
            app_base + RL_R36_BATT_CB_OFF, (void *)rl_r36_hook_batt_cb, "appFw:callback_battery_level");
    }
    if (memcmp((const void *)(app_base + RL_R36_BATT_TR_OFF), sig_tr, 8u) == 0) {
        g_rl_r36_orig_tr = (rl_r36_batt_tr_fn_t)make_thumb_trampoline_8(
            app_base + RL_R36_BATT_TR_OFF, (void *)rl_r36_hook_batt_translate, "appFw:translator_battery_using");
    }
    uint32_t midx = *(const volatile uint32_t *)(app_base + RL_R36_MODEL_IDX_OFF);
    logf_("RL_R36_BATT_INIT: midx=%u disp_spec=%d type_spec=%d cb=%p tr=%p",
          midx, ok_disp, ok_type, (void *)g_rl_r36_orig_cb, (void *)g_rl_r36_orig_tr);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R36_BATT_H */
