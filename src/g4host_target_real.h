/*
 * Auto-extracted Real-device target adapter sections from appFwBoot_g4host.c (A2).
 * Guarded by single-use G4HOST_TARGET_REAL_PHASE_* macros to preserve C declaration order.
 */

#ifdef G4HOST_TARGET_REAL_PHASE_HANDOFF
/* Real device Gen4->Gen5 handoff & input activation */
#ifdef ZVE10_REAL_DEVICE
/* =========================================================================
 * 真机 (ZVE10_REAL_DEVICE) Gen4->Gen5 安全交接、纯透传链路观测与输入激活
 * 严禁跳过物理显示或伪造成功返回值，所有钩子仅如实观测并透传原生结果
 * ========================================================================= */
static volatile uint32_t g_real_drawfb_done_cnt = 0;
static volatile uint32_t g_real_present_cnt = 0;
static volatile int      g_real_in_init_done = 0;

typedef void (*real_draw_fb_fn_t)(void *ge);
typedef uintptr_t (*real_fn4_t)(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);

static real_draw_fb_fn_t          g_real_orig_ob5_drawfb = NULL;
static real_fn4_t                 g_real_orig_ob5_present = NULL;

typedef int (*real_wait_thread_exit_fn_t)(uint32_t th_handle);
typedef int (*real_osal_rcv_msg_tmo_fn_t)(uint32_t qid, void **out_msg, int32_t tmo);
typedef int (*real_osal_snd_msg_fn_t)(uint32_t qid, void *msg);
typedef int (*real_osal_free_msg_fn_t)(uint32_t qid, void *msg);
typedef int (*real_osal_unreg_cb_fn_t)(uint32_t qid, uint32_t cb_handle);
typedef int (*g4_send_sentinel_fn_t)(void *self, uint32_t qid, const void *buf,
                                     uint32_t len, uint32_t flags, uint32_t sender_qid);

#ifndef ZVE10_USB_SANDBOX
static int real_count_threads_with_prefix(const char *prefix)
{
    if (!prefix || !prefix[0]) return 0;
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return -1;
    size_t plen = strlen(prefix);
    int cnt = 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char cpath[64], comm[64];
        snprintf(cpath, sizeof(cpath), "/proc/self/task/%s/comm", de->d_name);
        int fd = open(cpath, O_RDONLY);
        if (fd >= 0) {
            ssize_t n = read(fd, comm, sizeof(comm) - 1);
            close(fd);
            if (n > 0) {
                comm[n] = '\0';
                if (comm[n - 1] == '\n') comm[n - 1] = '\0';
                if (strncmp(comm, prefix, plen) == 0) {
                    cnt++;
                }
            }
        }
    }
    closedir(dir);
    return cnt;
}

static void real_drain_sentinel_queue(uint32_t qid,
                                      real_osal_rcv_msg_tmo_fn_t pRcvTmo,
                                      real_osal_free_msg_fn_t pFreeMsg,
                                      real_osal_snd_msg_fn_t pSndMsg,
                                      const char *tag)
{
    if (!pRcvTmo || !pFreeMsg) return;
    for (int k = 0; k < 4; k++) {
        void *tmp = NULL;
        int rrc = pRcvTmo(qid, &tmp, 0);
        if (rrc != 0 || !tmp) break;
        uint32_t sender = *(const volatile uint32_t *)((uintptr_t)tmp - 4u);
        if (sender == qid) {
            pFreeMsg(qid, tmp);
            logf_("G4_INPUT_RETIRE: %s 排空并释放残留退出哨兵 (qid=0x%08x)", tag, qid);
        } else {
            logf_("G4_INPUT_RETIRE_WARN: %s 非阻塞排空检测到非哨兵消息 (qid=0x%08x sender=0x%08x)，原样回投队列",
                  tag, qid, sender);
            if (pSndMsg) {
                (void)pSndMsg(qid, tmp);
            }
            break;
        }
    }
}

static void g4_stop_one_input_thread(uintptr_t g4base, void *obj, uint32_t handle_off,
                                     uint32_t qid, uint32_t payload_len,
                                     const char *comm_prefix, const char *tag)
{
    if (!g4base || (uintptr_t)obj <= 0x10000u || payload_len > 32u) return;

    static const unsigned char exp_send[8] = {0x2du, 0xe9u, 0xf0u, 0x47u, 0x8au, 0xb0u, 0x04u, 0xafu};
    const uintptr_t send_addr = g4base + 0x008c0db8u;
    if (memcmp((const void *)send_addr, exp_send, 8) != 0) {
        logf_("G4_INPUT_RETIRE_WARN: libObj+0x8c0db8 前言字节不匹配，跳过 %s", tag);
        return;
    }

    real_wait_thread_exit_fn_t pWaitExit = (real_wait_thread_exit_fn_t)dlsym(RTLD_DEFAULT, "osal_wait_thread_exit");
    real_osal_rcv_msg_tmo_fn_t pRcvTmo   = (real_osal_rcv_msg_tmo_fn_t)dlsym(RTLD_DEFAULT, "osal_rcv_msg_tmo");
    real_osal_free_msg_fn_t    pFreeMsg  = (real_osal_free_msg_fn_t)dlsym(RTLD_DEFAULT, "osal_free_msg");
    real_osal_snd_msg_fn_t     pSndMsg   = (real_osal_snd_msg_fn_t)dlsym(RTLD_DEFAULT, "osal_snd_msg");

    uint32_t th_handle = *(volatile uint32_t *)((uintptr_t)obj + handle_off);
    if (th_handle == 0u) {
        logf_("G4_INPUT_RETIRE: %s (obj+0x%x) 句柄为 0，跳过发哨兵", tag, handle_off);
        return;
    }

    int before_cnt = real_count_threads_with_prefix(comm_prefix);
    if (before_cnt == 0) {
        logf_("G4_INPUT_RETIRE: %s 线程已不存在 (%s before=0, qid=0x%08x)，跳过发哨兵",
              tag, comm_prefix, qid);
        return;
    }
    uint8_t zero_buf[32];
    memset(zero_buf, 0, sizeof(zero_buf));

    uint64_t t0 = g5_msec_now();
    g4_send_sentinel_fn_t send_sentinel = (g4_send_sentinel_fn_t)(send_addr | 1u);
    int send_ok = send_sentinel(obj, qid, zero_buf, payload_len, 0u, qid);
    if (!send_ok) {
        logf_("G4_INPUT_RETIRE_WARN: %s 发送退出哨兵失败 (qid=0x%08x handle=0x%x)", tag, qid, th_handle);
        return;
    }

    int retired = 0;
    int after_cnt = before_cnt;
    if (before_cnt > 0) {
        for (int i = 0; i < 30; i++) {
            usleep(10000);
            after_cnt = real_count_threads_with_prefix(comm_prefix);
            if (after_cnt >= 0 && after_cnt < before_cnt) {
                retired = 1;
                break;
            }
        }
    }

    uint64_t dt = g5_msec_now() - t0;
    if (retired) {
        int wrc = pWaitExit ? pWaitExit(th_handle) : -1;
        *(volatile uint32_t *)((uintptr_t)obj + handle_off) = 0u;
        logf_("G4_INPUT_RETIRE: %s 已优雅退役 (%s %d->%d, qid=0x%08x, wait_rc=%d, %llu ms)",
              tag, comm_prefix, before_cnt, after_cnt, qid, wrc, (unsigned long long)dt);
    } else if (before_cnt < 0) {
        logf_("G4_INPUT_RETIRE_WARN: %s 无法读取线程列表 (%s before=%d, qid=0x%08x)，跳过 wait 并排空哨兵",
              tag, comm_prefix, before_cnt, qid);
        real_drain_sentinel_queue(qid, pRcvTmo, pFreeMsg, pSndMsg, tag);
    } else {
        logf_("G4_INPUT_RETIRE_WARN: %s 300ms 等待线程数未下降 (%s before=%d after=%d, qid=0x%08x)，跳过 wait 并排空哨兵",
              tag, comm_prefix, before_cnt, after_cnt, qid);
        real_drain_sentinel_queue(qid, pRcvTmo, pFreeMsg, pSndMsg, tag);
    }
}

static void g4_unreg_g4_input_uipc_callbacks(uintptr_t g4base, void *pIn)
{
    if (!g4base || (uintptr_t)pIn <= 0x10000u) return;
    real_osal_unreg_cb_fn_t pUnreg = (real_osal_unreg_cb_fn_t)dlsym(RTLD_DEFAULT, "osal_unreg_msg_queue_cb");
    if (pUnreg) {
        static const struct {
            uint32_t qid;
            uint32_t off;
        } cbs[3] = {
            { 0x007a0027u, 0x214u },
            { 0x007a0029u, 0x218u },
            { 0x007a0028u, 0x21cu },
        };
        for (unsigned i = 0u; i < 3u; i++) {
            volatile uint32_t *p_h = (volatile uint32_t *)((uintptr_t)pIn + cbs[i].off);
            uint32_t h = *p_h;
            if (h != 0u) {
                int urc = pUnreg(cbs[i].qid, h);
                *p_h = 0u;
                logf_("G4_INPUT_RETIRE: 注销 Gen4 InfraInput UIPC 回调 qid=0x%08x handle=0x%x -> rc=%d",
                      cbs[i].qid, h, urc);
            }
        }
    }
    /* 对齐 ~InfraInput(0x8c1b66 -> 0x8c166c) 释放 0x007a018c 同步队列回调 */
    static const uint8_t sig_unreg_7a018c[4] = { 0x90u, 0xb5u, 0x85u, 0xb0u };
    uintptr_t fn_unreg_8c = g4base + 0x008c166cu;
    if (memcmp((const void *)fn_unreg_8c, sig_unreg_7a018c, sizeof(sig_unreg_7a018c)) == 0) {
        ((void (*)(void))(fn_unreg_8c | 1u))();
        logf_("G4_INPUT_RETIRE: 已调用 libObj+0x8c166c 释放 0x007a018c 同步回调");
    }
}

static void g4_stop_flag_input_thread(void *obj, uint32_t handle_off, uint32_t flag_off,
                                      const char *comm_prefix, const char *tag)
{
    if ((uintptr_t)obj <= 0x10000u) return;
    volatile uint32_t *p_th = (volatile uint32_t *)((uintptr_t)obj + handle_off);
    uint32_t th_handle = *p_th;
    *(volatile uint8_t *)((uintptr_t)obj + flag_off) = 0u;
    __sync_synchronize();
    if (th_handle == 0u) return;

    int before_cnt = real_count_threads_with_prefix(comm_prefix);
    if (before_cnt <= 0) {
        return;
    }
    int retired = 0;
    int after_cnt = before_cnt;
    uint64_t t0 = g5_msec_now();
    for (int i = 0; i < 10; i++) {
        usleep(10000);
        after_cnt = real_count_threads_with_prefix(comm_prefix);
        if (after_cnt >= 0 && after_cnt < before_cnt) {
            retired = 1;
            break;
        }
    }
    if (retired) {
        real_wait_thread_exit_fn_t pWaitExit = (real_wait_thread_exit_fn_t)dlsym(RTLD_DEFAULT, "osal_wait_thread_exit");
        int wrc = pWaitExit ? pWaitExit(th_handle) : -1;
        *p_th = 0u;
        logf_("G4_INPUT_RETIRE: %s 已优雅退役 (%s %d->%d, wait_rc=%d, %llu ms)",
              tag, comm_prefix, before_cnt, after_cnt, wrc, (unsigned long long)(g5_msec_now() - t0));
    } else {
        logf_("G4_INPUT_RETIRE: %s 已置停机标志 (+0x%x=0, %s=%d)，跳过阻塞等待",
              tag, flag_off, comm_prefix, after_cnt);
    }
}

static void g4_retire_duplicate_input_threads(uintptr_t g4base)
{
    if (!g4base) return;
    uintptr_t tp_slot = 0, in_slot = 0;
    void *pTp = g4input_read_singleton_from_getinst(
        g_hLibObj_real, g4base, "_ZN7InfraTp11GetInstanceEv", 0x008b9d55u, 0x014924b0u, &tp_slot);
    void *pIn = g4input_read_singleton_from_getinst(
        g_hLibObj_real, g4base, "_ZN10InfraInput11GetInstanceEv", 0x008c22a1u, 0x014924dcu, &in_slot);
    logf_("G4_INPUT_RETIRE: 扫描 Gen4 输入单例 pInfraTp=%p (slot=+0x%lx) pInfraInput=%p (slot=+0x%lx)",
          pTp, tp_slot ? (unsigned long)(tp_slot - g4base) : 0ul,
          pIn, in_slot ? (unsigned long)(in_slot - g4base) : 0ul);

    if ((uintptr_t)pTp > 0x10000u) {
        /* 触屏已交由五代 libOb5:InfraTp 原生独占，先于五代启动前干净退役四代 I-TpMain/I-TpRecv 防止双活抢占 0x007b0026/0x007b002b */
        g4_stop_one_input_thread(g4base, pTp, 0x28u, 0x007b002bu, 0x0cu, "I-TpMain", "I-TpMain");
        g4_stop_one_input_thread(g4base, pTp, 0x24u, 0x007b0026u, 0x10u, "I-TpRecv", "I-TpRecv");
    }
    if ((uintptr_t)pIn > 0x10000u) {
        /* 对齐 ~InfraInput(0x008c1b1c): 先卸 UIPC 回调与 Repeat/ILog 线程，再用真实内核线程名前缀 "I-InputMain" 退役 0x007a804c */
        g4_unreg_g4_input_uipc_callbacks(g4base, pIn);
        g4_stop_flag_input_thread(pIn, 0x60u, 0x64u, "I-InputILog", "I-InputILog");
        g4_stop_flag_input_thread(pIn, 0x48u, 0x4cu, "I-InputRepeat", "I-InputRepeat");
        g4_stop_one_input_thread(g4base, pIn, 0x2cu, 0x007a0020u, 0x10u, "I-InputRecv", "I-InputRecv");
        g4_stop_one_input_thread(g4base, pIn, 0x78u, 0x007a804cu, 0x18u, "I-InputMain", "I-InputMain");
    }

    real_osal_rcv_msg_tmo_fn_t pRcvTmo  = (real_osal_rcv_msg_tmo_fn_t)dlsym(RTLD_DEFAULT, "osal_rcv_msg_tmo");
    real_osal_free_msg_fn_t    pFreeMsg = (real_osal_free_msg_fn_t)dlsym(RTLD_DEFAULT, "osal_free_msg");
    real_osal_snd_msg_fn_t     pSndMsg  = (real_osal_snd_msg_fn_t)dlsym(RTLD_DEFAULT, "osal_snd_msg");
    static const struct {
        uint32_t qid;
        const char *name;
    } qs[4] = {
        { 0x007b002bu, "final-TpMain" },
        { 0x007b0026u, "final-TpRecv" },
        { 0x007a0020u, "final-InputRecv" },
        { 0x007a804cu, "final-InputMain" },
    };
    for (unsigned i = 0; i < 4; i++) {
        real_drain_sentinel_queue(qs[i].qid, pRcvTmo, pFreeMsg, pSndMsg, qs[i].name);
    }
}
#endif

/* 释放前先记录 Gen4 pInfraTp 硬件工作模式与参数，供五代 InfraTp 继承 */
static volatile int      g_g4_tp_saved_valid = 0;
static volatile uint32_t g_g4_tp_saved_mode  = 0;
static volatile uint32_t g_g4_tp_saved_s0    = 0;
static volatile uint32_t g_g4_tp_saved_s1    = 0;
static volatile uint32_t g_g4_tp_saved_s2    = 0;
static volatile uint8_t  g_g4_tp_saved_sus   = 0;
static volatile uint8_t  g_g4_tp_saved_dir0  = 1;
static volatile uint8_t  g_g4_tp_saved_dir1  = 1;
static volatile uint8_t  g_g4_tp_saved_sw    = 0;
static volatile uint8_t  g_g4_tp_saved_raw   = 0;
static volatile uint8_t  g_g4_tp_saved_calib_valid = 0;
static volatile uint32_t g_g4_tp_saved_area[4]     = { 0u, 0u, 0u, 0u };
static volatile uint32_t g_g4_tp_saved_max[2]      = { 0u, 0u };
static volatile int32_t  g_g4_tp_saved_disp_min[2] = { 0, 0 };
static volatile int32_t  g_g4_tp_saved_raw_min[2]  = { 0, 0 };
static volatile int32_t  g_g4_tp_saved_disp_max[2] = { 0, 0 };
static volatile int32_t  g_g4_tp_saved_raw_max[2]  = { 0, 0 };
static volatile int32_t  g_g4_tp_saved_scale[2]    = { 0, 0 };

static void g5_apply_g4_tp_calib(void *pG5Tp, const char *stage)
{
    if (!pG5Tp || !g_g4_tp_saved_valid) return;

    int has_scale = (g_g4_tp_saved_scale[0] > 0 && g_g4_tp_saved_scale[1] > 0);
    int has_area  = ((g_g4_tp_saved_area[0] | g_g4_tp_saved_area[1] |
                      g_g4_tp_saved_area[2] | g_g4_tp_saved_area[3]) != 0u);
    int has_max   = (g_g4_tp_saved_max[0] > 0u && g_g4_tp_saved_max[1] > 0u);

    if (!g_g4_tp_saved_calib_valid && !has_scale && !has_area) {
        logf_("REAL_INPUT [%s]: 四代 InfraTp 校准参数为空，保留 libOb5 默认参数",
              stage ? stage : "?");
        return;
    }

    uintptr_t base = (uintptr_t)pG5Tp;
    /* 严格只写入 +0x34 与 +0x48..+0x84 校准标量区；+0x88 起为 C++ 触摸队列容器子对象，严禁越界覆写 */
    if (has_area) {
        *(volatile uint32_t *)(base + 0x48u) = g_g4_tp_saved_area[0];
        *(volatile uint32_t *)(base + 0x4cu) = g_g4_tp_saved_area[1];
        *(volatile uint32_t *)(base + 0x50u) = g_g4_tp_saved_area[2];
        *(volatile uint32_t *)(base + 0x54u) = g_g4_tp_saved_area[3];
    }
    if (has_max) {
        *(volatile uint32_t *)(base + 0x58u) = g_g4_tp_saved_max[0];
        *(volatile uint32_t *)(base + 0x5cu) = g_g4_tp_saved_max[1];
    }
    if (has_scale) {
        *(volatile int32_t *)(base + 0x60u) = g_g4_tp_saved_disp_min[0];
        *(volatile int32_t *)(base + 0x64u) = g_g4_tp_saved_disp_min[1];
        *(volatile int32_t *)(base + 0x68u) = g_g4_tp_saved_raw_min[0];
        *(volatile int32_t *)(base + 0x6cu) = g_g4_tp_saved_raw_min[1];
        *(volatile int32_t *)(base + 0x70u) = g_g4_tp_saved_disp_max[0];
        *(volatile int32_t *)(base + 0x74u) = g_g4_tp_saved_disp_max[1];
        *(volatile int32_t *)(base + 0x78u) = g_g4_tp_saved_raw_max[0];
        *(volatile int32_t *)(base + 0x7cu) = g_g4_tp_saved_raw_max[1];
        *(volatile int32_t *)(base + 0x80u) = g_g4_tp_saved_scale[0];
        *(volatile int32_t *)(base + 0x84u) = g_g4_tp_saved_scale[1];
        *(volatile uint8_t *)(base + 0x34u) = g_g4_tp_saved_calib_valid ? g_g4_tp_saved_calib_valid : 1u;
    } else if (g_g4_tp_saved_calib_valid) {
        *(volatile uint8_t *)(base + 0x34u) = g_g4_tp_saved_calib_valid;
    }
    __sync_synchronize();

    logf_("REAL_INPUT [%s]: 已继承 Gen4 InfraTp 校准 -> valid=%u area=(%u,%u,%u,%u) max=(%u,%u) disp=(%d,%d)..(%d,%d) raw=(%d,%d)..(%d,%d) scale=(%d,%d)",
          stage ? stage : "?",
          (unsigned)*(const volatile uint8_t *)(base + 0x34u),
          *(const volatile uint32_t *)(base + 0x48u), *(const volatile uint32_t *)(base + 0x4cu),
          *(const volatile uint32_t *)(base + 0x50u), *(const volatile uint32_t *)(base + 0x54u),
          *(const volatile uint32_t *)(base + 0x58u), *(const volatile uint32_t *)(base + 0x5cu),
          *(const volatile int32_t *)(base + 0x60u), *(const volatile int32_t *)(base + 0x64u),
          *(const volatile int32_t *)(base + 0x70u), *(const volatile int32_t *)(base + 0x74u),
          *(const volatile int32_t *)(base + 0x68u), *(const volatile int32_t *)(base + 0x6cu),
          *(const volatile int32_t *)(base + 0x78u), *(const volatile int32_t *)(base + 0x7cu),
          *(const volatile int32_t *)(base + 0x80u), *(const volatile int32_t *)(base + 0x84u));
}

#ifndef ZVE10_USB_SANDBOX
static void g4_handoff_real_device(void)
{
    if (g_g4_handoff_done) return;
    g_g4_handoff_done = 1;
    uintptr_t g4base = g_libobj_base_real;
    void *hObj = g_hLibObj_real;
    (void)hObj;
    if (!g4base) {
        logf_("G4_HANDOFF: 跳过（libObj 基址未初始化）");
        return;
    }
    logf_("G4_HANDOFF: 开始安全释放 Gen4 独占硬件与输入队列 (libObj=%p)...", (void *)g4base);

    /* [1/5] 通知条件停靠线程允许退出，并调用 libObj:rm_exit(0x774111) 回收 rm_kick_thread/rqueue/dmpgles2 */
    g_real_handoff_stage = "1_rm_wake";
    pthread_mutex_lock(&g_g4_rm_mtx);
    g_g4_rm_allow_exit = 1;
    pthread_cond_broadcast(&g_g4_rm_cv);
    pthread_mutex_unlock(&g_g4_rm_mtx);
    usleep(20000);

    g_real_handoff_stage = "2_rm_exit_774111";
    typedef int (*g4_void_fn_t)(void);
    uint64_t t0 = g5_msec_now();
    int rm_rc = ((g4_void_fn_t)(g4base + 0x774111u))();
    logf_("G4_HANDOFF [1/5]: libObj:rm_exit(0x774111) rc=%d elapsed=%llu ms",
          rm_rc, (unsigned long long)(g5_msec_now() - t0));

    /* [2/5] 释放 grm SystemImpl: 调用 libObj:grm_term(0x6f923d) 彻底释放 OSD/GPE 图层仲裁，使五代 libOb5 成功创建 Window Surface */
    g_real_handoff_stage = "3_grm_term";
    t0 = g5_msec_now();
    int grm_rc = ((g4_void_fn_t)(g4base + 0x6f923du))();
    logf_("G4_HANDOFF [2/5]: libObj:grm_term(0x6f923d) rc=%d elapsed=%llu ms (OSD 图层仲裁已成功释放)",
          grm_rc, (unsigned long long)(g5_msec_now() - t0));

    /* [3/5]~[4/5] 先采集四代 pInfraTp 配置，再通过 infra_tp_sus(0) 释放并退役抢包线程 */
    {
        void *pG4Tp = g4input_read_singleton_from_getinst(
            hObj, g4base, "_ZN7InfraTp11GetInstanceEv", 0x008b9d55u, 0x014924b0u, NULL);
        if ((uintptr_t)pG4Tp > 0x10000u) {
            g_g4_tp_saved_sus  = *(const volatile uint8_t  *)((uintptr_t)pG4Tp + 0x20u);
            g_g4_tp_saved_dir0 = *(const volatile uint8_t  *)((uintptr_t)pG4Tp + 0x30u);
            g_g4_tp_saved_dir1 = *(const volatile uint8_t  *)((uintptr_t)pG4Tp + 0x31u);
            g_g4_tp_saved_sw   = *(const volatile uint8_t  *)((uintptr_t)pG4Tp + 0x32u);
            g_g4_tp_saved_raw  = *(const volatile uint8_t  *)((uintptr_t)pG4Tp + 0x35u);
            g_g4_tp_saved_s0   = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x38u);
            g_g4_tp_saved_s1   = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x3cu);
            g_g4_tp_saved_s2   = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x40u);
            g_g4_tp_saved_mode = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x44u);
            g_g4_tp_saved_calib_valid = *(const volatile uint8_t  *)((uintptr_t)pG4Tp + 0x34u);
            g_g4_tp_saved_area[0]     = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x48u);
            g_g4_tp_saved_area[1]     = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x4cu);
            g_g4_tp_saved_area[2]     = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x50u);
            g_g4_tp_saved_area[3]     = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x54u);
            g_g4_tp_saved_max[0]      = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x58u);
            g_g4_tp_saved_max[1]      = *(const volatile uint32_t *)((uintptr_t)pG4Tp + 0x5cu);
            g_g4_tp_saved_disp_min[0] = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x60u);
            g_g4_tp_saved_disp_min[1] = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x64u);
            g_g4_tp_saved_raw_min[0]  = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x68u);
            g_g4_tp_saved_raw_min[1]  = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x6cu);
            g_g4_tp_saved_disp_max[0] = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x70u);
            g_g4_tp_saved_disp_max[1] = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x74u);
            g_g4_tp_saved_raw_max[0]  = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x78u);
            g_g4_tp_saved_raw_max[1]  = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x7cu);
            g_g4_tp_saved_scale[0]    = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x80u);
            g_g4_tp_saved_scale[1]    = *(const volatile int32_t  *)((uintptr_t)pG4Tp + 0x84u);
            g_g4_tp_saved_valid = 1;
            logf_("G4_HANDOFF [3/5]: 采集 Gen4 pInfraTp=%p 状态: sus=%u dir=(%u,%u) sw=%u raw=%u mode=%u settings=(%u,%u,%u)",
                  pG4Tp, (unsigned)g_g4_tp_saved_sus, (unsigned)g_g4_tp_saved_dir0, (unsigned)g_g4_tp_saved_dir1,
                  (unsigned)g_g4_tp_saved_sw, (unsigned)g_g4_tp_saved_raw,
                  g_g4_tp_saved_mode, g_g4_tp_saved_s0, g_g4_tp_saved_s1, g_g4_tp_saved_s2);
            logf_("G4_HANDOFF [3/5]: 采集 Gen4 pInfraTp 校准: valid=%u area=(%u,%u,%u,%u) max=(%u,%u) disp=(%d,%d)..(%d,%d) raw=(%d,%d)..(%d,%d) scale=(%d,%d)",
                  (unsigned)g_g4_tp_saved_calib_valid,
                  g_g4_tp_saved_area[0], g_g4_tp_saved_area[1], g_g4_tp_saved_area[2], g_g4_tp_saved_area[3],
                  g_g4_tp_saved_max[0], g_g4_tp_saved_max[1],
                  g_g4_tp_saved_disp_min[0], g_g4_tp_saved_disp_min[1],
                  g_g4_tp_saved_disp_max[0], g_g4_tp_saved_disp_max[1],
                  g_g4_tp_saved_raw_min[0], g_g4_tp_saved_raw_min[1],
                  g_g4_tp_saved_raw_max[0], g_g4_tp_saved_raw_max[1],
                  g_g4_tp_saved_scale[0], g_g4_tp_saved_scale[1]);
        }
        /* 直接从四代 libObj:InfraInput::GetPhyKeyStatus 读取 8 路物理霍尔电平，避免冷/暖启动初始方向颠倒 */
        {
            int32_t hw_vals[G4USB_PANEL_HALL_SLOTS] = { 0 };
            uint8_t hw_valid[G4USB_PANEL_HALL_SLOTS] = { 0 };
            typedef void *(*g4_in_get_inst_fn_t)(void);
            typedef int (*g4_in_get_phy_fn_t)(void *self, int code, uint32_t *out_pair);
            g4_in_get_inst_fn_t fn_in_inst = (g4_in_get_inst_fn_t)(hObj ? dlsym(hObj, "_ZN10InfraInput11GetInstanceEv") : NULL);
            if (!fn_in_inst) fn_in_inst = (g4_in_get_inst_fn_t)(g4base + 0x008c22a1u);
            g4_in_get_phy_fn_t fn_in_phy = (g4_in_get_phy_fn_t)(hObj ? dlsym(hObj, "_ZN10InfraInput15GetPhyKeyStatusEiP21_InfraInputPhyKeyData") : NULL);
            if (!fn_in_phy) fn_in_phy = (g4_in_get_phy_fn_t)(g4base + 0x008c199du);
            void *pG4In = fn_in_inst ? fn_in_inst() : NULL;
            if ((uintptr_t)pG4In > 0x10000u && fn_in_phy != NULL) {
                for (unsigned hi = 0u; hi < G4USB_PANEL_HALL_SLOTS; hi++) {
                    uint32_t code = g4usb_panel_hall_code_from_slot(hi);
                    if (code == 0u) {
                        continue;
                    }
                    uint32_t phy_data[4] = { 0xffffffffu, 0u, 0xffffffffu, 0u };
                    int hrc = fn_in_phy(pG4In, (int)code, phy_data);
                    int32_t lvl = 0;
                    if (g4usb_parse_phy_key_query(code, hrc, phy_data, &lvl)) {
                        hw_vals[hi] = lvl;
                        hw_valid[hi] = 1u;
                    }
                }
            }
            int valid_cnt = g4usb_panel_hall_init_from_hw_levels(
                hw_vals, hw_valid, (int)g_g4_tp_saved_dir0, (int)g_g4_tp_saved_dir1);
            logf_("G4_HANDOFF [3/5]: 采集 Gen4 霍尔实测 valid=%d/8 pG4In=%p [70ff=%d(%u) 7104=%d(%u) 7103=%d(%u) 7102=%d(%u) 7105=%d(%u)] selfie=%d closed=%d",
                  valid_cnt, pG4In,
                  (int)hw_vals[0], (unsigned)hw_valid[0],
                  (int)hw_vals[1], (unsigned)hw_valid[1],
                  (int)hw_vals[2], (unsigned)hw_valid[2],
                  (int)hw_vals[3], (unsigned)hw_valid[3],
                  (int)hw_vals[7], (unsigned)hw_valid[7],
                  g4usb_panel_hall_is_selfie(), g4usb_panel_hall_is_closed());
        }
    }
    g_real_handoff_stage = "3_infra_tp_sus";
    {
        static const unsigned char exp_tp_sus[8] = {0xb0u, 0xb5u, 0x84u, 0xb0u, 0x04u, 0xafu, 0x05u, 0x46u};
        uintptr_t tp_sus_va = g4base + 0x008b9e54u;
        if (memcmp((const void *)tp_sus_va, exp_tp_sus, sizeof(exp_tp_sus)) == 0) {
            typedef int (*g4_u32_fn_t)(uint32_t);
            t0 = g5_msec_now();
            int tp_rc = ((g4_u32_fn_t)(tp_sus_va | 1u))(0u);
            logf_("G4_HANDOFF [3/5]: libObj:infra_tp_sus(0) rc=%d elapsed=%llu ms",
                  tp_rc, (unsigned long long)(g5_msec_now() - t0));
        } else {
            logf_("G4_HANDOFF [3/5] WARN: libObj:infra_tp_sus (+0x8b9e54) 前言字节不匹配，跳过");
        }
    }
    g_real_handoff_stage = "3_4_retire_g4_input_threads";
    logf_("G4_HANDOFF [3/5]: 退役四代抢包线程（含 I-TpMain/I-TpRecv），交由五代 libOb5 原生接管触屏...");
    g4_retire_duplicate_input_threads(g4base);

    /* 安装 libmpr.so SIGSEGV 崩溃免疫桩 (彻底杜绝 0x7ef05e 野指针崩溃，保全媒体主进程) */
    patch_libmpr_crash_guard();

    /* 安装 callback_direct / callback_tp_raw 等 12B 安全隔离桩，并追踪 libObj pthread_create */
    g_real_handoff_stage = "4_infra_input_bridge";
    install_g4_key_intercept(g4base);
    hook_got_slot(g4base, 0x13d92b0u, (void *)hook_pthread_create_tracker, "libObj.so GOT[pthread_create]");
    logf_("G4_HANDOFF [4/5]: 四代输入竞争线程已交接清退，callback_* 防唤醒隔离桩就绪");

    g_real_handoff_stage = "g4_released";
    logf_("G4_HANDOFF: 四代独占硬件资源与输入队列释放完成，准备拉起五代原生输入与 UI");

    /* [5/5] 对齐 SD 卡多路径挂载点，确保五代访问 /mnt/sdcard 或 /media/sdcard 时能命中 /tmp/astra_sd */
    (void)mkdir("/mnt/sdcard", 0777);
    (void)symlink(G4ASTRA_SD_MNT_DIR, "/mnt/sdcard");
    (void)mkdir("/media", 0777);
    (void)mkdir("/media/sdcard", 0777);
    (void)symlink(G4ASTRA_SD_MNT_DIR, "/media/sdcard");
    logf_("G4_HANDOFF [5/5]: 已建立 SD 卡多路径软链接 (/mnt/sdcard, /media/sdcard -> %s)", G4ASTRA_SD_MNT_DIR);
}
#endif /* !ZVE10_USB_SANDBOX */

static void * volatile g_real_g5_in_obj = NULL;
static volatile int    g_poweroff_pending_before_main = 0;
static volatile int    g_boot_power_sw_checked = 0;
static int             g_real_g5_diag_cb_id = -1;
#ifndef ZVE10_USB_SANDBOX
static int g5_inject_raw_infra_event(uint32_t raw_code, int32_t status, uint32_t prev_status);
static void g5_trigger_poweroff_bridge(uint32_t prev_st, const char *reason);
#endif

#ifndef ZVE10_USB_SANDBOX
static void g5_real_poll_s1_and_power_switch(uint32_t frame_done);
static void g5_real_poll_bulb_timer_tick(uint64_t now_ms);
static void g5_real_resync_panel_hall_from_ob5(const char *tag, int inject_events, int allow_ev_status_fallback);
#endif

static void real_ob5_draw_framebuffer(void *ge)
{
    static volatile uint32_t s_enter = 0;
    uint32_t c = __sync_add_and_fetch(&s_enter, 1u);
    if (!g_real_orig_ob5_drawfb) {
        logf_("REAL_OB5_DRAWFB #%u ERROR: orig trampoline 为 NULL，跳过调用", c);
        return;
    }
    g_real_orig_ob5_drawfb(ge);
    uint32_t done = __sync_add_and_fetch(&g_real_drawfb_done_cnt, 1u);
    if (__atomic_load_n(&g4ui60_enabled, __ATOMIC_ACQUIRE) &&
        ((done <= 8u) || ((done % 60u) == 0u) ||
         !__atomic_load_n(&g4ui60_ws_step_applied, __ATOMIC_ACQUIRE)) &&
        g_pGetWS != NULL) {
        void *ws = g_pGetWS();
        if (ws != NULL) {
            (void)g4ui60_apply_ws_frame_step(ws, 1);
        }
    }
    g4sched_on_frame_drawn(done);
    uint64_t fb_now_ms = g5_msec_now();
    g4pwr_stats_tick(fb_now_ms);
    g4custommenu_gl_try_install();
    if (g4custommenu_is_open()) {
        g4custommenu_tick(fb_now_ms);
        /* 打开后给异步切屏 1.5s 宽限；若原生 MENU/回放等把当前屏切走，自动关闭自定义菜单，避免模态吞触摸。 */
        if (fb_now_ms >= g4custommenu_get_open_ms() &&
            (fb_now_ms - g4custommenu_get_open_ms()) > 1500u &&
            g4ui60_get_cur_scr() != 0x2ecu) {
            g4custommenu_close();
            logf_("G4CM_MENU: auto-closed (native screen=0x%x left shooting)",
                  (unsigned)g4ui60_get_cur_scr());
        }
    }
    g4cal_poll_frame_tick(done, fb_now_ms);
    g5_rec_beep_poll_tick(fb_now_ms);
#ifndef ZVE10_USB_SANDBOX
    g5_real_poll_bulb_timer_tick(fb_now_ms);
    if (done >= 3u && g_real_handoff_stage && strcmp(g_real_handoff_stage, "g5_main_loop") == 0) {
        if (__atomic_exchange_n(&g_poweroff_pending_before_main, 0, __ATOMIC_ACQ_REL) != 0) {
            g5_trigger_poweroff_bridge(0u, "deferred_boot_01d2");
        } else if (__atomic_exchange_n(&g_boot_power_sw_checked, 1, __ATOMIC_ACQ_REL) == 0 &&
                   g4pwr_get_ev_status != NULL && g_real_g5_in_obj != NULL) {
            int ev_cb_id = (g_real_g5_diag_cb_id >= 0) ? g_real_g5_diag_cb_id : 0;
            uint8_t off_buf[64], on_buf[64];
            memset(off_buf, 0, sizeof(off_buf));
            memset(on_buf, 0, sizeof(on_buf));
            int off_rc = g4pwr_get_ev_status(g_real_g5_in_obj, ev_cb_id, 0x01d2, off_buf);
            int on_rc  = g4pwr_get_ev_status(g_real_g5_in_obj, ev_cb_id, 0x01d1, on_buf);
            if (!g4astra_is_safe_mode()) {
                g5_real_resync_panel_hall_from_ob5("BOOT_MAIN", 1, 1);
            }
            const g4pwr_infra_ev_layout_t *off_ev = (const g4pwr_infra_ev_layout_t *)off_buf;
            const g4pwr_infra_ev_layout_t *on_ev  = (const g4pwr_infra_ev_layout_t *)on_buf;
            logf_("G5_BOOT_PWR_SW_CHECK: cb=%d off_rc=%d off_st=%d on_rc=%d on_st=%d",
                  ev_cb_id, off_rc, (int)off_ev->status, on_rc, (int)on_ev->status);
            if ((off_rc == 0 || off_rc == 1) && off_ev->status == 1 &&
                (on_rc == 0 || on_rc == 1) && on_ev->status == 0) {
                g5_trigger_poweroff_bridge(0u, "boot_switch_already_off");
            }
        } else {
            g5_real_poll_s1_and_power_switch(done);
        }
    }
    g4pwr_poll_wake_orient_tick(done, g4ui60_get_cur_scr(), g5_msec_now(),
                                g_real_g5_in_obj, g5_inject_raw_infra_event);
#endif
    if (done <= 3u || (done % 2000u) == 0u) {
        logf_("REAL_OB5_DRAWFB #%u EXIT: done=%u (native GPU steady)", c, done);
    }
}

static g4disp_osd_rot_state_t g_real_osd_rot = {0};
static void * volatile        g_real_g5_tp_obj = NULL;
static uint8_t                g_g5_tp_base_dir0 = 0u;
static uint8_t                g_g5_tp_base_dir1 = 0u;
static int                    g_g5_tp_base_dir_valid = 0;

static uintptr_t real_ob5_rm_present(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    /* 自适应 180° 自拍 OSD XOR 旋转：以物理霍尔自拍态校准首帧基线，翻转姿态时保留相对位并联动日志/可选触控 XOR */
    if (a && b == 0x8u) {
        uint32_t *desc = (uint32_t *)a;
        uint32_t raw_rot = desc[5] & 0x3u;
        int changed = 0;
        /* ZV-E10 真机由 appFw+libOb5 依据真实霍尔电平原生旋转取景与 OSD (rm_present raw_rot 恒为 0)，
         * 此处仅追踪 raw_rot 相对变化，绝不以 known_selfie 预置 baseline_rot=3 以防叠加二次 180° 倒置。 */
        desc[5] = g4disp_compute_osd_desc5(
            &g_real_osd_rot, desc[5], g4astra_cfg_get_selfie_osd_xor(), &changed);
        if (changed) {
            void *tp = g_real_g5_tp_obj;
            uint32_t out_rot = g_real_osd_rot.last_out_rot;
            uint8_t cur_d0 = 0u, cur_d1 = 0u;
            if (tp && g4astra_cfg_get_selfie_tp_xor() != 0 && g_g5_tp_base_dir_valid) {
                g4disp_compute_tp_dirs(g_g5_tp_base_dir0, g_g5_tp_base_dir1, out_rot, 1, &cur_d0, &cur_d1);
                *(volatile uint8_t *)((uintptr_t)tp + 0x30u) = cur_d0;
                *(volatile uint8_t *)((uintptr_t)tp + 0x31u) = cur_d1;
            } else if (tp) {
                cur_d0 = *(const volatile uint8_t *)((uintptr_t)tp + 0x30u);
                cur_d1 = *(const volatile uint8_t *)((uintptr_t)tp + 0x31u);
            }
            logf_("REAL_RM_ROT_CHG: raw=%u base=%u out=%u xor=%d flip_flags=0x%x tp_dir=(%u,%u)",
                  raw_rot, g_real_osd_rot.baseline_rot, out_rot,
                  g4astra_cfg_get_selfie_osd_xor(), g_real_osd_rot.flip_flags,
                  (unsigned)cur_d0, (unsigned)cur_d1);
        }
    }
    uint32_t seq = __sync_add_and_fetch(&g_real_present_cnt, 1u);
    uintptr_t rc = g_real_orig_ob5_present(a, b, c, d);
    if (seq <= 3u || (seq % 10000u) == 0u) {
        logf_("REAL_RM_PRESENT #%u: a=0x%lx b=0x%lx rc=0x%lx",
              seq, (unsigned long)a, (unsigned long)b, (unsigned long)rc);
    }
    return rc;
}

static void *install_real_tramp8(uintptr_t ob5_base, uint32_t off, const unsigned char exp[8],
                                 void *hook_fn, const char *name)
{
    const void *addr = (const void *)(ob5_base + off);
    if (memcmp(addr, exp, 8) != 0) {
        logf_("REAL_OBS: %s (+0x%x) 前言字节不匹配，跳过跳板安装", name, off);
        return NULL;
    }
    return make_thumb_trampoline_8((uintptr_t)addr, hook_fn, name);
}

static void *install_real_tramp12_unaligned(uintptr_t ob5_base, uint32_t off, const unsigned char exp[12],
                                            void *hook_fn, const char *name)
{
    const void *addr = (const void *)(ob5_base + off);
    if (memcmp(addr, exp, 12) != 0) {
        logf_("REAL_OBS: %s (+0x%x) 12B 前言字节不匹配，跳过跳板安装", name, off);
        return NULL;
    }
    return make_thumb_trampoline_unaligned12((uintptr_t)addr, hook_fn, name);
}

static void install_real_ob5_observers(uintptr_t ob5_base, void *hMwf)
{
    (void)hMwf;

    static const unsigned char exp_drawfb12[12] = {
        0x2d, 0xe9, 0xf0, 0x41, 0x04, 0x46, 0x82, 0xb0, 0x04, 0xf1, 0x74, 0x05
    };
    static const unsigned char exp_present[8] = {0x2d, 0xe9, 0xf0, 0x41, 0x84, 0xb0, 0x05, 0x46};
    g_real_orig_ob5_drawfb = (real_draw_fb_fn_t)install_real_tramp12_unaligned(
        ob5_base, 0x0e565au, exp_drawfb12, (void *)real_ob5_draw_framebuffer, "libOb5:drawFramebuffer");
    g_real_orig_ob5_present = (real_fn4_t)install_real_tramp8(
        ob5_base, 0x12cc80u, exp_present, (void *)real_ob5_rm_present, "libOb5:rm_present");
    init_bridge_sched(ob5_base);
}

static volatile uint32_t   g_g5tp_vt4_cnt = 0;
static volatile uint32_t   g_g5_mouse_press_cnt = 0;
static volatile uint32_t   g_g5_mouse_rel_cnt = 0;
#define G5TP_VTABLE_COPY_SLOTS 32
static uintptr_t           g_g5tp_vtable_storage[2 + G5TP_VTABLE_COPY_SLOTS];
typedef int (*g5_tp_vt4_fn_t)(void *self, uint32_t msg0);
static g5_tp_vt4_fn_t      g_g5tp_orig_vt4 = NULL;
typedef int (*g5_ob5_send_msg_fn_t)(void *pThis, uint32_t qid, void *buf, uint32_t size, uint32_t flags, uint32_t magic_hdr);
static g5_ob5_send_msg_fn_t g_g5tp_ob5_send_msg = NULL;
typedef int  (*g5_tp_mode_fn_t)(void *self, uint32_t mode);
typedef void (*g5_tp_sw_fn_t)(void *self, uint32_t enable);
static g5_tp_mode_fn_t      g_real_g5_tp_mode_fn = NULL;
static g5_tp_sw_fn_t        g_real_g5_tp_sw_fn   = NULL;
static volatile int         g_g5tp_hb_retried = 0;
static volatile uint32_t    g_g5tp_ui_ready_woken = 0u;
static volatile uint32_t    g_g5tp_wake_epoch_vt4 = 0u;
static volatile uint32_t    g_g5tp_need_sw_rearm  = 0u;
static volatile uint64_t    g_g5tp_last_sw_heal_ms = 0ULL;
static volatile uint32_t    g_g5tp_cal_swallowed_mask = 0u;

static void g5_cokee_on_tp_cal_finished(int completed);

static void g5_real_rearm_tp_event_sw(const char *tag, int force_cycle)
{
    void *tp = g_real_g5_tp_obj;
    g5_tp_sw_fn_t sw_fn = g_real_g5_tp_sw_fn;
    if (!tp || !sw_fn) {
        return;
    }
    uint8_t sus_b = *(const volatile uint8_t *)((uintptr_t)tp + 0x20u);
    uint8_t sw_b  = *(const volatile uint8_t *)((uintptr_t)tp + 0x32u);
    if (!force_cycle && sw_b != 0u) {
        return;
    }
    sw_fn(tp, 0u);
    sw_fn(tp, 1u);
    uint8_t new_sw = *(const volatile uint8_t *)((uintptr_t)tp + 0x32u);
    uint32_t mode  = *(const volatile uint32_t *)((uintptr_t)tp + 0x44u);
    logf_("REAL_TP_SW_REARM[%s]: sus=%u ev_sw=%u->%u mode=%u (force=%d)",
          tag ? tag : "?", (unsigned)sus_b, (unsigned)sw_b, (unsigned)new_sw, mode, force_cycle);
}

static void g5_real_sync_tp_mode_for_fullscreen(int touch_fs, const char *tag)
{
    void *tp = g_real_g5_tp_obj;
    g5_tp_mode_fn_t mode_fn = g_real_g5_tp_mode_fn;
    int eff_fs = (touch_fs != 0 || g4input_tp_cal_is_armed() != 0) ? 1 : 0;
    g4ui60_set_touch_fullscreen(eff_fs);
    uint32_t target_mode = g4input_target_tp_mode(eff_fs, g_g4_tp_saved_valid, g_g4_tp_saved_mode);
    if (!tp || !mode_fn) {
        logf_("REAL_INPUT: SetResourceTpMode[%s](%u) touch_fs=%d(eff=%d) 跳过 (tp=%p fn=%p)",
              tag ? tag : "?", target_mode, touch_fs, eff_fs, tp, (void *)mode_fn);
        return;
    }
    int rc = mode_fn(tp, target_mode);
    uint32_t cur_mode = *(const volatile uint32_t *)((uintptr_t)tp + 0x44u);
    logf_("REAL_INPUT: SetResourceTpMode[%s](%u) touch_fs=%d(eff=%d) -> rc=%d (new mode=%u)",
          tag ? tag : "?", target_mode, touch_fs, eff_fs, rc, cur_mode);
}

static void g5_real_ensure_touch_panel_awake(const char *tag, int only_if_idle)
{
    void *tp = g_real_g5_tp_obj;
    g5_ob5_send_msg_fn_t send_fn = g_g5tp_ob5_send_msg;
    if (!tp || !send_fn) return;
    g5_real_rearm_tp_event_sw(tag, 0);
    uint32_t cur_vt4 = __atomic_load_n(&g_g5tp_vt4_cnt, __ATOMIC_ACQUIRE);
    uint32_t base_vt4 = __atomic_load_n(&g_g5tp_wake_epoch_vt4, __ATOMIC_ACQUIRE);
    if (only_if_idle && cur_vt4 > base_vt4) return;
    uint32_t cmd3[2] = { 3u, 1u };
    int rc3 = send_fn(tp, 0x01010227u, cmd3, (uint32_t)sizeof(cmd3), 2u, 0u);
    logf_("REAL_TP_WAKE[%s]: 补发 0x01010227 cmd=3(1) (vt4=%u base=%u) -> rc=%d",
          tag ? tag : "?", cur_vt4, base_vt4, rc3);
}

static void g5_real_wake_touch_panel_post_wbi(const char *tag)
{
    void *tp = g_real_g5_tp_obj;
    g5_ob5_send_msg_fn_t send_fn = g_g5tp_ob5_send_msg;
    if (!tp || !send_fn) return;
    uint32_t cmd4[2] = { 4u, 1u };
    uint32_t cmd3[2] = { 3u, 1u };
    int rc4 = send_fn(tp, 0x01010227u, cmd4, (uint32_t)sizeof(cmd4), 2u, 0u);
    usleep(20000);
    int rc3 = send_fn(tp, 0x01010227u, cmd3, (uint32_t)sizeof(cmd3), 2u, 0u);
    logf_("REAL_TP_WAKE[%s]: WBI 唤醒恢复 LIRO 0x01010227 cmd=4(1)->rc=%d, cmd=3(1)->rc=%d",
          tag ? tag : "?", rc4, rc3);
    g5_real_sync_tp_mode_for_fullscreen(g4astra_cfg_get_touch_fullscreen(), "wbi_wake");
    /* WBI 休眠前 sequence_power_off 会将 InfraTp::ev_sw (+0x32) 置 0；唤醒必须强制 0->1 重置并刷新 0x7a0020 */
    g5_real_rearm_tp_event_sw(tag ? tag : "wbi_wake", 1);
}

#ifndef ZVE10_USB_SANDBOX
static int __attribute__((used, noinline)) real_g5tp_vt4_hook_impl(
    void *self, uint32_t msg0, uint32_t *pkt, uintptr_t caller_lr)
{
    if (!g4astra_is_safe_mode() && g4input_tp_cal_is_armed() == 0 && g4usb_panel_hall_is_closed()) {
        return -1;
    }
    int idx = g_g5tp_orig_vt4 ? g_g5tp_orig_vt4(self, msg0) : -1;
    if (idx >= 0 && msg0 == 0x01000000u && self != NULL &&
        g_g5tp_orig_vt4 != NULL &&
        (caller_lr - (uintptr_t)g_g5tp_orig_vt4) == 0x3642u &&
        pkt != NULL && (((uintptr_t)pkt & 3u) == 0u) && pkt[0] == msg0) {
        uint8_t sus_b = *(const volatile uint8_t *)((uintptr_t)self + 0x20u);
        uint8_t sw_b  = *(const volatile uint8_t *)((uintptr_t)self + 0x32u);
        if (sus_b == 0u && sw_b == 0u &&
            g_real_handoff_stage != NULL && strcmp(g_real_handoff_stage, "g5_main_loop") == 0 &&
            !g4pwr_is_poweroff_active_at(g5_msec_now())) {
            /* SetTpEventSw 内部获取 OSAL 信号量，不在 I-TpRecv 回调内同步调用以防重入死锁，交由帧轮询线程自愈 */
            __atomic_store_n(&g_g5tp_need_sw_rearm, 1u, __ATOMIC_RELEASE);
        }
        if (sus_b == 0u && sw_b == 1u) {
            uint8_t dir0 = *(const volatile uint8_t *)((uintptr_t)self + 0x30u);
            uint8_t dir1 = *(const volatile uint8_t *)((uintptr_t)self + 0x31u);
            if (g4custommenu_is_open() && g4custommenu_get_screen() != G4CM_SCREEN_TPCAL) {
                uint64_t menu_now = g5_msec_now();
                if (g4custommenu_raw_packet(pkt, dir0, dir1, menu_now)) {
                    g4custommenu_tick(menu_now);
                    return -1; /* 模态菜单消费该触摸，不下发给原生 UI */
                }
            }
            int was_armed = g4input_tp_cal_is_armed();
            int dirty = 0;
            int cal_ev = 0;
            (void)g4input_tp_cal_process_pkt_fs(
                pkt, dir0, dir1, g4astra_is_safe_mode(),
                g4astra_cfg_get_touch_fullscreen(), g5_msec_now(), &dirty, &cal_ev);
            int now_armed = g4input_tp_cal_is_armed();
            if (dirty != 0) {
                g4menu_cokee_notify_dirty(0x0566u);
            }
            if (cal_ev == 1) {
                g5_enqueue_af_beep_async(2, 3u, 0);
            } else if (cal_ev == 2) {
                g5_cokee_on_tp_cal_finished(1);
                g5_enqueue_af_beep_async(3, 3u, 0);
            } else if (was_armed && !now_armed) {
                g5_cokee_on_tp_cal_finished(0);
            }
        }
    }
    uint32_t cnt = __sync_add_and_fetch(&g_g5tp_vt4_cnt, 1u);
    if (cnt <= 24u) {
        uint8_t sus_b = *(const volatile uint8_t  *)((uintptr_t)self + 0x20u);
        uint8_t sw_b  = *(const volatile uint8_t  *)((uintptr_t)self + 0x32u);
        uint8_t raw_b = *(const volatile uint8_t  *)((uintptr_t)self + 0x35u);
        uint32_t mode = *(const volatile uint32_t *)((uintptr_t)self + 0x44u);
        logf_("G5_TP_RECV #%u: I-TpRecv 收到 0x7b0026 包 msg0=0x%08x -> map_idx=%d (sus=%u ev_sw=%u raw=%u mode=%u)",
              cnt, msg0, idx, (unsigned)sus_b, (unsigned)sw_b, (unsigned)raw_b, mode);
    }
    return idx;
}

#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
__attribute__((naked)) static int real_g5tp_vt4_hook(
    void *self __attribute__((unused)), uint32_t msg0 __attribute__((unused)))
{
    __asm__ volatile(
        "push {r4, lr}\n\t"
        "mov  r2, r8\n\t"
        "mov  r3, lr\n\t"
        "bl   real_g5tp_vt4_hook_impl\n\t"
        "pop  {r4, pc}\n\t"
    );
}
#else
static int real_g5tp_vt4_hook(void *self, uint32_t msg0)
{
    return real_g5tp_vt4_hook_impl(self, msg0, NULL, 0u);
}
#endif
#endif

static void real_appfw_post_mouse_press(void *ws, uint8_t id, uint8_t btn, const uint64_t *tm)
{
    static uint64_t s_last_touch_ms[4] = { 0ULL, 0ULL, 0ULL, 0ULL };
    uint32_t cnt = __sync_add_and_fetch(&g_g5_mouse_press_cnt, 1u);
    if (id < 4u && g4ui60_recover_stuck_ws_slot(ws, id, g5_msec_now(), &s_last_touch_ms[id])) {
        logf_("G4TP_STUCK_RECOVER: cleared stale button_down_mask for slot=%u ws=%p scr=0x%x",
              (unsigned)id, ws, g4ui60_get_cur_scr());
    }
    if (cnt <= 32u && id < 4u && (uintptr_t)ws >= 0x10000u &&
        (uintptr_t)ws < 0xc0000000u && ((uintptr_t)ws & 3u) == 0u) {
        const volatile int16_t *xy = (const volatile int16_t *)((uintptr_t)ws + 0x4dcu + id * 0x14u);
        logf_("G5_APPFW_TOUCH #%u: postMousePress(ws=%p, id=%u, btn=%u) screen=0x%x last_xy=(%d,%d)",
              cnt, ws, (unsigned)id, (unsigned)btn, g4ui60_get_cur_scr(), (int)xy[0], (int)xy[1]);
    }
    uint32_t cur_scr = g4ui60_get_cur_scr();
    if (!g4astra_is_safe_mode() && g4input_tp_cal_is_armed() != 0 &&
        (cur_scr == 0u || cur_scr == 0x2ecu || cur_scr == 0x1b3u)) {
        if (id < 32u) {
            (void)__atomic_or_fetch(&g_g5tp_cal_swallowed_mask, (1u << id), __ATOMIC_ACQ_REL);
        }
        return;
    }
    if (g4astra_cfg_get_ui60_touch_opt() != 0) {
        g4ui60_prep_ws_touch(ws, id, cur_scr, 1);
    }
    if (g_pPress) g_pPress(ws, id, btn, tm);
}

static void real_appfw_post_mouse_release(void *ws, uint8_t id, uint8_t btn, const uint64_t *tm)
{
    uint32_t cnt = __sync_add_and_fetch(&g_g5_mouse_rel_cnt, 1u);
    if (cnt <= 32u && id < 4u && (uintptr_t)ws >= 0x10000u &&
        (uintptr_t)ws < 0xc0000000u && ((uintptr_t)ws & 3u) == 0u) {
        const volatile int16_t *xy = (const volatile int16_t *)((uintptr_t)ws + 0x4dcu + id * 0x14u);
        logf_("G5_APPFW_TOUCH #%u: postMouseRelease(ws=%p, id=%u, btn=%u) screen=0x%x last_xy=(%d,%d)",
              cnt, ws, (unsigned)id, (unsigned)btn, g4ui60_get_cur_scr(), (int)xy[0], (int)xy[1]);
    }
    if (id < 32u && (__atomic_fetch_and(&g_g5tp_cal_swallowed_mask, ~(1u << id), __ATOMIC_ACQ_REL) & (1u << id)) != 0u) {
        return;
    }
    uint32_t cur_scr = g4ui60_get_cur_scr();
    if (!g4astra_is_safe_mode() && g4input_tp_cal_is_armed() != 0 &&
        (cur_scr == 0u || cur_scr == 0x2ecu || cur_scr == 0x1b3u)) {
        return;
    }
    /* 先放行原厂抬手分发（确保命中检测读到真实抬手坐标），完成后再将 last_xy 置 0x7fff 哨兵防下次同点去重 */
    if (g_pRel) g_pRel(ws, id, btn, tm);
    if (g4astra_cfg_get_ui60_touch_opt() != 0) {
        g4ui60_prep_ws_touch(ws, id, cur_scr, 0);
    } else if (!g4astra_is_safe_mode()) {
        g4ui60_clear_ws_slot_xy(ws, id);
    }
}

/* 五代 libOb5:InfraInput <-> appFw.so 按键回调探针与电源拨片桥接 */
typedef void *(*g5_infra_get_inst_fn_t)(void);
typedef int   (*g5_infra_set_cb_fn_t)(void *self, int *out_id, void (*cb)(int, void *));
typedef int   (*g5_infra_set_keylist_fn_t)(void *self, int cb_id, const void *list, int count);
typedef int   (*g5_infra_set_keylist_all_fn_t)(void *self, int cb_id);
typedef void  (*g5_in_user_cb_t)(int ch, void *ev);

static int g5_send_internal_event(uint32_t event_id);

static g5_infra_set_cb_fn_t          g_orig_g5_in_set_cb = NULL;
static g5_infra_set_keylist_fn_t     g_orig_g5_in_set_keylist = NULL;
static g5_infra_set_keylist_all_fn_t g_g5_in_set_keylist_all = NULL;
static volatile uint32_t             g_g5_in_raw_cnt = 0;

#define G5_APPFW_IN_MAX_SLOTS G4INPUT_APPFW_IN_MAX_SLOTS
static g5_in_user_cb_t               g_g5_appfw_in_orig_cbs[G5_APPFW_IN_MAX_SLOTS];
static int                           g_g5_appfw_in_cb_ids[G5_APPFW_IN_MAX_SLOTS];
static volatile uint32_t             g_g5_appfw_in_slot_cnt = 0;
static volatile uint32_t             g_g5_appfw_in_ev_cnt = 0;
static volatile int                  g_g5_appfw_has_kuru_left = 0;
static volatile uint32_t             g_g5_appfw_dial_sub_mask = 0u;
static volatile uint32_t             g_g5_in_dial_raw_cnt = 0u;
static volatile int                  g_g5_appfw_has_mode_key = 0;
static volatile int                  g_g5_appfw_has_tele_key = 0;
static volatile int                  g_g5_appfw_has_wide_key = 0;

#ifndef ZVE10_USB_SANDBOX
static int g5_inject_raw_infra_event(uint32_t raw_code, int32_t status, uint32_t prev_status)
{
    if (!g_appfw_base) return -1;

    g5_in_user_cb_t target_cb = (g5_in_user_cb_t)(g_appfw_base + 0x0054e789u);
    g5_in_user_cb_t cb = NULL;
    for (unsigned i = 0; i < G5_APPFW_IN_MAX_SLOTS; i++) {
        if (g_g5_appfw_in_orig_cbs[i] == target_cb) {
            cb = target_cb;
            break;
        }
    }
    if (!cb) {
        static const uint8_t exp_cb[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x82u, 0xb0u, 0x00u, 0xafu };
        const uint8_t *fn_addr = (const uint8_t *)(g_appfw_base + 0x0054e788u);
        if (memcmp(fn_addr, exp_cb, sizeof(exp_cb)) == 0) {
            cb = target_cb;
        } else {
            logf_("G5_IN_INJECT_ERR: appFw+0x54e788 签名不匹配 (%02x %02x %02x %02x)",
                  fn_addr[0], fn_addr[1], fn_addr[2], fn_addr[3]);
        }
    }
    if (!cb) return -1;

    g5_infra_input_ev_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_code  = raw_code;
    ev.status      = status;
    ev.prev_status = prev_status;
    cb(0, &ev);
    return 0;
}
#endif

static inline int g5_is_high_freq_dial_code(uint32_t code)
{
    return (code == 0x10000016u || code == 0x10000011u || code == 0x10000017u ||
            (code >= 0x10000000u && code <= 0x10000004u) ||
            code == 0x02d2u || code == 0x02d3u || code == 0x02d4u ||
            code == 0x02e1u || code == 0x02e7u || code == 0x02e9u);
}

static inline uint32_t g5_dial_sub_bit(uint32_t code)
{
    switch (code) {
    case 0x10000000u: return (1u << 0);
    case 0x10000001u: return (1u << 1);
    case 0x10000002u: return (1u << 2);
    case 0x10000003u: return (1u << 3);
    case 0x10000004u: return (1u << 4);
    case 0x10000011u: return (1u << 5);
    case 0x10000016u: return (1u << 6);
    case 0x10000017u: return (1u << 7);
    case 0x02d2u:     return (1u << 8);
    case 0x02d3u:     return (1u << 9);
    case 0x02d4u:     return (1u << 10);
    case 0x02e1u:     return (1u << 11);
    case 0x02e7u:     return (1u << 12);
    case 0x02e9u:     return (1u << 13);
    default:          return 0u;
    }
}

static __attribute__((unused)) void g4real_wake_refresh_cb(void)
{
    (void)g5_send_internal_event(0x5a564551u);
}

#ifndef ZVE10_USB_SANDBOX
static int g5_real_query_diag_ev_level(uint32_t ev_code, int32_t *out_status)
{
    if (out_status) *out_status = -1;
    if (!g4pwr_get_ev_status || !g_real_g5_in_obj || g_real_g5_diag_cb_id < 0) {
        return -1;
    }
    union { g4pwr_infra_ev_layout_t ev; uint8_t buf[64]; } u = {0};
    int rc = g4pwr_get_ev_status(g_real_g5_in_obj, g_real_g5_diag_cb_id, (int)ev_code, u.buf);
    /* libOb5::InfraInput::GetEventStatus (+0x208790) 对尚未触发过真实边沿的 SetEventKeyListAll 槽位返回
     * status=0, prev_status=0x7ffffffe；必须同时拒绝 prev_status>=0x7ffffff0 的未初始化哨兵，
     * 严禁将未初始化 0x7103=0 误判为侧翻展开态导致冷启动贴合机背画面 180° 颠倒! */
    if ((rc == 0 || rc == 1) && u.ev.event_code == ev_code &&
        (uint32_t)u.ev.status < 0x7ffffff0u && (uint32_t)u.ev.prev_status < 0x7ffffff0u) {
        if (out_status) *out_status = u.ev.status;
        return 0;
    }
    return -1;
}

static void g5_real_try_reconcile_s1_release(uint64_t now_ms, uint64_t min_hold_ms, const char *why)
{
    if (!g4pwr_is_s1_marked_down()) {
        return;
    }
    int32_t hw_st = -1;
    if (g5_real_query_diag_ev_level(0x01f1u, &hw_st) != 0) {
        return;
    }
    if (g4pwr_should_reconcile_stuck_s1(now_ms, min_hold_ms, (hw_st == 0) ? 1 : 0)) {
        int irc = g5_inject_raw_infra_event(0x01f1u, 0, 1u);
        logf_("G5_S1_RECONCILE [%s]: 物理 S1 已松开(hw_st=0)但逻辑态悬空，自动补发 0x01f1 st=0 -> rc=%d",
              why ? why : "?", irc);
    }
}

static void g5_real_resync_panel_hall_from_ob5(const char *tag, int inject_events, int allow_ev_status_fallback)
{
    int32_t hw_vals[G4USB_PANEL_HALL_SLOTS] = { 0 };
    uint8_t hw_valid[G4USB_PANEL_HALL_SLOTS] = { 0 };
    void *in_obj = g_real_g5_in_obj;
    for (unsigned hi = 0u; hi < G4USB_PANEL_HALL_SLOTS; hi++) {
        uint32_t code = g4usb_panel_hall_code_from_slot(hi);
        if (code == 0u) {
            continue;
        }
        if (in_obj != NULL && g4usb_orig_ob5_GetPhyKeyStatus != NULL) {
            uint32_t phy_data[4] = { 0xffffffffu, 0u, 0xffffffffu, 0u };
            int rc = g4usb_orig_ob5_GetPhyKeyStatus(in_obj, (int)code, phy_data);
            int32_t lvl = 0;
            if (g4usb_parse_phy_key_query(code, rc, phy_data, &lvl)) {
                hw_vals[hi] = lvl;
                hw_valid[hi] = 1u;
                continue;
            }
        }
        /* WBI/STR 唤醒时 libOb5::infra_input_rfR 会将 GetEventStatus 槽位重置为 (status=0, prev_status=0)，
         * 此时绝不能把清零的 0 当作真实硬件电平覆盖休眠前已建立的 7103=1/70ff=1 或唤醒期 7105=1 实时霍尔态！ */
        if (allow_ev_status_fallback) {
            int32_t ev_st = -1;
            if (g5_real_query_diag_ev_level(code, &ev_st) == 0 && ev_st >= 0 && ev_st < 0x100) {
                hw_vals[hi] = ev_st;
                hw_valid[hi] = 1u;
            }
        }
    }
    int valid_cnt = g4usb_panel_hall_init_from_hw_levels(
        hw_vals, hw_valid, (int)g_g4_tp_saved_dir0, (int)g_g4_tp_saved_dir1);
    int is_selfie = g4usb_panel_hall_is_selfie();
    int is_closed = g4usb_panel_hall_is_closed();

    /* 先同步单路物理霍尔 (7104/7103/7102/7105)，最后同步复合姿态 70ff；
     * prev_status 取反以保证关机期间翻屏/合盖后的 0 电平也能穿透 appFw 状态变化门控。 */
    static const uint32_t k_sync_codes[5] = {
        G4INPUT_PHY_PANEL_CLOSE_IN,
        G4INPUT_PHY_PANEL_NORMAL_REAR,
        G4INPUT_PHY_PANEL_SELFIE_180,
        G4INPUT_PHY_PANEL_HINGE_OPEN,
        G4INPUT_PHY_PANEL_POSTURE
    };
    int32_t cur_vals[5] = { 0, 1, 0, 0, 1 };
    for (unsigned i = 0u; i < 5u; i++) {
        int32_t v = 0;
        int live = 0;
        if (g4usb_panel_hall_lookup(k_sync_codes[i], &v, &live)) {
            cur_vals[i] = v;
            (void)g4disp_update_panel_flip_flags(&g_real_osd_rot, k_sync_codes[i], v);
        }
    }
    if (g_real_osd_rot.last_raw_valid) {
        g_real_osd_rot.baseline_rot = g_real_osd_rot.last_raw_rot & 0x3u;
        g_real_osd_rot.baseline_valid = 1;
    } else {
        g_real_osd_rot.baseline_valid = 0;
        g_real_osd_rot.baseline_rot = 0u;
    }
    int do_inject = (inject_events != 0 && (valid_cnt > 0 || g4usb_panel_hall_any_live())) ? 1 : 0;
    if (do_inject) {
        for (unsigned i = 0u; i < 5u; i++) {
            uint32_t prev_st = (cur_vals[i] == 0) ? 1u :
                ((k_sync_codes[i] == G4INPUT_PHY_PANEL_POSTURE && cur_vals[i] == 1) ? 2u : 0u);
            (void)g5_inject_raw_infra_event(k_sync_codes[i], cur_vals[i], prev_st);
        }
    }
    logf_("G5_PANEL_HALL_RESYNC[%s]: valid=%d/7 [70ff=%d 7104=%d 7103=%d 7102=%d 7105=%d] selfie=%d closed=%d base_rot=%u inj=%d",
          tag ? tag : "?", valid_cnt,
          (int)cur_vals[4], (int)cur_vals[0], (int)cur_vals[1], (int)cur_vals[2], (int)cur_vals[3],
          is_selfie, is_closed, g_real_osd_rot.baseline_rot, do_inject);
}

static void g5_real_poll_bulb_timer_tick(uint64_t now_ms)
{
    if (!g_appfw_base || g4astra_is_safe_mode()) {
        return;
    }
    uint32_t bulb_st = *(const volatile uint32_t *)(g_appfw_base + G4EXTRAS_APPFW_OFF_BULB_SHOOTING_STATE);
    if (bulb_st == 0u && !g4bulb_is_exposing()) {
        return;
    }
    uint32_t bulb_en = *(const volatile uint32_t *)(g_appfw_base + G4EXTRAS_APPFW_OFF_SETTING_BULB_TIMER);
    uint32_t exp_sec = (bulb_st != 0u) ? g4bulb_read_model_exp_sec(g_appfw_base) : 0u;
    int act = g4bulb_poll_tick(bulb_st, bulb_en, exp_sec, now_ms);
    if (act == G4BULB_ACT_SEND_STOP_EVT) {
        int rc = g5_send_internal_event(G4EXTRAS_EVT_BULB_S2_STOP);
        logf_("G4BULB_STOP_PRIMARY: B门定时到期，投递 0x%08x 停止曝光 -> rc=%d",
              (unsigned)G4EXTRAS_EVT_BULB_S2_STOP, rc);
    } else if (act == G4BULB_ACT_FALLBACK_S2) {
        int r1 = g5_inject_raw_infra_event(0x00a7u, 1, 0u);
        int r2 = g5_inject_raw_infra_event(0x00a7u, 0, 1u);
        int r3 = g5_inject_raw_infra_event(0x01f1u, 0, 1u);
        logf_("G4BULB_STOP_FALLBACK: 主停止事件超时，补发 S2 脉冲+S1 释放 -> rc=(%d,%d,%d)",
              r1, r2, r3);
    }
}

static void g5_real_poll_s1_and_power_switch(uint32_t frame_done)
{
    uint64_t now_ms = g5_msec_now();
    if (!g4astra_is_safe_mode() &&
        !g4pwr_is_poweroff_active_at(now_ms) &&
        !g4usb_panel_hall_is_closed() &&
        g_real_g5_tp_obj != NULL && g_real_g5_tp_sw_fn != NULL) {
        int want_rearm = (__atomic_exchange_n(&g_g5tp_need_sw_rearm, 0u, __ATOMIC_ACQ_REL) != 0u);
        if (!want_rearm && (frame_done % 30u) == 0u) {
            uint8_t sus_b = *(const volatile uint8_t *)((uintptr_t)g_real_g5_tp_obj + 0x20u);
            uint8_t sw_b  = *(const volatile uint8_t *)((uintptr_t)g_real_g5_tp_obj + 0x32u);
            if (sus_b == 0u && sw_b == 0u) {
                want_rearm = 1;
            }
            if (sus_b == 0u && g_real_g5_tp_mode_fn != NULL) {
                int eff_fs = (g4astra_cfg_get_touch_fullscreen() != 0 || g4input_tp_cal_is_armed() != 0) ? 1 : 0;
                uint32_t exp_mode = g4input_target_tp_mode(eff_fs, g_g4_tp_saved_valid, g_g4_tp_saved_mode);
                uint32_t cur_mode = *(const volatile uint32_t *)((uintptr_t)g_real_g5_tp_obj + 0x44u);
                if (cur_mode != exp_mode) {
                    g5_real_sync_tp_mode_for_fullscreen(g4astra_cfg_get_touch_fullscreen(), "poll_mode_heal");
                }
            }
        }
        if (want_rearm) {
            uint64_t prev_heal = __atomic_load_n(&g_g5tp_last_sw_heal_ms, __ATOMIC_ACQUIRE);
            if (prev_heal == 0ULL || now_ms < prev_heal || (now_ms - prev_heal) >= 500ULL) {
                __atomic_store_n(&g_g5tp_last_sw_heal_ms, now_ms, __ATOMIC_RELEASE);
                g5_real_rearm_tp_event_sw("poll_self_heal", 1);
            }
        }
    }
    if ((frame_done % 30u) == 0u && g4pwr_is_s1_marked_down()) {
        g5_real_try_reconcile_s1_release(now_ms, 800ULL, "frame_tick");
    }
    if ((frame_done % 60u) == 0u &&
        !g4pwr_is_poweroff_active_at(now_ms)) {
        static volatile uint32_t s_off_hits = 0u;
        int32_t off_st = -1, on_st = -1;
        if (g5_real_query_diag_ev_level(0x01d2u, &off_st) == 0 &&
            g5_real_query_diag_ev_level(0x01d1u, &on_st) == 0 &&
            off_st == 1 && on_st == 0) {
            if (__sync_add_and_fetch(&s_off_hits, 1u) >= 2u) {
                __atomic_store_n(&s_off_hits, 0u, __ATOMIC_RELEASE);
                g5_trigger_poweroff_bridge(1u, "poll_01d2");
            }
        } else {
            __atomic_store_n(&s_off_hits, 0u, __ATOMIC_RELEASE);
        }
    }
}
#endif

static void g5_appfw_in_dispatch(unsigned slot, int ch, void *ev_ptr)
{
    g5_in_user_cb_t orig = (slot < G5_APPFW_IN_MAX_SLOTS) ? g_g5_appfw_in_orig_cbs[slot] : NULL;
    if (ev_ptr) {
        g5_infra_input_ev_t *ev = (g5_infra_input_ev_t *)ev_ptr;
        uint64_t now_ms = g5_msec_now();
        uintptr_t orig_va = (uintptr_t)orig & ~(uintptr_t)1u;
        if (g_appfw_base != 0u && orig_va == (g_appfw_base + G4MEDIA_OFF_INFRA_INPUT_CB)) {
            if (g4media_should_swallow_spurious_media_out(
                    ev->event_code, ev->status,
                    g4pwr_is_poweroff_active_at(now_ms))) {
                return;
            }
        }
        int need_wake = 0;
        int swallow = g4pwr_filter_infra_ev_fields_slot(
            slot, ev->event_code, &ev->status, &ev->prev_status, &ev->ex_info, &ev->repeat,
            g4ui60_get_cur_scr(), now_ms, &need_wake);
        if (need_wake) {
            g4pwr_send_upm_wake_20b(ev->event_code, now_ms);
        }
        if (swallow != 0) {
            return;
        }
        if (g_appfw_base != 0u && orig_va == (g_appfw_base + 0x0054e788u)) {
            if (ev->event_code == 0x01f1u) {
                g4pwr_note_appfw_s1_state(ev->status, now_ms);
            } else if (ev->event_code != 0x00a7u && ev->event_code != 0x18000001u &&
                       !g5_is_high_freq_dial_code(ev->event_code) &&
                       g4pwr_is_s1_marked_down()) {
#ifndef ZVE10_USB_SANDBOX
                g5_real_try_reconcile_s1_release(now_ms, 250ULL, "peer_input");
#endif
            }
        }
        if (ev->event_code == 0x0002u && ev->status == 1) {
            /* 真机 upm.ko 直接派发 KEY_TACT_POWER (0x0002 st=1) 时必须立即静音 BLE 关机链，
             * 防止 mpr::PowerOff 前 400ms 窗口内 sequence_power_off_bluetooth 弹出 0x2bf 抢占关机页 */
            g4wls_set_poweroff_quiesce(1);
            g4pwr_set_poweroff_active(1, now_ms);
        }
        if (ev->event_code == 0x00a7u && ev->status == 1 && !ev->repeat) {
            static volatile uint64_t s_last_s2_note_ms = 0ULL;
            uint64_t now_mpr = g4media_mpr_mono_ms();
            uint64_t prev_mpr = __atomic_load_n(&s_last_s2_note_ms, __ATOMIC_RELAXED);
            if (prev_mpr == 0ULL || now_mpr < prev_mpr || (now_mpr - prev_mpr) >= 5ULL) {
                __atomic_store_n(&s_last_s2_note_ms, now_mpr, __ATOMIC_RELAXED);
                g4media_note_s2(now_mpr);
            }
        }
        /* 屏蔽 10Hz 传感器事件 (0x18000001)、高频拨轮与触摸移动 (0x06000001/0x80000001)，保留全部低频物理键与电源开关追踪。
         * 先无延迟转发 orig(ch, ev_ptr) 消除快门 S1/S2 热路径上的日志锁/写盘开销，再异步输出按键追踪。 */
        int is_sensor = (ev->event_code == 0x18000001u);
        int is_dial = g5_is_high_freq_dial_code(ev->event_code);
        int is_tp_move = (ev->event_code == 0x06000001u && (uint32_t)ev->status == 0x80000001u);
        int do_trace = (!is_sensor && !is_dial && !is_tp_move);
        g5_infra_input_ev_t trace_ev;
        if (do_trace) {
            trace_ev = *ev;
        }
        if (orig) orig(ch, ev_ptr);
        if (do_trace) {
            uint32_t cnt = __sync_add_and_fetch(&g_g5_appfw_in_ev_cnt, 1u);
            logf_("G5_KEY_TRACE[cb=%d ch=%d #%u slot=%u]: code=0x%08x st=%d prev=0x%x ex=0x%x rep=%u tp=(%d,%d)",
                  (slot < G5_APPFW_IN_MAX_SLOTS) ? g_g5_appfw_in_cb_ids[slot] : -1,
                  ch, cnt, slot,
                  trace_ev.event_code, trace_ev.status, trace_ev.prev_status, trace_ev.ex_info, trace_ev.repeat,
                  (int)trace_ev.tp_x, (int)trace_ev.tp_y);
        }
        return;
    }
    if (orig) orig(ch, ev_ptr);
}

#define G5_DEFINE_APPFW_IN_WRAP(N) \
    static void g5_appfw_in_wrap_##N(int ch, void *ev_ptr) { g5_appfw_in_dispatch(N##u, ch, ev_ptr); }
G5_DEFINE_APPFW_IN_WRAP(0)  G5_DEFINE_APPFW_IN_WRAP(1)  G5_DEFINE_APPFW_IN_WRAP(2)  G5_DEFINE_APPFW_IN_WRAP(3)
G5_DEFINE_APPFW_IN_WRAP(4)  G5_DEFINE_APPFW_IN_WRAP(5)  G5_DEFINE_APPFW_IN_WRAP(6)  G5_DEFINE_APPFW_IN_WRAP(7)
G5_DEFINE_APPFW_IN_WRAP(8)  G5_DEFINE_APPFW_IN_WRAP(9)  G5_DEFINE_APPFW_IN_WRAP(10) G5_DEFINE_APPFW_IN_WRAP(11)
G5_DEFINE_APPFW_IN_WRAP(12) G5_DEFINE_APPFW_IN_WRAP(13) G5_DEFINE_APPFW_IN_WRAP(14) G5_DEFINE_APPFW_IN_WRAP(15)
G5_DEFINE_APPFW_IN_WRAP(16) G5_DEFINE_APPFW_IN_WRAP(17) G5_DEFINE_APPFW_IN_WRAP(18) G5_DEFINE_APPFW_IN_WRAP(19)
G5_DEFINE_APPFW_IN_WRAP(20) G5_DEFINE_APPFW_IN_WRAP(21) G5_DEFINE_APPFW_IN_WRAP(22) G5_DEFINE_APPFW_IN_WRAP(23)
G5_DEFINE_APPFW_IN_WRAP(24) G5_DEFINE_APPFW_IN_WRAP(25) G5_DEFINE_APPFW_IN_WRAP(26) G5_DEFINE_APPFW_IN_WRAP(27)
G5_DEFINE_APPFW_IN_WRAP(28) G5_DEFINE_APPFW_IN_WRAP(29) G5_DEFINE_APPFW_IN_WRAP(30) G5_DEFINE_APPFW_IN_WRAP(31)
#undef G5_DEFINE_APPFW_IN_WRAP

static const g5_in_user_cb_t g_g5_appfw_in_wrappers[G5_APPFW_IN_MAX_SLOTS] = {
    g5_appfw_in_wrap_0,  g5_appfw_in_wrap_1,  g5_appfw_in_wrap_2,  g5_appfw_in_wrap_3,
    g5_appfw_in_wrap_4,  g5_appfw_in_wrap_5,  g5_appfw_in_wrap_6,  g5_appfw_in_wrap_7,
    g5_appfw_in_wrap_8,  g5_appfw_in_wrap_9,  g5_appfw_in_wrap_10, g5_appfw_in_wrap_11,
    g5_appfw_in_wrap_12, g5_appfw_in_wrap_13, g5_appfw_in_wrap_14, g5_appfw_in_wrap_15,
    g5_appfw_in_wrap_16, g5_appfw_in_wrap_17, g5_appfw_in_wrap_18, g5_appfw_in_wrap_19,
    g5_appfw_in_wrap_20, g5_appfw_in_wrap_21, g5_appfw_in_wrap_22, g5_appfw_in_wrap_23,
    g5_appfw_in_wrap_24, g5_appfw_in_wrap_25, g5_appfw_in_wrap_26, g5_appfw_in_wrap_27,
    g5_appfw_in_wrap_28, g5_appfw_in_wrap_29, g5_appfw_in_wrap_30, g5_appfw_in_wrap_31,
};

#ifndef ZVE10_USB_SANDBOX
static int g5_hook_appfw_in_set_cb(void *self, int *out_id, g5_in_user_cb_t cb)
{
    if (!g_orig_g5_in_set_cb) {
        logf_("G5_IN_WARN: g_orig_g5_in_set_cb 为 NULL");
        if (out_id) *out_id = -1;
        return 0;
    }
    int reused = 0;
    unsigned slot = g4input_alloc_cb_slot(
        (uintptr_t *)g_g5_appfw_in_orig_cbs, &g_g5_appfw_in_slot_cnt,
        G5_APPFW_IN_MAX_SLOTS, (uintptr_t)cb, &reused);
    g5_in_user_cb_t reg_cb = (slot < G5_APPFW_IN_MAX_SLOTS && cb) ? g_g5_appfw_in_wrappers[slot] : cb;
    int rc = g_orig_g5_in_set_cb(self, out_id, reg_cb);
    int cb_id = out_id ? *out_id : -1;
    if (slot < G5_APPFW_IN_MAX_SLOTS) {
        g_g5_appfw_in_cb_ids[slot] = cb_id;
    }
    Dl_info dli = {0};
    dladdr((void *)cb, &dli);
    uintptr_t off = (dli.dli_fbase && (uintptr_t)cb >= (uintptr_t)dli.dli_fbase)
        ? ((uintptr_t)cb - (uintptr_t)dli.dli_fbase) : (uintptr_t)cb;
    logf_("G5_IN_SETCALLBACK[slot=%u%s]: self=%p rc=%d cb_id=%d orig_cb=%p (%s+0x%lx)",
          slot, reused ? "/reuse" : "", self, rc, cb_id, (void *)cb,
          dli.dli_fname ? dli.dli_fname : "?", (unsigned long)off);
    return rc;
}

static int g5_hook_appfw_in_set_keylist(void *self, int cb_id, const void *list, int count)
{
    logf_("G5_IN_SETKEYLIST: self=%p cb_id=%d list=%p count=%d", self, cb_id, list, count);
    if (list && count > 0) {
        int lim = (count > 256) ? 256 : count;
        char buf[256];
        int pos = 0;
        for (int i = 0; i < count; i++) {
            const uint32_t *ent = (const uint32_t *)((const uint8_t *)list + (size_t)i * 12u);
            uint32_t db = g5_dial_sub_bit(ent[0]);
            if (db != 0u) {
                __sync_fetch_and_or(&g_g5_appfw_dial_sub_mask, db);
            }
            if (ent[0] == 0x10000000u) {
                g_g5_appfw_has_kuru_left = 1;
            } else if (ent[0] == 0x01c0u) {
                g_g5_appfw_has_mode_key = 1;
            } else if (ent[0] == 0x0021u) {
                g_g5_appfw_has_tele_key = 1;
            } else if (ent[0] == 0x001fu) {
                g_g5_appfw_has_wide_key = 1;
            }
            if (i < lim) {
                int n = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s0x%x(%x,%x)",
                                 (i % 8 == 0) ? "" : " ", ent[0], ent[1], ent[2]);
                if (n > 0) pos += (pos + n < (int)sizeof(buf)) ? n : ((int)sizeof(buf) - pos - 1);
                if ((i % 8 == 7) || (i + 1 == lim)) {
                    logf_("G5_IN_KEYLIST[cb=%d %d..%d]: %s", cb_id, (i / 8) * 8, i, buf);
                    pos = 0;
                }
            }
        }
        logf_("G5_IN_DIAL_SUBMASK: cb=%d mask=0x%x", cb_id,
              (unsigned)__atomic_load_n(&g_g5_appfw_dial_sub_mask, __ATOMIC_RELAXED));
    }
    return g_orig_g5_in_set_keylist ? g_orig_g5_in_set_keylist(self, cb_id, list, count) : 0;
}
#endif /* !ZVE10_USB_SANDBOX */

#ifndef ZVE10_USB_SANDBOX
static int spawn(void *(*fn)(void *), size_t stack, const char *name);
static volatile int g_poweroff_pulse_inflight = 0;

static void *g5_poweroff_pulse_thread(void *arg)
{
    (void)arg;
    (void)g4backup_flush_if_dirty();
    if (g5_inject_raw_infra_event(0x0002u, 1, 0u) == 0) {
        usleep(30000);
        g5_inject_raw_infra_event(0x0002u, 0, 1u);
    } else {
        g5_send_internal_event(0x020f0005u);
        usleep(30000);
        g5_send_internal_event(0x020f0004u);
    }
    __atomic_store_n(&g_poweroff_pulse_inflight, 0, __ATOMIC_RELEASE);
    return NULL;
}

static void g5_real_diag_input_cb(int ch, void *ev_ptr)
{
    if (!ev_ptr) return;
    const g5_infra_input_ev_t *ev = (const g5_infra_input_ev_t *)ev_ptr;
    /* 屏蔽 10Hz 高频传感器 (0x18000001) 与触摸移动；高频拨轮仅跳过诊断日志，保留下方 KURU_LEFT 转发判定 */
    if (ev->event_code == 0x18000001u ||
        (ev->event_code == 0x06000001u && (uint32_t)ev->status == 0x80000001u)) {
        return;
    }

    if (!g5_is_high_freq_dial_code(ev->event_code)) {
        uint32_t cnt = __sync_add_and_fetch(&g_g5_in_raw_cnt, 1u);
        logf_("G5_IN_ALL_RAW[#%u ch=%d]: code=0x%08x st=%d prev=0x%x ex=0x%x rep=%u tp=(%d,%d)",
              cnt, ch, ev->event_code, ev->status, ev->prev_status, ev->ex_info, ev->repeat,
              (int)ev->tp_x, (int)ev->tp_y);
    } else {
        uint32_t db = g5_dial_sub_bit(ev->event_code);
        int is_sub = (db != 0u) && ((__atomic_load_n(&g_g5_appfw_dial_sub_mask, __ATOMIC_RELAXED) & db) != 0u);
        uint32_t dcnt = __sync_add_and_fetch(&g_g5_in_dial_raw_cnt, 1u);
        if (dcnt <= 24u || (dcnt % 200u) == 0u) {
            logf_("G5_IN_DIAL_RAW[#%u ch=%d]: code=0x%08x st=%d prev=0x%x sub=%d",
                  dcnt, ch, ev->event_code, ev->status, ev->prev_status, is_sub);
        }
        if (db != 0u && !is_sub &&
            g_real_handoff_stage && strcmp(g_real_handoff_stage, "g5_main_loop") == 0) {
            g5_inject_raw_infra_event(ev->event_code, ev->status, ev->prev_status);
        }
    }

    if (g4usb_is_hdmi_keycode(ev->event_code) ||
        ev->event_code == G5_EVENT_INPUT_HDMI_JACK_ON ||
        ev->event_code == G5_EVENT_INPUT_HDMI_JACK_OFF) {
        int h_conn = (ev->event_code == G5_EVENT_INPUT_HDMI_JACK_ON) ? 1 :
                     (ev->event_code == G5_EVENT_INPUT_HDMI_JACK_OFF) ? 0 :
                     ((ev->status != 0) ? 1 : 0);
        g4usb_set_hdmi_connected(h_conn);
        logf_("G4HDMI_JACK_EDGE: code=0x%08x st=%d prev=0x%x -> hdmi_connected=%d",
              ev->event_code, ev->status, ev->prev_status, h_conn);
    }

    {
        int was_closed = g4usb_panel_hall_is_closed();
        int32_t prev_pins[3] = { 0, 1, 0 };
        (void)g4usb_panel_hall_lookup(G4INPUT_PHY_PANEL_CLOSE_IN, &prev_pins[0], NULL);
        (void)g4usb_panel_hall_lookup(G4INPUT_PHY_PANEL_NORMAL_REAR, &prev_pins[1], NULL);
        (void)g4usb_panel_hall_lookup(G4INPUT_PHY_PANEL_SELFIE_180, &prev_pins[2], NULL);
        int hall_noted = g4usb_panel_hall_note_edge(ev->event_code, ev->status);
        int32_t eff_hall_st = ev->status;
        if (ev->event_code == G4INPUT_PHY_PANEL_POSTURE) {
            (void)g4usb_panel_hall_lookup(G4INPUT_PHY_PANEL_POSTURE, &eff_hall_st, NULL);
        }
#ifndef ZVE10_USB_SANDBOX
        if (hall_noted &&
            (ev->event_code == G4INPUT_PHY_PANEL_POSTURE ||
             (ev->event_code == G4INPUT_PHY_PANEL_HINGE_OPEN && ev->status != 0)) &&
            g_real_handoff_stage && strcmp(g_real_handoff_stage, "g5_main_loop") == 0) {
            static const uint32_t k_pin_codes[3] = {
                G4INPUT_PHY_PANEL_CLOSE_IN,
                G4INPUT_PHY_PANEL_NORMAL_REAR,
                G4INPUT_PHY_PANEL_SELFIE_180
            };
            for (unsigned pi = 0u; pi < 3u; pi++) {
                int32_t cur_pin = prev_pins[pi];
                if (g4usb_panel_hall_lookup(k_pin_codes[pi], &cur_pin, NULL) && cur_pin != prev_pins[pi]) {
                    (void)g5_inject_raw_infra_event(k_pin_codes[pi], cur_pin, (cur_pin == 0) ? 1u : 0u);
                }
            }
        }
#endif
        int flag_noted = g4disp_update_panel_flip_flags(&g_real_osd_rot, ev->event_code, eff_hall_st);
        if (hall_noted || flag_noted) {
            int now_closed = g4usb_panel_hall_is_closed();
            if ((was_closed && !now_closed) ||
                (ev->event_code == G4INPUT_PHY_PANEL_CLOSE_IN && ev->status == 0 && ev->prev_status != 0u)) {
                /* 屏幕从扣合态拉开为侧翻屏：唤醒 LCD 与触摸 IC，绝不翻转 OSD 基线以防倒置 */
                if (g4pwr_is_sleeping()) {
                    g4pwr_on_usb_jack_wake("hall_lid_open");
                }
                g5_real_ensure_touch_panel_awake("HALL_OPEN", 0);
            }
            void *tp = g_real_g5_tp_obj;
            uint8_t d0 = tp ? *(const volatile uint8_t *)((uintptr_t)tp + 0x30u) : 0u;
            uint8_t d1 = tp ? *(const volatile uint8_t *)((uintptr_t)tp + 0x31u) : 0u;
            logf_("G5_PANEL_POSTURE: code=0x%04x st=%d flip_flags=0x%x base_rot=%u out_rot=%u selfie=%d closed=%d tp_dir=(%u,%u)",
                  ev->event_code, ev->status, g_real_osd_rot.flip_flags,
                  g_real_osd_rot.baseline_rot, g_real_osd_rot.last_out_rot,
                  g4usb_panel_hall_is_selfie(), now_closed,
                  (unsigned)d0, (unsigned)d1);
        }
    }

    /* ZV-E10 顶部 Still/Movie/S&Q 模式键与 W/T 变焦杆转发 */
    if (g4astra_cfg_get_vlog_hw_keys() != 0 &&
        g_real_handoff_stage && strcmp(g_real_handoff_stage, "g5_main_loop") == 0) {
        uint32_t fwd_code = 0u, g5_ev = 0u;
        if (g4input_resolve_vlog_raw_key(ev->event_code, ev->status,
                                         g4astra_cfg_get_mode_key_code(),
                                         g_g5_appfw_has_mode_key,
                                         g_g5_appfw_has_tele_key,
                                         g_g5_appfw_has_wide_key,
                                         &fwd_code, &g5_ev)) {
            int inj_rc = g5_inject_raw_infra_event(fwd_code, ev->status, ev->prev_status);
            if (inj_rc != 0) {
                (void)g5_send_internal_event(g5_ev);
            }
            logf_("G5_IN_VLOG_FWD: raw=0x%04x st=%d -> fwd=0x%04x ev=0x%08x (inj_rc=%d)",
                  ev->event_code, ev->status, fwd_code, g5_ev, inj_rc);
        }
    }

    /* 触控四角校准期间若用户按 MENU/回放/Fn 离开实时取景，自动取消校准并恢复原厂触控区，防止误吞或误采菜单点击 */
    if (!g4astra_is_safe_mode() && g4input_tp_cal_is_armed() != 0 &&
        ev->status == 1 && ev->prev_status != 1u &&
        (ev->event_code == 0x01abu || ev->event_code == 0x01f7u || ev->event_code == 0x7095u)) {
        g4input_tp_cal_cancel();
        g5_cokee_on_tp_cal_finished(0);
        g4menu_cokee_notify_dirty(0x0566u);
        logf_("DG7_AUTO_CANCEL: key=0x%04x 退出取景页四角校准", ev->event_code);
    }

    /* ZV-E10 二段电源拨片 OFF (0x01d2) 及直接派发的 KEY_TACT_POWER (0x0002):
     * 第一时间进入 BLE 关机静默保护态，避免异步线程在 mpr::PowerOff 前误报蓝牙错误抢占 scr_power_off */
    if (ev->event_code == 0x0002u && ev->status == 1 && ev->prev_status != 1u) {
        g4wls_set_poweroff_quiesce(1);
        g4pwr_set_poweroff_active(1, g5_msec_now());
    }
    if (ev->event_code == 0x01d1u && ev->status == 1 && ev->prev_status != 1u) {
        __atomic_store_n(&g_poweroff_pending_before_main, 0, __ATOMIC_RELEASE);
        g4wls_set_poweroff_quiesce(0);
        g4pwr_set_poweroff_active(0, g5_msec_now());
    }
    if (ev->event_code == 0x01d2u && ev->status == 1 && ev->prev_status != 1u) {
        if (g_real_handoff_stage && strcmp(g_real_handoff_stage, "g5_main_loop") == 0) {
            g5_trigger_poweroff_bridge(ev->prev_status, "edge_01d2");
        } else {
            __atomic_store_n(&g_poweroff_pending_before_main, 1, __ATOMIC_RELEASE);
            logf_("G5_IN_POWER_OFF_DEFER: 启动期检测到电源拨片 OFF (0x01d2 st=1 prev=%u)，待进入主循环后关机",
                  ev->prev_status);
        }
    }
}

#ifndef ZVE10_USB_SANDBOX
static void g5_trigger_poweroff_bridge(uint32_t prev_st, const char *reason)
{
    g4wls_set_poweroff_quiesce(1);
    g4pwr_set_poweroff_active(1, g5_msec_now());
    if (__atomic_exchange_n(&g_poweroff_pulse_inflight, 1, __ATOMIC_ACQ_REL) == 0) {
        logf_("G5_IN_POWER_OFF_BRIDGE [%s]: 触发关机桥接 (prev=%u)，异步唤醒 poweroff_pulse 注入 KEY_TACT_POWER (0x0002)",
              reason ? reason : "?", prev_st);
        if (spawn(g5_poweroff_pulse_thread, 64u * 1024u, "poweroff_pulse") != 0) {
            __atomic_store_n(&g_poweroff_pulse_inflight, 0, __ATOMIC_RELEASE);
            if (g5_inject_raw_infra_event(0x0002u, 1, 0u) == 0) {
                g5_inject_raw_infra_event(0x0002u, 0, 1u);
            } else {
                g5_send_internal_event(0x020f0005u);
            }
        }
    }
}
#endif

static void g5_init_real_g5_input_probe(uintptr_t ob5_base)
{
    static const unsigned char exp_get[8]  = {0xb0u, 0xb5u, 0x84u, 0xb0u, 0x24u, 0x49u, 0x04u, 0xafu};
    static const unsigned char exp_scb[8]  = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x04u, 0x46u, 0x84u, 0xb0u};
    static const unsigned char exp_sall[8] = {0xb0u, 0xb5u, 0x0cu, 0x46u, 0x00u, 0xafu, 0x05u, 0x46u};
    static const unsigned char exp_skl[8]  = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0xa3u, 0xb0u, 0x04u, 0xafu};

    uintptr_t get_va  = ob5_base + 0x00208004u;
    uintptr_t scb_va  = ob5_base + 0x002085b4u;
    uintptr_t sall_va = ob5_base + 0x002089e8u;
    uintptr_t skl_va  = ob5_base + 0x002092d0u;

    if (memcmp((const void *)scb_va, exp_scb, sizeof(exp_scb)) == 0) {
        g_orig_g5_in_set_cb = (g5_infra_set_cb_fn_t)(scb_va | 1u);
    } else {
        logf_("REAL_INPUT_WARN: libOb5 InfraInput::SetCallback (+0x2085b4) 前言不匹配");
    }
    if (memcmp((const void *)skl_va, exp_skl, sizeof(exp_skl)) == 0) {
        g_orig_g5_in_set_keylist = (g5_infra_set_keylist_fn_t)(skl_va | 1u);
    } else {
        logf_("REAL_INPUT_WARN: libOb5 InfraInput::SetEventKeyList (+0x2092d0) 前言不匹配");
    }
    if (memcmp((const void *)sall_va, exp_sall, sizeof(exp_sall)) == 0) {
        g_g5_in_set_keylist_all = (g5_infra_set_keylist_all_fn_t)(sall_va | 1u);
    }

    if (memcmp((const void *)get_va, exp_get, sizeof(exp_get)) == 0 && g_orig_g5_in_set_cb) {
        void *pG5In = ((g5_infra_get_inst_fn_t)(get_va | 1u))();
        g_real_g5_in_obj = pG5In;
        if (pG5In) {
            int rc = g_orig_g5_in_set_cb(pG5In, &g_real_g5_diag_cb_id, g5_real_diag_input_cb);
            int all_rc = -1;
            if (g_g5_in_set_keylist_all && g_real_g5_diag_cb_id >= 0) {
                all_rc = g_g5_in_set_keylist_all(pG5In, g_real_g5_diag_cb_id);
            }
            logf_("REAL_INPUT: libOb5 InfraInput 全键诊断探针已注册 pIn=%p cb_id=%d rc=%d all_rc=%d",
                  pG5In, g_real_g5_diag_cb_id, rc, all_rc);
#ifndef ZVE10_USB_SANDBOX
            if (all_rc > 0 && !g4astra_is_safe_mode()) {
                g5_real_resync_panel_hall_from_ob5("COLD_PROBE", 0, 1);
            }
#endif
        } else {
            logf_("REAL_INPUT_WARN: libOb5 InfraInput::GetInstance 返回 NULL");
        }
    } else {
        logf_("REAL_INPUT_WARN: libOb5 InfraInput::GetInstance (+0x208004) 前言不匹配");
    }
}

static void g5_start_real_input_services(uintptr_t ob5_base)
{
    static const struct {
        uint32_t      off;
        unsigned char exp[4];
        int           has_arg;
        const char   *name;
    } steps[] = {
        {0x208134u, {0x80, 0xb5, 0x84, 0xb0}, 0, "libOb5:infra_input_injS"},
        {0x2080bcu, {0xb0, 0xb5, 0x84, 0xb0}, 1, "libOb5:infra_input_rfR"},
        {0x201370u, {0x80, 0xb5, 0x84, 0xb0}, 0, "libOb5:infra_tp_injS"},
        {0x2012c0u, {0xb0, 0xb5, 0x84, 0xb0}, 1, "libOb5:infra_tp_rfR"},
    };
    g_real_handoff_stage = "g5_input_init";
    for (unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        const void *addr = (const void *)(ob5_base + steps[i].off);
        if (memcmp(addr, steps[i].exp, 4) != 0) {
            logf_("REAL_INPUT: %s (+0x%x) 前言字节不匹配，跳过", steps[i].name, steps[i].off);
            continue;
        }
        uint64_t t0 = g5_msec_now();
        int rc = 0;
        if (steps[i].has_arg) {
            rc = ((int (*)(uint32_t))((uintptr_t)addr | 1u))(0u);
        } else {
            rc = ((int (*)(void))((uintptr_t)addr | 1u))();
        }
        logf_("REAL_INPUT: %s rc=%d elapsed=%llu ms",
              steps[i].name, rc, (unsigned long long)(g5_msec_now() - t0));
    }

    /* 主动激活五代 libOb5:InfraTp 硬件工作模式 (0x01010227) 与事件开关，并挂载零侵入 vtable[4] 收包探针 */
    {
        static const unsigned char exp_get[8]  = {0xb0u, 0xb5u, 0x84u, 0xb0u, 0x21u, 0x49u, 0x04u, 0xafu};
        static const unsigned char exp_sw[8]   = {0xb0u, 0xb5u, 0x84u, 0xb0u, 0x17u, 0x4bu, 0x0cu, 0x46u};
        static const unsigned char exp_raw[8]  = {0xb0u, 0xb5u, 0x84u, 0xb0u, 0x09u, 0x4bu, 0x05u, 0x46u};
        static const unsigned char exp_mode[8] = {0xf0u, 0xb5u, 0x87u, 0xb0u, 0x04u, 0xafu, 0x02u, 0x23u};
        static const unsigned char exp_set[8]  = {0x2du, 0xe9u, 0xf0u, 0x43u, 0x89u, 0xb0u, 0x04u, 0xafu};
        uintptr_t get_va  = ob5_base + 0x00201218u;
        uintptr_t sw_va   = ob5_base + 0x002007a4u;
        uintptr_t raw_va  = ob5_base + 0x001fef3cu;
        uintptr_t mode_va = ob5_base + 0x001ff060u;
        uintptr_t set_va  = ob5_base + 0x001fefb0u;
        if (memcmp((const void *)get_va, exp_get, sizeof(exp_get)) == 0) {
            typedef void *(*g5_tp_get_fn_t)(void);
            typedef int   (*g5_tp_set_fn_t)(void *self, uint32_t a, uint32_t b, uint32_t c);
            void *pG5Tp = ((g5_tp_get_fn_t)(get_va | 1u))();
            if (pG5Tp) {
                g_real_g5_tp_obj = pG5Tp;
                uint8_t  sus_b   = *(const volatile uint8_t  *)((uintptr_t)pG5Tp + 0x20u);
                uint8_t  dir0    = *(const volatile uint8_t  *)((uintptr_t)pG5Tp + 0x30u);
                uint8_t  dir1    = *(const volatile uint8_t  *)((uintptr_t)pG5Tp + 0x31u);
                g_g5_tp_base_dir0 = dir0;
                g_g5_tp_base_dir1 = dir1;
                g_g5_tp_base_dir_valid = 1;
                uint8_t  sw_b    = *(const volatile uint8_t  *)((uintptr_t)pG5Tp + 0x32u);
                uint8_t  raw_b   = *(const volatile uint8_t  *)((uintptr_t)pG5Tp + 0x35u);
                uint32_t s0      = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x38u);
                uint32_t s1      = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x3cu);
                uint32_t s2      = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x40u);
                uint32_t mode    = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x44u);
                uint32_t mx      = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x58u);
                uint32_t my      = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x5cu);
                uint32_t key_cnt = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x1cu);
                logf_("REAL_INPUT: libOb5 InfraTp=%p 初始状态: sus=%u dir=(%u,%u) ev_sw=%u raw=%u mode=%u settings=(%u,%u,%u) max=(%u,%u) keys=%u",
                      pG5Tp, (unsigned)sus_b, (unsigned)dir0, (unsigned)dir1,
                      (unsigned)sw_b, (unsigned)raw_b, mode, s0, s1, s2, mx, my, key_cnt);

                if (g_g4_tp_saved_valid && (g_g4_tp_saved_s0 | g_g4_tp_saved_s1 | g_g4_tp_saved_s2) != 0u &&
                    memcmp((const void *)set_va, exp_set, sizeof(exp_set)) == 0) {
                    int set_rc = ((g5_tp_set_fn_t)(set_va | 1u))(pG5Tp, g_g4_tp_saved_s0, g_g4_tp_saved_s1, g_g4_tp_saved_s2);
                    logf_("REAL_INPUT: libOb5 InfraTp::SetResourceTpSettings(%u,%u,%u) rc=%d",
                          g_g4_tp_saved_s0, g_g4_tp_saved_s1, g_g4_tp_saved_s2, set_rc);
                }

                int touch_fs = g4astra_cfg_get_touch_fullscreen();
                uint32_t target_mode = g4input_target_tp_mode(touch_fs, g_g4_tp_saved_valid, g_g4_tp_saved_mode);
                if (memcmp((const void *)mode_va, exp_mode, sizeof(exp_mode)) == 0) {
                    g_real_g5_tp_mode_fn = (g5_tp_mode_fn_t)(mode_va | 1u);
                    int mode_rc = g_real_g5_tp_mode_fn(pG5Tp, target_mode);
                    logf_("REAL_INPUT: libOb5 InfraTp::SetResourceTpMode(%u) touch_fs=%d -> rc=%d (new mode=%u)",
                          target_mode, touch_fs, mode_rc, *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x44u));
                } else {
                    logf_("REAL_INPUT_WARN: SetResourceTpMode (+0x1ff060) 前言不匹配，跳过");
                }

                /* 先置 0 再置 1，强制穿透 SetTpEventSw 的 old==new 短路检查并向 0x7a0020 发送刷新包 */
                if (memcmp((const void *)sw_va, exp_sw, sizeof(exp_sw)) == 0) {
                    g_real_g5_tp_sw_fn = (g5_tp_sw_fn_t)(sw_va | 1u);
                    g_real_g5_tp_sw_fn(pG5Tp, 0u);
                    g_real_g5_tp_sw_fn(pG5Tp, 1u);
                }
                /* 关闭冗余 raw 包 (0x06000002)，避免 I-TpRecv -> I-InputRecv -> appFw 队列吞吐翻倍 */
                if (memcmp((const void *)raw_va, exp_raw, sizeof(exp_raw)) == 0) {
                    ((g5_tp_sw_fn_t)(raw_va | 1u))(pG5Tp, 0u);
                }

                /* 克隆 InfraTp vtable 以非侵入方式拦截 vtable[4] 观测 I-TpRecv 真实收包（扩容至 32 槽防止高层虚函数越界） */
                uintptr_t *orig_vt = *(uintptr_t **)pG5Tp;
                if (orig_vt && (((uintptr_t)orig_vt & 3u) == 0u) &&
                    ((orig_vt[4] & ~(uintptr_t)1u) == ob5_base + 0x001fe4f2u)) {
                    for (int vi = -2; vi < G5TP_VTABLE_COPY_SLOTS; vi++) {
                        g_g5tp_vtable_storage[vi + 2] = orig_vt[vi];
                    }
                    g_g5tp_orig_vt4 = (g5_tp_vt4_fn_t)orig_vt[4];
                    g_g5tp_vtable_storage[4 + 2] = (uintptr_t)real_g5tp_vt4_hook;
                    __sync_synchronize();
                    *(uintptr_t **)pG5Tp = &g_g5tp_vtable_storage[2];
                    logf_("REAL_INPUT: libOb5 InfraTp vtable[4] (0x%lx) 收包探针已挂载 (clone=%d slots)",
                          (unsigned long)orig_vt[4], G5TP_VTABLE_COPY_SLOTS);
                }

                /* 打印校准/有效区参数，确认 I-TpRecv 坐标映射缩放系数不为 0 */
                {
                    uint32_t area0 = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x48u);
                    uint32_t area1 = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x4cu);
                    uint32_t area2 = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x50u);
                    uint32_t area3 = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x54u);
                    int32_t  off_x = *(const volatile int32_t  *)((uintptr_t)pG5Tp + 0x60u);
                    int32_t  off_y = *(const volatile int32_t  *)((uintptr_t)pG5Tp + 0x64u);
                    int32_t  min_x = *(const volatile int32_t  *)((uintptr_t)pG5Tp + 0x68u);
                    int32_t  min_y = *(const volatile int32_t  *)((uintptr_t)pG5Tp + 0x6cu);
                    int32_t  scl_x = *(const volatile int32_t  *)((uintptr_t)pG5Tp + 0x80u);
                    int32_t  scl_y = *(const volatile int32_t  *)((uintptr_t)pG5Tp + 0x84u);
                    logf_("REAL_INPUT: libOb5 InfraTp 校准参数: area=(%u,%u,%u,%u) off=(%d,%d) raw_min=(%d,%d) scale=(%d,%d)",
                          area0, area1, area2, area3, off_x, off_y, min_x, min_y, scl_x, scl_y);
                }

                g5_apply_g4_tp_calib(pG5Tp, "COLD_BOOT");

                /* 向 LIRO 0x01010227 下发 VdfDisplayCmdSetPanelOut(cmd=4,1) 与 VdfInputCmdSetTouchPanel(cmd=3,1) 唤醒物理触摸 IC */
                {
                    static const unsigned char exp_send[12] = {
                        0x2du, 0xe9u, 0xf0u, 0x47u, 0x8au, 0xb0u, 0x04u, 0xafu, 0x91u, 0x46u, 0x1du, 0x46u
                    };
                    uintptr_t send_va = ob5_base + 0x0020d094u;
                    if (memcmp((const void *)send_va, exp_send, sizeof(exp_send)) == 0) {
                        g_g5tp_ob5_send_msg = (g5_ob5_send_msg_fn_t)(send_va | 1u);
                        uint32_t cmd4[2] = { 4u, 1u };
                        uint32_t cmd3[2] = { 3u, 1u };
                        int rc4 = g_g5tp_ob5_send_msg(pG5Tp, 0x01010227u, cmd4, (uint32_t)sizeof(cmd4), 2u, 0u);
                        usleep(50000);
                        int rc3 = g_g5tp_ob5_send_msg(pG5Tp, 0x01010227u, cmd3, (uint32_t)sizeof(cmd3), 2u, 0u);
                        int post_mode_rc = g_real_g5_tp_mode_fn ? g_real_g5_tp_mode_fn(pG5Tp, target_mode) : -1;
                        logf_("REAL_INPUT: LIRO 0x01010227 硬件唤醒 cmd=4(1)->rc=%d, cmd=3(1)->rc=%d, mode(%u)->rc=%d",
                              rc4, rc3, target_mode, post_mode_rc);
                    } else {
                        logf_("REAL_INPUT_WARN: libOb5 ob5_send_msg (+0x20d094) 12B 前言不匹配，跳过 0x01010227 硬件唤醒");
                    }
                }

                sw_b  = *(const volatile uint8_t  *)((uintptr_t)pG5Tp + 0x32u);
                raw_b = *(const volatile uint8_t  *)((uintptr_t)pG5Tp + 0x35u);
                mode  = *(const volatile uint32_t *)((uintptr_t)pG5Tp + 0x44u);
                logf_("REAL_INPUT: libOb5 InfraTp 激活完成: sus=%u ev_sw=%u raw=%u mode=%u",
                      (unsigned)*(const volatile uint8_t *)((uintptr_t)pG5Tp + 0x20u),
                      (unsigned)sw_b, (unsigned)raw_b, mode);
            } else {
                logf_("REAL_INPUT_WARN: libOb5 InfraTp::GetInstance 返回 NULL");
            }
        } else {
            logf_("REAL_INPUT_WARN: libOb5 InfraTp::GetInstance (+0x201218) 前言字节不匹配，跳过开关激活");
        }
    }
    g4pwr_set_wake_refresh_cb(g4real_wake_refresh_cb);
    g5_init_real_g5_input_probe(ob5_base);
    g_real_in_init_done = 1;
    g_real_handoff_stage = "g5_input_ready";
}
#endif /* !ZVE10_USB_SANDBOX */
#endif /* ZVE10_REAL_DEVICE */
#endif /* G4HOST_TARGET_REAL_PHASE_HANDOFF */

#ifdef G4HOST_TARGET_REAL_PHASE_HEARTBEAT
/* Real device heartbeat & SD astra.ini hot-sync */
#if defined(ZVE10_REAL_DEVICE) && !defined(ZVE10_USB_SANDBOX)

static pthread_mutex_t g_real_sd_sync_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t g_real_sd_sync_async_inflight = 0u;
static volatile int g_real_pf2_lut_scanned = 0;

static void g5_real_reset_sd_wake_flags(void)
{
    __atomic_store_n(&g_real_pf2_lut_scanned, 0, __ATOMIC_RELEASE);
}

static void g5_real_try_scan_pf2_luts_once(const char *stage)
{
    if (g4astra_is_safe_mode() ||
        __atomic_load_n(&g_real_pf2_lut_scanned, __ATOMIC_ACQUIRE) != 0 ||
        !g4media_is_drive_mounted_in_g4((uint8_t)'A')) {
        return;
    }
    if (g4liro_pack_get_grp_cnt() > 1) {
        __atomic_store_n(&g_real_pf2_lut_scanned, 1, __ATOMIC_RELEASE);
        return;
    }
    int n_grp = g4liro_scan_pf2_packs();
    if (n_grp >= 1) {
        __atomic_store_n(&g_real_pf2_lut_scanned, 1, __ATOMIC_RELEASE);
        if (n_grp > 1 && g_astra_menu_app_base != 0u) {
            (void)g4menu_cokee_sync_donor_maps(g_astra_menu_app_base, 1);
            g4menu_cokee_notify_dirty(0x0455u);
            g4menu_cokee_notify_dirty(0x058bu);
        }
        logf_("REAL_PF2_LUT[%s]: scanned %d groups via PrFILE2 A:/", stage ? stage : "?", n_grp);
    }
}

#define G4ASTRA_SD_PF2_STAGE_DIR "/tmp/astra_sd_pf2"

/* >=64GB exFAT SDXC 卡在四代内核无 exfat.ko 驱动（mount vfat 返回 EINVAL），
 * 当 PrFILE2 已挂载 A: 时，通过 Fsys_Open(mode=0x1)/Fsys_Read 将 A:/ASTRA 配置暂存至 /tmp 同步 */
static int g5_real_pf2_copy_file_to_local(const g4media_fsys_api_t *api,
                                          const char *pf2_path,
                                          const char *local_path,
                                          size_t max_bytes)
{
    if (!api || !api->f_open || !api->f_read || !api->f_close || !pf2_path || !local_path) {
        return -1;
    }
    uint32_t pfd = 0u;
    if (api->f_open(pf2_path, &pfd, 0x1u) != 0) {
        return -1;
    }
    char buf[G4ASTRA_CFG_MAX_INI_BYTES];
    size_t cap = (max_bytes < sizeof(buf)) ? max_bytes : sizeof(buf);
    size_t total = 0u;
    while (total < cap) {
        uint32_t chunk = (uint32_t)(cap - total);
        if (chunk > 4096u) chunk = 4096u;
        int n = api->f_read(pfd, buf + total, chunk);
        if (n < 0) {
            (void)api->f_close(pfd);
            return -1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
        if ((uint32_t)n < chunk) {
            break;
        }
    }
    (void)api->f_close(pfd);
    return g4astra_write_atomic_buf(local_path, buf, total);
}

static int g5_real_stage_sd_cfg_via_prfile2(const char *stage_root)
{
    if (!stage_root || !g4media_is_drive_mounted_in_g4((uint8_t)'A')) {
        return -1;
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api || !api->available || !api->f_open || !api->f_read || !api->f_close) {
        return -1;
    }
    char dir_astra[288];
    char dir_cfg[304];
    if (snprintf(dir_astra, sizeof(dir_astra), "%s/ASTRA", stage_root) >= (int)sizeof(dir_astra) ||
        snprintf(dir_cfg, sizeof(dir_cfg), "%s/ASTRA/cfg", stage_root) >= (int)sizeof(dir_cfg)) {
        return -1;
    }
    if ((mkdir(stage_root, 0755) != 0 && errno != EEXIST) ||
        (mkdir(dir_astra, 0755) != 0 && errno != EEXIST) ||
        (mkdir(dir_cfg, 0755) != 0 && errno != EEXIST)) {
        return -1;
    }

    static const struct {
        const char *pf2;
        const char *rel;
        size_t      max_sz;
    } k_files[] = {
        { "A:/ASTRA/astra.ini",     "/ASTRA/astra.ini",     G4ASTRA_CFG_MAX_INI_BYTES },
        { "A:/ASTRA/cfg/risky_on",  "/ASTRA/cfg/risky_on",  64u },
        { "A:/ASTRA/cfg/safe_mode", "/ASTRA/cfg/safe_mode", 64u },
        { "A:/ASTRA/safe_mode",     "/ASTRA/safe_mode",     64u },
        { "A:/ASTRA/cfg/reset_cfg", "/ASTRA/cfg/reset_cfg", 64u },
        { "A:/ASTRA/reset_cfg",     "/ASTRA/reset_cfg",     64u },
        { "A:/ASTRA/cfg/make_wbi",  "/ASTRA/cfg/make_wbi",  64u },
    };

    int staged_any = 0;
    for (size_t i = 0u; i < sizeof(k_files) / sizeof(k_files[0]); ++i) {
        char dst[320];
        if (snprintf(dst, sizeof(dst), "%s%s", stage_root, k_files[i].rel) >= (int)sizeof(dst)) {
            continue;
        }
        (void)unlink(dst);
        if (g5_real_pf2_copy_file_to_local(api, k_files[i].pf2, dst, k_files[i].max_sz) == 0) {
            staged_any++;
        }
    }
    if (staged_any > 0) {
        char gate_p[320];
        if (snprintf(gate_p, sizeof(gate_p), "%s/ASTRA/cfg/risky_on", stage_root) < (int)sizeof(gate_p) &&
            access(gate_p, F_OK) == 0) {
            __atomic_store_n(&g4astra_sd_gate_state, 1, __ATOMIC_RELEASE);
        }
        return 0;
    }
    return -1;
}

/* 可在心跳线程与 WBI 暖启动唤醒路径共用的 SD 配置/扩展包同步入口 */
static void g5_real_try_sync_sd_once(const char *stage)
{
    if (__atomic_load_n(&g4astra_sd_synced, __ATOMIC_ACQUIRE) != 0) {
        return;
    }
    if (pthread_mutex_trylock(&g_real_sd_sync_mu) != 0) {
        return;
    }
    if (__atomic_load_n(&g4astra_sd_synced, __ATOMIC_ACQUIRE) != 0) {
        pthread_mutex_unlock(&g_real_sd_sync_mu);
        return;
    }
    const char *sync_root = G4ASTRA_SD_MNT_DIR;
    const char *export_log_dir = LOG_DIR;
    int using_pf2_stage = 0;
    int sd_tok = g4astra_sd_mount_ro_acquire(stage ? stage : "REAL_SD_SYNC");
    (void)g4astra_sd_gate_init();

    if (sd_tok < 0 && g5_real_stage_sd_cfg_via_prfile2(G4ASTRA_SD_PF2_STAGE_DIR) == 0) {
        sync_root = G4ASTRA_SD_PF2_STAGE_DIR;
        export_log_dir = NULL; /* 暂存目录为本地 /tmp，无需向 /tmp 重复拷入日志 */
        using_pf2_stage = 1;
    }

    g4astra_check_safe_flag(sync_root);
    if (access(sync_root, R_OK | X_OK) != 0) {
        g4astra_sd_mount_ro_release(sd_tok, stage ? stage : "REAL_SD_SYNC");
        pthread_mutex_unlock(&g_real_sd_sync_mu);
        return;
    }
    if (!using_pf2_stage) {
        struct stat st_sd, st_mnt;
        if (stat(G4ASTRA_SD_MNT_DIR, &st_sd) != 0 || stat(G4ASTRA_SD_MNT_PARENT, &st_mnt) != 0) {
            g4astra_sd_mount_ro_release(sd_tok, stage ? stage : "REAL_SD_SYNC");
            pthread_mutex_unlock(&g_real_sd_sync_mu);
            return;
        }
        if (!(st_sd.st_dev != st_mnt.st_dev ||
              access(G4ASTRA_SD_MNT_DIR "/DCIM", F_OK) == 0 ||
              access(G4ASTRA_SD_MNT_DIR "/ASTRA", F_OK) == 0)) {
            g4astra_sd_mount_ro_release(sd_tok, stage ? stage : "REAL_SD_SYNC");
            pthread_mutex_unlock(&g_real_sd_sync_mu);
            return;
        }
    }
    if (g4astra_cfg_sync_with_sd_root(sync_root, ASTRA_INI_PATH, export_log_dir) != 0) {
        g4astra_sd_mount_ro_release(sd_tok, stage ? stage : "REAL_SD_SYNC");
        pthread_mutex_unlock(&g_real_sd_sync_mu);
        return;
    }
    g4usb_set_conflict_wait_ms((uint32_t)g4astra_cfg_get_usb_conflict_wait_ms());
    g4usb_set_uvc_streaming_enabled(g4astra_cfg_get_uvc_streaming());
    g4usb_set_usb_spoof_zv1m2(g4astra_cfg_get_usb_spoof_zv1m2());
    g4usb_set_ble_spoof_u0(g4astra_cfg_get_ble_spoof_u0());
    g4usb_set_bt_debug(g4astra_cfg_get_bt_debug());
    g4backup_set_debounce_ms((uint32_t)g4astra_cfg_get_kv_debounce_ms());
    g4backup_set_disp_histogram_default(g4astra_cfg_get_disp_histogram());
    g4backup_set_hdmi_clean_default(g4astra_cfg_get_hdmi_clean_output());
    g4backup_set_hide_iem_nag_default(g4astra_cfg_get_hide_iem_nag());
    g4optics_set_unlock_emount(g4astra_cfg_get_unlock_emount());
    g4media_set_enter_rec_synth_on_err(g4astra_cfg_get_enter_rec_synth_on_err());
    g4media_set_allow_in_camera_format(g4astra_cfg_get_allow_in_camera_format());
    g4wls_set_wifi5g_enabled(g4astra_cfg_get_wifi_5ghz_unlock());
    g4pwr_set_wake_orient_enabled(g4astra_cfg_get_wake_orient_fix());
    g4batt_set_enabled(g4astra_cfg_get_battery_pct());
    g5_real_sync_tp_mode_for_fullscreen(g4astra_cfg_get_touch_fullscreen(), "sd_sync");
    g4cal_set_config((uint32_t)g4astra_cfg_get_lcd_cal_preset(), g4astra_cfg_get_lcd_cal_temp());
    (void)g4cal_apply_now(g5_msec_now());
    if (!using_pf2_stage) {
        (void)g4isp_load_custom_look_recipes_from_sd(sync_root);
        if (g4liro_load_sd_overrides(sync_root) > 0) {
            (void)g4liro_resync_if_active("sd_override");
        }
    }
    int n_grp = 0;
    int hold_sd_mount_for_packs = 0;
    if (!g4astra_is_safe_mode()) {
        if (g4media_is_drive_mounted_in_g4((uint8_t)'A')) {
            n_grp = g4liro_scan_pf2_packs();
            if (n_grp >= 1) {
                __atomic_store_n(&g_real_pf2_lut_scanned, 1, __ATOMIC_RELEASE);
            }
        }
        if (n_grp <= 1 && !using_pf2_stage) {
            n_grp = g4liro_scan_sd_packs(sync_root);
        }
        if (n_grp > 1 && g_astra_menu_app_base != 0u) {
            (void)g4menu_cokee_sync_donor_maps(g_astra_menu_app_base, 1);
            g4menu_cokee_notify_dirty(0x0455u);
            g4menu_cokee_notify_dirty(0x058bu);
        }
        /* 滤镜包组保存的是 /tmp/astra_sd/... 路径：扫描完成后保持这次临时只读挂载，
         * 直到本次开机结束；否则 release 立即卸载，菜单路径失效只剩内置滤镜。 */
        if (!using_pf2_stage && sd_tok > 0 && n_grp > 1) {
            hold_sd_mount_for_packs = 1;
        }
    }
    /* 严禁自动布防或自动触发 OFF_BY_BIS (0x99 -> "warm") 写 /dev/nflasha5 快照：
     * 日常热启动统一使用 STR ("mem", im_mode=4)，保持 NAND bootmode=NORM 每次断电冷启动 100% 干净一致 */
    (void)unlink(MAKE_WBI_PATH);
    if (hold_sd_mount_for_packs) {
        logf_("REAL_SD_SYNC: retaining temp RO SD mount for scanned /tmp/astra_sd pack paths (n_grp=%d)", n_grp);
    } else {
        g4astra_sd_mount_ro_release(sd_tok, stage ? stage : "REAL_SD_SYNC");
    }
    __atomic_store_n(&g4astra_sd_synced, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_real_sd_sync_mu);
    logf_("REAL_SD_SYNC: synced from %s (pf2=%d stage=%s)",
          sync_root, using_pf2_stage, stage ? stage : "?");
}

static void *g5_real_sd_sync_worker_thread(void *arg)
{
    const char *stage = (const char *)arg;
    g5_real_try_sync_sd_once(stage ? stage : "ASYNC");
    __atomic_store_n(&g_real_sd_sync_async_inflight, 0u, __ATOMIC_RELEASE);
    return NULL;
}

static void g5_real_request_sd_sync_async(const char *stage)
{
    if (__atomic_load_n(&g4astra_sd_synced, __ATOMIC_ACQUIRE) != 0) {
        return;
    }
    if (__atomic_exchange_n(&g_real_sd_sync_async_inflight, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u * 1024u);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    if (pthread_create(&tid, &attr, g5_real_sd_sync_worker_thread, (void *)stage) != 0) {
        __atomic_store_n(&g_real_sd_sync_async_inflight, 0u, __ATOMIC_RELEASE);
    }
    pthread_attr_destroy(&attr);
}

static __attribute__((unused)) int g5_real_try_trigger_bis_solidify(unsigned elapsed_s, int is_final_hb)
{
    if (access(MAKE_WBI_PATH, F_OK) != 0) {
        return 0;
    }
    uint64_t now_ms = g5_msec_now();
    char bm[32];
    g5_read_upm_bootmode(bm, sizeof(bm));

    int sw_on = 1;
    int32_t off_st = -1, on_st = -1;
    if (g5_real_query_diag_ev_level(0x01d2u, &off_st) == 0 &&
        g5_real_query_diag_ev_level(0x01d1u, &on_st) == 0) {
        sw_on = (off_st == 0 && on_st == 1) ? 1 : 0;
    }

    uint32_t mpr_op = 0u;
    long mpr_tid = 0L;
    uint64_t mpr_since = 0ULL;
    g4media_mpr_inflight_snapshot(&mpr_op, &mpr_tid, &mpr_since);

    g4pwr_bis_solidify_gate_t gate;
    memset(&gate, 0, sizeof(gate));
    gate.make_wbi_exists = 1;
    gate.safe_mode       = g4astra_is_safe_mode();
    gate.astra_running   = g_astra_running;
    gate.suspend_epoch   = __atomic_load_n(&g_wbi_suspend_epoch, __ATOMIC_ACQUIRE);
    gate.bootmode        = bm;
    gate.poweroff_active = (g4pwr_is_poweroff_active_at(now_ms) ||
                            __atomic_load_n(&g_in_poweroff_seq, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
    gate.power_switch_on = sw_on;
    gate.in_main_cnt     = real_count_threads_with_prefix("I-InputMain");
    gate.ui_ok           = __atomic_load_n(&g_ui_ready_pcm_ok, __ATOMIC_ACQUIRE);
    gate.frames          = __atomic_load_n(&g_real_drawfb_done_cnt, __ATOMIC_ACQUIRE);
    gate.mpr_inflight_op = mpr_op;
    gate.panel_closed    = g4usb_panel_hall_is_closed();

    int grc = g4pwr_eval_bis_solidify_gate(&gate);
    if (grc != 0) {
        logf_("POWEROFF_WBI_DEFER [+%us]: %s 暂缓触发 OFF_BY_BIS (gate=%d sw=%d/%d in_main=%d ui_ok=%u frames=%u mpr=%u bm=%s)",
              elapsed_s, MAKE_WBI_PATH, grc, (int)on_st, (int)off_st,
              gate.in_main_cnt, gate.ui_ok, gate.frames, gate.mpr_inflight_op, bm);
        if (is_final_hb) {
            (void)unlink(MAKE_WBI_PATH);
            logf_("POWEROFF_WBI_ABORT [+%us]: 最终心跳仍未满足健康门控 (gate=%d)，清理 %s 防残留",
                  elapsed_s, grc, MAKE_WBI_PATH);
        }
        logf_flush_sync();
        return 0;
    }

    int abi_rc = g4pwr_verify_appfw_bis_shutdown_abi(g_appfw_base);
    if (abi_rc != 0) {
        (void)unlink(MAKE_WBI_PATH);
        logf_("POWEROFF_WBI_ABORT [+%us]: appFw OFF_BY_BIS ABI 校验不匹配 (rc=%d)，清理 %s 放弃固化",
              elapsed_s, abi_rc, MAKE_WBI_PATH);
        logf_flush_sync();
        return 0;
    }

    /* 先原子删除一次性触发标志防止任何循环触发，再校验并清零 fail_v2、落盘 KV */
    (void)unlink(MAKE_WBI_PATH);
    if (!g4sched_clear_fail_v2_if_healthy(100u)) {
        logf_("POWEROFF_WBI_ABORT [+%us]: %s 清零失败，放弃 OFF_BY_BIS 避免冻结脏计数",
              elapsed_s, FAILCNT_PATH);
        logf_flush_sync();
        return 0;
    }
    int fl = g4backup_flush_if_dirty();
    sync();
    __atomic_store_n(&g_pending_bis_solidify, 1, __ATOMIC_RELEASE);
    int ev_rc = g5_send_internal_event(ASTRA_WAKE_EVT_ID);
    logf_("POWEROFF_WBI_ARMED [+%us]: 已消费 %s (frames=%u ui_ok=%u kv_flush=%d ev_rc=%d)，投递五代原生 OFF_BY_BIS 多阶段 WBI1 固化并退出心跳线程",
          elapsed_s, MAKE_WBI_PATH, gate.frames, gate.ui_ok, fl, ev_rc);
    logf_flush_sync();
    return 1;
}

/* 脱离 drawFramebuffer 帧驱动的 1Hz 后台自愈：
 * 1) 解决 WBI 唤醒后 ~300ms appFw 切屏将 InfraTp ev_sw 置 0 / mode 置 1，而静态画面 0 FPS 不进 drawFramebuffer 导致的永久触控死锁；
 * 2) 唤醒稳定 2s 后复核 LIRO 触控通道并在需要时重发 cmd=3(1) 及补扫刚挂载完成的 SD 卡 LUT；
 * 3) 在 0 FPS 阻塞/静态页下兜底轮询物理电源拨片 OFF (0x01d2) 与悬空 S1 释放。 */
static void g5_real_bg_tp_and_power_tick(uint32_t *io_last_wake_epoch, uint32_t *io_wake_settle_ticks)
{
    uint64_t now_ms = g5_msec_now();
    if (g_appfw_base != 0u) {
        g5_check_poweroff_01000082_watchdog(g_appfw_base, (uint32_t)now_ms);
    }
    if (!g_real_handoff_stage || strcmp(g_real_handoff_stage, "g5_main_loop") != 0) {
        return;
    }
    g5_real_poll_bulb_timer_tick(now_ms);
    uint32_t cur_epoch = __atomic_load_n(&g_wbi_suspend_epoch, __ATOMIC_ACQUIRE);
    if (io_last_wake_epoch && io_wake_settle_ticks) {
        if (cur_epoch != *io_last_wake_epoch) {
            *io_last_wake_epoch = cur_epoch;
            *io_wake_settle_ticks = 2u;
        } else if (*io_wake_settle_ticks > 0u) {
            *io_wake_settle_ticks -= 1u;
            if (*io_wake_settle_ticks == 0u) {
                g5_real_try_sync_sd_once("BG_WAKE");
                g5_real_try_scan_pf2_luts_once("BG_WAKE");
                if (!g4astra_is_safe_mode() &&
                    !g4pwr_is_poweroff_active_at(now_ms) &&
                    !g4usb_panel_hall_is_closed() &&
                    g_real_g5_tp_obj != NULL &&
                    g_g5tp_ob5_send_msg != NULL &&
                    __atomic_load_n(&g_g5tp_vt4_cnt, __ATOMIC_ACQUIRE) <=
                        __atomic_load_n(&g_g5tp_wake_epoch_vt4, __ATOMIC_ACQUIRE) &&
                    __atomic_load_n(&g_g5tp_hb_retried, __ATOMIC_ACQUIRE) == 0) {
                    __atomic_store_n(&g_g5tp_hb_retried, 1, __ATOMIC_RELEASE);
                    g5_real_ensure_touch_panel_awake("WBI_BG_2S", 1);
                }
            }
        }
    }

    if (!g4astra_is_safe_mode() &&
        !g4pwr_is_poweroff_active_at(now_ms) &&
        !g4usb_panel_hall_is_closed() &&
        g_real_g5_tp_obj != NULL) {
        uint8_t sus_b = *(const volatile uint8_t *)((uintptr_t)g_real_g5_tp_obj + 0x20u);
        uint8_t sw_b  = *(const volatile uint8_t *)((uintptr_t)g_real_g5_tp_obj + 0x32u);
        int want_rearm = (__atomic_exchange_n(&g_g5tp_need_sw_rearm, 0u, __ATOMIC_ACQ_REL) != 0u);
        if (sus_b == 0u && sw_b == 0u) {
            want_rearm = 1;
        }
        if (sus_b == 0u && g_real_g5_tp_mode_fn != NULL) {
            int eff_fs = (g4astra_cfg_get_touch_fullscreen() != 0 || g4input_tp_cal_is_armed() != 0) ? 1 : 0;
            uint32_t exp_mode = g4input_target_tp_mode(eff_fs, g_g4_tp_saved_valid, g_g4_tp_saved_mode);
            uint32_t cur_mode = *(const volatile uint32_t *)((uintptr_t)g_real_g5_tp_obj + 0x44u);
            if (cur_mode != exp_mode) {
                g5_real_sync_tp_mode_for_fullscreen(g4astra_cfg_get_touch_fullscreen(), "bg_mode_heal");
            }
        }
        if (want_rearm && g_real_g5_tp_sw_fn != NULL) {
            uint64_t prev_heal = __atomic_load_n(&g_g5tp_last_sw_heal_ms, __ATOMIC_ACQUIRE);
            if (prev_heal == 0ULL || now_ms < prev_heal || (now_ms - prev_heal) >= 500ULL) {
                __atomic_store_n(&g_g5tp_last_sw_heal_ms, now_ms, __ATOMIC_RELEASE);
                g5_real_rearm_tp_event_sw("bg_self_heal", 1);
            }
        }
    }

    if (g4pwr_is_s1_marked_down()) {
        g5_real_try_reconcile_s1_release(now_ms, 800ULL, "bg_1hz");
    }
    if (!g4pwr_is_poweroff_active_at(now_ms)) {
        static volatile uint32_t s_bg_off_hits = 0u;
        int32_t off_st = -1, on_st = -1;
        if (g5_real_query_diag_ev_level(0x01d2u, &off_st) == 0 &&
            g5_real_query_diag_ev_level(0x01d1u, &on_st) == 0 &&
            off_st == 1 && on_st == 0) {
            if (__sync_add_and_fetch(&s_bg_off_hits, 1u) >= 2u) {
                __atomic_store_n(&s_bg_off_hits, 0u, __ATOMIC_RELEASE);
                g5_trigger_poweroff_bridge(1u, "bg_poll_01d2");
            }
        } else {
            __atomic_store_n(&s_bg_off_hits, 0u, __ATOMIC_RELEASE);
        }
    }
    if (__atomic_load_n(&g_real_pf2_lut_scanned, __ATOMIC_ACQUIRE) == 0 &&
        g4media_is_drive_mounted_in_g4((uint8_t)'A')) {
        g5_real_try_scan_pf2_luts_once("BG_1HZ");
    }
}

/* 真机监控线程：低开销稀疏心跳日志（10s/20s/40s）+ 1Hz 帧无关触控/关机后台自愈（绝不扫描 /proc 发 SIGUSR2） */
static void *real_heartbeat_thread(void *unused)
{
    (void)unused;
    static const struct {
        unsigned wait_s;
        unsigned elapsed_s;
    } points[3] = {
        { 10u, 10u },
        { 10u, 20u },
        { 20u, 40u },
    };
    int dumped_stuck = 0;
    uint32_t bg_wake_epoch = __atomic_load_n(&g_wbi_suspend_epoch, __ATOMIC_ACQUIRE);
    uint32_t bg_wake_ticks = 0u;
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned s = 0u; s < points[i].wait_s && g_astra_running; ++s) {
            sleep(1);
            if (!g_astra_running) break;
            g5_real_bg_tp_and_power_tick(&bg_wake_epoch, &bg_wake_ticks);
        }
        if (!g_astra_running) break;
        if (g_astra_menu_app_base != 0u && !g4astra_is_safe_mode()) {
            g5_trace_iso_options(g_astra_menu_app_base);
            g4menu_sync_emount_shutter_visibility(g_astra_menu_app_base, g4astra_cfg_get_unlock_emount());
        }
        g4usb_try_install_ptp_model_spoof_hooks();
        g4usb_try_install_ble_adv_spoof_hook();
        g5_real_try_sync_sd_once("REAL_HB");
        g5_real_try_scan_pf2_luts_once("REAL_HB");
        if (__atomic_load_n(&g_remote_regist_hooked_cnt, __ATOMIC_ACQUIRE) == 0u) {
            (void)g5_try_hook_remote_regist_board_info(NULL, "REAL_HB");
        }
        void *ws = (g_pGetWS != NULL) ? g_pGetWS() : NULL;
        logf_("REAL_HB [+%us]: stage=%s running=%d ws=%p in_ok=%d drawfb=%u/%u grm_chk=%u pres=%u rpc=%u fast_t=%u wait=%u/%u mmap_err=%u",
              points[i].elapsed_s, g_real_handoff_stage, g_astra_running, ws, g_real_in_init_done,
              g_draw_fb_cnt, g_real_drawfb_done_cnt, g_grm_chk_cnt,
              g_real_present_cnt, g_sync_rpc_cnt, __atomic_load_n(&g_sync_time_fast_cnt, __ATOMIC_RELAXED),
              g_model_wait_hit, g_model_wait_timeout, g_ob5_mmap_fail_cnt);
        {
            void *tp = g_real_g5_tp_obj;
            if (tp) {
                logf_("REAL_TP_HB [+%us]: vt4=%u press=%u rel=%u sus=%u dir=(%u,%u) ev_sw=%u raw=%u mode=%u",
                      points[i].elapsed_s, g_g5tp_vt4_cnt, g_g5_mouse_press_cnt, g_g5_mouse_rel_cnt,
                      (unsigned)*(const volatile uint8_t  *)((uintptr_t)tp + 0x20u),
                      (unsigned)*(const volatile uint8_t  *)((uintptr_t)tp + 0x30u),
                      (unsigned)*(const volatile uint8_t  *)((uintptr_t)tp + 0x31u),
                      (unsigned)*(const volatile uint8_t  *)((uintptr_t)tp + 0x32u),
                      (unsigned)*(const volatile uint8_t  *)((uintptr_t)tp + 0x35u),
                      *(const volatile uint32_t *)((uintptr_t)tp + 0x44u));
                /* 若启动 10s 后或 WBI 唤醒周期内 LIRO 仍未上报任何新触摸包，补发一次 cmd=3(1) 防止后续流程重置 TouchPanel 状态 */
                if (points[i].elapsed_s == 10u &&
                    __atomic_load_n(&g_g5tp_vt4_cnt, __ATOMIC_ACQUIRE) <= __atomic_load_n(&g_g5tp_wake_epoch_vt4, __ATOMIC_ACQUIRE) &&
                    g_g5tp_ob5_send_msg != NULL &&
                    __atomic_load_n(&g_g5tp_hb_retried, __ATOMIC_ACQUIRE) == 0) {
                    __atomic_store_n(&g_g5tp_hb_retried, 1, __ATOMIC_RELEASE);
                    g5_real_ensure_touch_panel_awake("HB_10S", 1);
                }
            }
        }
        if (points[i].elapsed_s == 20u && g_real_drawfb_done_cnt == 0u && !dumped_stuck) {
            dumped_stuck = 1;
            logf_("REAL_HB: 20s 仍未观察到 libOb5:drawFramebuffer 完成，转储线程状态快照...");
            dump_all_threads_status();
        }
    }
    /* #10 & WBI 触控防死锁：40s 启动心跳后继续保留 1Hz 低开销看门狗与 InfraTp/电源拨片自愈 */
    while (g_astra_running) {
        sleep(1);
        if (!g_astra_running) break;
        g5_real_bg_tp_and_power_tick(&bg_wake_epoch, &bg_wake_ticks);
    }
    return NULL;
}

#endif /* ZVE10_REAL_DEVICE && !ZVE10_USB_SANDBOX */
#endif /* G4HOST_TARGET_REAL_PHASE_HEARTBEAT */
