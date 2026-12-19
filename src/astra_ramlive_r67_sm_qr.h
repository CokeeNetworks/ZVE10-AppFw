#ifndef ASTRA_RAMLIVE_R67_SM_QR_H
#define ASTRA_RAMLIVE_R67_SM_QR_H

/*
 * astra_ramlive_r67_sm_qr.h —— R72 原厂 W01 二维码、0x02b1da70 SSDP 广播修复与退出清理闭环
 *
 * 这段代码证明什么：
 *   1. 挂钩 appFw.so 的 snprintf GOT 槽 (0x0377b0e4)，在 fmt 为 "W01:S:%s;P:%s;C:%s;M:%s;" 时按 Gen4
 *      原厂规范输出 4 位短码 S、转义密码 P、C="ZV-E10" 与 12 位大写 MAC，保留界面完整 SSID 显示；
 *   2. 经 appFw.so (0x0289bff0..0x0289c244) 与 Gen4 libInfraRemote.so (0x00688ee4 vs 0x006891a8) 反汇编实证：
 *      手机连上 Wi-Fi 后 sequence_connected_smartphone_pc_remote::run 走 [r4+0xfc]==0 分支并在 0x0289c168
 *      调用 0x02b1da70 (StartRemoconAndAvoidAdvertise, cmd=0x101c)，使四代置 m_bNeedAvoidAdvertisement=1
 *      抑制 UPnP SSDP ScalarWebAPI 广播，导致 Imaging Edge Mobile 弹窗「启动该功能失败」；
 *      同时挂钩 0x02b1da4c 与 0x02b1da70，将真实网卡 (fixed[23]==0) 调用统一归一化 (+0x0c=1,+0x14=0) 并转交
 *      0x02b1da4c (StartRemocon, cmd=0x101a)，开启 SSDP ScalarWebAPI 发现服务；
 *   3. 挂钩 0x01b4::onExit (0x0371ffbc)，在未连接退出二维码页时确保复位临时标志并防回放锁冲突。
 */

#ifdef ZVE10_RAMLIVE

#include <dlfcn.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <unistd.h>

#define RL_R67_GOT_SNPRINTF_OFF   0x0377b0e4u
#define RL_R67_B4_TRUE_VT_ENT     0x0371ffb8u
#define RL_R67_B4_TRUE_ORIG_ENT   0x01a7fee1u
#define RL_R67_B4_TRUE_VT_EXT     0x0371ffbcu
#define RL_R67_B4_TRUE_ORIG_EXT   0x01a7fc1du
#define RL_R67_B4_TRUE_VT_EVT     0x0371fffcu
#define RL_R67_B4_TRUE_ORIG_EVT   0x01a7ff35u
#define RL_R67_B4_CANCEL_MOV_OFF  0x01a7fde4u
#define RL_R67_B4_CONN1_MOV_OFF   0x01a7ffc6u
#define RL_R67_B4_CONN2_MOV_OFF   0x01a7ffe0u
#define RL_R68_START_REMOCON_OFF  0x02b1da4cu
#define RL_R72_AVOID_REMOCON_OFF  0x02b1da70u

typedef int  (*rl_r67_ns_mac_fn_t)(char *out18);
typedef int  (*rl_r68_ns_if_fn_t)(char *out16);
typedef void (*rl_r67_ent_fn_t)(void *self, void *prev_scr);
typedef void (*rl_r67_ext_fn_t)(void *self, const uint32_t *next_scr);
typedef int  (*rl_r67_evt_fn_t)(void *self, const uint32_t *evt);
typedef void (*rl_r67_ctrl_fn_t)(void *ctrl_wrap);
typedef void (*rl_r68_remocon_fn_t)(const void *arg, uint32_t *out_err);
typedef void (*rl_r67_chg_scr_fn_t)(void *self, const uint32_t *dst, const uint32_t *p2, const uint32_t *p3);

static uintptr_t           g_rl_r67_app_base       = 0u;
static rl_r67_ent_fn_t     g_rl_r67_orig_b4_ent    = NULL;
static rl_r67_ext_fn_t     g_rl_r67_orig_b4_ext    = NULL;
static rl_r67_evt_fn_t     g_rl_r67_orig_b4_evt    = NULL;
static rl_r68_remocon_fn_t g_rl_r68_orig_remocon   = NULL;
static rl_r68_remocon_fn_t g_rl_r72_orig_avoid     = NULL;
static volatile uint32_t   g_rl_r67_qr_log_cnt     = 0u;
static volatile uint32_t   g_rl_r72_forced_g1      = 0u;
static volatile uint32_t   g_rl_r72_forced_g3      = 0u;
static char                g_rl_r67_cached_mac[18] = { 0 };

static void rl_r67_resolve_wifi_mac(uintptr_t base, char out_colon[18], char out_hex12[13])
{
    out_colon[0] = '\0'; out_hex12[0] = '\0';
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        static const char *const k_ifs[3] = { "p2p0", "p2p-p2p0-0", "wlan0" };
        for (int k = 0; k < 3 && out_colon[0] == '\0'; ++k) {
            struct ifreq ifr;
            memset(&ifr, 0, sizeof(ifr)); strncpy(ifr.ifr_name, k_ifs[k], 15u);
            if (ioctl(fd, 0x8927, &ifr) == 0) {
                const uint8_t *m = (const uint8_t *)ifr.ifr_hwaddr.sa_data;
                if ((m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) != 0u)
                    snprintf(out_colon, 18u, "%.2X:%.2X:%.2X:%.2X:%.2X:%.2X", m[0], m[1], m[2], m[3], m[4], m[5]);
            }
        }
        close(fd);
    }
    if (out_colon[0] == '\0') {
        rl_r67_ns_mac_fn_t fn = (rl_r67_ns_mac_fn_t)dlsym(RTLD_DEFAULT, "NsMiscGetMacAddressStr");
        char tmp[20] = { 0 };
        if (fn && fn(tmp) == 0 && tmp[0] != '\0') { memcpy(out_colon, tmp, 17u); out_colon[17] = '\0'; }
    }
    if (out_colon[0] == '\0' && g_rl_r67_cached_mac[0] != '\0') memcpy(out_colon, g_rl_r67_cached_mac, 18u);
    if (out_colon[0] != '\0') {
        memcpy(g_rl_r67_cached_mac, out_colon, 18u);
        if (base && ((char *)(base + 0x07431a04u))[0] == '\0') memcpy((char *)(base + 0x07431a04u), out_colon, 18u);
    }
    size_t j = 0u;
    for (size_t i = 0u; out_colon[i] != '\0' && j < 12u; ++i) {
        char c = out_colon[i];
        if (c != ':') out_hex12[j++] = (c >= 'a' && c <= 'f') ? (char)(c - 32) : c;
    }
    out_hex12[j] = '\0';
}

static void rl_r67_extract_s4(const char *raw_ssid, char s4[8])
{
    memset(s4, 0, 8u);
    if (!raw_ssid || raw_ssid[0] == '\0') return;
    const char *p = (strncmp(raw_ssid, "DIRECT-", 7u) == 0) ? (raw_ssid + 7u) : raw_ssid;
    size_t j = 0u;
    while (p[j] != '\0' && p[j] != ':' && j < 4u) { s4[j] = p[j]; ++j; }
    s4[j] = '\0';
}

static void rl_r67_escape_w01(const char *src, char *dst, size_t cap)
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

static int rl_r67_hook_snprintf(char *buf, size_t sz, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    if (!fmt || fmt[0] != 'W' || fmt[1] != '0' || fmt[2] != '1' || fmt[3] != ':' ||
        strcmp(fmt, "W01:S:%s;P:%s;C:%s;M:%s;") != 0) {
        int rc = vsnprintf(buf, sz, fmt, ap); va_end(ap); return rc;
    }
    const char *s_in = va_arg(ap, const char *), *p_in = va_arg(ap, const char *);
    const char *c_in = va_arg(ap, const char *), *m_in = va_arg(ap, const char *);
    va_end(ap); (void)c_in;

    uintptr_t base = g_rl_r67_app_base;
    if ((!s_in || s_in[0] == '\0') && base) s_in = (const char *)(base + 0x0742cfb8u);
    if ((!p_in || p_in[0] == '\0') && base) p_in = (const char *)(base + 0x0742cffbu);
    if (!s_in || s_in[0] == '\0') { if (buf && sz > 0u) buf[0] = '\0'; return 0; }

    char s4[8], s_esc[16], p_esc[136], mac_col[18], mac12[13];
    rl_r67_extract_s4(s_in, s4);
    rl_r67_escape_w01(s4, s_esc, sizeof(s_esc));
    rl_r67_escape_w01(p_in, p_esc, sizeof(p_esc));
    rl_r67_resolve_wifi_mac(base, mac_col, mac12);
    if (mac12[0] == '\0' && m_in && m_in[0] != '\0') { strncpy(mac12, m_in, 12u); mac12[12] = '\0'; }
    int rc = snprintf(buf, sz, "W01:S:%s;P:%s;C:%s;M:%s;", s_esc, p_esc, "ZV-E10", mac12);
    uint32_t n = __sync_add_and_fetch(&g_rl_r67_qr_log_cnt, 1u);
    if (n <= 24u) logf_("RL_R67_W01_QR #%u: S='%s' (raw='%s') pwd_len=%u M='%s' len=%d",
                        n, s_esc, s_in, (unsigned)strlen(p_esc), mac12, rc);
    return rc;
}

static void rl_r67_hook_b4_true_on_enter(void *self, void *prev_scr)
{
    uintptr_t base = g_rl_r67_app_base;
    char mac_col[18], mac12[13];
    if (base) rl_r67_resolve_wifi_mac(base, mac_col, mac12);
    if (g_rl_r67_orig_b4_ent) g_rl_r67_orig_b4_ent(self, prev_scr);
    if (base) {
        uint32_t c[2] = { 0u, 0u };
        ((rl_r67_ctrl_fn_t)(base + 0x01c7e69du))(c);
        ((rl_r67_ctrl_fn_t)(base + 0x01c85bcfu))(c);
        ((rl_r67_ctrl_fn_t)(base + 0x01c7e6adu))(c);
        logf_("RL_R67_QR_ENTER: armed_1f46=1 ssid='%.32s' mac='%s'",
              (const char *)(base + 0x0742cfb8u), (const char *)(base + 0x07431a04u));
    }
}

static void rl_r67_hook_b4_true_on_exit(void *self, const uint32_t *next_scr)
{
    uint8_t connected = self ? *((const volatile uint8_t *)self + 0x8ecau) : 0u;
    uint32_t nxt = next_scr ? *next_scr : 0u;
    if (g_rl_r67_orig_b4_ext) g_rl_r67_orig_b4_ext(self, next_scr);
    uintptr_t base = g_rl_r67_app_base;
    if (base && !connected && nxt != 0x0206u) {
        if (__atomic_exchange_n(&g_rl_r72_forced_g1, 0u, __ATOMIC_ACQ_REL)) *(volatile uint32_t *)(base + 0x0747e7e8u) = 0u;
        if (__atomic_exchange_n(&g_rl_r72_forced_g3, 0u, __ATOMIC_ACQ_REL)) *(volatile uint32_t *)(base + 0x07432420u) = 0u;
        logf_("RL_R72_QR_EXIT_CLEAN: next_scr=0x%x (unconnected P2P flags cleared)", nxt);
    }
}

static int rl_r67_hook_b4_true_on_event(void *self, const uint32_t *evt)
{
    uintptr_t base = g_rl_r67_app_base;
    if (base && self && evt &&
        (evt[2] == 0x0100006bu || evt[2] == 0x010000ebu || evt[2] == 0x01000071u || evt[2] == 0x0100006du)) {
        *((volatile uint8_t *)self + 0x8ecau) = 1u;
        uint32_t dst = 0x000002ecu, non1 = 0x000003f6u, non2 = 0x000003f6u;
        logf_("RL_R67_QR_CONNECTED: evt=0x%08x -> 0x02ec (LiveView)", evt[2]);
        ((rl_r67_chg_scr_fn_t)(base + 0x01a7fc75u))(self, &dst, &non1, &non2);
        return 1;
    }
    return g_rl_r67_orig_b4_evt ? g_rl_r67_orig_b4_evt(self, evt) : 1;
}

static int rl_r68_resolve_p2p_if_ip(char out_if[16], char out_ip[16], int tries)
{
    memset(out_if, 0, 16u); memset(out_ip, 0, 16u);
    rl_r68_ns_if_fn_t ns_fn = (rl_r68_ns_if_fn_t)dlsym(RTLD_DEFAULT, "NsMiscGetInterfaceName");
    char ns_if[20] = { 0 };
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { memcpy(out_if, "wlan0", 6u); return 0; }
    for (int t = 0; t < tries; ++t) {
        struct ifreq devs[12]; struct ifconf ifc;
        memset(devs, 0, sizeof(devs)); ifc.ifc_len = (int)sizeof(devs); ifc.ifc_req = devs;
        if (ioctl(fd, 0x8912, &ifc) == 0) {
            int cnt = ifc.ifc_len / (int)sizeof(struct ifreq), pick = -1;
            for (int i = 0; i < cnt; ++i) {
                const uint8_t *ip = (const uint8_t *)&devs[i].ifr_addr.sa_data[2];
                if ((ip[0] | ip[1] | ip[2] | ip[3]) == 0u || ip[0] == 127u) continue;
                if (strncmp(devs[i].ifr_name, "p2p", 3u) == 0) { pick = i; break; }
                if (pick < 0) pick = i;
            }
            if (pick >= 0) {
                const uint8_t *ip = (const uint8_t *)&devs[pick].ifr_addr.sa_data[2];
                strncpy(out_if, devs[pick].ifr_name, 15u);
                snprintf(out_ip, 16u, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
                close(fd); return 1;
            }
        }
        memset(ns_if, 0, sizeof(ns_if));
        if (ns_fn && ns_fn(ns_if) == 0 && ns_if[0] != '\0' && strcmp(ns_if, "lo") != 0) {
            struct ifreq ifr; memset(&ifr, 0, sizeof(ifr)); strncpy(ifr.ifr_name, ns_if, 15u);
            if (ioctl(fd, 0x8915, &ifr) == 0) {
                const uint8_t *ip = (const uint8_t *)&ifr.ifr_addr.sa_data[2];
                if ((ip[0] | ip[1] | ip[2] | ip[3]) != 0u && ip[0] != 127u) {
                    strncpy(out_if, ns_if, 15u);
                    snprintf(out_ip, 16u, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
                    close(fd); return 1;
                }
            }
        }
        if ((t + 1) < tries) usleep(40000u);
    }
    close(fd);
    if (ns_if[0] != '\0' && strcmp(ns_if, "lo") != 0) strncpy(out_if, ns_if, 15u);
    else memcpy(out_if, "wlan0", 6u);
    return 0;
}

static void rl_r72_dispatch_remocon_common(const void *arg, uint32_t *out_err, int was_avoid)
{
    rl_r68_remocon_fn_t orig_lo = was_avoid ? g_rl_r72_orig_avoid : g_rl_r68_orig_remocon;
    if (!arg || !g_rl_r68_orig_remocon) { if (orig_lo) orig_lo(arg, out_err); return; }
    uint32_t fixed_u32[7];
    memcpy(fixed_u32, arg, 28u);
    uint8_t *fixed = (uint8_t *)fixed_u32;
    if (fixed[23] != 0u) { if (orig_lo) orig_lo(arg, out_err); return; }
    char ifbuf[16], ipbuf[16], mac_col[18], mac12[13];
    int has_ip = rl_r68_resolve_p2p_if_ip(ifbuf, ipbuf, 25);
    rl_r67_resolve_wifi_mac(g_rl_r67_app_base, mac_col, mac12);
    const char *cur_if = *(const char *const *)(fixed + 0), *cur_mac = *(const char *const *)(fixed + 4);
    if (has_ip || fixed[22] != 0u || !cur_if || cur_if[0] == '\0' || strcmp(cur_if, "lo") == 0) *(const char **)(fixed + 0) = ifbuf;
    if (mac_col[0] != '\0') *(const char **)(fixed + 4) = mac_col;
    else if (!cur_mac || cur_mac[0] == '\0') *(const char **)(fixed + 4) = mac_col;
    if (was_avoid) { fixed_u32[3] = 1u; fixed[0x14u] = 0u; }
    fixed[22] = 0u; fixed[23] = 0u;
    g_rl_r68_orig_remocon(fixed_u32, out_err);
    logf_("RL_R72_START_REMOCON(avoid=%d->ssdp_on): if='%s' ip='%s'(ok=%d) mac='%s' -> err=0x%x",
          was_avoid, *(const char *const *)(fixed + 0), ipbuf, has_ip, *(const char *const *)(fixed + 4), out_err ? *out_err : 0u);
}

static __attribute__((noinline)) void rl_r68_hook_start_remocon(const void *arg, uint32_t *out_err) { rl_r72_dispatch_remocon_common(arg, out_err, 0); }
static __attribute__((noinline)) void rl_r72_hook_avoid_remocon(const void *arg, uint32_t *out_err) { rl_r72_dispatch_remocon_common(arg, out_err, 1); }

static inline int rl_r68_install_remocon_hook(uintptr_t app_base)
{
    static const uint8_t sig_remocon8[8] = { 0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u };
    if (!app_base || memcmp((const void *)(app_base + RL_R68_START_REMOCON_OFF), sig_remocon8, 8u) != 0) return 0;
    g_rl_r68_orig_remocon = (rl_r68_remocon_fn_t)make_thumb_trampoline_8(
        app_base + RL_R68_START_REMOCON_OFF, (void *)rl_r68_hook_start_remocon, "appFw:start_remocon_02b1da4c");
    if (memcmp((const void *)(app_base + RL_R72_AVOID_REMOCON_OFF), sig_remocon8, 8u) == 0)
        g_rl_r72_orig_avoid = (rl_r68_remocon_fn_t)make_thumb_trampoline_8(
            app_base + RL_R72_AVOID_REMOCON_OFF, (void *)rl_r72_hook_avoid_remocon, "appFw:avoid_remocon_02b1da70");
    return (g_rl_r68_orig_remocon != NULL && g_rl_r72_orig_avoid != NULL) ? 2 : (g_rl_r68_orig_remocon != NULL ? 1 : 0);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R67_SM_QR_H */
