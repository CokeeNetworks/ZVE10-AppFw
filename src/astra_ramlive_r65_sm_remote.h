#ifndef ASTRA_RAMLIVE_R65_SM_REMOTE_H
#define ASTRA_RAMLIVE_R65_SM_REMOTE_H

/*
 * astra_ramlive_r65_sm_remote.h —— R65/R66「使用智能手机控制」开关与原厂 W01 二维码 / Wi-Fi Direct 连接闭环
 *
 * 这段代码证明什么：
 *   1. 经 appFw.so 主屏幕表 (0x0395bb9c, 步长 0x54) 与控制器虚表反汇编实证：
 *      - 0x0284 实为电脑遥控 USB 子菜单（含「无法识别USB连接线。」），并非智能手机二维码界面；
 *      - 0x01b5 (22scr7219_0002_presenter, 「智能手机连接 — Wi-Fi待机...」) 在 onEnter(0x01b107b8) 中调用
 *        0x01db9812(&ctrl, 1) 异步启动 5GHz/2.4GHz P2P GO 与 libInfraRemote.so（启动瞬间会先将
 *        0x0742cfb8 SSID 与 0x0742cffb 密码清零，待 P2P GO 就绪后回填并派发事件 0x0100007b）；
 *      - 0x01b4 (25scr7177_0012_32_presenter, 「Wi-Fi Direct信息」) 是全固件唯一按 "W01:S:%s;P:%s;C:%s;M:%s;"
 *        生成原厂二维码并显示 SSID 的界面（0x01a80820..0x01a80986），收到连接事件 0x0100006b/0x010000eb 后
 *        自动切入 0x02ec 遥控拍摄取景；
 *   2. 将 0x021a(连接) 绑定至 0x01b5，将 0x01b5 的 onExit 保活判据(0x01b10784)与 onEvent 就绪跳转目标
 *      (0x01b108de) 从 Creators' App 提示页 0x017e 改写为原厂二维码页 0x01b4，并在 0x01b4::onEnter 中补齐
 *      0x01c85bcf(0x1f46) 连接受理武装；0x021c(发送到智能手机) 绑定至原厂发送待机页 0x026c。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>
#include "astra_ramlive_r67_sm_qr.h"

#define RL_R65_NOTIFY_DIRTY_OFF   0x01c1f70du
#define RL_R65_CHILD_VAL_OFF      0x011e5e31u
#define RL_R65_WIFI_CFM_OFF       0x013d85cdu
#define RL_R65_SET_0219_OFF       0x0126cb03u
#define RL_R65_SET_021B_OFF       0x0126cb77u
#define RL_R65_SET_021D_OFF       0x0126cbebu
#define RL_R65_SET_021E_OFF       0x0126c763u
#define RL_R65_CTRL_ACQ_OFF       0x01c7e69du
#define RL_R65_CTRL_REL_OFF       0x01c7e6adu
#define RL_R65_CONN_ARM_OFF       0x01c85bcfu
#define RL_R65_SM_STOP_OFF        0x01dbb13du
#define RL_R65_SM_START_WRAP_OFF  0x01db9812u

#define RL_R65_B5_EXIT_CMP_OFF    0x01b10784u
#define RL_R65_B5_EVNT_MOV_OFF    0x01b108deu
#define RL_R65_B5_VT_ONEVT_OFF    0x03744274u
#define RL_R65_B5_ORIG_ONEVT_OFF  0x01b108d1u

#define RL_R65_SSID_BUF_OFF       0x0742cfb8u
#define RL_R65_PWD_BUF_OFF        0x0742cffbu
#define RL_R65_DEVNAME_BUF_OFF    0x0742d03cu
#define RL_R65_MODEL_BUF_OFF      0x0742d0a3u
#define RL_R65_MAC_BUF_OFF        0x07431a04u

#define RL_R65_SCR_SM_WAIT        0x000001b5u
#define RL_R65_SCR_SM_QR          0x000001b4u
#define RL_R65_SCR_SEND_SM        0x0000026cu

typedef void     (*rl_r65_notify_fn_t)(uint32_t setting_id);
typedef int      (*rl_r65_child_val_fn_t)(uint32_t cid);
typedef int      (*rl_r65_set_int_fn_t)(int val);
typedef void     (*rl_r65_cfm_fn_t)(uint32_t cid);
typedef void     (*rl_r65_ctrl_fn_t)(void *ctrl_wrap);
typedef void     (*rl_r65_sm_mode_fn_t)(void *ctrl_wrap, int mode);
typedef int      (*rl_r65_scr_evt_fn_t)(void *self, const uint32_t *evt);

static uintptr_t           g_rl_r65_app_base      = 0u;
static rl_r65_sm_mode_fn_t g_rl_r65_orig_sm_start = NULL;
static rl_r65_scr_evt_fn_t g_rl_r65_orig_b5_onevt = NULL;
static volatile uint32_t   g_rl_r65_sm_evt_cnt    = 0u;

static int rl_r65_put_u32(uintptr_t addr, uint32_t val)
{
    if (addr < 0x10000u || addr >= 0xc0000000u) return 0;
    uintptr_t p0 = addr & ~(uintptr_t)4095u, p1 = (addr + 3u) & ~(uintptr_t)4095u;
    if (mprotect((void *)p0, (size_t)((p1 - p0) + 4096u), PROT_READ | PROT_WRITE) != 0) return 0;
    *(volatile uint32_t *)addr = val;
    return 1;
}

static int rl_r65_patch_code4(uintptr_t addr, const uint8_t exp[4], const uint8_t rep[4])
{
    if (addr < 0x10000u || addr >= 0xc0000000u) return 0;
    if (memcmp((const void *)addr, rep, 4u) == 0) return 1;
    if (memcmp((const void *)addr, exp, 4u) != 0) return 0;
    uintptr_t p0 = addr & ~(uintptr_t)4095u, p1 = (addr + 3u) & ~(uintptr_t)4095u;
    if (mprotect((void *)p0, (size_t)((p1 - p0) + 4096u), PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    memcpy((void *)addr, rep, 4u);
    __builtin___clear_cache((char *)addr, (char *)(addr + 4u));
    return 1;
}

static inline void rl_r65_notify(uint32_t sid)
{
    if (g_rl_r65_app_base && sid)
        ((rl_r65_notify_fn_t)(g_rl_r65_app_base + RL_R65_NOTIFY_DIRTY_OFF))(sid);
}

static int rl_r65_resolve_val(uint32_t cid, uint32_t first_cid, uint32_t cnt)
{
    if (g_rl_r65_app_base) {
        int q = ((rl_r65_child_val_fn_t)(g_rl_r65_app_base + RL_R65_CHILD_VAL_OFF))(cid);
        if (q >= 0 && (uint32_t)q < cnt) return q;
    }
    return (cid >= first_cid && cid < (first_cid + cnt)) ? (int)(cid - first_cid) : 0;
}

static void rl_r65_apply_sm_ctrl(int val)
{
    uintptr_t base = g_rl_r65_app_base;
    if (!base) return;
    int norm = (val == 0) ? 0 : 1; /* 0 = 开, 1 = 关 */
    (void)((rl_r65_set_int_fn_t)(base + RL_R65_SET_0219_OFF))(norm);
    *(volatile uint32_t *)(base + 0x07436bc0u) = (uint32_t)norm;
    *(volatile uint32_t *)(base + 0x07436bc4u) = (uint32_t)norm;
    *(volatile uint32_t *)(base + 0x07436ce8u) = (uint32_t)norm;
    *(volatile uint32_t *)(base + 0x07436cecu) = (uint32_t)norm;
    *(volatile uint8_t  *)(base + 0x07a21e36u) = 0u;
    rl_r65_notify(0x05a0u);
    rl_r65_notify(0x05b1u);
    rl_r65_notify(0x059fu);

    if (norm == 0) {
        /* 默认首先展示二维码界面 0x0284，界面内按删除键可原生切换至 0x0198 SSID/密码视图 */
        *(volatile uint32_t *)(base + 0x07437034u) = 1u;
        *(volatile uint32_t *)(base + 0x07437038u) = 1u;
        rl_r65_notify(0x05e3u);
        if (*(const volatile uint32_t *)(base + 0x07436ed8u) != 0u) {
            ((rl_r65_cfm_fn_t)(base + RL_R65_WIFI_CFM_OFF))(0x096fu);
            rl_r65_notify(0x05ceu);
        }
    } else if (*(const volatile uint32_t *)(base + 0x0747e7e8u) != 0u) {
        uint32_t ctrl_slot[2] = { 0u, 0u };
        ((rl_r65_ctrl_fn_t)(base + RL_R65_CTRL_ACQ_OFF))(ctrl_slot);
        ((rl_r65_sm_mode_fn_t)(base + RL_R65_SM_STOP_OFF))(ctrl_slot, 0);
        ((rl_r65_ctrl_fn_t)(base + RL_R65_CTRL_REL_OFF))(ctrl_slot);
    }
    uint32_t n = __sync_add_and_fetch(&g_rl_r65_sm_evt_cnt, 1u);
    if (n <= 32u) logf_("RL_R65_SM_CTRL_SET #%u: val=%d (%s) wifi_sw=%u",
                        n, norm, (norm == 0) ? "ON" : "OFF", *(const volatile uint32_t *)(base + 0x07436ed8u));
}

static void rl_r65_confirm_0219(uint32_t cid) { rl_r65_apply_sm_ctrl(rl_r65_resolve_val(cid, 0x08eeu, 2u)); }
static void rl_r65_confirm_021b(uint32_t cid) { if (g_rl_r65_app_base) { (void)((rl_r65_set_int_fn_t)(g_rl_r65_app_base + RL_R65_SET_021B_OFF))(rl_r65_resolve_val(cid, 0x08f0u, 2u)); rl_r65_notify(0x05a1u); } }
static void rl_r65_confirm_021d(uint32_t cid) { if (g_rl_r65_app_base) { (void)((rl_r65_set_int_fn_t)(g_rl_r65_app_base + RL_R65_SET_021D_OFF))(rl_r65_resolve_val(cid, 0x08f4u, 3u)); rl_r65_notify(0x05a2u); } }
static void rl_r65_confirm_021e(uint32_t cid) { if (g_rl_r65_app_base) { (void)((rl_r65_set_int_fn_t)(g_rl_r65_app_base + RL_R65_SET_021E_OFF))(rl_r65_resolve_val(cid, 0x08f7u, 2u)); rl_r65_notify(0x0597u); } }
static uint32_t rl_r65_tscr_021c(void) { rl_r65_apply_sm_ctrl(0); return RL_R65_SCR_SEND_SM; }
static uint32_t rl_r65_tscr_021a(void)
{
    rl_r65_apply_sm_ctrl(0);
    uint32_t n = __sync_add_and_fetch(&g_rl_r65_sm_evt_cnt, 1u);
    if (n <= 32u) logf_("RL_R66_SM_CONN_TSCR #%u -> wait=0x%04x qr=0x%04x", n, RL_R65_SCR_SM_WAIT, RL_R65_SCR_SM_QR);
    return RL_R65_SCR_SM_WAIT;
}

static int rl_r65_hook_01b5_on_event(void *self, const uint32_t *evt)
{
    uintptr_t base = g_rl_r65_app_base;
    if (base && evt && evt[2] == 0x0100007bu) {
        char *ssid  = (char *)(base + RL_R65_SSID_BUF_OFF);
        char *pwd   = (char *)(base + RL_R65_PWD_BUF_OFF);
        char *dev   = (char *)(base + RL_R65_DEVNAME_BUF_OFF);
        char *model = (char *)(base + RL_R65_MODEL_BUF_OFF);
        char mcol[18], m12[13];
        if (dev[0]   == '\0') memcpy(dev,   "ZV-E10", 7u);
        if (model[0] == '\0') memcpy(model, "ZV-E10", 7u);
        rl_r67_resolve_wifi_mac(base, mcol, m12);
        logf_("RL_R67_P2P_READY: ssid='%.32s' pwd_len=%u model='%.32s' mac='%.17s' -> 0x01b4",
              ssid, (unsigned)strnlen(pwd, 64u), model, (const char *)(base + RL_R65_MAC_BUF_OFF));
    }
    return g_rl_r65_orig_b5_onevt ? g_rl_r65_orig_b5_onevt(self, evt) : 1;
}

static inline int rl_r65_dispatch_sm_cid(uint32_t cid)
{
    if (cid == 0x08eeu || cid == 0x08efu) { rl_r65_confirm_0219(cid); return 1; }
    if (cid == 0x08f0u || cid == 0x08f1u) { rl_r65_confirm_021b(cid); return 1; }
    if (cid >= 0x08f4u && cid <= 0x08f6u) { rl_r65_confirm_021d(cid); return 1; }
    if (cid == 0x08f7u || cid == 0x08f8u) { rl_r65_confirm_021e(cid); return 1; }
    if (cid == 0x097au || cid == 0x097bu || cid == 0x1ba1u || cid == 0x1ba2u) {
        rl_r61_hook_band_confirm(cid);
        return 1;
    }
    return 0;
}

static void rl_r65_hook_sm_start_wrap(void *ctrl_wrap, int mode)
{
    uintptr_t base = g_rl_r65_app_base;
    rl_r60_sync_wireless_lib_gots();
    if (base) {
        uint32_t g1_r8 = *(const volatile uint32_t *)(base + 0x0747e7e8u);
        uint32_t g1_r3 = *(const volatile uint32_t *)(base + 0x07434184u);
        uint32_t g5_r5 = *(const volatile uint32_t *)(base + 0x0743c138u);
        uint32_t g3_r9 = *(const volatile uint32_t *)(base + 0x07432420u);
        uint32_t g3_r8 = *(const volatile uint32_t *)(base + 0x0745efccu);
        uint8_t  g3_r6 = *(const volatile uint8_t  *)(base + 0x0745f008u);
        uint8_t  g4_0e = *(const volatile uint8_t  *)(base + 0x0745f00eu);
        uint8_t  g4_14 = *(const volatile uint8_t  *)(base + 0x0745f014u);
        /* 清除 Gate 4 延迟位 (0x0745f008/0e/14) 与 Gate 5 残留 USB 状态位 (0x07434184/0x0743c138)，放行 0x1cd272c 拉起 0x013e P2P GO */
        *(volatile uint8_t  *)(base + 0x07432a4eu) = 0u;
        *(volatile uint8_t  *)(base + 0x0745f008u) = 0u;
        *(volatile uint8_t  *)(base + 0x0745f00eu) = 0u;
        *(volatile uint8_t  *)(base + 0x0745f014u) = 0u;
        *(volatile uint32_t *)(base + 0x07434184u) = 0u;
        *(volatile uint32_t *)(base + 0x0743c138u) = 0u;
        if (g1_r8 == 0u) {
            *(volatile uint32_t *)(base + 0x0747e7e8u) = 1u;
            __atomic_store_n(&g_rl_r72_forced_g1, 1u, __ATOMIC_RELEASE);
        }
        if (g3_r9 == 0u && g3_r8 == 0u) {
            *(volatile uint32_t *)(base + 0x07432420u) = 1u;
            __atomic_store_n(&g_rl_r72_forced_g3, 1u, __ATOMIC_RELEASE);
        }
        uint32_t n = __sync_add_and_fetch(&g_rl_r65_sm_evt_cnt, 1u);
        if (n <= 32u) {
            logf_("RL_R65_SM_START #%u: mode=%d g1=(%u,%u,%u) g3=(%u,%u,%u,%u,%u) band=%u",
                  n, mode, g1_r8, g1_r3, g5_r5, g3_r9, g3_r8,
                  (unsigned)g3_r6, (unsigned)g4_0e, (unsigned)g4_14, (unsigned)rl_r60_get_wifi_band());
        }
    }
    if (g_rl_r65_orig_sm_start) g_rl_r65_orig_sm_start(ctrl_wrap, mode);
}

static inline int rl_r65_bind_sm_func_desc(uintptr_t app_base, uint32_t id, uintptr_t fptr)
{
    (void)app_base;
    if (!fptr || fptr < 0x10000u) return 0;
    if (id == 0x0219u) return rl_r65_put_u32(fptr + 0x58u, (uint32_t)(uintptr_t)rl_r65_confirm_0219);
    if (id == 0x021au) return rl_r65_put_u32(fptr + 0x60u, (uint32_t)(uintptr_t)rl_r65_tscr_021a);
    if (id == 0x021bu) return rl_r65_put_u32(fptr + 0x58u, (uint32_t)(uintptr_t)rl_r65_confirm_021b);
    if (id == 0x021cu) return rl_r65_put_u32(fptr + 0x60u, (uint32_t)(uintptr_t)rl_r65_tscr_021c);
    if (id == 0x021du) return rl_r65_put_u32(fptr + 0x58u, (uint32_t)(uintptr_t)rl_r65_confirm_021d);
    if (id == 0x021eu) return rl_r65_put_u32(fptr + 0x58u, (uint32_t)(uintptr_t)rl_r65_confirm_021e);
    return 0;
}

static inline void rl_r65_install_sm_remote(uintptr_t app_base)
{
    (void)rl_r67_hook_snprintf; /* our g4wls_hook_snprintf owns GOT 0x0377b0e4 */
    if (!app_base) return;
    g_rl_r65_app_base = app_base;
    g_rl_r67_app_base = app_base;
    static const uint8_t sig_sm12[12] = { 0x90u, 0xb5u, 0x89u, 0xb0u, 0x00u, 0xafu, 0x01u, 0x22u, 0x04u, 0x46u, 0x79u, 0x60u };
    static const uint8_t exp_exit[4] = { 0xb3u, 0xf5u, 0xbfu, 0x7fu }, rep_exit[4] = { 0xb3u, 0xf5u, 0xdau, 0x7fu };
    static const uint8_t exp_evnt[4] = { 0x4fu, 0xf4u, 0xbfu, 0x73u }, rep_evnt[4] = { 0x4fu, 0xf4u, 0xdau, 0x73u };
    static const uint8_t exp_b4c[4]  = { 0x4fu, 0xf4u, 0x21u, 0x73u }, rep_b4c[4]  = { 0x40u, 0xf2u, 0x81u, 0x23u };
    static const uint8_t exp_b4j1[4] = { 0x4fu, 0xf4u, 0xccu, 0x72u }, rep_b4j[4]  = { 0x4fu, 0xf4u, 0x3bu, 0x72u };
    static const uint8_t exp_b4j2[4] = { 0x4fu, 0xf4u, 0x21u, 0x72u };
    int ok_sm = 0, ok_ex = 0, ok_ev = 0, ok_sp = 0, ok_vb5 = 0, ok_b4e = 0, ok_b4v = 0, ok_j0 = 0, ok_j1 = 0, ok_j2 = 0, ok_rm = 0;
    if (memcmp((const void *)(app_base + RL_R65_SM_START_WRAP_OFF), sig_sm12, 12u) == 0) {
        g_rl_r65_orig_sm_start = (rl_r65_sm_mode_fn_t)make_thumb_trampoline_unaligned12(
            app_base + RL_R65_SM_START_WRAP_OFF, (void *)rl_r65_hook_sm_start_wrap, "appFw:sm_start_9812");
        ok_sm = (g_rl_r65_orig_sm_start != NULL) ? 1 : 0;
    }
    ok_ex = rl_r65_patch_code4(app_base + RL_R65_B5_EXIT_CMP_OFF, exp_exit, rep_exit);
    ok_ev = rl_r65_patch_code4(app_base + RL_R65_B5_EVNT_MOV_OFF, exp_evnt, rep_evnt);
    ok_j0 = rl_r65_patch_code4(app_base + RL_R67_B4_CANCEL_MOV_OFF, exp_b4c, rep_b4c);
    ok_j1 = rl_r65_patch_code4(app_base + RL_R67_B4_CONN1_MOV_OFF,  exp_b4j1, rep_b4j);
    ok_j2 = rl_r65_patch_code4(app_base + RL_R67_B4_CONN2_MOV_OFF,  exp_b4j2, rep_b4j);
    ok_sp = 1; /* W01 snprintf GOT 0x0377b0e4 已由 g4wls_hook_snprintf 接管 */
    uintptr_t exp_b5 = app_base + RL_R65_B5_ORIG_ONEVT_OFF;
    uintptr_t exp_4e = app_base + RL_R67_B4_TRUE_ORIG_ENT, exp_4v = app_base + RL_R67_B4_TRUE_ORIG_EVT;
    uint32_t cur_b5 = *(const volatile uint32_t *)(app_base + RL_R65_B5_VT_ONEVT_OFF);
    uint32_t cur_4e = *(const volatile uint32_t *)(app_base + RL_R67_B4_TRUE_VT_ENT);
    uint32_t cur_4v = *(const volatile uint32_t *)(app_base + RL_R67_B4_TRUE_VT_EVT);
    if (cur_b5 == (uint32_t)exp_b5 || cur_b5 == (uint32_t)(uintptr_t)rl_r65_hook_01b5_on_event) {
        g_rl_r65_orig_b5_onevt = (rl_r65_scr_evt_fn_t)exp_b5;
        ok_vb5 = rl_r65_put_u32(app_base + RL_R65_B5_VT_ONEVT_OFF, (uint32_t)(uintptr_t)rl_r65_hook_01b5_on_event);
    }
    if (cur_4e == (uint32_t)exp_4e || cur_4e == (uint32_t)(uintptr_t)rl_r67_hook_b4_true_on_enter) {
        g_rl_r67_orig_b4_ent = (rl_r67_ent_fn_t)exp_4e;
        ok_b4e = rl_r65_put_u32(app_base + RL_R67_B4_TRUE_VT_ENT, (uint32_t)(uintptr_t)rl_r67_hook_b4_true_on_enter);
    }
    if (cur_4v == (uint32_t)exp_4v || cur_4v == (uint32_t)(uintptr_t)rl_r67_hook_b4_true_on_event) {
        g_rl_r67_orig_b4_evt = (rl_r67_evt_fn_t)exp_4v;
        ok_b4v = rl_r65_put_u32(app_base + RL_R67_B4_TRUE_VT_EVT, (uint32_t)(uintptr_t)rl_r67_hook_b4_true_on_event);
    }
    uintptr_t exp_4x = app_base + RL_R67_B4_TRUE_ORIG_EXT;
    uint32_t  cur_4x = *(const volatile uint32_t *)(app_base + RL_R67_B4_TRUE_VT_EXT);
    if (cur_4x == (uint32_t)exp_4x || cur_4x == (uint32_t)(uintptr_t)rl_r67_hook_b4_true_on_exit) {
        g_rl_r67_orig_b4_ext = (rl_r67_ext_fn_t)exp_4x;
        (void)rl_r65_put_u32(app_base + RL_R67_B4_TRUE_VT_EXT, (uint32_t)(uintptr_t)rl_r67_hook_b4_true_on_exit);
    }
    ok_rm = 1; /* StartRemocon hook 已由 g4wls_hook_start_remocon 接管 */
    logf_("RL_R65_SM_REMOTE_INIT: r68=1 sm=%d rm=%d ex=%d ev=%d sp=%d vb5=%d vb4=(%d,%d) jmp=(%d,%d,%d)",
          ok_sm, ok_rm, ok_ex, ok_ev, ok_sp, ok_vb5, ok_b4e, ok_b4v, ok_j0, ok_j1, ok_j2);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R65_SM_REMOTE_H */
