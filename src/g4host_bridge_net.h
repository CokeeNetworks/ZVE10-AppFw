#ifndef G4HOST_BRIDGE_NET_H
#define G4HOST_BRIDGE_NET_H

/* =========================================================================
 * g4host_bridge_net.h —— Sony ZV-E10 (Gen 4) 宿主移植 Gen 5 ASTRA
 * 模块 9：Creators' App / Wi-Fi Direct GOConnectionManager MAC/BSSID 桥接层
 *
 * 根因与架构说明：
 *   1. 四代 ZV-E10 原厂已启动 libInfraBluetoothLowEnergy.so、libInfraRemote.so、
 *      libGOConnectionManager.so、libNetCommon.so、libqrencode.so；
 *   2. appFw.so 在 .rel.plt 中导入的 GCM_::GOConnectionManager::GetMacAddress(char*, uint)
 *      (GOT 0x0377ac88) 与 GetBSSID() (GOT 0x0377ae48) 在四代旧版库中缺失，原先由
 *      libObjShim.S 统一返回 0：导致 MAC 缓冲区未被填充、GetBSSID() 返回 NULL，
 *      进而在 Wi-Fi Direct / 二维码扫码 / Creators' App 握手阶段失效或空指针崩溃；
 *   3. 本模块挂钩上述两个 GOT 槽位，优先通过四代 GOConnectionManager::GetInterfaceName()
 *      与 Linux SIOCGIFHWADDR / sysfs 读取真实无线网卡 MAC（"XX:XX:XX:XX:XX:XX"），
 *      兜底返回合法本地管理 MAC（"02:00:00:00:00:00"），确保 GetBSSID() 恒非 NULL。
 *   4. 严格仅使用 GLIBC_2.4 POSIX 符号，禁止 __thread / PT_TLS。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <pthread.h>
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

static void logf_(const char *fmt, ...);

/* appFw.so .rel.plt 已核实的 GOConnectionManager 缺失符号 GOT 偏移 */
#define G4NET_APPFW_GOT_GCM_GET_MAC   0x0377ac88u /* _ZN4GCM_19GOConnectionManager13GetMacAddressEPcj */
#define G4NET_APPFW_GOT_GCM_GET_BSSID 0x0377ae48u /* _ZN4GCM_19GOConnectionManager8GetBSSIDEv */
#define G4NET_SYM_GCM_GET_IFNAME      "_ZN4GCM_19GOConnectionManager16GetInterfaceNameEPcj"
#define G4NET_FALLBACK_MAC            "02:00:00:00:00:00"

typedef void (*g4net_got_hook_cb_t)(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label);
typedef int  (*g4net_mac_provider_fn_t)(void *gcm_this, char out_mac[18]);
typedef int  (*g4net_gcm_get_ifname_fn_t)(void *this_ptr, char *buf, uint32_t len);

static g4net_got_hook_cb_t     g4net_custom_got_hook_cb  = NULL;
static g4net_mac_provider_fn_t g4net_custom_mac_provider = NULL;
static g4net_gcm_get_ifname_fn_t g4net_orig_gcm_get_ifname = NULL;

static pthread_mutex_t g4net_bssid_mu = PTHREAD_MUTEX_INITIALIZER;
static char            g4net_bssid_buf[32] = G4NET_FALLBACK_MAC;
static volatile uint32_t g4net_mac_call_cnt = 0u;
static volatile uint32_t g4net_bssid_call_cnt = 0u;

static inline char g4net_hex_upper(uint8_t nibble)
{
    nibble &= 0x0fu;
    return (nibble < 10u) ? (char)('0' + nibble) : (char)('A' + (nibble - 10u));
}

static inline int g4net_hex_val(char c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(10 + (c - 'a'));
    if (c >= 'A' && c <= 'F') return (int)(10 + (c - 'A'));
    return -1;
}

static inline void g4net_format_mac_bytes(const uint8_t mac[6], char out[18])
{
    if (out == NULL) return;
    if (mac == NULL) {
        memcpy(out, G4NET_FALLBACK_MAC, 18u);
        return;
    }
    for (int i = 0; i < 6; i++) {
        out[i * 3 + 0] = g4net_hex_upper((uint8_t)(mac[i] >> 4));
        out[i * 3 + 1] = g4net_hex_upper((uint8_t)(mac[i] & 0x0fu));
        out[i * 3 + 2] = (i < 5) ? ':' : '\0';
    }
}

static inline int g4net_is_all_zero_mac(const uint8_t mac[6])
{
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0u) return 0;
    }
    return 1;
}

static inline int g4net_parse_mac_str(const char *s, char out[18])
{
    if (!s || !out) return 0;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;

    uint8_t mac[6];
    for (int i = 0; i < 6; i++) {
        int hi = g4net_hex_val(s[0]);
        int lo = g4net_hex_val(s[1]);
        if (hi < 0 || lo < 0) return 0;
        mac[i] = (uint8_t)((hi << 4) | lo);
        s += 2;
        if (i < 5) {
            if (*s != ':' && *s != '-') return 0;
            s++;
        }
    }
    if (*s != '\0' && *s != '\n' && *s != '\r' && *s != ' ' && *s != '\t') {
        return 0;
    }
    if (g4net_is_all_zero_mac(mac)) {
        return 0;
    }
    g4net_format_mac_bytes(mac, out);
    return 1;
}

static inline int g4net_query_iface_mac_sysfs(const char *ifname, char out[18])
{
    if (!ifname || !*ifname || !out) return 0;
    char path[128];
    int n = snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifname);
    if (n <= 0 || (size_t)n >= sizeof(path)) return 0;

    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    char buf[48];
    ssize_t rd = read(fd, buf, sizeof(buf) - 1u);
    close(fd);
    if (rd <= 0) return 0;
    buf[rd] = '\0';
    return g4net_parse_mac_str(buf, out);
}

static inline int g4net_query_iface_mac(const char *ifname, char out[18])
{
    if (!ifname || !*ifname || !out) return 0;

#if !defined(_WIN32)
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock >= 0) {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        size_t len = strlen(ifname);
        if (len >= sizeof(ifr.ifr_name)) len = sizeof(ifr.ifr_name) - 1u;
        memcpy(ifr.ifr_name, ifname, len);
        ifr.ifr_name[len] = '\0';
        if (ioctl(sock, SIOCGIFHWADDR, &ifr) == 0) {
            uint8_t mac[6];
            memcpy(mac, ifr.ifr_hwaddr.sa_data, 6u);
            close(sock);
            if (!g4net_is_all_zero_mac(mac)) {
                g4net_format_mac_bytes(mac, out);
                return 1;
            }
        } else {
            close(sock);
        }
    }
#endif

    return g4net_query_iface_mac_sysfs(ifname, out);
}

static inline int g4net_format_valid_mac6(const uint8_t mac[6], char out[18])
{
    if (!mac || !out || g4net_is_all_zero_mac(mac)) {
        return 0;
    }
    g4net_format_mac_bytes(mac, out);
    return 1;
}

static inline int g4net_read_factory_wifi_mac(char out[18])
{
    if (!out) return 0;
    if (g4net_custom_mac_provider != NULL || g4net_custom_got_hook_cb != NULL) {
        return 0;
    }
    typedef int (*g4net_wifi_mac_str_fn_t)(char *buf, uint32_t len);
    typedef int (*g4net_backup_read2_fn_t)(uint32_t id, void *buf);

    void *h_wlan = dlopen("libWlanControlCommon.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_wlan != NULL) {
        const uint8_t *sym_mac = (const uint8_t *)dlsym(h_wlan, "mac_addr");
        if (g4net_format_valid_mac6(sym_mac, out)) {
            dlclose(h_wlan);
            return 1;
        }
        dlclose(h_wlan);
    }

    void *h_nc = dlopen("libNetCommon.so", RTLD_NOLOAD | RTLD_LAZY);
#ifdef __arm__
    int loaded_nc = 0;
    if (h_nc == NULL) {
        h_nc = dlopen("/usr/lib/libNetCommon.so", RTLD_LAZY | RTLD_GLOBAL);
        loaded_nc = (h_nc != NULL);
    }
#endif
    if (h_nc != NULL) {
        g4net_wifi_mac_str_fn_t fn = (g4net_wifi_mac_str_fn_t)dlsym(
            h_nc, "_ZN17NetCommonLibrary_14DeviceDescUtil20GetMacAddressWifiStrEPcj");
        if (fn != NULL) {
            char tmp[32];
            memset(tmp, 0, sizeof(tmp));
            if (fn(tmp, (uint32_t)sizeof(tmp)) == 0 && g4net_parse_mac_str(tmp, out)) {
#ifdef __arm__
                if (!loaded_nc) dlclose(h_nc);
#else
                dlclose(h_nc);
#endif
                return 1;
            }
        }
#ifdef __arm__
        if (!loaded_nc) dlclose(h_nc);
#else
        dlclose(h_nc);
#endif
    }

    void *h_bk = dlopen("libbackup.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_bk != NULL) {
        g4net_backup_read2_fn_t bk_read = (g4net_backup_read2_fn_t)dlsym(h_bk, "Backup_read");
        if (bk_read != NULL) {
            uint8_t m[8];
            memset(m, 0, sizeof(m));
            if (bk_read(0x00a50000u, m) >= 6 && g4net_format_valid_mac6(m, out)) {
                dlclose(h_bk);
                return 1;
            }
        }
        dlclose(h_bk);
    }
    return 0;
}

static inline void g4net_resolve_active_wifi_mac(void *gcm_this, char out[18])
{
    if (!out) return;

    if (g4net_custom_mac_provider != NULL) {
        char custom[18];
        memset(custom, 0, sizeof(custom));
        if (g4net_custom_mac_provider(gcm_this, custom) != 0 &&
            g4net_parse_mac_str(custom, out)) {
            return;
        }
    }

    if (gcm_this != NULL && g4net_orig_gcm_get_ifname != NULL) {
        char ifname[32];
        memset(ifname, 0, sizeof(ifname));
        if (g4net_orig_gcm_get_ifname(gcm_this, ifname, (uint32_t)sizeof(ifname)) != 0 &&
            ifname[0] != '\0' &&
            g4net_query_iface_mac(ifname, out)) {
            return;
        }
    }

    static const char * const k_ifaces[5] = { "p2p0", "wlan0", "wl0", "ra0", "eth0" };
    for (size_t i = 0u; i < sizeof(k_ifaces) / sizeof(k_ifaces[0]); i++) {
        if (g4net_query_iface_mac(k_ifaces[i], out)) {
            return;
        }
    }

    if (g4net_read_factory_wifi_mac(out)) {
        return;
    }

    memcpy(out, G4NET_FALLBACK_MAC, 18u);
}

static int g4net_hook_gcm_get_mac_address(void *this_ptr, char *buf, uint32_t len)
{
    if (!buf || len == 0u) {
        return 0;
    }
    char mac[18];
    g4net_resolve_active_wifi_mac(this_ptr, mac);
    size_t cpy = strlen(mac);
    if (cpy >= (size_t)len) {
        cpy = (size_t)len - 1u;
    }
    memcpy(buf, mac, cpy);
    buf[cpy] = '\0';

    uint32_t cnt = __atomic_add_fetch(&g4net_mac_call_cnt, 1u, __ATOMIC_RELAXED);
    if (cnt <= 8u) {
        logf_("G4_NET: GOConnectionManager::GetMacAddress -> '%s' (len=%u #%u)",
              buf, (unsigned)len, cnt);
    }
    return 1;
}

static const char *g4net_hook_gcm_get_bssid(void *this_ptr)
{
    char mac[18];
    g4net_resolve_active_wifi_mac(this_ptr, mac);

    pthread_mutex_lock(&g4net_bssid_mu);
    memcpy(g4net_bssid_buf, mac, 18u);
    g4net_bssid_buf[18] = '\0';
    pthread_mutex_unlock(&g4net_bssid_mu);

    uint32_t cnt = __atomic_add_fetch(&g4net_bssid_call_cnt, 1u, __ATOMIC_RELAXED);
    if (cnt <= 8u) {
        logf_("G4_NET: GOConnectionManager::GetBSSID -> '%s' (#%u)", mac, cnt);
    }
    return g4net_bssid_buf;
}

static inline void g4net_reset_state_for_test(void)
{
    g4net_custom_got_hook_cb = NULL;
    g4net_custom_mac_provider = NULL;
    g4net_orig_gcm_get_ifname = NULL;
    __atomic_store_n(&g4net_mac_call_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4net_bssid_call_cnt, 0u, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g4net_bssid_mu);
    memcpy(g4net_bssid_buf, G4NET_FALLBACK_MAC, 18u);
    pthread_mutex_unlock(&g4net_bssid_mu);
}

static inline void g4net_apply_got_slot(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    if (!mod_base || !new_fn) {
        return;
    }
    if (g4net_custom_got_hook_cb != NULL) {
        g4net_custom_got_hook_cb(mod_base, got_off, new_fn, label);
        return;
    }
    uintptr_t slot = mod_base + got_off;
    uintptr_t page = slot & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4_NET_WARN: mprotect GOT %s (0x%lx) 失败 errno=%d",
              label ? label : "?", (unsigned long)slot, errno);
        return;
    }
    *(void **)slot = new_fn;
}

static inline void g4net_install_hooks(uintptr_t app_base)
{
    if (app_base == 0u) {
        return;
    }

    if (g4net_custom_got_hook_cb == NULL && g4net_orig_gcm_get_ifname == NULL) {
        void *h_gcm = dlopen("libGOConnectionManager.so", RTLD_NOLOAD | RTLD_LAZY);
        if (h_gcm != NULL) {
            g4net_orig_gcm_get_ifname = (g4net_gcm_get_ifname_fn_t)dlsym(h_gcm, G4NET_SYM_GCM_GET_IFNAME);
            dlclose(h_gcm);
        }
    }

    g4net_apply_got_slot(app_base, G4NET_APPFW_GOT_GCM_GET_MAC,
                         (void *)g4net_hook_gcm_get_mac_address,
                         "appFw.so GOT[GOConnectionManager::GetMacAddress]");
    g4net_apply_got_slot(app_base, G4NET_APPFW_GOT_GCM_GET_BSSID,
                         (void *)g4net_hook_gcm_get_bssid,
                         "appFw.so GOT[GOConnectionManager::GetBSSID]");

    logf_("G4_NET: Creators' App / GOConnectionManager MAC+BSSID 桥接就绪 (app=%p ifname_fn=%p)",
          (void *)app_base, (void *)g4net_orig_gcm_get_ifname);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_NET_H */
