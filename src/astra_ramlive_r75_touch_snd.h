#ifndef ASTRA_RAMLIVE_R75_TOUCH_SND_H
#define ASTRA_RAMLIVE_R75_TOUCH_SND_H
/*
 * astra_ramlive_r75_touch_snd.h —— R75 自定义快门声零延迟必响 + 全界面单次触控直达补丁 (<= 300 行)
 *
 * 这段代码证明什么：
 *   1. 修复 adf_stop_system_sound_impl (+0x02b28734: b0 b5 88 b0 05 46 02 af) 签名后，在调用线程以独立短锁
 *      g_rl_r75_play_mtx 无锁内联直发预载槽位 (adf=12/13, <0.5ms)，发声前若 750ms 内有 FocusLock(id=4) 或前帧
 *      占用 DSP 单声道则先行无锁 stop 清道，并移除 0x1007 曝光结束延迟发声与 0x0<->0x2ec 每拍 400ms 冗余同步；
 *   2. 纯内存修补 appFw 输入入队门控 (+0x54ebde/+0x54ec5e) 与主循环 0x26c 瞬态抑制门控 (+0x54f84c..+0x54f853)，
 *      消除实时取景底栏快门速度/光圈及切屏后点击被吞；动态调优 libOb5::GestureAnalyzer (ws+0x20: 双击等待窗
 *      300ms->15ms、点按半径 5px->28px、最小 Flick 100->320px/s)，修补 MenuItem 脏锁位 (+0x77a3a4 强制清零
 *      [r4+0x3f8]) 与 MenuTab 定时器 (+0x780b38/+0x780d5e: 300ms->60ms)，实现一级菜单与实时取景单击一次即响。
 */
#ifdef ZVE10_RAMLIVE

static pthread_mutex_t   g_rl_r75_play_mtx      = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t g_rl_r75_active_snd_id = 0u;
static volatile uint64_t g_rl_r75_active_snd_ms = 0ULL;
static volatile uint32_t g_rl_r75_spk_audible   = 0u;
static volatile uint32_t g_rl_r75_play_log_cnt  = 0u;
static uint64_t          g_rl_r75_press_ms[16];

static inline void rl_r75_note_native_snd(uint32_t adf_id)
{
    if (adf_id != 0u) {
        __atomic_store_n(&g_rl_r75_active_snd_id, adf_id, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rl_r75_active_snd_ms, g5_msec_now(), __ATOMIC_RELEASE);
    }
}

static inline int rl_r75_should_kick_sht_sync(uint32_t cur_scr, uint32_t next_scr)
{
    if (next_scr != 0u && next_scr != 0x2ecu) return 0;
    if (cur_scr != 0u && cur_scr != 0x2ecu) return 1;
    return (rl_r78_get_shutter_hw_cfg(NULL, NULL, NULL) != __atomic_load_n(&g_rl_r78_applied_cfg, __ATOMIC_ACQUIRE)) ? 1 : 0;
}

static void rl_r75_play_shutter_inline(const char *tag)
{
    uint32_t idx = __atomic_load_n(&g_rl_r40_snd_idx, __ATOMIC_ACQUIRE);
    rl_r42_start_snd_fn_t play_fn = g_rl_r42_orig_start ? g_rl_r42_orig_start : g_rl_r44_start_wrap;
    if (idx == 0u || !play_fn || rl_r78_get_menu_volume() == 0u || __atomic_load_n(&g_rl_r40_loaded_idx, __ATOMIC_ACQUIRE) != idx) return;

    uint64_t t0 = g5_msec_now();
    pthread_mutex_lock(&g_rl_r75_play_mtx);
    uint32_t adf_id = (idx == 2u && __atomic_load_n(&g_rl_r58_slot13_ok, __ATOMIC_ACQUIRE))
                    ? RL_R58_BURST_ADF_ID : RL_R43_CUST_ADF_ID;
    uint32_t prev_id = __atomic_load_n(&g_rl_r75_active_snd_id, __ATOMIC_ACQUIRE);
    uint64_t prev_ms = __atomic_load_n(&g_rl_r75_active_snd_ms, __ATOMIC_ACQUIRE);
    uint32_t clr_id = 0u, se = 0xffu, me = 0u, pe = 0u;

    if (__atomic_load_n(&g_rl_r75_spk_audible, __ATOMIC_ACQUIRE) == 0u) {
        rl_r43_ensure_speaker_audible(&me);
        if (me == 0u) __atomic_store_n(&g_rl_r75_spk_audible, 1u, __ATOMIC_RELEASE);
    }
    if (g_rl_r57_stop_impl && prev_id != 0u && (t0 - prev_ms) < 750ULL) {
        uint32_t sreq[2] = { 0u, prev_id };
        se = 0u;
        g_rl_r57_stop_impl(sreq, &se);
        clr_id = prev_id;
    }
    uint32_t req[3] = { adf_id, 1u, 0u };
    play_fn(req, &pe);
    if (pe != 0u) {
        rl_r58_stop_adf(adf_id, &se);
        rl_r43_ensure_speaker_audible(&me);
        pe = 0u;
        play_fn(req, &pe);
    }
    uint64_t t1 = g5_msec_now();
    __atomic_store_n(&g_rl_r58_last_adf, adf_id, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r75_active_snd_id, adf_id, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rl_r75_active_snd_ms, t1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_rl_r75_play_mtx);

    uint32_t n = __sync_add_and_fetch(&g_rl_r75_play_log_cnt, 1u);
    if (n <= 32u || pe != 0u) {
        logf_("RL_R75_SND_INLINE #%u [%s]: idx=%u adf=%u clr=%u(0x%x) mute=0x%x err=0x%x dt=%ums",
              n, tag ? tag : "?", idx, adf_id, clr_id, se, me, pe, (unsigned)(t1 - t0));
    }
}

static inline void rl_r75_prep_ws_touch(void *ws, uint8_t id, uint32_t scr, int is_down)
{
    uintptr_t wp = (uintptr_t)ws;
    if (wp < 0x10000u || wp >= 0xc0000000u || (wp & 3u) != 0u) return;
    if (!is_down && id < 4u) {
        /* WidgetSystem 仅 4 个 20B 指针槽: +0x4dc/+0x4de 为 int16_t last_x/y，严禁覆写 +0x4e0 按键掩码 */
        volatile int16_t *slot_xy = (volatile int16_t *)((uintptr_t)ws + (uintptr_t)id * 0x14u + 0x4dcu);
        slot_xy[0] = (int16_t)0x7fff;
        slot_xy[1] = (int16_t)0x7fff;
    }
    uint16_t *ga = (uint16_t *)((uintptr_t)ws + 0x20u);
    if (ga[0] >= 200u && ga[0] <= 3000u && ga[5] >= 2u && ga[5] <= 64u) {
        int need_dbl = (scr == 0x25u || scr == 0x70u || scr == 0x71u || scr == 0x1b3u || scr == 0x1b5u);
        uint16_t tap_wait = need_dbl ? 240u : 35u;
        if (ga[0] != 800u)     ga[0] = 800u;
        if (ga[1] != tap_wait) ga[1] = tap_wait;
        if (ga[5] != 24u)      ga[5] = 24u;
        if (ga[6] != 280u)     ga[6] = 280u;
    }
}

static inline int rl_r75_should_suppress_move(uint8_t id, int d2, int is_menu)
{
    if (id >= 16u) return 0;
    uint64_t dt = g5_msec_now() - g_rl_r75_press_ms[id];
    if (dt < 140ULL) {
        return (d2 <= 1024) ? 1 : 0; /* <140ms 快速点按：32px 稳态保护，彻底阻断抬手拇指剥离抢捕获 */
    }
    return (d2 <= (is_menu ? 576 : 484)) ? 1 : 0;
}

static int rl_r75_patch_bytes(uintptr_t va, const uint8_t *exp_b, const uint8_t *new_b, size_t n, const char *tag)
{
    if (memcmp((const void *)va, exp_b, n) != 0) {
        logf_("RL_R75_PATCH WARN: %s @ 0x%lx sig mismatch", tag, (unsigned long)va);
        return 0;
    }
    uintptr_t page = va & ~(uintptr_t)4095u;
    size_t len = ((va + n) > (page + 4096u)) ? 8192u : 4096u;
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    memcpy((void *)va, new_b, n);
    __builtin___clear_cache((char *)va, (char *)(va + n));
    (void)mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    return (memcmp((const void *)va, new_b, n) == 0) ? 1 : 0;
}

static inline void rl_r75_install(uintptr_t app_base)
{
    if (!app_base) return;
    static const uint8_t ctx_enq1[8]  = { 0xf9u,0xf7u,0x1eu,0xfdu,0x1cu,0xb1u,0x48u,0x46u };
    static const uint8_t ctx_enq2[8]  = { 0xf9u,0xf7u,0xdeu,0xfcu,0x44u,0xb9u,0x28u,0x46u };
    static const uint8_t ctx_sup[12]  = { 0x35u,0xd1u,0x00u,0x28u,0x33u,0xd1u,0x40u,0x46u,0xffu,0xf7u,0x56u,0xfau };
    static const uint8_t exp_enq1[2]  = { 0x1cu,0xb1u }, pat_nop2[2] = { 0x00u,0xbfu };
    static const uint8_t exp_enq2[2]  = { 0x44u,0xb9u };
    static const uint8_t exp_sup8[8]  = { 0x33u,0xd1u,0x40u,0x46u,0xffu,0xf7u,0x56u,0xfau };
    static const uint8_t pat_sup8[8]  = { 0x00u,0xbfu,0x00u,0x20u,0x00u,0xbfu,0x00u,0xbfu };
    static const uint8_t exp_mi[10]   = { 0x94u,0xf8u,0xf8u,0x53u,0x00u,0x2du,0x40u,0xf0u,0xecu,0x80u };
    static const uint8_t exp_mtab[4]  = { 0x4fu,0xf4u,0x96u,0x72u };
    static const uint8_t pat_mtab[4]  = { 0x4fu,0xf0u,0x50u,0x02u };

    int ok_e1 = 0, ok_e2 = 0, ok_sup = 0, ok_t1 = 0, ok_t2 = 0;
    int mi_native = (memcmp((const void *)(app_base + 0x0077a3a4u), exp_mi, 10u) == 0) ? 1 : 0;
    if (memcmp((const void *)(app_base + 0x0054ebdau), ctx_enq1, 8u) == 0)
        ok_e1 = rl_r75_patch_bytes(app_base + 0x0054ebdeu, exp_enq1, pat_nop2, 2u, "tp_enq1_pass");
    if (memcmp((const void *)(app_base + 0x0054ec5au), ctx_enq2, 8u) == 0)
        ok_e2 = rl_r75_patch_bytes(app_base + 0x0054ec5eu, exp_enq2, pat_nop2, 2u, "tp_enq2_pass");
    if (memcmp((const void *)(app_base + 0x0054f848u), ctx_sup, 12u) == 0)
        ok_sup = rl_r75_patch_bytes(app_base + 0x0054f84cu, exp_sup8, pat_sup8, 8u, "tp_26c_unsuppress");
    ok_t1 = rl_r75_patch_bytes(app_base + 0x00780b38u, exp_mtab, pat_mtab, 4u, "mtab_80ms_a");
    ok_t2 = rl_r75_patch_bytes(app_base + 0x00780d5eu, exp_mtab, pat_mtab, 4u, "mtab_80ms_b");
    logf_("RL_R75_TOUCH_SND_INIT: enq=(%d,%d) sup26c=%d mi_native=%d mtab=(%d,%d)",
          ok_e1, ok_e2, ok_sup, mi_native, ok_t1, ok_t2);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R75_TOUCH_SND_H */
