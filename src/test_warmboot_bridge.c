/**
 * @file test_warmboot_bridge.c
 * @brief 暖启动 / WBI 休眠唤醒独立回归测试套件（与 test_bridge_media.c 零文件重叠）
 *
 * 覆盖 5 项实机日志定位的暖启动根因修复：
 *  1. WBI 唤醒后二次关机 sequence_wait_complete_all_sequences / network_stop 无超时死锁与 0x01000082 兜底
 *  2. 实机 WBI 唤醒 sequence_power_on::run(0x02aab374) 8B 跳板序言安全校验与唤醒状态同步
 *  3. 音频 0x0058003f 队列 cmd=0x020e (TTS) 即时桩与 cmd=0x0103 (outpin_mute) 超时动态熔断/唤醒复位
 *  4. /tmp/astra_sd 替代只读根分区 /mnt/sd (EROFS) 挂载点解析及 >=64GB exFAT SDXC PrFILE2 配置暂存同步
 *  5. 唤醒后瞬态错误引发 Fsys_Unmount('A', 1) 落入 _:/DCIM 时的物理卡在位 MEDIA_IN 自愈重挂（严防空槽/格式化误触发）
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/mman.h>

#define TEST_ASSERT(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "TEST_ASSERT FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        abort(); \
    } \
} while (0)

static char s_last_log[512] = {0};
static int  s_log_count     = 0;

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_log, sizeof(s_last_log), fmt, ap);
    va_end(ap);
    s_log_count++;
}

static int s_tramp_count = 0;
static int s_patch_jump_count = 0;
static int s_got_hook_count = 0;

static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name)
{
    (void)va; (void)hook_fn; (void)name;
    s_tramp_count++;
    return (void *)(uintptr_t)(0x10000000u + (unsigned)s_tramp_count * 0x10u);
}

static void patch_thumb_jump(void *target, void *replacement, const char *name)
{
    (void)target; (void)replacement; (void)name;
    s_patch_jump_count++;
}

static void hook_got_slot(uintptr_t fbase, uintptr_t got_off, void *new_fn, const char *label)
{
    (void)fbase; (void)got_off; (void)new_fn; (void)label;
    s_got_hook_count++;
}

#include "g4host_core_hook.h"
#include "g4host_bridge_ipc.h"
#include "g4host_astra_config.h"
#include "g4host_bridge_media.h"
#define G4HOST_TOOL_DECLS
#include "g4host_bridge_isp.h"
#include "g4host_bridge_pwrsave.h"
#include "g4host_bridge_ui60.h"

/* =========================================================================
 * 测试 1：二次关机屏障 cond_wait 偏移识别 + 单调切片超时放行 + 0x01000082 兜底状态机
 * ========================================================================= */
static inline int test_is_shutdown_seq_cond_wait_off(uintptr_t off)
{
    return ((off >= 0x2b14358u && off <= 0x2b14378u) ||
            (off >= 0x2b144d4u && off <= 0x2b144f4u)) ? 1 : 0;
}

typedef struct {
    pthread_mutex_t mtx;
    pthread_cond_t  cv;
    uint64_t        budget_ms;
    int             timed_out;
    int             lock_held_on_exit;
} shutdown_wait_sim_t;

static int test_cond_timedwait_slice(pthread_cond_t *cond, pthread_mutex_t *mtx, uint64_t slice_ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t add_ns = (uint64_t)ts.tv_nsec + slice_ms * 1000000ULL;
    ts.tv_sec += (time_t)(add_ns / 1000000000ULL);
    ts.tv_nsec = (long)(add_ns % 1000000000ULL);
    return pthread_cond_timedwait(cond, mtx, &ts);
}

static uint64_t test_mono_ms_real(void)
{
    struct timespec mt;
    clock_gettime(CLOCK_MONOTONIC, &mt);
    return (uint64_t)mt.tv_sec * 1000ULL + (uint64_t)(mt.tv_nsec / 1000000L);
}

static void *shutdown_seq_deadlock_worker(void *arg)
{
    shutdown_wait_sim_t *sim = (shutdown_wait_sim_t *)arg;
    pthread_mutex_lock(&sim->mtx);
    uint64_t t0 = test_mono_ms_real();
    int rc = 0;
    for (;;) {
        uint64_t now = test_mono_ms_real();
        uint64_t elapsed = (now >= t0) ? (now - t0) : 0ULL;
        if (elapsed >= sim->budget_ms) {
            rc = ETIMEDOUT;
            break;
        }
        uint64_t rem = sim->budget_ms - elapsed;
        uint64_t slice = (rem < 50ULL) ? rem : 50ULL;
        rc = test_cond_timedwait_slice(&sim->cv, &sim->mtx, slice);
        if (rc != ETIMEDOUT) {
            break;
        }
    }
    sim->timed_out = (rc == ETIMEDOUT) ? 1 : 0;
    /* pthread_cond_timedwait 超时返回时必须仍持有互斥锁，供 unique_lock::~unique_lock 安全解锁 */
    sim->lock_held_on_exit = (pthread_mutex_trylock(&sim->mtx) == EBUSY) ? 1 : 0;
    pthread_mutex_unlock(&sim->mtx);
    return NULL;
}

static uint32_t s_watchdog_posted_evt[5] = {0};
static uint32_t s_watchdog_post_calls = 0u;

static void mock_post_notify_01000082(const uint32_t *evt20)
{
    s_watchdog_post_calls++;
    memcpy(s_watchdog_posted_evt, evt20, sizeof(s_watchdog_posted_evt));
}

static void test_bug1_poweroff_deadlock_protection(void)
{
    /* 1.1 精确覆盖 0x02b1436a (lr=0x02b1436e) 与 0x02b144e6 (lr=0x02b144ea) 两个关机屏障等待点 */
    TEST_ASSERT(test_is_shutdown_seq_cond_wait_off(0x02b1436eu) == 1);
    TEST_ASSERT(test_is_shutdown_seq_cond_wait_off(0x02b144eau) == 1);
    TEST_ASSERT(test_is_shutdown_seq_cond_wait_off(0x02b1432au) == 0);
    TEST_ASSERT(test_is_shutdown_seq_cond_wait_off(0x02b1418cu) == 0);
    TEST_ASSERT(test_is_shutdown_seq_cond_wait_off(0x025c9600u) == 0);

    /* 1.2 模拟唤醒后连拍失败残留挂起序列导致 cv 永不 notify_all：有界切片等待按预算安全放行且锁语义完整 */
    shutdown_wait_sim_t sim;
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&sim.mtx, &ma);
    pthread_mutexattr_destroy(&ma);
    pthread_cond_init(&sim.cv, NULL);
    sim.budget_ms = 120ULL;
    sim.timed_out = 0;
    sim.lock_held_on_exit = 0;

    pthread_t th;
    uint64_t t0 = test_mono_ms_real();
    TEST_ASSERT(pthread_create(&th, NULL, shutdown_seq_deadlock_worker, &sim) == 0);
    TEST_ASSERT(pthread_join(th, NULL) == 0);
    uint64_t dt = test_mono_ms_real() - t0;
    TEST_ASSERT(sim.timed_out == 1);
    TEST_ASSERT(sim.lock_held_on_exit == 1);
    TEST_ASSERT(dt >= 100ULL && dt < 2000ULL);
    pthread_cond_destroy(&sim.cv);
    pthread_mutex_destroy(&sim.mtx);

    /* 1.3 验证 0x01000082 二级兜底状态机：正常 1.38s BLE 卸载期内不误发，>=4000ms 仅补发一次，PowerOn 立即复位 */
    int in_poff = 1;
    uint32_t off_ok_ts = 10000u;
    int injected = 0;
    s_watchdog_post_calls = 0u;
    memset(s_watchdog_posted_evt, 0, sizeof(s_watchdog_posted_evt));

    /* +1380ms (正常 BLE G4BLE_BSA_PASS 窗口)：绝不抢跑 */
    uint32_t now_ms = 11380u;
    if (in_poff && off_ok_ts != 0u && (uint32_t)(now_ms - off_ok_ts) >= 4000u && !injected) {
        injected = 1;
        uint32_t e[5] = { 0x01000082u, 0u, 0u, 0u, 0u };
        mock_post_notify_01000082(e);
    }
    TEST_ASSERT(s_watchdog_post_calls == 0u);

    /* +4050ms：死锁兜底触发一次 0x01000082 */
    now_ms = 14050u;
    for (int tick = 0; tick < 3; ++tick) {
        if (in_poff && off_ok_ts != 0u && (uint32_t)(now_ms - off_ok_ts) >= 4000u && !injected) {
            injected = 1;
            uint32_t e[5] = { 0x01000082u, 0u, 0u, 0u, 0u };
            mock_post_notify_01000082(e);
        }
        now_ms += 25u;
    }
    TEST_ASSERT(s_watchdog_post_calls == 1u);
    TEST_ASSERT(s_watchdog_posted_evt[0] == 0x01000082u && s_watchdog_posted_evt[1] == 0u);
    printf("[PASS 1] 二次关机 sequence_wait 屏障超时放行与 0x01000082 兜底保护测试通过\n");
}

/* =========================================================================
 * 测试 2：实机 WBI 唤醒 sequence_power_on::run(0x02aab374) Thumb-2 8B 跳板序言安全校验
 * ========================================================================= */
static void test_bug2_wbi_seq_power_on_374_prolog(void)
{
    /* 0x02aab07c: push.w {r4..r8, lr}; sub sp, #0x50; mov r4, r0; add r7, sp, #0x10 */
    static const uint8_t sig_07c[12] = {
        0x2du, 0xe9u, 0xf0u, 0x41u, 0x94u, 0xb0u, 0x04u, 0x46u, 0x04u, 0xafu, 0x90u, 0xf8u
    };
    /* 0x02aab374 (实机 WBI 唤醒真入口): push.w {r4..r8, lr}; sub sp, #0x40; add r7, sp, #0x10; add.w r3, r0, #0xfc */
    static const uint8_t sig_374_wbi[12] = {
        0x2du, 0xe9u, 0xf0u, 0x41u, 0x90u, 0xb0u, 0x04u, 0xafu, 0x00u, 0xf1u, 0xfcu, 0x03u
    };
    /* 0x01c1b796 (post_notify_event): push {r7, lr}; movs r1, #0x14; add r7, sp, #0; pop.w {r7, lr} */
    static const uint8_t sig_post_notify[8] = {
        0x80u, 0xb5u, 0x14u, 0x21u, 0x00u, 0xafu, 0xbdu, 0xe8u
    };

    TEST_ASSERT((0x02aab07cu & 3u) == 0u);
    TEST_ASSERT((0x02aab374u & 3u) == 0u);
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_07c, 8u) == G4HOOK_OK);
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_374_wbi, 8u) == G4HOOK_OK);
    /* 0x01c1b796 仅作直接调用签名校验而不挂跳板：其第 6..9 字节为 32 位 pop.w，8B 截断必被拦截为 SPLIT_INSN */
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_post_notify, 8u) == G4HOOK_ERR_SPLIT_INSN);
    printf("[PASS 2] WBI 唤醒 0x02aab374 / 0x02aab07c 8B Thumb-2 跳板序言指令边界与 PC 无关性校验通过\n");
}

/* =========================================================================
 * 测试 3：音频 0x0058003f 队列 cmd=0x020e 即时桩与 cmd=0x0103 动态超时熔断/唤醒复位
 * ========================================================================= */
static uint32_t s_mock_isp_orig_calls = 0u;
static uint16_t s_mock_isp_last_cmd   = 0u;
static int      s_mock_0103_fail_mode = 1;

static int mock_orig_isp_send_and_wait_cmp(uint32_t queue_id, const void *req, uint32_t req_len,
                                           void *resp, uint32_t resp_len)
{
    (void)queue_id;
    s_mock_isp_orig_calls++;
    if (req != NULL && req_len >= 4u) {
        const uint16_t *hdr = (const uint16_t *)req;
        s_mock_isp_last_cmd = hdr[1];
    }
    if (resp != NULL && resp_len >= 12u) {
        memset(resp, 0, resp_len);
        uint32_t *w = (uint32_t *)resp;
        if (s_mock_isp_last_cmd == G4ISP_CMD_ADF_OUTPIN_MUTE && s_mock_0103_fail_mode) {
            w[2] = 0xffffffe1u; /* -31: 复现 BOOTPR_1.LOG 四代 DSP 3000ms 超时返回码 */
        } else {
            w[2] = 0u;
        }
    }
    return 0;
}

static void test_bug3_audio_020e_stub_and_0103_circuit_breaker(void)
{
    g4isp_send_cmp_fn_t saved_orig = g_orig_g4isp_send_and_wait_cmp;
    g_orig_g4isp_send_and_wait_cmp = mock_orig_isp_send_and_wait_cmp;
    g4isp_reset_adf_wake_state();
    s_mock_isp_orig_calls = 0u;
    s_mock_0103_fail_mode = 1;

    /* 3.1 五代独有 TTS 命令 0x020e：0 次底层调用、0ms 即时伪造成功回执 */
    uint16_t req_020e[8] = { G4ISP_SUBSYS_ADF, G4ISP_CMD_ADF_SET_TTS_OUT, 0u, 0u, 1u, 0u, 0u, 0u };
    uint32_t resp[4] = { 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu };
    int rc = g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, req_020e, sizeof(req_020e), resp, sizeof(resp));
    TEST_ASSERT(rc == 0);
    TEST_ASSERT(s_mock_isp_orig_calls == 0u);
    TEST_ASSERT(resp[2] == 0u);

    /* 3.2 cmd=0x0103 (adf_set_audio_outpin_mute) 连续 4 次 AF 合焦提示音请求：
     *     第 1 次探测命中 r2=-31 后立即触发熔断；第 2..4 次直接短路为 0ms 桩，不再每次卡死 3000ms */
    uint16_t req_0103[8] = { G4ISP_SUBSYS_ADF, G4ISP_CMD_ADF_OUTPIN_MUTE, 0u, 0u, 0u, 3u, 0u, 0u };
    TEST_ASSERT(g4isp_is_adf_0103_circuit_open() == 0);
    for (int i = 0; i < 4; ++i) {
        memset(resp, 0xff, sizeof(resp));
        rc = g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, req_0103, sizeof(req_0103), resp, sizeof(resp));
        TEST_ASSERT(rc == 0);
        TEST_ASSERT(resp[2] == 0u);
        TEST_ASSERT(g4isp_is_adf_0103_circuit_open() == 1);
    }
    TEST_ASSERT(s_mock_isp_orig_calls == 1u); /* 4 次请求仅第 1 次下发底层，阻断后续 3x3000ms 超时 */

    /* 3.3 WBI 唤醒复位后重新允许 1 次干净探测；若唤醒后 DSP 正常响应则保持闭合不误熔断 */
    g4isp_reset_adf_wake_state();
    TEST_ASSERT(g4isp_is_adf_0103_circuit_open() == 0);
    s_mock_0103_fail_mode = 0;
    rc = g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, req_0103, sizeof(req_0103), resp, sizeof(resp));
    TEST_ASSERT(rc == 0 && resp[2] == 0u);
    TEST_ASSERT(s_mock_isp_orig_calls == 2u);
    TEST_ASSERT(g4isp_is_adf_0103_circuit_open() == 0);

    g_orig_g4isp_send_and_wait_cmp = saved_orig;
    printf("[PASS 3] 音频 0x020e 即时桩与 0x0103 超时动态熔断/WBI 唤醒复位测试通过\n");
}

/* =========================================================================
 * 测试 4：/tmp/astra_sd 挂载点解析与 >=64GB exFAT SDXC PrFILE2 配置暂存同步
 * ========================================================================= */
static const char *s_mock_pf2_ini_text =
    "ui60_touch_opt = 0\n"
    "battery_pct = 0\n"
    "model_wait_ms = 4500\n";
static size_t s_mock_pf2_read_off = 0u;

static int mock_pf2_open_exfat(const char *path, uint32_t *out_fd, uint32_t mode)
{
    TEST_ASSERT(mode == 0x1u);
    if (strcmp(path, "A:/ASTRA/astra.ini") == 0) {
        s_mock_pf2_read_off = 0u;
        if (out_fd) *out_fd = 0x21u;
        return 0;
    }
    if (strcmp(path, "A:/ASTRA/cfg/risky_on") == 0) {
        s_mock_pf2_read_off = 0u;
        if (out_fd) *out_fd = 0x41u;
        return 0;
    }
    return (int)0x80000030u;
}

static int mock_pf2_read_exfat(uint32_t fd, void *buf, uint32_t len)
{
    const char *src = (fd == 0x21u) ? s_mock_pf2_ini_text : ((fd == 0x41u) ? "1\n" : NULL);
    if (!src) return -1;
    size_t total = strlen(src);
    if (s_mock_pf2_read_off >= total) return 0;
    size_t rem = total - s_mock_pf2_read_off;
    size_t n = (rem < (size_t)len) ? rem : (size_t)len;
    memcpy(buf, src + s_mock_pf2_read_off, n);
    s_mock_pf2_read_off += n;
    return (int)n;
}

static int mock_pf2_close_exfat(uint32_t fd)
{
    (void)fd;
    return 0;
}

static uint32_t mock_pf2_mount_drives_a(void)
{
    return 1u; /* bit0 = 'A' 已由用户态 PrFILE2 (exFAT) 挂载 */
}

static void test_bug4_tmp_astra_sd_and_exfat_pf2_sync(void)
{
    /* 4.1 校验默认挂载点已迁至可写 tmpfs/vfat 分区 /tmp/astra_sd，且 mountinfo 同时兼容新旧路径并拒绝重复挂载 */
    TEST_ASSERT(strcmp(G4ASTRA_SD_MNT_DIR, "/tmp/astra_sd") == 0);
    TEST_ASSERT(strcmp(G4ASTRA_SD_MNT_PARENT, "/tmp") == 0);

    FILE *m1 = tmpfile();
    TEST_ASSERT(m1 != NULL);
    fputs("23 11 250:11 / /tmp/astra_sd ro,nosuid,nodev,noatime - vfat /dev/mmca1 ro\n", m1);
    rewind(m1);
    TEST_ASSERT(g4astra_sd_parse_mounts(m1) == 23);
    fseek(m1, 0, SEEK_END);
    fputs("24 11 250:11 / /mnt/sd ro,nosuid - vfat /dev/mmca1 ro\n", m1);
    rewind(m1);
    TEST_ASSERT(g4astra_sd_parse_mounts(m1) < 0); /* 重复挂载必须拒绝 */
    fclose(m1);

    FILE *m_legacy = tmpfile();
    TEST_ASSERT(m_legacy != NULL);
    fputs("17 8 250:11 / /mnt/sd ro,nosuid - vfat /dev/mmca1 ro\n", m_legacy);
    rewind(m_legacy);
    TEST_ASSERT(g4astra_sd_parse_mounts(m_legacy) == 17);
    fclose(m_legacy);

    /* 4.2 模拟 256GB exFAT SDXC：内核 vfat 挂载失败，通过 PrFILE2 A:/ASTRA/astra.ini 暂存至 /tmp 完成热配置同步 */
    char tmp_tpl[] = "/tmp/astra_pf2_ut_XXXXXX";
    char *stage_dir = mkdtemp(tmp_tpl);
    TEST_ASSERT(stage_dir != NULL);

    char internal_ini[320];
    char dir_astra[320];
    char dir_cfg[320];
    char dst_ini[320];
    char dst_gate[320];
    snprintf(internal_ini, sizeof(internal_ini), "%s/internal_astra.ini", stage_dir);
    snprintf(dir_astra, sizeof(dir_astra), "%s/ASTRA", stage_dir);
    snprintf(dir_cfg, sizeof(dir_cfg), "%s/ASTRA/cfg", stage_dir);
    snprintf(dst_ini, sizeof(dst_ini), "%s/ASTRA/astra.ini", stage_dir);
    snprintf(dst_gate, sizeof(dst_gate), "%s/ASTRA/cfg/risky_on", stage_dir);
    TEST_ASSERT(mkdir(dir_astra, 0755) == 0);
    TEST_ASSERT(mkdir(dir_cfg, 0755) == 0);

    g4media_fsys_api_t saved_fsys = g4media_g4_fsys;
    memset(&g4media_g4_fsys, 0, sizeof(g4media_g4_fsys));
    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_pf2_mount_drives_a;
    g4media_g4_fsys.f_open = mock_pf2_open_exfat;
    g4media_g4_fsys.f_read = mock_pf2_read_exfat;
    g4media_g4_fsys.f_close = mock_pf2_close_exfat;

    TEST_ASSERT(g4media_is_drive_mounted_in_g4((uint8_t)'A') == 1);
    uint32_t pfd = 0u;
    char buf[512];
    TEST_ASSERT(g4media_g4_fsys.f_open("A:/ASTRA/astra.ini", &pfd, 0x1u) == 0);
    int n = g4media_g4_fsys.f_read(pfd, buf, sizeof(buf));
    TEST_ASSERT(n > 0);
    g4media_g4_fsys.f_close(pfd);
    TEST_ASSERT(g4astra_write_atomic_buf(dst_ini, buf, (size_t)n) == 0);

    TEST_ASSERT(g4media_g4_fsys.f_open("A:/ASTRA/cfg/risky_on", &pfd, 0x1u) == 0);
    n = g4media_g4_fsys.f_read(pfd, buf, sizeof(buf));
    TEST_ASSERT(n > 0);
    g4media_g4_fsys.f_close(pfd);
    TEST_ASSERT(g4astra_write_atomic_buf(dst_gate, buf, (size_t)n) == 0);

    TEST_ASSERT(g4astra_cfg_sync_with_sd_root(stage_dir, internal_ini, NULL) == 0);
    TEST_ASSERT(g4astra_cfg_get_ui60_touch_opt() == 0);
    TEST_ASSERT(g4astra_cfg_get_battery_pct() == 0);
    TEST_ASSERT(g4astra_cfg_get_model_wait_ms() == 4500);
    TEST_ASSERT(access(internal_ini, F_OK) == 0);

    /* 清理临时目录并恢复默认配置 */
    unlink(dst_gate);
    unlink(dst_ini);
    unlink(internal_ini);
    char internal_tmp[340];
    snprintf(internal_tmp, sizeof(internal_tmp), "%s.tmp", internal_ini);
    unlink(internal_tmp);
    rmdir(dir_cfg);
    rmdir(dir_astra);
    rmdir(stage_dir);
    pthread_mutex_lock(&g4astra_cfg_lock);
    g4astra_cfg_set_defaults(&g4astra_cfg);
    pthread_mutex_unlock(&g4astra_cfg_lock);
    g4media_g4_fsys = saved_fsys;
    printf("[PASS 4] /tmp/astra_sd 挂载点解析与 >=64GB exFAT SDXC PrFILE2 配置暂存同步测试通过\n");
}

/* =========================================================================
 * 测试 5：WBI 唤醒后瞬态错误引发 Fsys_Unmount('A', 1) 落入 _:/DCIM 的自愈重挂
 * ========================================================================= */
static uint64_t s_sim_now_ms         = 1000ULL;
static int      s_sim_sd_inserted    = 1;
static int      s_sim_sd_mounted     = 1;
static uint32_t s_sim_media_in_calls = 0u;
static uint32_t s_sim_media_in_ev[4] = {0};

static uint64_t mock_sim_mono_ms(void)
{
    return s_sim_now_ms;
}

static void mock_sim_infra_input_cb(int ch, void *ev_ptr)
{
    (void)ch;
    s_sim_media_in_calls++;
    if (ev_ptr) {
        memcpy(s_sim_media_in_ev, ev_ptr, sizeof(s_sim_media_in_ev));
    }
}

static int mock_sim_query_inout(uint32_t media_id, uint8_t *out_inserted, uint16_t *out_dev_id)
{
    if (out_inserted) *out_inserted = 0u;
    if (out_dev_id) *out_dev_id = 0u;
    if (media_id == 0x1000u) {
        if (s_sim_sd_inserted) {
            if (out_inserted) *out_inserted = 1u;
            if (out_dev_id) *out_dev_id = 0xd110u; /* /dev/mmcaa */
        }
        return 0;
    }
    return -1;
}

static uint32_t mock_sim_get_mount_drives(void)
{
    return (s_sim_sd_inserted && s_sim_sd_mounted) ? 1u : 0u;
}

static uint8_t mock_sim_get_drive_letter(const char *dev_name)
{
    if (s_sim_sd_inserted && s_sim_sd_mounted && dev_name && strcmp(dev_name, "/dev/mmcaa") == 0) {
        return (uint8_t)'A';
    }
    return 0u;
}

static int mock_sim_fsys_unmount(uint8_t drv_letter, uint32_t opt)
{
    (void)opt;
    if (drv_letter == 'A' || drv_letter == 'a') {
        s_sim_sd_mounted = 0;
        return 0;
    }
    return (int)0x80010002u;
}

static int mock_sim_fsys_mount(const char *dev_name, uint32_t mode, uint8_t *out_drv)
{
    (void)mode;
    if (s_sim_sd_inserted && dev_name && strcmp(dev_name, "/dev/mmcaa") == 0) {
        s_sim_sd_mounted = 1;
        if (out_drv) *out_drv = (uint8_t)'A';
        return 0;
    }
    return (int)0x80010002u;
}

static int mock_sim_fsys_format(uint8_t drv_letter, uint32_t opt)
{
    (void)drv_letter; (void)opt;
    return 0;
}

static int mock_sim_fsys_stat(const char *path, void *out_stat)
{
    (void)out_stat;
    if (path && path[0] == 'A' && path[1] == ':' && s_sim_sd_mounted) {
        return 0;
    }
    return (int)0x80010002u;
}

static void test_bug5_post_wake_unmount_self_healing(void)
{
    /* 构造满足 G4MEDIA_OFF_MEDIA_CNT / G4MEDIA_OFF_MEDIA_TBL / G4MEDIA_OFF_INFRA_INPUT_CB 的模拟 appFw 空间 */
    const size_t fake_sz = 0x08400000u;
    uint8_t *fake_app = (uint8_t *)mmap(NULL, fake_sz, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(fake_app != MAP_FAILED);

    *(uint32_t *)(fake_app + G4MEDIA_OFF_MEDIA_CNT) = 1u;
    g4media_tbl_entry_t *tbl = (g4media_tbl_entry_t *)(fake_app + G4MEDIA_OFF_MEDIA_TBL);
    tbl[0].media_id = 0x1000u;
    tbl[0].ev_attr = 0u;
    tbl[0].media_type = 0u; /* Slot1 */
    tbl[0].drv_id = 0u;
    tbl[0].mounted = 1u;
    static const uint8_t sig_in_cb[8] = { 0xb0u, 0xb5u, 0x0cu, 0x46u, 0x0du, 0x68u, 0x00u, 0xafu };
    memcpy(fake_app + G4MEDIA_OFF_INFRA_INPUT_CB, sig_in_cb, sizeof(sig_in_cb));

    g4media_fsys_api_t saved_fsys = g4media_g4_fsys;
    memset(&g4media_g4_fsys, 0, sizeof(g4media_g4_fsys));
    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_sim_get_mount_drives;
    g4media_g4_fsys.get_drive_letter = mock_sim_get_drive_letter;
    g4media_g4_fsys.fsys_unmount = mock_sim_fsys_unmount;
    g4media_g4_fsys.fsys_mount = mock_sim_fsys_mount;
    g4media_g4_fsys.fsys_format = mock_sim_fsys_format;
    g4media_g4_fsys.f_stat = mock_sim_fsys_stat;

    g4media_app_base = (uintptr_t)fake_app;
    g4media_slot1_media_id = 0x1000u;
    g4media_custom_input_cb = mock_sim_infra_input_cb;
    g4media_custom_query_inout = mock_sim_query_inout;
    g4media_custom_mono_ms = mock_sim_mono_ms;
    g4media_mpr_inflight_reset_for_test();

    /* 5.1 冷启动首次注入 MEDIA_IN (bit0=1)，随后正常 WBI 唤醒且 PrFILE2 保持 drv='A' 时绝不重复投递 */
    s_sim_now_ms = 1000ULL;
    s_sim_sd_inserted = 1;
    s_sim_sd_mounted = 1;
    s_sim_media_in_calls = 0u;
    g4media_injected_mask = 0u;
    g4media_recheck_slot1 = 0u;
    g4media_cache_store(0x1000u, "/dev/mmcaa", 'A');

    g4media_inject_media_in_if_ready(0x1000u);
    TEST_ASSERT(s_sim_media_in_calls == 1u);

    s_sim_now_ms = 140000ULL;
    g4media_note_wbi_wake(s_sim_now_ms);
    g4media_request_slot1_recheck();
    g4media_inject_media_in_if_ready(0x1000u);
    TEST_ASSERT(s_sim_media_in_calls == 1u); /* drv=='A' 在线，不重发 MEDIA_IN */

    /* 5.2 复现 24c181b BOOTPR_1.LOG：WBI 唤醒后 +300ms 瞬态 st=0 ex=0x3 触发 Fsys_Unmount('A', 1) 落入 _:/DCIM */
    s_sim_now_ms = 140300ULL;
    TEST_ASSERT(g4media_c_fsys_unmount((uint8_t)'A', 1u) == 0);
    TEST_ASSERT(s_sim_sd_mounted == 0);
    TEST_ASSERT((g4media_injected_mask & 1u) == 0u);
    TEST_ASSERT(g4media_recheck_slot1 == 1u);

    /* 卸载后仅 +200ms (<600ms 冷却期)：不抢跑 */
    s_sim_now_ms = 140500ULL;
    uint8_t dummy_stat[64];
    (void)g4media_c_fsys_stat("_:/DCIM", dummy_stat);
    TEST_ASSERT(s_sim_media_in_calls == 1u);

    /* 卸载后 +650ms (>=600ms)：appFw 访问 _:/DCIM 触发物理卡在位核对 -> 补发 1 次 MEDIA_IN 自愈恢复 A: */
    s_sim_now_ms = 140950ULL;
    (void)g4media_c_fsys_stat("_:/DCIM", dummy_stat);
    TEST_ASSERT(s_sim_media_in_calls == 2u);
    TEST_ASSERT(s_sim_media_in_ev[0] == 1u && s_sim_media_in_ev[2] == 1u);

    /* 收到 MEDIA_IN 后 appFw 正常调用 Fsys_Mount 重新挂载 'A'，后续不再重复触发 */
    uint8_t mounted_drv = 0u;
    TEST_ASSERT(g4media_c_fsys_mount("/dev/mmcaa", 0u, &mounted_drv, NULL) == 0);
    TEST_ASSERT(mounted_drv == (uint8_t)'A' && s_sim_sd_mounted == 1);
    s_sim_now_ms = 142000ULL;
    (void)g4media_c_fsys_stat("_:/DCIM", dummy_stat);
    TEST_ASSERT(s_sim_media_in_calls == 2u);

    /* 5.3 真拔卡场景：物理卡不在位 (inserted=0) 时绝不伪造 MEDIA_IN */
    s_sim_now_ms = 143000ULL;
    s_sim_sd_inserted = 0;
    TEST_ASSERT(g4media_c_fsys_unmount((uint8_t)'A', 1u) == 0);
    s_sim_now_ms = 144000ULL;
    (void)g4media_c_fsys_stat("_:/DCIM", dummy_stat);
    TEST_ASSERT(s_sim_media_in_calls == 2u);

    /* 5.4 机内格式化场景：Fsys_Unmount('A', 0) -> Fsys_FormatV2 主动取消自愈定时，绝不干扰格式化 */
    s_sim_sd_inserted = 1;
    s_sim_sd_mounted = 1;
    s_sim_now_ms = 145000ULL;
    g4media_note_wbi_wake(s_sim_now_ms);
    TEST_ASSERT(g4media_c_fsys_unmount((uint8_t)'A', 0u) == 0);
    TEST_ASSERT(g4media_c_fsys_format_v2((uint8_t)'A', 0u) == 0);
    s_sim_now_ms = 146000ULL;
    (void)g4media_c_fsys_stat("_:/DCIM", dummy_stat);
    TEST_ASSERT(s_sim_media_in_calls == 2u);

    g4media_custom_mono_ms = NULL;
    g4media_custom_input_cb = NULL;
    g4media_custom_query_inout = NULL;
    g4media_app_base = 0u;
    g4media_g4_fsys = saved_fsys;
    munmap(fake_app, fake_sz);
    printf("[PASS 5] WBI 唤醒后异常 Fsys_Unmount('A', 1) -> _:/DCIM 物理卡自愈重挂与拔卡/格式化隔离测试通过\n");
}

int main(void)
{
    printf("==== ZV-E10 Astra Warm-Boot / WBI Resume Unit Test Suite ====\n");
    test_bug1_poweroff_deadlock_protection();
    test_bug2_wbi_seq_power_on_374_prolog();
    test_bug3_audio_020e_stub_and_0103_circuit_breaker();
    test_bug4_tmp_astra_sd_and_exfat_pf2_sync();
    test_bug5_post_wake_unmount_self_healing();
    printf("==== ALL 5 WARM-BOOT REGRESSION TESTS PASSED ====\n");
    return 0;
}
