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
#define G4PWR_OB5_OFF_GET_EV_STATUS       0x00208790u
#define G4PWR_SDF_RECV_TMO_CAP_MS         350u
#define G4PWR_GRM_BUSY_HEAL_MS            180ULL

#define G4PWR_APPFW_OFF_CB_PWRSAVE        0x02bbc9d8u
#define G4PWR_APPFW_OFF_PANEL_PS          0x02b2cbf0u
#define G4PWR_APPFW_OFF_PANEL_OUT         0x02b2cc60u
#define G4PWR_APPFW_OFF_DISP_DIM          0x02b1d558u
#define G4PWR_APPFW_OFF_DISP_ON           0x02b1d57cu
#define G4PWR_APPFW_OFF_VDF_010D          0x02b25ca0u
#define G4PWR_APPFW_OFF_ROLL_START        0x02b3bd44u
#define G4PWR_APPFW_OFF_SEQ_MPS_START     0x02ab4dc4u
#define G4PWR_APPFW_OFF_SEQ_MPS_END       0x02ab49c0u
#define G4PWR_APPFW_OFF_MIC_DIR_RUN       0x028d0f48u /* sequence_get_mic_directivity::run (10Hz 3000ms UIPC阻塞) */

#define G4PWR_UPM_WAKE_QID                0x00924579u
#define G4PWR_ROLL_START_QID              0x01170319u
#define G4PWR_RAW_ROLL_CODE               0x13000001u
#define G4PWR_DISP_ORI_OFF                0x0743270cu
#define G4PWR_VERT_SET_OFF                0x07437910u
#define G4PWR_ORI_LOCK_OFF                0x07439764u
#define G4PWR_SUBMODE_OFF                 0x0742cc60u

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
#define G4PWR_SDF_QID_TRACK_SLOTS 8u
static volatile uint32_t       g_sdf_known_reply_qids[G4PWR_SDF_QID_TRACK_SLOTS];
static volatile uint32_t       g_sdf_known_qid_next    = 0u;

static inline void g4pwr_sdf_note_reply_qid(uint32_t qid)
{
    if (qid == 0u) return;
    __atomic_store_n(&g_sdf_last_reply_qid, qid, __ATOMIC_RELEASE);
    for (unsigned i = 0u; i < G4PWR_SDF_QID_TRACK_SLOTS; i++) {
        if (__atomic_load_n(&g_sdf_known_reply_qids[i], __ATOMIC_ACQUIRE) == qid) {
            return;
        }
    }
    uint32_t idx = __sync_fetch_and_add(&g_sdf_known_qid_next, 1u) % G4PWR_SDF_QID_TRACK_SLOTS;
    __atomic_store_n(&g_sdf_known_reply_qids[idx], qid, __ATOMIC_RELEASE);
}

static inline int g4pwr_sdf_is_known_reply_qid(uint32_t qid)
{
    if (qid == 0u) return 0;
    if (qid == __atomic_load_n(&g_sdf_last_reply_qid, __ATOMIC_ACQUIRE)) return 1;
    for (unsigned i = 0u; i < G4PWR_SDF_QID_TRACK_SLOTS; i++) {
        if (__atomic_load_n(&g_sdf_known_reply_qids[i], __ATOMIC_ACQUIRE) == qid) {
            return 1;
        }
    }
    return 0;
}
static volatile uint32_t       g_sdf_ipc_tx_cnt        = 0u;
static volatile uint32_t       g_sdf_ipc_rx_cnt        = 0u;
static volatile uint32_t       g4pwr_sdf_fix_cnt       = 0u;
static volatile uint32_t       g4pwr_mpr_fb_cnt        = 0u;
static volatile uint32_t       g4pwr_port_heal_cnt     = 0u;
static volatile uint32_t       g4pwr_cond_heal_cnt     = 0u;
static volatile uint32_t       g4pwr_need_ee_rebuild   = 0u;
static volatile uint32_t       g4pwr_mute_cnt          = 0u;
static volatile uint32_t       g4pwr_path_cnt          = 0u;
/* Use the same pthread API as the logger. The camera loader cannot use PT_TLS. */
static pthread_key_t g4pwr_sdf_key;
static pthread_once_t g4pwr_sdf_once = PTHREAD_ONCE_INIT;
static int g4pwr_sdf_key_ready;

static void g4pwr_init_sdf_key(void)
{
    g4pwr_sdf_key_ready = pthread_key_create(&g4pwr_sdf_key, NULL) == 0;
}

static inline long g4pwr_active_sdf_tid(void)
{
    pthread_once(&g4pwr_sdf_once, g4pwr_init_sdf_key);
    return g4pwr_sdf_key_ready ? (long)(intptr_t)pthread_getspecific(g4pwr_sdf_key) : 0L;
}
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
        tmo, g4pwr_active_sdf_tid(), (long)syscall(SYS_gettid));
    return g4pwr_orig_dfi_recv ? g4pwr_orig_dfi_recv(self, qid, msg, eff) : -1;
}

static __attribute__((unused)) int g4pwr_wrap_dfi_recv_ex(void *self, uint32_t qid, void *msg, uint32_t tmo)
{
    uint32_t eff = g4pwr_effective_dfi_recv_tmo(
        tmo, g4pwr_active_sdf_tid(), (long)syscall(SYS_gettid));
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
        g4pwr_sdf_note_reply_qid(reply_qid);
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
    /* Nested receives share the outer scope; only its owner clears the key. */
    int owner = track_tmo && !g4pwr_active_sdf_tid() && g4pwr_sdf_key_ready &&
                pthread_setspecific(g4pwr_sdf_key, (void *)(intptr_t)syscall(SYS_gettid)) == 0;
    int rc = orig_fn ? orig_fn(out_buf, size, reply_qid) : -1;
    if (owner) (void)pthread_setspecific(g4pwr_sdf_key, NULL);
    if (g4pwr_sdf_is_known_reply_qid(reply_qid)) {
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
    /* #10: 修正 Site 4 (0x02b2a30a/1e -> bl 后返回地址 0x02b2a30e/22) 与 Site 5 (0x02b2a7b2/c6 -> 0x02b2a7b6/ca)
     * 4 字节 LR 偏差，并用 8 槽多 QID 集合替代单标量，杜绝回放高速切图并发覆写导致无限 ReceiveASync(-1) */
    int is_sdf = (off == 0x02b28f12u || off == 0x02b28f24u || off == 0x02b292e6u || off == 0x02b292fau ||
                  off == 0x02b29abcu || off == 0x02b29ad0u ||
                  off == 0x02b2a30au || off == 0x02b2a30eu || off == 0x02b2a31eu || off == 0x02b2a322u ||
                  off == 0x02b2a7b2u || off == 0x02b2a7b6u || off == 0x02b2a7c6u || off == 0x02b2a7cau ||
                  g4pwr_sdf_is_known_reply_qid(reply_qid));
    return g4pwr_run_sdf_rx(g_orig_sdf_ipc_rx, out_buf, size, reply_qid, is_sdf);
}

static __attribute__((unused)) int g4pwr_hook_sdf_ipc_rx_ex(void *out_buf, uint32_t size, uint32_t reply_qid)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uintptr_t off = (g4pwr_app_base && lr >= g4pwr_app_base) ? (lr - g4pwr_app_base) : 0u;
    int is_sdf = (off == 0x02b29f88u || off == 0x02b29f96u ||
                  g4pwr_sdf_is_known_reply_qid(reply_qid));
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

/* ========================================================================= */
/* P1-3: 休眠息屏 S1/S2 唤醒防盲拍与重力传感器 0x13000001 横竖屏双写        */
/* ========================================================================= */

typedef int  (*g4pwr_osal_valloc_fn_t)(uint32_t qid, void **out_msg, uint32_t sz, uint32_t wait_flag);
typedef int  (*g4pwr_osal_snd_fn_t)(uint32_t qid, void *msg);
typedef int  (*g4pwr_osal_free_fn_t)(uint32_t qid, void *msg);
typedef void (*g4pwr_g5_pwrsave_cb_fn_t)(uint32_t *msg, void *arg);
typedef void (*g4pwr_g5_panel_ps_fn_t)(const uint8_t *p_ps, int *out_err);
typedef void (*g4pwr_g5_panel_out_fn_t)(const uint32_t *p_mode, int *out_err);
typedef void (*g4pwr_g5_disp_ps_fn_t)(uint32_t *a0, uint32_t *a1);
typedef void (*g4pwr_g5_vdf_010d_fn_t)(const uint32_t *req, uint32_t *out_err);
typedef void (*g4pwr_roll_start_fn_t)(void *self, int *out_err);
typedef void (*g4pwr_seq_mps_fn_t)(void *self);
typedef int  (*g4pwr_get_ev_st_fn_t)(void *in_self, int ch, int code, void *out_ev);
typedef int  (*g4pwr_usb_conn_cb_t)(void);
typedef void (*g4pwr_wake_refresh_cb_t)(void);

typedef struct {
    uint32_t event_code;
    int16_t  tp_y;
    int16_t  tp_x;
    int32_t  status;
    uint32_t prev_status;
    uint32_t ex_info;
    uint32_t repeat;
} g4pwr_infra_ev_layout_t;

static g4pwr_osal_valloc_fn_t   g4pwr_osal_valloc      = NULL;
static g4pwr_osal_snd_fn_t      g4pwr_osal_snd         = NULL;
static g4pwr_osal_free_fn_t     g4pwr_osal_free        = NULL;
static g4pwr_g5_pwrsave_cb_fn_t g4pwr_orig_pwrsave     = NULL;
static g4pwr_g5_panel_ps_fn_t   g4pwr_orig_panel_ps    = NULL;
static g4pwr_g5_panel_out_fn_t  g4pwr_orig_panel_out   = NULL;
static g4pwr_g5_disp_ps_fn_t    g4pwr_orig_disp_dim    = NULL;
static g4pwr_g5_disp_ps_fn_t    g4pwr_orig_disp_on     = NULL;
static g4pwr_g5_vdf_010d_fn_t   g4pwr_orig_vdf_010d    = NULL;
static g4pwr_roll_start_fn_t    g4pwr_orig_roll_st     = NULL;
static g4pwr_seq_mps_fn_t       g4pwr_orig_start_mps   = NULL;
static g4pwr_seq_mps_fn_t       g4pwr_orig_end_mps     = NULL;
static g4pwr_get_ev_st_fn_t     g4pwr_get_ev_status    = NULL;
static g4pwr_usb_conn_cb_t      g4pwr_usb_conn_cb      = NULL;
static g4pwr_wake_refresh_cb_t  g4pwr_wake_refresh_cb  = NULL;

#define G4PWR_POWEROFF_GUARD_MS  15000ULL

static volatile int      g4pwr_wake_orient_enabled = 1;
static volatile uint32_t g4pwr_panel_sleeping      = 0u;
static volatile uint32_t g4pwr_panel_dimmed        = 0u;
static volatile uint32_t g4pwr_menu_ps_active      = 0u;
static volatile uint32_t g4pwr_poweroff_active     = 0u;
static volatile uint64_t g4pwr_poweroff_since_ms   = 0ULL;
static volatile uint32_t g4pwr_swallow_s1          = 0u;
static volatile uint32_t g4pwr_swallow_s2          = 0u;
static volatile uint64_t g4pwr_wake_guard_until_ms = 0ULL;
static volatile uint64_t g4pwr_wake_sent_ms        = 0ULL;
static volatile uint64_t g4pwr_wake_fb_due_ms      = 0ULL;
static volatile uint32_t g4pwr_roll_valid          = 0u;
static volatile uint32_t g4pwr_roll_probed         = 0u;
static volatile uint32_t g4pwr_last_roll_q         = 1u;
static volatile uint32_t g4pwr_prev_scr            = 0xffffffffu;
static volatile uint32_t g4pwr_sync_tries          = 0u;
static volatile uint32_t g4pwr_sync_target         = 0xffffffffu;
static volatile uint64_t g4pwr_enter_bb_ms         = 0ULL;
static volatile uint64_t g4pwr_last_sync_ms        = 0ULL;
static volatile uint64_t g4pwr_last_probe_ms       = 0ULL;
static volatile uint32_t g4pwr_s1_logical_down     = 0u;
static volatile uint64_t g4pwr_s1_down_since_ms    = 0ULL;

static inline void g4pwr_set_wake_orient_enabled(int enabled)
{
    __atomic_store_n(&g4pwr_wake_orient_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

static inline void g4pwr_set_usb_connected_cb(g4pwr_usb_conn_cb_t cb)
{
    g4pwr_usb_conn_cb = cb;
}

static inline void g4pwr_set_wake_refresh_cb(g4pwr_wake_refresh_cb_t cb)
{
    g4pwr_wake_refresh_cb = cb;
}

static inline void g4pwr_set_poweroff_active(int active, uint64_t now_ms)
{
    if (active != 0) {
        __atomic_store_n(&g4pwr_poweroff_since_ms, (now_ms == 0ULL) ? 1ULL : now_ms, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_poweroff_active, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_panel_dimmed, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_wake_fb_due_ms, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_wake_guard_until_ms, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_swallow_s1, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_swallow_s2, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_s1_logical_down, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_s1_down_since_ms, 0ULL, __ATOMIC_RELEASE);
        g4pwr_arm_ee_rebuild();
    } else {
        __atomic_store_n(&g4pwr_poweroff_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_poweroff_since_ms, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_panel_dimmed, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_s1_logical_down, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_s1_down_since_ms, 0ULL, __ATOMIC_RELEASE);
    }
}

static inline int g4pwr_is_poweroff_active_at(uint64_t now_ms)
{
    if (__atomic_load_n(&g4pwr_poweroff_active, __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }
    uint64_t since = __atomic_load_n(&g4pwr_poweroff_since_ms, __ATOMIC_ACQUIRE);
    if (since != 0ULL && now_ms > since && (now_ms - since) > G4PWR_POWEROFF_GUARD_MS) {
        __atomic_store_n(&g4pwr_poweroff_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_poweroff_since_ms, 0ULL, __ATOMIC_RELEASE);
        return 0;
    }
    return 1;
}

static inline int g4pwr_sanitize_cb_pwrsave_msg(
    uint32_t msg[5], int usb_conn, int in_poweroff, int *out_skip, int *out_clamped)
{
    if (out_skip != NULL)    *out_skip = 0;
    if (out_clamped != NULL) *out_clamped = 0;
    if (msg == NULL) {
        return 0;
    }
    if (msg[0] != 2u) {
        return 0;
    }
    if (!in_poweroff && usb_conn != 0) {
        if (out_skip != NULL) *out_skip = 1;
        return 1;
    }
    /* 反汇编 appFw+0x02bbc9d8 TBB 实证:
     *   m1=1 -> 不读取 lv (默认 sl=0)
     *   m1=2/3/4 -> 分别读取 msg[2]/msg[3]/msg[4] 传入 convert_psave_state (合法范围 1..4)
     * 严禁将合法的 m1==4 或 lv==4 降级为 disp_only，否则会把 APO/深休眠关机篡改为仅息屏。
     */
    uint32_t m1 = msg[1];
    if (m1 < 1u || m1 > 4u) {
        msg[1] = 1u;
        msg[2] = 1u;
        if (out_clamped != NULL) *out_clamped = 1;
        return 1;
    }
    if (m1 >= 2u) {
        uint32_t lv = msg[m1];
        if (lv < 1u || lv > 4u) {
            msg[m1] = 1u;
            if (out_clamped != NULL) *out_clamped = 1;
            return 1;
        }
    }
    return 0;
}

static inline void g4pwr_reset_wake_orient_for_test(void)
{
    __atomic_store_n(&g4pwr_wake_orient_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_panel_dimmed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_poweroff_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_poweroff_since_ms, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_swallow_s1, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_swallow_s2, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_wake_guard_until_ms, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_wake_sent_ms, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_wake_fb_due_ms, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_roll_valid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_roll_probed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_last_roll_q, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_prev_scr, 0xffffffffu, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_sync_tries, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_sync_target, 0xffffffffu, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_s1_logical_down, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_s1_down_since_ms, 0ULL, __ATOMIC_RELEASE);
}

static inline void g4pwr_note_appfw_s1_state(int32_t st, uint64_t now_ms)
{
    if (st != 0) {
        uint64_t ts = (now_ms == 0ULL) ? 1ULL : now_ms;
        if (__atomic_load_n(&g4pwr_s1_logical_down, __ATOMIC_ACQUIRE) == 0u) {
            __atomic_store_n(&g4pwr_s1_down_since_ms, ts, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&g4pwr_s1_logical_down, 1u, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&g4pwr_s1_logical_down, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_s1_down_since_ms, 0ULL, __ATOMIC_RELEASE);
    }
}

static inline int g4pwr_is_s1_marked_down(void)
{
    return (__atomic_load_n(&g4pwr_s1_logical_down, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

static inline int g4pwr_should_reconcile_stuck_s1(uint64_t now_ms, uint64_t min_hold_ms, int hw_s1_released)
{
    if (!hw_s1_released || __atomic_load_n(&g4pwr_s1_logical_down, __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }
    uint64_t since = __atomic_load_n(&g4pwr_s1_down_since_ms, __ATOMIC_ACQUIRE);
    if (since == 0ULL || now_ms < since || (now_ms - since) < min_hold_ms) {
        return 0;
    }
    if (__atomic_exchange_n(&g4pwr_s1_logical_down, 0u, __ATOMIC_ACQ_REL) == 0u) {
        return 0;
    }
    __atomic_store_n(&g4pwr_s1_down_since_ms, 0ULL, __ATOMIC_RELEASE);
    return 1;
}

static inline void g4pwr_ensure_osal_syms(void)
{
    if (g4pwr_osal_valloc != NULL && g4pwr_osal_snd != NULL && g4pwr_osal_free != NULL) {
        return;
    }
    void *h_uipc = dlopen("libosal_uipc.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h_uipc != NULL) {
        if (!g4pwr_osal_valloc) {
            g4pwr_osal_valloc = (g4pwr_osal_valloc_fn_t)dlsym(h_uipc, "osal_valloc_msg_wait");
        }
        if (!g4pwr_osal_snd) {
            g4pwr_osal_snd = (g4pwr_osal_snd_fn_t)dlsym(h_uipc, "osal_snd_msg");
        }
        if (!g4pwr_osal_free) {
            g4pwr_osal_free = (g4pwr_osal_free_fn_t)dlsym(h_uipc, "osal_free_msg");
        }
        dlclose(h_uipc);
    }
}

static inline int g4pwr_is_sleeping(void)
{
    return (__atomic_load_n(&g4pwr_panel_sleeping, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g4pwr_panel_dimmed,   __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g4pwr_menu_ps_active, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

static inline int g4pwr_is_menu_scr(uint32_t scr)
{
    return (scr == 0x27fu || scr == 0x280u || scr == 0x281u) ? 1 : 0;
}

static inline uint32_t g4pwr_normalize_roll_status(uint32_t raw_st)
{
    if (raw_st >= 0x7ffffff0u) {
        return 0u;
    }
    uint32_t q = raw_st & 0xfu;
    return (q == 1u || q == 3u || q == 6u || q == 8u) ? q : 0u;
}

static inline uint32_t g4pwr_pick_roll_q(int32_t st, uint32_t ex)
{
    uint32_t q = g4pwr_normalize_roll_status((uint32_t)st);
    return (q != 0u) ? q : g4pwr_normalize_roll_status(ex);
}

static inline void g4pwr_record_roll_q(uint32_t q)
{
    if (q == 0u) {
        return;
    }
    uint32_t prev = __atomic_exchange_n(&g4pwr_last_roll_q, q, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g4pwr_roll_valid, 1u, __ATOMIC_RELEASE);
    if (prev != q) {
        __atomic_store_n(&g4pwr_sync_tries, 0u, __ATOMIC_RELEASE);
    }
}

static inline void g4pwr_kick_wake_refresh(const char *why)
{
    __atomic_store_n(&g4pwr_busy_since_ms, 0ULL, __ATOMIC_RELAXED);
    (void)g4pwr_heal_vdf_port(why);
    if (g4pwr_wake_refresh_cb != NULL) {
        g4pwr_wake_refresh_cb();
    }
}

static inline void g4pwr_on_usb_jack_wake(const char *why)
{
    uint32_t was_slp = __atomic_exchange_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_ACQ_REL);
    uint32_t was_dim = __atomic_exchange_n(&g4pwr_panel_dimmed,   0u, __ATOMIC_ACQ_REL);
    if (was_slp != 0u || was_dim != 0u) {
        uint8_t ps0 = 0u;
        uint32_t md1 = 1u, d0 = 0u, d1 = 0u, e2 = 0u;
        uint32_t r_on[4] = { 1u, 0u, 0u, 0u };
        int e0 = 0, e1 = 0;
        if (was_dim != 0u && g4pwr_orig_disp_on != NULL) {
            g4pwr_orig_disp_on(&d0, &d1);
        }
        if (was_dim != 0u && g4pwr_orig_vdf_010d != NULL) {
            g4pwr_orig_vdf_010d(r_on, &e2);
        }
        if (g4pwr_orig_panel_ps != NULL) {
            g4pwr_orig_panel_ps(&ps0, &e0);
        }
        if (g4pwr_orig_panel_out != NULL) {
            g4pwr_orig_panel_out(&md1, &e1);
        }
        logf_("G4PWR_PANEL_WAKE [%s]: slp=%u dim=%u (ps_e=%d out_e=%d e010d=0x%x)",
              why ? why : "?", was_slp, was_dim, e0, e1, e2);
    }
    g4pwr_kick_wake_refresh(why ? why : "wake");
}

static inline void g4pwr_send_upm_wake_20b(uint32_t key_code, uint64_t now_ms)
{
    uint64_t prev = __atomic_load_n(&g4pwr_wake_sent_ms, __ATOMIC_ACQUIRE);
    if (prev != 0ULL && now_ms >= prev && (now_ms - prev) < 220ULL) {
        return;
    }
    __atomic_store_n(&g4pwr_wake_sent_ms, now_ms, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_wake_fb_due_ms, now_ms + 150ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g4pwr_sync_tries, 0u, __ATOMIC_RELEASE);
    g4pwr_ensure_osal_syms();
    int snd_rc = -1;
    if (g4pwr_osal_valloc != NULL && g4pwr_osal_snd != NULL) {
        void *p_msg = NULL;
        if (g4pwr_osal_valloc(G4PWR_UPM_WAKE_QID, &p_msg, 20u, 0u) == 0 && p_msg != NULL) {
            uint32_t *m = (uint32_t *)p_msg;
            m[0] = 1u; m[1] = 1u; m[2] = 1u; m[3] = 0u; m[4] = 0u;
            snd_rc = g4pwr_osal_snd(G4PWR_UPM_WAKE_QID, p_msg);
            if (snd_rc != 0 && g4pwr_osal_free != NULL) {
                (void)g4pwr_osal_free(G4PWR_UPM_WAKE_QID, p_msg);
            }
        }
    }
    if (g4pwr_wake_refresh_cb != NULL) {
        g4pwr_wake_refresh_cb();
    }
    logf_("G4PWR_SHUTTER_WAKE: code=0x%04x mps=%u ps=%u dim=%u upm_rc=%d",
          key_code,
          __atomic_load_n(&g4pwr_menu_ps_active, __ATOMIC_RELAXED),
          __atomic_load_n(&g4pwr_panel_sleeping, __ATOMIC_RELAXED),
          __atomic_load_n(&g4pwr_panel_dimmed,   __ATOMIC_RELAXED),
          snd_rc);
}

static inline void g4pwr_check_wake_fallback_tick(uint64_t now_ms)
{
    if (g4pwr_is_poweroff_active_at(now_ms)) {
        __atomic_store_n(&g4pwr_wake_fb_due_ms, 0ULL, __ATOMIC_RELEASE);
        return;
    }
    uint64_t due = __atomic_load_n(&g4pwr_wake_fb_due_ms, __ATOMIC_ACQUIRE);
    if (due == 0ULL) {
        return;
    }
    if (!g4pwr_is_sleeping()) {
        __atomic_store_n(&g4pwr_wake_fb_due_ms, 0ULL, __ATOMIC_RELEASE);
        return;
    }
    if (now_ms < due || !__sync_bool_compare_and_swap(&g4pwr_wake_fb_due_ms, due, 0ULL)) {
        return;
    }
    __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
    g4pwr_on_usb_jack_wake("shutter_wake_fb");
}

static inline int g4pwr_filter_infra_ev_fields_slot(
    unsigned slot,
    uint32_t event_code,
    int32_t  *status,
    uint32_t *prev_status,
    uint32_t *ex_info,
    uint32_t *repeat,
    uint32_t cur_scr,
    uint64_t now_ms,
    int *out_trigger_wake)
{
    (void)prev_status;
    (void)ex_info;
    (void)repeat;
    if (out_trigger_wake != NULL) {
        *out_trigger_wake = 0;
    }
    if (__atomic_load_n(&g4pwr_wake_orient_enabled, __ATOMIC_ACQUIRE) == 0) {
        return 0;
    }

    if (g4pwr_is_poweroff_active_at(now_ms)) {
        return 0;
    }

    uint32_t slot_bit = (slot < 32u) ? (1u << slot) : 1u;
    int32_t st = status ? *status : 0;
    uint32_t p_slp = __atomic_load_n(&g4pwr_panel_sleeping, __ATOMIC_ACQUIRE);
    uint32_t p_dim = __atomic_load_n(&g4pwr_panel_dimmed,   __ATOMIC_ACQUIRE);

    /* 已离开菜单页且屏幕未休眠/调暗时自动清除残留的 menu_ps_active，防止误吞半按快门 S1 */
    if (cur_scr != 0u && !g4pwr_is_menu_scr(cur_scr) &&
        p_slp == 0u && p_dim == 0u &&
        __atomic_load_n(&g4pwr_wake_fb_due_ms, __ATOMIC_ACQUIRE) == 0ULL) {
        __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
    }

    if (event_code != 0x01f1u && event_code != 0x00a7u) {
        if (st == 1 &&
            p_slp == 0u &&
            __atomic_load_n(&g4pwr_wake_fb_due_ms, __ATOMIC_ACQUIRE) == 0ULL) {
            __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
        }
        return 0;
    }

    uint64_t g_ms = __atomic_load_n(&g4pwr_wake_guard_until_ms, __ATOMIC_ACQUIRE);
    if (g_ms != 0ULL && now_ms > g_ms + 1500ULL) {
        __atomic_store_n(&g4pwr_swallow_s1, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_swallow_s2, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_wake_guard_until_ms, 0ULL, __ATOMIC_RELEASE);
        g_ms = 0ULL;
    }

    if (g4pwr_is_sleeping() && st != 0) {
        int in_m = (__atomic_load_n(&g4pwr_menu_ps_active, __ATOMIC_ACQUIRE) != 0u ||
                    g4pwr_is_menu_scr(cur_scr)) ? 1 : 0;
        if (event_code == 0x00a7u) {
            (void)__atomic_or_fetch(&g4pwr_swallow_s2, slot_bit, __ATOMIC_ACQ_REL);
        } else if (in_m) {
            (void)__atomic_or_fetch(&g4pwr_swallow_s1, slot_bit, __ATOMIC_ACQ_REL);
        }
        /* 仅息屏休眠、菜单省电或全按 S2 时布防 480ms 防盲拍守卫；仅屏幕调暗态下半按 S1 放行对焦并立即解除调暗态，避免紧接全按 S2 被误吞 */
        if (event_code == 0x00a7u || p_slp != 0u || in_m != 0) {
            __atomic_store_n(&g4pwr_wake_guard_until_ms, now_ms + 480ULL, __ATOMIC_RELEASE);
        } else if (event_code == 0x01f1u && p_slp == 0u && in_m == 0) {
            __atomic_store_n(&g4pwr_panel_dimmed, 0u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&g4pwr_wake_fb_due_ms, now_ms + 150ULL, __ATOMIC_RELEASE);
        if (out_trigger_wake != NULL) {
            *out_trigger_wake = 1;
        }
        return (event_code == 0x00a7u || in_m) ? 1 : 0;
    }

    volatile uint32_t *p_sw = (event_code == 0x01f1u) ? &g4pwr_swallow_s1 : &g4pwr_swallow_s2;
    if ((__atomic_load_n(p_sw, __ATOMIC_ACQUIRE) & slot_bit) != 0u ||
        (event_code == 0x00a7u && g_ms != 0ULL && now_ms < g_ms)) {
        if (st != 0) {
            (void)__atomic_or_fetch(p_sw, slot_bit, __ATOMIC_ACQ_REL);
        } else {
            (void)__atomic_and_fetch(p_sw, ~slot_bit, __ATOMIC_ACQ_REL);
        }
        if (st == 0 &&
            __atomic_load_n(&g4pwr_swallow_s1, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g4pwr_swallow_s2, __ATOMIC_ACQUIRE) == 0u &&
            now_ms >= g_ms) {
            __atomic_store_n(&g4pwr_wake_guard_until_ms, 0ULL, __ATOMIC_RELEASE);
        }
        return 1;
    }
    return 0;
}

static inline int g4pwr_filter_infra_ev_fields(
    uint32_t event_code,
    int32_t  *status,
    uint32_t *prev_status,
    uint32_t *ex_info,
    uint32_t *repeat,
    uint32_t cur_scr,
    uint64_t now_ms,
    int *out_trigger_wake)
{
    return g4pwr_filter_infra_ev_fields_slot(
        0u, event_code, status, prev_status, ex_info, repeat, cur_scr, now_ms, out_trigger_wake);
}

static void g4pwr_hook_g5_cb_pwrsave(uint32_t *msg, void *arg)
{
    uint32_t m0 = msg ? msg[0] : 0u, m1 = msg ? msg[1] : 0u;
    uint32_t m2 = msg ? msg[2] : 0u, m3 = msg ? msg[3] : 0u, m4 = msg ? msg[4] : 0u;
    int in_poff = g4pwr_is_poweroff_active_at(g4pwr_mono_ms());
    int usb_conn = (!in_poff && g4pwr_usb_conn_cb != NULL && g4pwr_usb_conn_cb() != 0) ? 1 : 0;
    int skip = 0, clamped = 0;
    (void)g4pwr_sanitize_cb_pwrsave_msg(msg, usb_conn, in_poff, &skip, &clamped);
    if (skip != 0) {
        logf_("G4PWR_UPM_SKIP_USB: m=[%u,%u,%u,%u,%u] (USB 连接期间保持屏幕常亮)",
              m0, m1, m2, m3, m4);
        return;
    }
    logf_("G4PWR_UPM_PWRSAVE: m=[%u,%u,%u,%u,%u] clamped_invalid=%d poff=%d",
          m0, m1, m2, m3, m4, clamped, in_poff);
    if (g4pwr_orig_pwrsave != NULL) {
        g4pwr_orig_pwrsave(msg, arg);
    }
    if (m0 == 1u && !in_poff) {
        g4pwr_kick_wake_refresh("upm_wake");
    }
}

static void g4pwr_hook_g5_disp_dim(uint32_t *a0, uint32_t *a1)
{
    int in_poff = g4pwr_is_poweroff_active_at(g4pwr_mono_ms());
    if (!in_poff) {
        __atomic_store_n(&g4pwr_panel_dimmed, 1u, __ATOMIC_RELEASE);
        g4pwr_arm_ee_rebuild();
    }
    if (g4pwr_orig_disp_dim != NULL) {
        g4pwr_orig_disp_dim(a0, a1);
    }
    logf_("G4PWR_DISP_DIM: active=1 poff=%d", in_poff);
}

static void g4pwr_hook_g5_disp_on(uint32_t *a0, uint32_t *a1)
{
    int in_poff = g4pwr_is_poweroff_active_at(g4pwr_mono_ms());
    if (!in_poff) {
        __atomic_store_n(&g4pwr_panel_dimmed, 0u, __ATOMIC_RELEASE);
    }
    if (g4pwr_orig_disp_on != NULL) {
        g4pwr_orig_disp_on(a0, a1);
    }
    logf_("G4PWR_DISP_DIM: active=0 poff=%d", in_poff);
    if (!in_poff) {
        g4pwr_kick_wake_refresh("disp_ps_on");
    }
}

static void g4pwr_hook_g5_vdf_010d(const uint32_t *req, uint32_t *out_err)
{
    uint32_t on = req ? req[0] : 1u;
    int in_poff = g4pwr_is_poweroff_active_at(g4pwr_mono_ms());
    if (!in_poff) {
        __atomic_store_n(&g4pwr_panel_dimmed, (on == 0u) ? 1u : 0u, __ATOMIC_RELEASE);
        if (on == 0u) {
            g4pwr_arm_ee_rebuild();
        }
    }
    if (g4pwr_orig_vdf_010d != NULL) {
        g4pwr_orig_vdf_010d(req, out_err);
    }
    logf_("G4PWR_VDF_010D: on=%u err=0x%x poff=%d", on, out_err ? *out_err : 0u, in_poff);
    if (on != 0u && !in_poff) {
        g4pwr_kick_wake_refresh("vdf_010d_on");
    }
}

static void g4pwr_hook_g5_panel_ps(const uint8_t *p_ps, int *out_err)
{
    uint32_t ps = p_ps ? (uint32_t)(*p_ps) : 0u;
    int in_poff = g4pwr_is_poweroff_active_at(g4pwr_mono_ms());
    if (ps != 0u) {
        if (!in_poff) {
            __atomic_store_n(&g4pwr_panel_sleeping, 1u, __ATOMIC_RELEASE);
        }
        g4pwr_arm_ee_rebuild();
    }
    if (g4pwr_orig_panel_ps != NULL) {
        g4pwr_orig_panel_ps(p_ps, out_err);
    }
    logf_("G4PWR_PANEL_PS: ps=%u err=%d poff=%d", ps, out_err ? *out_err : 0, in_poff);
    if (ps == 0u && !in_poff) {
        __atomic_store_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_RELEASE);
        g4pwr_kick_wake_refresh("panel_ps_wake");
    }
}

/* appFw+0x02b2cc60 (vdf_set_panel_out) 反汇编实证:
 *   mode == 0 -> [r7,#0xd]=1 (外接 HDMI/EVF 输出，并非休眠!)
 *   mode == 1 -> [r7,#0xc]=1 (机背 LCD 输出)
 *   mode == 2 -> 关闭显示 (真正息屏休眠)
 * 返回值: -1=进入休眠, 1=从休眠/调暗恢复, 0=无状态切换 */
static inline int g4pwr_apply_panel_out_mode(uint32_t mode, int in_poff)
{
    if (in_poff != 0) {
        return 0;
    }
    if (mode == 2u) {
        __atomic_store_n(&g4pwr_panel_sleeping, 1u, __ATOMIC_RELEASE);
        return -1;
    }
    uint32_t was_slp = __atomic_exchange_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_ACQ_REL);
    uint32_t was_dim = __atomic_exchange_n(&g4pwr_panel_dimmed,   0u, __ATOMIC_ACQ_REL);
    if (was_slp != 0u || was_dim != 0u) {
        __atomic_store_n(&g4pwr_wake_fb_due_ms, 0ULL, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

static void g4pwr_hook_g5_panel_out(const uint32_t *p_mode, int *out_err)
{
    uint32_t mode = p_mode ? *p_mode : 1u;
    int in_poff = g4pwr_is_poweroff_active_at(g4pwr_mono_ms());
    if (mode == 2u) {
        if (!in_poff) {
            (void)g4pwr_apply_panel_out_mode(mode, in_poff);
        }
        g4pwr_arm_ee_rebuild();
    }
    if (g4pwr_orig_panel_out != NULL) {
        g4pwr_orig_panel_out(p_mode, out_err);
    }
    logf_("G4PWR_PANEL_OUT: mode=%u err=%d poff=%d", mode, out_err ? *out_err : 0, in_poff);
    if (mode != 2u && !in_poff) {
        int woke = g4pwr_apply_panel_out_mode(mode, in_poff);
        if (woke > 0) {
            g4pwr_kick_wake_refresh("panel_out_on");
        }
    }
}

static void g4pwr_hook_start_menu_ps(void *self)
{
    __atomic_store_n(&g4pwr_menu_ps_active, 1u, __ATOMIC_RELEASE);
    logf_("G4PWR_MENU_PS: start (self=%p)", self);
    if (g4pwr_orig_start_mps != NULL) {
        g4pwr_orig_start_mps(self);
    }
}

static void g4pwr_hook_end_menu_ps(void *self)
{
    __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
    logf_("G4PWR_MENU_PS: end (self=%p)", self);
    if (g4pwr_orig_end_mps != NULL) {
        g4pwr_orig_end_mps(self);
    }
}

static inline void g4pwr_poll_wake_orient_tick(
    uint32_t done_cnt,
    uint32_t cur_scr,
    uint64_t now_ms,
    void *in_obj,
    int (*inject_fn)(uint32_t, int32_t, uint32_t))
{
    (void)done_cnt;
    (void)in_obj;
    (void)inject_fn;
    if (g4pwr_is_poweroff_active_at(now_ms)) {
        return;
    }
    g4pwr_check_wake_fallback_tick(now_ms);
    if (__atomic_load_n(&g4pwr_wake_orient_enabled, __ATOMIC_ACQUIRE) == 0) {
        return;
    }
    uint32_t pscr = __atomic_exchange_n(&g4pwr_prev_scr, cur_scr, __ATOMIC_ACQ_REL);
    if (cur_scr != pscr && cur_scr != 0u && cur_scr != 0xffffffffu) {
        __atomic_store_n(&g4pwr_menu_ps_active, 0u, __ATOMIC_RELEASE);
    }
}

static inline void *g4pwr_install_tramp8_checked(
    uintptr_t base, uint32_t off, const uint8_t exp[8], void *hook_fn, const char *name)
{
    const void *addr = (const void *)(base + off);
    if (memcmp(addr, exp, 8u) != 0) {
        return NULL;
    }
    return make_thumb_trampoline_8((uintptr_t)addr, hook_fn, name);
}

static volatile uint32_t g4pwr_mic_dir_noop_cnt = 0u;
static void g4pwr_mic_dir_noop(void *self)
{
    uint32_t seq = __sync_add_and_fetch(&g4pwr_mic_dir_noop_cnt, 1u);
    if (seq == 1u || (seq % 500u) == 0u) {
        logf_("G4PWR_MIC_DIR_NOOP #%u: self=%p (跳过 0x0058003f 3000ms UIPC 阻塞)", seq, self);
    }
}

/* 合盖仅息屏不关机与蓝牙报错防死锁策略:
 * 1) appFw+0x01cff80c (0x02f6 启动/省电合盖决策): 将 `mvn r3,#0x80000000; cmp r5,r3; beq #0x1cff820`
 *    替换为 `movs r4, #0; nop; nop; b #0x1cff820`，合盖仅熄灭 LCD，不触发 0x01db7234 关机。
 * 2) appFw+0x01d1cb46 (action 0x2121 运行期翻屏/合盖 `0x70ff st=4/6` 关机决策):
 *    在 `bl #0x1d1cac0` (Enable/Update LCD) 后将 `cmp r5, #0; beq #0x1d1cbbe` 替换为 `nop; b #0x1d1cbbe`，
 *    彻底阻断运行期合盖设置 `factor:0x31` 误杀 `bsa_server`。
 * 3) appFw+0x025a0eb8 (`INFRA_NOTIFY_BLUETOOTH_ERROR` 投递 `0x01000108`):
 *    将 `0x025a0ebc: bl #0x1c1b796` 替换为 `nop; nop`，保留日志但阻止弹出 `0x2bf`「系统出错」及关机中途抢回 `0x2bf`。
 * 4) appFw+0x01d1aa7c (`set_off_factor` 兜底净化):
 *    拦截漏网的 `factor=0x31` (合盖关机) 与 `factor=0x15` (非休眠态系统错误因子，在关机态自动归正为合法休眠因子 `0x0e`)，
 *    根治 `[ftp_transfer]off factor is not suspend` 导致的拨片无法关机死锁。 */
#define G4PWR_APPFW_OFF_LID_CLOSE_POLICY     0x01cff80cu
#define G4PWR_APPFW_OFF_LID_CLOSE_RUNTIME    0x01d1cb46u
#define G4PWR_APPFW_OFF_BT_ERR_POST_NOTIFY   0x025a0eb8u
#define G4PWR_APPFW_OFF_SET_OFF_FACTOR       0x01d1aa7cu

typedef void (*g4pwr_set_off_factor_fn_t)(void *self, const uint32_t *factor3);
static g4pwr_set_off_factor_fn_t g4pwr_orig_set_off_factor = NULL;

static inline int g4pwr_patch_rx_region(uintptr_t va, const void *pat, size_t len_pat)
{
    uintptr_t page = va & ~(uintptr_t)4095u;
    size_t len = ((va + len_pat) > (page + 4096u)) ? 8192u : 4096u;
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return 0;
    }
    memcpy((void *)va, pat, len_pat);
    __builtin___clear_cache((char *)va, (char *)(va + len_pat));
    (void)mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    return 1;
}

static inline int g4pwr_sanitize_off_factor(
    const uint32_t in_f[3], int safe_mode, int in_poweroff, uint32_t out_f[3], int *out_drop)
{
    if (out_drop != NULL) *out_drop = 0;
    if (in_f == NULL || out_f == NULL) {
        return 0;
    }
    out_f[0] = in_f[0];
    out_f[1] = in_f[1];
    out_f[2] = in_f[2];
    if (safe_mode) {
        return 0;
    }
    if (in_f[0] == 0x31u) {
        if (out_drop != NULL) *out_drop = 1;
        return 1;
    }
    if (in_f[0] == 0x15u) {
        if (in_poweroff != 0) {
            out_f[0] = 0x0eu;
            out_f[1] = 0u;
            out_f[2] = 2u;
        } else if (out_drop != NULL) {
            *out_drop = 1;
        }
        return 1;
    }
    return 0;
}

static void g4pwr_hook_set_off_factor(void *self, const uint32_t *factor3)
{
    if (!g4pwr_orig_set_off_factor || !factor3) {
        if (g4pwr_orig_set_off_factor) g4pwr_orig_set_off_factor(self, factor3);
        return;
    }
    uint32_t adj[3];
    int drop = 0;
    int in_poff = g4pwr_is_poweroff_active_at(g4pwr_mono_ms());
    int changed = g4pwr_sanitize_off_factor(factor3, g4astra_is_safe_mode(), in_poff, adj, &drop);
    if (changed) {
        if (drop) {
            logf_("G4PWR_OFF_FACTOR_DROP: 拦截非预期关机因子 factor=0x%x type=0x%x next=0x%x (poff=%d)",
                  factor3[0], factor3[1], factor3[2], in_poff);
            return;
        }
        logf_("G4PWR_OFF_FACTOR_FIX: 关机态归正非法因子 0x%x(type=%u) -> 0x%x(type=%u) 防无法关机",
              factor3[0], factor3[1], adj[0], adj[1]);
        g4pwr_orig_set_off_factor(self, adj);
        return;
    }
    g4pwr_orig_set_off_factor(self, factor3);
}

static inline int g4pwr_patch_lid_close_no_shutdown(uintptr_t app_base)
{
    if (app_base < 0x10000u) {
        return 0;
    }
    static const uint8_t exp_b[8] = { 0x6fu, 0xf0u, 0x00u, 0x43u, 0x9du, 0x42u, 0x05u, 0xd0u };
    static const uint8_t pat_b[8] = { 0x00u, 0x24u, 0x00u, 0xbfu, 0x00u, 0xbfu, 0x05u, 0xe0u };
    uintptr_t va = app_base + G4PWR_APPFW_OFF_LID_CLOSE_POLICY;
    int ok1 = 0;
    if (memcmp((const void *)va, pat_b, sizeof(pat_b)) == 0) {
        ok1 = 1;
    } else if (memcmp((const void *)va, exp_b, sizeof(exp_b)) == 0) {
        ok1 = g4pwr_patch_rx_region(va, pat_b, sizeof(pat_b));
    }

    /* 运行期 action 0x2121 合盖免关机: 0x01d1cb46 = bl #0x1d1cac0 (ff f7 bb ff); cmp r5,#0 (00 2d); beq (37 d0) */
    static const uint8_t exp_rt[8] = { 0xffu, 0xf7u, 0xbbu, 0xffu, 0x00u, 0x2du, 0x37u, 0xd0u };
    static const uint8_t pat_rt[8] = { 0xffu, 0xf7u, 0xbbu, 0xffu, 0x00u, 0xbfu, 0x37u, 0xe0u };
    uintptr_t va_rt = app_base + G4PWR_APPFW_OFF_LID_CLOSE_RUNTIME;
    int ok2 = 0;
    if (memcmp((const void *)va_rt, pat_rt, sizeof(pat_rt)) == 0) {
        ok2 = 1;
    } else if (memcmp((const void *)va_rt, exp_rt, sizeof(exp_rt)) == 0) {
        ok2 = g4pwr_patch_rx_region(va_rt, pat_rt, sizeof(pat_rt));
    }

    /* 免疫 INFRA_NOTIFY_BLUETOOTH_ERROR 投递 0x01000108 (0x2bf 系统出错弹窗 + off_factor=0x15 污染) */
    static const uint8_t exp_bt[8] = { 0x45u, 0xf8u, 0x3cu, 0x3cu, 0x7au, 0xf6u, 0x6bu, 0xdcu };
    static const uint8_t pat_bt[8] = { 0x45u, 0xf8u, 0x3cu, 0x3cu, 0x00u, 0xbfu, 0x00u, 0xbfu };
    uintptr_t va_bt = app_base + G4PWR_APPFW_OFF_BT_ERR_POST_NOTIFY;
    if (memcmp((const void *)va_bt, exp_bt, sizeof(exp_bt)) == 0) {
        (void)g4pwr_patch_rx_region(va_bt, pat_bt, sizeof(pat_bt));
    }
    return (ok1 && ok2) ? 1 : ok1;
}

static inline void g4pwr_install_appfw_pwrsave_hooks(uintptr_t app_base, uintptr_t ob5_base)
{
    g4pwr_ensure_osal_syms();
    static const uint8_t sig_ps8[8]  = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0x83u, 0xb0u, 0x04u, 0x46u };
    static const uint8_t sig_rl8[8]  = { 0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u };
    static const uint8_t sig_po8[8]  = { 0xb0u, 0xb5u, 0x86u, 0xb0u, 0x05u, 0x46u, 0x00u, 0xafu };
    static const uint8_t sig_10d[8]  = { 0xb0u, 0xb5u, 0x88u, 0xb0u, 0x05u, 0x46u, 0x02u, 0xafu };
    static const uint8_t sig_mps8[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x8au, 0xb0u, 0x04u, 0xafu };
    static const uint8_t sig_mpe8[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0xa0u, 0xb0u, 0x04u, 0xafu };
    static const uint8_t sig_ge8[8]  = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x8eu, 0xb0u, 0x04u, 0xafu };

    if (app_base != 0u) {
        if (g4pwr_patch_lid_close_no_shutdown(app_base)) {
            logf_("G4PWR_LID_POLICY: appFw+0x%x/+0x%x 合盖仅息屏不关机与 BT 错误防死锁策略已启用",
                  (unsigned)G4PWR_APPFW_OFF_LID_CLOSE_POLICY,
                  (unsigned)G4PWR_APPFW_OFF_LID_CLOSE_RUNTIME);
        } else {
            logf_("G4PWR_LID_POLICY_WARN: appFw+0x%x 签名不匹配，跳过合盖策略补丁",
                  (unsigned)G4PWR_APPFW_OFF_LID_CLOSE_POLICY);
        }
        {
            static const uint8_t sig_of8[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x8eu, 0xb0u, 0x00u, 0xafu };
            if (!g4pwr_orig_set_off_factor) {
                g4pwr_orig_set_off_factor = (g4pwr_set_off_factor_fn_t)g4pwr_install_tramp8_checked(
                    app_base, G4PWR_APPFW_OFF_SET_OFF_FACTOR, sig_of8,
                    (void *)g4pwr_hook_set_off_factor, "appFw:set_off_factor");
            }
        }
        g4pwr_orig_pwrsave   = (g4pwr_g5_pwrsave_cb_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_CB_PWRSAVE, sig_ps8, (void *)g4pwr_hook_g5_cb_pwrsave, "appFw:callback_power_save");
        /* 0x02b1e450 (infra_wrapper_upm / upm_power_save_reload) 由 g4host_bridge_usb.h:g4usb_hook_UpmSet 统一承接并清零 *err_out */
        g4pwr_orig_panel_ps  = (g4pwr_g5_panel_ps_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_PANEL_PS, sig_po8, (void *)g4pwr_hook_g5_panel_ps, "appFw:vdf_set_panel_out_ps");
        g4pwr_orig_panel_out = (g4pwr_g5_panel_out_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_PANEL_OUT, sig_po8, (void *)g4pwr_hook_g5_panel_out, "appFw:vdf_set_panel_out");
        g4pwr_orig_disp_dim  = (g4pwr_g5_disp_ps_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_DISP_DIM, sig_rl8, (void *)g4pwr_hook_g5_disp_dim, "appFw:disp_ps_dim");
        g4pwr_orig_disp_on   = (g4pwr_g5_disp_ps_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_DISP_ON, sig_rl8, (void *)g4pwr_hook_g5_disp_on, "appFw:disp_ps_on");
        g4pwr_orig_vdf_010d  = (g4pwr_g5_vdf_010d_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_VDF_010D, sig_10d, (void *)g4pwr_hook_g5_vdf_010d, "appFw:vdf_disp_ps_010d");
        /* 已回退屏幕旋转重写与 start_orientation_roll_notify hook，避免与原厂链路重复旋转 */
        g4pwr_orig_start_mps = (g4pwr_seq_mps_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_SEQ_MPS_START, sig_mps8, (void *)g4pwr_hook_start_menu_ps, "appFw:seq_start_ps_movie_menu");
        g4pwr_orig_end_mps   = (g4pwr_seq_mps_fn_t)g4pwr_install_tramp8_checked(
            app_base, G4PWR_APPFW_OFF_SEQ_MPS_END, sig_mpe8, (void *)g4pwr_hook_end_menu_ps, "appFw:seq_end_ps_movie_menu");

        static const uint8_t sig_mic16[16] = {
            0x80u, 0xb5u, 0x98u, 0xb0u, 0x02u, 0xafu, 0x07u, 0xf1u,
            0x54u, 0x00u, 0x07u, 0xf1u, 0x2cu, 0x01u, 0x45u, 0xf2u
        };
        uintptr_t p_mic = app_base + G4PWR_APPFW_OFF_MIC_DIR_RUN;
        if (memcmp((const void *)p_mic, sig_mic16, sizeof(sig_mic16)) == 0) {
            patch_thumb_jump((void *)p_mic, (void *)g4pwr_mic_dir_noop, "appFw:seq_mic_dir_noop");
        }
    }
    if (ob5_base != 0u && memcmp((const void *)(ob5_base + G4PWR_OB5_OFF_GET_EV_STATUS), sig_ge8, 8u) == 0) {
        g4pwr_get_ev_status = (g4pwr_get_ev_st_fn_t)((ob5_base + G4PWR_OB5_OFF_GET_EV_STATUS) | 1u);
    }
    logf_("G4PWR_WAKE_ORIENT_INIT: ps=%p panel=(%p,%p) roll=%p mps=(%p,%p) get_ev=%p",
          (void *)g4pwr_orig_pwrsave, (void *)g4pwr_orig_panel_ps, (void *)g4pwr_orig_panel_out,
          (void *)g4pwr_orig_roll_st, (void *)g4pwr_orig_start_mps, (void *)g4pwr_orig_end_mps,
          (void *)g4pwr_get_ev_status);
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

    g4pwr_install_appfw_pwrsave_hooks(app_base, ob5_base);
}

/* =========================================================================
 * WBI1 原生多阶段 OFF_BY_BIS ({0x21,0x3,0x1} -> factor=0x99) 自动固化与可重入快照唤醒状态机
 * ========================================================================= */
#define G4PWR_IM_ELF_ADDR_FSCK_SETTING      0x00009b30u /* im.elf WBI 唤醒 /setting umount + fork/dosfsck */
#define G4PWR_APPFW_OFF_SHUTDOWN_ACC_CTOR   0x01c7e69cu /* shutdown_accessor::ctor(void *self) */
#define G4PWR_APPFW_OFF_SHUTDOWN_ACC_DTOR   0x01c7e6acu /* shutdown_accessor::dtor(void *self) */
#define G4PWR_APPFW_OFF_REQUEST_SHUTDOWN    0x01d1b046u /* shutdown_accessor::request_shutdown(void *self, const uint32_t req[3]) */
#define G4PWR_APPFW_OFF_BIS_SHUTDOWN_REQ    0x02e94194u /* rodata: { 0x21u (OFF_BY_BIS), 0x3u, 0x1u } */

static inline const uint8_t *g4pwr_im_fsck_setting_sig16(void)
{
    static const uint8_t k_sig[16] = {
        0xb0u, 0xb5u, 0xd2u, 0xb0u, 0x26u, 0x4cu, 0x02u, 0xafu,
        0x00u, 0x21u, 0x4fu, 0xf4u, 0x80u, 0x72u, 0x38u, 0x46u
    };
    return k_sig;
}

static inline int g4pwr_verify_appfw_bis_shutdown_abi(uintptr_t app_base)
{
    if (app_base == 0u) {
        return -1;
    }
    static const uint8_t k_sig_ctor[10] = {
        0x02u, 0x4bu, 0x80u, 0xb5u, 0x7bu, 0x44u, 0x00u, 0xafu, 0x03u, 0x60u
    };
    static const uint8_t k_sig_dtor[6] = {
        0x80u, 0xb5u, 0x00u, 0xafu, 0x80u, 0xbdu
    };
    static const uint8_t k_sig_req_shutdown[12] = {
        0xb0u, 0xb5u, 0x86u, 0xb0u, 0x00u, 0xafu, 0x0cu, 0x23u, 0x01u, 0x22u, 0x05u, 0x46u
    };
    static const uint8_t k_sig_bis_rodata[12] = {
        0x21u, 0x00u, 0x00u, 0x00u,
        0x03u, 0x00u, 0x00u, 0x00u,
        0x01u, 0x00u, 0x00u, 0x00u
    };
    if (memcmp((const void *)(app_base + G4PWR_APPFW_OFF_SHUTDOWN_ACC_CTOR), k_sig_ctor, sizeof(k_sig_ctor)) != 0) {
        return -2;
    }
    if (memcmp((const void *)(app_base + G4PWR_APPFW_OFF_SHUTDOWN_ACC_DTOR), k_sig_dtor, sizeof(k_sig_dtor)) != 0) {
        return -3;
    }
    if (memcmp((const void *)(app_base + G4PWR_APPFW_OFF_REQUEST_SHUTDOWN), k_sig_req_shutdown, sizeof(k_sig_req_shutdown)) != 0) {
        return -4;
    }
    if (memcmp((const void *)(app_base + G4PWR_APPFW_OFF_BIS_SHUTDOWN_REQ), k_sig_bis_rodata, sizeof(k_sig_bis_rodata)) != 0) {
        return -5;
    }
    return 0;
}

static inline int g4pwr_invoke_appfw_bis_shutdown(uintptr_t app_base)
{
    int vrc = g4pwr_verify_appfw_bis_shutdown_abi(app_base);
    if (vrc != 0) {
        return vrc;
    }
    typedef void (*acc_ctor_fn_t)(void *self);
    typedef void (*acc_req_fn_t)(void *self, const uint32_t *req3);
    typedef void (*acc_dtor_fn_t)(void *self);

    acc_ctor_fn_t ctor_fn = (acc_ctor_fn_t)((app_base + G4PWR_APPFW_OFF_SHUTDOWN_ACC_CTOR) | 1u);
    acc_req_fn_t  req_fn  = (acc_req_fn_t)((app_base + G4PWR_APPFW_OFF_REQUEST_SHUTDOWN) | 1u);
    acc_dtor_fn_t dtor_fn = (acc_dtor_fn_t)((app_base + G4PWR_APPFW_OFF_SHUTDOWN_ACC_DTOR) | 1u);

    uint64_t acc_storage[8];
    memset(acc_storage, 0, sizeof(acc_storage));
    const uint32_t bis_req[3] = { 0x21u, 0x3u, 0x1u };
    ctor_fn(acc_storage);
    req_fn(acc_storage, bis_req);
    dtor_fn(acc_storage);
    return 0;
}

static inline int g4pwr_is_bis_bootmode(const char *bm)
{
    if (!bm || bm[0] == '\0') {
        return 0;
    }
    for (const char *p = bm; p[0] && p[1] && p[2]; ++p) {
        if ((p[0] == 'B' || p[0] == 'b') &&
            (p[1] == 'I' || p[1] == 'i') &&
            (p[2] == 'S' || p[2] == 's')) {
            return 1;
        }
    }
    return 0;
}

static inline int g4pwr_is_wbi_or_bis_wake(uint32_t suspend_epoch, const char *bm, uint32_t im_mode)
{
    if (suspend_epoch > 0u || im_mode == 4u || im_mode == 8u) {
        return 1;
    }
    if (!bm || bm[0] == '\0') {
        return 0;
    }
    if (g4pwr_is_bis_bootmode(bm)) {
        return 1;
    }
    return (strstr(bm, "wbi") != NULL || strstr(bm, "WBI") != NULL ||
            strstr(bm, "warm") != NULL || strstr(bm, "WARM") != NULL) ? 1 : 0;
}

/**
 * @brief 评估 sequence_power_on(_wbi)::run EXIT 时的唤醒动作
 * @return 0=非休眠唤醒；1=BIS 固化中间阶段（跳过 SD/LIRO/TP 重同步，且不推进 handled_epoch）；
 *         2=正式进入 UI 的 WBI1 / STR 唤醒（按 out_first_for_epoch 执行单次唤醒重同步）
 */
static inline int g4pwr_wbi_wake_decide(
    volatile uint32_t *p_suspend_epoch,
    volatile uint32_t *p_handled_epoch,
    const char *bm,
    uint32_t im_mode,
    int *out_is_bis_intermediate,
    int *out_first_for_epoch,
    uint32_t *out_epoch)
{
    if (out_is_bis_intermediate) *out_is_bis_intermediate = 0;
    if (out_first_for_epoch) *out_first_for_epoch = 0;
    if (out_epoch) *out_epoch = 0u;
    if (!p_suspend_epoch || !p_handled_epoch) {
        return 0;
    }

    uint32_t epoch = __atomic_load_n(p_suspend_epoch, __ATOMIC_ACQUIRE);
    if (!g4pwr_is_wbi_or_bis_wake(epoch, bm, im_mode)) {
        return 0;
    }
    if (epoch == 0u) {
        epoch = __atomic_add_fetch(p_suspend_epoch, 1u, __ATOMIC_ACQ_REL);
    }
    if (out_epoch) {
        *out_epoch = epoch;
    }
    if (g4pwr_is_bis_bootmode(bm)) {
        if (out_is_bis_intermediate) *out_is_bis_intermediate = 1;
        return 1;
    }
    uint32_t prev = __atomic_exchange_n(p_handled_epoch, epoch, __ATOMIC_ACQ_REL);
    if (out_first_for_epoch) {
        *out_first_for_epoch = (prev != epoch) ? 1 : 0;
    }
    return 2;
}

typedef struct {
    int         make_wbi_exists;
    int         safe_mode;
    int         astra_running;
    uint32_t    suspend_epoch;
    const char *bootmode;
    int         poweroff_active;
    int         power_switch_on;
    int         in_main_cnt;
    uint32_t    ui_ok;
    uint32_t    frames;
    uint32_t    mpr_inflight_op;
    int         panel_closed;
} g4pwr_bis_solidify_gate_t;

static inline int g4pwr_eval_bis_solidify_gate(const g4pwr_bis_solidify_gate_t *g)
{
    if (!g || !g->make_wbi_exists) return -1;
    if (g->safe_mode) return -2;
    if (!g->astra_running) return -3;
    if (g->suspend_epoch != 0u) return -4;
    if (g4pwr_is_bis_bootmode(g->bootmode)) return -5;
    if (g->poweroff_active) return -6;
    if (!g->power_switch_on) return -7;
    if (g->in_main_cnt > 1) return -8;
    if (g->ui_ok == 0u || g->frames < 100u) return -9;
    if (g->mpr_inflight_op != 0u) return -10;
    if (g->panel_closed) return -11;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_PWRSAVE_H */
