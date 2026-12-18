/**
 * @file g4host_bridge_pwrsave.h
 * @brief VDF/CondVar 端口自愈、回放 SDF 绿边与防死等修复、回放退取景防黑屏
 *
 * 核心机制：
 *   1. SDF (QID 0x0056000f) cid=0x2000 mid=1..5 跨代协议清洗：修正 ack/cmp ID、mid=3 resizeAreaSelect
 *      与 YUV 纯黑边 (0x00,0x80,0x80)，消除回放绿边/旋转压扁；
 *   2. DataflowInfraReceiver::ReceiveASync / ReceiveASyncEx (GOT 0x0377ad48/0x0377b534) 在活跃 SDF
 *      接收线程上将无限等待 (-1) 封顶至 350ms，并给 mpr_evt_iter_deref (+0x02b81384) 补空事件兜底；
 *   3. libOb5:CondVar::wait_timed (+0x0011fff0) 改 120ms 超时 + 按 LR 自愈 stdosd_mute/vdf_port_wait/vdf_aux_5c；
 *      GRM_fbrmCheckUpdateFinished 连续忙等 >=180ms 自动触发 VDF port CAS 自愈；
 *   4. vdf_set_yuv_mute (+0x02b2cae0) & vdf_set_path (+0x02b2c68c)：解除 .bss 初始 0 误跳过 unmute，
 *      并在回放(4)切回取景(2/3)时强制重建 VDF EE 路径防黑屏。
 */

#ifndef G4HOST_BRIDGE_PWRSAVE_H
#define G4HOST_BRIDGE_PWRSAVE_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G4PWR_APPFW_OFF_SDF_IPC_TX        0x02b3a0acu
#define G4PWR_APPFW_OFF_SDF_IPC_RX        0x02b3a24cu
#define G4PWR_APPFW_OFF_SDF_IPC_RX_EX     0x02b3a3a8u
#define G4PWR_APPFW_OFF_MPR_ITER_DEREF    0x02b81384u
#define G4PWR_APPFW_OFF_VDF_YUV_MUTE      0x02b2cae0u
#define G4PWR_APPFW_OFF_VDF_SET_PATH      0x02b2c68cu
#define G4PWR_APPFW_OFF_YUV_MUTE_STATE    0x082b4290u
#define G4PWR_APPFW_OFF_VDF_PATH_STATE    0x082b42a8u
#define G4PWR_APPFW_GOT_DFI_RECV          0x0377ad48u
#define G4PWR_APPFW_GOT_DFI_RECV_EX       0x0377b534u
#define G4PWR_OB5_OFF_COND_WAIT_TIMED     0x0011fff0u
#define G4PWR_SDF_RECV_TMO_CAP_MS         350u
#define G4PWR_GRM_BUSY_HEAL_MS            180ULL

typedef int  (*g5_sdf_ipc_tx_fn_t)(const void *payload, uint32_t size, uint32_t reply_qid, uint32_t dst_qid, uint32_t flag);
typedef int  (*g5_sdf_ipc_rx_fn_t)(void *out_buf, uint32_t size, uint32_t reply_qid);
typedef int  (*g4pwr_dfi_recv_fn_t)(void *self, uint32_t qid, void *msg, uint32_t tmo);
typedef void (*g4pwr_vdf_yuv_mute_fn_t)(const uint8_t *in_6b, uint32_t *out_err);
typedef void (*g4pwr_vdf_set_path_fn_t)(const uint32_t *in_3u32, uint32_t *out_err);

static uintptr_t               g4pwr_app_base          = 0u;
static uintptr_t               g4pwr_ob5_base          = 0u;
static g5_sdf_ipc_tx_fn_t      g_orig_sdf_ipc_tx       = NULL;
static g5_sdf_ipc_rx_fn_t      g_orig_sdf_ipc_rx       = NULL;
static g5_sdf_ipc_rx_fn_t      g4pwr_orig_sdf_ipc_rx_ex = NULL;
static g4pwr_dfi_recv_fn_t     g4pwr_orig_dfi_recv     = NULL;
static g4pwr_dfi_recv_fn_t     g4pwr_orig_dfi_recv_ex  = NULL;
static g4pwr_vdf_yuv_mute_fn_t g4pwr_orig_yuv_mute     = NULL;
static g4pwr_vdf_set_path_fn_t g4pwr_orig_vdf_path     = NULL;

static void *volatile          g4pwr_last_stdosd       = NULL;
static volatile uint64_t       g4pwr_last_upd_ms       = 0ULL;
static volatile uint64_t       g4pwr_busy_since_ms     = 0ULL;
static volatile uint32_t       g_sdf_last_reply_qid    = 0u;
static volatile uint32_t       g_sdf_ipc_tx_cnt        = 0u;
static volatile uint32_t       g_sdf_ipc_rx_cnt        = 0u;
static volatile uint32_t       g4pwr_sdf_fix_cnt       = 0u;
static volatile uint32_t       g4pwr_mpr_fb_cnt        = 0u;
static volatile uint32_t       g4pwr_port_heal_cnt     = 0u;
static volatile uint32_t       g4pwr_cond_heal_cnt     = 0u;
static volatile uint32_t       g4pwr_need_ee_rebuild   = 0u;
static volatile uint32_t       g4pwr_mute_cnt          = 0u;
static volatile uint32_t       g4pwr_path_cnt          = 0u;
static volatile long           g4pwr_sdf_recv_tid      = 0;
static uint32_t                g4pwr_dummy_mpr_evt[1024];

static inline uint64_t g4pwr_mono_ms(void)
{
    struct timespec ts = { 0, 0 };
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static inline uint16_t g4pwr_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* 填充 SDF ack/cmp 消息 ID (偏移 +0x0a..+0x13) */
static inline void g4pwr_patch_sdf_ack_cmp(uint8_t *p, uint16_t ack_mid, uint16_t cmp_mid)
{
    p[0x0au] = 0x00u; p[0x0bu] = 0x00u;
    p[0x0cu] = 0x00u; p[0x0du] = 0x20u;
    p[0x0eu] = (uint8_t)(ack_mid & 0xffu); p[0x0fu] = (uint8_t)(ack_mid >> 8);
    p[0x10u] = 0x00u; p[0x11u] = 0x20u;
    p[0x12u] = (uint8_t)(cmp_mid & 0xffu); p[0x13u] = (uint8_t)(cmp_mid >> 8);
}

/**
 * @brief 跨代清洗 SDF (QID 0x0056000f) cid=0x2000 mid=1..5 请求包
 * @return 1 表示命中并生成清洗后的 out_pkt，0 表示透传原包
 */
static inline int g4pwr_sanitize_sdf_tx_pkt(
    const uint8_t *in_buf, uint32_t len, uint8_t out_pkt[0x60],
    uint16_t *out_ack, uint16_t *out_cmp)
{
    if (!in_buf || !out_pkt || len < 0x18u || len > 0x60u) {
        return 0;
    }
    uint16_t cid = g4pwr_u16le(in_buf);
    uint16_t mid = g4pwr_u16le(in_buf + 2u);
    if (cid != 0x2000u || mid < 1u || mid > 5u) {
        return 0;
    }

    memcpy(out_pkt, in_buf, len);
    uint16_t ack = 0u, cmp = 0u;
    if (mid == 5u && len == 0x58u) {
        ack = 0x8315u; cmp = 0x8316u;
        out_pkt[0x15u] = 0u;
        out_pkt[0x4au] = 0u;
    } else if (mid == 3u && len == 0x44u) {
        ack = 0x830bu; cmp = 0x830cu;
        out_pkt[0x15u] = 0u;
        if (out_pkt[0x24u] == 0u && out_pkt[0x25u] == 0u) {
            out_pkt[0x25u] = 1u;
        }
        if (out_pkt[0x30u] > 3u) {
            out_pkt[0x30u] = 0u;
        }
        out_pkt[0x31u] = out_pkt[0x31u] ? 1u : 0u;
        if ((out_pkt[0x32u] | out_pkt[0x33u] | out_pkt[0x34u]) == 0u) {
            out_pkt[0x33u] = 0x80u;
            out_pkt[0x34u] = 0x80u;
        }
    } else if (mid == 1u && len == 0x30u) {
        ack = 0x8301u; cmp = 0x8302u;
        out_pkt[0x15u] = 0u;
        if ((out_pkt[0x24u] | out_pkt[0x25u] | out_pkt[0x26u]) == 0u) {
            out_pkt[0x25u] = 0x80u;
            out_pkt[0x26u] = 0x80u;
        }
    } else if (mid == 2u && len == 0x38u) {
        ack = 0x8306u; cmp = 0x8307u;
        out_pkt[0x15u] = 0u;
    } else if (mid == 4u && len == 0x50u) {
        ack = 0x8310u; cmp = 0x8311u;
        out_pkt[0x15u] = 0u;
    } else {
        return 0;
    }

    g4pwr_patch_sdf_ack_cmp(out_pkt, ack, cmp);
    if (out_ack) *out_ack = ack;
    if (out_cmp) *out_cmp = cmp;
    return 1;
}

/* 计算 DataflowInfraReceiver::ReceiveASync(Ex) 有效超时 */
static inline uint32_t g4pwr_effective_dfi_recv_tmo(uint32_t tmo, long active_sdf_tid, long cur_tid)
{
    if (tmo == 0xffffffffu && active_sdf_tid != 0 && active_sdf_tid == cur_tid) {
        return G4PWR_SDF_RECV_TMO_CAP_MS;
    }
    return tmo;
}

/* 判定 GRM_fbrmCheckUpdateFinished 连续忙等是否达到 180ms 自愈阈值 */
static inline int g4pwr_grm_chk_should_heal(int orig_rc, uint64_t now_ms, uint64_t last_upd_ms, uint64_t *busy_since_ms)
{
    if (!busy_since_ms) {
        return 0;
    }
    if (orig_rc == 0) {
        *busy_since_ms = 0ULL;
        return 0;
    }
    uint64_t since = *busy_since_ms;
    if (since == 0ULL || (last_upd_ms > since && last_upd_ms <= now_ms)) {
        *busy_since_ms = (last_upd_ms > 0ULL && last_upd_ms <= now_ms) ? last_upd_ms : now_ms;
        return 0;
    }
    if (now_ms > since && (now_ms - since) >= G4PWR_GRM_BUSY_HEAL_MS) {
        *busy_since_ms = 0ULL;
        return 1;
    }
    return 0;
}

static inline void g4pwr_on_stdosd_upd(void *stdosd)
{
    if (stdosd) {
        __atomic_store_n(&g4pwr_last_stdosd, stdosd, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g4pwr_last_upd_ms, g4pwr_mono_ms(), __ATOMIC_RELEASE);
}

static inline void g4pwr_arm_ee_rebuild(void)
{
    __atomic_store_n(&g4pwr_need_ee_rebuild, 1u, __ATOMIC_RELEASE);
}

static inline int g4pwr_heal_vdf_port(const char *why)
{
    uintptr_t ob5 = g4pwr_ob5_base;
    if (!ob5) {
        return 0;
    }
    static const uint8_t sig_gp[8]  = { 0xf8u, 0xb5u, 0x00u, 0xafu, 0x10u, 0x4cu, 0x11u, 0x4bu };
    static const uint8_t sig_lk[8]  = { 0x80u, 0xb5u, 0x08u, 0x30u, 0x00u, 0xafu, 0xbdu, 0xe8u };
    static const uint8_t sig_ud[8]  = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x00u, 0xafu, 0x04u, 0x46u };
    static const uint8_t sig_cas[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x82u, 0xb0u, 0x04u, 0x46u };
    if (memcmp((const void *)(ob5 + 0x0011f6e0u), sig_gp, 8u) != 0) {
        return 0;
    }
    void *port = ((void *(*)(void))((ob5 + 0x0011f6e0u) | 1u))();
    if (!port) {
        return 0;
    }
    uint32_t st_pre = *(const volatile uint32_t *)((uintptr_t)port + 0x58u);
    if (st_pre == 0u) {
        return 0;
    }
    void *stdosd = __atomic_load_n(&g4pwr_last_stdosd, __ATOMIC_ACQUIRE);
    if (stdosd &&
        memcmp((const void *)(ob5 + 0x00122786u), sig_lk, 8u) == 0 &&
        memcmp((const void *)(ob5 + 0x00122964u), sig_ud, 8u) == 0) {
        ((void (*)(void *))((ob5 + 0x00122786u) | 1u))(stdosd);
        ((void (*)(void *))((ob5 + 0x00122964u) | 1u))(stdosd);
    }
    uint32_t st_mid = *(const volatile uint32_t *)((uintptr_t)port + 0x58u);
    if (st_mid != 0u && memcmp((const void *)(ob5 + 0x00125a30u), sig_cas, 8u) == 0) {
        ((void (*)(void *, uint32_t, uint32_t))((ob5 + 0x00125a30u) | 1u))(port, st_mid, 0u);
    }
    uint32_t st_post = *(const volatile uint32_t *)((uintptr_t)port + 0x58u);
    uint32_t n = __sync_add_and_fetch(&g4pwr_port_heal_cnt, 1u);
    if (n <= 32u || (n % 50u) == 0u) {
        logf_("G4PWR_VDF_PORT_HEAL #%u [%s]: port=%p stdosd=%p state=%u->%u",
              n, why ? why : "?", port, stdosd, st_pre, st_post);
    }
    return 1;
}

static inline int g4pwr_filter_grm_chk(int orig_rc)
{
    uint64_t now = g4pwr_mono_ms();
    uint64_t last_u = __atomic_load_n(&g4pwr_last_upd_ms, __ATOMIC_RELAXED);
    uint64_t since = __atomic_load_n(&g4pwr_busy_since_ms, __ATOMIC_RELAXED);
    int should_heal = g4pwr_grm_chk_should_heal(orig_rc, now, last_u, &since);
    __atomic_store_n(&g4pwr_busy_since_ms, since, __ATOMIC_RELAXED);
    if (should_heal && g4pwr_heal_vdf_port("grm_chk_180ms")) {
        return 0;
    }
    return orig_rc;
}

static __attribute__((unused)) int g4pwr_hook_ob5_cond_wait(void *sync)
{
    if (!sync) {
        return 0;
    }
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    /* libOb5 原生条件变量绑定默认 CLOCK_REALTIME，必须使用 gettimeofday */
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct timespec ts;
    uint64_t nsec = (uint64_t)tv.tv_usec * 1000ULL + 120000000ULL;
    ts.tv_sec = tv.tv_sec + (time_t)(nsec / 1000000000ULL);
    ts.tv_nsec = (long)(nsec % 1000000000ULL);
    int rc = pthread_cond_timedwait(
        (pthread_cond_t *)((uintptr_t)sync + 0x20u),
        (pthread_mutex_t *)((uintptr_t)sync + 0x04u),
        &ts);
    if (rc == ETIMEDOUT) {
        uintptr_t ob5 = g4pwr_ob5_base;
        uintptr_t loff = (ob5 && lr >= ob5 && lr < ob5 + 0x500000u) ? (lr - ob5) : lr;
        const char *slot = "other";
        if (loff >= 0x0012283cu && loff <= 0x0012284cu) {
            *(volatile uint32_t *)((uintptr_t)sync - 8u + 0x68u) = 1u;
            slot = "stdosd_mute";
        } else if (loff >= 0x0012551au && loff <= 0x00125528u) {
            *(volatile uint32_t *)((uintptr_t)sync - 8u + 0x58u) = 0u;
            slot = "vdf_port_wait";
        } else if (loff >= 0x00127084u && loff <= 0x001270acu) {
            *(volatile uint8_t *)((uintptr_t)sync - 8u + 0x5cu) = 1u;
            slot = "vdf_aux_5c";
        }
        uint32_t n = __sync_add_and_fetch(&g4pwr_cond_heal_cnt, 1u);
        if (n <= 24u) {
            logf_("G4PWR_VDF_COND_HEAL #%u: slot=%s lr=+0x%lx sync=%p",
                  n, slot, (unsigned long)loff, sync);
        }
    }
    return 0;
}

static __attribute__((unused)) int g4pwr_wrap_dfi_recv(void *self, uint32_t qid, void *msg, uint32_t tmo)
{
    uint32_t eff = g4pwr_effective_dfi_recv_tmo(
        tmo, __atomic_load_n(&g4pwr_sdf_recv_tid, __ATOMIC_ACQUIRE), (long)syscall(SYS_gettid));
    return g4pwr_orig_dfi_recv ? g4pwr_orig_dfi_recv(self, qid, msg, eff) : -1;
}

static __attribute__((unused)) int g4pwr_wrap_dfi_recv_ex(void *self, uint32_t qid, void *msg, uint32_t tmo)
{
    uint32_t eff = g4pwr_effective_dfi_recv_tmo(
        tmo, __atomic_load_n(&g4pwr_sdf_recv_tid, __ATOMIC_ACQUIRE), (long)syscall(SYS_gettid));
    return g4pwr_orig_dfi_recv_ex ? g4pwr_orig_dfi_recv_ex(self, qid, msg, eff) : -1;
}

static __attribute__((unused)) void *g4pwr_mpr_iter_deref(void **it)
{
    uint8_t *pair = (uint8_t *)(*it) + 16u;
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    if (g4pwr_app_base && (lr - g4pwr_app_base) == 0x02b883c6u && *(void **)(pair + 4u) == NULL) {
        g4pwr_dummy_mpr_evt[1] = 2u;
        *(void **)(pair + 4u) = (void *)g4pwr_dummy_mpr_evt;
        uint32_t n = __sync_add_and_fetch(&g4pwr_mpr_fb_cnt, 1u);
        if (n <= 32u) {
            logf_("G4PWR_MPR_EVT_FALLBACK #%u: tid=%ld evtid=0x%x -> err=2",
                  n, (long)syscall(SYS_gettid), *(const uint32_t *)pair);
        }
    }
    return pair;
}

static __attribute__((unused)) int g5_hook_sdf_ipc_tx(
    const void *payload, uint32_t size, uint32_t reply_qid, uint32_t dst_qid, uint32_t flag)
{
    if (dst_qid == 0x0056000fu) {
        __atomic_store_n(&g_sdf_last_reply_qid, reply_qid, __ATOMIC_RELEASE);
        uint8_t fixed[0x60];
        uint16_t ack = 0u, cmp = 0u;
        uint32_t len = size & 0xffffu;
        int sanitized = g4pwr_sanitize_sdf_tx_pkt((const uint8_t *)payload, len, fixed, &ack, &cmp);
        const void *tx_buf = sanitized ? (const void *)fixed : payload;

        uint32_t c = __sync_add_and_fetch(&g_sdf_ipc_tx_cnt, 1u);
        uint32_t w[17];
        memset(w, 0, sizeof(w));
        uint32_t copy_n = len;
        if (copy_n > (uint32_t)sizeof(w)) copy_n = (uint32_t)sizeof(w);
        if (c <= 8u && tx_buf != NULL && copy_n > 0u) {
            memcpy(w, tx_buf, copy_n);
        }
        int rc = g_orig_sdf_ipc_tx ? g_orig_sdf_ipc_tx(tx_buf, size, reply_qid, dst_qid, flag) : -1;
        if (sanitized) {
            uint32_t fc = __sync_add_and_fetch(&g4pwr_sdf_fix_cnt, 1u);
            if (fc <= 32u || rc != 0) {
                uint16_t mid = g4pwr_u16le(fixed + 2u);
                logf_("G4PWR_SDF_FIX #%u: mid=%u len=0x%x ack=0x%04x cmp=0x%04x reply=0x%08x rc=%d",
                      fc, (unsigned)mid, len, (unsigned)ack, (unsigned)cmp, reply_qid, rc);
            }
        }
        if (c <= 8u) {
            logf_("G5_SDF_IPC_TX #%u: dst=0x%08x reply=0x%08x sz=0x%x flag=%u fix=%d rc=%d "
                  "w0..7=[%08x %08x %08x %08x %08x %08x %08x %08x] "
                  "w8..16=[%08x %08x %08x %08x %08x %08x %08x %08x %08x]",
                  c, dst_qid, reply_qid, size, flag, sanitized, rc,
                  w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7],
                  w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16]);
        }
        return rc;
    }
    return g_orig_sdf_ipc_tx ? g_orig_sdf_ipc_tx(payload, size, reply_qid, dst_qid, flag) : -1;
}

static inline int g4pwr_run_sdf_rx(g5_sdf_ipc_rx_fn_t orig_fn, void *out_buf, uint32_t size, uint32_t reply_qid, int track_tmo)
{
    if (track_tmo) {
        __atomic_store_n(&g4pwr_sdf_recv_tid, (long)syscall(SYS_gettid), __ATOMIC_RELEASE);
    }
    int rc = orig_fn ? orig_fn(out_buf, size, reply_qid) : -1;
    if (track_tmo) {
        __atomic_store_n(&g4pwr_sdf_recv_tid, 0, __ATOMIC_RELEASE);
    }
    if (reply_qid != 0u && reply_qid == __atomic_load_n(&g_sdf_last_reply_qid, __ATOMIC_ACQUIRE)) {
        uint32_t c = __sync_add_and_fetch(&g_sdf_ipc_rx_cnt, 1u);
        if (c <= 16u || rc != 0) {
            uint32_t w[6];
            memset(w, 0, sizeof(w));
            uint32_t copy_n = size & 0xffffu;
            if (copy_n > (uint32_t)sizeof(w)) copy_n = (uint32_t)sizeof(w);
            if (out_buf != NULL && copy_n > 0u) {
                memcpy(w, out_buf, copy_n);
            }
            logf_("G5_SDF_IPC_RX #%u: reply=0x%08x sz=0x%x rc=%d w0..5=[0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x]",
                  c, reply_qid, size, rc, w[0], w[1], w[2], w[3], w[4], w[5]);
        }
    }
    return rc;
}

static __attribute__((unused)) int g5_hook_sdf_ipc_rx(void *out_buf, uint32_t size, uint32_t reply_qid)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uintptr_t off = (g4pwr_app_base && lr >= g4pwr_app_base) ? (lr - g4pwr_app_base) : 0u;
    int is_sdf = (off == 0x02b28f12u || off == 0x02b28f24u || off == 0x02b292e6u || off == 0x02b292fau ||
                  off == 0x02b29abcu || off == 0x02b29ad0u || off == 0x02b2a30au || off == 0x02b2a31eu ||
                  off == 0x02b2a7b2u || off == 0x02b2a7c6u ||
                  (reply_qid != 0u && reply_qid == __atomic_load_n(&g_sdf_last_reply_qid, __ATOMIC_ACQUIRE)));
    return g4pwr_run_sdf_rx(g_orig_sdf_ipc_rx, out_buf, size, reply_qid, is_sdf);
}

static __attribute__((unused)) int g4pwr_hook_sdf_ipc_rx_ex(void *out_buf, uint32_t size, uint32_t reply_qid)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uintptr_t off = (g4pwr_app_base && lr >= g4pwr_app_base) ? (lr - g4pwr_app_base) : 0u;
    int is_sdf = (off == 0x02b29f88u || off == 0x02b29f96u ||
                  (reply_qid != 0u && reply_qid == __atomic_load_n(&g_sdf_last_reply_qid, __ATOMIC_ACQUIRE)));
    return g4pwr_run_sdf_rx(g4pwr_orig_sdf_ipc_rx_ex, out_buf, size, reply_qid, is_sdf);
}

static __attribute__((unused)) void g4pwr_hook_vdf_yuv_mute(const uint8_t *in_6b, uint32_t *out_err)
{
    if (!g4pwr_orig_yuv_mute) {
        if (out_err) *out_err = 0u;
        return;
    }
    if (!in_6b) {
        g4pwr_orig_yuv_mute(in_6b, out_err);
        return;
    }
    volatile uint8_t *p_st = g4pwr_app_base
        ? (volatile uint8_t *)(g4pwr_app_base + G4PWR_APPFW_OFF_YUV_MUTE_STATE) : NULL;
    uint8_t pre_st = p_st ? *p_st : 0xffu;
    uint8_t adj[6];
    memcpy(adj, in_6b, 6u);
    int forced = 0;
    if (adj[0] == 0u && adj[2] != 0u && pre_st == 0u) {
        adj[2] = 0u;
        forced = 1;
    }
    g4pwr_orig_yuv_mute(adj, out_err);
    uint32_t seq = __sync_add_and_fetch(&g4pwr_mute_cnt, 1u);
    if (seq <= 32u || forced) {
        logf_("G4PWR_YUV_MUTE #%u: mute=%u b1=%u cache=%u->%u st=%u->%u forced=%d err=0x%x",
              seq, (unsigned)in_6b[0], (unsigned)in_6b[1], (unsigned)in_6b[2], (unsigned)adj[2],
              (unsigned)pre_st, (unsigned)(p_st ? *p_st : 0xffu), forced,
              out_err ? *out_err : 0xffffffffu);
    }
}

static __attribute__((unused)) void g4pwr_hook_vdf_path(const uint32_t *in_3u32, uint32_t *out_err)
{
    if (!g4pwr_orig_vdf_path) {
        if (out_err) *out_err = 0u;
        return;
    }
    if (!in_3u32) {
        g4pwr_orig_vdf_path(in_3u32, out_err);
        return;
    }
    volatile uint8_t *p_path = g4pwr_app_base
        ? (volatile uint8_t *)(g4pwr_app_base + G4PWR_APPFW_OFF_VDF_PATH_STATE) : NULL;
    uint8_t pre_p = p_path ? *p_path : 0xffu;
    int forced = 0;
    if (in_3u32[0] == 4u) {
        g4pwr_arm_ee_rebuild();
    } else if (p_path && (in_3u32[0] == 2u || in_3u32[0] == 3u) &&
               __atomic_exchange_n(&g4pwr_need_ee_rebuild, 0u, __ATOMIC_ACQ_REL) != 0u && pre_p == 1u) {
        *p_path = 0u;
        forced = 1;
    }
    g4pwr_orig_vdf_path(in_3u32, out_err);
    uint32_t seq = __sync_add_and_fetch(&g4pwr_path_cnt, 1u);
    if (seq <= 32u || forced) {
        logf_("G4PWR_VDF_PATH #%u: in=(%u,%u,%u) g_path=%u->%u forced=%d err=0x%x",
              seq, in_3u32[0], in_3u32[1], in_3u32[2],
              (unsigned)pre_p, (unsigned)(p_path ? *p_path : 0xffu), forced,
              out_err ? *out_err : 0xffffffffu);
    }
}

static inline void g4pwr_install_hooks(uintptr_t app_base, uintptr_t ob5_base)
{
    g4pwr_app_base = app_base;
    g4pwr_ob5_base = ob5_base;
    g4pwr_dummy_mpr_evt[1] = 2u;

    int ok_cv = 0, ok_mpr_it = 0;
    if (ob5_base) {
        static const uint8_t sig_cv8[8] = { 0x01u, 0x46u, 0x00u, 0xf1u, 0x20u, 0x00u, 0x80u, 0xb5u };
        if (memcmp((const void *)(ob5_base + G4PWR_OB5_OFF_COND_WAIT_TIMED), sig_cv8, 8u) == 0) {
            patch_thumb_jump((void *)(ob5_base + G4PWR_OB5_OFF_COND_WAIT_TIMED),
                             (void *)g4pwr_hook_ob5_cond_wait, "libOb5:CondVar::wait_timed");
            ok_cv = 1;
        } else {
            logf_("G4PWR_WARN: libOb5+0x%x 签名不匹配，跳过 CondVar::wait_timed",
                  (unsigned)G4PWR_OB5_OFF_COND_WAIT_TIMED);
        }
    }

    if (!app_base) {
        return;
    }

    static const uint8_t sig_sdf_tx[16] = {
        0x2du, 0xe9u, 0xf0u, 0x43u, 0xc9u, 0xb0u, 0x02u, 0xafu,
        0x88u, 0x46u, 0x05u, 0x46u, 0x97u, 0xf8u, 0x38u, 0x91u
    };
    static const uint8_t sig_sdf_rx[16] = {
        0xf0u, 0xb5u, 0xc9u, 0xb0u, 0x02u, 0xafu, 0x05u, 0x46u,
        0x38u, 0x46u, 0x16u, 0x46u, 0x0cu, 0x46u, 0x66u, 0xf0u
    };
    static const uint8_t sig_sdf_rx_ex[8] = {
        0xf0u, 0xb5u, 0xdbu, 0xb0u, 0x02u, 0xafu, 0x05u, 0x46u
    };
    static const uint8_t sig_itd[10] = {
        0x00u, 0x68u, 0x80u, 0xb5u, 0x10u, 0x30u, 0x00u, 0xafu, 0x80u, 0xbdu
    };
    static const uint8_t sig_yuv_mute[8] = {
        0xf0u, 0xb5u, 0x8bu, 0xb0u, 0x06u, 0x46u, 0x00u, 0xafu
    };
    static const uint8_t sig_vdf_path[8] = {
        0x2du, 0xe9u, 0xf0u, 0x43u, 0xa9u, 0xb0u, 0x04u, 0x46u
    };

    uintptr_t p_sdf_tx = app_base + G4PWR_APPFW_OFF_SDF_IPC_TX;
    if (memcmp((const void *)p_sdf_tx, sig_sdf_tx, sizeof(sig_sdf_tx)) == 0) {
        g_orig_sdf_ipc_tx = (g5_sdf_ipc_tx_fn_t)make_thumb_trampoline_8(
            p_sdf_tx, (void *)g5_hook_sdf_ipc_tx, "appFw.so sdf_ipc_tx");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 sdf_ipc_tx hook", (unsigned)G4PWR_APPFW_OFF_SDF_IPC_TX);
    }

    uintptr_t p_sdf_rx = app_base + G4PWR_APPFW_OFF_SDF_IPC_RX;
    if (memcmp((const void *)p_sdf_rx, sig_sdf_rx, sizeof(sig_sdf_rx)) == 0) {
        g_orig_sdf_ipc_rx = (g5_sdf_ipc_rx_fn_t)make_thumb_trampoline_8(
            p_sdf_rx, (void *)g5_hook_sdf_ipc_rx, "appFw.so sdf_ipc_rx");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 sdf_ipc_rx hook", (unsigned)G4PWR_APPFW_OFF_SDF_IPC_RX);
    }

    uintptr_t p_sdf_rx_ex = app_base + G4PWR_APPFW_OFF_SDF_IPC_RX_EX;
    if (memcmp((const void *)p_sdf_rx_ex, sig_sdf_rx_ex, sizeof(sig_sdf_rx_ex)) == 0) {
        g4pwr_orig_sdf_ipc_rx_ex = (g5_sdf_ipc_rx_fn_t)make_thumb_trampoline_8(
            p_sdf_rx_ex, (void *)g4pwr_hook_sdf_ipc_rx_ex, "appFw.so sdf_ipc_rx_ex");
    }

    uintptr_t p_itd = app_base + G4PWR_APPFW_OFF_MPR_ITER_DEREF;
    if (memcmp((const void *)p_itd, sig_itd, sizeof(sig_itd)) == 0) {
        patch_thumb_jump((void *)p_itd, (void *)g4pwr_mpr_iter_deref, "appFw:mpr_evt_iter_deref");
        ok_mpr_it = 1;
    }

    g4pwr_orig_dfi_recv = (g4pwr_dfi_recv_fn_t)dlsym(
        RTLD_DEFAULT, "_ZN21DataflowInfraReceiver12ReceiveASyncEjP16DataflowInfraMsgm");
    g4pwr_orig_dfi_recv_ex = (g4pwr_dfi_recv_fn_t)dlsym(
        RTLD_DEFAULT, "_ZN21DataflowInfraReceiver12ReceiveASyncEjP18DataflowInfraMsgExm");
    if (g4pwr_orig_dfi_recv) {
        hook_got_slot(app_base, G4PWR_APPFW_GOT_DFI_RECV, (void *)g4pwr_wrap_dfi_recv, "appFw:GOT[ReceiveASync]");
    }
    if (g4pwr_orig_dfi_recv_ex) {
        hook_got_slot(app_base, G4PWR_APPFW_GOT_DFI_RECV_EX, (void *)g4pwr_wrap_dfi_recv_ex, "appFw:GOT[ReceiveASyncEx]");
    }

    uintptr_t p_mute = app_base + G4PWR_APPFW_OFF_VDF_YUV_MUTE;
    if (memcmp((const void *)p_mute, sig_yuv_mute, sizeof(sig_yuv_mute)) == 0) {
        g4pwr_orig_yuv_mute = (g4pwr_vdf_yuv_mute_fn_t)make_thumb_trampoline_8(
            p_mute, (void *)g4pwr_hook_vdf_yuv_mute, "appFw:vdf_set_yuv_mute");
    }
    uintptr_t p_path = app_base + G4PWR_APPFW_OFF_VDF_SET_PATH;
    if (memcmp((const void *)p_path, sig_vdf_path, sizeof(sig_vdf_path)) == 0) {
        g4pwr_orig_vdf_path = (g4pwr_vdf_set_path_fn_t)make_thumb_trampoline_8(
            p_path, (void *)g4pwr_hook_vdf_path, "appFw:vdf_set_path");
    }

    logf_("G4PWR_INIT: ob5_cv=%d sdf=(tx=%p rx=%p rx_ex=%p) dfi=(%p,%p) mpr_it=%d vdf=(mute=%p path=%p)",
          ok_cv, (void *)g_orig_sdf_ipc_tx, (void *)g_orig_sdf_ipc_rx, (void *)g4pwr_orig_sdf_ipc_rx_ex,
          (void *)g4pwr_orig_dfi_recv, (void *)g4pwr_orig_dfi_recv_ex, ok_mpr_it,
          (void *)g4pwr_orig_yuv_mute, (void *)g4pwr_orig_vdf_path);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_PWRSAVE_H */
