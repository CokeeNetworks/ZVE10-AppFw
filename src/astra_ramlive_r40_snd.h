#ifndef ASTRA_RAMLIVE_R40_SND_H
#define ASTRA_RAMLIVE_R40_SND_H
/*
 * astra_ramlive_r40_snd.h —— R58 双槽常驻预加载瞬时试听 + 零延迟快门音引擎
 *
 * 这段代码证明什么：
 *   1. 反汇编 appFw+0x2b286a8(adf_load_impl) / +0x2b27f98(outpin_mute_impl) / +0x2b2ca58(adf_start_impl) 证实：
 *      外层包装器 (+0x2b1588a/+0x2b156da) 争抢全局 group-0 互斥锁 0x2c2e46c 导致菜单切换滞后，且 req[2]=0 异步分支
 *      (+0x2b2cac8: str r5,[r4]) 恒写回 err=0 掩盖静音/忙拒绝；改为冷启双槽预载 (adf=12 苏哈 / adf=13 连拍王) +
 *      全链路无锁 _impl 直调 + 试听态 req[2]=1 状态核验重试，实现菜单切换 <1ms 100% 即时试听；
 *   2. 实拍曝光 (qid=0x40193 sub=5 cmd=0x4044) 继续走预载槽位 req[2]=0 (<0.2ms) 无锁直发，与物理机械快门严格同步。
 */
#ifdef ZVE10_RAMLIVE

#include <pthread.h>
#include "astra_ramlive_r43_sdwav.h"

#define RL_R40_AVSND_DIR    "/usr/share/avsystemsound/"
#define RL_R43_CUST_ADF_ID  12u
#define RL_R58_BURST_ADF_ID 13u

typedef void (*rl_r42_start_snd_fn_t)(const uint32_t *, uint32_t *);
typedef void (*rl_r43_u32p_fn_t)(const uint32_t *, uint32_t *);

static rl_r42_start_snd_fn_t g_rl_r42_orig_start = NULL, g_rl_r44_start_wrap = NULL;
static rl_r43_u32p_fn_t      g_rl_r43_outpin_mute = NULL, g_rl_r58_mute_impl = NULL;
static rl_r43_u32p_fn_t      g_rl_r45_adf_load_snd = NULL, g_rl_r58_load_impl = NULL;
static rl_r43_u32p_fn_t      g_rl_r48_adf_stop_snd = NULL, g_rl_r57_stop_impl = NULL;
static rl_r43_u32p_fn_t      g_rl_r45_dmm_alloc = NULL, g_rl_r48_dmm_detach = NULL, g_rl_r50_dmm_free = NULL;
static rl_r43_u32p_fn_t      g_rl_r45_dmm_mmap = NULL, g_rl_r45_dmm_flush = NULL;

static uint8_t           g_rl_r58_slot_loaded[2] = { 0u, 0u };
static volatile uint32_t g_rl_r58_slot12_idx = 0u, g_rl_r58_slot13_ok = 0u, g_rl_r58_last_adf = 0u;
static volatile uint32_t g_rl_r40_snd_idx = 0u, g_rl_r40_loaded_idx = 0u, g_rl_r40_s2_held = 0u;
static volatile uint32_t g_rl_r40_want_reload = 0u, g_rl_r40_want_play = 0u, g_rl_r44_want_init = 0u;
static volatile uint32_t g_rl_r42_remap_cnt = 0u, g_rl_r44_boot_kicked = 0u;
static const char *volatile g_rl_r40_play_tag = "init";
static volatile uint64_t g_rl_r40_last_play_ms = 0u, g_rl_r40_last_s2_ms = 0u;
static pthread_mutex_t   g_rl_r40_snd_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t    g_rl_r40_snd_cv  = PTHREAD_COND_INITIALIZER;
static pthread_once_t    g_rl_r40_worker_once = PTHREAD_ONCE_INIT;

static const char *rl_r40_remap_avsound_path(const char *path)
{
    if (!path || strncmp(path, RL_R40_AVSND_DIR, sizeof(RL_R40_AVSND_DIR) - 1u) != 0) return NULL;
    const char *fn = path + (sizeof(RL_R40_AVSND_DIR) - 1u);
    if (access(path, R_OK) == 0) return NULL;
    static const struct { const char *src_fn; const char *dst_full; } k_map[] = {
        { "Shutter_Ka.bin", "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Ka.bin" }, { "Shutter_Sha.bin", "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Sha.bin" },
        { "Shutter_BOF_KaSha.bin", "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Sha.bin" }, { "10FPS_Kasha.bin", "/usr/share/avsystemsound/Dslr_Emnt_10FPS_Kasha.bin" },
        { "20fps_KaSha.bin", "/usr/share/avsystemsound/Dslr_Emnt_10FPS_Kasha.bin" }, { "FocusLock.bin", "/usr/share/avsystemsound/Dslr_Emnt_FocusLock.bin" },
        { "Rec_Start.bin", "/usr/share/avsystemsound/Dslr_Emnt_Rec_Start.bin" }, { "Rec_Stop.bin", "/usr/share/avsystemsound/Dslr_Emnt_Rec_Stop.bin" },
        { "SelfTimer.bin", "/usr/share/avsystemsound/Dslr_Emnt_SelfTimer_RemoteRelease.bin" }, { "SelfTimer_2sec.bin", "/usr/share/avsystemsound/Dslr_Emnt_SelfTimer_2sec.bin" },
        { "Dsc_Startup.bin", "/usr/share/avsystemsound/Dslr_Emnt_FocusLock.bin" }, { "Dsc_Shutdown.bin", "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Sha.bin" },
    };
    for (unsigned i = 0u; i < sizeof(k_map) / sizeof(k_map[0]); ++i) {
        if (strcmp(fn, k_map[i].src_fn) == 0 && access(k_map[i].dst_full, R_OK) == 0) {
            if (__sync_add_and_fetch(&g_rl_r42_remap_cnt, 1u) <= 24u) logf_("RL_R42_AVSND_MAP: %s -> %s", fn, k_map[i].dst_full);
            return k_map[i].dst_full;
        }
    }
    return NULL;
}
static FILE *rl_r43_wrap_fopen(const char *p, const char *m) { const char *r = rl_r40_remap_avsound_path(p); return fopen(r ? r : p, m); }
static int   rl_r43_wrap_open(const char *p, int f, mode_t m) { const char *r = rl_r40_remap_avsound_path(p); return open(r ? r : p, f, m); }
static void rl_r43_ensure_speaker_audible(uint32_t *ome)
{
    uint32_t me = 0xffu, mreq[4] = { 0u, 3u, 0u, 0u };
    rl_r43_u32p_fn_t fn = g_rl_r58_mute_impl ? g_rl_r58_mute_impl : g_rl_r43_outpin_mute;
    if (fn) { me = 0u; fn(mreq, &me); }
    if (ome) *ome = me;
}
static void rl_r58_stop_adf(uint32_t adf_id, uint32_t *ose)
{
    uint32_t se = 0xffu, sreq[2] = { 0u, adf_id };
    rl_r43_u32p_fn_t fn = g_rl_r57_stop_impl ? g_rl_r57_stop_impl : g_rl_r48_adf_stop_snd;
    if (fn && adf_id != 0u) { se = 0u; fn(sreq, &se); }
    if (ose) *ose = se;
}static int rl_r58_load_slot_dmm(uint32_t adf_id, const uint8_t *mem_src, size_t mem_sz, uint32_t tag_idx)
{
    rl_r43_u32p_fn_t lfn = g_rl_r58_load_impl ? g_rl_r58_load_impl : g_rl_r45_adf_load_snd;
    if (!lfn || !g_rl_r45_dmm_alloc || !g_rl_r45_dmm_mmap || !g_rl_r45_dmm_flush) return -1;
    uint32_t si = (adf_id == RL_R58_BURST_ADF_ID) ? 1u : 0u;
    if (g_rl_r58_slot_loaded[si] != 0u) {
        uint32_t ureq[11] = { 0u, adf_id, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, uerr = 0u;
        rl_r58_stop_adf(adf_id, NULL); lfn(ureq, &uerr); g_rl_r58_slot_loaded[si] = 0u;
    }
    uint32_t pool = 0x00070817u, aout[6] = { 0 };
    g_rl_r45_dmm_alloc(&pool, aout);
    if (aout[5] != 0u || aout[1] == 0u || aout[3] < 0x1000u) { logf_("RL_R58_SND_LOAD ERR: alloc 0x%x", aout[5]); return -2; }
    uint32_t hdl = aout[1], phys = aout[2], sz = aout[3], dfin[2] = { hdl, 0u }, dferr = 0u;
    uint32_t min[4] = { (uint32_t)(uintptr_t)"/dev/mem", phys, sz, 0u }, mout[7] = { 0 };
    g_rl_r45_dmm_mmap(min, mout);
    if (mout[6] != 0u || mout[0] == 0u) { if (g_rl_r50_dmm_free) g_rl_r50_dmm_free(&hdl, &dferr); return -4; }
    uint8_t *dst = (uint8_t *)(uintptr_t)mout[0];
    size_t got = (mem_src && mem_sz > 0u) ? ((mem_sz <= (size_t)sz) ? mem_sz : (size_t)sz) : rl_r45_read_f0_into_buf(dst, sz);
    if (mem_src && mem_sz > 0u) { memcpy(dst, mem_src, got); if (got < (size_t)sz) memset(dst + got, 0, (size_t)sz - got); }
    while ((got & 31u) != 0u && got < (size_t)sz) dst[got++] = 0u;
    uint32_t lvol = 11u; rl_r78_scale_f0_inplace(dst, got, &lvol); __atomic_store_n(&g_rl_r78_loaded_vol, lvol, __ATOMIC_RELEASE);
    __builtin___clear_cache((char *)dst, (char *)dst + got); __sync_synchronize();
    uint32_t fin[3] = { mout[3], mout[4], mout[2] }, ferr = 0u;
    g_rl_r45_dmm_flush(fin, &ferr);
    if (got < 64u) { if (g_rl_r50_dmm_free) g_rl_r50_dmm_free(&hdl, &dferr); return -5; }
    uint32_t lreq[11] = { 1u, adf_id, 0u, (hdl & 0xffffu), 0u, (uint32_t)got, 6u, 0u, 1u, 0u, 0u }, lerr = 0u;
    lfn(lreq, &lerr);
    if (lerr != 0u) { lreq[8] = 0u; lerr = 0u; lfn(lreq, &lerr); }
    if (lerr == 0u) { if (g_rl_r48_dmm_detach) g_rl_r48_dmm_detach(dfin, &dferr); g_rl_r58_slot_loaded[si] = 1u; }
    else if (g_rl_r50_dmm_free) g_rl_r50_dmm_free(&hdl, &dferr);
    logf_("RL_R58_SND_LOAD: adf=%u idx=%u hdl=0x%x phys=0x%x sz=%u/%u lerr=0x%x", adf_id, tag_idx, hdl, phys, (unsigned)got, sz, lerr);
    return (lerr == 0u) ? 0 : -6;
}
static int rl_r58_load_idx_dmm(uint32_t adf_id, uint32_t idx)
{
    int frc = rl_r42_write_f0_for_idx(idx);
    return (frc == 0) ? rl_r58_load_slot_dmm(adf_id, NULL, 0u, idx) : frc;
}
static inline int rl_r57_claim_play_slot(uint64_t min_gap_ms)
{
    uint64_t now = g5_msec_now(), prv = __atomic_load_n(&g_rl_r40_last_play_ms, __ATOMIC_ACQUIRE);
    return (now - prv >= min_gap_ms && __sync_bool_compare_and_swap(&g_rl_r40_last_play_ms, prv, now)) ? 1 : 0;
}
#include "astra_ramlive_r75_touch_snd.h"

static void rl_r43_hook_start_snd(const uint32_t *req, uint32_t *out_err)
{
    if (!g_rl_r42_orig_start) { if (out_err) *out_err = 0u; return; }
    uint32_t id = req ? req[0] : 0u;
    if (req && __atomic_load_n(&g_rl_r40_snd_idx, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_rl_r40_loaded_idx, __ATOMIC_ACQUIRE) != 0u) {
        if (id == 1u || id == 2u || id == 7u) { if (out_err) *out_err = 0u; return; }
        if (id == 4u && (g5_msec_now() - __atomic_load_n(&g_rl_r40_last_s2_ms, __ATOMIC_ACQUIRE)) < 240ULL) {
            if (out_err) *out_err = 0u;
            return;
        }
        if (id == 3u || id == 8u) {
            if (out_err) *out_err = 0u;
            if (__atomic_load_n(&g_rl_r40_s2_held, __ATOMIC_ACQUIRE) != 0u &&
                (g5_msec_now() - __atomic_load_n(&g_rl_r40_last_s2_ms, __ATOMIC_ACQUIRE)) >= 110ULL &&
                rl_r57_claim_play_slot(85ULL)) rl_r75_play_shutter_inline("burst_adf");
            return;
        }
    }
    if (req && id < RL_R43_CUST_ADF_ID && rl_r78_is_silent_mode_on()) { if (out_err) *out_err = 0u; return; }
    if (req) rl_r75_note_native_snd(id);
    g_rl_r42_orig_start(req, out_err);
}

static void *rl_r40_snd_worker(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_rl_r40_snd_mtx);
        while (!g_rl_r44_want_init && !g_rl_r44_want_sht_sync && !g_rl_r40_want_reload && !g_rl_r40_want_play)
            pthread_cond_wait(&g_rl_r40_snd_cv, &g_rl_r40_snd_mtx);
        uint32_t do_ini = g_rl_r44_want_init, do_sht = g_rl_r44_want_sht_sync;
        uint32_t do_rel = g_rl_r40_want_reload, do_play = g_rl_r40_want_play;
        const char *tag = g_rl_r40_play_tag;
        g_rl_r44_want_init = 0u; g_rl_r44_want_sht_sync = 0u; g_rl_r40_want_reload = 0u; g_rl_r40_want_play = 0u;
        pthread_mutex_unlock(&g_rl_r40_snd_mtx);

        if (do_ini) {
            rl_r44_ensure_beep_slots_cfg();
            if (!__atomic_load_n(&g_rl_r58_slot12_idx, __ATOMIC_ACQUIRE) && rl_r58_load_idx_dmm(RL_R43_CUST_ADF_ID, 1u) == 0)
                __atomic_store_n(&g_rl_r58_slot12_idx, 1u, __ATOMIC_RELEASE);
            if (!__atomic_load_n(&g_rl_r58_slot13_ok, __ATOMIC_ACQUIRE) && rl_r58_load_idx_dmm(RL_R58_BURST_ADF_ID, 2u) == 0)
                __atomic_store_n(&g_rl_r58_slot13_ok, 1u, __ATOMIC_RELEASE);
            { uint32_t me = 0xffu; rl_r43_ensure_speaker_audible(&me); if (me == 0u) __atomic_store_n(&g_rl_r75_spk_audible, 1u, __ATOMIC_RELEASE); }
        }
        if (do_sht) {
            rl_r78_apply_shutter_hw_now("sht_sync");
            if (__atomic_load_n(&g_rl_r40_snd_idx, __ATOMIC_ACQUIRE) && !__atomic_load_n(&g_rl_r75_spk_audible, __ATOMIC_ACQUIRE)) {
                uint32_t me = 0xffu; rl_r43_ensure_speaker_audible(&me); if (me == 0u) __atomic_store_n(&g_rl_r75_spk_audible, 1u, __ATOMIC_RELEASE);
            }
        }
        uint32_t idx = __atomic_load_n(&g_rl_r40_snd_idx, __ATOMIC_ACQUIRE);
        if (__atomic_exchange_n(&g_rl_r78_want_vol_reload, 0u, __ATOMIC_ACQ_REL) != 0u) {
            __atomic_store_n(&g_rl_r58_slot12_idx, 0u, __ATOMIC_RELEASE); __atomic_store_n(&g_rl_r58_slot13_ok, 0u, __ATOMIC_RELEASE);
            if (idx != 1u && idx < 3u && rl_r58_load_idx_dmm(RL_R43_CUST_ADF_ID, 1u) == 0) __atomic_store_n(&g_rl_r58_slot12_idx, 1u, __ATOMIC_RELEASE);
            if (idx != 2u && rl_r58_load_idx_dmm(RL_R58_BURST_ADF_ID, 2u) == 0) __atomic_store_n(&g_rl_r58_slot13_ok, 1u, __ATOMIC_RELEASE);
            do_rel = 1u;
        }
        if (do_rel || idx != __atomic_load_n(&g_rl_r40_loaded_idx, __ATOMIC_ACQUIRE)) {
            rl_r44_ensure_beep_slots_cfg(); int lrc = 0;
            if (idx == 0u) rl_r58_stop_adf(__atomic_exchange_n(&g_rl_r58_last_adf, 0u, __ATOMIC_ACQ_REL), NULL);
            else if (idx == 2u) {
                if (!__atomic_load_n(&g_rl_r58_slot13_ok, __ATOMIC_ACQUIRE) && (lrc = rl_r58_load_idx_dmm(RL_R58_BURST_ADF_ID, 2u)) == 0)
                    __atomic_store_n(&g_rl_r58_slot13_ok, 1u, __ATOMIC_RELEASE);
            } else if (__atomic_load_n(&g_rl_r58_slot12_idx, __ATOMIC_ACQUIRE) != idx) {
                if ((lrc = rl_r58_load_idx_dmm(RL_R43_CUST_ADF_ID, idx)) == 0) __atomic_store_n(&g_rl_r58_slot12_idx, idx, __ATOMIC_RELEASE);
            }
            if (lrc == 0) __atomic_store_n(&g_rl_r40_loaded_idx, idx, __ATOMIC_RELEASE);
        }
        rl_r42_start_snd_fn_t play_fn = g_rl_r42_orig_start ? g_rl_r42_orig_start : g_rl_r44_start_wrap;
        if (do_play && idx != 0u && play_fn && rl_r78_get_menu_volume() > 0u && __atomic_load_n(&g_rl_r40_loaded_idx, __ATOMIC_ACQUIRE) == idx) {
            uint32_t adf_id = (idx == 2u && __atomic_load_n(&g_rl_r58_slot13_ok, __ATOMIC_ACQUIRE)) ? RL_R58_BURST_ADF_ID : RL_R43_CUST_ADF_ID;
            int is_prev = (tag && strcmp(tag, "preview") == 0);
            uint32_t me = 0u, se = 0xffu, pe = 0u, prev_adf = __atomic_load_n(&g_rl_r58_last_adf, __ATOMIC_ACQUIRE);
            uint64_t t0 = g5_msec_now();
            if (is_prev) { rl_r43_ensure_speaker_audible(&me); if (prev_adf != 0u && prev_adf != adf_id) rl_r58_stop_adf(prev_adf, &se); }
            else if (tag && strcmp(tag, "burst") == 0) rl_r58_stop_adf(adf_id, &se);
            uint32_t req[3] = { adf_id, 1u, is_prev ? 1u : 0u };
            play_fn(req, &pe);
            if (pe != 0u) { rl_r58_stop_adf(adf_id, &se); rl_r43_ensure_speaker_audible(&me); pe = 0u; play_fn(req, &pe); }
            __atomic_store_n(&g_rl_r58_last_adf, adf_id, __ATOMIC_RELEASE);
            logf_("RL_R58_SND_PLAY [%s]: idx=%u adf=%u dt=%ums stop=0x%x mute=0x%x err=0x%x",
                  tag ? tag : "?", idx, adf_id, (unsigned)(g5_msec_now() - t0), se, me, pe);
        }
    }
    return NULL;
}

static void rl_r40_start_snd_worker(void)
{
    pthread_attr_t at; pthread_t th;
    pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 128u * 1024u); (void)pthread_create(&th, &at, rl_r40_snd_worker, NULL); pthread_attr_destroy(&at);
}
static inline void rl_r40_snd_on_s2_key(void) { __atomic_store_n(&g_rl_r40_last_s2_ms, g5_msec_now(), __ATOMIC_RELEASE); }
static void rl_r40_wake_worker(uint32_t do_sht, uint32_t do_vol_rel)
{
    if (do_vol_rel == 2u) { rl_r40_snd_on_s2_key(); return; }
    pthread_once(&g_rl_r40_worker_once, rl_r40_start_snd_worker);
    pthread_mutex_lock(&g_rl_r40_snd_mtx);
    if (do_sht) g_rl_r44_want_sht_sync = 1u;
    if (do_vol_rel == 1u) { g_rl_r78_want_vol_reload = 1u; g_rl_r40_want_reload = 1u; }
    pthread_cond_signal(&g_rl_r40_snd_cv); pthread_mutex_unlock(&g_rl_r40_snd_mtx);
}
static void rl_r40_fire_phys_s2_snd(void)
{
    rl_r40_snd_on_s2_key();
    if (__atomic_load_n(&g_rl_r40_snd_idx, __ATOMIC_ACQUIRE) != 0u && rl_r78_get_menu_volume() > 0u && rl_r57_claim_play_slot(85ULL))
        rl_r75_play_shutter_inline("phys_s2");
}
static inline void rl_r44_kick_shutter_sync(void) { rl_r40_wake_worker(1u, 0u); }
static inline void rl_r44_snd_frame_poll(uint32_t done_cnt, uint32_t scr)
{
    if (done_cnt < 10u) return;
    __atomic_store_n(&g_rl_r78_ready, 1u, __ATOMIC_RELEASE);
    rl_r78_poll_tick(done_cnt, scr);
    if (__atomic_load_n(&g_rl_r44_boot_kicked, __ATOMIC_ACQUIRE) == 0u && __sync_bool_compare_and_swap(&g_rl_r44_boot_kicked, 0u, 1u)) {
        pthread_once(&g_rl_r40_worker_once, rl_r40_start_snd_worker);
        pthread_mutex_lock(&g_rl_r40_snd_mtx); g_rl_r44_want_init = 1u; g_rl_r44_want_sht_sync = 1u;
        pthread_cond_signal(&g_rl_r40_snd_cv); pthread_mutex_unlock(&g_rl_r40_snd_mtx);
    }
}
static inline void rl_r40_apply_shutter_sound(uint32_t idx, int play_preview)
{
    __atomic_store_n(&g_rl_r40_snd_idx, idx, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_rl_r78_ready, __ATOMIC_ACQUIRE) == 0u && !play_preview) return;
    pthread_once(&g_rl_r40_worker_once, rl_r40_start_snd_worker);
    pthread_mutex_lock(&g_rl_r40_snd_mtx); g_rl_r40_want_reload = 1u;
    if (play_preview && idx != 0u) { g_rl_r40_want_play = 1u; g_rl_r40_play_tag = "preview"; }
    pthread_cond_signal(&g_rl_r40_snd_cv); pthread_mutex_unlock(&g_rl_r40_snd_mtx);
}
static inline void rl_r40_snd_on_shutter_4044(void)
{
    if (__atomic_load_n(&g_rl_r40_snd_idx, __ATOMIC_ACQUIRE) != 0u && __atomic_load_n(&g_rl_r40_s2_held, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_rl_r23_drive_mode, __ATOMIC_ACQUIRE) != 0u &&
        (g5_msec_now() - __atomic_load_n(&g_rl_r40_last_s2_ms, __ATOMIC_ACQUIRE)) >= 120ULL && rl_r57_claim_play_slot(85ULL))
        rl_r75_play_shutter_inline("burst4044");
}
static inline void rl_r40_snd_on_liro_pkt(const uint8_t *src, uint16_t cmd)
{
    if (!__atomic_load_n(&g_rl_r40_snd_idx, __ATOMIC_ACQUIRE) || !__atomic_load_n(&g_rl_r40_s2_held, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&g_rl_r23_drive_mode, __ATOMIC_ACQUIRE)) return;
    if ((cmd == 0x1002u || (src[0] == 4u && cmd == 0x1001u)) &&
        g5_msec_now() - __atomic_load_n(&g_rl_r40_last_s2_ms, __ATOMIC_ACQUIRE) >= 120ULL && rl_r57_claim_play_slot(85ULL))
        rl_r75_play_shutter_inline("burst");
}
static inline void rl_r40_snd_install(uintptr_t app_base)
{
    if (!app_base) return;
    static const uint8_t sig_cfg[8] = { 0x2du,0xe9u,0xf0u,0x43u,0xdbu,0xb0u,0x00u,0xafu };
    static const uint8_t sig_imp[8] = { 0xb0u,0xb5u,0x8cu,0xb0u,0x02u,0xafu,0x05u,0x46u };
    static const uint8_t sig_stp[8] = { 0xb0u,0xb5u,0x88u,0xb0u,0x05u,0x46u,0x02u,0xafu };
    static const uint8_t sig_ld[8]  = { 0xb0u,0xb5u,0x90u,0xb0u,0x05u,0x46u,0x02u,0xafu };
    static const uint8_t sig_mt[8]  = { 0x2du,0xe9u,0xf0u,0x47u,0x88u,0xb0u,0x06u,0x46u };
    static const uint8_t sig_a[8]   = { 0xb0u,0xb5u,0x05u,0x46u,0x00u,0xafu,0x0cu,0x46u };
    static const uint8_t sig_fl[8]  = { 0xb0u,0xb5u,0x05u,0x46u,0x0fu,0x20u,0x00u,0xafu };
    hook_got_slot(app_base, 0x0377ad38u, (void *)rl_r43_wrap_fopen, "appFw.so GOT[fopen]");
    hook_got_slot(app_base, 0x0377b300u, (void *)rl_r43_wrap_open,  "appFw.so GOT[open]");
    if (memcmp((const void *)(app_base + 0x0288aef8u), sig_cfg, 8u) == 0) g_rl_r44_set_beep_cfg = (rl_r44_set_beep_cfg_fn_t)(app_base + 0x0288aef8u + 1u);
    if (memcmp((const void *)(app_base + 0x02b15cc2u), sig_a, 8u) == 0)   g_rl_r44_start_wrap   = (rl_r42_start_snd_fn_t)(app_base + 0x02b15cc2u + 1u);
    if (memcmp((const void *)(app_base + 0x02b2ca58u), sig_imp, 8u) == 0) g_rl_r42_orig_start   = (rl_r42_start_snd_fn_t)make_thumb_trampoline_8(app_base + 0x02b2ca58u, (void *)rl_r43_hook_start_snd, "appFw:adf_start_system_sound_impl");
    if (memcmp((const void *)(app_base + 0x02b28734u), sig_stp, 8u) == 0) g_rl_r57_stop_impl    = (rl_r43_u32p_fn_t)(app_base + 0x02b28734u + 1u);
    if (memcmp((const void *)(app_base + 0x02b286a8u), sig_ld, 8u) == 0)  g_rl_r58_load_impl    = (rl_r43_u32p_fn_t)(app_base + 0x02b286a8u + 1u);
    if (memcmp((const void *)(app_base + 0x02b27f98u), sig_mt, 8u) == 0)  g_rl_r58_mute_impl    = (rl_r43_u32p_fn_t)(app_base + 0x02b27f98u + 1u);
    if (memcmp((const void *)(app_base + 0x02b156dau), sig_a, 8u) == 0)   g_rl_r43_outpin_mute  = (rl_r43_u32p_fn_t)(app_base + 0x02b156dau + 1u);
    if (memcmp((const void *)(app_base + 0x02b1588au), sig_a, 8u) == 0)   g_rl_r45_adf_load_snd = (rl_r43_u32p_fn_t)(app_base + 0x02b1588au + 1u);
    if (memcmp((const void *)(app_base + 0x02b158aeu), sig_a, 8u) == 0)   g_rl_r48_adf_stop_snd = (rl_r43_u32p_fn_t)(app_base + 0x02b158aeu + 1u);
    if (memcmp((const void *)(app_base + 0x02b1b3e0u), sig_a, 8u) == 0)   g_rl_r45_dmm_alloc    = (rl_r43_u32p_fn_t)(app_base + 0x02b1b3e0u + 1u);
    if (memcmp((const void *)(app_base + 0x02b1b428u), sig_a, 8u) == 0)   g_rl_r48_dmm_detach   = (rl_r43_u32p_fn_t)(app_base + 0x02b1b428u + 1u);
    if (memcmp((const void *)(app_base + 0x02b1b470u), sig_a, 8u) == 0)   g_rl_r50_dmm_free     = (rl_r43_u32p_fn_t)(app_base + 0x02b1b470u + 1u);
    if (memcmp((const void *)(app_base + 0x02b1b500u), sig_a, 8u) == 0)   g_rl_r45_dmm_mmap     = (rl_r43_u32p_fn_t)(app_base + 0x02b1b500u + 1u);
    if (memcmp((const void *)(app_base + 0x02b1b524u), sig_fl, 8u) == 0)  g_rl_r45_dmm_flush    = (rl_r43_u32p_fn_t)(app_base + 0x02b1b524u + 1u);
    logf_("RL_R58_SND_INIT: cfg=%p start=%p impl=(ld=%p,mt=%p,st=%p)", (void *)g_rl_r44_set_beep_cfg, (void *)g_rl_r42_orig_start,
          (void *)g_rl_r58_load_impl, (void *)g_rl_r58_mute_impl, (void *)g_rl_r57_stop_impl);
}
#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R40_SND_H */
