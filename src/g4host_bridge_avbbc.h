#ifndef G4HOST_BRIDGE_MEDIA_H
#error "Include g4host_bridge_media.h instead of g4host_bridge_avbbc.h directly."
#endif

#ifndef G4HOST_BRIDGE_AVBBC_H
#define G4HOST_BRIDGE_AVBBC_H

/*
 * ============================================================================
 * 模块 1d：AVBBC 编解码 IPC 翻译、0x00c70047 回执桥接与流参数清洗子模块 (A5 拆分)
 *   - Codec::SendMsgToAvbbc PayloadMpr (BgmOpen 0x40->0x34 / BgmStart 0x1c->0x18) 翻译与 0x210 全包观测
 *   - 0x00c70047 osal_reg_msg_queue_cb 抢占屏蔽与四代->五代回执回调透明转发
 *   - 视频/音频录播流参数及 GetMovieRemain / SetMovieRecParam 越界清洗
 * ============================================================================
 */

#ifdef __cplusplus
extern "C" {
#endif

#define G4MEDIA_AVBBC_REPLY_QID       0x00c70047u
#define G4MEDIA_MOVIE_REC_PARAM_SIZE  0x188u
#define G4MEDIA_MOVIE_REMAIN_IN_SIZE  0x3cu
#define G4MEDIA_DEF_MAIN_VQUALITY     0x0eu /* 50000 kbps */
#define G4MEDIA_DEF_SUB_VQUALITY      0x1au /* 9000 kbps proxy */

typedef int  (*g4media_send_msg_to_avbbc_fn_t)(void *payload_mpr, void *payload_codec);
typedef int  (*g4media_osal_reg_msg_queue_cb_fn_t)(uint32_t qid, void *a1, void *cb_fn, void *user_arg);
typedef void (*g4media_avbbc_cb_fn_t)(void *msg, void *user_arg);
typedef int  (*g4media_sig_wait_fn_t)(void *lock, uint32_t timeout_us);

static g4media_send_msg_to_avbbc_fn_t      g4media_orig_send_msg_to_avbbc     = NULL;
static g4media_osal_reg_msg_queue_cb_fn_t  g4media_orig_osal_reg_msg_queue_cb = NULL;
static g4media_avbbc_cb_fn_t               g4media_orig_g4mpr_avbbc_cb        = NULL;
static g4media_sig_wait_fn_t               g4media_orig_avbbc_sig_wait        = NULL;
static volatile uint32_t                   g4media_avbbc_sig_wait_tmo_cnt     = 0u;
static void *volatile                      g4media_mp5_avbbc_cb               = NULL;
static void *volatile                      g4media_mp5_avbbc_cb_arg           = NULL;
static volatile int                        g4media_mp5_avbbc_reg_rc           = -1;
static volatile uint32_t                   g4media_uipc_reg_log_cnt           = 0u;
static volatile uint32_t                   g4media_avbbc_cb_fwd_cnt           = 0u;
static volatile uint32_t                   g4media_avbbc_log_budget           = 256u;

/**
 * @brief 跨代翻译 mpr::Codec::SendMsgToAvbbc PayloadMpr 与共享内存载荷 (五代 BgmOpen 0x40->0x34 / BgmStart 0x1c->0x18)
 */
static inline int g4media_translate_avbbc_send(uint8_t *payload_mpr, uint8_t *virt_buf)
{
    if (payload_mpr == NULL) {
        return 0;
    }
    uint16_t cmd_id     = g4media_rd16(payload_mpr + 0x02u);
    uint32_t payload_sz = g4media_rd32(payload_mpr + 0x08u);
    uint32_t msg_id     = g4media_rd32(payload_mpr + 0x1cu);

    if (msg_id == 0x0230u && cmd_id == 0u && payload_sz == 0x40u) {
        if (virt_buf != NULL) {
            uint32_t ptr_a = g4media_rd32(virt_buf + 0x28u);
            uint32_t ptr_b = g4media_rd32(virt_buf + 0x2cu);
            g4media_wr32(virt_buf + 0x28u, 0u);
            g4media_wr32(virt_buf + 0x2cu, ptr_a);
            g4media_wr32(virt_buf + 0x30u, ptr_b);
            __sync_synchronize();
        }
        g4media_wr32(payload_mpr + 0x08u, 0x34u);
        return 1;
    }

    if (msg_id == 0x0230u && cmd_id == 1u && payload_sz == 0x1cu) {
        g4media_wr32(payload_mpr + 0x08u, 0x18u);
        return 2;
    }

    /* DecChangeSpeed (0x0220 / 0x1620, cmd=2): 四代 libmpr 仅接收 4B，五代发 0x20B */
    if ((msg_id == 0x0220u || msg_id == 0x1620u) && cmd_id == 2u && payload_sz == 0x20u) {
        g4media_wr32(payload_mpr + 0x08u, 4u);
        return 3;
    }

    return 0;
}

static inline uint32_t g4media_clamp_avbbc_sig_wait_us(uintptr_t lr, uintptr_t mp5_base, uint32_t timeout_us)
{
    if (mp5_base != 0u &&
        lr >= mp5_base + 0x0021367cu &&
        lr <  mp5_base + 0x00213764u &&
        timeout_us == 0xffffffffu) {
        return 2500000u;
    }
    return timeout_us;
}

/* libmp5.so @ 0x25408c mpr::pconv::GetVideoBitrate 查表 (kbps; 0=无效) */
static inline uint32_t g4media_video_bitrate_kbps(uint32_t vq)
{
    static const uint32_t k_vbitrate_kbps[54] = {
             0u,      0u,  12000u,      0u,      0u,      0u,  16000u,  21000u,
         25000u,      0u,  60000u,  90000u, 100000u, 150000u,  50000u, 240000u,
        300000u, 600000u,  35000u, 500000u, 250000u,  80000u, 200000u, 220000u,
        440000u,  25000u,   9000u,   3000u,   6000u,   2000u,   1000u,  40000u,
         20000u,  38000u,  70000u,  75000u, 125000u, 140000u, 260000u, 400000u,
        520000u,  30000u,  13000u,  42000u,  45000u,  84000u, 280000u,  89000u,
         93000u, 111000u, 185000u, 222000u, 384000u, 480000u
    };
    return (vq < (sizeof(k_vbitrate_kbps) / sizeof(k_vbitrate_kbps[0]))) ? k_vbitrate_kbps[vq] : 0u;
}

/* libmp5.so @ 0x110f54 MovieRemain::GetAudioBitrate 有效区间校验 */
static inline int g4media_is_valid_audio_param(uint32_t comb, uint32_t ch)
{
    return (comb <= 4u && ch >= 1u && ch <= 4u) ? 1 : 0;
}

static inline uint32_t g4media_sanitize_stream_fields(uint8_t *p_st, uint8_t *p_vq, uint8_t *p_fps,
                                                      uint8_t *p_ac, uint8_t *p_ach,
                                                      uint32_t def_vq, uint32_t def_fps,
                                                      uint32_t def_ac, uint32_t def_ach,
                                                      uint32_t bit_shift)
{
    uint32_t mask = 0u;
    if (p_st && g4media_rd32(p_st) >= 0xcu) {
        g4media_wr32(p_st, 1u);
        mask |= (1u << bit_shift);
    }
    if (p_vq && g4media_video_bitrate_kbps(g4media_rd32(p_vq)) == 0u) {
        g4media_wr32(p_vq, def_vq);
        mask |= (2u << bit_shift);
    }
    if (p_fps && g4media_rd32(p_fps) >= 0xcu) {
        g4media_wr32(p_fps, def_fps);
        mask |= (4u << bit_shift);
    }
    if (p_ac && p_ach) {
        uint32_t ac = g4media_rd32(p_ac);
        uint32_t ach = g4media_rd32(p_ach);
        if (!g4media_is_valid_audio_param(ac, ach)) {
            if (ac > 4u) {
                g4media_wr32(p_ac, def_ac);
                mask |= (8u << bit_shift);
            }
            if (ach < 1u || ach > 4u) {
                g4media_wr32(p_ach, def_ach);
                mask |= (16u << bit_shift);
            }
        }
    }
    return mask;
}

static inline void g4media_sanitize_movie_rec_param(uint8_t *p, size_t len, uint32_t *out_fixed_mask)
{
    uint32_t mask = 0u;
    if (p != NULL && len >= G4MEDIA_MOVIE_REC_PARAM_SIZE) {
        if (p[0x00u] != 0u) {
            p[0x00u] = 0u;
            mask |= (1u << 16);
        }
        if (p[0x0cu] != 0u) {
            p[0x0cu] = 0u;
            mask |= (1u << 17);
        }
        if (p[0x24u] != 1u) {
            p[0x24u] = 1u;
            mask |= (1u << 18);
        }
        if (g4media_rd32(p + 0x28u) != 0u) {
            g4media_wr32(p + 0x28u, 0u);
            mask |= (1u << 19);
        }
        if (p[0x38u] != 0u) {
            p[0x38u] = 0u;
            mask |= (1u << 20);
        }
        mask |= g4media_sanitize_stream_fields(
            p + 0x128u, p + 0x12cu, p + 0x130u, p + 0x13cu, p + 0x140u,
            G4MEDIA_DEF_MAIN_VQUALITY, 0u, 0u, 2u, 0u);
        if (p[0x156u] != 0u) {
            mask |= g4media_sanitize_stream_fields(
                p + 0x158u, p + 0x15cu, p + 0x160u, p + 0x16cu, p + 0x170u,
                G4MEDIA_DEF_SUB_VQUALITY, 6u, 3u, 1u, 5u);
            p[0x156u] = 0u;
            mask |= (1u << 21);
        }
    }
    if (out_fixed_mask) {
        *out_fixed_mask = mask;
    }
}

static inline void g4media_sanitize_movie_remain_in(uint8_t *p, size_t len, uint32_t *out_fixed_mask)
{
    uint32_t mask = 0u;
    if (p != NULL && len >= G4MEDIA_MOVIE_REMAIN_IN_SIZE) {
        mask |= g4media_sanitize_stream_fields(
            p + 0x0cu, p + 0x14u, p + 0x10u, p + 0x18u, p + 0x1cu,
            G4MEDIA_DEF_MAIN_VQUALITY, 0u, 0u, 2u, 0u);
        if (p[0x20u] != 0u) {
            mask |= g4media_sanitize_stream_fields(
                p + 0x28u, p + 0x30u, p + 0x2cu, p + 0x34u, p + 0x38u,
                G4MEDIA_DEF_SUB_VQUALITY, 6u, 3u, 1u, 5u);
            p[0x20u] = 0u;
            mask |= (1u << 21);
        }
    }
    if (out_fixed_mask) {
        *out_fixed_mask = mask;
    }
}

static int g4media_hook_osal_reg_msg_queue_cb(uint32_t qid, void *a1, void *cb_fn, void *user_arg)
{
    int rc = g4media_orig_osal_reg_msg_queue_cb
        ? g4media_orig_osal_reg_msg_queue_cb(qid, a1, cb_fn, user_arg)
        : -1;
    uint32_t ucnt = __atomic_add_fetch(&g4media_uipc_reg_log_cnt, 1u, __ATOMIC_RELAXED);
    if (ucnt <= 16u || qid == G4MEDIA_AVBBC_REPLY_QID) {
        logf_("G4_MEDIA_UIPC: osal_reg_msg_queue_cb(qid=0x%08x, a1=%p, cb=%p, arg=%p) -> rc=0x%x (%d)",
              qid, a1, cb_fn, user_arg, (unsigned)rc, rc);
    }
    if (qid == G4MEDIA_AVBBC_REPLY_QID && cb_fn != NULL) {
        int is_g4_cb = (g4media_mpr_base != 0u &&
                        (((uintptr_t)cb_fn & ~(uintptr_t)1u) == (g4media_mpr_base + 0x00372d9cu)));
        if (!is_g4_cb) {
            __atomic_store_n(&g4media_mp5_avbbc_cb_arg, user_arg, __ATOMIC_RELEASE);
            __atomic_store_n(&g4media_mp5_avbbc_reg_rc, rc, __ATOMIC_RELEASE);
            __atomic_store_n(&g4media_mp5_avbbc_cb, cb_fn, __ATOMIC_RELEASE);
            if (rc != 0) {
                logf_("G4_MEDIA_AVBBC: 0x00c70047 已被四代占位 (orig_rc=%d)，启用 libmpr:0x00372d9c -> 五代 cb=%p 转发并返回 0",
                      rc, cb_fn);
                return 0;
            }
        }
    }
    return rc;
}

static void g4media_hook_g4mpr_avbbc_cb(void *msg, void *user_arg)
{
    g4media_avbbc_cb_fn_t mp5_cb = (g4media_avbbc_cb_fn_t)__atomic_load_n(&g4media_mp5_avbbc_cb, __ATOMIC_ACQUIRE);
    int reg_rc = __atomic_load_n(&g4media_mp5_avbbc_reg_rc, __ATOMIC_ACQUIRE);
    uint32_t cnt = __atomic_add_fetch(&g4media_avbbc_cb_fwd_cnt, 1u, __ATOMIC_RELAXED);
    uint32_t mid = msg ? g4media_rd32((const uint8_t *)msg + 0x1cu) : 0u;
    uint16_t cid = msg ? g4media_rd16((const uint8_t *)msg + 0x02u) : 0u;

    if (mp5_cb != NULL) {
        void *mp5_arg = __atomic_load_n(&g4media_mp5_avbbc_cb_arg, __ATOMIC_ACQUIRE);
        if (cnt <= 64u || (cnt % 50u) == 0u) {
            logf_("G4_MEDIA_AVBBC_CB #%u: 转发四代 0x00c70047 回执 (msg=%p mid=0x%x cid=0x%x reg_rc=%d) -> 五代 cb=%p arg=%p",
                  cnt, msg, mid, (unsigned)cid, reg_rc, (void *)mp5_cb, mp5_arg);
        }
        mp5_cb(msg, mp5_arg);
        return;
    }

    if (cnt <= 16u) {
        logf_("G4_MEDIA_AVBBC_CB #%u: 五代 cb 尚未捕获，透传四代 (msg=%p mid=0x%x cid=0x%x)",
              cnt, msg, mid, (unsigned)cid);
    }
    if (g4media_orig_g4mpr_avbbc_cb != NULL) {
        g4media_orig_g4mpr_avbbc_cb(msg, user_arg);
    }
}

static int g4media_wrap_codec_send_msg_to_avbbc(void *payload_mpr, void *payload_codec)
{
    uint8_t *pm = (uint8_t *)payload_mpr;
    uint16_t cmd_id   = pm ? g4media_rd16(pm + 0x02u) : 0u;
    uint32_t phys_buf = pm ? g4media_rd32(pm + 0x04u) : 0u;
    uint32_t orig_sz  = pm ? g4media_rd32(pm + 0x08u) : 0u;
    uint8_t  codec_t  = pm ? pm[0x10u] : 0u;
    uint8_t  file_fmt = pm ? pm[0x14u] : 0u;
    uint32_t msg_id   = pm ? g4media_rd32(pm + 0x1cu) : 0u;
    uint32_t virt_u32 = pm ? g4media_rd32(pm + 0x20u) : 0u;
    int virt_safe = (virt_u32 >= 0x10000u && virt_u32 < 0xf0000000u && (virt_u32 & 3u) == 0u);
    uint8_t *virt_buf = virt_safe ? (uint8_t *)(uintptr_t)virt_u32 : NULL;

    int tr = g4media_translate_avbbc_send(pm, virt_buf);
    uint32_t new_sz = pm ? g4media_rd32(pm + 0x08u) : 0u;
    if (msg_id == 0x210u && (cmd_id == 0u || cmd_id == 1u)) {
        g4media_codec_audio_shadow_invalidate();
    }

    int do_log = 0;
    uint32_t b = __atomic_load_n(&g4media_avbbc_log_budget, __ATOMIC_RELAXED);
    while (b > 0u) {
        if (__sync_bool_compare_and_swap(&g4media_avbbc_log_budget, b, b - 1u)) {
            do_log = 1;
            break;
        }
        b = __atomic_load_n(&g4media_avbbc_log_budget, __ATOMIC_RELAXED);
    }

    if (do_log) {
        if (virt_buf != NULL && new_sz >= 4u && new_sz <= 0x100000u) {
            uint32_t dump_sz = (new_sz < 32u) ? new_sz : 32u;
            uint32_t v[8] = { 0u };
            uint32_t n_dw = dump_sz / 4u;
            for (uint32_t i = 0u; i < n_dw && i < 8u; i++) {
                v[i] = g4media_rd32(virt_buf + i * 4u);
            }
            logf_("G4_MEDIA_AVBBC_TX: msg=0x%x cmd=0x%x codec=0x%x fmt=0x%x sz=0x%x->0x%x phys=0x%x virt=%p tr=%d v0..7=[0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x]",
                  msg_id, (unsigned)cmd_id, (unsigned)codec_t, (unsigned)file_fmt,
                  orig_sz, new_sz, phys_buf, (void *)virt_buf, tr,
                  v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
            if (msg_id == 0x210u && new_sz > 32u) {
                uint32_t max_sz = (new_sz < 0x80u) ? new_sz : 0x80u;
                uint32_t total_dw = max_sz / 4u;
                for (uint32_t off_dw = 8u; off_dw < total_dw; off_dw += 8u) {
                    uint32_t n_left = total_dw - off_dw;
                    if (n_left > 8u) n_left = 8u;
                    char hex_buf[144];
                    size_t pos = 0u;
                    hex_buf[0] = '\0';
                    for (uint32_t i = 0u; i < n_left; i++) {
                        uint32_t word = g4media_rd32(virt_buf + (off_dw + i) * 4u);
                        int w = snprintf(hex_buf + pos, sizeof(hex_buf) - pos,
                                         "%s0x%x", (i > 0u) ? " " : "", word);
                        if (w <= 0 || (size_t)w >= sizeof(hex_buf) - pos) {
                            break;
                        }
                        pos += (size_t)w;
                    }
                    logf_("G4_MEDIA_AVBBC_TX[0x210 cmd=0x%x +0x%02x n=%u]: [%s]",
                          (unsigned)cmd_id, (unsigned)(off_dw * 4u), (unsigned)n_left, hex_buf);
                }
            }
        } else {
            logf_("G4_MEDIA_AVBBC_TX: msg=0x%x cmd=0x%x codec=0x%x fmt=0x%x sz=0x%x->0x%x phys=0x%x virt=%p tr=%d",
                  msg_id, (unsigned)cmd_id, (unsigned)codec_t, (unsigned)file_fmt,
                  orig_sz, new_sz, phys_buf, (void *)virt_buf, tr);
        }
    }

    int rc = g4media_orig_send_msg_to_avbbc ? g4media_orig_send_msg_to_avbbc(payload_mpr, payload_codec) : -1;

    if (do_log) {
        const uint8_t *pc = (const uint8_t *)payload_codec;
        uint32_t rep0 = pc ? g4media_rd32(pc + 0x00u) : 0u;
        uint32_t rep1 = pc ? g4media_rd32(pc + 0x04u) : 0u;
        logf_("G4_MEDIA_AVBBC_RX: msg=0x%x cmd=0x%x -> rc=%d rep=[0x%x 0x%x]",
              msg_id, (unsigned)cmd_id, rc, rep0, rep1);
    }
    return rc;
}

static int g4media_wrap_avbbc_sig_wait(void *lock, uint32_t timeout_us)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uint32_t eff = g4media_clamp_avbbc_sig_wait_us(lr, g4media_mp5_base, timeout_us);
    int rc = g4media_orig_avbbc_sig_wait ? g4media_orig_avbbc_sig_wait(lock, eff) : -1;
    if (eff != timeout_us && rc != 0) {
        uint32_t tc = __sync_add_and_fetch(&g4media_avbbc_sig_wait_tmo_cnt, 1u);
        if (tc <= 16u) {
            logf_("G4_MEDIA_AVBBC_WAIT_TMO #%u: SendMsgToAvbbc wait(%uus) rc=%d", tc, eff, rc);
        }
    }
    return rc;
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_AVBBC_H */
