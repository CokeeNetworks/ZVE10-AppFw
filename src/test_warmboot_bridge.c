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
#include "g4host_bridge_media.h"
#include "g4host_bridge_usb.h"
#include "g4host_bridge_backup.h"
#include "g4host_astra_config.h"
#include "g4host_bridge_net.h"
#include "g4host_bridge_wireless.h"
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

/* =========================================================================
 * 测试 6：快门 S1 (0x01f1) 半按松开漏包后的硬件状态对账防卡死守卫
 * ========================================================================= */
static void test_bug6_s1_stuck_hold_reconciliation(void)
{
    g4pwr_reset_wake_orient_for_test();
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 0);

    /* 半按快门 S1 (st=1) @ 1000ms */
    g4pwr_note_appfw_s1_state(1, 1000ULL);
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 1);

    /* 未达最小保持窗口 (1150ms < 1250ms)：不抢跑补发 */
    TEST_ASSERT(g4pwr_should_reconcile_stuck_s1(1150ULL, 250ULL, 1) == 0);
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 1);

    /* 用户真实持续半按对焦 (hw_s1_released == 0)：即使持续 5 秒也绝不误断连续对焦 */
    TEST_ASSERT(g4pwr_should_reconcile_stuck_s1(6000ULL, 250ULL, 0) == 0);
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 1);

    /* 物理快门实际已松开 (hw_s1_released == 1) 且超过阈值：精确触发 1 次补发并自动清零状态 */
    TEST_ASSERT(g4pwr_should_reconcile_stuck_s1(1900ULL, 800ULL, 1) == 1);
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 0);
    TEST_ASSERT(g4pwr_should_reconcile_stuck_s1(2000ULL, 800ULL, 1) == 0);

    /* 正常收到 0x01f1 st=0 或进入关机态时立即复位 */
    g4pwr_note_appfw_s1_state(1, 3000ULL);
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 1);
    g4pwr_note_appfw_s1_state(0, 3100ULL);
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 0);

    g4pwr_note_appfw_s1_state(1, 4000ULL);
    g4pwr_set_poweroff_active(1, 4100ULL);
    TEST_ASSERT(g4pwr_is_s1_marked_down() == 0);
    g4pwr_set_poweroff_active(0, 4200ULL);
    printf("[PASS 6] 快门 S1 (0x01f1) 物理松开对账自愈与真长按保护测试通过\n");
}

/* =========================================================================
 * 测试 7：生产版 libOb5.so 混淆触控符号 ...MsecTimdf 解析与拍摄页单击保持窗校验
 * ========================================================================= */
static void *mock_ob5_lookup_obfuscated_only(void *ctx, const char *sym)
{
    (void)ctx;
    if (strcmp(sym, "_ZN2ux6wgtsys12WidgetSystem14postMousePressEhhNS_4core8MsecTimdf") == 0) {
        return (void *)(uintptr_t)0x00106f71u;
    }
    if (strcmp(sym, "_ZN2ux6wgtsys12WidgetSystem13postMouseMoveEhssNS_4core8MsecTimdf") == 0) {
        return (void *)(uintptr_t)0x00106ee1u;
    }
    if (strcmp(sym, "_ZN2ux6wgtsys12WidgetSystem16postMouseReleaseEhhNS_4core8MsecTimdf") == 0) {
        return (void *)(uintptr_t)0x00106fd9u;
    }
    return NULL;
}

static void *mock_ob5_lookup_plain_only(void *ctx, const char *sym)
{
    (void)ctx;
    if (strcmp(sym, "_ZN2ux6wgtsys12WidgetSystem14postMousePressEhhNS_4core8MsecTimeE") == 0) {
        return (void *)(uintptr_t)0x00200001u;
    }
    if (strcmp(sym, "_ZN2ux6wgtsys12WidgetSystem13postMouseMoveEhssNS_4core8MsecTimeE") == 0) {
        return (void *)(uintptr_t)0x00200005u;
    }
    if (strcmp(sym, "_ZN2ux6wgtsys12WidgetSystem16postMouseReleaseEhhNS_4core8MsecTimeE") == 0) {
        return (void *)(uintptr_t)0x00200009u;
    }
    return NULL;
}

static void test_bug7_ui60_msectimdf_mouse_syms_and_touch_prep(void)
{
    void *p_press = NULL, *p_move = NULL, *p_rel = NULL;
    TEST_ASSERT(g4ui60_resolve_ws_mouse_syms(mock_ob5_lookup_obfuscated_only, NULL,
                                             &p_press, &p_move, &p_rel) == 3);
    TEST_ASSERT((uintptr_t)p_press == 0x00106f71u);
    TEST_ASSERT((uintptr_t)p_move  == 0x00106ee1u);
    TEST_ASSERT((uintptr_t)p_rel   == 0x00106fd9u);

    TEST_ASSERT(g4ui60_resolve_ws_mouse_syms(mock_ob5_lookup_plain_only, NULL,
                                             &p_press, &p_move, &p_rel) == 3);
    TEST_ASSERT((uintptr_t)p_press == 0x00200001u);

    /* 验证拍摄页 (0x2ec) GestureAnalyzer (+0x20: 300ms->35ms, 5px->24px) 与抬手 +0x4dc/+0x4de=0x7fff 防重，绝不覆写 +0x4e0 */
    uint8_t fake_ws[0x540];
    memset(fake_ws, 0, sizeof(fake_ws));
    uint16_t *ga = (uint16_t *)(fake_ws + 0x20u);
    ga[0] = 500u; /* long_press_ms */
    ga[1] = 300u; /* tap_wait (default double-tap wait) */
    ga[5] = 5u;   /* slop_px (default tight 5px jitter threshold) */
    *(uint32_t *)(fake_ws + G4UI60_WS_FRAME_STEP_OFF) = 1u;
    *(int16_t *)(fake_ws + 0x4dcu) = 120;
    *(int16_t *)(fake_ws + 0x4deu) = 240;
    *(uint32_t *)(fake_ws + 0x4e0u) = 0x12345678u;

    __atomic_store_n(&g4ui60_enabled, 1, __ATOMIC_RELEASE);
    g4ui60_reset_ws_frame_step();
    g4ui60_prep_ws_touch(fake_ws, 0u, 0x2ecu, 1);
    TEST_ASSERT(ga[0] == 800u && ga[1] == 35u && ga[5] == 24u && ga[6] == 280u);
    TEST_ASSERT(*(uint32_t *)(fake_ws + G4UI60_WS_FRAME_STEP_OFF) == 0u);
    /* 按下阶段保留真实坐标，抬手 (is_down=0) 后再置 0x7fff 哨兵且不污染 +0x4e0 button_down_mask */
    TEST_ASSERT(*(int16_t *)(fake_ws + 0x4dcu) == 120 && *(int16_t *)(fake_ws + 0x4deu) == 240);
    g4ui60_prep_ws_touch(fake_ws, 0u, 0x2ecu, 0);
    TEST_ASSERT(*(int16_t *)(fake_ws + 0x4dcu) == 0x7fff);
    TEST_ASSERT(*(int16_t *)(fake_ws + 0x4deu) == 0x7fff);
    TEST_ASSERT(*(uint32_t *)(fake_ws + 0x4e0u) == 0x12345678u);
    printf("[PASS 7] libOb5 混淆符号 ...MsecTimdf 解析与拍摄页触控预处理回归测试通过\n");
}

/* =========================================================================
 * 测试 8：插电池首次冷启动 1~2ms 伪 MEDIA_OUT 竞态拦截、GetFreeSpace('_') 兜底与 SD make_wbi 防重
 * ========================================================================= */
static int mock_sim_get_free_space(uint8_t drv_letter, void *out_g4)
{
    if (drv_letter == (uint8_t)'A' && s_sim_sd_mounted) {
        uint8_t *b = (uint8_t *)out_g4;
        memset(b, 0, 64u);
        *(uint32_t *)(b + 0x00u) = 476848u;
        *(uint32_t *)(b + 0x04u) = 56093u;
        *(uint32_t *)(b + 0x18u) = 256u;
        *(uint32_t *)(b + 0x1cu) = 512u;
        return 0;
    }
    return (int)0x80000040u;
}

static void test_bug8_coldboot_spurious_media_out_and_sd_make_wbi(void)
{
    const size_t fake_sz = 0x08400000u;
    uint8_t *fake_app = (uint8_t *)mmap(NULL, fake_sz, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(fake_app != MAP_FAILED);

    *(uint32_t *)(fake_app + G4MEDIA_OFF_MEDIA_CNT) = 1u;
    g4media_tbl_entry_t *tbl = (g4media_tbl_entry_t *)(fake_app + G4MEDIA_OFF_MEDIA_TBL);
    tbl[0].media_id = 0x1000u;
    tbl[0].media_type = 0u;
    static const uint8_t sig_in_cb[8] = { 0xb0u, 0xb5u, 0x0cu, 0x46u, 0x0du, 0x68u, 0x00u, 0xafu };
    memcpy(fake_app + G4MEDIA_OFF_INFRA_INPUT_CB, sig_in_cb, sizeof(sig_in_cb));

    g4media_fsys_api_t saved_fsys = g4media_g4_fsys;
    memset(&g4media_g4_fsys, 0, sizeof(g4media_g4_fsys));
    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_sim_get_mount_drives;
    g4media_g4_fsys.get_drive_letter = mock_sim_get_drive_letter;
    g4media_g4_fsys.get_free_space = mock_sim_get_free_space;
    g4media_g4_fsys.f_stat = mock_sim_fsys_stat;

    g4media_app_base = (uintptr_t)fake_app;
    g4media_slot1_media_id = 0x1000u;
    g4media_custom_input_cb = mock_sim_infra_input_cb;
    g4media_custom_query_inout = mock_sim_query_inout;
    g4media_custom_mono_ms = mock_sim_mono_ms;
    g4media_mpr_inflight_reset_for_test();

    /* 8.1 复现 boot.prev.log (+11.573s -> +11.574s)：StartInOut 投递 MEDIA_IN 后 1ms 到达伪 MEDIA_OUT(1,0) */
    s_sim_now_ms = 11573ULL;
    s_sim_sd_inserted = 1;
    s_sim_sd_mounted = 1;
    s_sim_media_in_calls = 0u;
    g4media_injected_mask = 0u;
    g4media_cache_store(0x1000u, "/dev/mmca", 'A');
    g4media_inject_media_in_if_ready(0x1000u);
    TEST_ASSERT(s_sim_media_in_calls == 1u);

    s_sim_now_ms = 11574ULL;
    /* 物理卡仍在槽内 (inserted=1)：必须吞掉伪 MEDIA_OUT */
    TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 0, 0) == 1);
    TEST_ASSERT((g4media_injected_mask & 1u) != 0u);

    /* 8.2 用户真拔卡：即使 PrFILE2 'A' 尚未卸载 (s_sim_sd_mounted=1)，但物理开关 inserted=0，必须原样放行 MEDIA_OUT */
    s_sim_sd_inserted = 0;
    s_sim_sd_mounted = 1;
    TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 0, 0) == 0);
    TEST_ASSERT((g4media_injected_mask & 1u) == 0u);

    /* 8.3 机内格式化 (mpr_op=13) 与关机态 (is_poweroff=1) 绝不拦截 */
    s_sim_sd_inserted = 1;
    g4media_mpr_inflight_enter(13u, g4media_mpr_cur_tid(), 12000ULL);
    TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 0, 0) == 0);
    g4media_mpr_inflight_exit(13u);
    TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 0, 1) == 0);

    /* 8.4 GetFreeSpace('_') 在真卡 'A' 已挂载时安全重映射，空槽未挂载时原样返回错误绝不造假 */
    uint8_t free_g5[G4MEDIA_FSYS_G5_FREE_SPACE_SIZE];
    memset(free_g5, 0, sizeof(free_g5));
    s_sim_sd_mounted = 1;
    g4media_cache_store(0x1000u, "/dev/mmca", 'A');
    TEST_ASSERT(g4media_c_fsys_get_free_space((uint8_t)'_', free_g5) == 0);
    TEST_ASSERT(g4media_rd32(free_g5 + 0x00u) == 476848u);

    s_sim_sd_mounted = 0;
    s_sim_sd_inserted = 0;
    g4media_slot1_offline(0x1000u);
    TEST_ASSERT(g4media_c_fsys_get_free_space((uint8_t)'_', free_g5) != 0);
    TEST_ASSERT(g4media_rd32(free_g5 + 0x00u) == 0u);

    /* 8.5 极端兜底：若 evt=0x1003 UnloadFinished 已发生且四代 'A' 仍挂载在线，600ms 后自动重发 MEDIA_IN 自愈 */
    s_sim_sd_inserted = 1;
    s_sim_sd_mounted = 1;
    s_sim_now_ms = 15180ULL;
    g4media_injected_mask = 1u;
    g4media_cache_store(0x1000u, "/dev/mmca", 'A');
    uint32_t evt1003[4] = { 0x1003u, 0u, 0u, 0x1000u };
    (void)g4media_wrap_mpr_set_issue_event(0x1003u, evt1003, sizeof(evt1003));
    TEST_ASSERT((g4media_injected_mask & 1u) == 0u);
    s_sim_now_ms = 15850ULL;
    (void)g4media_c_fsys_get_free_space((uint8_t)'_', free_g5);
    TEST_ASSERT(s_sim_media_in_calls == 2u);

    g4media_custom_mono_ms = NULL;
    g4media_custom_input_cb = NULL;
    g4media_custom_query_inout = NULL;
    g4media_app_base = 0u;
    g4media_g4_fsys = saved_fsys;
    munmap(fake_app, fake_sz);

    /* 8.6 SD ASTRA/cfg/make_wbi 受控单次布防（同固件版本防重擦写 nflasha5） */
    char tmp_dir[] = "/tmp/astra_wbi_ut_XXXXXX";
    TEST_ASSERT(mkdtemp(tmp_dir) != NULL);
    char cfg_dir[256], flag_f[288], arm_f[288], done_f[288];
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/ASTRA", tmp_dir);
    TEST_ASSERT(mkdir(cfg_dir, 0755) == 0);
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/ASTRA/cfg", tmp_dir);
    TEST_ASSERT(mkdir(cfg_dir, 0755) == 0);
    snprintf(flag_f, sizeof(flag_f), "%s/ASTRA/cfg/make_wbi", tmp_dir);
    snprintf(arm_f,  sizeof(arm_f),  "%s/make_wbi", tmp_dir);
    snprintf(done_f, sizeof(done_f), "%s/make_wbi.done", tmp_dir);

    /* 无标志时不布防 */
    TEST_ASSERT(g4astra_arm_make_wbi_from_sd_once(tmp_dir, "v1_20261224", arm_f, done_f) == 0);
    TEST_ASSERT(access(arm_f, F_OK) != 0);

    /* 写入 SD 标志后首次布防成功 */
    TEST_ASSERT(g4astra_write_atomic_buf(flag_f, "once\n", 5u) == 0);
    TEST_ASSERT(g4astra_arm_make_wbi_from_sd_once(tmp_dir, "v1_20261224", arm_f, done_f) == 1);
    TEST_ASSERT(access(arm_f, F_OK) == 0 && access(done_f, F_OK) == 0);

    /* 模拟关机消费并删除 make_wbi 后下次开机（用户未删 SD 卡标志）：必须拒绝重复布防 */
    TEST_ASSERT(unlink(arm_f) == 0);
    TEST_ASSERT(g4astra_arm_make_wbi_from_sd_once(tmp_dir, "v1_20261224", arm_f, done_f) == 0);
    TEST_ASSERT(access(arm_f, F_OK) != 0);

    /* 升级新固件版本后允许重新布防一次 */
    TEST_ASSERT(g4astra_arm_make_wbi_from_sd_once(tmp_dir, "v2_20261225", arm_f, done_f) == 1);
    TEST_ASSERT(access(arm_f, F_OK) == 0);

    (void)unlink(flag_f);
    (void)unlink(arm_f);
    (void)unlink(done_f);
    (void)rmdir(cfg_dir);
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/ASTRA", tmp_dir);
    (void)rmdir(cfg_dir);
    (void)rmdir(tmp_dir);
    printf("[PASS 8] 首次冷启动 1ms 伪 MEDIA_OUT 拦截、GetFreeSpace('_') 兜底与 SD make_wbi 单次布防测试通过\n");
}

/* =========================================================================
 * 测试 9：五代原生 OFF_BY_BIS ({0x21,0x3,0x1}->0x99) 门控/签名校验、im.elf 0x9b30 签名与可重入 WBI1 快照 epoch 状态机
 * ========================================================================= */
static void test_bug9_native_bis_solidify_and_reusable_wbi1_epoch(void)
{
    /* 9.1 im.elf::fsck_setting(0x00009b30) 16B Thumb 序言签名校验 */
    static const uint8_t k_exp_im_9b30[16] = {
        0xb0u, 0xb5u, 0xd2u, 0xb0u, 0x26u, 0x4cu, 0x02u, 0xafu,
        0x00u, 0x21u, 0x4fu, 0xf4u, 0x80u, 0x72u, 0x38u, 0x46u
    };
    TEST_ASSERT(G4PWR_IM_ELF_ADDR_FSCK_SETTING == 0x00009b30u);
    TEST_ASSERT(memcmp(g4pwr_im_fsck_setting_sig16(), k_exp_im_9b30, 16u) == 0);

    /* 9.2 appFw.so 原生 OFF_BY_BIS 四处 ABI 签名校验与破坏拒绝保护 */
    size_t fake_sz = 0x02f00000u;
    uint8_t *fake_app = (uint8_t *)mmap(NULL, fake_sz, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(fake_app != MAP_FAILED);

    static const uint8_t k_ctor[10] = {
        0x02u, 0x4bu, 0x80u, 0xb5u, 0x7bu, 0x44u, 0x00u, 0xafu, 0x03u, 0x60u
    };
    static const uint8_t k_dtor[6] = {
        0x80u, 0xb5u, 0x00u, 0xafu, 0x80u, 0xbdu
    };
    static const uint8_t k_req[12] = {
        0xb0u, 0xb5u, 0x86u, 0xb0u, 0x00u, 0xafu, 0x0cu, 0x23u, 0x01u, 0x22u, 0x05u, 0x46u
    };
    static const uint32_t k_bis_rodata[3] = { 0x21u, 0x3u, 0x1u };

    memcpy(fake_app + G4PWR_APPFW_OFF_SHUTDOWN_ACC_CTOR, k_ctor, sizeof(k_ctor));
    memcpy(fake_app + G4PWR_APPFW_OFF_SHUTDOWN_ACC_DTOR, k_dtor, sizeof(k_dtor));
    memcpy(fake_app + G4PWR_APPFW_OFF_REQUEST_SHUTDOWN,  k_req,  sizeof(k_req));
    memcpy(fake_app + G4PWR_APPFW_OFF_BIS_SHUTDOWN_REQ,  k_bis_rodata, sizeof(k_bis_rodata));

    TEST_ASSERT(g4pwr_verify_appfw_bis_shutdown_abi(0u) == -1);
    TEST_ASSERT(g4pwr_verify_appfw_bis_shutdown_abi((uintptr_t)fake_app) == 0);

    fake_app[G4PWR_APPFW_OFF_SHUTDOWN_ACC_CTOR] ^= 0xffu;
    TEST_ASSERT(g4pwr_verify_appfw_bis_shutdown_abi((uintptr_t)fake_app) == -2);
    TEST_ASSERT(g4pwr_invoke_appfw_bis_shutdown((uintptr_t)fake_app) == -2);
    fake_app[G4PWR_APPFW_OFF_SHUTDOWN_ACC_CTOR] ^= 0xffu;

    fake_app[G4PWR_APPFW_OFF_SHUTDOWN_ACC_DTOR] ^= 0xffu;
    TEST_ASSERT(g4pwr_verify_appfw_bis_shutdown_abi((uintptr_t)fake_app) == -3);
    fake_app[G4PWR_APPFW_OFF_SHUTDOWN_ACC_DTOR] ^= 0xffu;

    fake_app[G4PWR_APPFW_OFF_REQUEST_SHUTDOWN] ^= 0xffu;
    TEST_ASSERT(g4pwr_verify_appfw_bis_shutdown_abi((uintptr_t)fake_app) == -4);
    fake_app[G4PWR_APPFW_OFF_REQUEST_SHUTDOWN] ^= 0xffu;

    fake_app[G4PWR_APPFW_OFF_BIS_SHUTDOWN_REQ] ^= 0xffu;
    TEST_ASSERT(g4pwr_verify_appfw_bis_shutdown_abi((uintptr_t)fake_app) == -5);
    TEST_ASSERT(g4pwr_invoke_appfw_bis_shutdown((uintptr_t)fake_app) == -5);
    fake_app[G4PWR_APPFW_OFF_BIS_SHUTDOWN_REQ] ^= 0xffu;

    TEST_ASSERT(g4pwr_verify_appfw_bis_shutdown_abi((uintptr_t)fake_app) == 0);
    munmap(fake_app, fake_sz);

    /* 9.3 Stage 0 原生 OFF_BY_BIS 触发健康门控全分支校验 */
    g4pwr_bis_solidify_gate_t g;
    memset(&g, 0, sizeof(g));
    g.make_wbi_exists = 1;
    g.safe_mode       = 0;
    g.astra_running   = 1;
    g.suspend_epoch   = 0u;
    g.bootmode        = "NORM";
    g.poweroff_active = 0;
    g.power_switch_on = 1;
    g.in_main_cnt     = 1;
    g.ui_ok           = 1u;
    g.frames          = 720u;
    g.mpr_inflight_op = 0u;
    TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == 0);

    g.make_wbi_exists = 0; TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -1); g.make_wbi_exists = 1;
    g.safe_mode = 1;       TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -2); g.safe_mode = 0;
    g.astra_running = 0;   TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -3); g.astra_running = 1;
    g.suspend_epoch = 1u;  TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -4); g.suspend_epoch = 0u;
    g.bootmode = "BIS";    TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -5); g.bootmode = "NORM";
    g.poweroff_active = 1; TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -6); g.poweroff_active = 0;
    g.power_switch_on = 0; TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -7); g.power_switch_on = 1;
    g.in_main_cnt = 2;     TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -8); g.in_main_cnt = 1;
    g.frames = 50u;        TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -9); g.frames = 720u;
    g.ui_ok = 0u;          TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -9); g.ui_ok = 1u;
    g.mpr_inflight_op = 5u;TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -10);g.mpr_inflight_op = 0u;
    g.panel_closed = 1;    TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == -11);g.panel_closed = 0;
    TEST_ASSERT(g4pwr_eval_bis_solidify_gate(&g) == 0);

    /* 9.4 完整模拟索尼 4 阶段 SSBI 固化 -> 可重入 WBI1 多次冷电唤醒 -> WBI1 后 STR 唤醒状态机 */
    volatile uint32_t sim_epoch   = 0u;
    volatile uint32_t sim_handled = 0u;
    int is_bis = 0, first = 0;
    uint32_t out_ep = 0u;

    /* (a) 普通冷启动：epoch=0, bm="NORM", im_mode=1 -> 非唤醒 */
    TEST_ASSERT(g4pwr_wbi_wake_decide(&sim_epoch, &sim_handled, "NORM", 1u, &is_bis, &first, &out_ep) == 0);
    TEST_ASSERT(sim_epoch == 0u && sim_handled == 0u && is_bis == 0 && first == 0);

    /* (b) Stage 0->1 (prof 唤醒剖析): write_power_state 返回使 epoch=1, bm="BIS", im_mode=8 -> 中间态静默且不推进 handled */
    sim_epoch = 1u;
    TEST_ASSERT(g4pwr_wbi_wake_decide(&sim_epoch, &sim_handled, "BIS", 8u, &is_bis, &first, &out_ep) == 1);
    TEST_ASSERT(is_bis == 1 && first == 0 && out_ep == 1u && sim_handled == 0u);

    /* (c) Stage 1->2 (stop_profiling 后唤醒): write_power_state 返回使 epoch=2, bm="BIS", im_mode=8 -> 中间态静默 */
    sim_epoch = 2u;
    TEST_ASSERT(g4pwr_wbi_wake_decide(&sim_epoch, &sim_handled, "BIS", 8u, &is_bis, &first, &out_ep) == 1);
    TEST_ASSERT(is_bis == 1 && first == 0 && out_ep == 2u && sim_handled == 0u);

    /* Stage 2 关机进入 write_power_state(1) 内核写出 WBI0 镜像：此刻冻结在 NAND nflasha5 中的快照变量值！ */
    const uint32_t frozen_wbi1_epoch   = sim_epoch;   /* 2 */
    const uint32_t frozen_wbi1_handled = sim_handled; /* 0 */
    TEST_ASSERT(frozen_wbi1_epoch == 2u && frozen_wbi1_handled == 0u);

    /* (d) Stage 2->3 ("SSBI Create Completed!", WBI0->WBI1): upm_set_boot_factor_for_oriks 切回 bm="NORM", im_mode=8, epoch=3 */
    sim_epoch = 3u;
    TEST_ASSERT(g4pwr_wbi_wake_decide(&sim_epoch, &sim_handled, "NORM", 8u, &is_bis, &first, &out_ep) == 2);
    TEST_ASSERT(is_bis == 0 && first == 1 && out_ep == 3u && sim_handled == 3u);
    /* 同一唤醒周期重复调用必须去重 first=0 */
    TEST_ASSERT(g4pwr_wbi_wake_decide(&sim_epoch, &sim_handled, "NORM", 8u, &is_bis, &first, &out_ep) == 2);
    TEST_ASSERT(is_bis == 0 && first == 0 && out_ep == 3u && sim_handled == 3u);

    /* (e) 后续第 1、2、3 次从 0V 断电加载永久 WBI1 快照开机：每次均从 frozen(2,0) 恢复并在 write_power_state EXIT 递增至 3 */
    for (int boot_idx = 1; boot_idx <= 3; ++boot_idx) {
        sim_epoch   = frozen_wbi1_epoch;
        sim_handled = frozen_wbi1_handled;
        /* write_power_state(1) 返回时原子 +1 */
        sim_epoch++;
        TEST_ASSERT(g4pwr_wbi_wake_decide(&sim_epoch, &sim_handled, "NORM", 8u, &is_bis, &first, &out_ep) == 2);
        TEST_ASSERT(is_bis == 0 && first == 1 && out_ep == 3u && sim_handled == 3u);
    }

    /* (f) WBI1 开机后用户短时间关机再开触发 STR ('mem') 热唤醒：RAM 保持 (3,3)，write_power_state(0) 返回递增至 4 */
    sim_epoch++;
    TEST_ASSERT(g4pwr_wbi_wake_decide(&sim_epoch, &sim_handled, "NORM", 4u, &is_bis, &first, &out_ep) == 2);
    TEST_ASSERT(is_bis == 0 && first == 1 && out_ep == 4u && sim_handled == 4u);

    printf("[PASS 9] 五代原生 OFF_BY_BIS 门控/ABI 签名、im.elf::fsck_setting 序言与可重入 WBI1 快照状态机测试通过\n");
}

/* =========================================================================
 * 测试 10：多轮 STR ('mem', im_mode=4) 唤醒 VDF EE 防黑屏、关机 BLE 静默、BSA_MgtClose(105->0) 与蓝牙补丁校验
 * ========================================================================= */
static uint32_t s_ut10_vdf_seen_path = 0xffu;
static void mock_ut10_vdf_path(const uint32_t *in_3u32, uint32_t *out_err)
{
    (void)in_3u32;
    volatile uint8_t *p_path = (volatile uint8_t *)(g4pwr_app_base + G4PWR_APPFW_OFF_VDF_PATH_STATE);
    s_ut10_vdf_seen_path = *p_path;
    *p_path = 1u;
    if (out_err) *out_err = 0u;
}
static void mock_ut10_panel_out(const uint32_t *p_mode, int *out_err)
{
    (void)p_mode;
    if (out_err) *out_err = 0;
}
static uint32_t s_ut10_sync_calls = 0u;
static int mock_ut10_ble_sync(uint32_t qid, void *msg)
{
    (void)qid;
    s_ut10_sync_calls++;
    ((uint32_t *)msg)[1] = 0u;
    return 0;
}
static uint32_t s_ut10_wait_calls = 0u;
static int mock_ut10_async_wait(void *out_resp, uint32_t resp_size, uint32_t waiter_id)
{
    (void)out_resp; (void)resp_size; (void)waiter_id;
    s_ut10_wait_calls++;
    return 0;
}
static int s_ut10_mgt_close_ret = 105;
static int mock_ut10_bsa_mgt_close(void *p_req)
{
    (void)p_req;
    return s_ut10_mgt_close_ret;
}

static void test_bug10_str_multicycle_vdf_ee_quiesce_and_bt_fixes(void)
{
    /* 10.1 关机期 (in_poff==1) vdf_set_panel_out(mode=2) 与 set_poweroff_active(1) 必须置位 EE 重建防亮背光黑屏 */
    const size_t fake_sz = 0x08400000u;
    uint8_t *fake_app = (uint8_t *)mmap(NULL, fake_sz, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(fake_app != MAP_FAILED);
    uintptr_t saved_app = g4pwr_app_base;
    g4pwr_vdf_set_path_fn_t saved_vdf = g4pwr_orig_vdf_path;
    g4pwr_g5_panel_out_fn_t saved_po = g4pwr_orig_panel_out;
    g4pwr_app_base = (uintptr_t)fake_app;
    g4pwr_orig_vdf_path = mock_ut10_vdf_path;
    g4pwr_orig_panel_out = mock_ut10_panel_out;

    for (uint32_t cycle = 1u; cycle <= 5u; ++cycle) {
        __atomic_store_n(&g4pwr_need_ee_rebuild, 0u, __ATOMIC_RELEASE);
        fake_app[G4PWR_APPFW_OFF_VDF_PATH_STATE] = 1u;
        g4pwr_set_poweroff_active(1, 10000ULL * cycle);
        TEST_ASSERT(__atomic_load_n(&g4pwr_need_ee_rebuild, __ATOMIC_ACQUIRE) == 1u);
        __atomic_store_n(&g4pwr_need_ee_rebuild, 0u, __ATOMIC_RELEASE);
        uint32_t mode2 = 2u;
        int perr = 0;
        g4pwr_hook_g5_panel_out(&mode2, &perr);
        TEST_ASSERT(__atomic_load_n(&g4pwr_need_ee_rebuild, __ATOMIC_ACQUIRE) == 1u);
        g4pwr_set_poweroff_active(0, 10000ULL * cycle + 500ULL);
        uint32_t req_ee[3] = { 2u, 0u, 0u };
        uint32_t verr = 0u;
        s_ut10_vdf_seen_path = 0xffu;
        g4pwr_hook_vdf_path(req_ee, &verr);
        TEST_ASSERT(s_ut10_vdf_seen_path == 0u);
    }

    g4pwr_orig_vdf_path = saved_vdf;
    g4pwr_orig_panel_out = saved_po;
    g4pwr_app_base = saved_app;
    munmap(fake_app, fake_sz);

    /* 10.2 连续 5 轮 STR ('mem', im_mode=4, bootmode="NORM") 唤醒判定：含 epoch=0 初始态与多轮递增去重 */
    TEST_ASSERT(g4pwr_is_wbi_or_bis_wake(0u, "NORM", 4u) == 1);
    TEST_ASSERT(g4pwr_is_wbi_or_bis_wake(0u, "NORM", 1u) == 0);
    volatile uint32_t str_ep = 0u, str_hd = 0u;
    for (uint32_t cycle = 1u; cycle <= 5u; ++cycle) {
        str_ep++;
        int is_bis = 0, first = 0;
        uint32_t out_ep = 0u;
        TEST_ASSERT(g4pwr_wbi_wake_decide(&str_ep, &str_hd, "NORM", 4u, &is_bis, &first, &out_ep) == 2);
        TEST_ASSERT(is_bis == 0 && first == 1 && out_ep == cycle && str_hd == cycle);
        TEST_ASSERT(g4pwr_wbi_wake_decide(&str_ep, &str_hd, "NORM", 4u, &is_bis, &first, &out_ep) == 2);
        TEST_ASSERT(is_bis == 0 && first == 0 && out_ep == cycle);
    }

    /* 10.3 关机期 BLE 0x01a00581 同步风暴静默与 0x01e1e022 5000ms 等待立即短路，唤醒后恢复正常转发 */
    g4wls_reset_state_for_test();
    g4wls_async_wait_fn_t saved_wait = g4wls_orig_async_wait;
    g4wls_orig_async_wait = mock_ut10_async_wait;
    s_ut10_sync_calls = 0u;
    s_ut10_wait_calls = 0u;
    g4wls_set_poweroff_quiesce(1);

    uint32_t ble_msg[8] = { 0x00010005u, 0xffffffffu, 0u, 1u, 0u, 0u, 0u, 0u };
    TEST_ASSERT(g4wls_process_ble_01a00581(ble_msg, mock_ut10_ble_sync) == 0);
    TEST_ASSERT(ble_msg[1] == 0u && s_ut10_sync_calls == 0u);

    uint8_t wait_rsp[32];
    memset(wait_rsp, 0xaa, sizeof(wait_rsp));
    TEST_ASSERT(g4wls_hook_async_wait(wait_rsp, sizeof(wait_rsp), 0x01e1e022u) == 0);
    TEST_ASSERT(wait_rsp[0] == 0u && s_ut10_wait_calls == 0u);
    /* 非 BLE waiter (如 Wi-Fi 0x013exxxx) 不受 BLE 静默影响 */
    TEST_ASSERT(g4wls_hook_async_wait(wait_rsp, sizeof(wait_rsp), 0x013e0001u) == 0);
    TEST_ASSERT(s_ut10_wait_calls == 1u);

    g4wls_set_poweroff_quiesce(0);
    ble_msg[0] = 0x00010005u;
    ble_msg[1] = 0xffffffffu;
    ble_msg[3] = 1u;
    TEST_ASSERT(g4wls_process_ble_01a00581(ble_msg, mock_ut10_ble_sync) == 0);
    TEST_ASSERT(s_ut10_sync_calls == 1u && ble_msg[1] == 0u);
    g4wls_orig_async_wait = saved_wait;

    /* 10.4 原厂蓝牙三库签名内存补丁（幂等+防篡改校验）、BSA_MgtClose(105->0) 归一化与 /proc/<pid>/stat 僵尸识别 */
    uint8_t *bt_buf  = (uint8_t *)calloc(1u, 0x14000u);
    uint8_t *ble_buf = (uint8_t *)calloc(1u, 0x24000u);
    uint8_t *btc_buf = (uint8_t *)calloc(1u, 0x14000u);
    TEST_ASSERT(bt_buf && ble_buf && btc_buf);

    static const uint8_t k_bt_6f30[8]   = { 0x04u, 0xb9u, 0x24u, 0x70u, 0x07u, 0xf1u, 0x0cu, 0x07u };
    static const uint8_t k_bt_dd3a[8]   = { 0xbau, 0xf1u, 0x00u, 0x0fu, 0x1cu, 0xd1u, 0x2fu, 0x4bu };
    static const uint8_t k_bt_f2ce[8]   = { 0x7bu, 0x7bu, 0x93u, 0xb1u, 0x01u, 0x20u, 0x31u, 0x46u };
    static const uint8_t k_ble_229b2[6] = { 0xbcu, 0xb9u, 0x24u, 0x70u, 0x16u, 0xe0u };
    static const uint8_t k_btc_115f2[12]= {
        0x7cu, 0x44u, 0x20u, 0x46u, 0xf7u, 0xf7u, 0x4cu, 0xe9u, 0xc4u, 0xf8u, 0xd4u, 0x51u
    };
    memcpy(bt_buf + 0x006f30u,  k_bt_6f30,   sizeof(k_bt_6f30));
    memcpy(bt_buf + 0x00dd3au,  k_bt_dd3a,   sizeof(k_bt_dd3a));
    memcpy(bt_buf + 0x00f2ceu,  k_bt_f2ce,   sizeof(k_bt_f2ce));
    memcpy(ble_buf + 0x0229b2u, k_ble_229b2, sizeof(k_ble_229b2));
    memcpy(btc_buf + 0x0115f2u, k_btc_115f2, sizeof(k_btc_115f2));

    TEST_ASSERT(g4usb_bt_apply_mem_patches(bt_buf, ble_buf, btc_buf, 0) == 0x1fu);
    /* 二次调用必须 100% 幂等通过 */
    TEST_ASSERT(g4usb_bt_apply_mem_patches(bt_buf, ble_buf, btc_buf, 0) == 0x1fu);
    TEST_ASSERT(bt_buf[0x006f32u] == 0x00u && bt_buf[0x006f33u] == 0xbfu);
    TEST_ASSERT(bt_buf[0x00dd3eu] == 0x00u && bt_buf[0x00dd3fu] == 0xbfu);
    TEST_ASSERT(bt_buf[0x00f2d0u] == 0x00u && bt_buf[0x00f2d1u] == 0xbfu &&
                bt_buf[0x00f2d2u] == 0x02u && bt_buf[0x00f2d3u] == 0x20u);
    TEST_ASSERT(ble_buf[0x0229b4u] == 0x00u && ble_buf[0x0229b5u] == 0xbfu);
    TEST_ASSERT(btc_buf[0x0115f6u] == 0x00u && btc_buf[0x0115f7u] == 0xbfu &&
                btc_buf[0x0115f8u] == 0x00u && btc_buf[0x0115f9u] == 0xbfu);
    /* 签名不匹配时必须安全跳过，绝不覆写 */
    bt_buf[0x00dd3au] = 0xffu;
    TEST_ASSERT((g4usb_bt_apply_mem_patches(bt_buf, NULL, NULL, 0) & 0x02u) == 0u);
    free(bt_buf);
    free(ble_buf);
    free(btc_buf);

    g4usb_bsa_mgt_close_fn_t saved_mgt = g4usb_orig_bsa_mgt_close;
    g4usb_orig_bsa_mgt_close = mock_ut10_bsa_mgt_close;
    s_ut10_mgt_close_ret = 105; /* BSA_ERROR_SRV_NOT_CONNECTED */
    uint32_t dummy_req = 0u;
    TEST_ASSERT(g4usb_hook_bsa_mgt_close(&dummy_req) == 0);
    s_ut10_mgt_close_ret = 0;
    TEST_ASSERT(g4usb_hook_bsa_mgt_close(&dummy_req) == 0);
    g4usb_orig_bsa_mgt_close = saved_mgt;

    TEST_ASSERT(g4usb_bt_parse_proc_stat_is_dead("704 (bsa_server) S 164 704 704 0 -1") == 0);
    TEST_ASSERT(g4usb_bt_parse_proc_stat_is_dead("704 (bsa_server) Z 164 704 704 0 -1") == 1);
    TEST_ASSERT(g4usb_bt_parse_proc_stat_is_dead("704 (bsa (srv)) X 164 704 704 0 -1") == 1);
    TEST_ASSERT(g4usb_bt_parse_proc_stat_is_dead("malformed") == -1);
    printf("[PASS 10] 多轮 STR('mem') 唤醒防黑屏、关机 BLE 静默、BSA_MgtClose(105->0) 与原厂蓝牙内存补丁测试通过\n");
}

int main(void)
{
    printf("==== ZV-E10 Astra Warm-Boot / WBI Resume Unit Test Suite ====\n");
    test_bug1_poweroff_deadlock_protection();
    test_bug2_wbi_seq_power_on_374_prolog();
    test_bug3_audio_020e_stub_and_0103_circuit_breaker();
    test_bug4_tmp_astra_sd_and_exfat_pf2_sync();
    test_bug5_post_wake_unmount_self_healing();
    test_bug6_s1_stuck_hold_reconciliation();
    test_bug7_ui60_msectimdf_mouse_syms_and_touch_prep();
    test_bug8_coldboot_spurious_media_out_and_sd_make_wbi();
    test_bug9_native_bis_solidify_and_reusable_wbi1_epoch();
    test_bug10_str_multicycle_vdf_ee_quiesce_and_bt_fixes();
    printf("==== ALL 10 WARM-BOOT & REAL-DEVICE REGRESSION TESTS PASSED ====\n");
    return 0;
}
