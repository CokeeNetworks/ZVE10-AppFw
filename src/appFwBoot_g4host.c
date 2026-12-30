/*
 * appFwBoot.so —— ZV-E10 宿主 im.elf 下的五代 ASTRA 引导器（v0.3 生产健壮版）
 *
 * 核心升级点：
 *   1. 显式初始化 MWF 单例：在加载五代前初始化 MWF::RsrcDP 与 MWF::RsrcRelation，彻底解决 MonCtrl 空指针崩溃。
 *   2. 宿主免疫保护：捕获信号后完整记录崩溃栈，绝不 raise 导致 im.elf 退出，四代按键泵与关机服务永不掉线。
 *   3. 自动降级容灾：若五代启动失败或崩溃，自动回滚调用四代原始入口 Application_System_InjS。
 *   4. 16MB 专属大栈运行五代 2,730 个全局构造函数与主事件循环。
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef SYS_gettid
#define SYS_gettid 224
#endif
#ifndef SYS_tgkill
#define SYS_tgkill 268
#endif
#ifndef SYS_exit
#define SYS_exit 1
#endif

#ifndef ASTRA_STACK_SIZE
#define ASTRA_STACK_SIZE (16u * 1024u * 1024u)
#endif
#define ASTRA_MAX_FAIL 3
#define NO_FALLBACK_PATH LOG_DIR "/no_fallback"
#define MAKE_WBI_PATH    LOG_DIR "/make_wbi"
#define EFCS_OFF_PATH    LOG_DIR "/efcs_off"
#define SILENT_ON_PATH   LOG_DIR "/silent"   /* 强制 PID 0x40e3 (SET_SILENT_SHUTTER_MODE)=1，电子后帘测试 */
#define VERSION_PATH     LOG_DIR "/version.txt"
#define ASTRA_INI_PATH   STATE_DIR "/astra.ini"

#define ASTRA_STR_IMPL_(x) #x
#define ASTRA_STR_(x) ASTRA_STR_IMPL_(x)
#ifndef ASTRA_GIT_SHA
#define ASTRA_GIT_SHA unknown
#endif
#ifndef ASTRA_BUILD_TIME
#define ASTRA_BUILD_TIME unknown
#endif

#ifdef ZVE10_USB_SANDBOX
#define LOG_DIR       "/tmp/astra_sb"
#define LOG_PATH      LOG_DIR "/boot.log"
#define STATE_DIR     "/tmp/astra_sb"
#define FAILCNT_PATH  STATE_DIR "/fail_count"
#define DISABLE_PATH  STATE_DIR "/disable"
#define LIBDIR        "/log/g5/"
#define APPDIR        "/log/g5/share/app"
#elif defined(ZVE10_REAL_DEVICE)
#define LOG_DIR       "/log/astra"
#define LOG_PATH      LOG_DIR "/boot.log"
#define STATE_DIR     "/setting/astra"
#define FAILCNT_PATH  STATE_DIR "/fail_v2"
#define DISABLE_PATH  STATE_DIR "/disable"
#define LIBDIR        "/usr/lib/"
#define APPDIR        "/usr/share/app"
#else
#define LOG_DIR       "/log/astra"
#define LOG_PATH      LOG_DIR "/boot.log"
#define STATE_DIR     "/setting/astra"
#define FAILCNT_PATH  STATE_DIR "/fail_count"
#define DISABLE_PATH  STATE_DIR "/disable"
#define LIBDIR        "/usr/lib/"
#define APPDIR        "/usr/share/app"
#endif

/* 四代原始入口在四代 libObj.so 中的新名字（elf_samehash_rename.py 产物） */
#define G4_ORIG_INIT  "Application_System_InjS"

typedef int  (*init_fn)(void *);
typedef void (*main_fn)(void *);

/* 动态链接器装载金丝雀探测：独立于 Application_System_Init 验证 LD_PRELOAD 成功装载 */
__attribute__((constructor)) void astra_canary_ctor(void)
{
    const char msg_con[] = "\n>>> [CANARY_CTOR] appFwBoot.so loaded by linker! <<<\n";
    (void)write(2, msg_con, sizeof(msg_con) - 1);
    (void)mkdir("/log", 0777);
    int fd = open("/log/canary_ctor.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        const char msg[] = "[CANARY_CTOR] appFwBoot.so loaded by linker\n";
        (void)write(fd, msg, sizeof(msg) - 1);
        close(fd);
    }
}

static void logf_(const char *fmt, ...);
#include "g4host_astra_config.h"
#include "g4host_core_hook.h"
#include "g4host_bridge_ipc.h"

static void astra_assert_ignore(const char *assertion, const char *file, unsigned int line, const char *function)
{
    logf_("[ASTRA_ASSERT_BYPASSED] %s:%u in %s(): `%s` (平稳跳过，保持五代主线程存活)",
          file ? file : "?", line, function ? function : "?", assertion ? assertion : "?");
}

static void patch_function_noop(void *func_ptr, const char *name)
{
    if (!func_ptr) return;
    uintptr_t addr = (uintptr_t)func_ptr;
    int is_thumb = (addr & 1);
    uintptr_t raw_pc = addr & ~1u;
    uintptr_t page = raw_pc & ~0xfffu;
    if (mprotect((void *)page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        if (is_thumb) {
            uint16_t *p = (uint16_t *)raw_pc;
            p[0] = 0x4770; /* bx lr (Thumb) */
        } else {
            uint32_t *p = (uint32_t *)raw_pc;
            p[0] = 0xe12fff1e; /* bx lr (ARM) */
        }
        __builtin___clear_cache((char *)raw_pc, (char *)raw_pc + 8);
        logf_("HOOK: 成功免疫 %s 入口 %p (替换为 bx lr, thumb=%d)", name, func_ptr, is_thumb);
    } else {
        logf_("HOOK: mprotect 失败 %s (%p) errno=%d", name, func_ptr, errno);
    }
}

/* ========================================================================= */
/* 五代 ASTRA 纯软件光栅化与 GPE Present 接管引擎 (仅 QEMU 构建启用)          */
/* 真机 (ZVE10_REAL_DEVICE) 使用真实硬件 GPU/GPE，不接管物理显存              */
/* ========================================================================= */

#define G4HOST_TARGET_QEMU_PHASE_FB
#include "g4host_target_qemu.h"
#undef G4HOST_TARGET_QEMU_PHASE_FB

/* Thumb 绝对跳转与单页 W^X 跳板委托给 g4host_core_hook.h (带 Thumb-2 半字边界/PC 相对预检) */
static void patch_thumb_jump(void *target, void *replacement, const char *name)
{
    g4hook_patch_thumb_jump(target, replacement, name);
}

static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name)
{
    return g4hook_make_thumb_trampoline_8(va, hook_fn, name);
}

static void *make_thumb_trampoline_12(uintptr_t va, void *hook_fn, const char *name)
{
    return g4hook_make_thumb_trampoline_12(va, hook_fn, name);
}

static void *make_thumb_trampoline_unaligned12(uintptr_t va, void *hook_fn, const char *name)
{
    return g4hook_make_thumb_trampoline_unaligned12(va, hook_fn, name);
}

static uint64_t g5_msec_now(void)
{
    /* 优先使用单调时钟，彻底免疫 sony_hwtimer 32 位回绕造成的挂钟跳变 */
    struct timespec ts = {0, 0};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    struct timeval tv = {0, 0};
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000L);
}

typedef enum {
    ASTRA_BOOT_NORMAL = 0,
    ASTRA_BOOT_MENU = 1,
    ASTRA_BOOT_SHOOTING = 2
} g5_boot_mode_t;

static volatile int g_boot_mode_cached = -1;
static volatile uint32_t g_ui_ready_pcm_ok = 0u;
static volatile uint32_t g_ui_ready_scr_hint = 0u;

static int g5_cmdline_has_token(const char *cmdline, const char *tok)
{
    if (!cmdline || !tok) return 0;
    size_t len = strlen(tok);
    const char *p = cmdline;
    while ((p = strstr(p, tok)) != NULL) {
        int left_ok = (p == cmdline || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n');
        char after = p[len];
        int right_ok = (after == '\0' || after == ' ' || after == '\t' || after == '\n' || after == '\r');
        if (left_ok && right_ok) return 1;
        p += len;
    }
    return 0;
}

static g5_boot_mode_t g5_get_boot_mode(void)
{
    int cached = __atomic_load_n(&g_boot_mode_cached, __ATOMIC_ACQUIRE);
    if (cached >= 0) return (g5_boot_mode_t)cached;
#ifdef ZVE10_REAL_DEVICE
    /* 真机模式：默认直达 SHOOTING 待机取景界面（挂载全套快门/光圈/ISO/电池/卡槽 HUD 控件树） */
    g5_boot_mode_t mode = ASTRA_BOOT_SHOOTING;
#else
    g5_boot_mode_t mode = ASTRA_BOOT_NORMAL;
#endif
    int fd = open("/proc/cmdline", O_RDONLY);
    if (fd >= 0) {
        char buf[512];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            if (g5_cmdline_has_token(buf, "astra_boot=menu")) {
                mode = ASTRA_BOOT_MENU;
            } else if (g5_cmdline_has_token(buf, "astra_boot=shooting")) {
                mode = ASTRA_BOOT_SHOOTING;
            } else if (g5_cmdline_has_token(buf, "astra_boot=normal")) {
                mode = ASTRA_BOOT_NORMAL;
            }
        }
    }
    /* 允许通过 /setting/mode/astra_boot 动态重定向 */
    int fmode = open("/setting/mode/astra_boot", O_RDONLY);
    if (fmode < 0) fmode = open("/setting/astra_boot", O_RDONLY);
    if (fmode >= 0) {
        char mbuf[32];
        ssize_t mn = read(fmode, mbuf, sizeof(mbuf) - 1);
        close(fmode);
        if (mn > 0) {
            mbuf[mn] = '\0';
            if (strstr(mbuf, "menu")) mode = ASTRA_BOOT_MENU;
            else if (strstr(mbuf, "shooting")) mode = ASTRA_BOOT_SHOOTING;
            else if (strstr(mbuf, "normal")) mode = ASTRA_BOOT_NORMAL;
        }
    }
    __atomic_store_n(&g_boot_mode_cached, (int)mode, __ATOMIC_RELEASE);
    return mode;
}

#define G4HOST_TARGET_QEMU_PHASE_RENDER
#include "g4host_target_qemu.h"
#undef G4HOST_TARGET_QEMU_PHASE_RENDER

__attribute__((visibility("hidden")))
void __assert_fail(const char *assertion, const char *file, unsigned int line, const char *function)
{
    astra_assert_ignore(assertion, file, line, function);
}

__attribute__((visibility("hidden"), noreturn))
void abort(void)
{
    logf_("[ASTRA_ABORT_BYPASSED] abort() 被调用 (挂起异常分支，保持其他线程存活)");
    while (1) sleep(100);
}

static char     g_runid[48];
static int      g_logfd = -1;
static void    *g_init_arg;
static pthread_mutex_t g_logmu = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_astra_running = 0;
static pthread_t g_astra_th = 0;
static volatile long g_astra_main_tid = 0;

/* 缓存 WidgetSystem 函数指针，避免辅助线程频繁 dlopen/dlsym 争抢链接器锁 */
static void *(*g_pGetWS)(void) = NULL;
static void (*g_pPress)(void *, uint8_t, uint8_t, const uint64_t *) = NULL;
static void (*g_pRel)(void *, uint8_t, uint8_t, const uint64_t *) = NULL;
static void (*g_pMove)(void *, uint8_t, int16_t, int16_t, const uint64_t *) = NULL;
#ifndef ZVE10_REAL_DEVICE
static void (*g_pUpdateCurTime)(void *) = NULL;
static void (*g_pProcessEvent)(void *) = NULL;
static void (*g_pUpdateFrame)(void *) = NULL;
static void (*g_pNotifyDraw)(void *) = NULL;
#endif
static volatile int g_ws_syms_ready = 0;

/* 拦截 appFw.so 内部两条裁掉输出的日志通道 (dbglog_sink @ 0x02ce5f24, seqlog_send @ 0x02c2af70) */
static volatile int32_t g_appfw_dbglog_budget = 1200;
static volatile int g_appfw_dbglog_muted = 0;
typedef int (*seqlog_send_fn_t)(int level, const char *msg, size_t len);
static seqlog_send_fn_t g_orig_seqlog_send = NULL;

static int g5_consume_dbglog_budget(void)
{
    if (g_appfw_dbglog_muted) return 0;
    for (;;) {
        int32_t cur = __atomic_load_n(&g_appfw_dbglog_budget, __ATOMIC_RELAXED);
        if (cur <= 0) return 0;
        if (__sync_bool_compare_and_swap(&g_appfw_dbglog_budget, cur, cur - 1)) return 1;
    }
}

#ifndef ZVE10_REAL_DEVICE
static void g5_refresh_dbglog_budget(int32_t min_budget)
{
    if (g_appfw_dbglog_muted) return;
    for (;;) {
        int32_t cur = __atomic_load_n(&g_appfw_dbglog_budget, __ATOMIC_RELAXED);
        if (cur >= min_budget) return;
        if (__sync_bool_compare_and_swap(&g_appfw_dbglog_budget, cur, min_budget)) return;
    }
}
#endif

static void g5_sanitize_log_text(char *dst, size_t cap, const char *src, size_t max_len)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    size_t limit = (max_len < cap - 1) ? max_len : (cap - 1);
    while (i < limit && src[i] != '\0') {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c == '\r' || c == '\n' || c == '\t') ? ' ' : ((c >= 0x20 && c < 0x7f) ? (char)c : '?');
        i++;
    }
    dst[i] = '\0';
}

/* 编译期日志探针总开关：1=启用 CamUserIf/VDF/DMM/INFRA_WRAPPER 诊断日志（默认开启以采集真机反馈），0=静默发布版 */
#ifndef ASTRA_ENABLE_IPC_PROBE
#define ASTRA_ENABLE_IPC_PROBE 1
#endif

#if ASTRA_ENABLE_IPC_PROBE
static volatile uint32_t g_infra_wrapper_diag_cnt = 0;
#endif

static int g5_is_noisy_seqlog(const char *s)
{
    if (strstr(s, "[INFRA_WRAPPER]") != NULL) {
#if ASTRA_ENABLE_IPC_PROBE
        if (strstr(s, "ERR") != NULL || strstr(s, "err") != NULL ||
            strstr(s, "FAIL") != NULL || strstr(s, "fail") != NULL ||
            strstr(s, " NG") != NULL || strstr(s, "[NG]") != NULL ||
            strstr(s, ":NG") != NULL || strstr(s, "=NG") != NULL ||
            strstr(s, "(NG)") != NULL || strstr(s, "TIMEOUT") != NULL ||
            strstr(s, "timeout") != NULL || strstr(s, "HIST") != NULL ||
            strstr(s, "hist") != NULL || strstr(s, "VDF") != NULL ||
            strstr(s, "vdf") != NULL || strstr(s, "GAIN") != NULL ||
            strstr(s, "FNO") != NULL || strstr(s, "SHUT") != NULL ||
            strstr(s, "ISO") != NULL || strstr(s, "LENS") != NULL ||
            strstr(s, "0x2014") != NULL || strstr(s, "0x2023") != NULL ||
            strstr(s, "0x2040") != NULL || strstr(s, "0x0204") != NULL) {
            if (__sync_add_and_fetch(&g_infra_wrapper_diag_cnt, 1u) <= 120u) {
                return 0; /* 放行高价值诊断日志至 APPFW_SEQ */
            }
        }
#endif
        return 1;
    }
    return (strncmp(s, "fps=", 4) == 0 ||
            strstr(s, "dfs_factor") != NULL ||
            strstr(s, "power_save") != NULL ||
            strstr(s, "SEQUENCE FATAL ERROR") != NULL ||
            strstr(s, "sequence_set_power_save") != NULL ||
            strstr(s, "sequence_power_save") != NULL);
}

static pthread_key_t  g_g5log_reent_key;
static pthread_once_t g_g5log_reent_once = PTHREAD_ONCE_INIT;
static volatile int   g_g5log_reent_ready = 0;

static void g5_log_reent_init(void)
{
    if (pthread_key_create(&g_g5log_reent_key, NULL) == 0) {
        __atomic_store_n(&g_g5log_reent_ready, 1, __ATOMIC_RELEASE);
    }
}

static int g5_log_reent_enter(void)
{
    pthread_once(&g_g5log_reent_once, g5_log_reent_init);
    if (!__atomic_load_n(&g_g5log_reent_ready, __ATOMIC_ACQUIRE)) return 1;
    if (pthread_getspecific(g_g5log_reent_key) != NULL) return 0;
    (void)pthread_setspecific(g_g5log_reent_key, (void *)(uintptr_t)1u);
    return 1;
}

static void g5_log_reent_leave(void)
{
    if (__atomic_load_n(&g_g5log_reent_ready, __ATOMIC_ACQUIRE)) {
        (void)pthread_setspecific(g_g5log_reent_key, NULL);
    }
}

/* 两条输出通道分别计数，不将相同断言的两种输出累加为故障次数。 */
static volatile uint32_t g5_look_lines[2][2];
static volatile uint32_t g5_lens_pos_failures;

static int g5_sample_appfw_line(const char *line, unsigned channel)
{
    unsigned kind;
    if (strcmp(line, "assert at cons/view_model_translator.cpp:25152") == 0) {
        kind = 0;
    } else if (strncmp(line, "function:void translator_creative_look::translate(",
                       sizeof("function:void translator_creative_look::translate(") - 1u) == 0) {
        kind = 1;
    } else {
        if (channel == 1u && strstr(line, "Failure PID_GET_LENS_POS_INFO")) {
            uint32_t n = __sync_add_and_fetch(&g5_lens_pos_failures, 1u);
            if (n <= 4u || n % 64u == 0u)
                logf_("G5_LENS_POS: failures=%u ui_ready=%u", n,
                      __atomic_load_n(&g_ui_ready_pcm_ok, __ATOMIC_ACQUIRE));
        }
        return 1;
    }
    uint32_t count = __sync_add_and_fetch(&g5_look_lines[channel][kind], 1u);
    if (kind == 0u && count % 64u == 0u)
        logf_("G5_LOOK_ASSERT: channel=%s lines=%u", channel ? "SEQ" : "DBG", count);
    return count <= 4u || count % 64u == 0u;
}

static void g5_hook_appfw_dbglog(const char *fmt, void *const *va_ap_ptr)
{
    if (!fmt || !va_ap_ptr || !g5_log_reent_enter()) return;
    if (g_appfw_dbglog_muted || __atomic_load_n(&g_appfw_dbglog_budget, __ATOMIC_RELAXED) <= 0) {
        g5_log_reent_leave();
        return;
    }
    _Static_assert(sizeof(va_list) == sizeof(void *), "ARM32 va_list layout mismatch");
    va_list ap;
    memcpy(&ap, va_ap_ptr, sizeof(ap));
    char raw[192];
    int n = vsnprintf(raw, sizeof(raw), fmt, ap);
    if (n > 0) {
        char clean[192];
        g5_sanitize_log_text(clean, sizeof(clean), raw, sizeof(clean) - 1);
        if (clean[0] != '\0' && g5_sample_appfw_line(clean, 0u) && g5_consume_dbglog_budget()) {
            logf_("APPFW_DBG: %s", clean);
        }
    }
    g5_log_reent_leave();
}

static volatile int g_appfw_seqlog_saw_suppression_none = 0;

static int g5_hook_appfw_seqlog(int level, const char *msg, size_t len)
{
    if (level == 2 && msg != NULL && len > 0) {
        char clean[208];
        g5_sanitize_log_text(clean, sizeof(clean), msg, len);
        if (strstr(clean, "event suppression none") != NULL) {
            __atomic_store_n(&g_appfw_seqlog_saw_suppression_none, 1, __ATOMIC_RELEASE);
        }
        if (clean[0] != '\0' && !g5_is_noisy_seqlog(clean) && g5_log_reent_enter()) {
            if (!g_appfw_dbglog_muted && g5_sample_appfw_line(clean, 1u) && g5_consume_dbglog_budget()) {
                logf_("APPFW_SEQ: %s", clean);
            }
            g5_log_reent_leave();
        }
    }
    if (g_orig_seqlog_send) {
        return g_orig_seqlog_send(level, msg, len);
    }
    return 0;
}

/* 拦截 appFw.so model_future::get() (0x25c9590..0x25c97a0) 中的无限条件等待，防止四代宿主缺失异步应答时主 UI 线程死锁 */
static uintptr_t g_appfw_base = 0;
typedef void (*cond_wait_fn_t)(void *cv, void *lk);
static cond_wait_fn_t g_orig_cond_wait = NULL;
static volatile uint32_t g_model_wait_hit = 0;
static volatile uint32_t g_model_wait_timeout = 0;

static uint64_t astra_monotonic_ms(void)
{
    struct timespec mt;
    if (clock_gettime(CLOCK_MONOTONIC, &mt) == 0) {
        return (uint64_t)mt.tv_sec * 1000ULL + (uint64_t)(mt.tv_nsec / 1000000L);
    }
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static int astra_cond_timedwait_slice(pthread_cond_t *cond, pthread_mutex_t *mtx, uint64_t slice_ms)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        ts.tv_sec = time(NULL);
        ts.tv_nsec = 0;
    }
    uint64_t add_ns = (uint64_t)ts.tv_nsec + slice_ms * 1000000ULL;
    ts.tv_sec += (time_t)(add_ns / 1000000000ULL);
    ts.tv_nsec = (long)(add_ns % 1000000000ULL);
    return pthread_cond_timedwait(cond, mtx, &ts);
}

static inline void g4media_mpr_inflight_snapshot(uint32_t *out_op, long *out_tid, uint64_t *out_since_ms);
static inline const char *g4media_mpr_op_name(uint32_t op_id);
static void logf_flush_sync(void);

static inline int g5_is_shutdown_seq_cond_wait_off(uintptr_t off)
{
    /* 0x02b1432a: sequence_wait_complete_all_sequences::run (blx 0x2ba1798 -> lr=0x02b1436e)
     * 0x02b144a6: sequence_wait_network_connection_stop::run (blx 0x2ba1798 -> lr=0x02b144ea) */
    return ((off >= 0x2b14358u && off <= 0x2b14378u) ||
            (off >= 0x2b144d4u && off <= 0x2b144f4u)) ? 1 : 0;
}

static void astra_cond_wait_hook(void *cv, void *lk) {
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uintptr_t off = (g_appfw_base != 0 && lr >= g_appfw_base) ? (lr - g_appfw_base) : 0;
    if (g_appfw_base != 0 && cv != NULL && lk != NULL) {
        int is_future_wait = (off >= 0x25c9590u && off <= 0x25c97a0u) ||
                             (off >= 0x25c934cu && off <= 0x25c9358u);
        int is_commit_wait = (off >= 0x277b808u && off <= 0x277b8e0u);
        int is_shutdown_seq_wait = g5_is_shutdown_seq_cond_wait_off(off);
        int is_model_lock_wait = (off >= 0x25c98e0u && off <= 0x25c9910u) ||
                                 (off >= 0x25c9490u && off <= 0x25c94a4u);
        if (is_model_lock_wait) {
            pthread_cond_t *cond = (pthread_cond_t *)cv;
            pthread_mutex_t *mtx = *(pthread_mutex_t **)lk;
            if (mtx != NULL) {
                uint64_t t_start = astra_monotonic_ms();
                uint64_t next_log_ms = 3000ULL;
                uint32_t slice = 0u;
                for (;;) {
                    int rc = astra_cond_timedwait_slice(cond, mtx, 250ULL);
                    if (rc == ETIMEDOUT) {
                        uint64_t now_ms = astra_monotonic_ms();
                        uint64_t elapsed = (now_ms >= t_start) ? (now_ms - t_start) : 0ULL;
                        if (elapsed >= next_log_ms) {
                            slice++;
                            if (slice <= 5u || (slice % 5u) == 0u) {
                                uint32_t mpr_op = 0u;
                                long mpr_tid = 0L;
                                uint64_t mpr_since = 0ULL;
                                g4media_mpr_inflight_snapshot(&mpr_op, &mpr_tid, &mpr_since);
                                uint64_t mpr_held = (mpr_op != 0u && now_ms >= mpr_since) ? (now_ms - mpr_since) : 0ULL;
                                logf_("PATCH: MODEL_LOCK_WAIT_SLOW tid=%ld off=0x%lx waited=%llus cv=%p mtx=%p mpr_inflight=%s(tid=%ld,held=%llums)",
                                      (long)syscall(SYS_gettid), (unsigned long)off,
                                      (unsigned long long)(elapsed / 1000ULL), cv, (void *)mtx,
                                      g4media_mpr_op_name(mpr_op), mpr_tid, (unsigned long long)mpr_held);
                                if (slice == 1u) {
                                    logf_flush_sync();
                                }
                            }
                            next_log_ms = elapsed + 3000ULL;
                        }
                        continue;
                    }
                    return;
                }
            }
        }
        if (is_future_wait || is_commit_wait || is_shutdown_seq_wait) {
            pthread_cond_t *cond = (pthread_cond_t *)cv;
            pthread_mutex_t *mtx = *(pthread_mutex_t **)lk;
            if (mtx != NULL) {
                const char *tag = is_shutdown_seq_wait
                                      ? "shutdown_sequence_wait"
                                      : (is_commit_wait ? "model_setting_value::commit" : "model_future::get");
                uint32_t hit = __sync_add_and_fetch(&g_model_wait_hit, 1);
                if (is_shutdown_seq_wait || hit <= 20 || (hit % 50) == 0) {
                    logf_("PATCH: %s cond_wait 超时保护 #%u (offset=0x%lx cv=%p mtx=%p)",
                          tag, hit, (unsigned long)off, cv, (void *)mtx);
                }
                /* 以单调时钟 CLOCK_MONOTONIC + 250ms 切片累计超时，彻底免疫菜单调表/RTC 跳变引发的假超时拆栈；
                 * 关机屏障保留 2500ms 预算覆盖正常 ~1.4s BLE 卸载，防止唤醒后连拍残留挂起序列永久卡死 0x01000082 */
                uint64_t budget_ms = is_shutdown_seq_wait
                                         ? 2500ULL
                                         : (is_commit_wait ? 3000ULL : (uint64_t)g4astra_cfg_get_model_wait_ms());
                uint64_t t_start = astra_monotonic_ms();
                uint64_t elapsed = 0ULL;
                int rc = 0;
                for (;;) {
                    uint64_t now_ms = astra_monotonic_ms();
                    elapsed = (now_ms >= t_start) ? (now_ms - t_start) : 0ULL;
                    if (elapsed >= budget_ms) {
                        rc = ETIMEDOUT;
                        break;
                    }
                    uint64_t rem = budget_ms - elapsed;
                    uint64_t slice_ms = (rem < 250ULL) ? rem : 250ULL;
                    rc = astra_cond_timedwait_slice(cond, mtx, slice_ms);
                    if (rc != ETIMEDOUT) {
                        break;
                    }
                }
                if (rc == ETIMEDOUT) {
                    if (is_commit_wait && g_appfw_base != 0u) {
                        /* 仍在锁内时清零 wait_flag (+0x07a41e4e)，使 while(wait_flag) 循环退出 */
                        *(volatile uint8_t *)(g_appfw_base + 0x07a41e4eu) = 0;
                    }
                    uint32_t mpr_op = 0u;
                    long mpr_tid = 0L;
                    uint64_t mpr_since = 0ULL;
                    g4media_mpr_inflight_snapshot(&mpr_op, &mpr_tid, &mpr_since);
                    uint64_t now_after = astra_monotonic_ms();
                    uint64_t mpr_held = (mpr_op != 0u && now_after >= mpr_since) ? (now_after - mpr_since) : 0ULL;
                    uint32_t to = __sync_add_and_fetch(&g_model_wait_timeout, 1);
                    if (to <= 30 || (to % 50) == 0) {
                        logf_("PATCH: %s cond_wait 超时放行! #%u (tid=%ld elapsed=%llums offset=0x%lx rc=%d cv=%p mtx=%p mpr_inflight=%s(tid=%ld,held=%llums))",
                              tag, to, (long)syscall(SYS_gettid), (unsigned long long)elapsed,
                              (unsigned long)off, rc, cv, (void *)mtx,
                              g4media_mpr_op_name(mpr_op), mpr_tid, (unsigned long long)mpr_held);
                    }
                } else if (rc != 0) {
                    logf_("PATCH: %s cond_wait 异常返回 rc=%d (offset=0x%lx)",
                          tag, rc, (unsigned long)off);
                }
                return;
            }
        }
    }
    if (g_orig_cond_wait) {
        g_orig_cond_wait(cv, lk);
        return;
    }
    if (cv != NULL && lk != NULL && *(pthread_mutex_t **)lk != NULL) {
        pthread_cond_wait((pthread_cond_t *)cv, *(pthread_mutex_t **)lk);
    }
}

static volatile uint32_t g_ob5_mmap_fail_cnt = 0;

static unsigned long parse_hex_until(const char **pp, char stop) {
    unsigned long v = 0;
    const char *p = *pp;
    while (*p && *p != stop) {
        char ch = *p++;
        unsigned d = (ch >= '0' && ch <= '9') ? (unsigned)(ch - '0')
                   : (ch >= 'a' && ch <= 'f') ? (unsigned)(ch - 'a' + 10)
                   : (ch >= 'A' && ch <= 'F') ? (unsigned)(ch - 'A' + 10) : 16u;
        if (d >= 16u) return 0;
        v = (v << 4) | d;
    }
    *pp = p;
    return v;
}

/* 诊断 ENOMEM 时打印关键进程内存/限制/大段 VMA 状态（仅首次触发输出，避免刷屏） */
static void dump_mem_diagnostics_once(void) {
    FILE *fp = fopen("/proc/meminfo", "r");
    char line[256];
    if (fp) {
        logf_("=== /proc/meminfo (top 8) ===");
        for (int n = 0; n < 8 && fgets(line, sizeof(line), fp); n++) {
            size_t l = strlen(line);
            if (l > 0 && line[l - 1] == '\n') line[l - 1] = '\0';
            logf_("  %s", line);
        }
        fclose(fp);
    }
    fp = fopen("/proc/self/status", "r");
    if (fp) {
        logf_("=== /proc/self/status (Vm/Threads) ===");
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "Vm", 2) == 0 || strncmp(line, "Threads:", 8) == 0) {
                size_t l = strlen(line);
                if (l > 0 && line[l - 1] == '\n') line[l - 1] = '\0';
                logf_("  %s", line);
            }
        }
        fclose(fp);
    }
    fp = fopen("/proc/self/limits", "r");
    if (fp) {
        logf_("=== /proc/self/limits ===");
        while (fgets(line, sizeof(line), fp)) {
            if (strstr(line, "Max address space") || strstr(line, "Max data size") || strstr(line, "Max locked memory")) {
                size_t l = strlen(line);
                if (l > 0 && line[l - 1] == '\n') line[l - 1] = '\0';
                logf_("  %s", line);
            }
        }
        fclose(fp);
    }
    fp = fopen("/proc/self/maps", "r");
    if (fp) {
        uint32_t vma_cnt = 0;
        logf_("=== /proc/self/maps (size >= 4MB) ===");
        while (fgets(line, sizeof(line), fp)) {
            vma_cnt++;
            const char *p = line;
            unsigned long s = parse_hex_until(&p, '-');
            unsigned long e = (*p == '-') ? (p++, parse_hex_until(&p, ' ')) : 0;
            if (e > s && (e - s) >= (4u * 1024u * 1024u)) {
                size_t l = strlen(line);
                if (l > 0 && line[l - 1] == '\n') line[l - 1] = '\0';
                logf_("  [%lu MB] %s", (unsigned long)((e - s) >> 20), line);
            }
        }
        logf_("  total_vma=%u", vma_cnt);
        fclose(fp);
    }
}

#define G4HOST_TARGET_QEMU_PHASE_DBG
#include "g4host_target_qemu.h"
#undef G4HOST_TARGET_QEMU_PHASE_DBG

/* 接管 libOb5.so GOT[mmap]：修复 flags=0x18002 失败，失败时探测内存状态并尝试匿名页兜底预读 */
static void *g5_hook_ob5_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
#ifdef ZVE10_USB_SANDBOX
    if (fd >= 0) {
        char mpath[128] = {0};
        char lnk[48];
        snprintf(lnk, sizeof lnk, "/proc/self/fd/%d", fd);
        ssize_t n = readlink(lnk, mpath, sizeof(mpath) - 1);
        if (n > 0) mpath[n] = '\0';
        if (strncmp(mpath, "/dev/", 5) == 0) {
            logf_("SB_MMAP -> addr=%p len=0x%lx prot=0x%x flags=0x%x fd=%d(%s) off=0x%lx",
                  addr, (unsigned long)length, prot, flags, fd, mpath, (unsigned long)offset);
        }
    }
#endif
    void *ret = mmap(addr, length, prot, flags, fd, offset);
    if (ret != MAP_FAILED) {
#ifdef ZVE10_USB_SANDBOX
        if (fd >= 0) {
            char mpath[128] = {0};
            char lnk[48];
            snprintf(lnk, sizeof lnk, "/proc/self/fd/%d", fd);
            ssize_t n = readlink(lnk, mpath, sizeof(mpath) - 1);
            if (n > 0) mpath[n] = '\0';
            if (strncmp(mpath, "/dev/", 5) == 0) {
                logf_("SB_MMAP <- ret=%p", ret);
            }
        }
#endif
        return ret;
    }
    int err1 = errno;
    char pathbuf[256];
    pathbuf[0] = '\0';
    if (fd >= 0) {
        char linkp[64];
        snprintf(linkp, sizeof(linkp), "/proc/self/fd/%d", fd);
        ssize_t rlen = readlink(linkp, pathbuf, sizeof(pathbuf) - 1);
        if (rlen >= 0) {
            pathbuf[rlen] = '\0';
        }
    }
    uint32_t fc = __sync_add_and_fetch(&g_ob5_mmap_fail_cnt, 1);
    int retry_flags = flags & ~0x18000; /* 剥离 MAP_POPULATE | MAP_NONBLOCK 后重试 */
    if (retry_flags != flags) {
        void *ret2 = mmap(addr, length, prot, retry_flags, fd, offset);
        if (ret2 != MAP_FAILED) {
            if (fc <= 20 || (fc % 50) == 0) {
                logf_("PATCH: G5_OB5_MMAP 清除 0x18000 重试成功 #%u: len=%lu flags=0x%x->0x%x fd=%d(%s) off=%ld -> %p",
                      fc, (unsigned long)length, flags, retry_flags, fd, pathbuf, (long)offset, ret2);
            }
            return ret2;
        }
        err1 = errno;
    }
    if (fc == 1) {
        logf_("PATCH: G5_OB5_MMAP 失败 #%u: addr=%p len=%lu prot=0x%x flags=0x%x fd=%d(%s) off=%ld errno=%d",
              fc, addr, (unsigned long)length, prot, flags, fd, pathbuf, (long)offset, err1);
        dump_mem_diagnostics_once();
    } else if (fc <= 20 || (fc % 50) == 0) {
        logf_("PATCH: G5_OB5_MMAP 失败 #%u: addr=%p len=%lu prot=0x%x flags=0x%x fd=%d(%s) off=%ld errno=%d",
              fc, addr, (unsigned long)length, prot, flags, fd, pathbuf, (long)offset, err1);
    }

    /* 若文件映射受限于 ramfs/flags，尝试匿名内存+pread 读取文件完整内容 */
    if (fd >= 0 && length > 0 && prot == PROT_READ) {
        void *anon = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (anon != MAP_FAILED) {
            size_t done = 0;
            uint8_t *dst = (uint8_t *)anon;
            while (done < length) {
                ssize_t n = pread(fd, dst + done, length - done, offset + (off_t)done);
                if (n <= 0) break;
                done += (size_t)n;
            }
            mprotect(anon, length, PROT_READ);
            logf_("PATCH: G5_OB5_MMAP 匿名页+pread 兜底成功 #%u: %s len=%lu read=%lu -> %p",
                  fc, pathbuf, (unsigned long)length, (unsigned long)done, anon);
            return anon;
        }
        if (fc <= 5) {
            logf_("PATCH: G5_OB5_MMAP 匿名兜底同样失败 #%u: errno=%d", fc, errno);
        }
    }

    /* libOb5+0x1a48ee 仅判 NULL 未判 -1；映射失败时返回 NULL 使其走干净失败分支而不崩溃 */
    errno = err1;
    return NULL;
}

typedef int (*osal_snd_sync_direct_fn_t)(uint32_t qid, void *msg);
typedef int (*grm_check_update_fn_t)(void);
typedef void (*draw_fb_fn_t)(void *ge);

static osal_snd_sync_direct_fn_t g_orig_osal_snd_sync_direct = NULL;
static grm_check_update_fn_t g_orig_grm_check_update = NULL;
static draw_fb_fn_t g_orig_draw_framebuffer = NULL;

static volatile uint32_t g_sync_rpc_cnt = 0;
static volatile uint32_t g_sync_time_fix_cnt = 0;
static volatile uint32_t g_sync_time_fast_cnt = 0;
static volatile uint32_t g_grm_chk_cnt = 0;
static volatile uint32_t g_draw_fb_cnt = 0;
static volatile int g_sync_time_mode = 0; /* 0=待校准, 1=校准中, 2=已校准单调偏移, 3=纯用户态回退 */
static int64_t g_sync_time_mono_offset_us = 0;

static inline uint64_t g5_monotonic_us_fast(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
    }
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
}

/* 统一 GOT 槽位改写辅助，避免多处重复 mprotect/log 样板代码 */
static void hook_got_slot(uintptr_t fbase, uintptr_t got_off, void *new_fn, const char *label) {
    uintptr_t slot = fbase + got_off;
    uintptr_t page = slot & ~(uintptr_t)0xfffu;
    if (mprotect((void *)page, 4096, PROT_READ | PROT_WRITE) != 0) {
        logf_("PATCH: mprotect %s (0x%lx) 失败 errno=%d", label, (unsigned long)slot, errno);
        return;
    }
    void *prev = *(void **)slot;
    *(void **)slot = new_fn;
    logf_("PATCH: 成功 Hook %s (0x%lx prev=%p) -> %p", label, (unsigned long)slot, prev, new_fn);
}

/* 防线 1：内联 Patch ADF 错误翻译总入口，静默返回 0 并阻断 ADF Error 打印 (4字节) */
static void patch_adf_error_translator(uintptr_t app_base) {
    uintptr_t target = app_base + 0x02b22290u;
    uintptr_t page = target & ~0xfffu;
    if (mprotect((void *)page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        static const uint8_t noop_ret0[4] = { 0x00, 0x20, 0x70, 0x47 }; /* movs r0, #0; bx lr */
        memcpy((void *)target, noop_ret0, sizeof(noop_ret0));
        __builtin___clear_cache((char *)target, (char *)target + 4);
        logf_("PATCH: 成功 Inline Patch ADF error translator (0x%lx -> ret 0)", (unsigned long)target);
    } else {
        logf_("PATCH: mprotect 失败 ADF error translator (0x%lx) errno=%d", (unsigned long)target, errno);
    }
}

/* 保留五代原生系统音频通路 0202 (app_base + 0x02b15842 -> 0x02b28554)，不再误作 ADF 查询旁路 */
static void log_keep_native_audio_path_0202(uintptr_t app_base) {
    uintptr_t target = app_base + 0x02b15842u;
    logf_("G5_AUDIO: keep native system audio path 0202 at 0x%lx", (unsigned long)target);
}

/* 防线 3：appFw.so GOT[adf_ext_type] 槽位安全归零 (偏移 0x0377b5d8) */
static int stub_adf_ext_type(const void *in, void *out) {
    (void)in;
    if (out) memset(out, 0, 64);
    return 0;
}

/* 消除 [REMOTE][DISP_MODE_OPTION] ERROR(00000267/00000268) 日志告警（仅旁路错误打印分支，保留有效 option 掩码置位） */
static void patch_disp_mode_option_log(uintptr_t app_base) {
    uintptr_t target = app_base + 0x011f5434u;
    static const uint8_t exp_err_blk[2] = { 0x13u, 0x48u }; /* ldr r0, [pc, #0x4c] */
    if (memcmp((const void *)target, exp_err_blk, sizeof(exp_err_blk)) != 0) {
        logf_("PATCH: DISP_MODE_OPTION 错误分支签名不匹配 (0x%lx)，跳过 patch", (unsigned long)target);
        return;
    }
    uintptr_t page = target & ~0xfffu;
    if (mprotect((void *)page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        static const uint8_t jmp_code[2] = { 0x0eu, 0xe0u }; /* b.n 0x11f5454 */
        memcpy((void *)target, jmp_code, sizeof(jmp_code));
        __builtin___clear_cache((char *)target, (char *)target + 2);
        logf_("PATCH: 成功 Inline Patch DISP_MODE_OPTION log bypass (0x%lx)", (unsigned long)target);
    } else {
        logf_("PATCH: mprotect 失败 DISP_MODE_OPTION log bypass (0x%lx) errno=%d", (unsigned long)target, errno);
    }
}

/* 修复 model::get_model_name(char (&)[16]) (appFw.so+0x025fa96c, model_setting_value.cpp:426) 断言与 "ERROR" 路径：
 * 真机 BKID 0x003e0005 若无 '-' 或返回值不符五代长度期望，原实现会睡眠 100ms 并回写 "ERROR"，导致 check_ext_mr 访问 A:/SONY/SETTING/ERROR/CAMPR0xN.DAT */
static void g5_hook_get_model_name(char *out) {
    if (!out) return;
    memset(out, 0, 16u);

    typedef int (*bk_read_fn_t)(uint32_t id, void *buf);
    static bk_read_fn_t s_bk_read = NULL;
    if (!s_bk_read) {
        s_bk_read = (bk_read_fn_t)dlsym(RTLD_DEFAULT, "Backup_read");
    }

    char raw[32];
    memset(raw, 0, sizeof(raw));
    int bk_rc = s_bk_read ? s_bk_read(0x003e0005u, raw) : -1;
    raw[sizeof(raw) - 1u] = '\0';

    size_t rlen = strnlen(raw, sizeof(raw) - 1u);
    if (rlen > 0u && raw[rlen - 1u] == 'K') {
        raw[rlen - 1u] = '\0';
    }

    const char *dash = strchr(raw, '-');
    int used_fallback = 0;
    if (dash != NULL) {
        const char *cand = dash + 1;
        size_t clen = strnlen(cand, 15u);
        if (clen >= 1u && clen <= 8u) {
            memcpy(out, cand, clen);
            out[clen] = '\0';
        } else {
            memcpy(out, "E10", 4u);
            used_fallback = 1;
        }
    } else {
        memcpy(out, "E10", 4u);
        used_fallback = 1;
    }

    static volatile uint32_t s_model_name_cnt = 0;
    uint32_t mc = __sync_add_and_fetch(&s_model_name_cnt, 1u);
    if (mc <= 4u) {
        char raw_clean[32];
        g5_sanitize_log_text(raw_clean, sizeof(raw_clean), raw, sizeof(raw) - 1u);
        logf_("PATCH: model::get_model_name #%u -> '%s' (bk_rc=%d raw='%s' fallback=%d)",
              mc, out, bk_rc, raw_clean, used_fallback);
    }
}

static void patch_get_model_name(uintptr_t app_base) {
    uintptr_t target = app_base + 0x025fa96cu;
    static const uint8_t exp_pro[8] = {
        0x2du, 0xe9u, 0xf0u, 0x43u, 0x87u, 0xb0u, 0x00u, 0xafu
    };
    if (memcmp((const void *)target, exp_pro, sizeof(exp_pro)) != 0) {
        logf_("PATCH: model::get_model_name 前言签名不匹配 (0x%lx)，跳过 hook", (unsigned long)target);
        return;
    }
    void *orig = make_thumb_trampoline_8(target, (void *)g5_hook_get_model_name, "appFw:model::get_model_name");
    if (orig != NULL) {
        logf_("PATCH: 成功 Hook model::get_model_name (0x%lx) -> 消除 model_setting_value.cpp:426 断言",
              (unsigned long)target);
    }
}

/* 开机强制落入拍照模式 STILL_P 改成一次性/崩溃恢复门控 (I2)：运行期放行 Movie/S&Q 切换 */
static int g4backup_hook_nread(uint32_t id, void *buf, uint32_t size);
static volatile int g_boot_prev_fails = 0;

static inline uint32_t g5_eval_bkid_02cf1111(int rc, uint8_t raw, uint32_t call_idx,
                                             int prev_fails, int boot_still_guard,
                                             int *out_clamped)
{
    int clamped = 0;
    uint32_t val;
    if (rc < 0 || raw == 0xffu || raw >= 32u) {
        val = 0u; /* EXPOSURE_MODE_STILL_P -> system_mode = 2 (STILL) */
        clamped = 1;
    } else if (raw >= 12u) {
        if (call_idx == 1u && (prev_fails > 0 || boot_still_guard != 0)) {
            val = 0u;
            clamped = 1;
        } else {
            val = (uint32_t)raw;
        }
    } else {
        val = (uint32_t)raw;
    }
    if (out_clamped) {
        *out_clamped = clamped;
    }
    return val;
}

static void g5_hook_read_bkid_02cf1111(uint32_t *out) {
    if (!out) return;
    static volatile uint32_t s_cnt = 0;
    uint32_t c = __sync_add_and_fetch(&s_cnt, 1u);
    uint8_t raw = 0u;
    int rc = g4backup_hook_nread(0x02cf1111u, &raw, 1u);
    int prev_fails = __atomic_load_n(&g_boot_prev_fails, __ATOMIC_ACQUIRE);
    int guard = g4astra_cfg_get_boot_still_guard();
    int clamped = 0;
    uint32_t val = g5_eval_bkid_02cf1111(rc, raw, c, prev_fails, guard, &clamped);
    *out = val;

    if (c <= 8u || clamped) {
        logf_("PATCH: boot_still BKID 0x02cf1111 #%u: rc=%d raw=%u -> out=%u (clamped=%d prev_fails=%d guard=%d, no NVRAM write)",
              c, rc, (unsigned)raw, val, clamped, prev_fails, guard);
    }
}

static void patch_boot_still_exposure_mode(uintptr_t app_base) {
    uintptr_t target = app_base + 0x02bc4fc4u;
    static const uint8_t exp_pro[8] = {
        0x90u, 0xb5u, 0x83u, 0xb0u, 0x00u, 0xafu, 0x07u, 0xf1u
    };
    if (memcmp((const void *)target, exp_pro, sizeof(exp_pro)) != 0) {
        logf_("PATCH: read_bkid_02cf1111 (0x%lx) 前言签名不匹配，跳过 boot_still patch",
              (unsigned long)target);
    } else {
        /* 严禁使用 make_thumb_trampoline_8 (+6 处为 4B add.w 指令)；本函数仅调 Backup_nread 并写 *out，直接绝对跳转替换 */
        patch_thumb_jump((void *)(target + 1u), (void *)g5_hook_read_bkid_02cf1111, "appFw:read_bkid_02cf1111");
        logf_("PATCH: 成功 Hook read_bkid_02cf1111 (0x%lx) -> 开机内存钳位 STILL_P(0)，不回写 NVRAM",
              (unsigned long)target);
    }

    /* 强制开机拍照模式直通补丁：将 0x01d6eb5a 的 bl #0x1d6d8b4 (录像) 改为 bl #0x1d6e87e (拍照) */
    if (g4astra_cfg_get_force_photo() == 0 && access("/log/astra/force_photo", F_OK) != 0) {
        logf_("PATCH: 未启用 force_photo，跳过强制拍照");
        return;
    }
    uintptr_t bl_site = app_base + 0x01d6eb5au;
    static const uint8_t exp_bl[4] = { 0xfeu, 0xf7u, 0xabu, 0xfeu };
    static const uint8_t new_bl[4] = { 0xffu, 0xf7u, 0x90u, 0xfeu };
    if (memcmp((const void *)bl_site, exp_bl, sizeof(exp_bl)) == 0) {
        uintptr_t page = bl_site & ~(uintptr_t)4095u;
        if (mprotect((void *)page, 4096u * 2u, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            memcpy((void *)bl_site, new_bl, sizeof(new_bl));
            __builtin___clear_cache((char *)bl_site, (char *)bl_site + 8);
            logf_("PATCH: 强制拍照模式 0x01d6eb5a (bl 0x1d6d8b4 -> 0x1d6e87e) 成功");
        } else {
            logf_("PATCH: 强制拍照模式 0x01d6eb5a mprotect 失败 errno=%d", errno);
        }
    } else {
        const uint8_t *b = (const uint8_t *)bl_site;
        logf_("PATCH: 0x01d6eb5a 字节签名不匹配 (%02x %02x %02x %02x)，跳过强制拍照补丁",
              b[0], b[1], b[2], b[3]);
    }
}

/* 方案 2（文件开关门控）：若存在 /log/astra/lens_menu，则覆写 feature_manager::get_lens_mount() 返回 0 (INTERCHANGEABLE)，
 * 让隐藏的“无镜头释放快门”菜单项解禁；不存在该文件时保持原生 FIXED (1)，避免暴露其余 E 卡口互斥菜单项。 */
#define ASTRA_LENS_MENU_FLAG_PATH "/log/astra/lens_menu"
#define APPFW_OFF_GET_LENS_MOUNT  0x0054e204u

static void patch_lens_mount_menu_flag(uintptr_t app_base)
{
    if (access(ASTRA_LENS_MENU_FLAG_PATH, F_OK) != 0) {
        logf_("PATCH: 未检测到 %s，保持原生 get_lens_mount() (FIXED)", ASTRA_LENS_MENU_FLAG_PATH);
        return;
    }

    uintptr_t target = app_base + APPFW_OFF_GET_LENS_MOUNT;
    static const uint8_t exp_pro[8] = {
        0x04u, 0x4bu, 0x05u, 0x4au, 0x7bu, 0x44u, 0x7au, 0x44u
    };
    if (memcmp((const void *)target, exp_pro, sizeof(exp_pro)) != 0) {
        const uint8_t *b = (const uint8_t *)target;
        logf_("PATCH: get_lens_mount (0x%08x) 前言不匹配 (%02x %02x %02x %02x %02x %02x %02x %02x)，跳过",
              (unsigned)target, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        return;
    }

    uintptr_t page = target & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u * 2u, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        logf_("PATCH: get_lens_mount (0x%08x) mprotect 失败 errno=%d", (unsigned)target, errno);
        return;
    }

    /* Thumb-1 叶子直返：movs r0, #0; bx lr */
    static const uint8_t ret0[4] = { 0x00u, 0x20u, 0x70u, 0x47u };
    memcpy((void *)target, ret0, sizeof(ret0));
    __builtin___clear_cache((char *)target, (char *)target + 8);
    logf_("PATCH: 检测到 %s -> get_lens_mount (0x%08x) 覆写为 0 (TYPE_LENS_MOUNT_INTERCHANGEABLE)",
          ASTRA_LENS_MENU_FLAG_PATH, (unsigned)target);
}

/* 彻底清除 UI 字体乱码：恢复显存行宽 Stride 与字库原生栅格化
 * 严禁调用 set_w(640)/set_h(480)，严禁 Hook 0x02b2757c 与 0x02b274f4 */
static void patch_panel_device_info(uintptr_t app_base)
{
    (void)app_base;
    logf_("PANEL_INFO: 回退面板强行写入，保持五代原生 Stride 以彻底根除字体乱码");
}

/* 通过 dl_iterate_phdr 段缓存解析模块基址 (L8：消除重复 /proc/self/maps 扫描与死代码 install_usb_guard) */
static uintptr_t get_module_base_maps(const char *name)
{
    return g4hook_find_module_base(name);
}

/* =========================================================================
 * 引入 6 个独立的跨代硬件与协议桥接层模块头文件 (A4 已合并 sched 至 input)
 * ========================================================================= */
#include "g4host_bridge_media.h"
#include "g4host_bridge_optics.h"
#include "g4host_bridge_usb.h"
#include "g4host_bridge_isp.h"
#include "g4host_bridge_input.h"
#include "g4host_bridge_custom_menu.h"
#include "g4host_bridge_custom_menu_gl.h"
#include "g4host_bridge_backup.h"
#include "g4host_bridge_menu.h"
#include "g4host_bridge_net.h"
#include "g4host_bridge_wireless.h"
#include "g4host_bridge_pwrsave.h"
#include "g4host_bridge_ui60.h"
#include "g4host_bridge_extras.h"
#include "g4host_bridge_glprobe.h"

static uintptr_t g_astra_menu_app_base = 0u;

static volatile int g_oobe_pcm_logged = 0;
static volatile int g_oobe_scr0039_logged = 0;
static volatile int g_oobe_boot_phase_done = 0;
static volatile int g_oobe_allow_latched = -1;

/* 锁定单次启动周期的 OOBE 决策，防止启动后 +10s SD 卡 astra.ini 热同步中途撕裂正在进行的向导流程 */
static int g5_should_allow_fresh_kv_oobe(void)
{
    if (g4astra_is_safe_mode()) return 0;
    int cached = __atomic_load_n(&g_oobe_allow_latched, __ATOMIC_ACQUIRE);
    if (cached >= 0) {
        return cached;
    }
    int allow = (g4astra_cfg_get_oobe_on_fresh_kv() != 0 &&
                 g4backup_was_store_present_at_boot() == 0) ? 1 : 0;
    int expected = -1;
    if (__atomic_compare_exchange_n(&g_oobe_allow_latched, &expected, allow,
                                    0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return allow;
    }
    return expected;
}

#if defined(ZVE10_REAL_DEVICE) && !defined(ZVE10_USB_SANDBOX)
static int stub_mpr_log_queue_read(void)
{
    /* 模拟调试跟踪日志队列为空，直接返回 -1 (0xffffffff)，调用者 0x7ef3e2 退出当前循环，彻底杜绝 SIGSEGV */
    return -1;
}

static int hook_pthread_create_tracker(pthread_t *thread, const pthread_attr_t *attr,
                                      void *(*start_routine)(void *), void *arg);

static void patch_libmpr_crash_guard(void)
{
    uintptr_t mpr_base = get_module_base_maps("libmpr.so");
    if (!mpr_base) {
        void *sym = dlsym(RTLD_DEFAULT, "Fsys_MovieRecReady");
        if (!sym) sym = dlsym(RTLD_DEFAULT, "Fsys_SetDebug");
        if (sym) {
            Dl_info info;
            if (dladdr(sym, &info) && info.dli_fbase) {
                mpr_base = (uintptr_t)info.dli_fbase;
            }
        }
    }
    if (mpr_base) {
        /* 在 0x007eed8c 安装 Thumb 跳转桩直接返回 -1 */
        patch_thumb_jump((void *)(mpr_base + 0x007eed8cu + 1u), (void *)stub_mpr_log_queue_read, "libmpr:log_queue_read");
        hook_got_slot(mpr_base, 0x00c49994u, (void *)hook_pthread_create_tracker, "libmpr.so GOT[pthread_create]");
        logf_("CRASH_GUARD: 成功安装 libmpr.so 段错误免疫桩与 pthread 追踪 (mpr_base=0x%lx target=0x%lx -> return -1)",
              (unsigned long)mpr_base, (unsigned long)(mpr_base + 0x007eed8cu));
    } else {
        logf_("CRASH_GUARD_WARN: 未能定位 libmpr.so 基址");
    }
}
#else
static int hook_pthread_create_tracker(pthread_t *thread, const pthread_attr_t *attr,
                                      void *(*start_routine)(void *), void *arg);
#endif

/* 线程创建与全量生命周期追踪 (Stage 1 定向抓栈) */
typedef struct {
    void *(*orig_routine)(void *);
    void *orig_arg;
    void *lr;
} thread_wrapper_arg_t;

static void *thread_spawn_wrapper(void *arg)
{
    thread_wrapper_arg_t *w = (thread_wrapper_arg_t *)arg;
    void *(*real_fn)(void *) = w->orig_routine;
    void *real_arg = w->orig_arg;
    void *caller_lr = w->lr;
    free(w);

    long tid = (long)syscall(SYS_gettid);
    logf_("THREAD_SPAWN: tid=%ld entry=%p lr=%p", tid, real_fn, caller_lr);

    return real_fn(real_arg);
}

typedef int (*real_pthread_create_fn_t)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static real_pthread_create_fn_t g_orig_pthread_create = NULL;

static int hook_pthread_create_tracker(pthread_t *thread, const pthread_attr_t *attr,
                                      void *(*start_routine)(void *), void *arg)
{
    void *caller_lr = __builtin_return_address(0);
    if (!g_orig_pthread_create) {
        g_orig_pthread_create = (real_pthread_create_fn_t)dlsym(RTLD_NEXT, "pthread_create");
        if (!g_orig_pthread_create) {
            g_orig_pthread_create = (real_pthread_create_fn_t)dlsym(RTLD_DEFAULT, "pthread_create");
        }
    }
    thread_wrapper_arg_t *w = (thread_wrapper_arg_t *)malloc(sizeof(thread_wrapper_arg_t));
    if (w && g_orig_pthread_create) {
        w->orig_routine = start_routine;
        w->orig_arg = arg;
        w->lr = caller_lr;
        return g_orig_pthread_create(thread, attr, thread_spawn_wrapper, w);
    }
    if (w) free(w);
    return g_orig_pthread_create ? g_orig_pthread_create(thread, attr, start_routine, arg) : -1;
}

/* 拦截 appFw.so GOT[osal_snd_sync_direct]：高频 0x910042 取时初次校准内核时间基后全走用户态直返，消除 ~960/s 内核 UIPC 往返 */
static int g5_hook_osal_snd_sync_direct(uint32_t qid, void *msg) {
    if (qid == 0x910042u && msg != NULL && *(uint32_t *)msg >= 0x20u) {
        int mode = __atomic_load_n(&g_sync_time_mode, __ATOMIC_ACQUIRE);
        if (mode == 2) {
            uint64_t now_us = (uint64_t)((int64_t)g5_monotonic_us_fast() + g_sync_time_mono_offset_us);
            *(int32_t *)((uint8_t *)msg + 0x14) = 0;
            *(uint64_t *)((uint8_t *)msg + 0x18) = now_us;
            __atomic_add_fetch(&g_sync_time_fast_cnt, 1u, __ATOMIC_RELAXED);
            return 0;
        }
        if (mode == 3) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            *(int32_t *)((uint8_t *)msg + 0x14) = 0;
            *(uint64_t *)((uint8_t *)msg + 0x18) = (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
            __atomic_add_fetch(&g_sync_time_fast_cnt, 1u, __ATOMIC_RELAXED);
            return 0;
        }
    }

    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uintptr_t off = (g_appfw_base && lr >= g_appfw_base) ? (lr - g_appfw_base) : lr;
    int rc = g_orig_osal_snd_sync_direct ? g_orig_osal_snd_sync_direct(qid, msg) : -1;

    if (qid == 0x910042u && msg != NULL && *(uint32_t *)msg >= 0x20u) {
        uint64_t ts_val = *(uint64_t *)((uint8_t *)msg + 0x18);
        int inner_rc = *(int32_t *)((uint8_t *)msg + 0x14);
        if (rc == 0 && inner_rc == 0 && ts_val != 0) {
            int expected = 0;
            if (__atomic_compare_exchange_n(&g_sync_time_mode, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                uint64_t mono_us = g5_monotonic_us_fast();
                g_sync_time_mono_offset_us = (int64_t)ts_val - (int64_t)mono_us;
                __atomic_store_n(&g_sync_time_mode, 2, __ATOMIC_RELEASE);
                logf_("PERF: G5_SYNC_TIME 0x910042 已校准内核时间基 (kernel_us=%llu mono_us=%llu off=%lld)，后续走用户态零拷贝直返",
                      (unsigned long long)ts_val, (unsigned long long)mono_us, (long long)g_sync_time_mono_offset_us);
            }
            return 0;
        }
        struct timeval tv;
        gettimeofday(&tv, NULL);
        uint64_t now_us = (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
        *(int32_t *)((uint8_t *)msg + 0x14) = 0;
        *(uint64_t *)((uint8_t *)msg + 0x18) = now_us;
        uint32_t fc = __sync_add_and_fetch(&g_sync_time_fix_cnt, 1);
        if (fc <= 3 || (fc % 200) == 0) {
            logf_("PATCH: G5_SYNC_TIME 0x910042 失效(rc=%d inner=%d ts=%llu)，已注入 us=%llu (#%u off=0x%lx)",
                  rc, inner_rc, (unsigned long long)ts_val, (unsigned long long)now_us, fc, (unsigned long)off);
        }
        if (fc >= 3u) {
            int expected = 0;
            __atomic_compare_exchange_n(&g_sync_time_mode, &expected, 3, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        }
        return 0;
    }

    /* 注：DISP_MODE_OPTION (0x267/0x268) 为内部菜单选项表查找，非 osal_snd_sync_direct RPC，由 patch_disp_mode_option_log 处理 */

    uint32_t c = __sync_add_and_fetch(&g_sync_rpc_cnt, 1);
    if (c <= 20 || (rc != 0 && c <= 60)) {
        uint32_t msz = msg ? *(uint32_t *)msg : 0;
        logf_("G5_SYNC_RPC #%u: qid=0x%08x sz=%u rc=%d (off=0x%lx)", c, qid, msz, rc, (unsigned long)off);
    }
    return rc;
}

/* =========================================================================
 * OSAL IPC 跨代桥接与诊断探针 (0x00030001 / 0x00020002 / 0x0059000e / 0x0061003c)
 * 职责分离：
 *   1. 永久生效协议修复：下行 0x00030001 PID_SET_COLOR_MODE(0x4039) 五代线码转译、
 *      上行 0x00020002 NID_GAIN(0x2040) ISO 索引钳位与 mode_flag 归零（不受探针开关影响）；
 *   2. 诊断探针日志：受 ASTRA_ENABLE_IPC_PROBE 编译开关控制。
 * ========================================================================= */
typedef int (*g5_osal_snd_msg_fn_t)(uint32_t qid, void *msg);
typedef int (*g5_osal_rcv_msg_tmo_fn_t)(uint32_t qid, void **out_msg, int32_t tmo, uintptr_t a3);
typedef uint32_t (*g5_osal_msg_size_fn_t)(const void *msg);
typedef int (*g5_osal_valloc_msg_wait_fn_t)(uint32_t qid, void **out_msg, uint32_t size, uint32_t flag);
typedef int (*g5_osal_free_msg_fn_t)(uint32_t qid, void *msg);

static g5_osal_snd_msg_fn_t         g_probe_osal_snd_msg         = NULL;
static g5_osal_rcv_msg_tmo_fn_t     g_probe_osal_rcv_msg_tmo     = NULL;
static g5_osal_msg_size_fn_t        g_probe_osal_msg_size        = NULL;
static g5_osal_valloc_msg_wait_fn_t g_probe_osal_valloc_msg_wait = NULL;
static g5_osal_free_msg_fn_t        g_probe_osal_free_msg        = NULL;

static pthread_mutex_t g5_cam_tx_hdr_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g5_cam_tx_last_sender = 0u;
static uint8_t  g5_cam_tx_last_hdr[4] = { 0u, 0u, 0u, 0u };
static int      g5_cam_tx_hdr_valid = 0;
static int      g5_inject_cam_pid_u8(uint16_t pid, uint8_t value);
static void     g5_backup_write_cb(uint32_t id, uint16_t size, const uint8_t *data);

static volatile uint32_t g_probe_g5_gain_fix_cnt  = 0;
static uint64_t g_iso_boot_start_ms; /* 在安装消息钩子前初始化 */
static volatile uint32_t g_probe_g5_4074_fix_cnt  = 0;
static volatile uint32_t g_probe_g5_4049_fix_cnt  = 0;
static volatile uint32_t g_probe_g5_204e_fix_cnt  = 0;
static volatile uint32_t g_probe_g5_rxpad_fix_cnt = 0;
static volatile uint32_t g_probe_g5_1006_fix_cnt  = 0;
static volatile uint32_t g_g5_beep_fopen_hit_cnt  = 0;
static volatile uint32_t g_g5_beep_fopen_miss_cnt = 0;
static volatile uint8_t  g_g5_af_beep_prev_state  = 0xffu;
static volatile uint8_t  g_g5_af_beep_native_seen = 0u;
static volatile uint8_t  g_g5_af_beep_synth_active = 0u;
static volatile uint8_t  g_g5_af_beep_wake_reinit = 0u;
static volatile uint32_t g_wbi_suspend_epoch      = 0u;
static volatile uint32_t g_wbi_wake_handled_epoch = 0u;
static volatile uint8_t  g_wbi_shutter_resync_pending = 0u;

static pthread_mutex_t   g_af_beep_mu             = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t    g_af_beep_cv             = PTHREAD_COND_INITIALIZER;
static int               g_af_beep_worker_started = 0;
static pthread_t         g_af_beep_worker_tid;
static volatile uint8_t  g_af_beep_worker_tid_ok  = 0u;
static int               g_af_beep_req_pend       = 0;
static int               g_af_beep_req_act        = 0;
static uint32_t          g_af_beep_req_vol        = 3u;
static int               g_af_beep_req_reinit     = 0;
static uint32_t          g_rec_beep_req_slot      = 0u;
static uint32_t          g_rec_beep_req_age       = 0u;

static volatile uint32_t g_g5_rec_beep_active     = 0u;
static volatile uint64_t g_g5_rec_beep_pending    = 0ULL; /* (arm_ms << 1) | state(1=Start/slot5, 0=Stop/slot6) */

static void *g5_af_beep_worker_thread(void *unused)
{
    (void)unused;
    g_af_beep_worker_tid = pthread_self();
    __atomic_store_n(&g_af_beep_worker_tid_ok, 1u, __ATOMIC_RELEASE);
    for (;;) {
        pthread_mutex_lock(&g_af_beep_mu);
        while (!g_af_beep_req_pend && g_rec_beep_req_slot == 0u) {
            pthread_cond_wait(&g_af_beep_cv, &g_af_beep_mu);
        }
        int do_af           = g_af_beep_req_pend;
        int act             = g_af_beep_req_act;
        uint32_t volume     = g_af_beep_req_vol;
        int wake_vol_reinit = g_af_beep_req_reinit;
        uint32_t rec_slot   = g_rec_beep_req_slot;
        uint32_t rec_age    = g_rec_beep_req_age;
        g_af_beep_req_pend   = 0;
        g_af_beep_req_act    = 0;
        g_af_beep_req_reinit = 0;
        g_rec_beep_req_slot  = 0u;
        g_rec_beep_req_age   = 0u;
        pthread_mutex_unlock(&g_af_beep_mu);

        uintptr_t base = g_appfw_base;
        if (!base) {
            continue;
        }
        if (do_af) {
            __atomic_store_n(&g_g5_af_beep_synth_active, 1u, __ATOMIC_RELEASE);
            uint32_t out_rc = 0u, vol_rc = 0u, route_rc = 0u;
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
            typedef void (*g5_audio_ipc_fn_t)(const uint32_t *in_p, uint32_t *out_p);
            if (act >= 2 || wake_vol_reinit) {
                uint32_t target_vol = (act >= 2 || volume >= 5u) ? 3u : volume;
                uint32_t vol_in[2] = { 4u, target_vol };
                ((g5_audio_ipc_fn_t)(base + 0x02b28735u))(vol_in, &vol_rc);
            }
            /* 四代 ZV-E10 DSP 不支持五代 ADF cmd=0x0103 (0x02b27f99)，下发必触发 3000ms 超时导致开机首声合焦音延迟 3 秒 */
            {
                uint32_t play_in[4] = { 4u, 1u, 0u, 0u };
                ((g5_audio_ipc_fn_t)(base + 0x02b2ca59u))(play_in, &out_rc);
                if (act == 3) {
                    usleep(140000);
                    ((g5_audio_ipc_fn_t)(base + 0x02b2ca59u))(play_in, &out_rc);
                }
            }
#endif
            __atomic_store_n(&g_g5_af_beep_synth_active, 0u, __ATOMIC_RELEASE);

            static volatile uint32_t s_af_play_log_cnt = 0u;
            uint32_t pc = __sync_add_and_fetch(&s_af_play_log_cnt, 1u);
            if (pc <= 16u) {
                logf_("G5_AF_BEEP_PLAY #%u: slot=4 act=%d vol=%u init_rc=%x route_rc=%x rc=0x%x (async)",
                      pc, act, volume, vol_rc, route_rc, out_rc);
            }
        }
        if (rec_slot == 5u || rec_slot == 6u) {
            uint32_t async_rc = 0xffffffffu;
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
            typedef void (*g5_audio_ipc_fn_t)(const uint32_t *in_p, uint32_t *out_p);
            if (*(const volatile uint32_t *)(base + 0x02b2ca58u) == 0xb08cb5b0u) {
                uint32_t play_in[4] = { rec_slot, 1u, 0u, 0u };
                ((g5_audio_ipc_fn_t)(base + 0x02b2ca59u))(play_in, &async_rc);
            }
#endif
            logf_("DG6_REC cue=%u async_rc=%x age=%u", rec_slot, async_rc, rec_age);
        }
    }
    return NULL;
}

static void g5_enqueue_rec_beep_async(uint32_t slot, uint32_t age_ms)
{
    pthread_mutex_lock(&g_af_beep_mu);
    if (!g_af_beep_worker_started) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 64u * 1024u);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_t tid;
        if (pthread_create(&tid, &attr, g5_af_beep_worker_thread, NULL) == 0) {
            g_af_beep_worker_started = 1;
        }
        pthread_attr_destroy(&attr);
    }
    g_rec_beep_req_slot = slot;
    g_rec_beep_req_age  = age_ms;
    pthread_cond_signal(&g_af_beep_cv);
    pthread_mutex_unlock(&g_af_beep_mu);
}

static void g5_rec_beep_on_mpr_event(uint32_t evt_id, uint32_t err_code)
{
    if (err_code != 0u || g4astra_is_safe_mode()) {
        __atomic_store_n(&g_g5_rec_beep_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g5_rec_beep_pending, 0ULL, __ATOMIC_RELEASE);
        return;
    }
    uint32_t new_state = (evt_id == 0x1006u) ? 1u : 0u;
    uint32_t prev = __atomic_exchange_n(&g_g5_rec_beep_active, new_state, __ATOMIC_ACQ_REL);
    if (prev == new_state) {
        return;
    }
    uint64_t now_ms = g5_msec_now();
    if (now_ms == 0ULL) now_ms = 1ULL;
    uint64_t token = (now_ms << 1u) | (uint64_t)new_state;
    __atomic_store_n(&g_g5_rec_beep_pending, token, __ATOMIC_RELEASE);
}

static __attribute__((unused)) void g5_rec_beep_poll_tick(uint64_t now_ms)
{
    uint64_t tok = __atomic_load_n(&g_g5_rec_beep_pending, __ATOMIC_ACQUIRE);
    if (tok == 0ULL) {
        return;
    }
    uint64_t arm_ms = tok >> 1u;
    if (now_ms < arm_ms) {
        return;
    }
    uint64_t age = now_ms - arm_ms;
    if (age < 55ULL) {
        return;
    }
    if (!__atomic_compare_exchange_n(&g_g5_rec_beep_pending, &tok, 0ULL, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return;
    }
    uint32_t state = (uint32_t)(tok & 1ULL);
    uint32_t slot  = 6u - state; /* 1(RecStart)->slot 5, 0(RecStop)->slot 6 */
    uintptr_t base = g_appfw_base;
    if (age > 650ULL || g4astra_is_safe_mode() || base == 0u ||
        __atomic_load_n(&g_g5_rec_beep_active, __ATOMIC_ACQUIRE) != state) {
        logf_("DG6_REC skip slot=%u gate=0 age=%u", slot, (unsigned)age);
        return;
    }
    uint64_t nat_ms = g4isp_get_rec_native_play_ms(slot);
    if (nat_ms != 0ULL && now_ms >= nat_ms && (now_ms - nat_ms) < 1250ULL) {
        logf_("DG6_REC skip slot=%u gate=-2 age=%u", slot, (unsigned)age);
        return;
    }
    uint32_t app_mode    = *(const volatile uint32_t *)(base + 0x0742cc60u);
    uint32_t audio_sig   = *(const volatile uint32_t *)(base + 0x074359ccu);
    uint32_t silent_mode = *(const volatile uint32_t *)(base + 0x07437a70u);
    uint32_t volume      = *(const volatile uint32_t *)(base + 0x07437a94u);
    int vol_persisted = g4backup_has_persisted_key_trylock(0x02cf12c4u);
    uint8_t sig_val = 0u;
    int sig_persisted = 0;
    (void)g4backup_read_effective_bkid_u8(0x02cf1013u, &sig_val, &sig_persisted, 0u);
    int gate = g5_audio_rec_beep_gate(app_mode, audio_sig, silent_mode, volume,
                                      vol_persisted, sig_persisted, sig_val);
    if (gate <= 0) {
        logf_("DG6_REC skip slot=%u gate=%d age=%u", slot, gate, (unsigned)age);
        return;
    }
    g5_enqueue_rec_beep_async(slot, (uint32_t)age);
}

static void g5_enqueue_af_beep_async(int act, uint32_t volume, int wake_vol_reinit)
{
    pthread_mutex_lock(&g_af_beep_mu);
    if (!g_af_beep_worker_started) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 64u * 1024u);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_t tid;
        if (pthread_create(&tid, &attr, g5_af_beep_worker_thread, NULL) == 0) {
            g_af_beep_worker_started = 1;
        }
        pthread_attr_destroy(&attr);
    }
    if (!g_af_beep_req_pend || act >= g_af_beep_req_act) {
        g_af_beep_req_act = act;
    }
    g_af_beep_req_vol = volume;
    if (wake_vol_reinit) {
        g_af_beep_req_reinit = 1;
    }
    g_af_beep_req_pend = 1;
    pthread_cond_signal(&g_af_beep_cv);
    pthread_mutex_unlock(&g_af_beep_mu);
}

static void g5_handle_nid_2006_af_beep(const uint8_t *msg_rw, uint32_t msz)
{
    uintptr_t base = g_appfw_base;
    if (!base || !msg_rw || msz < 0x84u) {
        return;
    }
    uint8_t af_state = msg_rw[8];
    if (af_state > 4u) {
        return;
    }
    /* 非合焦态先清 native_seen，避免 prev==af_state 早退残留旧周期标志 */
    if (af_state != 1u) {
        __atomic_store_n(&g_g5_af_beep_native_seen, 0u, __ATOMIC_RELEASE);
    }
    uint8_t prev = __atomic_exchange_n(&g_g5_af_beep_prev_state, af_state, __ATOMIC_ACQ_REL);
    if (prev == af_state) {
        return;
    }
    uint32_t hold       = *(const volatile uint32_t *)(base + 0x07436474u);
    uint32_t audio_sig  = *(const volatile uint32_t *)(base + 0x074359ccu);
    uint32_t app_mode   = *(const volatile uint32_t *)(base + 0x0742cc60u);
    uint32_t shoot_fam  = *(const volatile uint32_t *)(base + 0x0743bf88u);
    uint32_t focus_mode = *(const volatile uint32_t *)(base + 0x07437a70u);
    uint32_t volume     = *(const volatile uint32_t *)(base + 0x07437a94u);
    uint32_t audio_flag = *(const volatile uint32_t *)(base + 0x07483684u);
    /* A native request suppresses only the current AF cycle. */
    uint8_t native_seen = __atomic_exchange_n(&g_g5_af_beep_native_seen, 0u, __ATOMIC_ACQ_REL);

    static volatile uint32_t s_af_state_log_cnt = 0u;
    uint32_t sc = __sync_add_and_fetch(&s_af_state_log_cnt, 1u);
    if (sc <= 32u) {
        logf_("G5_AF_BEEP_STATE #%u: af=%u hold=%u sig=%u focus=%u vol=%u native=%u",
              sc, (unsigned)af_state, hold, audio_sig, focus_mode, volume, (unsigned)native_seen);
    }

    int vol_need_init = (audio_flag == 1u && g4backup_has_persisted_key_trylock(0x02cf12c4u) == 0) ? 1 : 0;
    int act = g5_audio_af_beep_should_play(af_state, prev, hold, app_mode, shoot_fam,
                                           audio_sig, focus_mode, volume,
                                           vol_need_init, (int)native_seen);
    if (sc <= 32u)
        logf_("G5_AF_DECISION: prev=%u af=%u app=%u fam=%u init=%d act=%d",
              (unsigned)prev, (unsigned)af_state, app_mode, shoot_fam, vol_need_init, act);
    if (act <= 0) {
        return;
    }

    int wake_vol_reinit = (__atomic_exchange_n(&g_g5_af_beep_wake_reinit, 0u, __ATOMIC_ACQ_REL) != 0u) ? 1 : 0;
    g5_enqueue_af_beep_async(act, volume, wake_vol_reinit);
}

static FILE *g5_hook_appfw_fopen(const char *path, const char *mode)
{
    FILE *fp = fopen(path, mode);
    if (fp != NULL) {
        return fp;
    }
    char c1[160], c2[160];
    if (g4media_resolve_beep_sound_path(path, c1, sizeof(c1), c2, sizeof(c2))) {
        fp = fopen(c1, mode);
        if (fp != NULL) {
            uint32_t hc = __sync_add_and_fetch(&g_g5_beep_fopen_hit_cnt, 1u);
            if (hc <= 32u) {
                logf_("G5_BEEP_FOPEN #%u: '%s' -> '%s' (fp=%p)", hc, path, c1, (void *)fp);
            }
            return fp;
        }
        if (c2[0] != '\0') {
            fp = fopen(c2, mode);
            if (fp != NULL) {
                uint32_t hc = __sync_add_and_fetch(&g_g5_beep_fopen_hit_cnt, 1u);
                if (hc <= 32u) {
                    logf_("G5_BEEP_FOPEN #%u: '%s' -> '%s' (fp=%p)", hc, path, c2, (void *)fp);
                }
                return fp;
            }
        }
        uint32_t mc = __sync_add_and_fetch(&g_g5_beep_fopen_miss_cnt, 1u);
        if (mc <= 32u) {
            logf_("G5_BEEP_FOPEN_MISS #%u: '%s' (c1='%s' c2='%s')", mc, path, c1, c2);
        }
    }
    return NULL;
}

#if ASTRA_ENABLE_IPC_PROBE
static volatile uint32_t g_probe_g5_cam_tx_all = 0;
static volatile uint32_t g_probe_g5_cam_tx_exp = 0;
static volatile uint32_t g_probe_g5_vdf_tx_all = 0;
static volatile uint32_t g_probe_g5_vdf_tx_hist = 0;
static volatile uint32_t g_probe_g5_dmm_tx = 0;
static volatile uint32_t g_probe_g5_sdf_tx = 0;
static volatile uint32_t g_probe_g5_cam_rx_all = 0;
static volatile uint32_t g_probe_g5_cam_rx_exp = 0;
static volatile uint32_t g_probe_g5_cam_rx_err = 0;
static volatile uint32_t g_probe_g4_steal_rx = 0;
static volatile uint32_t g_probe_g4_cam_tx = 0;

static inline int g5_probe_is_key_exposure_pid(uint16_t pid)
{
    return (pid == 0x4023u || pid == 0x4031u || pid == 0x4032u || pid == 0x4038u ||
            pid == 0x4039u || pid == 0x4055u || pid == 0x406bu || pid == 0x406cu ||
            pid == 0x4090u);
}

static inline int g5_probe_is_key_exposure_nid(uint16_t nid)
{
    return (nid == 0x2014u || nid == 0x2023u || nid == 0x2040u ||
            nid == 0x2053u || nid == 0x2064u || nid == 0x207cu);
}
#endif /* ASTRA_ENABLE_IPC_PROBE */

static inline uint32_t g5_probe_u32le(const uint8_t *p) { return g5_ipc_u32le(p); }
static inline uint16_t g5_probe_u16le(const uint8_t *p) { return g5_ipc_u16le(p); }

static inline int g4backup_read_effective_release_wo_lens(uint8_t *out_val, int *out_from_kv);
static inline int g4backup_read_effective_bkid_u8(uint32_t id, uint8_t *out_val, int *out_from_kv, uint8_t default_val);

/* ZV-1M2 菜单“电子前帘快门”设置 (BKID 0x02cf00f8)：INVALID=0/ON=1/OFF=2，未写入过时回退 astra.ini efcs */
static inline uint8_t g5_effective_efcs_setting(void)
{
    uint8_t v = 0u;
    int from_kv = 0;
    (void)g4backup_read_effective_bkid_u8(G4BACKUP_BKID_MENU_FRONT_E_SHUTTER_MODE, &v, &from_kv, 0u);
    if (from_kv != 0 && (v == 1u || v == 2u)) {
        return g5_menu_efcs_enabled(v);
    }
    return (g4astra_cfg_get_efcs() != 0 && access(EFCS_OFF_PATH, F_OK) != 0) ? 1u : 0u;
}

/* ZV-1M2 菜单“静音模式”设置 (BKID 0x02cf016a)：EXTERN_VAL_SILENT_SHUTTER_MODE_INVALID=0/OFF=1/ON=2。
 * 静音请求与快门类型分开读取，统一由 g5_ipc_shutter_hw_triplet 合成。 */
static inline uint8_t g5_effective_menu_silent_shutter(void)
{
    uint8_t v = 0u;
    int from_kv = 0;
    (void)g4backup_read_effective_bkid_u8(G4BACKUP_BKID_MENU_SILENT_SHUTTER_MODE, &v, &from_kv, 0u);
    return (v == 2u) ? 1u : 0u;
}

static inline uint8_t g5_effective_shutter_type(void)
{
    uint8_t v = 0u; int from_kv = 0;
    (void)g4backup_read_effective_bkid_u8(G4BACKUP_BKID_MENU_SHUTTER_TYPE, &v, &from_kv, 0u);
    return g4menu_shutter_type(v, from_kv);
}

static inline uint8_t g5_want_silent_shutter(void)
{
    return g4astra_cfg_get_silent_shutter() != 0 || access(SILENT_ON_PATH, F_OK) == 0 ||
           g5_effective_menu_silent_shutter();
}

static inline int g5_pid_is_flash(uint16_t pid)
{
    return (pid == 0x4021u || pid == 0x4024u || pid == 0x402cu || pid == 0x402du ||
            pid == 0x402eu || pid == 0x4070u || pid == 0x4071u || pid == 0x407cu ||
            pid == 0x4089u || pid == 0x4095u || pid == 0x40a5u || pid == 0x40dfu ||
            (pid >= 0x4140u && pid <= 0x416cu));
}

static int g5_inject_cam_pid_bytes(const void *pkt, uint32_t pkt_sz, uint32_t alloc_sz,
                                   const char *tag, uint8_t out_hdr[4], uint32_t *out_sender)
{
    uint32_t snap_sender = 0u;
    uint8_t  snap_hdr[4] = { 0u, 0u, 0u, 0u };
    int      snap_valid = 0;

    pthread_mutex_lock(&g5_cam_tx_hdr_mu);
    snap_valid = g5_cam_tx_hdr_valid;
    if (snap_valid != 0) {
        snap_sender = g5_cam_tx_last_sender;
        memcpy(snap_hdr, g5_cam_tx_last_hdr, 4u);
    }
    pthread_mutex_unlock(&g5_cam_tx_hdr_mu);

    if (out_hdr != NULL) memcpy(out_hdr, snap_hdr, 4u);
    if (out_sender != NULL) *out_sender = snap_sender;

    if (pkt == NULL || pkt_sz == 0u || alloc_sz < pkt_sz || g_probe_osal_snd_msg == NULL ||
        g_probe_osal_valloc_msg_wait == NULL || g_probe_osal_free_msg == NULL || snap_valid == 0) {
        logf_("%s_SKIP: (snd=%p alloc=%p free=%p hdr=%d)", tag ? tag : "G5_CAM_INJECT",
              (void *)g_probe_osal_snd_msg, (void *)g_probe_osal_valloc_msg_wait,
              (void *)g_probe_osal_free_msg, snap_valid);
        return -1;
    }
    void *m = NULL;
    int arc = g_probe_osal_valloc_msg_wait(0x00030001u, &m, alloc_sz, 1u);
    if (arc != 0 || m == NULL) {
        logf_("%s_FAIL: alloc rc=%d m=%p", tag ? tag : "G5_CAM_INJECT", arc, m);
        return -2;
    }
    *(uint32_t *)((uintptr_t)m - 4u) = snap_sender;
    memset(m, 0, alloc_sz);
    memcpy(m, pkt, pkt_sz);
    uint8_t *p = (uint8_t *)m;
    if (pkt_sz >= 8u && p[4] == 0u && p[5] == 0u && p[6] == 0u && p[7] == 0u) {
        memcpy(p + 4u, snap_hdr, 4u);
    }
    int rc = g_probe_osal_snd_msg(0x00030001u, m);
    if (rc != 0) {
        (void)g_probe_osal_free_msg(0x00030001u, m);
    }
    return rc;
}

static int g5_inject_cam_pid_u8(uint16_t pid, uint8_t value)
{
    uint8_t pkt[9] = { 5u, 0u, (uint8_t)(pid & 0xffu), (uint8_t)(pid >> 8), 0u, 0u, 0u, 0u, value };
    uint8_t hdr[4] = { 0u, 0u, 0u, 0u };
    uint32_t sender = 0u;
    int rc = g5_inject_cam_pid_bytes(pkt, 9u, 20u, "G5_CAM_INJECT", hdr, &sender);
    if (rc >= 0) {
        logf_("G5_CAM_INJECT: pid=0x%04x val=%u rc=%d sender=0x%08x hdr=[%02x %02x %02x %02x]",
              (unsigned)pid, (unsigned)value, rc, (unsigned)sender, hdr[0], hdr[1], hdr[2], hdr[3]);
    }
    return rc;
}

static volatile int g_g5_movie_refocus_trk_active = 0;
static volatile int g_g5_movie_trk_seen_obj = 0;

static void g5_inject_nid_20b5_movie_tracking(int active)
{
    if (g_probe_osal_snd_msg == NULL || g_probe_osal_valloc_msg_wait == NULL ||
        g_probe_osal_free_msg == NULL) {
        return;
    }
    void *m = NULL;
    if (g_probe_osal_valloc_msg_wait(0x00020002u, &m, 9u, 1u) != 0 || m == NULL) {
        return;
    }
    *(uint32_t *)((uintptr_t)m - 4u) = 0x00030001u;
    g5_build_nid_20b5_msg((uint8_t *)m, active);
    int rc = g_probe_osal_snd_msg(0x00020002u, m);
    if (rc != 0) {
        (void)g_probe_osal_free_msg(0x00020002u, m);
    }
    static volatile uint32_t s_mv_20b5_inj_cnt = 0u;
    uint32_t c = __sync_add_and_fetch(&s_mv_20b5_inj_cnt, 1u);
    if (c <= 64u || rc != 0) {
        logf_("G5_CAM_RX_SYNTH_20B5_MV #%u: active=%d rc=%d", c, active ? 1 : 0, rc);
    }
}

static void g5_inject_nid_2037_movie_tracking(int active)
{
    if (g_probe_osal_snd_msg == NULL || g_probe_osal_valloc_msg_wait == NULL ||
        g_probe_osal_free_msg == NULL) {
        return;
    }
    void *m = NULL;
    if (g_probe_osal_valloc_msg_wait(0x00020002u, &m, 14u, 1u) != 0 || m == NULL) {
        return;
    }
    *(uint32_t *)((uintptr_t)m - 4u) = 0x00030001u;
    uint8_t *p = (uint8_t *)m;
    memset(p, 0, 14u);
    p[0]  = 6u;
    p[2]  = 0x37u;
    p[3]  = 0x20u;
    p[9]  = active ? 1u : 0u;
    p[12] = active ? 1u : 0u;
    p[13] = active ? 3u : 0u; /* TRACK_EXECUTE_STATUS_CENTER_TOUCH_TRACKING */
    int rc = g_probe_osal_snd_msg(0x00020002u, m);
    if (rc != 0) {
        (void)g_probe_osal_free_msg(0x00020002u, m);
    }
    static volatile uint32_t s_mv_2037_inj_cnt = 0u;
    uint32_t c = __sync_add_and_fetch(&s_mv_2037_inj_cnt, 1u);
    if (c <= 64u || rc != 0) {
        logf_("G5_CAM_RX_SYNTH_2037_MV #%u: active=%d -> b13=%u rc=%d",
              c, active, (unsigned)p[13], rc);
    }
}

static int g5_inject_cam_pid_54b(const uint8_t pkt[G4ISP_PP_MSG_SIZE], const char *reason)
{
    int rc = g5_inject_cam_pid_bytes(pkt, G4ISP_PP_MSG_SIZE, G4ISP_PP_MSG_SIZE, "G5_CAM_TX_LOOK_PP", NULL, NULL);
    static volatile uint32_t s_look_pp_cnt = 0u;
    uint32_t lc = __sync_add_and_fetch(&s_look_pp_cnt, 1u);
    if (pkt != NULL && (lc <= 30u || (lc % 50u) == 0u || rc != 0)) {
        logf_("G5_CAM_TX_LOOK_PP #%u: reason=%s look=0x%02x active=%u cm=%u gamma=%u sat=%d bl=%d detail=%d rc=%d",
              lc, reason ? reason : "?", (unsigned)g_g4isp_ctx.active_g5_look_wire,
              (unsigned)pkt[0x35u], (unsigned)pkt[0x08u], (unsigned)pkt[0x1au],
              (int)(int8_t)pkt[0x15u], (int)(int8_t)pkt[0x17u], (int)(int8_t)pkt[0x21u], rc);
    }
    return rc;
}

static void g5_sync_live_creative_look_pp(const char *reason, int force_clear)
{
    uint8_t hdr4[4] = { 0u, 0u, 0u, 0u };
    pthread_mutex_lock(&g5_cam_tx_hdr_mu);
    if (g5_cam_tx_hdr_valid != 0) {
        memcpy(hdr4, g5_cam_tx_last_hdr, 4u);
    }
    pthread_mutex_unlock(&g5_cam_tx_hdr_mu);

    uint8_t pp[G4ISP_PP_MSG_SIZE];
    int active = 0;
    int enable_pp = force_clear ? 0 : g4astra_cfg_get_creative_look_pp();
    if (g4isp_build_live_pp_msg(pp, hdr4, enable_pp, &active)) {
        (void)g5_inject_cam_pid_54b(pp, reason);
    }
}

static void g5_cokee_set_liro(int en)
{
    g4astra_cfg_set_creative_look_liro(en);
    (void)g4astra_cfg_persist_key_to_internal("creative_look_liro", en);
    uint8_t cm = 0u;
    int clr_pp = 0;
    if (g4isp_prepare_liro_runtime_toggle(en, &cm, &clr_pp) > 0) (void)g5_inject_cam_pid_u8(G4ISP_PID_SET_COLOR_MODE, cm);
    g5_sync_live_creative_look_pp(en ? "cokee_liro_on" : "cokee_liro_off", clr_pp);
}

static void g5_cokee_set_hiplus(int en) { g4astra_cfg_set_cont_hi_plus(en); (void)g4astra_cfg_persist_key_to_internal("cont_hi_plus", en); }

static void g5_cokee_set_ui60(int en)
{
    g4astra_cfg_set_ui60_touch_opt(en);
    void *ws = (g_pGetWS != NULL) ? g_pGetWS() : NULL;
    int tick_ok = g4ui60_set_enabled_live(en, ws);
    (void)g4astra_cfg_persist_key_to_internal("ui60_touch_opt", en);
    logf_("G5_UI60_CFG: ui60_touch_opt=%d (live tick=%d ws=%p)", en, tick_ok, ws);
}

#ifdef ZVE10_REAL_DEVICE
static void g5_real_sync_tp_mode_for_fullscreen(int touch_fs, const char *tag);
#endif

static void g5_cokee_set_touch_fs(int en)
{
    g4astra_cfg_set_touch_fullscreen(en);
    g4ui60_set_touch_fullscreen(en);
#ifdef ZVE10_REAL_DEVICE
    g5_real_sync_tp_mode_for_fullscreen(en, "cokee_live");
#endif
    (void)g4astra_cfg_persist_key_to_internal("touch_fullscreen", en);
    logf_("G5_TOUCH_FS_CFG: touch_fullscreen=%d (live)", en);
}

static const char *g5_cokee_get_tp_cal_title(void)
{
    return g4input_tp_cal_get_title(g5_msec_now());
}

static int g5_cokee_get_tp_cal_armed(void)
{
    return g4input_tp_cal_is_armed();
}

static void g5_request_screen_switch(int target_code, const char *reason);

static void g5_cokee_on_tp_cal_finished(int completed)
{
    if (completed) {
        /* 四角校准采满落盘后自动联动开启并持久化「全屏触控」(TpMode=0)，消除日常边缘/回放返回按钮硬件死区 */
        g5_cokee_set_touch_fs(1);
        g4menu_cokee_notify_dirty(0x0073u);
    } else {
        int fs = g4astra_cfg_get_touch_fullscreen();
        g4ui60_set_touch_fullscreen(fs);
#ifdef ZVE10_REAL_DEVICE
        g5_real_sync_tp_mode_for_fullscreen(fs, "tp_cal_restore");
#endif
    }
}

static void g5_cokee_set_tp_cal_action(int start)
{
    if (start) {
        uint64_t now_ms = g5_msec_now();
        if ((g4astra_sd_is_mounted_raw() || g4astra_sd_dev_present_raw()) && g4custommenu_open(now_ms)) {
            g4ui60_set_touch_fullscreen(1);
#ifdef ZVE10_REAL_DEVICE
            g5_real_sync_tp_mode_for_fullscreen(1, "custom_menu_start");
#endif
            g5_request_screen_switch(2, "custom_menu_start");
            logf_("G4CM_MENU: opened from Cokee item (screen=HOME)");
            return;
        }
        if (!(g4astra_sd_is_mounted_raw() || g4astra_sd_dev_present_raw())) {
            logf_("G4CM_SAFE: SD card not mounted; custom menu skipped, using native DG7 calibration fallback");
        }
        /* safe mode / 菜单不可用时保持原厂 DG7 直接校准回退 */
        g4input_tp_cal_arm(g5_msec_now());
        g4ui60_set_touch_fullscreen(1);
#ifdef ZVE10_REAL_DEVICE
        /* 立即切入 SetResourceTpMode(0) 解除 LIRO 触摸 IC 硬件四角死区滤波 (X<37/X>601/Y<46/Y>443) */
        g5_real_sync_tp_mode_for_fullscreen(1, "tp_cal_start");
#endif
        g5_request_screen_switch(2, "tp_cal_start");
    } else {
        if (g4custommenu_is_open()) {
            g4custommenu_close();
            logf_("G4CM_MENU: closed from Cokee cancel");
        }
        g4input_tp_cal_cancel();
        g5_cokee_on_tp_cal_finished(0);
    }
}

static int g5_liro_pf2_is_mounted(uint8_t drv)
{
    return g4media_is_drive_mounted_in_g4(drv);
}
static int g5_liro_pf2_find_first(const char *pattern, uint32_t attr, void *dstat)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    return (api && api->available && api->find_first) ? api->find_first(pattern, attr, dstat) : -1;
}
static int g5_liro_pf2_find_next(void *dstat)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    return (api && api->available && api->find_next) ? api->find_next(dstat) : -1;
}
static int g5_liro_pf2_open(const char *path, uint32_t *out_fd, uint32_t mode)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    return (api && api->available && api->f_open) ? api->f_open(path, out_fd, mode) : -1;
}
static int g5_liro_pf2_read(uint32_t fd, void *buf, uint32_t len)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    return (api && api->available && api->f_read) ? api->f_read(fd, buf, len) : -1;
}
static int g5_liro_pf2_close(uint32_t fd)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    return (api && api->available && api->f_close) ? api->f_close(fd) : -1;
}

static void g5_inject_shutter_triplet(uint8_t w05, uint8_t w99, uint8_t we3)
{
    int r05, r99, re3;
    if (we3) {
        r99 = g5_inject_cam_pid_u8(0x4099u, w99);
        r05 = g5_inject_cam_pid_u8(0x4105u, w05);
        re3 = g5_inject_cam_pid_u8(0x40e3u, we3);
    } else {
        re3 = g5_inject_cam_pid_u8(0x40e3u, we3);
        r05 = g5_inject_cam_pid_u8(0x4105u, w05);
        r99 = g5_inject_cam_pid_u8(0x4099u, w99);
    }
    uint8_t sel = 0;
    int saved = 0;
    (void)g4backup_read_effective_bkid_u8(G4BACKUP_BKID_MENU_FRONT_E_SHUTTER_MODE, &sel, &saved, 0u);
    logf_("G5_SHUTTER_KV: saved=%d sel=%u tx05=%u/%d tx99=%u/%d txe3=%u/%d",
          saved, sel, w05, r05, w99, r99, we3, re3);
}

static void g5_backup_write_cb(uint32_t id, uint16_t size, const uint8_t *data)
{
    if (size < 1u || data == NULL) return;
    if (id == 0x02cf0b61u || id == 0x02cf0b63u || id == 0x02cf0b65u ||
        id == 0x02cf0b67u || id == 0x02cf0b69u || id == 0x02cf0b6bu) {
        uintptr_t base = g_appfw_base;
        uint32_t mode = base ? *(const volatile uint32_t *)(base + 0x0743c498u) : 0u;
        g4optics_record_limit(id, data[0]);
        logf_("G4OPTICS_ISO_LIMIT_KEY: src=write id=0x%08x sz=%u val=0x%02x mode=%u",
              id, (unsigned)size, (unsigned)data[0], mode);
    }
    if (id == G4BACKUP_BKID_WIFI_BAND) {
        g4wls_apply_band_preference(data[0]);
        return;
    }
    if (id == G4BACKUP_BKID_MENU_SILENT_SHUTTER_MODE ||
        id == G4BACKUP_BKID_MENU_FRONT_E_SHUTTER_MODE ||
        id == G4BACKUP_BKID_MENU_SHUTTER_TYPE) {
        if (id != G4BACKUP_BKID_MENU_SHUTTER_TYPE && data[0] != 1u && data[0] != 2u) return;
        uint8_t w05, w99, we3;
        g5_ipc_shutter_hw_triplet(g5_effective_efcs_setting(), g5_want_silent_shutter(),
                                  g5_effective_shutter_type(), &w05, &w99, &we3);
        const char *tag = id == G4BACKUP_BKID_MENU_FRONT_E_SHUTTER_MODE ? "G5_MENU_EFCS_WR" :
                          id == G4BACKUP_BKID_MENU_SHUTTER_TYPE ? "G5_MENU_SHUTTER_TYPE_WR" : "G5_MENU_SILENT_WR";
        logf_("%s: bkid=0x%08x val=%u -> 0x4099=%u (0x4105=%u 0x40e3=%u)",
              tag, id, data[0], w99, w05, we3);
        g5_inject_shutter_triplet(w05, w99, we3);
    } else if (id == G4BACKUP_BKID_RELEASE_WO_LENS) {
        logf_("G5_MENU_RWL_WR: bkid=0x%08x val=%u", id, (unsigned)data[0]);
    } else if (id == G4BACKUP_BKID_SETTING_ANTI_FLICKER_SHOOT) {
        uint8_t on = (data[0] != 0u) ? 1u : 0u;
        g4astra_cfg_set_anti_flicker((int)on);
        logf_("G5_MENU_AF_WR: bkid=0x%08x val=%u -> 0x4116=%u", id, (unsigned)data[0], (unsigned)on);
        (void)g5_inject_cam_pid_u8(0x4116u, on);
    }
}

static int g5_apply_pid_4032_iso_tx_fix(uint8_t *pkt14, uint32_t pkt_sz, const char *src_tag, int boot_config)
{
    if (pkt14 == NULL || pkt_sz < 14u || pkt14[0] != 5u || g5_probe_u16le(&pkt14[2]) != 0x4032u ||
        g_appfw_base == 0u || g4astra_is_safe_mode()) {
        return 0;
    }
    uintptr_t ab = g_appfw_base;
    uint32_t iso_set = *(const volatile uint32_t *)(ab + 0x07435f80u);
    uint8_t  iso_sav = *(const volatile uint8_t  *)(ab + 0x07a3f1a8u);
    uint32_t lim_max_raw = *(const volatile uint32_t *)(ab + 0x07481a58u);
    uint32_t lim_min = *(const volatile uint32_t *)(ab + 0x07481b00u);
    uint32_t pp_mode = *(const volatile uint32_t *)(ab + G4OPTICS_APPFW_PP_MODE_OFF);
    uint32_t app_m   = *(const volatile uint32_t *)(ab + G4OPTICS_APPFW_APP_MODE_OFF);
    uint32_t s_fam   = *(const volatile uint32_t *)(ab + G4OPTICS_APPFW_SHOOT_FAMILY_OFF);
    uint8_t orig_w = pkt14[8], new_w = pkt14[8];
    uint32_t lim_max = g4optics_effective_max(lim_max_raw, s_fam, g4optics_has_user_ceiling(ab));
    int user_floor = g4optics_has_user_floor(ab);
    uint32_t target = iso_set;
    const volatile uint8_t *limits = (const volatile uint8_t *)(ab + G4OPTICS_APPFW_ISO_LIMIT_ARR_OFF);
    if (boot_config && iso_sav <= G4OPTICS_ISO_ENUM_51200) {
        const volatile uint8_t *inh = (const volatile uint8_t *)(ab + G4OPTICS_APPFW_ISO_INH_ARR_OFF);
        target = g5_boot_iso_target(1, iso_set, iso_sav, orig_w, app_m, s_fam, pp_mode,
                                    lim_max, lim_min, limits[iso_sav], inh[iso_sav]);
    }
    uint8_t lim_flag = target <= G4OPTICS_ISO_ENUM_51200 ? limits[target] : 0xffu;
    int permitted = g4astra_cfg_get_unlock_emount() && target <= G4OPTICS_ISO_ENUM_51200 &&
        !(user_floor && target < lim_min) && lim_flag == 0u;
    int fixed = permitted && g5_patch_pid_4032_iso_tx_inplace(pkt14, pkt_sz, target, iso_sav,
                                                 lim_max, lim_min, pp_mode, app_m, s_fam,
                                                 &orig_w, &new_w);
    static volatile uint32_t s_iso_tx_cnt = 0u;
    uint32_t ic = __sync_add_and_fetch(&s_iso_tx_cnt, 1u);
    if (fixed || iso_set >= 0x1bu || ic <= 16u) {
        if (ic <= 64u || (fixed && (ic % 25u) == 0u)) {
            logf_("G5_ISO_TX #%u (%s): setting=%u save=%u wire=0x%02x->0x%02x auto=%02x/%02x std=%02x/%02x b13=%02x lim=%u/%u->%u flg=%u pp=%u app=%u fam=%u perm=%d fixed=%d boot=%d target=%u",
                  ic, src_tag ? src_tag : "?", iso_set, (unsigned)iso_sav,
                  (unsigned)orig_w, (unsigned)new_w,
                  (unsigned)pkt14[9], (unsigned)pkt14[10],
                  (unsigned)pkt14[11], (unsigned)pkt14[12], (unsigned)pkt14[13],
                  lim_max_raw, lim_min, lim_max, (unsigned)lim_flag,
                  pp_mode, app_m, s_fam, permitted, fixed, boot_config, target);
        }
    }
    return fixed;
}

static int g5_probe_appfw_osal_snd_msg(uint32_t qid, void *msg)
{
    if (g4wls_try_handle_osal_snd_msg(qid, msg)) {
        return 0;
    }
    if (qid == 0x0061003cu && msg != NULL) {
        (void)g4media_patch_appfw_dmm_alloc_msg_nowait(qid, msg, (long)syscall(SYS_gettid));
    }
    uint32_t msz = 0u;
    int sync_look_pp_after = 0;
    const char *sync_look_reason = NULL;
    int cam_tx_hdr_refreshed = 0;

    if (msg != NULL && (qid == 0x00030001u || qid == 0x00040193u)) {
        msz = g_probe_osal_msg_size ? g_probe_osal_msg_size(msg) : 0u;
        uint8_t *msg_rw = (uint8_t *)msg;
        uint16_t pid = g5_probe_u16le(&msg_rw[2]);
        static volatile uint32_t iso_tx_seen;
        int boot_config = 0;
        if (qid == 0x00030001u && msg_rw[0] == 5u && (pid == 0x4074u || pid == 0x4032u)) {
            boot_config = g5_claim_boot_iso(&iso_tx_seen, pid, g_iso_boot_start_ms, astra_monotonic_ms(),
                                            __atomic_load_n(&g_wbi_suspend_epoch, __ATOMIC_ACQUIRE));
        }
        if (qid == 0x00030001u && msg_rw[0] == 5u && (msz == 0u || msz >= 8u)) {
            uint32_t sender = *(const volatile uint32_t *)((uintptr_t)msg_rw - 4u);
            pthread_mutex_lock(&g5_cam_tx_hdr_mu);
            g5_cam_tx_last_sender = sender;
            memcpy(g5_cam_tx_last_hdr, &msg_rw[4], 4u);
            g5_cam_tx_hdr_valid = 1;
            pthread_mutex_unlock(&g5_cam_tx_hdr_mu);
            cam_tx_hdr_refreshed = 1;
        }
        int drop_color_msg = 0, pp_syn_val = 0, liro_act = 0;
        int color_handled = (qid == 0x00030001u)
            ? g4isp_on_live_cam_color_tx(msg_rw, msz, pid, g4astra_cfg_get_creative_look_liro(),
                g4astra_cfg_get_creative_look_pp(), &drop_color_msg, &sync_look_pp_after, &sync_look_reason,
                &pp_syn_val, &liro_act)
            : 0;
        if (drop_color_msg != 0) {
            if (g_probe_osal_free_msg != NULL) {
                (void)g_probe_osal_free_msg(qid, msg);
            }
            if (sync_look_pp_after != 0) {
                g5_sync_live_creative_look_pp(sync_look_reason, (sync_look_pp_after < 0));
            }
            return 0;
        }
        if (color_handled == 2) {
            static volatile uint32_t s_pp_tx_cnt = 0u;
            uint32_t pc = __sync_add_and_fetch(&s_pp_tx_cnt, 1u);
            if (pc <= 20u || (pc % 50u) == 0u) {
                logf_("G5_CAM_TX_PP #%u: sz=%u look=0x%02x pp_syn=%d liro=%d active=%u gamma=%u cm=%u",
                      pc, msz, (unsigned)g_g4isp_ctx.active_g5_look_wire, pp_syn_val, liro_act,
                      (unsigned)msg_rw[0x35u], (unsigned)msg_rw[0x1au], (unsigned)msg_rw[0x08u]);
            }
        } else if (color_handled == 0 && qid == 0x00030001u && msg_rw[0] == 5u && pid == 0x4074u && msz >= 0x704u) {
            uint8_t want_efcs = g5_effective_efcs_setting();
            uint8_t want_silent = g5_want_silent_shutter();
            /* 截断尾部前先从五代原包采集 8 项创意外观微调滑块 */
            g4isp_capture_sliders_from_4074(msg_rw, msz);
            g5_4074_fix_info_t info;
            if (g5_rewrite_pid_4074_g5_to_g4_inplace(msg_rw, msz, want_efcs, want_silent,
                                                       g5_effective_shutter_type(), &info)) {
                __atomic_store_n(&g_wbi_shutter_resync_pending, 0u, __ATOMIC_RELEASE);
                uint8_t raw_look = 0u;
                int pp_applied = 0, liro_applied = 0;
                g4isp_apply_creative_look_in_4074_ex(msg_rw, msz, g4astra_cfg_get_creative_look_liro(),
                    g4astra_cfg_get_creative_look_pp(), &raw_look, &pp_applied, &liro_applied);
                if (g4astra_cfg_get_lens_comp_auto() != 0 &&
                    g5_apply_pid_4074_lens_comp_inplace(msg_rw, msz, 1)) {
                    info.val_40a1 = msg_rw[0x369u];
                    info.val_40a2 = msg_rw[0x372u];
                    info.val_40a3 = msg_rw[0x37bu];
                }
                if (g4astra_cfg_get_anti_flicker() != 0 &&
                    g5_apply_pid_4074_anti_flicker_inplace(msg_rw, msz, 1)) {
                    info.val_4116 = msg_rw[0x5e0u];
                }
                int hi_plus_4074 = g5_apply_pid_4074_cont_hi_plus_inplace(
                    msg_rw, msz, g4astra_cfg_get_cont_hi_plus());
                int iso_4074 = g5_apply_pid_4032_iso_tx_fix(&msg_rw[0x15au], 14u, "4074", boot_config);
                uint32_t fc = __sync_add_and_fetch(&g_probe_g5_4074_fix_cnt, 1u);
                if (fc <= 20u || (fc % 50u) == 0u) {
                    logf_("G5_CAM_TX_FIX_4074 #%u: inplace aligned (sz=%u nolens_4085=%d efcs_4099=0x%04x:%u->%u silent_40e3=0x%04x:%u->%u shutter_4105=0x%04x:%u defocus_416f=0x%04x:%u lcomp=[%u,%u,%u] look=0x%02x liro=%d pp_syn=%d flk=%u hi_plus=%d iso=%d want_silent=%u)",
                          fc, msz, info.nolens_filled,
                          (unsigned)info.pid_4099_before, (unsigned)info.val_4099_before, (unsigned)info.val_4099_after,
                          (unsigned)info.pid_40e3, (unsigned)info.val_40e3_before, (unsigned)info.val_40e3,
                          (unsigned)info.pid_4105, (unsigned)info.val_4105,
                          (unsigned)info.pid_416f, (unsigned)info.val_416f,
                          (unsigned)info.val_40a1, (unsigned)info.val_40a2, (unsigned)info.val_40a3,
                          (unsigned)raw_look, liro_applied, pp_applied, (unsigned)info.val_4116, hi_plus_4074,
                          iso_4074, (unsigned)want_silent);
                }
            }
        } else if (color_handled == 0 && (qid == 0x00030001u || qid == 0x00040193u) && msg_rw[0] == 5u &&
                   (pid == 0x4099u || pid == 0x40e3u || pid == 0x4105u) &&
                   (msz == 0u || msz >= 9u)) {
            static volatile uint32_t s_shutter_tx_cnt = 0u;
            uint8_t orig_v = msg_rw[8];
            uint8_t new_v = g5_shutter_single_value(pid, orig_v, g5_effective_efcs_setting(),
                                                     g5_want_silent_shutter(), g5_effective_shutter_type());
            msg_rw[8] = new_v;
            uint32_t sc = __sync_add_and_fetch(&s_shutter_tx_cnt, 1u);
            if (sc <= 20u || (sc % 50u) == 0u) {
                logf_("G5_CAM_TX_SHUTTER #%u: qid=0x%08x pid=0x%04x sz=%u val=%u->%u",
                      sc, qid, (unsigned)pid, msz, (unsigned)orig_v, (unsigned)new_v);
            }
        } else if (color_handled == 0 && (qid == 0x00030001u || qid == 0x00040193u) && msg_rw[0] == 5u &&
                   pid == 0x412eu && msz == 10u) {
            static volatile uint32_t s_412e_fix_cnt = 0u;
            uint32_t new_sz = msz;
            if (g5_sanitize_pid_412e_inplace(msg_rw, msz, &new_sz)) {
                if (g_probe_osal_valloc_msg_wait && g_probe_osal_free_msg) {
                    void *p9 = NULL;
                    if (g_probe_osal_valloc_msg_wait(qid, &p9, new_sz, 0u) == 0 && p9 != NULL) {
                        uint32_t sqid = *(const uint32_t *)((uintptr_t)msg - 4u);
                        *(uint32_t *)((uintptr_t)p9 - 4u) = sqid;
                        memcpy(p9, msg_rw, new_sz);
                        (void)g_probe_osal_free_msg(qid, msg);
                        msg = p9;
                        msg_rw = (uint8_t *)p9;
                    }
                }
                uint32_t c4 = __sync_add_and_fetch(&s_412e_fix_cnt, 1u);
                if (c4 <= 16u || (c4 % 50u) == 0u) {
                    logf_("G5_CAM_TX_FIX_412E #%u: qid=0x%08x sz=%u->%u", c4, qid, msz, new_sz);
                }
            }
        } else if (qid == 0x00030001u && msg_rw[0] == 5u &&
                   (pid == 0x40a1u || pid == 0x40a2u || pid == 0x40a3u) &&
                   (msz == 0u || msz >= 9u)) {
            static volatile uint32_t s_lcomp_tx_cnt = 0u;
            uint32_t lc = __sync_add_and_fetch(&s_lcomp_tx_cnt, 1u);
            if (lc <= 20u || (lc % 50u) == 0u) {
                logf_("G5_CAM_TX_LENS_COMP #%u: qid=0x%08x pid=0x%04x sz=%u val=%u",
                      lc, qid, (unsigned)pid, msz, (unsigned)msg_rw[8]);
            }
        } else if (qid == 0x00030001u && msg_rw[0] == 5u && pid == 0x4116u && (msz == 0u || msz >= 9u)) {
            static volatile uint32_t s_flk_tx_cnt = 0u;
            if (g4astra_cfg_get_anti_flicker() != 0) {
                msg_rw[8] = 1u;
            }
            uint32_t kc = __sync_add_and_fetch(&s_flk_tx_cnt, 1u);
            if (kc <= 20u || (kc % 50u) == 0u) {
                logf_("G5_CAM_TX_FLICKER #%u: qid=0x%08x pid=0x4116 sz=%u val=%u",
                      kc, qid, msz, (unsigned)msg_rw[8]);
            }
        } else if (qid == 0x00030001u && msg_rw[0] == 5u && pid == 0x416fu && (msz == 0u || msz >= 9u)) {
            static volatile uint32_t s_defocus_tx_cnt = 0u;
            uint32_t dc = __sync_add_and_fetch(&s_defocus_tx_cnt, 1u);
            if (dc <= 20u || (dc % 50u) == 0u) {
                logf_("G5_CAM_TX_DEFOCUS #%u: qid=0x%08x pid=0x416f sz=%u val=%u",
                      dc, qid, msz, (unsigned)msg_rw[8]);
            }
        } else if ((qid == 0x00030001u || qid == 0x00040193u) && msg_rw[0] == 5u && pid == 0x401bu &&
                   (msz == 0u || msz >= 10u)) {
            static volatile uint32_t s_401b_fix_cnt = 0u;
            static volatile uint32_t s_401b_raw_cnt = 0u;
            uint32_t rc = __sync_add_and_fetch(&s_401b_raw_cnt, 1u);
            if (rc <= 40u || (rc % 20u) == 0u) {
                logf_("G5_CAM_TX_401B_RAW #%u: qid=0x%08x sz=%u cap=0x%02x spd=%u",
                      rc, qid, msz, (unsigned)msg_rw[8], (unsigned)msg_rw[9]);
            }
            uint8_t orig_cap = 0u, new_cap = 0u, orig_spd = 0u, new_spd = 0u;
            int hi_plus = g4astra_cfg_get_cont_hi_plus();
            if (g5_sanitize_pid_401b_cap_mode_inplace(msg_rw, msz, hi_plus,
                                                      &orig_cap, &new_cap, &orig_spd, &new_spd)) {
                uint32_t cc = __sync_add_and_fetch(&s_401b_fix_cnt, 1u);
                if (cc <= 20u || (cc % 50u) == 0u) {
                    logf_("G5_CAM_TX_FIX_401B #%u: sz=%u cap=0x%02x->0x%02x spd=%u->%u hi_plus=%d",
                          cc, msz, (unsigned)orig_cap, (unsigned)new_cap,
                          (unsigned)orig_spd, (unsigned)new_spd, hi_plus);
                }
            }
        } else if ((qid == 0x00030001u || qid == 0x00040193u) && msg_rw[0] == 5u && pid == 0x400eu &&
                   (msz == 0u || msz >= 10u)) {
            static volatile uint32_t s_400e_fix_cnt = 0u;
            static volatile uint32_t s_400e_raw_cnt = 0u;
            uint32_t rc = __sync_add_and_fetch(&s_400e_raw_cnt, 1u);
            if (rc <= 40u || (rc % 20u) == 0u) {
                logf_("G5_CAM_TX_400E_RAW #%u: qid=0x%08x sz=%u drv=%u spd=%u",
                      rc, qid, msz, (unsigned)msg_rw[8], (unsigned)msg_rw[9]);
            }
            uint8_t orig_spd = 0u, new_spd = 0u;
            if (g5_apply_pid_400e_cont_hi_plus_inplace(msg_rw, msz, g4astra_cfg_get_cont_hi_plus(),
                                                       &orig_spd, &new_spd)) {
                uint32_t dc = __sync_add_and_fetch(&s_400e_fix_cnt, 1u);
                if (dc <= 20u || (dc % 50u) == 0u) {
                    logf_("G5_CAM_TX_FIX_400E #%u: sz=%u drv=1 spd=%u->%u",
                          dc, msz, (unsigned)orig_spd, (unsigned)new_spd);
                }
            }
        } else if (msg_rw[0] == 5u && g5_pid_is_flash(pid)) {
            static volatile uint32_t s_flash_raw_cnt = 0u;
            uint32_t fc = __sync_add_and_fetch(&s_flash_raw_cnt, 1u);
            if (fc <= 120u || (fc % 50u) == 0u) {
                uint8_t b8 = (msz >= 9u) ? msg_rw[8] : 0u;
                uint8_t b9 = (msz >= 10u) ? msg_rw[9] : 0u;
                uint8_t b10 = (msz >= 11u) ? msg_rw[10] : 0u;
                uint8_t b11 = (msz >= 12u) ? msg_rw[11] : 0u;
                logf_("G5_CAM_TX_FLASH #%u: qid=0x%08x pid=0x%04x sz=%u b8..11=[%u %u %u %u]",
                      fc, qid, (unsigned)pid, msz,
                      (unsigned)b8, (unsigned)b9, (unsigned)b10, (unsigned)b11);
            }
        } else if (msg_rw[0] == 5u && pid == 0x4049u && msz >= 13u &&
                   g5_probe_u32le(&msg_rw[8]) == 0x200000u && msg_rw[12] == 1u) {
            uint8_t eff_val = 0u;
            int from_kv = 0;
            (void)g4backup_read_effective_release_wo_lens(&eff_val, &from_kv);
            if (g5_sanitize_pid_4049_nolens_lock(msg_rw, msz, eff_val)) {
                uint32_t fc = __sync_add_and_fetch(&g_probe_g5_4049_fix_cnt, 1u);
                if (fc <= 20u || (fc % 50u) == 0u) {
                    logf_("G5_CAM_TX_FIX_4049 #%u: qid=0x%08x mask=0x200000 enable 1->0 (release_wo_lens=0, from_kv=%d)",
                          fc, qid, from_kv);
                }
            }
        } else if (qid == 0x00030001u &&
                   ((msg_rw[0] == 5u &&
                     (pid == 0x4036u || pid == 0x402au || pid == 0x4029u || pid == 0x412du ||
                      pid == 0x407au || pid == 0x408bu || pid == 0x4065u || pid == 0x4064u ||
                      pid == 0x4122u || pid == 0x4009u)) ||
                    (msg_rw[0] == 0u && pid == 0x3019u))) {
            static volatile uint32_t s_af_raw_tx_cnt = 0u;
            static int s_pid_408b_active = 0;
            if (pid == 0x408bu && !g4astra_is_safe_mode() &&
                g5_should_drop_redundant_pid_408b(msg_rw, msz, &s_pid_408b_active)) {
                static volatile uint32_t s_408b_drop_cnt = 0u;
                uint32_t dc = __sync_add_and_fetch(&s_408b_drop_cnt, 1u);
                if (dc <= 32u || (dc % 50u) == 0u) {
                    logf_("G5_CAM_TX_DROP_408B #%u: sz=%u val=0 hdmi=%d",
                          dc, msz, g4usb_is_hdmi_connected());
                }
                if (g_probe_osal_free_msg != NULL) {
                    (void)g_probe_osal_free_msg(qid, msg);
                }
                return 0;
            }
            if (pid == 0x4122u && !g4astra_is_safe_mode()) {
                uint32_t new_sz = msz;
                if (g5_sanitize_pid_4122_refocus_inplace(msg_rw, msz, &new_sz)) {
                    if (new_sz < msz && g_probe_osal_valloc_msg_wait && g_probe_osal_free_msg) {
                        void *p12 = NULL;
                        if (g_probe_osal_valloc_msg_wait(qid, &p12, new_sz, 0u) == 0 && p12 != NULL) {
                            uint32_t sqid = *(const uint32_t *)((uintptr_t)msg - 4u);
                            *(uint32_t *)((uintptr_t)p12 - 4u) = sqid;
                            memcpy(p12, msg_rw, new_sz);
                            (void)g_probe_osal_free_msg(qid, msg);
                            msg = p12;
                            msg_rw = (uint8_t *)p12;
                        }
                    }
                    static volatile uint32_t s_4122_fix_cnt = 0u;
                    uint32_t fc = __sync_add_and_fetch(&s_4122_fix_cnt, 1u);
                    if (fc <= 32u || (fc % 50u) == 0u) {
                        logf_("G5_CAM_TX_FIX_4122 #%u: sz=%u->%u hdmi=%d",
                              fc, msz, new_sz, g4usb_is_hdmi_connected());
                    }
                    msz = new_sz;
                }
            }
            if ((pid == 0x4065u || pid == 0x4122u) && !g4astra_is_safe_mode()) {
                int is_movie = (g_appfw_base != 0u &&
                                *(const volatile uint32_t *)(g_appfw_base + G4OPTICS_APPFW_APP_MODE_OFF) == 3u) ? 1 : 0;
                uint16_t oy = 0u, ny = 0u;
                if (g5_fix_hdmi_af_coord_inplace(msg_rw, msz, pid, g4usb_is_hdmi_connected(), is_movie, &oy, &ny)) {
                    static volatile uint32_t s_hdmi_af_fix_cnt = 0u;
                    uint32_t hc = __sync_add_and_fetch(&s_hdmi_af_fix_cnt, 1u);
                    if (hc <= 64u) {
                        logf_("G5_CAM_TX_HDMI_AF_YFIX #%u: pid=0x%04x y=%u->%u (hdmi=1 movie=1)",
                              hc, (unsigned)pid, (unsigned)oy, (unsigned)ny);
                    }
                }
                if (pid == 0x4122u && msz >= 12u) {
                    uint16_t fx4122 = g5_probe_u16le(&msg_rw[8]);
                    uint16_t fy4122 = g5_probe_u16le(&msg_rw[10]);
                    int now_act = (fx4122 == 0xffffu && fy4122 == 0xffffu) ? 0 : 1;
                    __atomic_store_n(&g_g5_movie_trk_seen_obj, 0, __ATOMIC_RELEASE);
                    int prev_act = __atomic_exchange_n(&g_g5_movie_refocus_trk_active, now_act, __ATOMIC_ACQ_REL);
                    if (now_act != prev_act) {
                        g5_inject_nid_20b5_movie_tracking(now_act);
                        g5_inject_nid_2037_movie_tracking(now_act);
                    }
                }
            }
            uint32_t ac = __sync_add_and_fetch(&s_af_raw_tx_cnt, 1u);
            if ((pid == 0x4029u || pid == 0x412du) && ac <= 128u) {
                uint16_t af_x = (msz >= 11u) ? g5_probe_u16le(&msg_rw[9]) : 0u;
                uint16_t af_y = (msz >= 13u) ? g5_probe_u16le(&msg_rw[11]) : 0u;
                uint8_t  b8   = (msz >= 9u)  ? msg_rw[8] : 0u;
                uint8_t  b16  = (msz >= 0x17u) ? msg_rw[0x16u] : 0u;
                uint8_t  b17  = (msz >= 0x18u) ? msg_rw[0x17u] : 0u;
                uint8_t  b18  = (msz >= 0x19u) ? msg_rw[0x18u] : 0u;
                logf_("G5_CAM_TX_AF_%04X #%u: sz=%u mode=%u xy=(%u,%u) b16=%u b17=%u b18=%u hdmi=%d",
                      (unsigned)pid, ac, msz, (unsigned)b8, (unsigned)af_x, (unsigned)af_y,
                      (unsigned)b16, (unsigned)b17, (unsigned)b18, g4usb_is_hdmi_connected());
            } else if ((pid == 0x4065u || pid == 0x4122u) && ac <= 128u) {
                uint16_t fx = (msz >= 10u) ? g5_probe_u16le(&msg_rw[8]) : 0u;
                uint16_t fy = (msz >= 12u) ? g5_probe_u16le(&msg_rw[10]) : 0u;
                uint8_t  b12 = (msz >= 13u) ? msg_rw[12] : 0u;
                logf_("G5_CAM_TX_AF_%04X #%u: sz=%u xy=(%u,%u) b12=%u hdmi=%d",
                      (unsigned)pid, ac, msz, (unsigned)fx, (unsigned)fy, (unsigned)b12,
                      g4usb_is_hdmi_connected());
            } else if (ac <= 128u) {
                uint8_t b8  = (msz >= 9u)  ? msg_rw[8]  : 0u;
                uint8_t b9  = (msz >= 10u) ? msg_rw[9]  : 0u;
                uint8_t b10 = (msz >= 11u) ? msg_rw[10] : 0u;
                uint8_t b11 = (msz >= 12u) ? msg_rw[11] : 0u;
                logf_("G5_CAM_TX_AF_RAW #%u: pid=0x%04x sz=%u b8..11=[%u %u %u %u] hdmi=%d",
                      ac, (unsigned)pid, msz, (unsigned)b8, (unsigned)b9, (unsigned)b10, (unsigned)b11,
                      g4usb_is_hdmi_connected());
            }
        } else if (qid == 0x00030001u && msg_rw[0] == 5u && pid == 0x4032u && msz >= 14u) {
            (void)g5_apply_pid_4032_iso_tx_fix(msg_rw, msz, "4032", 0);
        }
    }

    if (msg != NULL && qid == 0x0058003fu) {
        uint32_t amsz = g_probe_osal_msg_size ? g_probe_osal_msg_size(msg) : 0u;
        if (amsz >= 12u) {
            uint8_t *ap = (uint8_t *)msg;
            uint16_t acmd = g5_probe_u16le(&ap[2]);
            if (acmd == 0x0202u && amsz == 12u && !g4astra_is_safe_mode()) {
                if (g5_sanitize_audio_0202_inplace(ap, amsz)) {
                    static volatile uint32_t s_a0202_cnt = 0u;
                    uint32_t c = __sync_add_and_fetch(&s_a0202_cnt, 1u);
                    if (c <= 16u) {
                        logf_("G5_AUDIO_0202 #%u: cleared bit2 -> 0x%02x", c, (unsigned)ap[8]);
                    }
                }
            } else if (acmd == 0x0203u && amsz == 0x10u && ap[0x0au] == 4u) {
                int from_synth_worker = (__atomic_load_n(&g_af_beep_worker_tid_ok, __ATOMIC_ACQUIRE) != 0u &&
                                         pthread_equal(pthread_self(), g_af_beep_worker_tid) != 0) ? 1 : 0;
                if (!from_synth_worker &&
                    __atomic_load_n(&g_g5_af_beep_synth_active, __ATOMIC_ACQUIRE) == 0u) {
                    __atomic_store_n(&g_g5_af_beep_native_seen, 1u, __ATOMIC_RELEASE);
                }
            } else if (acmd == 0x0201u && amsz == 0x28u) {
                static volatile uint32_t s_audio_slot_cnt = 0u;
                uint32_t sc = __sync_add_and_fetch(&s_audio_slot_cnt, 1u);
                if (sc <= 32u) {
                    logf_("G5_AUDIO_SLOT #%u: slot=%u load=%u option=%u",
                          sc, (unsigned)ap[0x18u], (unsigned)ap[0x1au], (unsigned)ap[0x19u]);
                }
            }
        }
    }

    static volatile uint32_t g_vdf_hist_live_cnt = 0u;
    int is_vdf_hist = 0;
    uint8_t hist_en = 0u, hist_rep = 0u, hist_sgl = 0u;
    uint16_t hist_dmm_h = 0u;
    uint32_t hist_addr = 0u;
    if (msg != NULL && qid == 0x0059000eu) {
        msz = g_probe_osal_msg_size ? g_probe_osal_msg_size(msg) : 20u;
        const uint8_t *vp = (const uint8_t *)msg;
        if (msz >= 20u && g5_probe_u16le(&vp[0]) == 0x2001u && g5_probe_u16le(&vp[2]) == 0x0204u) {
            is_vdf_hist = 1;
            hist_en = vp[8];
            hist_rep = vp[9];
            hist_sgl = vp[10];
            hist_dmm_h = g5_probe_u16le(&vp[12]);
            hist_addr = g5_probe_u32le(&vp[16]);
        }
    }

#if ASTRA_ENABLE_IPC_PROBE
    uint32_t reply_qid = 0u;
    uint8_t hdr[24];
    memset(hdr, 0, sizeof(hdr));

    /* 先于投递读取消息头，防止接收方立即消费释放造成悬空访问 */
    int watch = (qid == 0x00030001u || qid == 0x0059000eu || qid == 0x0061003cu || qid == 0x0056000fu);
    if (watch && msg != NULL) {
        reply_qid = *(const uint32_t *)((uintptr_t)msg - 4u);
        if (msz == 0u) {
            msz = g_probe_osal_msg_size ? g_probe_osal_msg_size(msg) : 0u;
        }
        uint32_t copy_n = (msz > 0u && msz < 24u) ? msz : ((msz >= 24u) ? 24u : 8u);
        memcpy(hdr, msg, copy_n);
    }
#endif

    int rc = g_probe_osal_snd_msg ? g_probe_osal_snd_msg(qid, msg) : -1;

    if (rc == 0 && cam_tx_hdr_refreshed &&
        __atomic_exchange_n(&g_wbi_shutter_resync_pending, 0u, __ATOMIC_ACQ_REL) != 0u) {
        uint8_t w05, w99, we3;
        g5_ipc_shutter_hw_triplet(g5_effective_efcs_setting(), g5_want_silent_shutter(),
                                  g5_effective_shutter_type(), &w05, &w99, &we3);
        logf_("WBI_WAKE: post-wake shutter triplet resync (0x4105=%u 0x4099=%u 0x40e3=%u)",
              (unsigned)w05, (unsigned)w99, (unsigned)we3);
        g5_inject_shutter_triplet(w05, w99, we3);
    }

    if (sync_look_pp_after != 0) {
        g5_sync_live_creative_look_pp(sync_look_reason, (sync_look_pp_after < 0));
    }

    if (is_vdf_hist) {
        uint32_t hc = __sync_add_and_fetch(&g_vdf_hist_live_cnt, 1u);
        if (hc <= 16u || rc != 0) {
            logf_("G5_VDF_HIST_LIVE #%u: en=%u rep=%u sgl=%u dmm=0x%04x addr=0x%08x rc=%d",
                  hc, (unsigned)hist_en, (unsigned)hist_rep, (unsigned)hist_sgl,
                  (unsigned)hist_dmm_h, hist_addr, rc);
        }
    }

#if ASTRA_ENABLE_IPC_PROBE
    if (!watch || msg == NULL) {
        return rc;
    }

    if (qid == 0x00030001u) {
        uint8_t mtype = hdr[0];
        uint16_t pid = g5_probe_u16le(&hdr[2]);
        uint32_t seq = g5_probe_u32le(&hdr[4]);
        int is_exp = g5_probe_is_key_exposure_pid(pid);
        uint32_t c_all = __sync_add_and_fetch(&g_probe_g5_cam_tx_all, 1u);
        uint32_t c_exp = is_exp ? __sync_add_and_fetch(&g_probe_g5_cam_tx_exp, 1u) : 0u;
        if (c_all <= 80u || (is_exp && c_exp <= 200u) || rc != 0) {
            logf_("G5_CAM_TX #%u: reply=0x%08x sz=%u type=%u pid=0x%04x seq=0x%08x pay=[%02x %02x %02x %02x %02x %02x] rc=%d",
                  c_all, reply_qid, msz, (unsigned)mtype, pid, seq,
                  hdr[8], hdr[9], hdr[10], hdr[11], hdr[12], hdr[13], rc);
        }
    } else if (qid == 0x0059000eu) {
        uint16_t cate = g5_probe_u16le(&hdr[0]);
        uint16_t mid = g5_probe_u16le(&hdr[2]);
        if (mid == 0x0204u) {
            uint32_t ch = __sync_add_and_fetch(&g_probe_g5_vdf_tx_hist, 1u);
            if (ch <= 60u || rc != 0) {
                logf_("G5_VDF_TX_HIST #%u: reply=0x%08x sz=%u cate=0x%04x mid=0x%04x pay=[%02x %02x %02x %02x %02x %02x %02x %02x] rc=%d",
                      ch, reply_qid, msz, cate, mid,
                      hdr[8], hdr[9], hdr[10], hdr[11], hdr[12], hdr[13], hdr[14], hdr[15], rc);
            }
        } else if (mid != 0x0211u) {
            uint32_t ca = __sync_add_and_fetch(&g_probe_g5_vdf_tx_all, 1u);
            if (ca <= 30u || rc != 0) {
                logf_("G5_VDF_TX #%u: reply=0x%08x sz=%u cate=0x%04x mid=0x%04x pay=[%02x %02x %02x %02x %02x %02x %02x %02x] rc=%d",
                      ca, reply_qid, msz, cate, mid,
                      hdr[8], hdr[9], hdr[10], hdr[11], hdr[12], hdr[13], hdr[14], hdr[15], rc);
            }
        }
    } else if (qid == 0x0061003cu) {
        uint32_t cd = __sync_add_and_fetch(&g_probe_g5_dmm_tx, 1u);
        if (cd <= 30u || rc != 0) {
            uint32_t w0 = g5_probe_u32le(&hdr[0]);
            uint32_t w1 = g5_probe_u32le(&hdr[4]);
            logf_("G5_DMM_TX #%u: reply=0x%08x sz=%u w0=0x%08x w1=0x%08x rc=%d",
                  cd, reply_qid, msz, w0, w1, rc);
        }
    } else if (qid == 0x0056000fu) {
        uint32_t cs = __sync_add_and_fetch(&g_probe_g5_sdf_tx, 1u);
        if (cs <= 24u || rc != 0) {
            uint16_t subsys = g5_probe_u16le(&hdr[0]);
            uint16_t scmd   = g5_probe_u16le(&hdr[2]);
            uint16_t slen   = g5_probe_u16le(&hdr[4]);
            uint16_t op     = g5_probe_u16le(&hdr[8]);
            uint16_t h0     = g5_probe_u16le(&hdr[10]);
            uint16_t h1     = g5_probe_u16le(&hdr[12]);
            uint16_t h2     = g5_probe_u16le(&hdr[14]);
            uint16_t h3     = g5_probe_u16le(&hdr[16]);
            uint16_t h4     = g5_probe_u16le(&hdr[18]);
            logf_("G5_SDF_TX #%u: subsys=0x%04x cmd=0x%04x len=0x%04x op=0x%04x h=[0x%x 0x%x 0x%x 0x%x 0x%x] rc=%d",
                  cs, subsys, scmd, slen, op, h0, h1, h2, h3, h4, rc);
        }
    }
#endif /* ASTRA_ENABLE_IPC_PROBE */
    return rc;
}

static int g5_probe_appfw_osal_rcv_msg_tmo(uint32_t qid, void **out_msg, int32_t tmo, uintptr_t a3)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    g4pwr_check_wake_fallback_tick(g4pwr_mono_ms());
    int32_t eff_tmo = g4wls_adjust_async_rcv_tmo(lr, qid, g4ui60_adjust_rcv_tmo(lr, tmo));
    int rc = g_probe_osal_rcv_msg_tmo ? g_probe_osal_rcv_msg_tmo(qid, out_msg, eff_tmo, a3) : -1;
    if (eff_tmo != tmo && rc != 0) g4wls_on_async_rcv_tmo(lr, qid, eff_tmo, rc);
    if (qid != 0x00020002u) {
        return rc;
    }

    if (rc != 0) {
#if ASTRA_ENABLE_IPC_PROBE
        uint32_t ce = __sync_add_and_fetch(&g_probe_g5_cam_rx_err, 1u);
        if (ce <= 20u) {
            logf_("G5_CAM_RX_ERR #%u: tid=%ld tmo=%d rc=%d",
                  ce, (long)syscall(SYS_gettid), tmo, rc);
        }
#endif
        return rc;
    }

    if (out_msg != NULL && *out_msg != NULL) {
        uint8_t *msg_rw = (uint8_t *)(*out_msg);
        uint32_t msz = g_probe_osal_msg_size ? g_probe_osal_msg_size(msg_rw) : 0u;
        uint8_t mtype = msg_rw[0];
        uint16_t mid = (mtype == 0x11u) ? g5_probe_u16le(&msg_rw[4]) : g5_probe_u16le(&msg_rw[2]);

#if ASTRA_ENABLE_IPC_PROBE
        uint32_t src_qid = *(const uint32_t *)((uintptr_t)msg_rw - 4u);
        uint8_t b[36];
        memset(b, 0, sizeof(b));
        uint32_t copy_n = (msz > 0u && msz < 36u) ? msz : ((msz >= 36u) ? 36u : 12u);
        memcpy(b, msg_rw, copy_n);

        int is_exp = (mtype == 5u) || g5_probe_is_key_exposure_nid(mid);
        uint32_t ca = __sync_add_and_fetch(&g_probe_g5_cam_rx_all, 1u);
        uint32_t ce = is_exp ? __sync_add_and_fetch(&g_probe_g5_cam_rx_exp, 1u) : 0u;

        if (ca <= 60u || (is_exp && ce <= 200u)) {
            if (mid == 0x2040u) {
                logf_("G5_CAM_RX #%u: tid=%ld src=0x%08x sz=%u type=%u nid=0x%04x (NID_GAIN) gain_idx=0x%02x mode_flag=0x%02x b10..11=[%02x %02x]",
                      ca, (long)syscall(SYS_gettid), src_qid, msz, (unsigned)mtype, mid,
                      b[8], b[9], b[10], b[11]);
            } else if (mid == 0x2014u) {
                uint16_t num = g5_probe_u16le(&b[8]);
                uint32_t den = g5_probe_u32le(&b[12]);
                uint8_t flag23 = (copy_n >= 36u) ? b[35] : 0xffu;
                logf_("G5_CAM_RX #%u: tid=%ld src=0x%08x sz=%u type=%u nid=0x%04x (NID_SHUT_SPEED) num=%u den=%u flag23=%u",
                      ca, (long)syscall(SYS_gettid), src_qid, msz, (unsigned)mtype, mid,
                      num, den, (unsigned)flag23);
            } else if (mid == 0x2023u) {
                uint16_t fno = g5_probe_u16le(&b[8]);
                uint16_t fno_min = g5_probe_u16le(&b[14]);
                uint16_t fno_max = g5_probe_u16le(&b[16]);
                logf_("G5_CAM_RX #%u: tid=%ld src=0x%08x sz=%u type=%u nid=0x%04x (NID_FNO) fno=%u fno_min=%u fno_max=%u",
                      ca, (long)syscall(SYS_gettid), src_qid, msz, (unsigned)mtype, mid,
                      fno, fno_min, fno_max);
            } else {
                logf_("G5_CAM_RX #%u: tid=%ld src=0x%08x sz=%u type=%u id=0x%04x pay=[%02x %02x %02x %02x %02x %02x %02x %02x]",
                      ca, (long)syscall(SYS_gettid), src_qid, msz, (unsigned)mtype, mid,
                      b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
            }
        }
#endif /* ASTRA_ENABLE_IPC_PROBE */

        g4optics_diag_log_nid_2014_2040(mtype, mid, msg_rw, msz);
        if (mtype == 6u && mid == 0x203eu && msz >= 9u) {
            static volatile uint32_t s_203e_log_cnt = 0u;
            uint32_t sc = __sync_add_and_fetch(&s_203e_log_cnt, 1u);
            if (sc <= 64u) {
                logf_("G5_CAM_RX_203E #%u: sz=%u st=%u hdmi=%d",
                      sc, msz, (unsigned)msg_rw[8], g4usb_is_hdmi_connected());
            }
        }
        if (mtype == 6u && mid == 0x2006u && msz >= 0x84u && !g4astra_is_safe_mode()) {
            g5_handle_nid_2006_af_beep(msg_rw, msz);
        }
        if (mtype == 6u && mid == 0x2040u) {
            uint8_t raw_idx = 0u, raw_flag = 0u, norm_idx = 0u;
            if (g5_normalize_nid_2040_gain_inplace(msg_rw, msz, &raw_idx, &raw_flag, &norm_idx)) {
                uint32_t fc = __sync_add_and_fetch(&g_probe_g5_gain_fix_cnt, 1u);
                if (fc <= 60u || (fc % 50u) == 0u)
                    logf_("G5_CAM_RX_FIX_GAIN #%u: raw=(idx=0x%02x,flag=0x%02x) -> norm=(idx=0x%02x,flag=0x%02x)",
                          fc, raw_idx, raw_flag, norm_idx, msg_rw[9]);
            }
        } else if (mtype == 6u && mid == 0x204eu && msz >= 0x5b9u) {
            if (g5_rewrite_nid_204e_g4_to_g5_inplace(msg_rw, msz)) {
                uint32_t fc = __sync_add_and_fetch(&g_probe_g5_204e_fix_cnt, 1u);
                if (fc <= 20u || (fc % 50u) == 0u) {
                    logf_("G5_CAM_RX_FIX_204E #%u: aligned (sz=%u, 0x2037 +1B, 0x20b4->0x20b5)", fc, msz);
                }
            }
            if (!g4astra_is_safe_mode()) {
                g4optics_sync_iso_and_qfhd_runtime(g_appfw_base, 1);
            }
        } else if (mtype == 6u && mid == 0x20b5u && msz >= 9u) {
            uint8_t st = msg_rw[8];
            int now_act = (st != 0u) ? 1 : 0;
            int prev_act = __atomic_exchange_n(&g_g5_movie_refocus_trk_active, now_act, __ATOMIC_ACQ_REL);
            static volatile uint32_t s_20b5_log_cnt = 0u;
            uint32_t bc = __sync_add_and_fetch(&s_20b5_log_cnt, 1u);
            if (bc <= 64u) {
                logf_("G5_CAM_RX_20B5 #%u: sz=%u st=%u (act %d->%d)",
                      bc, msz, (unsigned)st, prev_act, now_act);
            }
            if (now_act != prev_act && !g4astra_is_safe_mode()) {
                g5_inject_nid_2037_movie_tracking(now_act);
            }
        } else if (mtype == 6u && (mid == 0x2014u || mid == 0x2037u)) {
            uint32_t pad_off = (mid == 0x2014u) ? 35u : 13u;
            uint8_t tail_val = 0u;
            if (mid == 0x2037u && msz >= 13u) {
                static int s_g5_touch_trk_active = 0;
                int s1_down = g4pwr_is_s1_marked_down();
                int mv_trk = __atomic_load_n(&g_g5_movie_refocus_trk_active, __ATOMIC_ACQUIRE);
                if (mv_trk != 0) {
                    if (msg_rw[9] != 0u || msg_rw[12] != 0u) {
                        __atomic_store_n(&g_g5_movie_trk_seen_obj, 1, __ATOMIC_RELEASE);
                    } else if (__atomic_load_n(&g_g5_movie_trk_seen_obj, __ATOMIC_ACQUIRE) != 0 &&
                               msg_rw[8] == 0u) {
                        __atomic_store_n(&g_g5_movie_trk_seen_obj, 0, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_g5_movie_refocus_trk_active, 0, __ATOMIC_RELEASE);
                        mv_trk = 0;
                        g5_inject_nid_20b5_movie_tracking(0);
                    }
                }
                tail_val = g5_synthesize_nid_2037_tail_ex(
                    msg_rw, msz, s1_down, mv_trk, &s_g5_touch_trk_active);
                static volatile uint32_t s_2037_log_cnt = 0u;
                uint32_t tc = __sync_add_and_fetch(&s_2037_log_cnt, 1u);
                if (tc <= 32u || tail_val != 0u) {
                    if (tc <= 64u) {
                        logf_("G5_CAM_RX_2037 #%u: sz=%u face=%u obj=%u m12=%u s1=%d mv_trk=%d -> b13=%u (touch_act=%d)",
                              tc, msz, (unsigned)msg_rw[8], (unsigned)msg_rw[9], (unsigned)msg_rw[12],
                              s1_down, mv_trk, (unsigned)tail_val, s_g5_touch_trk_active);
                    }
                }
            }
            if (msz > pad_off) {
                msg_rw[pad_off] = tail_val;
                uint32_t fc = __sync_add_and_fetch(&g_probe_g5_rxpad_fix_cnt, 1u);
                if (fc <= 30u || (fc % 100u) == 0u) {
                    logf_("G5_CAM_RX_FIX_PAD #%u: mid=0x%04x inplace sz=%u set[%u]=%u",
                          fc, (unsigned)mid, msz, pad_off, (unsigned)tail_val);
                }
            } else if (msz == pad_off && g_probe_osal_valloc_msg_wait && g_probe_osal_free_msg) {
                void *new_msg = NULL;
                uint32_t new_sz = pad_off + 1u;
                if (g_probe_osal_valloc_msg_wait(qid, &new_msg, new_sz, 1u) == 0 && new_msg != NULL) {
                    *(uint32_t *)((uintptr_t)new_msg - 4u) = *(const uint32_t *)((uintptr_t)msg_rw - 4u);
                    memcpy(new_msg, msg_rw, msz);
                    ((uint8_t *)new_msg)[msz] = tail_val;
                    (void)g_probe_osal_free_msg(qid, msg_rw);
                    *out_msg = new_msg;
                    uint32_t fc = __sync_add_and_fetch(&g_probe_g5_rxpad_fix_cnt, 1u);
                    if (fc <= 30u || (fc % 100u) == 0u) {
                        logf_("G5_CAM_RX_FIX_PAD #%u: mid=0x%04x %uB -> %uB (tail=%u)",
                              fc, (unsigned)mid, msz, new_sz, (unsigned)tail_val);
                    }
                }
            }
        } else if (mtype == 4u && mid == 0x1006u) {
            static pthread_mutex_t s_burst_lock = PTHREAD_MUTEX_INITIALIZER;
            static g5_nid_1006_burst_stats_t g_nid_1006_burst_stats = {0};
            uint32_t cap_id  = (msz >= 0x10u)  ? g5_probe_u32le(&msg_rw[0x0cu])  : 0u;
            uint32_t jpg_h0  = (msz >= 0xb8u)  ? g5_probe_u32le(&msg_rw[0xb4u])  : 0u;
            uint32_t jpg_h1  = (msz >= 0x138u) ? g5_probe_u32le(&msg_rw[0x134u]) : 0u;
            uint32_t raw_h0  = (msz >= 0x168u) ? g5_probe_u32le(&msg_rw[0x164u]) : 0u;
            uint32_t g4_fmt  = (msz >= 0x28cu) ? g5_probe_u32le(&msg_rw[0x288u]) : 0xffffffffu;
            uint32_t raw_2a8 = (msz >= 0x2acu) ? g5_probe_u32le(&msg_rw[0x2a8u]) : 0xffffffffu;
            if (msz >= 0x2acu) {
                if (g4_fmt == 1u || g4_fmt == 2u) {
                    static volatile uint32_t s_raw_diag_cnt = 0u;
                    uint32_t rc_diag = __sync_add_and_fetch(&s_raw_diag_cnt, 1u);
                    if (rc_diag <= 16u) {
                        const uint8_t *ri = &msg_rw[0x164u];
                        logf_("G5_RAW_1006_AREAS #%u: fmt=%u thum=(%u,%u) dev=[%u,%u,%u,%u,%u,%u] scn=(%u,%u) main=(%u,%u) add=(%u,%u)",
                              rc_diag, g4_fmt,
                              (unsigned)g5_probe_u16le(&ri[0x80u]), g5_probe_u32le(&ri[0x88u]),
                              g5_probe_u32le(&ri[0x98u]), g5_probe_u32le(&ri[0xa8u]),
                              g5_probe_u32le(&ri[0xb8u]), g5_probe_u32le(&ri[0xc8u]),
                              g5_probe_u32le(&ri[0xd8u]), g5_probe_u32le(&ri[0xe8u]),
                              (unsigned)g5_probe_u16le(&ri[0xf0u]), g5_probe_u32le(&ri[0xf8u]),
                              (unsigned)g5_probe_u16le(&ri[0x100u]), g5_probe_u32le(&ri[0x108u]),
                              (unsigned)g5_probe_u16le(&ri[0x110u]), g5_probe_u32le(&ri[0x118u]));
                    }
                }
                uint8_t tmp1006[0x2ccu];
                uint32_t out_sz = 0u;
                if (g5_rewrite_nid_1006_g4_to_g5(msg_rw, msz, tmp1006, &out_sz)) {
                    if (msz >= 0x2ccu) {
                        memcpy(msg_rw, tmp1006, 0x2ccu);
                        uint32_t fc = __sync_add_and_fetch(&g_probe_g5_1006_fix_cnt, 1u);
                        pthread_mutex_lock(&s_burst_lock);
                        uint32_t pk = g5_nid_1006_record_burst(&g_nid_1006_burst_stats, g5_msec_now(), 1);
                        pthread_mutex_unlock(&s_burst_lock);
                        logf_("G5_CAM_RX_FIX_1006 #%u: inplace sz=%u cap=0x%x fmt=%u (was_2a8=0x%x) jpg=[0x%x,0x%x] raw=0x%x burst_peak=%u/s",
                              fc, msz, cap_id, g4_fmt, raw_2a8, jpg_h0, jpg_h1, raw_h0, pk);
                    } else if (g_probe_osal_valloc_msg_wait && g_probe_osal_free_msg) {
                        void *new_msg = NULL;
                        int alloc_rc = g_probe_osal_valloc_msg_wait(qid, &new_msg, 0x2ccu, 1u);
                        if (alloc_rc == 0 && new_msg != NULL) {
                            *(uint32_t *)((uintptr_t)new_msg - 4u) = *(const uint32_t *)((uintptr_t)msg_rw - 4u);
                            memcpy(new_msg, tmp1006, 0x2ccu);
                            (void)g_probe_osal_free_msg(qid, msg_rw);
                            *out_msg = new_msg;
                            uint32_t fc = __sync_add_and_fetch(&g_probe_g5_1006_fix_cnt, 1u);
                            pthread_mutex_lock(&s_burst_lock);
                            uint32_t pk = g5_nid_1006_record_burst(&g_nid_1006_burst_stats, g5_msec_now(), 2);
                            pthread_mutex_unlock(&s_burst_lock);
                            logf_("G5_CAM_RX_FIX_1006 #%u: realloc %u->716 cap=0x%x fmt=%u (was_2a8=0x%x) jpg=[0x%x,0x%x] raw=0x%x burst_peak=%u/s",
                                  fc, msz, cap_id, g4_fmt, raw_2a8, jpg_h0, jpg_h1, raw_h0, pk);
                        } else {
                            pthread_mutex_lock(&s_burst_lock);
                            (void)g5_nid_1006_record_burst(&g_nid_1006_burst_stats, g5_msec_now(), 3);
                            pthread_mutex_unlock(&s_burst_lock);
                            logf_("G5_CAM_RX_FIX_1006 WARN: valloc(716) failed rc=%d sz=%u", alloc_rc, msz);
                        }
                    } else {
                        pthread_mutex_lock(&s_burst_lock);
                        (void)g5_nid_1006_record_burst(&g_nid_1006_burst_stats, g5_msec_now(), 3);
                        pthread_mutex_unlock(&s_burst_lock);
                        logf_("G5_CAM_RX_FIX_1006 WARN: valloc/free unavailable sz=%u", msz);
                    }
                } else {
                    pthread_mutex_lock(&s_burst_lock);
                    (void)g5_nid_1006_record_burst(&g_nid_1006_burst_stats, g5_msec_now(), 3);
                    pthread_mutex_unlock(&s_burst_lock);
                    logf_("G5_CAM_RX_FIX_1006 SKIP: sz=%u cap=0x%x g4_fmt=0x%x raw_2a8=0x%x jpg=[0x%x,0x%x] raw=0x%x",
                          msz, cap_id, g4_fmt, raw_2a8, jpg_h0, jpg_h1, raw_h0);
                }
            } else {
                pthread_mutex_lock(&s_burst_lock);
                (void)g5_nid_1006_record_burst(&g_nid_1006_burst_stats, g5_msec_now(), 4);
                pthread_mutex_unlock(&s_burst_lock);
                logf_("G5_CAM_RX_FIX_1006 SHORT: sz=%u", msz);
            }
        }
    }
    return rc;
}

#if ASTRA_ENABLE_IPC_PROBE
static int g4_probe_libobj_osal_rcv_msg_tmo(uint32_t qid, void **out_msg, int32_t tmo, uintptr_t a3)
{
    int rc = g_probe_osal_rcv_msg_tmo ? g_probe_osal_rcv_msg_tmo(qid, out_msg, tmo, a3) : -1;
    if (qid == 0x00020002u) {
        uint32_t c = __sync_add_and_fetch(&g_probe_g4_steal_rx, 1u);
        if (c <= 40u || (c % 100u) == 0u) {
            uint32_t src_qid = 0, msz = 0;
            uint8_t mtype = 0;
            uint16_t mid = 0;
            if (rc == 0 && out_msg != NULL && *out_msg != NULL) {
                const uint8_t *msg = (const uint8_t *)(*out_msg);
                src_qid = *(const uint32_t *)((uintptr_t)msg - 4u);
                msz = g_probe_osal_msg_size ? g_probe_osal_msg_size(msg) : 0u;
                mtype = msg[0];
                mid = (mtype == 0x11u) ? g5_probe_u16le(&msg[4]) : g5_probe_u16le(&msg[2]);
            }
            logf_("G4_CAM_STEAL_RX #%u: tid=%ld src=0x%08x sz=%u type=%u id=0x%04x tmo=%d rc=%d",
                  c, (long)syscall(SYS_gettid), src_qid, msz, (unsigned)mtype, mid, tmo, rc);
        }
    }
    return rc;
}

static int g4_probe_libobj_osal_snd_msg(uint32_t qid, void *msg)
{
    uint32_t reply_qid = 0, msz = 0;
    uint8_t hdr[8];
    memset(hdr, 0, sizeof(hdr));
    if (qid == 0x00030001u && msg != NULL) {
        reply_qid = *(const uint32_t *)((uintptr_t)msg - 4u);
        msz = g_probe_osal_msg_size ? g_probe_osal_msg_size(msg) : 0u;
        uint32_t copy_n = (msz > 0u && msz < 8u) ? msz : 8u;
        memcpy(hdr, msg, copy_n);
    }

    int rc = g_probe_osal_snd_msg ? g_probe_osal_snd_msg(qid, msg) : -1;

    if (qid == 0x00030001u && msg != NULL) {
        uint32_t c = __sync_add_and_fetch(&g_probe_g4_cam_tx, 1u);
        if (c <= 40u) {
            uint8_t mtype = hdr[0];
            uint16_t pid = g5_probe_u16le(&hdr[2]);
            logf_("G4_CAM_TX #%u: tid=%ld reply=0x%08x sz=%u type=%u pid=0x%04x rc=%d",
                  c, (long)syscall(SYS_gettid), reply_qid, msz, (unsigned)mtype, pid, rc);
        }
    }
    return rc;
}
#endif /* ASTRA_ENABLE_IPC_PROBE */

static void g5_install_osal_ipc_probe(uintptr_t app_base, uintptr_t libobj_base)
{
    void *h_uipc = dlopen("libosal_uipc.so", RTLD_NOLOAD | RTLD_LAZY);
    if (!g_probe_osal_snd_msg) {
        g_probe_osal_snd_msg = (g5_osal_snd_msg_fn_t)dlsym(RTLD_DEFAULT, "osal_snd_msg");
        if (!g_probe_osal_snd_msg && h_uipc) {
            g_probe_osal_snd_msg = (g5_osal_snd_msg_fn_t)dlsym(h_uipc, "osal_snd_msg");
        }
    }
    if (!g_probe_osal_rcv_msg_tmo) {
        g_probe_osal_rcv_msg_tmo = (g5_osal_rcv_msg_tmo_fn_t)dlsym(RTLD_DEFAULT, "osal_rcv_msg_tmo");
        if (!g_probe_osal_rcv_msg_tmo && h_uipc) {
            g_probe_osal_rcv_msg_tmo = (g5_osal_rcv_msg_tmo_fn_t)dlsym(h_uipc, "osal_rcv_msg_tmo");
        }
    }
    if (!g_probe_osal_msg_size) {
        g_probe_osal_msg_size = (g5_osal_msg_size_fn_t)dlsym(RTLD_DEFAULT, "osal_msg_size");
        if (!g_probe_osal_msg_size && h_uipc) {
            g_probe_osal_msg_size = (g5_osal_msg_size_fn_t)dlsym(h_uipc, "osal_msg_size");
        }
    }
    if (!g_probe_osal_valloc_msg_wait) {
        g_probe_osal_valloc_msg_wait = (g5_osal_valloc_msg_wait_fn_t)dlsym(RTLD_DEFAULT, "osal_valloc_msg_wait");
        if (!g_probe_osal_valloc_msg_wait && h_uipc) {
            g_probe_osal_valloc_msg_wait = (g5_osal_valloc_msg_wait_fn_t)dlsym(h_uipc, "osal_valloc_msg_wait");
        }
    }
    if (!g_probe_osal_free_msg) {
        g_probe_osal_free_msg = (g5_osal_free_msg_fn_t)dlsym(RTLD_DEFAULT, "osal_free_msg");
        if (!g_probe_osal_free_msg && h_uipc) {
            g_probe_osal_free_msg = (g5_osal_free_msg_fn_t)dlsym(h_uipc, "osal_free_msg");
        }
    }

    if (app_base != 0) {
        if (g_probe_osal_snd_msg) {
            hook_got_slot(app_base, 0x0377b3b0u, (void *)g5_probe_appfw_osal_snd_msg, "appFw.so GOT[osal_snd_msg]");
        }
        if (g_probe_osal_rcv_msg_tmo) {
            hook_got_slot(app_base, 0x0377ae68u, (void *)g5_probe_appfw_osal_rcv_msg_tmo, "appFw.so GOT[osal_rcv_msg_tmo]");
        }
    }
#if ASTRA_ENABLE_IPC_PROBE
    if (libobj_base != 0) {
        if (g_probe_osal_snd_msg) {
            hook_got_slot(libobj_base, 0x013da3f4u, (void *)g4_probe_libobj_osal_snd_msg, "libObj.so GOT[osal_snd_msg]");
        }
        if (g_probe_osal_rcv_msg_tmo) {
            hook_got_slot(libobj_base, 0x013da21cu, (void *)g4_probe_libobj_osal_rcv_msg_tmo, "libObj.so GOT[osal_rcv_msg_tmo]");
        }
    }
#else
    (void)libobj_base;
#endif
    logf_("OSAL_PROBE: CamUserIf 协议桥接与探针就绪 (probe=%d snd=%p rcv=%p sz=%p valloc=%p free=%p)",
          (int)ASTRA_ENABLE_IPC_PROBE,
          (void *)g_probe_osal_snd_msg, (void *)g_probe_osal_rcv_msg_tmo,
          (void *)g_probe_osal_msg_size, (void *)g_probe_osal_valloc_msg_wait, (void *)g_probe_osal_free_msg);
}

/* 拦截 appFw.so GOT[GRM_fbrmCheckUpdateFinished]：观测硬件刷新完成门控，QEMU 下若被硬件缺口卡住则放行，真机下透传真实状态 */
static int g5_hook_grm_check_update_finished(void) {
    int rc = g_orig_grm_check_update ? g_orig_grm_check_update() : 0;
    uint32_t c = __sync_add_and_fetch(&g_grm_chk_cnt, 1);
#ifdef ZVE10_REAL_DEVICE
    rc = g4pwr_filter_grm_chk(rc);
    if (c <= 5 || (rc != 0 && (c % 3000) == 0)) {
        logf_("G5_GRM_CHECK_UPDATE_REAL #%u: orig_rc=%d (透传真机硬件结果)", c, rc);
    }
    return rc;
#else
    if (c <= 15 || (c % 200) == 0) {
        logf_("G5_GRM_CHECK_UPDATE #%u: orig_rc=%d%s", c, rc, (rc != 0) ? " -> 放行(0)" : "");
    }
    /* appFw+0x54f2ae 仅在 GRM_fbrmCheckUpdateFinished()==0 时才允许进入 drawFramebuffer */
    return (rc != 0) ? 0 : rc;
#endif
}

/* 拦截 appFw.so GOT[GraphicsEngine::drawFramebuffer]：观测主循环是否实际触达渲染入口 */
static void g5_hook_appfw_draw_framebuffer(void *ge) {
    uint32_t c = __sync_add_and_fetch(&g_draw_fb_cnt, 1);
#ifdef ZVE10_REAL_DEVICE
    if (c <= 5 || (c % 1000) == 0) {
        logf_("G5_APPFW_DRAWFB #%u: ge=%p", c, ge);
    }
#else
    if (c <= 15 || (c % 200) == 0) {
        logf_("G5_APPFW_DRAWFB #%u: ge=%p", c, ge);
    }
#endif
    if (g_orig_draw_framebuffer) {
        g_orig_draw_framebuffer(ge);
    }
    g4pwr_on_stdosd_upd(NULL);
    (void)g4liro_poll_frame_tick(c, (uint8_t)g4astra_cfg_get_yap_grain());
#ifndef ZVE10_REAL_DEVICE
    g4sched_on_frame_drawn(c);
#endif
}

static void dump_maps_summary(void)
{
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return;
    char line[256];
    logf_("=== /proc/self/maps (可执行段摘要) ===");
    while (fgets(line, sizeof line, fp)) {
        if (strstr(line, "r-xp") && (strstr(line, ".so") || strstr(line, ".elf"))) {
            size_t len = strlen(line);
            if (len > 0 && line[len - 1] == '\n') line[len - 1] = 0;
            logf_("  MAP: %s", line);
        }
    }
    fclose(fp);
    logf_("=== END MAPS ===");
}

/* =========================================================================
 * 四代宿主 RM 线程唤醒停靠 + 五代 vdf_if 同步驱动钩子
 * 解决:
 *   1) 四代 libObj.so 启动期残留线程 TID=142 在 0x775120 阻塞并独占 kernel mlock(2),
 *      导致五代 libOb5.so 的 RM 线程 TID=193 卡死在 ioctl(0xc0048211) 无法消费队列与 Present.
 *   2) 五代 vdf_if_port_send_break/exec/mute 及 OSDPin::send 等待不存在的远端协处理器
 *      0x0061003c 回执信号量 (0x3c8fb4/fc0/fac/fbc), 导致主 UI 线程在 DRAWFB 后卡死.
 * ========================================================================= */
static volatile int g_g4_rm_parked = 0;

#ifdef ZVE10_REAL_DEVICE
static pthread_mutex_t g_g4_rm_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_g4_rm_cv = PTHREAD_COND_INITIALIZER;
static volatile int    g_g4_rm_allow_exit = 0;
static uintptr_t       g_libobj_base_real = 0;
static void           *g_hLibObj_real = NULL;
#ifndef ZVE10_USB_SANDBOX
static volatile int    g_g4_handoff_done = 0;
#endif
static const char *volatile g_real_handoff_stage = "init";

/* 真机条件下令停靠的 Gen4 RM 线程在允许退出后主动 pthread_exit，使 libObj:0x774111 pthread_join 零死锁回收 */
static uintptr_t g4_real_park_or_exit(const char *tag)
{
    pthread_mutex_lock(&g_g4_rm_mtx);
    g_g4_rm_parked = 1;
    if (!g_g4_rm_allow_exit) {
        logf_("G4_RM_PARK: 四代 RM 线程进入 %s 条件停靠等待释放信号...", tag);
        while (!g_g4_rm_allow_exit) {
            pthread_cond_wait(&g_g4_rm_cv, &g_g4_rm_mtx);
        }
    }
    pthread_mutex_unlock(&g_g4_rm_mtx);
    logf_("G4_RM_PARK: 四代 RM 线程从 %s 正常退出，交还 /dev/dmpgles2 与 /dev/mem", tag);
    pthread_exit(NULL);
    return 0;
}

static uintptr_t g4_hook_rm_wait(uintptr_t engine, uintptr_t b, uintptr_t c, uintptr_t d)
{
    (void)engine; (void)b; (void)c; (void)d;
    return g4_real_park_or_exit("rm_wait");
}

static uintptr_t g4_hook_wait_sig(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    (void)a; (void)b; (void)c; (void)d;
    return g4_real_park_or_exit("rm_wait_sig");
}
#else
static uintptr_t g4_hook_rm_wait(uintptr_t engine, uintptr_t b, uintptr_t c, uintptr_t d)
{
    (void)engine; (void)b; (void)c; (void)d;
    return 0x40000000u;
}

static uintptr_t g4_hook_wait_sig(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    (void)a; (void)b; (void)c; (void)d;
    g_g4_rm_parked = 1;
    logf_("G4_RM_PARK: 四代 libObj RM 线程已释放 mlock(2) 并安全休眠，不再抢占 /dev/sugilite 与 rqueue");
    for (;;) sleep(3600);
    return 0;
}
#endif

static void g4_wake_noop_sighandler(int sig)
{
    (void)sig;
}

static void park_libobj_rm_thread(uintptr_t libobj_base)
{
    static const unsigned char exp_wait[8] = {0xf0, 0xb5, 0x83, 0xb0, 0x44, 0x1e, 0x00, 0xaf};
    static const unsigned char exp_sig[8]  = {0xf0, 0xb5, 0x83, 0xb0, 0x00, 0xaf, 0x12, 0x4d};
    const void *p_wait = (const void *)(libobj_base + 0x775120u);
    const void *p_sig  = (const void *)(libobj_base + 0x7755b0u);

    if (memcmp(p_wait, exp_wait, 8) == 0) {
        patch_thumb_jump((void *)(libobj_base + 0x775121u), (void *)g4_hook_rm_wait, "libObj:rm_wait");
    } else {
        logf_("G4_RM_PARK: libObj:rm_wait 前言不匹配，跳过");
    }
    if (memcmp(p_sig, exp_sig, 8) == 0) {
        patch_thumb_jump((void *)(libobj_base + 0x7755b1u), (void *)g4_hook_wait_sig, "libObj:rm_wait_sig");
    } else {
        logf_("G4_RM_PARK: libObj:rm_wait_sig 前言不匹配，跳过");
    }

    /* 仅向 wchan=sugilite_ioctl 的四代线程发一次无 SA_RESTART 的 SIGUSR2，促使其交出 mlock(2) 并停靠 */
    struct sigaction sa_new, sa_old;
    memset(&sa_new, 0, sizeof sa_new);
    sa_new.sa_handler = g4_wake_noop_sighandler;
    sigemptyset(&sa_new.sa_mask);
    sa_new.sa_flags = 0; /* 禁用 SA_RESTART 以中断阻塞 ioctl */
    sigaction(SIGUSR2, &sa_new, &sa_old);

    long self_tid = (long)syscall(224);
    pid_t pid = getpid();
    /* 真机实测 3 轮重试后两轮均无效且额外耗费 ~0.84s，收敛为 1 轮 */
    for (int round = 0; round < 1 && !g_g4_rm_parked; round++) {
        DIR *dir = opendir("/proc/self/task");
        int kicked = 0;
        if (dir) {
            struct dirent *de;
            while ((de = readdir(dir)) != NULL) {
                if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
                long tid = atol(de->d_name);
                if (tid <= 0 || tid == self_tid) continue;
                char wpath[96], wbuf[64] = {0};
                snprintf(wpath, sizeof wpath, "/proc/self/task/%ld/wchan", tid);
                int wfd = open(wpath, O_RDONLY);
                if (wfd >= 0) {
                    int n = read(wfd, wbuf, sizeof wbuf - 1);
                    close(wfd);
                    if (n > 0 && strstr(wbuf, "sugilite")) {
                        logf_("G4_RM_PARK: 发现四代阻塞线程 TID=%ld (wchan=%s)，发送 SIGUSR2 唤醒交锁...", tid, wbuf);
                        syscall(268 /* __NR_tgkill */, pid, tid, SIGUSR2);
                        kicked++;
                    }
                }
            }
            closedir(dir);
        }
        if (!kicked) break;
        for (int ms = 0; ms < 20 && !g_g4_rm_parked; ms++) {
            usleep(10000);
        }
    }
    sigaction(SIGUSR2, &sa_old, NULL);
    logf_("G4_RM_PARK: 初始化完成 parked=%d", g_g4_rm_parked);
}

#define G4HOST_TARGET_QEMU_PHASE_HOOKS
#include "g4host_target_qemu.h"
#undef G4HOST_TARGET_QEMU_PHASE_HOOKS

static void logf_(const char *fmt, ...)
{
    char buf[512];
    struct timeval tv;
    gettimeofday(&tv, NULL);
    int n = snprintf(buf, sizeof buf, "[%s +%ld.%03ld] ", g_runid, (long)tv.tv_sec, (long)(tv.tv_usec / 1000));
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(buf + n, sizeof buf - n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    int fd = __atomic_load_n(&g_logfd, __ATOMIC_ACQUIRE);
    pthread_mutex_lock(&g_logmu);
#if !defined(ZVE10_REAL_DEVICE) || defined(ZVE10_USB_SANDBOX) || ASTRA_ENABLE_IPC_PROBE
    (void)write(2, buf, n); /* 实时输出至控制台/QEMU串口 */
#else
    if (fd < 0) { (void)write(2, buf, n); }
#endif
    if (fd >= 0) { (void)write(fd, buf, n); /* 生产优化：去除 fsync，由内核 page cache 异步刷入 Flash，彻底消除 Flash I/O 阻塞 */ }
    pthread_mutex_unlock(&g_logmu);
}

static void logf_flush_sync(void)
{
    int fd = __atomic_load_n(&g_logfd, __ATOMIC_ACQUIRE);
    if (fd >= 0) {
        (void)fsync(fd);
    }
}

static int read_int(const char *path, int dflt)
{
    char b[16] = {0};
    int fd = open(path, O_RDONLY);
    if (fd < 0) return dflt;
    int n = read(fd, b, sizeof b - 1);
    close(fd);
    return n > 0 ? atoi(b) : dflt;
}

static int write_int(const char *path, int v)
{
    char b[16];
    int n = snprintf(b, sizeof b, "%d\n", v);
    return n > 0 && (size_t)n < sizeof b && g4astra_write_atomic_buf(path, b, (size_t)n) == 0;
}

/* =========================================================================
 * libObj.so 宿主并发线程与析构保护：Context 单例桩
 * 解决 im.elf 并发后台服务线程及 libra::RecordPtr 析构因原厂四代
 * Application_System_Init 被跳过而调用 0x854690 (GetContext) 导致的 pc=(nil) 空指针段错误。
 * ========================================================================= */
static uint32_t s_dummy_vtable[256];
static uint8_t  s_dummy_context_blob[65536] __attribute__((aligned(8)));

static uint32_t dummy_vfunc_noop(void *this_ptr, ...)
{
    (void)this_ptr;
    return 0;
}

static void *dummy_context_getter(void)
{
    return (void *)s_dummy_context_blob;
}

static void install_g4_key_intercept(uintptr_t libobj_base);

__attribute__((minsize, cold))
static int match_ctx_getter_sig(uintptr_t va)
{
    const uint16_t *h = (const uint16_t *)va;
    return h[0] == 0x4b02u && h[1] == 0xb580u && h[2] == 0x447bu && h[3] == 0xaf00u &&
           h[16] == 0x4b03u && h[17] == 0xb580u && h[18] == 0x447bu && h[19] == 0x681bu;
}

__attribute__((minsize, cold))
static void init_libobj_context_stub(void)
{
    /* 1. 初始化虚表与大容量全零安全对象结构 (ASTRA-06 彻底免疫修复) */
    memset(s_dummy_context_blob, 0, sizeof(s_dummy_context_blob));
    for (int i = 0; i < 256; i++) {
        s_dummy_vtable[i] = (uint32_t)(uintptr_t)dummy_vfunc_noop;
    }

    uint32_t *ctx = (uint32_t *)s_dummy_context_blob;
    /* context 自身头部作为拥有虚表的对象 */
    ctx[0] = (uint32_t)(uintptr_t)s_dummy_vtable;

    /* context 内部划分出足够大的全零子对象池 (每个区域 4KB，头部均带有安全虚表) */
    uint32_t *sub_obj_common = (uint32_t *)(s_dummy_context_blob + 4096);
    sub_obj_common[0] = (uint32_t)(uintptr_t)s_dummy_vtable;

    uint32_t *sub_obj_10 = (uint32_t *)(s_dummy_context_blob + 8192);
    sub_obj_10[0] = (uint32_t)(uintptr_t)s_dummy_vtable;

    uint32_t *sub_obj_30 = (uint32_t *)(s_dummy_context_blob + 12288);
    sub_obj_30[0] = (uint32_t)(uintptr_t)s_dummy_vtable;

    /* 16KB 区域作为 0x40 系列 sub_obj (用于 +0x40, +0x44，彻底杜绝 0x85374c SIGSEGV 空指针！) */
    uint32_t *sub_obj_40 = (uint32_t *)(s_dummy_context_blob + 16384);
    sub_obj_40[0] = (uint32_t)(uintptr_t)s_dummy_vtable;

    /* 补齐 ctx[0x04..0xfc] 全部指针槽位，并覆盖 libObj+0x85470c..0x85474a 等全部 getter 访问 */
#pragma clang loop unroll(disable)
    for (size_t off = 0x04u; off < 0x100u; off += 4u) {
        ctx[off / 4u] = (uint32_t)(uintptr_t)sub_obj_common;
    }
    ctx[0x10 / 4] = (uint32_t)(uintptr_t)sub_obj_10;

    /* 严格保持 +0x20 整个 4 字节槽位为 0，防止 0x8547c6 ldrb r4, [r0, #0x20] 触发数组循环越界 */
    ctx[0x20 / 4] = 0u;

    ctx[0x30 / 4] = (uint32_t)(uintptr_t)sub_obj_30;
    ctx[0x34 / 4] = (uint32_t)(uintptr_t)sub_obj_30;
    ctx[0x38 / 4] = (uint32_t)(uintptr_t)sub_obj_30;
    ctx[0x3c / 4] = (uint32_t)(uintptr_t)sub_obj_30;

    /* +0x40 与 +0x44 (ASTRA-06 崩溃直接诱因：0x85374c ldr r3, [r5]) */
    ctx[0x40 / 4] = (uint32_t)(uintptr_t)sub_obj_40;
    ctx[0x44 / 4] = (uint32_t)(uintptr_t)sub_obj_40;

    /* 2. 获取 libObj.so 加载句柄 */
    void *hObj = dlopen(LIBDIR "libObj.so", RTLD_NOLOAD | RTLD_LAZY);
    if (!hObj) {
        hObj = dlopen(LIBDIR "libObj.so", RTLD_LAZY | RTLD_GLOBAL);
    }
    if (!hObj) {
        logf_("STUB: dlopen libObj.so 失败: %s", dlerror());
        return;
    }

    void *pInjS = dlsym(hObj, "Application_System_InjS");
    if (!pInjS) {
        pInjS = dlsym(hObj, "Application_System_Init");
    }
    if (!pInjS) {
        logf_("STUB: 未找到 Application_System_Init / Application_System_InjS 符号: %s", dlerror());
        return;
    }

    /* 优先通过 dladdr 获取 libObj.so 真实基址，回退 /proc/self/maps 与基准偏移 0x8a2408 */
    uintptr_t base = 0;
    Dl_info obj_dli = {0};
    if (dladdr(pInjS, &obj_dli) && obj_dli.dli_fbase) {
        base = (uintptr_t)obj_dli.dli_fbase;
    } else {
        base = get_module_base_maps("libObj.so");
        if (!base) {
            base = ((uintptr_t)pInjS & ~1u) - 0x8a2408u;
        }
    }
#ifdef ZVE10_REAL_DEVICE
    g_libobj_base_real = base;
    g_hLibObj_real = hObj;
#endif
    logf_("STUB: libObj.so 探测成功: pInjS=%p, base=%p", pInjS, (void *)base);

    /* 3. 动态验证并调用 SetContextGetter (基准偏移 0x854670, Thumb 0x854671)
     * 采用 SetContextGetter(+0x00, 8B) + GetContext(+0x20, 8B) 全库唯一组合签名验证与窗口自适配定位 */
    uintptr_t matched_off = 0;
    const uintptr_t default_off = 0x854670u;
    if (match_ctx_getter_sig(base + default_off)) {
        matched_off = default_off;
    } else {
        for (uintptr_t off = 0x830000u; off + 0x30u < 0x870000u; off += 2u) {
            if (match_ctx_getter_sig(base + off)) {
                matched_off = off;
                break;
            }
        }
    }
    if (matched_off != 0) {
        typedef void (*set_getter_fn)(void *(*)(void));
        set_getter_fn set_getter = (set_getter_fn)(base + matched_off + 1u);
        set_getter(dummy_context_getter);
        logf_("STUB: SetContextGetter(0x%lx) OK", (unsigned long)(matched_off + 1u));
    } else {
        logf_("STUB_WARN: fallback getter var 0x148a6bc");
        void **pGetterVar = (void **)(base + 0x148a6bcu);
        *pGetterVar = (void *)dummy_context_getter;
    }

    /* 4. 唤醒并安全停靠四代 libObj.so 遗留的 RM 阻塞线程，释放核内 mlock(2) */
    park_libobj_rm_thread(base);

    /* 5. 安装四代 InputService::callback_direct 拦截钩子，开启物理按键到五代桥接 */
    install_g4_key_intercept(base);
}

__attribute__((minsize, cold))
static int fallback_g4(const char *why);

/* ---------- 增强崩溃取证：宿主免疫模式（strict async-signal-safe） ---------- */
static struct sigaction g_old[32];
static uint8_t s_crash_altstack[32768] __attribute__((aligned(16)));

static void crash_append_str(char *buf, size_t cap, size_t *pos, const char *s)
{
    if (!s) return;
    while (*s && *pos + 1u < cap) {
        buf[(*pos)++] = *s++;
    }
}

static void crash_append_hex(char *buf, size_t cap, size_t *pos, unsigned long v)
{
    static const char k_hex[] = "0123456789abcdef";
    crash_append_str(buf, cap, pos, "0x");
    char tmp[16];
    int n = 0;
    do {
        tmp[n++] = k_hex[v & 0xfu];
        v >>= 4;
    } while (v != 0ul && n < (int)sizeof(tmp));
    while (n > 0 && *pos + 1u < cap) {
        buf[(*pos)++] = tmp[--n];
    }
}

static void crash_append_dec(char *buf, size_t cap, size_t *pos, long v)
{
    unsigned long uv;
    if (v < 0) {
        if (*pos + 1u < cap) buf[(*pos)++] = '-';
        uv = (unsigned long)(-(v + 1)) + 1ul;
    } else {
        uv = (unsigned long)v;
    }
    char tmp[24];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (uv % 10ul));
        uv /= 10ul;
    } while (uv != 0ul && n < (int)sizeof(tmp));
    while (n > 0 && *pos + 1u < cap) {
        buf[(*pos)++] = tmp[--n];
    }
}

static void crash_write_raw(const char *buf, size_t len)
{
    if (!buf || len == 0u) return;
    (void)write(2, buf, len);
    int fd = __atomic_load_n(&g_logfd, __ATOMIC_ACQUIRE);
    if (fd >= 0) {
        (void)write(fd, buf, len);
    }
}

static void crash_bump_failcnt_async_safe(void)
{
    /* 若本次启动已在 Application_System_Init 计过失败（尚未健康清零），严禁再次 +1 导致双倍计次 */
    if (!g4sched_claim_crash_fail_slot()) {
        return;
    }
    int fails = 0;
    int fd = open(FAILCNT_PATH, O_RDONLY);
    if (fd >= 0) {
        char b[16];
        ssize_t n = read(fd, b, sizeof(b) - 1u);
        close(fd);
        for (ssize_t i = 0; i < n; i++) {
            if (b[i] >= '0' && b[i] <= '9') {
                fails = fails * 10 + (b[i] - '0');
            } else {
                break;
            }
        }
    }
    if (fails < ASTRA_MAX_FAIL) {
        fails++;
    }
    char out[24];
    size_t pos = 0u;
    crash_append_dec(out, sizeof(out), &pos, (long)fails);
    if (pos < sizeof(out)) out[pos++] = '\n';
    int wfd = open(FAILCNT_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (wfd >= 0) {
        (void)write(wfd, out, pos);
        (void)fsync(wfd);
        close(wfd);
    }
}

static int crash_safe_read_async_safe(uintptr_t addr, void *dst, size_t len)
{
    if (addr < 0x10000u || len == 0u || len > 64u) return 0;
    int pfd[2];
    if (pipe(pfd) != 0) return 0;
    ssize_t wn = write(pfd[1], (const void *)addr, len);
    ssize_t rn = (wn == (ssize_t)len) ? read(pfd[0], dst, len) : -1;
    close(pfd[0]);
    close(pfd[1]);
    return (rn == (ssize_t)len) ? 1 : 0;
}

static void crash_handler(int sig, siginfo_t *si, void *uc_)
{
    ucontext_t *uc = (ucontext_t *)uc_;
    char out[512];
    size_t pos = 0u;

    crash_append_str(out, sizeof(out), &pos, "[CRASH] sig=");
    crash_append_dec(out, sizeof(out), &pos, (long)sig);
    crash_append_str(out, sizeof(out), &pos, " tid=");
    crash_append_dec(out, sizeof(out), &pos, (long)syscall(SYS_gettid));
    crash_append_str(out, sizeof(out), &pos, " fault=");
    crash_append_hex(out, sizeof(out), &pos, si ? (unsigned long)(uintptr_t)si->si_addr : 0ul);
    if (uc != NULL) {
        crash_append_str(out, sizeof(out), &pos, " pc=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_pc);
        crash_append_str(out, sizeof(out), &pos, " lr=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_lr);
        crash_append_str(out, sizeof(out), &pos, " sp=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_sp);
        crash_append_str(out, sizeof(out), &pos, " cpsr=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_cpsr);
    }
    crash_append_str(out, sizeof(out), &pos, "\n");
    crash_write_raw(out, pos);

    if (uc != NULL) {
        pos = 0u;
        crash_append_str(out, sizeof(out), &pos, "[REG] R0=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r0);
        crash_append_str(out, sizeof(out), &pos, " R1=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r1);
        crash_append_str(out, sizeof(out), &pos, " R2=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r2);
        crash_append_str(out, sizeof(out), &pos, " R3=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r3);
        crash_append_str(out, sizeof(out), &pos, " R4=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r4);
        crash_append_str(out, sizeof(out), &pos, " R5=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r5);
        crash_append_str(out, sizeof(out), &pos, " R6=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r6);
        crash_append_str(out, sizeof(out), &pos, " R7=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r7);
        crash_append_str(out, sizeof(out), &pos, " R8=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r8);
        crash_append_str(out, sizeof(out), &pos, " R9=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r9);
        crash_append_str(out, sizeof(out), &pos, " R10=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_r10);
        crash_append_str(out, sizeof(out), &pos, " FP=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_fp);
        crash_append_str(out, sizeof(out), &pos, " IP=");
        crash_append_hex(out, sizeof(out), &pos, (unsigned long)uc->uc_mcontext.arm_ip);
        crash_append_str(out, sizeof(out), &pos, "\n");
        crash_write_raw(out, pos);

        if (sig != SIGUSR2) {
            uintptr_t sp_base = (uintptr_t)uc->uc_mcontext.arm_sp & ~(uintptr_t)3u;
            uint32_t stk[16];
            size_t stk_words = 0u;
            if (crash_safe_read_async_safe(sp_base, stk, sizeof(stk))) {
                stk_words = 16u;
            } else if (crash_safe_read_async_safe(sp_base, stk, 32u)) {
                stk_words = 8u;
            }
            if (stk_words >= 8u) {
                pos = 0u;
                crash_append_str(out, sizeof(out), &pos, "[STK] sp[0..7]=");
                for (size_t i = 0u; i < 8u; i++) {
                    if (i > 0u) crash_append_str(out, sizeof(out), &pos, " ");
                    crash_append_hex(out, sizeof(out), &pos, (unsigned long)stk[i]);
                }
                crash_append_str(out, sizeof(out), &pos, "\n");
                crash_write_raw(out, pos);
            }
            if (stk_words == 16u) {
                pos = 0u;
                crash_append_str(out, sizeof(out), &pos, "[STK] sp[8..15]=");
                for (size_t i = 8u; i < 16u; i++) {
                    if (i > 8u) crash_append_str(out, sizeof(out), &pos, " ");
                    crash_append_hex(out, sizeof(out), &pos, (unsigned long)stk[i]);
                }
                crash_append_str(out, sizeof(out), &pos, "\n");
                crash_write_raw(out, pos);
            }

            uintptr_t pc_base = (uintptr_t)uc->uc_mcontext.arm_pc & ~(uintptr_t)3u;
            if (pc_base >= 0x10004u) {
                uint32_t ins[4];
                if (crash_safe_read_async_safe(pc_base - 4u, ins, sizeof(ins))) {
                    pos = 0u;
                    crash_append_str(out, sizeof(out), &pos, "[INS] pc-4..+8=");
                    for (size_t i = 0u; i < 4u; i++) {
                        if (i > 0u) crash_append_str(out, sizeof(out), &pos, " ");
                        crash_append_hex(out, sizeof(out), &pos, (unsigned long)ins[i]);
                    }
                    crash_append_str(out, sizeof(out), &pos, "\n");
                    crash_write_raw(out, pos);
                }
            }
        }
    }

    /* 若为诊断抓栈信号 SIGUSR2 或软件 raise(SIGTRAP) 断言，记录寄存器后放行返回 */
    if (sig == SIGUSR2 || (sig == SIGTRAP && (!si || si->si_code <= 0))) {
        if (sig == SIGTRAP) {
            static const char k_trap[] = "[CRASH] ASTRA_SIGTRAP_BYPASSED: soft SIGTRAP bypassed\n";
            crash_write_raw(k_trap, sizeof(k_trap) - 1u);
        }
        return;
    }

    /* 宿主保护机制：不向宿主 raise(sig)，仅终止崩溃线程以保全 im.elf（异步信号安全 TID 判定） */
    long me_tid = (long)syscall(SYS_gettid);
    long main_tid = __atomic_load_n(&g_astra_main_tid, __ATOMIC_ACQUIRE);
    int is_main = (main_tid > 0 && me_tid == main_tid);
    if (is_main) {
        __atomic_store_n(&g_astra_running, 0, __ATOMIC_RELEASE);
        crash_bump_failcnt_async_safe();
        static const char k_main[] = "[CRASH] IMMUNITY: Main AppFw thread crashed, host im.elf preserved\n";
        crash_write_raw(k_main, sizeof(k_main) - 1u);
    } else {
        static const char k_sub[] = "[CRASH] IMMUNITY: Sub-thread crashed, terminating thread only\n";
        crash_write_raw(k_sub, sizeof(k_sub) - 1u);
    }
    (void)syscall(SYS_exit, 0);
}

#ifndef ZVE10_USB_SANDBOX
static void dump_all_threads_status(void)
{
    DIR *d = opendir("/proc/self/task");
    if (!d) return;
    struct dirent *de;
    long my_tid = (long)syscall(224);
    int diag_targets[16];
    int diag_cnt = 0;

    logf_("=== THREAD STATUS SNAPSHOT (/proc/self/task) ===");
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        int tid = atoi(de->d_name);
        char path[128], comm[64] = "?", wchan[64] = "?", stat_buf[256] = "?", sys_buf[128] = "?";
        int fd;
        snprintf(path, sizeof path, "/proc/self/task/%s/comm", de->d_name);
        if ((fd = open(path, O_RDONLY)) >= 0) {
            int n = read(fd, comm, sizeof(comm) - 1);
            if (n > 0) { comm[n] = 0; if (comm[n-1] == '\n') comm[n-1] = 0; }
            close(fd);
        }
        snprintf(path, sizeof path, "/proc/self/task/%s/wchan", de->d_name);
        if ((fd = open(path, O_RDONLY)) >= 0) {
            int n = read(fd, wchan, sizeof(wchan) - 1);
            if (n > 0) { wchan[n] = 0; if (wchan[n-1] == '\n') wchan[n-1] = 0; }
            close(fd);
        }
        snprintf(path, sizeof path, "/proc/self/task/%s/stat", de->d_name);
        if ((fd = open(path, O_RDONLY)) >= 0) {
            int n = read(fd, stat_buf, sizeof(stat_buf) - 1);
            if (n > 0) stat_buf[n] = 0;
            close(fd);
        }
        char state = '?';
        char *rp = strrchr(stat_buf, ')');
        if (rp && rp[1] == ' ') state = rp[2];

        if (state == 'R' || strstr(wchan, "down") || strstr(wchan, "ioctl") || strstr(comm, "grm") || strstr(comm, "uxengine") || strstr(comm, "THREAD_APP") || strstr(comm, "IMD-")) {
            snprintf(path, sizeof path, "/proc/self/task/%s/syscall", de->d_name);
            if ((fd = open(path, O_RDONLY)) >= 0) {
                int n = read(fd, sys_buf, sizeof(sys_buf) - 1);
                if (n > 0) { sys_buf[n] = 0; if (sys_buf[n-1] == '\n') sys_buf[n-1] = 0; }
                close(fd);
            }
            logf_("  TID=%-6s state=%c comm=%-18s wchan=%-22s syscall=%s", de->d_name, state, comm, wchan, sys_buf);
            if (tid != my_tid && (state == 'R' || strstr(wchan, "down") || strstr(wchan, "ioctl") || strstr(comm, "uxengine") || strstr(comm, "THREAD_APP") || strstr(comm, "IMD-RM"))) {
                if (diag_cnt < 16) diag_targets[diag_cnt++] = tid;
            }
        } else {
            logf_("  TID=%-6s state=%c comm=%-18s wchan=%s", de->d_name, state, comm, wchan);
        }
    }
    closedir(d);
    logf_("=== END THREAD STATUS ===");

#ifndef ZVE10_REAL_DEVICE
    for (int i = 0; i < diag_cnt; i++) {
        logf_("DIAG_TARGET: 发送 SIGUSR2 追踪疑难线程 TID=%d...", diag_targets[i]);
        syscall(268 /* tgkill */, (long)getpid(), (long)diag_targets[i], SIGUSR2);
        usleep(20000); /* 等待 20ms 让目标线程打印堆栈不交错 */
    }
#else
    (void)my_tid;
    (void)diag_targets;
    (void)diag_cnt;
    if (g_astra_th && g_draw_fb_cnt == 0) {
        logf_("REAL_DIAG: drawFramebuffer 尚未触发，发送 SIGUSR2 采集 AppFw 主线程栈...");
        pthread_kill(g_astra_th, SIGUSR2);
    }
#endif
}
#endif /* !ZVE10_USB_SANDBOX */

static void install_crash_logger(void)
{
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_sp = s_crash_altstack;
    ss.ss_size = sizeof(s_crash_altstack);
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) {
        logf_("CRASH_WARN: sigaltstack(32KB) 失败 errno=%d", errno);
    }

    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE, SIGTRAP };
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (unsigned i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        sigaction(sigs[i], &sa, &g_old[sigs[i]]);

    struct sigaction sa_diag;
    memset(&sa_diag, 0, sizeof sa_diag);
    sa_diag.sa_sigaction = crash_handler;
    sa_diag.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGUSR2, &sa_diag, NULL);
}

/* ---------- 五代加载序列 ---------- */
static void *must_open(const char *name)
{
    char path[128];
    snprintf(path, sizeof path, LIBDIR "%s", name);
    logf_("dlopen %s ...", path);
    void *h = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
    if (!h) logf_("  FAIL: %s", dlerror());
    else    logf_("  OK h=%p", h);
    return h;
}

#ifdef ZVE10_USB_SANDBOX
typedef uintptr_t (*sb_fn4_t)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
typedef int (*sb_open_t)(const char *, int, ...);
typedef int (*sb_ioctl_t)(int, unsigned long, ...);

static sb_fn4_t g_sb_orig_uxinit2 = NULL;
static sb_fn4_t g_sb_orig_init_arena = NULL;
static sb_fn4_t g_sb_orig_set_cwd = NULL;
static sb_fn4_t g_sb_orig_get_acmgr = NULL;
static sb_fn4_t g_sb_orig_gfx_inst = NULL;
static sb_fn4_t g_sb_orig_set_db = NULL;
static sb_fn4_t g_sb_orig_set_font = NULL;

static sb_open_t  g_sb_orig_open = NULL;
static sb_open_t  g_sb_orig_open64 = NULL;
static sb_ioctl_t g_sb_orig_ioctl = NULL;
static sb_fn4_t   g_sb_orig_mcmn_open = NULL;
static sb_fn4_t   g_sb_orig_snd_sync_msg = NULL;
static sb_fn4_t   g_sb_orig_snd_sync_dir = NULL;
static sb_fn4_t   g_sb_orig_ob5_raise = NULL;
static sb_fn4_t   g_sb_orig_ob5_abort = NULL;
static volatile uint32_t g_sb_io_seq = 0;
static volatile int g_sb_full_log = 0;
static uintptr_t g_sb_ob5_base = 0;
static sb_fn4_t g_sb_orig_snd_msg = NULL;

static unsigned long sb_ob5_off(uintptr_t lr)
{
    uintptr_t p = lr & ~(uintptr_t)1u;
    if (g_sb_ob5_base && p >= g_sb_ob5_base && p < g_sb_ob5_base + 0x500000u)
        return (unsigned long)(p - g_sb_ob5_base);
    return (unsigned long)lr;
}

static void hook_got_slot(uintptr_t fbase, uintptr_t got_off, void *new_fn, const char *label);

static uintptr_t sb_wrap_uxinit2(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    logf_("SB_MAIN 1/7: -> uxengine_init2()");
    uintptr_t r = g_sb_orig_uxinit2 ? g_sb_orig_uxinit2(a, b, c, d) : 0;
    logf_("SB_MAIN 1/7: <- uxengine_init2() ret=0x%lx", (unsigned long)r);
    return r;
}

static uintptr_t sb_wrap_init_arena(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    logf_("SB_MAIN 2/7: -> initializeArena()");
    uintptr_t r = g_sb_orig_init_arena ? g_sb_orig_init_arena(a, b, c, d) : 0;
    logf_("SB_MAIN 2/7: <- initializeArena() ret=0x%lx", (unsigned long)r);
    return r;
}

static uintptr_t sb_wrap_set_cwd(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    const char *p = (const char *)a;
    logf_("SB_MAIN 3/7: -> sys_setCurrentDirectory(\"%s\")", p ? p : "NULL");
    uintptr_t r = g_sb_orig_set_cwd ? g_sb_orig_set_cwd(a, b, c, d) : 0;
    logf_("SB_MAIN 3/7: <- sys_setCurrentDirectory ret=0x%lx", (unsigned long)r);
    return r;
}

static uintptr_t sb_wrap_get_acmgr(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    logf_("SB_MAIN 4/7: -> getAreaCheckExtensionManager(this=0x%lx)", (unsigned long)a);
    uintptr_t r = g_sb_orig_get_acmgr ? g_sb_orig_get_acmgr(a, b, c, d) : 0;
    logf_("SB_MAIN 4/7: <- getAreaCheckExtensionManager ret=0x%lx", (unsigned long)r);
    return r;
}

static uintptr_t sb_wrap_gfx_inst(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    logf_("SB_MAIN 5/7: -> GraphicsEngine::sys_getInstance()");
    uintptr_t r = g_sb_orig_gfx_inst ? g_sb_orig_gfx_inst(a, b, c, d) : 0;
    logf_("SB_MAIN 5/7: <- GraphicsEngine::sys_getInstance ret=0x%lx", (unsigned long)r);
    return r;
}

static uintptr_t sb_wrap_set_db(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    const char *p = (const char *)b;
    logf_("SB_MAIN 6/7: -> ResourceManager::setDatabase(this=0x%lx, \"%s\")", (unsigned long)a, p ? p : "NULL");
    uintptr_t r = g_sb_orig_set_db ? g_sb_orig_set_db(a, b, c, d) : 0;
    logf_("SB_MAIN 6/7: <- setDatabase ret=0x%lx", (unsigned long)r);
    return r;
}

static uintptr_t sb_wrap_set_font(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    logf_("SB_MAIN 7/7: -> sys_setFontNameWithNamespace(this=0x%lx, id=0x%lx)", (unsigned long)a, (unsigned long)b);
    uintptr_t r = g_sb_orig_set_font ? g_sb_orig_set_font(a, b, c, d) : 0;
    logf_("SB_MAIN 7/7: <- sys_setFontNameWithNamespace ret=0x%lx", (unsigned long)r);
    return r;
}

static int sb_trace_open_common(sb_open_t fn, const char *tag, const char *path, int flags, mode_t mode, uintptr_t lr)
{
    uint32_t seq = __sync_add_and_fetch(&g_sb_io_seq, 1);
    int log_it = g_sb_full_log || (seq <= 1000) || (path && strncmp(path, "/dev/", 5) == 0);
    if (log_it) {
        logf_("SB_IO #%u -> %s(\"%s\", flags=0x%x) off=0x%lx", seq, tag, path ? path : "NULL", flags, sb_ob5_off(lr));
    }
    int rc = fn ? fn(path, flags, mode) : -1;
    int err = errno;
    if (log_it) {
        logf_("SB_IO #%u <- %s rc=%d errno=%d", seq, tag, rc, (rc < 0) ? err : 0);
    }
    if (path && strcmp(path, "/dev/mem") == 0 && flags == 0x1002 && rc >= 13) {
        g_sb_full_log = 1;
        logf_("SB_IO: 已触发 /dev/mem(fd=%d) 全量放行模式!", rc);
    }
    errno = err;
    return rc;
}

static int sb_trace_ob5_open(const char *path, int flags, ...)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    return sb_trace_open_common(g_sb_orig_open ? g_sb_orig_open : (sb_open_t)open, "open", path, flags, mode, lr);
}

static int sb_trace_ob5_open64(const char *path, int flags, ...)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    sb_open_t fn = g_sb_orig_open64 ? g_sb_orig_open64 : (g_sb_orig_open ? g_sb_orig_open : (sb_open_t)open);
    return sb_trace_open_common(fn, "open64", path, flags, mode, lr);
}

static int sb_is_noisy_gles_ioctl(unsigned long req)
{
    return (req == 0xc0048211u || req == 0xc0048212u ||
            req == 0xc004820du || req == 0xc004820eu ||
            req == 0x8004820au || req == 0xc0048203u);
}

static int sb_trace_ob5_ioctl(int fd, unsigned long req, uintptr_t arg)
{
    uint32_t seq = __sync_add_and_fetch(&g_sb_io_seq, 1);
    int log_it = g_sb_full_log || ((seq <= 1000) && (!sb_is_noisy_gles_ioctl(req) || seq <= 35));
    char fdpath[128] = {0};
    if (fd >= 0 && (log_it || seq > 150)) {
        char lnk[48];
        snprintf(lnk, sizeof lnk, "/proc/self/fd/%d", fd);
        ssize_t n = readlink(lnk, fdpath, sizeof(fdpath) - 1);
        if (n > 0) fdpath[n] = '\0';
        if (fdpath[0] && strcmp(fdpath, "/dev/dmpgles2") != 0) log_it = 1;
    }
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    if (log_it) {
        logf_("SB_IO #%u -> ioctl(fd=%d [%s], req=0x%lx, arg=0x%lx) off=0x%lx",
              seq, fd, fdpath[0] ? fdpath : "?", req, (unsigned long)arg, sb_ob5_off(lr));
    }
    sb_ioctl_t fn = g_sb_orig_ioctl ? g_sb_orig_ioctl : (sb_ioctl_t)ioctl;
    int rc = fn(fd, req, (void *)arg);
    int err = errno;
    if (log_it) {
        logf_("SB_IO #%u <- ioctl rc=%d errno=%d", seq, rc, (rc < 0) ? err : 0);
    }
    errno = err;
    return rc;
}

static uintptr_t sb_trace_mcmn_open(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    uint32_t seq = __sync_add_and_fetch(&g_sb_io_seq, 1);
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    if (g_sb_full_log || seq <= 1000) {
        logf_("SB_IO #%u -> mcmn_drv_open(0x%lx, 0x%lx, 0x%lx, 0x%lx) off=0x%lx",
              seq, (unsigned long)a, (unsigned long)b, (unsigned long)c, (unsigned long)d, sb_ob5_off(lr));
    }
    uintptr_t r = g_sb_orig_mcmn_open ? g_sb_orig_mcmn_open(a, b, c, d) : (uintptr_t)-1;
    if (g_sb_full_log || seq <= 1000) logf_("SB_IO #%u <- mcmn_drv_open ret=0x%lx", seq, (unsigned long)r);
    return r;
}

static void sb_format_msg_preview(uintptr_t msg_ptr, char *hexbuf, size_t hexlen, char *ascbuf, size_t asclen)
{
    hexbuf[0] = '\0';
    ascbuf[0] = '\0';
    if (msg_ptr <= 0x10000u) return;
    const uint32_t *w = (const uint32_t *)msg_ptr;
    snprintf(hexbuf, hexlen, "%08x %08x %08x %08x %08x %08x",
             w[0], w[1], w[2], w[3], w[4], w[5]);
    const uint8_t *p = (const uint8_t *)msg_ptr;
    size_t ai = 0;
    for (int i = 0; i < 48 && ai + 1 < asclen; i++) {
        uint8_t ch = p[i];
        ascbuf[ai++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '.';
    }
    ascbuf[ai] = '\0';
}

static uintptr_t sb_trace_snd_sync_msg(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    uint32_t seq = __sync_add_and_fetch(&g_sb_io_seq, 1);
    int log_it = g_sb_full_log || (seq <= 600);
    if (log_it) {
        char hx[96], ac[64];
        sb_format_msg_preview(b, hx, sizeof hx, ac, sizeof ac);
        logf_("SB_IO #%u -> ob5:osal_snd_sync_msg(qid=0x%lx, msg=0x%lx) off=0x%lx w=[%s] s=\"%s\"",
              seq, (unsigned long)a, (unsigned long)b, sb_ob5_off(lr), hx, ac);
    }
    uintptr_t r = g_sb_orig_snd_sync_msg ? g_sb_orig_snd_sync_msg(a, b, c, d) : 0;
    if (log_it) logf_("SB_IO #%u <- ob5:osal_snd_sync_msg ret=0x%lx", seq, (unsigned long)r);
    return r;
}

static uintptr_t sb_trace_snd_msg(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    uint32_t seq = __sync_add_and_fetch(&g_sb_io_seq, 1);
    if (g_sb_full_log || seq <= 200) {
        char hx[96], ac[64];
        sb_format_msg_preview(b, hx, sizeof hx, ac, sizeof ac);
        logf_("SB_IO #%u -> ob5:osal_snd_msg(qid=0x%lx, msg=0x%lx) off=0x%lx w=[%s] s=\"%s\"",
              seq, (unsigned long)a, (unsigned long)b, sb_ob5_off(lr), hx, ac);
    }
    uintptr_t r = g_sb_orig_snd_msg ? g_sb_orig_snd_msg(a, b, c, d) : 0;
    if (g_sb_full_log || seq <= 200) logf_("SB_IO #%u <- ob5:osal_snd_msg ret=0x%lx", seq, (unsigned long)r);
    return r;
}

static uintptr_t sb_trace_snd_sync_dir(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    uint32_t seq = __sync_add_and_fetch(&g_sb_io_seq, 1);
    int log_it = g_sb_full_log || (a != 0x910042u) || (seq <= 35);
    if (log_it) {
        logf_("SB_IO #%u -> ob5:osal_snd_sync_direct(qid=0x%lx, msg=0x%lx) off=0x%lx",
              seq, (unsigned long)a, (unsigned long)b, sb_ob5_off(lr));
    }
    uintptr_t r = g_sb_orig_snd_sync_dir ? g_sb_orig_snd_sync_dir(a, b, c, d) : 0;
    if (log_it) logf_("SB_IO #%u <- ob5:osal_snd_sync_direct ret=0x%lx", seq, (unsigned long)r);
    return r;
}

static uintptr_t sb_trace_ob5_raise(uintptr_t sig, uintptr_t b, uintptr_t c, uintptr_t d)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    logf_("SB_SIGNAL: libOb5 调用 raise(sig=%lu) lr=0x%lx", (unsigned long)sig, (unsigned long)lr);
    return g_sb_orig_ob5_raise ? g_sb_orig_ob5_raise(sig, b, c, d) : 0;
}

static uintptr_t sb_trace_ob5_abort(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0);
    logf_("SB_SIGNAL: libOb5 调用 abort() lr=0x%lx", (unsigned long)lr);
    return g_sb_orig_ob5_abort ? g_sb_orig_ob5_abort(a, b, c, d) : 0;
}

static void install_sandbox_step_tracer(void *hBootG5, void *hOb5, void *pMain)
{
    Dl_info g5_info = {0};
    if (pMain && dladdr(pMain, &g5_info) && g5_info.dli_fbase) {
        uintptr_t g5base = (uintptr_t)g5_info.dli_fbase;
        void *s_ob5 = hOb5 ? hOb5 : RTLD_DEFAULT;
        g_sb_orig_uxinit2    = (sb_fn4_t)dlsym(s_ob5, "uxengine_init2");
        g_sb_orig_init_arena = (sb_fn4_t)dlsym(hBootG5 ? hBootG5 : RTLD_DEFAULT, "_Z15initializeArenav");
        g_sb_orig_set_cwd    = (sb_fn4_t)dlsym(s_ob5, "_ZN2ux4core6Kernel23sys_setCurrentDirectoryEPKc");
        g_sb_orig_get_acmgr  = (sb_fn4_t)dlsym(s_ob5, "_ZN2ux6gfxeng14GraphicsEngine28getAreaCheckExtensionManagerFU");
        g_sb_orig_gfx_inst   = (sb_fn4_t)dlsym(s_ob5, "_ZN2ux6gfxeng14GraphicsEngine15sys_getInstanceFU");
        g_sb_orig_set_db     = (sb_fn4_t)dlsym(s_ob5, "_ZN2ux6resmgr15ResourceManager11setDatabaseEPLB");
        g_sb_orig_set_font   = (sb_fn4_t)dlsym(s_ob5, "_ZN2ux6resmgr15ResourceManager28sys_setFontNameWithNamespaceFS");

        if (g_sb_orig_uxinit2)    hook_got_slot(g5base, 0x00009a8cu, (void *)sb_wrap_uxinit2, "g5boot GOT[uxengine_init2]");
        if (g_sb_orig_init_arena) hook_got_slot(g5base, 0x00009a94u, (void *)sb_wrap_init_arena, "g5boot GOT[initializeArena]");
        if (g_sb_orig_set_cwd)    hook_got_slot(g5base, 0x00009a70u, (void *)sb_wrap_set_cwd, "g5boot GOT[setCurrentDirectory]");
        if (g_sb_orig_get_acmgr)  hook_got_slot(g5base, 0x00009aa4u, (void *)sb_wrap_get_acmgr, "g5boot GOT[getAreaCheckMgr]");
        if (g_sb_orig_gfx_inst)   hook_got_slot(g5base, 0x00009a54u, (void *)sb_wrap_gfx_inst, "g5boot GOT[GraphicsEngine::sys_getInstance]");
        if (g_sb_orig_set_db)     hook_got_slot(g5base, 0x00009a98u, (void *)sb_wrap_set_db, "g5boot GOT[setDatabase]");
        if (g_sb_orig_set_font)   hook_got_slot(g5base, 0x00009a48u, (void *)sb_wrap_set_font, "g5boot GOT[setFont]");
    }

    Dl_info ob5_info = {0};
    if (g_pGetWS && dladdr((void *)g_pGetWS, &ob5_info) && ob5_info.dli_fbase) {
        uintptr_t ob5_base = (uintptr_t)ob5_info.dli_fbase;
        g_sb_ob5_base          = ob5_base;
        g_sb_orig_open         = (sb_open_t)dlsym(RTLD_DEFAULT, "open");
        g_sb_orig_open64       = (sb_open_t)dlsym(RTLD_DEFAULT, "open64");
        g_sb_orig_ioctl        = (sb_ioctl_t)dlsym(RTLD_DEFAULT, "ioctl");
        g_sb_orig_mcmn_open    = (sb_fn4_t)dlsym(RTLD_DEFAULT, "mcmn_drv_open");
        g_sb_orig_snd_sync_msg = (sb_fn4_t)dlsym(RTLD_DEFAULT, "osal_snd_sync_msg");
        g_sb_orig_snd_msg      = (sb_fn4_t)dlsym(RTLD_DEFAULT, "osal_snd_msg");
        g_sb_orig_snd_sync_dir = (sb_fn4_t)dlsym(RTLD_DEFAULT, "osal_snd_sync_direct");
        g_sb_orig_ob5_raise    = (sb_fn4_t)dlsym(RTLD_DEFAULT, "raise");
        g_sb_orig_ob5_abort    = (sb_fn4_t)dlsym(RTLD_DEFAULT, "abort");

        hook_got_slot(ob5_base, 0x0035548cu, (void *)sb_trace_ob5_open, "libOb5 GOT[open]");
        hook_got_slot(ob5_base, 0x00355400u, (void *)sb_trace_ob5_open64, "libOb5 GOT[open64]");
        hook_got_slot(ob5_base, 0x003553a0u, (void *)sb_trace_ob5_ioctl, "libOb5 GOT[ioctl]");
        if (g_sb_orig_mcmn_open)    hook_got_slot(ob5_base, 0x003558c8u, (void *)sb_trace_mcmn_open, "libOb5 GOT[mcmn_drv_open]");
        if (g_sb_orig_snd_sync_msg) hook_got_slot(ob5_base, 0x00355978u, (void *)sb_trace_snd_sync_msg, "libOb5 GOT[osal_snd_sync_msg]");
        if (g_sb_orig_snd_msg)      hook_got_slot(ob5_base, 0x00355108u, (void *)sb_trace_snd_msg, "libOb5 GOT[osal_snd_msg]");
        if (g_sb_orig_snd_sync_dir) hook_got_slot(ob5_base, 0x00354f14u, (void *)sb_trace_snd_sync_dir, "libOb5 GOT[osal_snd_sync_direct]");
        if (g_sb_orig_ob5_raise)    hook_got_slot(ob5_base, 0x00355650u, (void *)sb_trace_ob5_raise, "libOb5 GOT[raise]");
        if (g_sb_orig_ob5_abort)    hook_got_slot(ob5_base, 0x00355300u, (void *)sb_trace_ob5_abort, "libOb5 GOT[abort]");
    }
}

static void g5_sb_stub_cb(void *arg)
{
    (void)arg;
    logf_("SANDBOX_STAGE2_STUB_OK: _Z4MainPv 已完成 uxengine_init2/Arena/GraphicsEngine/global.xdb 并回调桩!");
}
#endif

/* 五代 libOb5:InfraInput 事件结构 (24B，QEMU 与真机共用) */
typedef struct {
    uint32_t event_code;  /* +0x00 (raw code 或 raw2id 转换后的 id) */
    int16_t  tp_y;        /* +0x04 (libObj:callback_tp_raw 0x11cb84) */
    int16_t  tp_x;        /* +0x06 (libObj:callback_tp_raw 0x11cb80) */
    int32_t  status;      /* +0x08 (按键 1/0；拨轮有符号增量) */
    uint32_t prev_status; /* +0x0c */
    uint32_t ex_info;     /* +0x10 */
    uint32_t repeat;      /* +0x14 */
} g5_infra_input_ev_t;
_Static_assert(sizeof(g5_infra_input_ev_t) == 24u, "g5_infra_input_ev_t must be 24 bytes");

#define G4HOST_TARGET_REAL_PHASE_HANDOFF
#include "g4host_target_real.h"
#undef G4HOST_TARGET_REAL_PHASE_HANDOFF

static void g4astra_on_sd_unmounted_cb(uint8_t drv_letter)
{
    (void)drv_letter;
    g4astra_sd_release_kernel_mount("Fsys_Unmount");
    g4astra_cfg_reset_sd_sync_flag();
}

static void g5_install_menu_boot_hooks(uintptr_t app_base);

static void *astra_thread(void *unused)
{
    (void)unused;
    int dummy;
    g_astra_th = pthread_self();
    __atomic_store_n(&g_astra_main_tid, (long)syscall(SYS_gettid), __ATOMIC_RELEASE);
    g_iso_boot_start_ms = astra_monotonic_ms();
    g_astra_running = 1;
    logf_("G1 AppFw 专属线程启动 tid=%p sp~%p stack=%u", (void *)g_astra_th, (void *)&dummy, ASTRA_STACK_SIZE);
    if (chdir(APPDIR) != 0) logf_("chdir %s 失败 errno=%d", APPDIR, errno);

    void *hMwf = must_open("libMWF.so");
#ifndef ZVE10_REAL_DEVICE
    /* 关键步骤 0：仅在 QEMU 独立模式下初始化 MWF 单例（真机宿主 im.elf 已预先完成初始化，真机重复调用会破坏 MonCtrl） */
    logf_("G1.1 初始化 MWF 依赖支持库 (QEMU 模式)...");
    if (hMwf) {
        void (*pRsrcDP_Init)(void) = (void (*)(void))dlsym(hMwf, "_ZN3MWF6RsrcDP10InitializeEv");
        void (*pRsrcRel_Init)(void) = (void (*)(void))dlsym(hMwf, "_ZN3MWF12RsrcRelation10InitializeEv");
        if (pRsrcDP_Init) {
            pRsrcDP_Init();
            logf_("  MWF::RsrcDP::Initialize OK");
        }
        if (pRsrcRel_Init) {
            pRsrcRel_Init();
            logf_("  MWF::RsrcRelation::Initialize OK");
        }
    }
#endif

#if defined(ZVE10_REAL_DEVICE) && !defined(ZVE10_USB_SANDBOX)
    /* 在加载 Gen5 闭包前，按顺序释放 Gen4 RM / GRM(VDF+RsrcAcsr) / InfraTp / InfraInput(0x7a0020) */
    g4_handoff_real_device();
#endif

    static const char *const chain[] = {
        "libOb5.so", "libmp5.so", "libObjShim.so", "AdjChkConfig.so", "libappFwBoot_g5.so",
    };
    void *hBootG5 = NULL;
    void *hOb5 = NULL;
    for (unsigned i = 0; i < sizeof chain / sizeof chain[0]; i++) {
        void *h = must_open(chain[i]);
        if (!h) { logf_("ABORT: 依赖闭包加载失败 (%s)", chain[i]); return NULL; }
        if (i == 0) hOb5 = h;
        if (i == 4) hBootG5 = h;
    }

    /* 核心图形护航：仅 QEMU 模式下接管 GPE 软光栅、Present、LDEC 与 GL；真机交由原生硬件驱动 */
    if (hOb5) {
#ifndef ZVE10_REAL_DEVICE
        Dl_info ob5_info = {0};
        void *pGetGE = dlsym(hOb5, "_ZN2ux6gfxeng14GraphicsEngine15sys_getInstanceFU");
        if (pGetGE && dladdr(pGetGE, &ob5_info) && ob5_info.dli_fbase) {
            uintptr_t ob5_base = (uintptr_t)ob5_info.dli_fbase;
            logf_("HOOK: libOb5.so 基址 = 0x%lx，开始安装 GPE 软光栅与 Present 接管...", (unsigned long)ob5_base);
            patch_thumb_jump((void *)(ob5_base + 0x12cc80), (void *)g5_hook_present, "libOb5:rm_present");
            patch_thumb_jump((void *)(ob5_base + 0x12ceb0), (void *)g5_hook_engine_wait, "libOb5:rm_wait");
            patch_thumb_jump((void *)(ob5_base + 0x182410), (void *)g5_hook_dmp_fill, "libOb5:dmp_fill");
            patch_thumb_jump((void *)(ob5_base + 0x1824a0), (void *)g5_hook_dmp_blit, "libOb5:dmp_blit");
            install_update_records_hook(ob5_base, 0x124bb4, g5_hook_update_records, &g_orig_update_records);
            patch_thumb_jump((void *)(ob5_base + 0x19b7e0), (void *)g5_hook_gemini_solid, "libOb5:gemini_solid");
            patch_thumb_jump((void *)(ob5_base + 0x19b31c), (void *)g5_hook_gemini_rect, "libOb5:gemini_rect");
            patch_thumb_jump((void *)(ob5_base + 0x19b034), (void *)g5_hook_gemini_quad, "libOb5:gemini_quad");
            hook_got_slot(ob5_base, 0x0035548cu, (void *)g5_hook_ob5_open, "libOb5.so GOT[open]");
            hook_got_slot(ob5_base, 0x003553a0u, (void *)g5_hook_ob5_ioctl, "libOb5.so GOT[ioctl]");
            hook_got_slot(ob5_base, 0x003552a4u, (void *)g5_hook_ob5_close, "libOb5.so GOT[close]");
            hook_got_slot(ob5_base, 0x00354f80u, (void *)hook_pthread_create_tracker, "libOb5.so GOT[pthread_create]");
        } else {
            logf_("HOOK: 无法获取 libOb5.so 基址 (pGetGE=%p)", pGetGE);
        }

        /* 提前在主线程中缓存 WidgetSystem 符号，避免辅助线程频繁调用 dlopen/dlsym 争抢锁 */
        void *ws_press = NULL, *ws_move = NULL, *ws_rel = NULL;
        g_pGetWS = (void *(*)(void))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceFU");
        if (!g_pGetWS) g_pGetWS = (void *(*)(void))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceEv");
        g_pUpdateCurTime = (void (*)(void *))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem17updateCurrentTimeEv");
        g_pProcessEvent  = (void (*)(void *))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem12processEventEv");
        g_pUpdateFrame   = (void (*)(void *))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem11updateFrameEv");
        g_pNotifyDraw    = (void (*)(void *))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem10notifyDrawEv");
        (void)g4ui60_resolve_ws_mouse_syms((g4ui60_sym_lookup_fn_t)dlsym, hOb5, &ws_press, &ws_move, &ws_rel);
        g_pPress         = (void (*)(void *, uint8_t, uint8_t, const uint64_t *))ws_press;
        g_pMove          = (void (*)(void *, uint8_t, int16_t, int16_t, const uint64_t *))ws_move;
        g_pRel           = (void (*)(void *, uint8_t, uint8_t, const uint64_t *))ws_rel;
        __sync_synchronize();
        g_ws_syms_ready = 1;
        logf_("SYM_CACHE: WidgetSystem 符号已缓存 (GetWS=%p Update=%p Notify=%p Press=%p Move=%p Rel=%p)",
              (void *)g_pGetWS, (void *)g_pUpdateFrame, (void *)g_pNotifyDraw,
              (void *)g_pPress, (void *)g_pMove, (void *)g_pRel);
#else
        void *ws_press = NULL, *ws_move = NULL, *ws_rel = NULL;
        g_pGetWS = (void *(*)(void))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceFU");
        if (!g_pGetWS) g_pGetWS = (void *(*)(void))dlsym(hOb5, "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceEv");
        int mouse_ok = g4ui60_resolve_ws_mouse_syms((g4ui60_sym_lookup_fn_t)dlsym, hOb5, &ws_press, &ws_move, &ws_rel);
        g_pPress = (void (*)(void *, uint8_t, uint8_t, const uint64_t *))ws_press;
        g_pMove  = (void (*)(void *, uint8_t, int16_t, int16_t, const uint64_t *))ws_move;
        g_pRel   = (void (*)(void *, uint8_t, uint8_t, const uint64_t *))ws_rel;
        logf_("REAL_OB5_WS_SYMS: GetWS=%p Press=%p Move=%p Rel=%p (%d/3)",
              (void *)g_pGetWS, (void *)g_pPress, (void *)g_pMove, (void *)g_pRel, mouse_ok);
        Dl_info ob5_info = {0};
        if (g_pGetWS && dladdr((void *)g_pGetWS, &ob5_info) && ob5_info.dli_fbase) {
            uintptr_t ob5_base = (uintptr_t)ob5_info.dli_fbase;
            logf_("REAL_OB5: libOb5.so 基址 = 0x%lx，保留原生 GPU/LDEC/VDF 硬件通路", (unsigned long)ob5_base);
            hook_got_slot(ob5_base, 0x00354f80u, (void *)hook_pthread_create_tracker, "libOb5.so GOT[pthread_create]");
            uintptr_t fsys_base = get_module_base_maps("libFsys5.so");
            if (fsys_base) hook_got_slot(fsys_base, 0x0008d02cu, (void *)hook_pthread_create_tracker, "libFsys5.so GOT[pthread_create]");
        install_real_ob5_observers(ob5_base, hMwf);
        g4glprobe_install(ob5_base);
        g4custommenu_gl_install(ob5_base);
#ifndef ZVE10_USB_SANDBOX
            g5_start_real_input_services(ob5_base);
#endif
        } else {
            logf_("REAL_OB5: 警告！未能解析 libOb5.so 基址，跳过真机观测与 Gen5 输入服务激活");
        }
        __sync_synchronize();
        g_ws_syms_ready = 1;
#endif
    }

    void *hApp = must_open("appFw.so");          /* 2,730 个 .init_array 构造函数在本 16MB 栈上执行 */
    if (!hApp) { logf_("ABORT: appFw.so 加载失败"); return NULL; }
    logf_("G2 appFw.so 构造函数全部完成");

    main_fn pMain  = (main_fn)dlsym(hBootG5, "_Z4MainPv");
    void   *pStart = dlsym(hApp, "Application_Start");
    logf_("_Z4MainPv=%p Application_Start=%p", (void *)pMain, pStart);
    if (!pMain || !pStart) { logf_("ABORT: 入口符号缺失"); return NULL; }

    /* 核心装甲：集中 Hook appFw.so 关键 GOT 槽位 */
    Dl_info app_info = {0};
    if (dladdr(pStart, &app_info) && app_info.dli_fbase) {
        uintptr_t app_base = (uintptr_t)app_info.dli_fbase;
        g_appfw_base = app_base;

        hook_got_slot(app_base, 0x0377b408u, (void *)astra_assert_ignore, "appFw.so GOT[__assert_fail]");

        /* 动态修补 notify_model_system_error (偏移 0x02bc3174) -> bx lr (Thumb) */
        uintptr_t pNotifyErr = app_base + 0x02bc3174u;
        uintptr_t notify_page = pNotifyErr & ~0xfffu;
        if (mprotect((void *)notify_page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            *(uint16_t *)pNotifyErr = 0x4770; /* bx lr */
            __builtin___clear_cache((char *)pNotifyErr, (char *)pNotifyErr + 4);
            logf_("PATCH: 成功动态免疫 notify_model_system_error (0x%lx) -> bx lr", (unsigned long)pNotifyErr);
        } else {
            logf_("PATCH: mprotect notify_model_system_error 失败 errno=%d", errno);
        }

        const char *cond_wait_sym = "_ZNSt18condition_variable4waitERSt11unique_lockISt5mutexE";
        void *orig_wait = dlsym(RTLD_DEFAULT, cond_wait_sym);
        if (!orig_wait) {
            void *h_stdcxx = dlopen("libstdc++.so.6", RTLD_NOLOAD | RTLD_LAZY);
            if (h_stdcxx) orig_wait = dlsym(h_stdcxx, cond_wait_sym);
        }
        g_orig_cond_wait = (cond_wait_fn_t)orig_wait;
        hook_got_slot(app_base, 0x0377ae50u, (void *)astra_cond_wait_hook, "appFw.so GOT[condition_variable::wait]");

        g_orig_osal_snd_sync_direct = (osal_snd_sync_direct_fn_t)dlsym(RTLD_DEFAULT, "osal_snd_sync_direct");
        hook_got_slot(app_base, 0x0377ad5cu, (void *)g5_hook_osal_snd_sync_direct, "appFw.so GOT[osal_snd_sync_direct]");

        g_orig_grm_check_update = (grm_check_update_fn_t)dlsym(hOb5 ? hOb5 : RTLD_DEFAULT, "GRM_fbrmCheckUpdateFinished");
        hook_got_slot(app_base, 0x0377b270u, (void *)g5_hook_grm_check_update_finished, "appFw.so GOT[GRM_fbrmCheckUpdateFinished]");

        g_orig_draw_framebuffer = (draw_fb_fn_t)dlsym(hOb5 ? hOb5 : RTLD_DEFAULT, "_ZN2ux6gfxeng14GraphicsEngine15drawFramebufferEv");
        hook_got_slot(app_base, 0x0377afe0u, (void *)g5_hook_appfw_draw_framebuffer, "appFw.so GOT[GraphicsEngine::drawFramebuffer]");

#ifdef ZVE10_REAL_DEVICE
        if (g_pPress) hook_got_slot(app_base, 0x0377b664u, (void *)real_appfw_post_mouse_press, "appFw.so GOT[postMousePress]");
        if (g_pRel)   hook_got_slot(app_base, 0x0377af4cu, (void *)real_appfw_post_mouse_release, "appFw.so GOT[postMouseRelease]");
#ifndef ZVE10_USB_SANDBOX
        if (g_orig_g5_in_set_cb)      hook_got_slot(app_base, 0x0377ac34u, (void *)g5_hook_appfw_in_set_cb, "appFw.so GOT[InfraInput::SetCallback]");
        if (g_orig_g5_in_set_keylist) hook_got_slot(app_base, 0x0377b640u, (void *)g5_hook_appfw_in_set_keylist, "appFw.so GOT[InfraInput::SetEventKeyList]");
#endif
#endif

        patch_thumb_jump((void *)(app_base + 0x02ce5f24u + 1u), (void *)g5_hook_appfw_dbglog, "appFw.so dbglog_sink");
        g_orig_seqlog_send = (seqlog_send_fn_t)make_thumb_trampoline_8(app_base + 0x02c2af70u, (void *)g5_hook_appfw_seqlog, "appFw.so seqlog_send");

        /* ADF 错误阻断与原生系统音频通路 0202 保留 */
        patch_adf_error_translator(app_base);
        log_keep_native_audio_path_0202(app_base);
        hook_got_slot(app_base, 0x0377b5d8u, (void *)stub_adf_ext_type, "appFw.so GOT[adf_ext_type]");

        /* DISP_MODE_OPTION 错误打印旁路与 model::get_model_name / 开机拍照模式钳位修复 */
        patch_disp_mode_option_log(app_base);
        patch_get_model_name(app_base);
        patch_boot_still_exposure_mode(app_base);
        patch_lens_mount_menu_flag(app_base);

        /* 统一安装五代菜单与屏幕生命周期钩子（QEMU 与真机全生效，挂载 HUD 与焦点控件） */
        g5_install_menu_boot_hooks(app_base);

        /* 保持五代原生面板参数与字库 Stride 对齐 (彻底根除乱码) */
        patch_panel_device_info(app_base);

        /* =========================================================================
         * 跨代硬件与协议桥接层 (Phase 2): 按严格 DAG 依赖拓扑激活其余 4 大模块
         * ========================================================================= */
        /* DAG 2: 存储挂载与拍摄联锁层 (根除 No SD Card，获取 DCF 句柄，解锁 allowRecord: 1) */
        uintptr_t mpr_base = get_module_base_maps("libmpr.so");
        g4media_on_unmount_cb = g4astra_on_sd_unmounted_cb;
        g4media_pre_mount_mmca_cb = g4usb_msc_release_mmca;
        g4media_movie_rec_evt_cb = g5_rec_beep_on_mpr_event;
        g4media_set_enter_rec_synth_on_err(g4astra_cfg_get_enter_rec_synth_on_err());
        g4media_set_allow_in_camera_format(g4astra_cfg_get_allow_in_camera_format());
        g4media_set_appfw_dmm_remap_enabled(!g4astra_is_safe_mode());
        init_bridge_media(app_base, mpr_base);
        uintptr_t v30_mp5_base = get_module_base_maps("libmp5.so");
        uintptr_t v30_ob5_base = get_module_base_maps("libOb5.so");
        g4media_install_c_fsys_got_hooks(app_base, v30_mp5_base, v30_ob5_base);
        g4backup_set_debounce_ms((uint32_t)g4astra_cfg_get_kv_debounce_ms());
        g4backup_set_disp_histogram_default(g4astra_cfg_get_disp_histogram());
        g4backup_set_hdmi_clean_default(g4astra_cfg_get_hdmi_clean_output());
        g4backup_set_hide_iem_nag_default(g4astra_cfg_get_hide_iem_nag());
        g4backup_set_oobe_fresh_default(g4astra_cfg_get_oobe_on_fresh_kv());
        g4backup_install_hooks(app_base, v30_mp5_base);
        g4backup_set_write_cb(g5_backup_write_cb);
        const uint32_t iso_keys[] = {
            0x02cf0b61u, 0x02cf0b63u, 0x02cf0b65u,
            0x02cf0b67u, 0x02cf0b69u, 0x02cf0b6bu
        };
        for (unsigned i = 0; i < (unsigned)(sizeof(iso_keys) / sizeof(iso_keys[0])); ++i) {
            uint8_t kv_v = 0u;
            int from_kv = 0;
            (void)g4backup_read_effective_bkid_u8(iso_keys[i], &kv_v, &from_kv, 0u);
            if (from_kv != 0 || g4backup_has_persisted_key(iso_keys[i])) {
                g4optics_record_limit(iso_keys[i], kv_v);
                logf_("G4OPTICS_ISO_LIMIT_KEY: src=boot id=0x%08x val=0x%02x", iso_keys[i], (unsigned)kv_v);
            }
        }
        g_astra_menu_app_base = app_base;
        { const g4menu_cokee_ops_t cops = { g4astra_cfg_get_creative_look_liro, g5_cokee_set_liro, g4astra_cfg_get_cont_hi_plus, g5_cokee_set_hiplus, NULL, g4extras_get_yap_grain, g4extras_set_yap_grain, g4extras_get_lcd_cal_preset, g4extras_set_lcd_cal_preset, g4extras_get_lcd_cal_temp_idx, g4extras_set_lcd_cal_temp_idx, g4extras_reset_defaults, g4extras_get_lut_grp_cnt, g4extras_get_lut_grp, g4extras_set_lut_grp, g4extras_get_lut_grp_name, g4extras_get_lut_look_cnt, g4extras_get_lut_look, g4extras_set_lut_look, g4extras_get_lut_look_name, g4astra_cfg_get_ui60_touch_opt, g5_cokee_set_ui60, g4astra_cfg_get_touch_fullscreen, g5_cokee_set_touch_fs, g5_cokee_get_tp_cal_title, g5_cokee_get_tp_cal_armed, g5_cokee_set_tp_cal_action }; g4menu_set_cokee_ops(&cops); }
        {
            const g4liro_pf2_ops_t pf2_ops = {
                g5_liro_pf2_is_mounted, g5_liro_pf2_find_first, g5_liro_pf2_find_next,
                g5_liro_pf2_open, g5_liro_pf2_read, g5_liro_pf2_close
            };
            g4liro_set_pf2_ops(&pf2_ops);
        }
        g4isp_set_vol_key_persisted_cb(g4backup_has_persisted_key_trylock);
        g4usb_set_mmca_safe_mode(g4astra_is_safe_mode());
        if (!g4astra_is_safe_mode()) {
            g4menu_install_hooks(app_base, v30_ob5_base);
        } else {
            logf_("ASTRA_ESCAPE: skipping Cokee hooks");
        }
        g4net_install_hooks(app_base);
        if (g5_should_allow_fresh_kv_oobe()) {
            logf_("BOOT_OOBE: 启动时 g5_backup.kv 不存在且 oobe_on_fresh_kv=1，本次进入五代开机向导 (OOBE) 模式（放行向导屏，禁用 BOOT_BYPASS / BOOT_MENU_FALLBACK / WIZARD_BYPASS）");
        }
        hook_got_slot(app_base, 0x0377ad38u, (void *)g5_hook_appfw_fopen, "appFw.so GOT[fopen]");

        /* DAG 3: 光学拓扑与镜头控制层 (消除 mwf_err[0x9004]，广播镜头 ROM，解除 F--，白名单解锁 E 卡口快门/卡口) */
        uintptr_t mwf_base = get_module_base_maps("libMWF.so");
        g4optics_set_unlock_emount(g4astra_cfg_get_unlock_emount());
        init_bridge_optics(app_base, mwf_base);

        /* DAG 4: ISP 色彩与白平衡管线层 (消除 COND_WAIT_SLOW 挂死，透传创意外观与色温) */
        uintptr_t libobj_base = get_module_base_maps("libObj.so");
        init_bridge_isp(app_base, libobj_base);

        /* DAG 5: USB 模式与供电状态桥接层 (放行 Jack 插入/拔出，对齐 Gadget 掩码，消除 line 190 断言) */
        uintptr_t usb_base = get_module_base_maps("libUsbControl.so");
        g_g4usb_pre_msc_flush_cb = g4backup_flush_if_dirty;
        g4usb_set_conflict_wait_ms((uint32_t)g4astra_cfg_get_usb_conflict_wait_ms());
        g4usb_set_uvc_streaming_enabled(g4astra_cfg_get_uvc_streaming());
        g4usb_set_usb_spoof_zv1m2(g4astra_cfg_get_usb_spoof_zv1m2());
        g4usb_set_ble_spoof_u0(g4astra_cfg_get_ble_spoof_u0());
        g4usb_set_bt_debug(g4astra_cfg_get_bt_debug());
        init_bridge_usb(app_base, usb_base);

        /* OSAL IPC 跨代收发只读诊断探针 (观测 0x00030001 / 0x00020002 / 0x0059000e / 0x0061003c) */
        g5_install_osal_ipc_probe(app_base, libobj_base);
    }

    /* Hook libOb5.so GOT[mmap] (偏移 0x003553f4)，兼容 flags=0x18002 并拦截 MAP_FAILED(-1) */
    if (g_pGetWS) {
        Dl_info ob5_info = {0};
        if (dladdr((void *)g_pGetWS, &ob5_info) && ob5_info.dli_fbase) {
            hook_got_slot((uintptr_t)ob5_info.dli_fbase, 0x003553f4u, (void *)g5_hook_ob5_mmap, "libOb5.so GOT[mmap]");
        }
    }

    dump_maps_summary();

#ifdef ZVE10_USB_SANDBOX
    {
        const char *stop_env = getenv("ASTRA_SB_STOP_BEFORE_MAIN");
        if (stop_env && strcmp(stop_env, "1") == 0) {
            logf_("SANDBOX_STAGE1_OK: 已完成 16MB 栈装载、2730 构造与全部 GOT 装甲 (跳过 _Z4MainPv)");
            return NULL;
        }
        const char *stub_env = getenv("ASTRA_SB_CALL_STUB");
        const char *trace_env = getenv("ASTRA_SB_TRACE");
        if ((stub_env && strcmp(stub_env, "1") == 0) || (trace_env && strcmp(trace_env, "1") == 0)) {
            install_sandbox_step_tracer(hBootG5, hOb5, (void *)pMain);
        }
        if (stub_env && strcmp(stub_env, "1") == 0) {
            logf_("G3 沙盒桩调用 _Z4MainPv(g5_sb_stub_cb)");
            pMain((void *)g5_sb_stub_cb);
            logf_("SANDBOX_STAGE2_RETURNED");
            return NULL;
        }
    }
#endif

#ifdef ZVE10_REAL_DEVICE
    g_real_handoff_stage = "g5_main_loop";
#endif
    logf_("G3 调用 _Z4MainPv(Application_Start)");
    pMain(pStart);                                 /* 预期进入五代主事件循环 */
    logf_("_Z4MainPv 返回（异常退出）");
    g_astra_running = 0;
    return NULL;
}

static int g5_send_internal_event(uint32_t event_id)
{
    return g4hook_send_g5_internal_event(g_appfw_base, event_id);
}

/* Gen4 InfraInput 键码到五代内部动作事件 ID 的映射表 */
typedef struct {
    const char *name;
    uint32_t    g4_code;     /* Gen4 InfraInput 键码 */
    uint32_t    g5_ev_press; /* 五代按下事件 ID */
    uint32_t    g5_ev_rel;   /* 五代抬起事件 ID (单触发写 0) */
} g4_to_g5_key_map_t;

static const g4_to_g5_key_map_t g_key_bridge_map[] = {
    /* 四代硬件真实按键码 (libObj 0x144e360 表) */
    { "UP",          0x0003u, 0x02010000u, 0x02010001u },
    { "DOWN",        0x0030u, 0x02010003u, 0x02010004u },
    { "LEFT",        0x0015u, 0x02010006u, 0x02010007u },
    { "RIGHT",       0x01afu, 0x02010009u, 0x0201000au },
    { "CENTER",      0x01acu, 0x0201000cu, 0x0201000du },
    { "MENU",        0x01abu, 0x0201000fu, 0x02010010u },
    { "FN",          0x7095u, 0x02020000u, 0x02020001u },
    { "PLAY",        0x01f7u, 0x02020003u, 0x02020004u },
    { "DELETE",      0x01f8u, 0x02030000u, 0x02030001u },
    { "DISP",        0x01f9u, 0x0213000au, 0x0213000bu }, /* EVENT_INPUT_SIRCS_DISP_ON/OFF (appFw 0x034ca314, 424 handlers; 物理波轮上键 DISP 仍由 UP 0x0003->0x02010000 承担) */
    { "C1",          0x0066u, 0x02060000u, 0x02060001u }, /* 自定义/虚化键，兼容 0x02060000/0x02150000 */
    { "C2",          0x70e7u, 0x02030000u, 0x02030001u }, /* 自定义2/垃圾桶 */
    { "C3",          0x70ecu, 0x02150006u, 0x02150007u },
    { "MODE_BTN",    0x01c0u, G5_EV_TACT_EXPOSURE_MODE_ON, G5_EV_TACT_EXPOSURE_MODE_OFF }, /* 顶部 Still/Movie/S&Q 模式键 */
    { "ZOOM_WIDE_RAW", 0x001fu, G5_EV_TACT_WIDE_ON, G5_EV_TACT_WIDE_OFF },                /* 快门同轴 W/T 变焦杆 WIDE */
    { "SIRCS_ZOOM_TELE", 0x01fcu, G5_EV_TACT_TELE_ON, G5_EV_TACT_TELE_OFF },              /* SIRCS 变焦 TELE */
    { "SIRCS_ZOOM_WIDE", 0x01fdu, G5_EV_TACT_WIDE_ON, G5_EV_TACT_WIDE_OFF },              /* SIRCS 变焦 WIDE */
    { "REC",         0x01f0u, 0x020f000du, 0x020f000eu }, /* 录制按键 */
    { "SHUTTER_S1",  0x01f4u, 0x020e000eu, 0x020e000fu }, /* 半按对焦 */
    { "SHUTTER_S1_ZVE10", 0x01f1u, 0x020e000eu, 0x020e000fu }, /* 真机 ZV-E10 半按对焦 */
    { "SHUTTER_S2",  0x00a7u, 0x020e0000u, 0x020e0001u }, /* 全按拍照 */
    { "KURU_LEFT",   0x10000000u, 0x02050001u, 0u },        /* 四代 KURU 逆时针 -> 五代左 */
    { "KURU_RIGHT",  0x10000001u, 0x02050000u, 0u },        /* 四代 KURU 顺时针 -> 五代右 */
    { "WHEEL_LEFT",  0x10000003u, 0x02050003u, 0u },        /* 四代 WHEEL2 逆时针 -> 五代 WHEEL2_LEFT */
    { "WHEEL_RIGHT", 0x10000004u, 0x02050002u, 0u },        /* 四代 WHEEL2 顺时针 -> 五代 WHEEL2_RIGHT */

    /* 兼容 QEMU / ASCII / 辅助控制键码 */
    { "UP_QEMU",     0x11u, 0x02010000u, 0x02010001u },
    { "DOWN_QEMU",   0x12u, 0x02010003u, 0x02010004u },
    { "LEFT_QEMU",   0x13u, 0x02010006u, 0x02010007u },
    { "RIGHT_QEMU",  0x14u, 0x02010009u, 0x0201000au },
    { "CENTER_QEMU", 0x0du, 0x0201000cu, 0x0201000du },
    { "MENU_QEMU",   0x10u, 0x0201000fu, 0x02010010u },
    { "MENU_ALT",    0x1bu, 0x0201000fu, 0x02010010u },
    { "FN_QEMU",     0x0eu, 0x02020000u, 0x02020001u },
    { "PLAY_QEMU",   0x1au, 0x02020003u, 0x02020004u },
    { "DELETE_QEMU", 0x1cu, 0x02030000u, 0x02030001u },
    { "C1_QEMU",     0x1fu, 0x02060000u, 0x02060001u },
    { "S1_QEMU",     0x01u, 0x020e000eu, 0x020e000fu },
    { "S2_QEMU",     0x02u, 0x020e0000u, 0x020e0001u },
    { "WHEEL_R_QEMU",0x21u, 0x02050000u, 0u },
    { "WHEEL_L_QEMU",0x22u, 0x02050001u, 0u },
    { "MODE_QEMU",   0x23u, G5_EV_TACT_EXPOSURE_MODE_ON, G5_EV_TACT_EXPOSURE_MODE_OFF },
    { "ZOOM_W_QEMU", 0x24u, G5_EV_TACT_WIDE_ON, G5_EV_TACT_WIDE_OFF },
    { "ZOOM_T_QEMU", 0x25u, G5_EV_TACT_TELE_ON, G5_EV_TACT_TELE_OFF },
};

static int g5_do_inject_g4_key_raw(uint32_t g4_code, int is_press)
{
    for (unsigned i = 0; i < sizeof(g_key_bridge_map) / sizeof(g_key_bridge_map[0]); i++) {
        if (g_key_bridge_map[i].g4_code == g4_code) {
            uint32_t ev = is_press ? g_key_bridge_map[i].g5_ev_press : g_key_bridge_map[i].g5_ev_rel;
            if (ev == 0 && !is_press) return 0;
            int rc = g5_send_internal_event(ev);
            /* 针对 C1、REC、半按对焦与全按快门，双发辅助事件提升五代相机状态机响应 */
            if (g4_code == 0x0066u || g4_code == 0x1fu) {
                g5_send_internal_event(is_press ? 0x02150000u : 0x02150001u);
            } else if (g4_code == 0x01f1u || g4_code == 0x01f4u || g4_code == 0x01u) {
                g5_send_internal_event(is_press ? 0x02150017u : 0x02150018u); /* AF-ON */
            } else if (g4_code == 0x00a7u || g4_code == 0x02u) {
                g5_send_internal_event(is_press ? 0x02070000u : 0x020f0007u); /* TACT_CAP */
            } else if (g4_code == 0x01f0u) {
                g5_send_internal_event(is_press ? 0x0215000fu : 0x02150010u); /* STARTSTOP */
            }
            logf_("KEY_BRIDGE: g4_code=0x%04x (%s) %s -> g5_ev=0x%08x rc=%d",
                  g4_code, g_key_bridge_map[i].name, is_press ? "PRESS" : "RELEASE", ev, rc);
            return rc;
        }
    }
    logf_("KEY_BRIDGE: 未映射的 g4_code=0x%04x (press=%d)", g4_code, is_press);
    return -1;
}

/* 按键 60ms 状态保持机制：非阻塞延时释放线程，彻底杜绝短按丢失与回调阻塞 */
struct key_hold_entry {
    uint32_t g4_code;
    uint64_t press_ms;
    volatile int pressed;
    volatile int pending_rel;
};

#define KEY_HOLD_CAP 32
static struct key_hold_entry g_key_holds[KEY_HOLD_CAP];
static pthread_mutex_t g_key_hold_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t  g_key_hold_once = PTHREAD_ONCE_INIT;

static void *key_hold_worker_thread(void *arg)
{
    (void)arg;
    while (1) {
        usleep(10000); /* 10ms 扫描周期 */
        uint64_t now = g5_msec_now();
        pthread_mutex_lock(&g_key_hold_mtx);
        for (unsigned i = 0; i < KEY_HOLD_CAP; i++) {
            if (g_key_holds[i].pending_rel && (now - g_key_holds[i].press_ms >= 60ULL)) {
                uint32_t code = g_key_holds[i].g4_code;
                g_key_holds[i].pending_rel = 0;
                g_key_holds[i].pressed = 0;
                pthread_mutex_unlock(&g_key_hold_mtx);
                g5_do_inject_g4_key_raw(code, 0);
                pthread_mutex_lock(&g_key_hold_mtx);
            }
        }
        pthread_mutex_unlock(&g_key_hold_mtx);
    }
    return NULL;
}

static void start_key_hold_worker(void)
{
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 64u * 1024u);
    pthread_create(&th, &at, key_hold_worker_thread, NULL);
    pthread_attr_destroy(&at);
}

static int g5_inject_g4_key(uint32_t g4_code, int is_press)
{
    pthread_once(&g_key_hold_once, start_key_hold_worker);

    /* 滚轮单脉冲无需维持与延迟释放 */
    if (g4_code == 0x21 || g4_code == 0x22 ||
        g4_code == 0x10000000u || g4_code == 0x10000001u ||
        g4_code == 0x10000003u || g4_code == 0x10000004u) {
        return g5_do_inject_g4_key_raw(g4_code, 1);
    }

    pthread_mutex_lock(&g_key_hold_mtx);
    int slot = -1;
    for (int i = 0; i < KEY_HOLD_CAP; i++) {
        if (g_key_holds[i].pressed && g_key_holds[i].g4_code == g4_code) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < KEY_HOLD_CAP; i++) {
            if (!g_key_holds[i].pressed && !g_key_holds[i].pending_rel) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) slot = 0;

    if (is_press) {
        g_key_holds[slot].g4_code = g4_code;
        g_key_holds[slot].press_ms = g5_msec_now();
        g_key_holds[slot].pressed = 1;
        g_key_holds[slot].pending_rel = 0;
        pthread_mutex_unlock(&g_key_hold_mtx);
        return g5_do_inject_g4_key_raw(g4_code, 1);
    } else {
        uint64_t now = g5_msec_now();
        uint64_t dt = now - g_key_holds[slot].press_ms;
        if (dt >= 60ULL) {
            g_key_holds[slot].pressed = 0;
            g_key_holds[slot].pending_rel = 0;
            pthread_mutex_unlock(&g_key_hold_mtx);
            return g5_do_inject_g4_key_raw(g4_code, 0);
        } else {
            g_key_holds[slot].pending_rel = 1;
            pthread_mutex_unlock(&g_key_hold_mtx);
            logf_("KEY_HOLD: g4_code=0x%04x 保持按下状态 (持续 %llu ms < 60ms, 异步延迟释放)",
                  g4_code, (unsigned long long)dt);
            return 0;
        }
    }
}

/* 通用唤醒与切屏目标控制状态（QEMU 与真机均需使用） */
static int g_wake_pipe[2] = { -1, -1 };
static pthread_once_t g_wake_pipe_once = PTHREAD_ONCE_INIT;
static volatile int g_pending_switch_target = 0;
static volatile int g_boost_render_flag = 0;

static void g5_init_wake_pipe(void)
{
    if (pipe(g_wake_pipe) != 0) {
        g_wake_pipe[0] = -1;
        g_wake_pipe[1] = -1;
        return;
    }
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(g_wake_pipe[i], F_GETFL, 0);
        if (fl >= 0) (void)fcntl(g_wake_pipe[i], F_SETFL, fl | O_NONBLOCK);
        int fdfl = fcntl(g_wake_pipe[i], F_GETFD, 0);
        if (fdfl >= 0) (void)fcntl(g_wake_pipe[i], F_SETFD, fdfl | FD_CLOEXEC);
    }
}

static void g5_wake_render_driver(void)
{
    pthread_once(&g_wake_pipe_once, g5_init_wake_pipe);
    if (g_wake_pipe[1] >= 0) {
        char b = 'W';
        ssize_t r = write(g_wake_pipe[1], &b, 1);
        (void)r;
    }
}

#ifndef ZVE10_REAL_DEVICE
enum {
    G5_TOUCH_DOWN = 1,
    G5_TOUCH_MOVE = 2,
    G5_TOUCH_UP   = 3,
};

struct g5_touch_ev {
    uint8_t kind;
    int16_t x;
    int16_t y;
};

#define G5_TOUCH_Q_CAP 64
static pthread_mutex_t g_touch_mtx = PTHREAD_MUTEX_INITIALIZER;
static struct g5_touch_ev g_touch_q[G5_TOUCH_Q_CAP];
static unsigned g_touch_head = 0, g_touch_tail = 0;
static volatile uint32_t g_touch_rx_seq __attribute__((unused)) = 0;
static volatile uint32_t g_touch_applied_seq __attribute__((unused)) = 0;

static void g5_touch_push(uint8_t kind, int16_t x, int16_t y)
{
    pthread_mutex_lock(&g_touch_mtx);
    unsigned next = (g_touch_head + 1u) % G5_TOUCH_Q_CAP;
    if (next == g_touch_tail) {
        /* 队列满时优先覆盖最旧事件，确保最新手指位置绝不丢失 */
        g_touch_tail = (g_touch_tail + 1u) % G5_TOUCH_Q_CAP;
    }
    g_touch_q[g_touch_head].kind = kind;
    g_touch_q[g_touch_head].x = x;
    g_touch_q[g_touch_head].y = y;
    g_touch_head = next;
    pthread_mutex_unlock(&g_touch_mtx);
    g5_wake_render_driver();
}
#endif

static void install_g4_key_intercept(uintptr_t libobj_base)
{
    if (!libobj_base) return;
    static volatile int s_installed = 0;
    if (__sync_lock_test_and_set(&s_installed, 1)) return;

    /* 1. 初始化真机触屏/按键/电源桥接层 (模块 6) */
    init_bridge_input(libobj_base, g_appfw_base);

    /* 2. 移除四代 InputService::callback_direct / callback_dial_signed_speed 冲突跳板，输入全权交由五代 libOb5 原生通道 */
    logf_("G4_TP_BRIDGE: 已移除 libObj callback_direct/callback_dial_signed_speed 冲突跳板，输入全权由五代 libOb5 处理");
}

#define G4HOST_TARGET_QEMU_PHASE_TOUCH_UART
#include "g4host_target_qemu.h"
#undef G4HOST_TARGET_QEMU_PHASE_TOUCH_UART

/* =========================================================================
 * 五代 UI 屏幕管理器与生命周期核心钩子（QEMU 与真机全生效）
 * 作用：拦截向导屏并重定向、放行 rep_boot_can_open 挂载全套 HUD 控件树
 * ========================================================================= */
#define ASTRA_SCR_INVALID   0x3f6u
#define ASTRA_SCR_BOOT_CTRL 0x2f0u
#define ASTRA_SCR_SHOOTING  0x2ecu
#define ASTRA_SCR_MENU_CTRL 0x2efu
#define ASTRA_SCR_MENU_SUB  0x300u
#define ASTRA_SCR_MENU_UI   0x27fu

#define APPFW_OFF_PCM_OPEN_SCREEN          0x0167b514u
#define APPFW_OFF_PCM_ENQUEUE_OPEN         0x0167c968u
#define APPFW_OFF_PCM_GET_TOP_SCR          0x0165d9f6u
#define APPFW_OFF_SCR0039_OPEN             0x0184e4e4u
#define APPFW_OFF_REP_BOOT_INIT            0x017f95a8u
#define APPFW_OFF_REP_BOOT_CAN_OPEN        0x017f91b0u
#define APPFW_OFF_APP_GET_NEXT_EVT         0x0054f548u
#define APPFW_OFF_VENEER_TRANSLATE_3_EVS   0x01910410u
#define APPFW_OFF_TRANSLATE_3_EVS_TGT      0x0054bb78u
#define APPFW_OFF_VENEER_CUSTOM_KEY_REMAP  0x01910708u
#define APPFW_OFF_CUSTOM_KEY_REMAP_TGT     0x0054c940u
#define APPFW_OFF_VENEER_INHIBIT_FILTER    0x0190f288u
#define APPFW_OFF_INHIBIT_FILTER_TGT       0x0054fe40u
#define APPFW_OFF_PROP_19BA_SETTER         0x01f154b4u
#define APPFW_OFF_PROP_19BA_VAL            0x0749452cu
#define APPFW_OFF_PROP_19BA_SYNC           0x07494530u
#define APPFW_OFF_BOOT_INFO_BSS            0x0742d18cu
#define APPFW_OFF_DATE_TIME_SET_STATUS_BSS 0x0742d23cu /* prop 0x196 date_time_set_status (0=MANUALLY, 2=NOT_SET) */
#define APPFW_OFF_NOLENS_LOCK_VAL          0x0742cd42u /* uint8_t  is_no_lens_release_lock_on val */
#define APPFW_OFF_NOLENS_LOCK_SYNC         0x0742cd43u /* uint8_t  is_no_lens_release_lock_on sync */
#define APPFW_OFF_RELEASE_LOCK_VAL         0x07431618u /* uint32_t release_lock val (2=LOCK, 3=UNLOCK) */
#define APPFW_OFF_RELEASE_LOCK_SYNC        0x0743161cu /* uint32_t release_lock sync */
#define APPFW_OFF_RELEASE_WO_LENS_VAL      0x07435a5cu /* uint32_t setting_release_wo_lens val (0=ENABLE, 1=DISABLE) */
#define APPFW_OFF_RELEASE_WO_LENS_SYNC     0x07435a60u /* uint32_t setting_release_wo_lens sync */
#define APPFW_OFF_GET_RELEASE_WO_LENS_VAL  0x01f388d4u /* lock-free getter returning &setting_release_wo_lens.val */
#define APPFW_OFF_GET_RELEASE_WO_LENS_SYNC 0x01f388ecu /* lock-free getter returning &setting_release_wo_lens.sync */
#define APPFW_OFF_CAUTION_NOLENS_FN        0x00794a9au /* dlt25 (PCM 0x2e3) predicate checker */
#define APPFW_OFF_CAUTION_NOLENS_SLOT      0x0388c8bcu /* .data caution table function pointer slot */
#define APPFW_OFF_CAUTION_NOLENS_SCR_ID    0x0388c8ccu /* .data caution table screen id (0x2e3) */
#define APPFW_OFF_MPR_POWER_OFF_WRAP       0x02b1bce4u /* sequence_power_off -> mpr::PowerOff(0x1024) 阻塞等待封装 */
#define APPFW_OFF_SEQ_POWER_ON_RUN         0x02aab07cu /* sequence_power_on::run() 主恢复流程 (prolog 8B, 4B 对齐) */
#define APPFW_OFF_SEQ_POWER_ON_WBI_RUN     0x02aab374u /* WBI 热唤醒 sequence_power_on::run() 实机路径 (vtable 0x03768ec0, prolog 12B, 4B 对齐) */
#define APPFW_OFF_POST_NOTIFY_EVT          0x01c1b796u /* model::post_notify_event(const uint32_t evt20[5]) (0x01000082 投递入口) */
#define APPFW_OFF_PANEL_OUT_BUSY_WRAP      0x02b14f8au /* sequence_power_off -> sub_02b2ba50 面板输出忙状态查询 (prolog 12B, 2-mod-4) */
#define APPFW_OFF_MPR_POWER_ON_WRAP        0x02b1bd08u /* sequence_power_on -> mpr::PowerOn(0x1025) 阻塞等待封装 */
#define APPFW_OFF_UPM_CMP_I_INV_WRAP       0x02b1e888u /* UPM_CMD_INPUT_INVALID_CMP (0x0092014a) 封装 */
#define APPFW_OFF_UPM_CMP_OFF_OK_WRAP      0x02b1e8acu /* UPM_CMD_OFF_CMP (0x00920144) + 等 0x00920147 封装 */
#define APPFW_OFF_UPM_CMP_ON_OK_WRAP       0x02b1e8d0u /* sequence_power_on -> UPM 0x00920146 握手封装 */
#define IM_ELF_BASE_ADDR                   0x00008000u /* 真机宿主 /usr/bin/im.elf 加载基址 */
#define IM_ELF_ADDR_CALL_SYM               0x0000ae1cu /* im.elf 模块 inact/sus 分发器: int(void *dl_h, const char *sym, int no_arg) */
#define IM_ELF_ADDR_WRITE_POWER_STATE      0x00009548u /* im.elf /sys/power/state 写入器: int(int is_warm) */
#define IM_ELF_ADDR_FSCK_SETTING           G4PWR_IM_ELF_ADDR_FSCK_SETTING /* im.elf WBI 唤醒 /setting umount + fork/dosfsck */
#define APPFW_OFF_GPS_LAT_FMT              0x01be0968u /* GPS 纬度 EXIF 格式化 (prolog 12B, 含 0x5e/0x62/0x66 除法) */
#define APPFW_OFF_HDMI_GET_OUT_FRATE       0x02b289f0u /* Infra_HDMI::hdmi_get_output_frame_rate_set (4K24 HDMI 帧率修正) */
#define APPFW_OFF_MOVIE_TRK_CANCEL_20B5    0x01c89b90u /* 视频模式触控/中央键取消跟踪 UI action 0x20b5 入口 */
#define APPFW_OFF_GPS_DIR_FMT              0x01be0a30u /* GPS 方向/海拔 EXIF 格式化 (prolog 8B, 含 0xd2 除法) */
#define APPFW_OFF_GPS_LON_FMT              0x01be0a80u /* GPS 经度 EXIF 格式化 (prolog 12B, 含 0x72/0x76/0x7a 除法) */
#define ASTRA_WAKE_EVT_ID                  0x5a564551u

typedef int  (*pcm_open_screen_fn_t)(void *pcm_obj, const uint32_t *cur_scr, const uint32_t *next_scr,
                                     const uint32_t *opt_scr, uint32_t a4, uint32_t b1, uint32_t b2,
                                     uint32_t a7, uint32_t a8);
typedef void (*scr0039_open_fn_t)(void *scr_obj, const uint32_t *next_scr, const uint32_t *opt_scr,
                                  const uint32_t *extra_scr);
typedef int  (*rep_boot_init_fn_t)(void *rep_obj);
typedef int  (*rep_boot_can_open_fn_t)(void *rep_obj);
/* ARM AAPCS: uint64_t timeout 为第 4 参数(8B对齐跳过r3，经栈传递) */
typedef int  (*app_get_next_evt_fn_t)(void *ctx, uint32_t *out_evt, int wait_flag, uint64_t timeout);
typedef void (*g5_translate_3_evs_fn_t)(void *mgr, uint32_t *ev1, uint32_t *ev2, uint32_t *ev3,
                                        const g5_infra_input_ev_t *raw_ev);
typedef void (*g5_custom_key_remap_fn_t)(void *mgr, uint32_t *out_ev, uint32_t *out_saved,
                                         const void *raw_ptr, uint32_t mode_arg);
typedef void (*g5_global_inhibit_fn_t)(void *mgr, uint32_t *out_evt);
typedef volatile uint32_t *(*g5_u32_ptr_getter_fn_t)(void);
typedef uint32_t (*g5_caution_nolens_check_fn_t)(void);
typedef void (*g5_infra_io_fn_t)(const void *in, uint32_t *out_err);
typedef void (*g5_seq_power_on_fn_t)(void *self);
typedef void (*g5_post_notify_evt_fn_t)(const uint32_t *evt20);
typedef int  (*im_call_sym_fn_t)(void *dl_handle, const char *sym_name, int no_arg_flag);
typedef int  (*im_write_power_state_fn_t)(int is_warm);
typedef void (*g5_gps_exif_fmt_fn_t)(void *a0, void *out_w, void *a2, const void *info);

static void *volatile g_pcm_obj = NULL;
static volatile uint32_t g_last_cur_scr = ASTRA_SCR_INVALID;
static volatile uint32_t g_last_next_scr = ASTRA_SCR_INVALID;
static volatile uint32_t g_cached_top_scr = ASTRA_SCR_INVALID;
static volatile uint32_t g_pcm_open_cnt = 0;
static volatile long g_pcm_tid = 0;
static volatile long g_evt_loop_tid = 0;
static volatile int g_switch_in_progress = 0;
static volatile int g_boot_bypass_done = 0;
static volatile int g_rep_boot_key_patched = 0;
static volatile int g_menu_boot_completed = 0;
static volatile int g_menu_fallback_queued = 0;
static volatile int g_in_poweroff_seq = 0;
static volatile uint32_t g_poweroff_seq_ts_ms = 0u;
static volatile uint32_t g_poweroff_off_ok_ts_ms = 0u;
static volatile int g_poweroff_01000082_injected = 0;
static volatile int g_pending_bis_solidify = 0;
static volatile uint32_t g_im_fsck_skip_cnt = 0u;
#define G5_POWEROFF_SEQ_TIMEOUT_MS       15000u
#define G5_POWEROFF_01000082_FALLBACK_MS 4000u

static inline void g5_reset_poweroff_watchdog_state(void)
{
    __atomic_store_n(&g_in_poweroff_seq, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_poweroff_seq_ts_ms, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_poweroff_off_ok_ts_ms, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_poweroff_01000082_injected, 0, __ATOMIC_RELEASE);
}

static pcm_open_screen_fn_t         g_orig_pcm_open_screen = NULL;
static scr0039_open_fn_t            g_orig_scr0039_open = NULL;
static rep_boot_init_fn_t           g_orig_rep_boot_init = NULL;
static rep_boot_can_open_fn_t       g_orig_rep_boot_can_open = NULL;
static app_get_next_evt_fn_t        g_orig_app_get_next_evt = NULL;
static g5_translate_3_evs_fn_t      g_orig_translate_3_evs = NULL;
static g5_custom_key_remap_fn_t     g_orig_custom_key_remap = NULL;
static g5_global_inhibit_fn_t       g_orig_global_inhibit = NULL;
static g5_caution_nolens_check_fn_t g_orig_caution_nolens_check = NULL;
static g5_infra_io_fn_t             g_orig_mpr_power_off = NULL;
static g5_seq_power_on_fn_t         g_orig_seq_power_on_run = NULL;
static g5_seq_power_on_fn_t         g_orig_seq_power_on_wbi_run = NULL;
static g5_infra_io_fn_t             g_orig_panel_out_busy = NULL;
static g5_infra_io_fn_t             g_orig_mpr_power_on = NULL;
static g5_infra_io_fn_t             g_orig_upm_cmp_i_inv = NULL;
static g5_infra_io_fn_t             g_orig_upm_cmp_off_ok = NULL;
static g5_infra_io_fn_t             g_orig_upm_cmp_on_ok = NULL;
static im_call_sym_fn_t             g_orig_im_call_sym = NULL;
static im_write_power_state_fn_t    g_orig_im_write_power_state = NULL;
static void                        *g_wbi_ob5_dl_handle = NULL;
static g5_gps_exif_fmt_fn_t         g_orig_gps_lat_fmt = NULL;
typedef void (*g5_hdmi_get_frate_fn_t)(const uint32_t *in_s, uint32_t *out_s);
typedef void (*g5_void_fn_t)(void);
static g5_hdmi_get_frate_fn_t       g_orig_hdmi_get_out_frate = NULL;
static g5_void_fn_t                 g_orig_movie_trk_cancel_20b5 = NULL;
static g5_gps_exif_fmt_fn_t         g_orig_gps_dir_fmt = NULL;
static g5_gps_exif_fmt_fn_t         g_orig_gps_lon_fmt = NULL;

static volatile uint32_t g_g5_tr3_dial_log_cnt = 0;
static volatile uint32_t g_g5_remap_log_cnt = 0;
static volatile uint32_t g_g5_remap_same_log_cnt = 0;
static volatile uint32_t g_g5_inhibit_bypass_cnt = 0;
static volatile uint32_t g_caution_nolens_hook_cnt = 0u;
static volatile uint32_t g_poweroff_i_inv_cnt = 0u;
static pthread_mutex_t g_remote_regist_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t g_remote_regist_hooked_cnt = 0u;
static volatile uint32_t g_gps_guard_cnt = 0u;

/* 安全替换 16 字节 ARM PLT/long-branch veneer（前 8B 为 ldr pc, [pc, #-4] + 目标地址），直接返回原 Thumb 目标 (+1) */
static void *patch_arm_veneer_jump(uintptr_t veneer_va, const uint8_t exp_veneer16[16],
                                   uintptr_t target_va, const uint8_t exp_target8[8],
                                   void *hook_fn, const char *name)
{
    if ((veneer_va & 3u) != 0u) {
        logf_("HOOK_VENEER_ERR: %s veneer=%p 非 4B 对齐", name, (void *)veneer_va);
        return NULL;
    }
    if (memcmp((const void *)veneer_va, exp_veneer16, 16) != 0) {
        const uint8_t *v = (const uint8_t *)veneer_va;
        logf_("HOOK_VENEER_WARN: %s veneer 签名不匹配 (%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x)",
              name, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7],
              v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
        return NULL;
    }
    if (memcmp((const void *)target_va, exp_target8, 8) != 0) {
        const uint8_t *t = (const uint8_t *)target_va;
        logf_("HOOK_VENEER_WARN: %s target 签名不匹配 (%02x%02x%02x%02x %02x%02x%02x%02x)",
              name, t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7]);
        return NULL;
    }
    uintptr_t page = veneer_va & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096 * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        logf_("HOOK_VENEER_ERR: %s mprotect(%p) 失败 errno=%d", name, (void *)page, errno);
        return NULL;
    }
    volatile uint32_t *p32 = (volatile uint32_t *)veneer_va;
    p32[0] = 0xe51ff004u; /* ldr pc, [pc, #-4] */
    p32[1] = (uint32_t)(uintptr_t)hook_fn;
    __builtin___clear_cache((char *)veneer_va, (char *)veneer_va + 8);
    logf_("HOOK_VENEER: %s (%p -> %p, orig_thumb=%p) 安装成功",
          name, (void *)veneer_va, hook_fn, (void *)(target_va | 1u));
    return (void *)(target_va | 1u);
}

static void g5_hook_translate_3_evs(void *mgr, uint32_t *ev1, uint32_t *ev2, uint32_t *ev3,
                                    const g5_infra_input_ev_t *raw_ev)
{
    if (g_orig_translate_3_evs) {
        g_orig_translate_3_evs(mgr, ev1, ev2, ev3, raw_ev);
    }
    if (!raw_ev || !ev1) return;

    uint32_t orig_ev1 = *ev1;
    uint32_t code = raw_ev->event_code;
    int32_t  st   = raw_ev->status;
    unsigned axis = 0u;
    /* 0x01d2 电源拨片统一由 g5_real_diag_input_cb 成对注入 0x0002 (PRESS->30ms->RELEASE)，此处不重复单边触发 0x020f0005 */
    static g4input_dial_debounce_t s_tr3_dial_db = { { 0ULL, 0ULL, 0ULL }, { 0, 0, 0 } };
    int rc = g4input_remap_dual_dial_ev(&s_tr3_dial_db, code, st, g5_msec_now(), ev1, ev2, ev3, &axis, (int32_t *)&ev1[3]);
    if (axis && g_appfw_base) {
        static volatile uint32_t raw_count[2];
        uintptr_t base = g_appfw_base;
        uint32_t mode = *(const volatile uint32_t *)(base + 0x0743c498u);
        if (__sync_add_and_fetch(&raw_count[mode >= 12u], 1u) <= 24u)
            logf_("G5_DIAL_RAW: mode=%u gsm=%u code=%x st=%d axis=%u rc=%d ev=%x->%x", mode,
                *(const volatile uint32_t *)(base + 0x0743bf88u), code, st, axis, rc, orig_ev1, *ev1);
    }
    if (rc == 1) {
        uint32_t cnt = __sync_add_and_fetch(&g_g5_tr3_dial_log_cnt, 1u);
        if (cnt <= 32u || (cnt % 100u) == 0u) {
            logf_("G5_TR3_DIAL[#%u]: code=0x%08x st=%d orig=0x%08x -> mapped=0x%08x axis=%u",
                  cnt, code, st, orig_ev1, *ev1, axis);
        }
    }
}

static int g5_is_shooting_diag_key(uint32_t ev)
{
    return (ev == 0x02010003u || ev == 0x02010006u || ev == 0x02010009u ||
            ev == 0x0201000cu || ev == 0x02030000u || ev == 0x02150000u ||
            ev == 0x0215000fu);
}

static void g5_hook_custom_key_remap(void *mgr, uint32_t *out_ev, uint32_t *out_saved,
                                     const void *raw_ptr, uint32_t mode_arg)
{
    uint32_t before = out_ev ? *out_ev : 0x143u;
    if (g_orig_custom_key_remap) {
        g_orig_custom_key_remap(mgr, out_ev, out_saved, raw_ptr, mode_arg);
    }
    uint32_t after = out_ev ? *out_ev : 0x143u;
    if (after != before) {
        uint32_t cnt = __sync_add_and_fetch(&g_g5_remap_log_cnt, 1u);
        if (cnt <= 80u || (cnt % 50u) == 0u) {
            uint32_t saved = out_saved ? *out_saved : 0x143u;
            logf_("G5_KEY_REMAP[#%u mode=0x%x]: 0x%08x -> 0x%08x (saved=0x%08x)",
                  cnt, mode_arg, before, after, saved);
        }
    } else if (after != 0x143u && (after & 0xff000000u) == 0x02000000u &&
               (mode_arg == 0u || mode_arg == 1u || g5_is_shooting_diag_key(after))) {
        uint32_t cnt = __sync_add_and_fetch(&g_g5_remap_same_log_cnt, 1u);
        if (cnt <= 40u) {
            uint32_t saved = out_saved ? *out_saved : 0x143u;
            logf_("G5_KEY_REMAP_SAME[#%u mode=0x%x]: 0x%08x -> 0x%08x (saved=0x%08x)",
                  cnt, mode_arg, before, after, saved);
        }
    }
}

typedef int32_t *(*g5_touch_area_fn_t)(int32_t *);
static g5_touch_area_fn_t g5_orig_touch_area;
static int32_t *g5_get_touch_area(int32_t *rect)
{
    int32_t *out = g5_orig_touch_area(rect);
    if (!rect || out != rect || !g_appfw_base ||
        (!g4astra_cfg_get_touch_fullscreen() && !g4input_tp_cal_is_armed())) return out;
    uint32_t area = *(const volatile uint32_t *)(g_appfw_base + 0x03d53c28u);
    int32_t prev[4];
    memcpy(prev, rect, sizeof(prev));
    int changed = g4input_touch_fullscreen(rect, area, 1);
    static volatile uint32_t logs;
    if (__sync_add_and_fetch(&logs, 1u) <= 16u)
        logf_("G5_TOUCH_AREA: area=%u orig=%d,%d,%d,%d expanded=%d",
              area, prev[0], prev[1], prev[2], prev[3], changed);
    return out;
}

typedef void (*g5_af_enable_area_fn_t)(uint32_t mode, int32_t *x0, int32_t *x1, int32_t *y0, int32_t *y1);
static g5_af_enable_area_fn_t g5_orig_af_enable_area = NULL;
static void g5_hook_af_enable_area(uint32_t mode, int32_t *x0, int32_t *x1, int32_t *y0, int32_t *y1)
{
    if (g5_orig_af_enable_area) {
        g5_orig_af_enable_area(mode, x0, x1, y0, y1);
    }
    if (!x0 || !x1 || !y0 || !y1 ||
        (!g4astra_cfg_get_touch_fullscreen() && !g4input_tp_cal_is_armed())) {
        return;
    }
    int32_t ox0 = *x0, ox1 = *x1, oy0 = *y0, oy1 = *y1;
    int changed = g4input_expand_af_enable_area(x0, x1, y0, y1, 1);
    if (changed) {
        static volatile uint32_t af_area_logs = 0u;
        uint32_t c = __sync_add_and_fetch(&af_area_logs, 1u);
        if (c <= 16u) {
            logf_("G5_AF_AREA_FS #%u: mode=%u orig=[%d..%d,%d..%d] -> [%d..%d,%d..%d]",
                  c, mode, ox0, ox1, oy0, oy1, *x0, *x1, *y0, *y1);
        }
    }
}

typedef void (*g5_touch_osd2yuv_fn_t)(int32_t *out_x, int32_t *out_y, int32_t osd_x, int32_t osd_y);
static g5_touch_osd2yuv_fn_t g5_orig_touch_osd2yuv = NULL;
static void g5_hook_touch_osd2yuv(int32_t *out_x, int32_t *out_y, int32_t osd_x, int32_t osd_y)
{
    if (g5_orig_touch_osd2yuv) {
        g5_orig_touch_osd2yuv(out_x, out_y, osd_x, osd_y);
    }
    static volatile uint32_t s_osd2yuv_logs = 0u;
    uint32_t c = __sync_add_and_fetch(&s_osd2yuv_logs, 1u);
    if (c <= 64u) {
        logf_("G5_TOUCH_OSD2YUV #%u: osd=(%d,%d) -> yuv=(%d,%d) hdmi=%d",
              c, (int)osd_x, (int)osd_y,
              out_x ? (int)*out_x : -1, out_y ? (int)*out_y : -1,
              g4usb_is_hdmi_connected());
    }
}

static int g5_hook_shoot_dial_fn(void *self, uint32_t item_id, int32_t step, uint32_t dial_type);
typedef int (*g5_shoot_dial_fn_t)(void *self, uint32_t item_id, int32_t step, uint32_t dial_type);
static g5_shoot_dial_fn_t g_orig_shoot_dial_fn = NULL;
/* Reserve trace capacity for movie mode even after extensive still shooting. */
static volatile uint32_t g_g5_shoot_dial_log_cnt[2];

static void g5_trace_iso_options(uintptr_t base)
{
    /* f90c557: option +0x5c callbacks read two separate runtime tables.
     * A model mask alone does not describe whether an option is selectable. */
    static const uint8_t iso_sig[] = {0x90, 0xf8, 0x24, 0x40};
    static pthread_mutex_t trace_lock = PTHREAD_MUTEX_INITIALIZER;
    static uint32_t s_iso_trace_cnt = 0u;
    static uint32_t s_last_mode = 0xffffffffu;
    static uint8_t  s_last_snap[16];
    if (!base || g4astra_is_safe_mode() ||
        memcmp((const void *)(base + 0x121cf70u), iso_sig, sizeof(iso_sig)) ||
        memcmp((const void *)(base + 0x121c93cu), iso_sig, sizeof(iso_sig))) return;
    uint32_t mode = *(const volatile uint32_t *)(base + 0x0743c498u);
    const volatile uint8_t *iso = (const volatile uint8_t *)(base + 0x07435f84u);
    const volatile uint8_t *lim = (const volatile uint8_t *)(base + 0x07435fbcu);
    uint8_t cur[16] = {
        iso[11], iso[12], iso[14], iso[35], iso[36], iso[39], iso[40], iso[41],
        lim[11], lim[12], lim[14], lim[35], lim[36], lim[39], lim[40], lim[41]
    };
    /* Screen, dial and heartbeat callbacks can sample concurrently. */
    if (pthread_mutex_trylock(&trace_lock) != 0) return;
    if (s_iso_trace_cnt >= 24u || (s_iso_trace_cnt > 0u && mode == s_last_mode &&
        memcmp(cur, s_last_snap, sizeof(cur)) == 0)) {
        pthread_mutex_unlock(&trace_lock);
        return;
    }
    s_last_mode = mode;
    memcpy(s_last_snap, cur, sizeof(cur));
    uint32_t trace_no = ++s_iso_trace_cnt;
    pthread_mutex_unlock(&trace_lock);
    logf_("G5_ISO_FLAGS #%u: mode=%u ISO[50,64,100,12800,16000,32000,40000,51200]=%u,%u,%u,%u,%u,%u,%u,%u limit=%u,%u,%u,%u,%u,%u,%u,%u",
          trace_no, mode,
          cur[0], cur[1], cur[2], cur[3], cur[4], cur[5], cur[6], cur[7],
          cur[8], cur[9], cur[10], cur[11], cur[12], cur[13], cur[14], cur[15]);
}

static int g5_hook_shoot_dial_fn(void *self, uint32_t item_id, int32_t step, uint32_t dial_type)
{
    uintptr_t base = g_appfw_base;
    uint32_t shoot_mode = base ? *(const volatile uint32_t *)(base + 0x0743c498u) : 0u;
    uint32_t gsm        = base ? *(const volatile uint32_t *)(base + 0x0743bf88u) : 0u;
    uint32_t mydial     = base ? *(const volatile uint32_t *)(base + 0x0743c88cu) : 0u;
    uint32_t ee_en      = base ? *(const volatile uint32_t *)(base + 0x0742bd9cu) : 0u;
    if (base && !g4astra_is_safe_mode()) {
        static uint32_t s_last_dial_mode = 0xffffffffu;
        if (__atomic_exchange_n(&s_last_dial_mode, shoot_mode, __ATOMIC_RELAXED) != shoot_mode) {
            (void)g4menu_patch_iso_ui_masks(base);
            g4optics_sync_iso_and_qfhd_runtime(base, 0);
        }
    }
    uint32_t mapped     = base ? g4input_remap_shoot_dial_item(
                                     item_id, step, dial_type, shoot_mode, gsm, mydial, ee_en)
                               : item_id;
    unsigned movie = (shoot_mode >= 12u && shoot_mode <= 29u);
    uint32_t cnt = __sync_add_and_fetch(&g_g5_shoot_dial_log_cnt[movie], 1u);
    if (base) g5_trace_iso_options(base);
    int rc = g_orig_shoot_dial_fn ? g_orig_shoot_dial_fn(self, mapped, step, dial_type) : 0;
    if (base && movie && cnt <= 12u) {
        uint8_t ss_inh = *(const volatile uint8_t *)(base + 0x07a22053u);
        uint8_t ap_inh = *(const volatile uint8_t *)(base + 0x07a22054u);
        logf_("G5_MOVIE_DIAL: mode=%u aperture_lock=%u shutter_lock=%u (0=locked) ap_inh=%u ss_inh=%u rc=%d",
              shoot_mode, *(const volatile uint32_t *)(base + 0x074833f8u),
              *(const volatile uint32_t *)(base + 0x07483408u),
              (unsigned)ap_inh, (unsigned)ss_inh, rc);
    }
    if (cnt <= 40u) {
        logf_("G5_SHOOT_DIAL_FN #%u: mode=%u dial=%u step=%d item=0x%x->0x%x gsm=%u mydial=%u ee_en=%u rc=%d",
              cnt, shoot_mode, dial_type, (int)step, item_id, mapped, gsm, mydial, ee_en, rc);
    }
    return rc;
}

static void g5_hook_global_inhibit_filter(void *mgr, uint32_t *out_evt)
{
    uint32_t orig_type = out_evt ? out_evt[0] : 0u;
    uint32_t orig_ev   = out_evt ? out_evt[2] : 0x143u;
    int32_t old_stp = 0, new_stp = 0;
    if (g4input_fix_dial_step(out_evt, &old_stp, &new_stp)) {
        static volatile uint32_t s_dial_step_fix_cnt = 0u;
        uint32_t fc = __sync_add_and_fetch(&s_dial_step_fix_cnt, 1u);
        if (fc <= 16u) {
            logf_("G5_DIAL_STEP_FIX[#%u]: ev=0x%08x step=%d->%d", fc, orig_ev, (int)old_stp, (int)new_stp);
        }
    }
    if (g_orig_global_inhibit) {
        g_orig_global_inhibit(mgr, out_evt);
    }
    if (out_evt && orig_ev != 0x143u && out_evt[2] != orig_ev &&
        (orig_ev & 0xff000000u) == 0x02000000u) {
        uint32_t suppressed_to = out_evt[2];
        uint32_t cnt = __sync_add_and_fetch(&g_g5_inhibit_bypass_cnt, 1u);
        if (suppressed_to == 0x143u) {
            if (cnt <= 80u || (cnt % 50u) == 0u) {
                logf_("G5_INHIBIT_WARN[0x143 #%u]: type=%u->%u ev=0x%08x (未篡改事件，仅观测仍触发 0x00000143)",
                      cnt, orig_type, out_evt[0], orig_ev);
            }
        } else {
            if (cnt <= 120u || (cnt % 25u) == 0u) {
                logf_("G5_INHIBIT_OBS[NEW #%u]: type=%u->%u ev=0x%08x -> 0x%08x",
                      cnt, orig_type, out_evt[0], orig_ev, suppressed_to);
            }
        }
    }
}

static void g5_set_prop_19ba_ready_once(const char *ctx_tag)
{
    static volatile int s_prop_19ba_done = 0;
    uintptr_t app_base = g_appfw_base;
    if (!app_base) return;
    if (__atomic_exchange_n(&s_prop_19ba_done, 1, __ATOMIC_ACQ_REL)) return;

    static const uint8_t sig_setter[12] = {
        0x06u, 0x4bu, 0x05u, 0x4au, 0x7bu, 0x44u,
        0x80u, 0xb5u, 0x00u, 0xafu, 0x98u, 0x50u
    };
    uintptr_t setter_va = app_base + APPFW_OFF_PROP_19BA_SETTER;
    if (memcmp((const void *)setter_va, sig_setter, sizeof(sig_setter)) != 0) {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 Prop 0x19ba setter (%s)",
              (unsigned)APPFW_OFF_PROP_19BA_SETTER, ctx_tag ? ctx_tag : "");
        return;
    }

    typedef void (*prop_19ba_setter_fn_t)(uint32_t val);
    prop_19ba_setter_fn_t fn = (prop_19ba_setter_fn_t)(setter_va + 1u);
    fn(1u);
    uint32_t v_main = *(const volatile uint32_t *)(app_base + APPFW_OFF_PROP_19BA_VAL);
    uint32_t v_sync = *(const volatile uint32_t *)(app_base + APPFW_OFF_PROP_19BA_SYNC);
    logf_("BOOT_BYPASS: Prop 0x19ba 已通过 setter(%s) 置位 -> val@0x%08x=%u sync@0x%08x=%u",
          ctx_tag ? ctx_tag : "",
          (unsigned)APPFW_OFF_PROP_19BA_VAL, v_main,
          (unsigned)APPFW_OFF_PROP_19BA_SYNC, v_sync);
}

/* 方案 1：带严格只读校验与运行期 getter 验证的无锁 Model BSS 同步（严禁无护栏写或拿 model_lock） */
static void g5_sync_release_wo_lens_boot_once(const char *ctx_tag)
{
    static volatile int s_nolens_sync_done = 0;
    uintptr_t app_base = g_appfw_base;
    if (!app_base) return;
    if (__atomic_exchange_n(&s_nolens_sync_done, 1, __ATOMIC_ACQ_REL)) return;

    const char *tag = ctx_tag ? ctx_tag : "";
    static const uint8_t sig_get_wo[16] = {
        0x04u, 0x48u, 0x80u, 0xb5u, 0x78u, 0x44u, 0x00u, 0xf5u,
        0x94u, 0x30u, 0x00u, 0xafu, 0x00u, 0xf5u, 0x13u, 0x70u
    };
    static const uint8_t sig_get_wo_sync[16] = {
        0x04u, 0x48u, 0x80u, 0xb5u, 0x78u, 0x44u, 0x00u, 0xf5u,
        0x94u, 0x30u, 0x00u, 0xafu, 0x00u, 0xf5u, 0x14u, 0x70u
    };

    const uintptr_t get_wo_va = app_base + APPFW_OFF_GET_RELEASE_WO_LENS_VAL;
    const uintptr_t get_wo_sync_va = app_base + APPFW_OFF_GET_RELEASE_WO_LENS_SYNC;
    if (memcmp((const void *)get_wo_va, sig_get_wo, sizeof(sig_get_wo)) != 0 ||
        memcmp((const void *)get_wo_sync_va, sig_get_wo_sync, sizeof(sig_get_wo_sync)) != 0) {
        logf_("NOLENS_GUARD(%s): getter 前言不匹配，停止写入以保护相机", tag);
        return;
    }

    g5_u32_ptr_getter_fn_t get_wo_fn = (g5_u32_ptr_getter_fn_t)(get_wo_va + 1u);
    g5_u32_ptr_getter_fn_t get_wo_sync_fn = (g5_u32_ptr_getter_fn_t)(get_wo_sync_va + 1u);
    volatile uint32_t *wo_ptr = get_wo_fn();
    volatile uint32_t *wo_sync_ptr = get_wo_sync_fn();

    if (!wo_ptr || !wo_sync_ptr) {
        logf_("NOLENS_GUARD(%s): getter 返回空指针 (wo=%p sync=%p)，停止写入以保护相机",
              tag, (const void *)wo_ptr, (const void *)wo_sync_ptr);
        return;
    }

    uint32_t cur_wo        = *(const volatile uint32_t *)wo_ptr;
    uint32_t cur_wo_sync   = *(const volatile uint32_t *)wo_sync_ptr;
    uint32_t cur_lock      = *(const volatile uint32_t *)(app_base + APPFW_OFF_RELEASE_LOCK_VAL);
    uint32_t cur_lock_sync = *(const volatile uint32_t *)(app_base + APPFW_OFF_RELEASE_LOCK_SYNC);
    uint8_t  cur_nl        = *(const volatile uint8_t *)(app_base + APPFW_OFF_NOLENS_LOCK_VAL);
    uint8_t  cur_nl_sync   = *(const volatile uint8_t *)(app_base + APPFW_OFF_NOLENS_LOCK_SYNC);

    logf_("NOLENS_PROBE(%s): app_base=0x%08x wo_ptr=%p(off=0x%x val=0x%08x sync=0x%08x) lock=0x%08x/0x%08x nl=0x%02x/0x%02x",
          tag, (unsigned)app_base, (const void *)wo_ptr,
          (unsigned)((uintptr_t)wo_ptr - app_base),
          cur_wo, cur_wo_sync, cur_lock, cur_lock_sync,
          (unsigned)cur_nl, (unsigned)cur_nl_sync);

    if ((uintptr_t)wo_ptr != app_base + APPFW_OFF_RELEASE_WO_LENS_VAL ||
        (uintptr_t)wo_sync_ptr != app_base + APPFW_OFF_RELEASE_WO_LENS_SYNC) {
        logf_("NOLENS_GUARD(%s): wo 指针偏移不符 (off=0x%x/0x%x != 0x%x/0x%x)，停止写入以保护相机",
              tag,
              (unsigned)((uintptr_t)wo_ptr - app_base),
              (unsigned)((uintptr_t)wo_sync_ptr - app_base),
              (unsigned)APPFW_OFF_RELEASE_WO_LENS_VAL,
              (unsigned)APPFW_OFF_RELEASE_WO_LENS_SYNC);
        return;
    }

    if (cur_wo > 1u || cur_wo_sync > 1u) {
        logf_("NOLENS_GUARD(%s): wo 异常值 val=0x%08x sync=0x%08x (期望 0/1)，停止写入以保护相机",
              tag, cur_wo, cur_wo_sync);
        return;
    }

    uint8_t want_val = 0u;
    int from_kv = 0;
    (void)g4backup_read_effective_release_wo_lens(&want_val, &from_kv);

    if (want_val == 0u) {
        *wo_ptr = 0u;
        *wo_sync_ptr = 0u;

        int lock_written = 0;
        if (cur_lock <= 3u && cur_lock_sync <= 3u) {
            *(volatile uint32_t *)(app_base + APPFW_OFF_RELEASE_LOCK_VAL)  = 3u;
            *(volatile uint32_t *)(app_base + APPFW_OFF_RELEASE_LOCK_SYNC) = 3u;
            lock_written = 1;
        } else {
            logf_("NOLENS_GUARD(%s): release_lock 异常值 0x%08x/0x%08x (期望 <=3)，跳过写入",
                  tag, cur_lock, cur_lock_sync);
        }

        int nl_written = 0;
        if (cur_nl <= 1u && cur_nl_sync <= 1u) {
            *(volatile uint8_t *)(app_base + APPFW_OFF_NOLENS_LOCK_VAL)  = 0u;
            *(volatile uint8_t *)(app_base + APPFW_OFF_NOLENS_LOCK_SYNC) = 0u;
            nl_written = 1;
        } else {
            logf_("NOLENS_GUARD(%s): is_no_lens_release_lock_on 异常值 0x%02x/0x%02x (期望 0/1)，跳过写入",
                  tag, (unsigned)cur_nl, (unsigned)cur_nl_sync);
        }

        __sync_synchronize();
        logf_("NOLENS_UNLOCK(%s): from_kv=%d want=0 cur=(wo=%u,lock=%u,nl=%u) -> wo=0 lock_w=%d nl_w=%d",
              tag, from_kv, cur_wo, cur_lock, (unsigned)cur_nl, lock_written, nl_written);
    } else {
        logf_("NOLENS_UNLOCK(%s): 尊重 KV 用户值 release_wo_lens=%u (cur wo=%u lock=%u nl=%u)",
              tag, (unsigned)want_val, cur_wo, cur_lock, (unsigned)cur_nl);
    }
}

/* 方案 B：接管 caution 表 PCM 0x2e3 (dlt25, 0x00794a9a)，直接控制弹窗判定而不依赖写 BSS */
static uint32_t g5_hook_caution_nolens_check(void)
{
    uint8_t want_val = 0u;
    int from_kv = 0;
    (void)g4backup_read_effective_release_wo_lens(&want_val, &from_kv);
    uint32_t c = __sync_add_and_fetch(&g_caution_nolens_hook_cnt, 1u);
    if (want_val == 0u) {
        if (c <= 10u || (c % 50u) == 0u) {
            logf_("NOLENS_CAUTION_HOOK #%u: PCM 0x2e3 (dlt25) 放行 -> 返回 false (release_wo_lens=0, from_kv=%d)",
                  c, from_kv);
        }
        return 0u;
    }
    if (c <= 10u) {
        logf_("NOLENS_CAUTION_HOOK #%u: 尊重 KV 用户值 release_wo_lens=%u -> 透传原生 0x00794a9a",
              c, (unsigned)want_val);
    }
    return g_orig_caution_nolens_check ? g_orig_caution_nolens_check() : 0u;
}

/* 硬件关机断电修复：跳过五代 mpr::PowerOff(0x1024) 无限等待，仅刷新 KV（全盘 sync() 留在 [4/4] write_power_state 执行一次） */
static void g5_hook_mpr_power_off(const void *in, uint32_t *out_err)
{
    (void)in;
    uint32_t now_ms = (uint32_t)g5_msec_now();
    __atomic_store_n(&g_poweroff_off_ok_ts_ms, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_poweroff_01000082_injected, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_poweroff_seq_ts_ms, (now_ms == 0u) ? 1u : now_ms, __ATOMIC_RELEASE);
    __atomic_store_n(&g_in_poweroff_seq, 1, __ATOMIC_RELEASE);
    g4wls_set_poweroff_quiesce(1);
    g4pwr_set_poweroff_active(1, g5_msec_now());
    int fl = g4backup_flush_if_dirty();
    if (out_err) {
        *out_err = 0u;
    }
    logf_("G5_DIAG_TOTAL: look_dbg=%u look_seq=%u lens_pos_fail=%u budget=%d",
          __atomic_load_n(&g5_look_lines[0][0], __ATOMIC_RELAXED),
          __atomic_load_n(&g5_look_lines[1][0], __ATOMIC_RELAXED),
          __atomic_load_n(&g5_lens_pos_failures, __ATOMIC_RELAXED),
          __atomic_load_n(&g_appfw_dbglog_budget, __ATOMIC_RELAXED));
    logf_("POWEROFF_STAGE: [1/4] 拦截 mpr::PowerOff (0x02b1bce4): kv_flush=%d 完成，跳过 0x1024 死等与冗余全盘 sync()，放行进入 UPM 断电链",
          fl);
}

static void g5_hook_panel_out_busy(const void *in, uint32_t *out_busy)
{
    if (g_orig_panel_out_busy) {
        g_orig_panel_out_busy(in, out_busy);
    } else if (out_busy) {
        *out_busy = 0u;
    }
    if (__atomic_load_n(&g_in_poweroff_seq, __ATOMIC_ACQUIRE) != 0) {
        uint32_t ts = __atomic_load_n(&g_poweroff_seq_ts_ms, __ATOMIC_ACQUIRE);
        uint32_t now = (uint32_t)g5_msec_now();
        if (ts != 0u && (uint32_t)(now - ts) > G5_POWEROFF_SEQ_TIMEOUT_MS) {
            g5_reset_poweroff_watchdog_state();
            logf_("POWEROFF_STAGE: g_in_poweroff_seq 超过 %u ms 自动失效复位",
                  (unsigned)G5_POWEROFF_SEQ_TIMEOUT_MS);
        } else if (out_busy != NULL && *out_busy != 0u) {
            uint32_t orig = *out_busy;
            *out_busy = 0u;
            logf_("POWEROFF_STAGE: 拦截 panel_out_busy (0x02b14f8a): 关机态 orig=%u -> 置 0，解除菜单页 set_panel_out_comp wait 死等",
                  orig);
        }
    }
}

static void g5_hook_upm_cmp_on_ok(const void *in, uint32_t *out_err)
{
    logf_("WBI_WAKE: upm_cmp_on_ok(0x02b1e8d0) ENTER (发 0x00920146 给 upm.ko)");
    if (g_orig_upm_cmp_on_ok) {
        g_orig_upm_cmp_on_ok(in, out_err);
    } else if (out_err) {
        *out_err = 0u;
    }
    logf_("WBI_WAKE: upm_cmp_on_ok EXIT -> err=0x%x", out_err ? *out_err : 0u);
}

static void g5_hook_mpr_power_on(const void *in, uint32_t *out_err)
{
    g5_reset_poweroff_watchdog_state();
    g4wls_set_poweroff_quiesce(0);
    g4pwr_set_poweroff_active(0, g5_msec_now());
    uint32_t in0 = 0u;
    uint32_t in1 = 0u;
    if (in != NULL) {
        const uint32_t *p = (const uint32_t *)in;
        in0 = p[0];
        in1 = p[1];
    }
    if (out_err) {
        *out_err = 0u;
    }
    logf_("WBI_WAKE: 拦截 mpr::PowerOn(0x02b1bd08) in=(0x%x,0x%x): 跳过 0x1025 死等，放行唤醒 UI 恢复",
          in0, in1);
}

#ifdef ZVE10_REAL_DEVICE
static void g5_real_wake_touch_panel_post_wbi(const char *tag);
#if !defined(ZVE10_USB_SANDBOX)
static void g5_real_try_sync_sd_once(const char *stage);
static void g5_real_request_sd_sync_async(const char *stage);
static void g5_real_reset_sd_wake_flags(void);
#endif
#endif
static void g5_read_upm_bootmode(char *out, size_t out_sz);

static void g5_on_wbi_wake_apply(const char *stage, uint32_t epoch, int first_for_epoch, int resync_runtime_tables)
{
    if (epoch == 0u) {
        return;
    }
    if (first_for_epoch) {
        g4wls_set_poweroff_quiesce(0);
        g4pwr_arm_ee_rebuild();
        pthread_mutex_lock(&g5_cam_tx_hdr_mu);
        g5_cam_tx_hdr_valid = 0;
        pthread_mutex_unlock(&g5_cam_tx_hdr_mu);
        __atomic_store_n(&g_g5_af_beep_prev_state, 0xffu, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g5_af_beep_wake_reinit, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_wbi_shutter_resync_pending, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4astra_sd_synced, 0, __ATOMIC_RELEASE);
#if defined(ZVE10_REAL_DEVICE) && !defined(ZVE10_USB_SANDBOX)
        g5_real_reset_sd_wake_flags();
        __atomic_store_n(&g_g5tp_hb_retried, 0, __ATOMIC_RELEASE);
#endif
        g4isp_reset_adf_wake_state();
        g4media_note_wbi_wake(g5_msec_now());
        g4media_request_slot1_recheck();
        if (!g4astra_is_safe_mode()) {
            g4cal_request_resume();
            g4ui60_reset_ws_frame_step();
            if (g4astra_cfg_get_creative_look_liro()) {
                g4liro_request_resume();
            }
        }
    }
    int did_tables = 0;
    if (resync_runtime_tables && g_appfw_base != 0u && !g4astra_is_safe_mode()) {
        g4optics_sync_iso_and_qfhd_runtime(g_appfw_base, 0);
        g4menu_sync_emount_shutter_visibility(g_appfw_base, g4astra_cfg_get_unlock_emount());
        did_tables = 1;
    }
    if (first_for_epoch || did_tables) {
        logf_("WBI_WAKE_RESYNC: epoch=%u stage=%s first=%d tables=%d liro=%d",
              epoch, stage ? stage : "?", first_for_epoch, did_tables,
              (!g4astra_is_safe_mode() && g4astra_cfg_get_creative_look_liro()) ? 1 : 0);
    }
}

static void g5_finish_seq_power_on_wake(const char *stage)
{
    char bm[32];
    g5_read_upm_bootmode(bm, sizeof(bm));
    uint32_t im_mode = 0u;
#ifdef ZVE10_REAL_DEVICE
    if (g_orig_im_write_power_state != NULL) {
        im_mode = *(const volatile uint32_t *)0x00015430u;
    }
#endif
    int is_bis_intermediate = 0;
    int first_for_epoch = 0;
    uint32_t epoch = 0u;
    int wrc = g4pwr_wbi_wake_decide(
        &g_wbi_suspend_epoch, &g_wbi_wake_handled_epoch,
        bm, im_mode, &is_bis_intermediate, &first_for_epoch, &epoch);
    if (wrc == 1 && is_bis_intermediate) {
        logf_("WBI_WAKE: BIS 固化中间态 (stage=%s epoch=%u im_mode=%u bootmode=%s)，保持静默直通等待原厂 scr0039 自动推进下一阶段",
              stage ? stage : "?", epoch, im_mode, bm);
        logf_flush_sync();
        return;
    }
    if (wrc == 2) {
        g5_on_wbi_wake_apply(stage, epoch, first_for_epoch, 1);
#ifdef ZVE10_REAL_DEVICE
        g5_real_wake_touch_panel_post_wbi("WBI_POWER_ON_EXIT");
#ifndef ZVE10_USB_SANDBOX
        if (!g4astra_is_safe_mode()) {
            g5_real_resync_panel_hall_from_ob5("WBI_WAKE", 1, 0);
        }
        g5_real_request_sd_sync_async("WBI_POWER_ON_EXIT");
#endif
#endif
    }
    logf_flush_sync();
}

static void g5_hook_seq_power_on_run(void *self)
{
    g5_reset_poweroff_watchdog_state();
    g4wls_set_poweroff_quiesce(0);
    g4pwr_set_poweroff_active(0, g5_msec_now());
    uint8_t  f100 = 0u;
    uint32_t f104 = 0u;
    uint32_t f108 = 0u;
    uint32_t f10c = 0u;
    if (self != NULL) {
        const uint8_t *base = (const uint8_t *)self;
        f100 = *(base + 0x100u);
        memcpy(&f104, base + 0x104u, sizeof(f104));
        memcpy(&f108, base + 0x108u, sizeof(f108));
        memcpy(&f10c, base + 0x10cu, sizeof(f10c));
    }
    uint64_t t0 = g5_msec_now();
    logf_("WBI_WAKE: sequence_power_on::run(0x02aab07c) ENTER self=%p f100=%u f104=%u f108=%u f10c=0x%x",
          self, (unsigned)f100, f104, f108, f10c);
    logf_flush_sync();
    if (g_orig_seq_power_on_run) {
        g_orig_seq_power_on_run(self);
    }
    logf_("WBI_WAKE: sequence_power_on::run(0x02aab07c) EXIT (%llu ms)",
          (unsigned long long)(g5_msec_now() - t0));
    g5_finish_seq_power_on_wake("seq_power_on_exit");
}

static void g5_hook_seq_power_on_wbi_run(void *self)
{
    g5_reset_poweroff_watchdog_state();
    g4wls_set_poweroff_quiesce(0);
    g4pwr_set_poweroff_active(0, g5_msec_now());
    uint32_t f11c = 0u;
    if (self != NULL) {
        memcpy(&f11c, (const uint8_t *)self + 0x11cu, sizeof(f11c));
    }
    uint64_t t0 = g5_msec_now();
    logf_("WBI_WAKE: sequence_power_on::run(0x02aab374) ENTER self=%p f11c=0x%x",
          self, f11c);
    logf_flush_sync();
    if (g_orig_seq_power_on_wbi_run) {
        g_orig_seq_power_on_wbi_run(self);
    }
    logf_("WBI_WAKE: sequence_power_on::run(0x02aab374) EXIT (%llu ms)",
          (unsigned long long)(g5_msec_now() - t0));
    g5_finish_seq_power_on_wake("seq_power_on_wbi_exit");
}

static void g5_hook_upm_cmp_i_inv(const void *in, uint32_t *out_err)
{
    uint32_t c = __sync_add_and_fetch(&g_poweroff_i_inv_cnt, 1u);
    logf_("POWEROFF_STAGE: upm_cmp_input_invalid #%u ENTER (发 0x0092014a 给 upm.ko)", c);
    if (g_orig_upm_cmp_i_inv) {
        g_orig_upm_cmp_i_inv(in, out_err);
    } else if (out_err) {
        *out_err = 0u;
    }
    logf_("POWEROFF_STAGE: upm_cmp_input_invalid #%u EXIT -> err=0x%x",
          c, out_err ? *out_err : 0u);
}

static void g5_hook_upm_cmp_off_ok(const void *in, uint32_t *out_err)
{
    logf_("POWEROFF_STAGE: upm_cmp_off_ok ENTER (发 0x00920144 给 upm.ko 并等 0x00920147)");
    if (g_orig_upm_cmp_off_ok) {
        g_orig_upm_cmp_off_ok(in, out_err);
    } else if (out_err) {
        *out_err = 0u;
    }
    if (__atomic_load_n(&g_in_poweroff_seq, __ATOMIC_ACQUIRE) != 0) {
        uint32_t now_ms = (uint32_t)g5_msec_now();
        __atomic_store_n(&g_poweroff_off_ok_ts_ms, (now_ms == 0u) ? 1u : now_ms, __ATOMIC_RELEASE);
    }
    logf_("POWEROFF_STAGE: upm_cmp_off_ok EXIT (收到 0x00920147) -> err=0x%x",
          out_err ? *out_err : 0u);
}

static const char *g5_map_ob5_power_sym(const char *sym_name)
{
    static const struct {
        const char *g4_sym;
        const char *ob5_sym;
    } k_map[] = {
        { "uxengine_sus",    "uxengine_svR" },
        { "uxengine_res",    "uxengine_rfR" },
        { "grm_sus",         "grm_svR" },
        { "grm_res",         "grm_rfR" },
        { "infra_tp_sus",    "infra_tp_svR" },
        { "infra_tp_res",    "infra_tp_rfR" },
        { "infra_input_sus", "infra_input_svR" },
        { "infra_input_res", "infra_input_rfR" },
    };
    if (!sym_name) return NULL;
    for (size_t i = 0; i < sizeof(k_map) / sizeof(k_map[0]); i++) {
        if (strcmp(sym_name, k_map[i].g4_sym) == 0) {
            return k_map[i].ob5_sym;
        }
    }
    return NULL;
}

static int g5_is_im_power_sym(const char *sym_name)
{
    if (!sym_name) return 0;
    return (strstr(sym_name, "sus") != NULL ||
            strstr(sym_name, "Sus") != NULL ||
            strstr(sym_name, "inact") != NULL ||
            strstr(sym_name, "Inact") != NULL ||
            strstr(sym_name, "_res") != NULL ||
            strstr(sym_name, "_Res") != NULL ||
            strstr(sym_name, "resume") != NULL ||
            strstr(sym_name, "Resume") != NULL ||
            strstr(sym_name, "_act") != NULL ||
            strstr(sym_name, "_Act") != NULL) ? 1 : 0;
}

static void *g5_get_wbi_ob5_dl_handle(void)
{
    void *h = __atomic_load_n(&g_wbi_ob5_dl_handle, __ATOMIC_ACQUIRE);
    if (h != NULL) {
        return h;
    }
    h = dlopen(LIBDIR "libOb5.so", RTLD_NOLOAD | RTLD_LAZY);
    if (h == NULL) {
        h = dlopen("libOb5.so", RTLD_NOLOAD | RTLD_LAZY);
    }
    if (h != NULL) {
        __atomic_store_n(&g_wbi_ob5_dl_handle, h, __ATOMIC_RELEASE);
    }
    return h;
}

static int g5_try_hook_remote_regist_board_info(void *dl_handle, const char *stage);

static int g5_hook_im_call_sym(void *dl_handle, const char *sym_name, int no_arg_flag)
{
    if (sym_name != NULL && strncmp(sym_name, "InfraRemote_", 12) == 0) {
        (void)g5_try_hook_remote_regist_board_info(dl_handle, sym_name);
    }
    if (sym_name != NULL &&
        (strncmp(sym_name, "InfraBluetooth", 14) == 0 ||
         strncmp(sym_name, "ResourceBluetooth", 17) == 0)) {
        g4usb_try_install_ble_adv_spoof_hook();
    }
    const char *ob5_sym = g5_map_ob5_power_sym(sym_name);
    if (ob5_sym != NULL) {
        const char *tag = (strstr(sym_name, "_res") != NULL) ? "POWEROFF_IM_RES" : "POWEROFF_IM_SUS";
        void *h_ob5 = g5_get_wbi_ob5_dl_handle();
        void *fn = NULL;
        int valid_ob5_fn = 0;

        if (h_ob5 != NULL) {
            (void)dlerror();
            fn = dlsym(h_ob5, ob5_sym);
            if (fn != NULL) {
                Dl_info di;
                memset(&di, 0, sizeof(di));
                if (dladdr(fn, &di) != 0 && di.dli_fname != NULL &&
                    strstr(di.dli_fname, "libOb5") != NULL) {
                    valid_ob5_fn = 1;
                }
            }
        }

        int rc = 0;
        if (valid_ob5_fn) {
            uint64_t t0 = g5_msec_now();
            logf_("%s: FORWARD '%s' -> libOb5.so:'%s' (%p, flag=%d)", tag, sym_name, ob5_sym, fn, no_arg_flag);
            rc = g_orig_im_call_sym ? g_orig_im_call_sym(h_ob5, ob5_sym, no_arg_flag) : 0;
            logf_("%s: FORWARD EXIT '%s' -> '%s' rc=%d (%llu ms)",
                  tag, sym_name, ob5_sym, rc, (unsigned long long)(g5_msec_now() - t0));
        } else {
            logf_("%s: SKIP 四代 '%s' (libOb5.so 未找到 '%s' h_ob5=%p fn=%p) -> 0",
                  tag, sym_name, ob5_sym, h_ob5, fn);
        }

#ifdef ZVE10_REAL_DEVICE
        if (strcmp(sym_name, "infra_tp_res") == 0) {
            if (__atomic_load_n(&g_wbi_suspend_epoch, __ATOMIC_ACQUIRE) == 0u) {
                (void)__atomic_add_fetch(&g_wbi_suspend_epoch, 1u, __ATOMIC_ACQ_REL);
            }
            void *tp = g_real_g5_tp_obj;
            if (tp != NULL) {
                g5_apply_g4_tp_calib(tp, "WBI_WAKE");
            }
            /* res_all 期间仅做纯内存校准复位；0x01010227 UIPC 唤醒延后至 sequence_power_on_wbi_run EXIT */
            __atomic_store_n(&g_g5tp_wake_epoch_vt4,
                             __atomic_load_n(&g_g5tp_vt4_cnt, __ATOMIC_ACQUIRE),
                             __ATOMIC_RELEASE);
            __atomic_store_n(&g_g5tp_hb_retried, 0, __ATOMIC_RELEASE);
        }
#endif

        return rc;
    }
    if (sym_name && (g5_is_im_power_sym(sym_name) || __atomic_load_n(&g_in_poweroff_seq, __ATOMIC_ACQUIRE) != 0)) {
        const char *tag = (strstr(sym_name, "_res") != NULL || strstr(sym_name, "_Res") != NULL ||
                           strstr(sym_name, "resume") != NULL || strstr(sym_name, "Resume") != NULL ||
                           strstr(sym_name, "_act") != NULL || strstr(sym_name, "_Act") != NULL)
                              ? "POWEROFF_IM_RES"
                              : "POWEROFF_IM_SUS";
        uint64_t t0 = g5_msec_now();
        logf_("%s: ENTER '%s' (flag=%d)", tag, sym_name, no_arg_flag);
        int rc = g_orig_im_call_sym ? g_orig_im_call_sym(dl_handle, sym_name, no_arg_flag) : 0;
        if (strcmp(sym_name, "InfraBluetooth_sus") == 0) {
            (void)g4usb_reap_all_bsa_servers("post_bt_sus", 1);
        }
        logf_("%s: EXIT '%s' -> rc=%d (%llu ms)",
              tag, sym_name, rc, (unsigned long long)(g5_msec_now() - t0));
        if (strcmp(sym_name, "InfraMediaPwrMgr_act") == 0 &&
            __atomic_load_n(&g_wbi_suspend_epoch, __ATOMIC_ACQUIRE) <= 6u) {
            logf_flush_sync();
        }
        return rc;
    }
    return g_orig_im_call_sym ? g_orig_im_call_sym(dl_handle, sym_name, no_arg_flag) : 0;
}

static inline uint16_t g5_rd16le(const void *p)
{
    uint16_t v = 0u;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void g5_hook_gps_lat_fmt(void *a0, void *out_w, void *a2, const void *info)
{
    if (info != NULL) {
        uint8_t valid = *((const uint8_t *)info + 0x55u);
        if (valid != 0u) {
            uint16_t d0 = g5_rd16le((const uint8_t *)info + 0x5eu);
            uint16_t d1 = g5_rd16le((const uint8_t *)info + 0x62u);
            uint16_t d2 = g5_rd16le((const uint8_t *)info + 0x66u);
            if (d0 == 0u || d1 == 0u || d2 == 0u) {
                if (out_w != NULL) {
                    int32_t neg1 = -1;
                    memcpy((uint8_t *)out_w + 0x24u, &neg1, sizeof(neg1));
                }
                uint32_t c = __sync_add_and_fetch(&g_gps_guard_cnt, 1u);
                if (c <= 16u || (c % 50u) == 0u) {
                    logf_("GPS_EXIF_GUARD: 拦截 GPS_LAT (0x01be0968) 分母为 0 (valid=0x%02x den=[%u,%u,%u]) -> 置 -1",
                          (unsigned)valid, (unsigned)d0, (unsigned)d1, (unsigned)d2);
                }
                return;
            }
        }
    }
    if (g_orig_gps_lat_fmt) {
        g_orig_gps_lat_fmt(a0, out_w, a2, info);
    }
}

static void g5_hook_movie_trk_cancel_20b5(void)
{
    if (g_orig_movie_trk_cancel_20b5 != NULL) {
        g_orig_movie_trk_cancel_20b5();
    }
    if (!g4astra_is_safe_mode()) {
        int was_act = __atomic_exchange_n(&g_g5_movie_refocus_trk_active, 0, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_g5_movie_trk_seen_obj, 0, __ATOMIC_RELEASE);
        uint8_t hdr4[4] = { 0u, 0u, 0u, 0u };
        pthread_mutex_lock(&g5_cam_tx_hdr_mu);
        if (g5_cam_tx_hdr_valid != 0) {
            memcpy(hdr4, g5_cam_tx_last_hdr, 4u);
        }
        pthread_mutex_unlock(&g5_cam_tx_hdr_mu);
        uint8_t pkt4122[12];
        g5_build_pid_4122_cancel_msg(pkt4122, hdr4);
        int rc4122 = g5_inject_cam_pid_bytes(pkt4122, 12u, 20u, "G5_CAM_TRK_CANCEL_4122", NULL, NULL);
        int rc4009 = g5_inject_cam_pid_u8(0x4009u, 0u);
        g5_inject_nid_20b5_movie_tracking(0);
        g5_inject_nid_2037_movie_tracking(0);
        logf_("G5_MOVIE_TRK_CANCEL_20B5: was_act=%d rc4122=%d rc4009=%d", was_act, rc4122, rc4009);
    }
}

static void g5_hook_hdmi_get_out_frate(const uint32_t *in_s, uint32_t *out_s)
{
    if (g_orig_hdmi_get_out_frate == NULL) {
        return;
    }
    if (g4astra_is_safe_mode() || in_s == NULL || out_s == NULL) {
        g_orig_hdmi_get_out_frate(in_s, out_s);
        return;
    }
    uint32_t in_adj[13];
    int in_chg = g5_prepare_hdmi_frate_in(in_s, in_adj);
    g_orig_hdmi_get_out_frate(in_adj, out_s);
    uint32_t orig_qfhd = 0u;
    int out_chg = g5_fix_hdmi_4k24_framerate_out(in_adj, out_s, &orig_qfhd);
    if (in_chg || out_chg) {
        static volatile uint32_t s_4k24_fix_cnt = 0u;
        uint32_t fc = __sync_add_and_fetch(&s_4k24_fix_cnt, 1u);
        if (fc <= 32u) {
            logf_("G5_HDMI_4K24_FIX #%u: sys_md=%u mv_fmt=%u mv_frate=%u i_qfhd=0x%x->0x%x o_qfhd=0x%x->0x%x",
                  fc, in_s[0], in_s[5], in_s[6], in_s[11], in_adj[11], orig_qfhd, out_s[2]);
        }
    }
}

static void g5_hook_gps_dir_fmt(void *a0, void *out_w, void *a2, const void *info)
{
    if (info != NULL) {
        uint8_t v68 = *((const uint8_t *)info + 0x68u);
        uint8_t vc8 = *((const uint8_t *)info + 0xc8u);
        if (v68 != 0u && vc8 != 0u) {
            uint16_t d0 = g5_rd16le((const uint8_t *)info + 0xd2u);
            if (d0 == 0u) {
                if (out_w != NULL) {
                    int32_t neg1 = -1;
                    memcpy((uint8_t *)out_w + 0x30u, &neg1, sizeof(neg1));
                }
                uint32_t c = __sync_add_and_fetch(&g_gps_guard_cnt, 1u);
                if (c <= 16u || (c % 50u) == 0u) {
                    logf_("GPS_EXIF_GUARD: 拦截 GPS_DIR (0x01be0a30) 分母为 0 (v68=0x%02x vc8=0x%02x den=%u) -> 置 -1",
                          (unsigned)v68, (unsigned)vc8, (unsigned)d0);
                }
                return;
            }
        }
    }
    if (g_orig_gps_dir_fmt) {
        g_orig_gps_dir_fmt(a0, out_w, a2, info);
    }
}

static void g5_hook_gps_lon_fmt(void *a0, void *out_w, void *a2, const void *info)
{
    if (info != NULL) {
        uint8_t valid = *((const uint8_t *)info + 0x68u);
        if (valid != 0u) {
            uint16_t d0 = g5_rd16le((const uint8_t *)info + 0x72u);
            uint16_t d1 = g5_rd16le((const uint8_t *)info + 0x76u);
            uint16_t d2 = g5_rd16le((const uint8_t *)info + 0x7au);
            if (d0 == 0u || d1 == 0u || d2 == 0u) {
                if (out_w != NULL) {
                    int32_t neg1 = -1;
                    memcpy((uint8_t *)out_w + 0x24u, &neg1, sizeof(neg1));
                }
                uint32_t c = __sync_add_and_fetch(&g_gps_guard_cnt, 1u);
                if (c <= 16u || (c % 50u) == 0u) {
                    logf_("GPS_EXIF_GUARD: 拦截 GPS_LON (0x01be0a80) 分母为 0 (valid=0x%02x den=[%u,%u,%u]) -> 置 -1",
                          (unsigned)valid, (unsigned)d0, (unsigned)d1, (unsigned)d2);
                }
                return;
            }
        }
    }
    if (g_orig_gps_lon_fmt) {
        g_orig_gps_lon_fmt(a0, out_w, a2, info);
    }
}

static void g5_read_upm_bootmode(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    snprintf(buf, cap, "unknown");
    int fd = open("/proc/udm/upm_bootmode", O_RDONLY);
    if (fd < 0) return;
    ssize_t n = read(fd, buf, cap - 1u);
    close(fd);
    if (n <= 0) {
        snprintf(buf, cap, "empty");
        return;
    }
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        n--;
    }
    buf[n] = '\0';
}

static int g5_hook_im_fsck_setting(void)
{
    uint32_t cnt = __sync_add_and_fetch(&g_im_fsck_skip_cnt, 1u);
    uint32_t epoch = __atomic_load_n(&g_wbi_suspend_epoch, __ATOMIC_ACQUIRE);
    uint32_t im_mode = 0u;
#ifdef ZVE10_REAL_DEVICE
    if (g_orig_im_write_power_state != NULL) {
        im_mode = *(const volatile uint32_t *)0x00015430u;
    }
#endif
    char bm[32];
    g5_read_upm_bootmode(bm, sizeof(bm));
    logf_("WBI_WAKE: 拦截 im.elf::fsck_setting(0x9b30) #%u epoch=%u im_mode=%u bootmode=%s: 跳过 /setting umount + fork/dosfsck 防 140MB 五代宿主 OOM/COW 崩溃",
          cnt, epoch, im_mode, bm);
    if (cnt <= 8u || epoch <= 6u) {
        logf_flush_sync();
    }
    return 0;
}

static int g5_hook_im_write_power_state(int is_warm)
{
    int fl = g4backup_flush_if_dirty();
    sync();
    char bm_pre[32];
    g5_read_upm_bootmode(bm_pre, sizeof(bm_pre));
    uint32_t im_off_factor = 0u;
    uint32_t im_mode = 0u;
#ifdef ZVE10_REAL_DEVICE
    if (g_orig_im_write_power_state != NULL) {
        im_off_factor = *(const volatile uint32_t *)0x00015434u;
        im_mode = *(const volatile uint32_t *)0x00015430u;
    }
#endif
    /* 严禁在用户 OFF_BY_KEY (0x07) 上强改 is_warm=1（会导致 nflasha5 停留在单步 prof）；
     * WBI1 多阶段固化统一由五代原生 OFF_BY_BIS ({0x21,0x3,0x1} -> im_factor=0x99 -> is_warm=1) 驱动 */
    int pre_reaped = (is_warm == 0) ? g4usb_reap_all_bsa_servers("pre_write_mem", 1) : 0;
    logf_("POWEROFF_STAGE: [4/4] im.elf::write_power_state(0x9548) ENTER is_warm=%d im_factor=0x%x im_mode=%u bootmode=%s kv_flush=%d bt_reaped=%d -> /sys/power/state='%s'",
          is_warm, im_off_factor, im_mode, bm_pre, fl, pre_reaped, (is_warm == 1) ? "warm" : "mem");
    logf_flush_sync();
    uint64_t t_enter_ms = g5_msec_now();
    int rc = g_orig_im_write_power_state ? g_orig_im_write_power_state(is_warm) : -1;
    uint64_t dt_ms = g5_msec_now() - t_enter_ms;
    g4bulb_disarm_active();
    g4pwr_arm_ee_rebuild();
    g4wls_set_poweroff_quiesce(0);
    g5_reset_poweroff_watchdog_state();
    g4pwr_set_poweroff_active(0, g5_msec_now());
    uint32_t new_epoch = __atomic_add_fetch(&g_wbi_suspend_epoch, 1u, __ATOMIC_ACQ_REL);
    uint32_t im_mode_post = 0u;
#ifdef ZVE10_REAL_DEVICE
    if (g_orig_im_write_power_state != NULL) {
        im_mode_post = *(const volatile uint32_t *)0x00015430u;
    }
#endif
    char bm_post[32];
    g5_read_upm_bootmode(bm_post, sizeof(bm_post));
    logf_("POWEROFF_STAGE: [4/4] im.elf::write_power_state(0x9548) EXIT -> rc=%d dt_ms=%llu epoch=%u im_mode=%u bootmode=%s",
          rc, (unsigned long long)dt_ms, new_epoch, im_mode_post, bm_post);
    logf_flush_sync();
    return rc;
}

/* 幂等修补四代 libInfraRemote:MrpwAppBoardManager::RegistBoardInfo (0x0069fe58):
 * 将 +0x20 / +0x4c 两处 MWF::ObjMsg::GetParam(0x102d/0x102c) 替换为 `movs r0, #0; nop`，
 * 既彻底阻断五代不兼容参数引发的 350MB memcpy 崩溃，又走通原厂 0x0069ff08 默认桩表分支
 * (AppBoardAcsr(ptr, 0, 0) -> RegistStubBoard -> *p_AppBoardAcsr = ptr)，修复 StartRemocon 100102e。 */
static int g5_try_hook_remote_regist_board_info(void *dl_handle, const char *stage)
{
    static const char kSym[] = "_ZN19MrpwAppBoardManager15RegistBoardInfoEPN3MWF6ObjMsgE";
    static const char kPtrSym[] = "_ZN19MrpwAppBoardManager14p_AppBoardAcsrE";
    static const char *const kPaths[] = {
        "/usr/lib/libInfraRemote.so",
        "//usr/lib/libInfraRemote.so",
        "libInfraRemote.so"
    };

    pthread_mutex_lock(&g_remote_regist_mu);

    int rc = 0;
    void *p_reg = NULL;
    void **pp_acsr = NULL;
    void *owned_h = NULL;

    if (dl_handle != NULL) {
        (void)dlerror();
        p_reg = dlsym(dl_handle, kSym);
        pp_acsr = (void **)dlsym(dl_handle, kPtrSym);
    } else {
        (void)dlerror();
        p_reg = dlsym(RTLD_DEFAULT, kSym);
        pp_acsr = (void **)dlsym(RTLD_DEFAULT, kPtrSym);
        if (p_reg == NULL) {
            for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); i++) {
                void *h = dlopen(kPaths[i], RTLD_NOLOAD | RTLD_LAZY);
                if (h == NULL) continue;
                (void)dlerror();
                p_reg = dlsym(h, kSym);
                if (p_reg != NULL) {
                    pp_acsr = (void **)dlsym(h, kPtrSym);
                    owned_h = h;
                    break;
                }
                dlclose(h);
            }
        }
    }

    if (p_reg != NULL) {
        uintptr_t reg_addr = ((uintptr_t)p_reg) & ~(uintptr_t)1u;
        int prc = g4wls_patch_remote_regist_board_stub((uint8_t *)reg_addr, 1);
        if (prc > 0) {
            rc = 1;
            if (prc == 2) {
                uint32_t cnt = __atomic_add_fetch(&g_remote_regist_hooked_cnt, 1u, __ATOMIC_RELAXED);
                logf_("REMOTE_GUARD: [%s] RegistBoardInfo (%p) 默认 StubBoard 补丁就位 (#%u, acsr=%p)",
                      stage ? stage : "?", (void *)reg_addr, cnt,
                      (pp_acsr != NULL) ? *pp_acsr : NULL);
            }
        } else {
            logf_("HOOK_WARN: [%s] RegistBoardInfo (%p) 签名不匹配，跳过 StubBoard 补丁",
                  stage ? stage : "?", (void *)reg_addr);
        }
    }

    if (owned_h != NULL) {
        dlclose(owned_h);
    }
    pthread_mutex_unlock(&g_remote_regist_mu);
    return rc;
}

static int g5_get_active_screen_id(uint32_t *out_scr)
{
    if (out_scr) *out_scr = ASTRA_SCR_INVALID;
    uintptr_t app_base = g_appfw_base;
    void *pcm = __atomic_load_n(&g_pcm_obj, __ATOMIC_ACQUIRE);
    if (!app_base || !pcm) return -1;

    const uint8_t *fn_bytes = (const uint8_t *)(app_base + APPFW_OFF_PCM_GET_TOP_SCR);
    static const uint8_t sig_top[4] = { 0x2du, 0xe9u, 0xf8u, 0x43u };
    if (memcmp(fn_bytes, sig_top, sizeof(sig_top)) != 0) return -2;

    typedef int (*pcm_get_top_fn_t)(void *pcm_obj, int layer);
    pcm_get_top_fn_t fn = (pcm_get_top_fn_t)(app_base + APPFW_OFF_PCM_GET_TOP_SCR + 1u);
    /* pcm 图层仅含 layer 0 与 layer 1，传入 layer=1 扫全部有效槽；传 2 会越界解引用 [pcm+0x168] */
    int top = fn(pcm, 1);
    if (out_scr) *out_scr = (uint32_t)top;
    return 0;
}

static int g5_switch_to_screen_on_app(uint32_t target_scr, const char *reason)
{
    uintptr_t app_base = g_appfw_base;
    void *pcm = __atomic_load_n(&g_pcm_obj, __ATOMIC_ACQUIRE);
    if (!app_base || !pcm || !g_orig_pcm_open_screen) return -1;
    if (__atomic_exchange_n(&g_switch_in_progress, 1, __ATOMIC_ACQ_REL)) return -4;

    uint32_t top = ASTRA_SCR_INVALID;
    int top_rc = g5_get_active_screen_id(&top);
    if (top_rc != 0) {
        __atomic_store_n(&g_switch_in_progress, 0, __ATOMIC_RELEASE);
        return -2;
    }

    uint32_t last_cur = __atomic_load_n(&g_last_cur_scr, __ATOMIC_RELAXED);
    uint32_t last_next = __atomic_load_n(&g_last_next_scr, __ATOMIC_RELAXED);

    if (top > 0u && top < ASTRA_SCR_INVALID) {
        __atomic_store_n(&g_cached_top_scr, top, __ATOMIC_RELEASE);
    } else if (last_cur > 0u && last_cur < ASTRA_SCR_INVALID &&
               (last_next == 0u || last_next >= ASTRA_SCR_INVALID)) {
        top = last_cur;
        __atomic_store_n(&g_cached_top_scr, top, __ATOMIC_RELEASE);
    } else {
        top = (last_next > 0u && last_next < ASTRA_SCR_INVALID) ? last_next : ASTRA_SCR_INVALID;
    }

    if (target_scr == ASTRA_SCR_MENU_CTRL &&
        (top == ASTRA_SCR_MENU_CTRL || top == ASTRA_SCR_MENU_UI || top == 0x280u || top == 0x281u)) {
        logf_("ASTRA_OPEN_MENU_ACK status=already_in_menu top=0x%x reason=%s",
              top, reason ? reason : "?");
        __atomic_store_n(&g_switch_in_progress, 0, __ATOMIC_RELEASE);
        return 1;
    }
    if (target_scr == ASTRA_SCR_SHOOTING &&
        (top == ASTRA_SCR_SHOOTING || top == 0x1b3u ||
         (last_cur == ASTRA_SCR_SHOOTING && (last_next == 0u || last_next == ASTRA_SCR_SHOOTING || last_next == 0x1b3u)))) {
        logf_("ASTRA_SWITCH_SCR_ACK status=already_target top=0x%x cur=0x%x target=0x%x reason=%s",
              top, last_cur, target_scr, reason ? reason : "?");
        __atomic_store_n(&g_switch_in_progress, 0, __ATOMIC_RELEASE);
        return 1;
    }
    if (top == target_scr) {
        logf_("ASTRA_SWITCH_SCR_ACK status=already_target top=0x%x target=0x%x reason=%s",
              top, target_scr, reason ? reason : "?");
        __atomic_store_n(&g_switch_in_progress, 0, __ATOMIC_RELEASE);
        return 1;
    }

    uint32_t cur = top;
    uint32_t next = target_scr;
    uint32_t opt = ASTRA_SCR_INVALID;
    /* 必须在 THREAD_APP 事件循环边界同步调用 pcm::open_screen 才会立即消费切换 */
    int rc = g_orig_pcm_open_screen(pcm, &cur, &next, &opt, 0u, 1u, 0u, 0u, 0u);

    uint32_t after_top = ASTRA_SCR_INVALID;
    if (g5_get_active_screen_id(&after_top) == 0 && after_top > 0u && after_top < ASTRA_SCR_INVALID) {
        __atomic_store_n(&g_cached_top_scr, after_top, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_boost_render_flag, 1, __ATOMIC_RELEASE);
    g5_wake_render_driver();
    if (target_scr == ASTRA_SCR_MENU_CTRL) {
        logf_("ASTRA_OPEN_MENU_ACK status=switched reason=%s from=0x%x to=0x%x after=0x%x rc=%d",
              reason ? reason : "?", cur, next, after_top, rc);
    } else {
        logf_("ASTRA_SWITCH_SCR_ACK status=switched reason=%s from=0x%x to=0x%x after=0x%x rc=%d",
              reason ? reason : "?", cur, next, after_top, rc);
    }
    __atomic_store_n(&g_switch_in_progress, 0, __ATOMIC_RELEASE);
    return 0;
}

static void g5_request_screen_switch(int target_code, const char *reason)
{
    __atomic_store_n(&g_pending_switch_target, target_code, __ATOMIC_RELEASE);
    int ev_rc = g5_send_internal_event(ASTRA_WAKE_EVT_ID);
    __atomic_store_n(&g_boost_render_flag, 1, __ATOMIC_RELEASE);
    g5_wake_render_driver();
    if (target_code == 1) {
        logf_("ASTRA_OPEN_MENU_ACK status=scheduled reason=%s ev_rc=%d pcm=%p",
              reason ? reason : "?", ev_rc, __atomic_load_n(&g_pcm_obj, __ATOMIC_ACQUIRE));
    } else {
        logf_("ASTRA_SWITCH_SCR_ACK status=scheduled target=0x%x reason=%s ev_rc=%d pcm=%p",
              ASTRA_SCR_SHOOTING, reason ? reason : "?", ev_rc, __atomic_load_n(&g_pcm_obj, __ATOMIC_ACQUIRE));
    }
}

static int g5_hook_pcm_open_screen(void *pcm_obj, const uint32_t *cur_scr, const uint32_t *next_scr,
                                   const uint32_t *opt_scr, uint32_t a4, uint32_t b1, uint32_t b2,
                                   uint32_t a7, uint32_t a8)
{
    long tid = (long)syscall(SYS_gettid);
    if (__atomic_load_n(&g_pcm_tid, __ATOMIC_RELAXED) == 0) {
        __atomic_store_n(&g_pcm_tid, tid, __ATOMIC_RELEASE);
    }
    if (pcm_obj) {
        __atomic_store_n(&g_pcm_obj, pcm_obj, __ATOMIC_RELEASE);
    }
    uint32_t c = cur_scr ? *cur_scr : ASTRA_SCR_INVALID;
    uint32_t n = next_scr ? *next_scr : ASTRA_SCR_INVALID;
    uint32_t o = opt_scr ? *opt_scr : ASTRA_SCR_INVALID;
    if (!next_scr || n >= ASTRA_SCR_INVALID) {
        logf_("PCM_OPEN_GUARD_DROP: next_scr=%p n=0x%x cur=0x%x", (const void *)next_scr, n, c);
        return 0;
    }
    if (n == 0x2bcu) {
        g4wls_set_poweroff_quiesce(1);
        g4pwr_set_poweroff_active(1, g5_msec_now());
    } else if (c == 0x2bcu && n == 0x2bfu) {
        logf_("PCM_OPEN_POWEROFF_GUARD: 关机页 cur=0x2bc 期间拦截异常错误页 next=0x2bf 抢占，保障正常 STR 断电休眠");
        return 0;
    }
    uint32_t prev_n = __atomic_load_n(&g_last_next_scr, __ATOMIC_RELAXED);
    __atomic_store_n(&g_last_cur_scr, c, __ATOMIC_RELAXED);
    if (n != ASTRA_SCR_INVALID) {
        __atomic_store_n(&g_last_next_scr, n, __ATOMIC_RELAXED);
        g4ui60_set_cur_scr(n);
    }
    uint32_t seq = __atomic_add_fetch(&g_pcm_open_cnt, 1u, __ATOMIC_RELAXED);
    if (seq <= 40u || n != prev_n) {
        logf_("PCM_OPEN #%u: pcm=%p tid=%ld cur=0x%x next=0x%x opt=0x%x b=(%u,%u)",
              seq, pcm_obj, tid, c, n, o, b1, b2);
    }
    if (n == ASTRA_SCR_SHOOTING || c == ASTRA_SCR_SHOOTING || n == ASTRA_SCR_MENU_CTRL) {
        g5_sync_release_wo_lens_boot_once("rep_shooting");
    }
    g5_boot_mode_t boot_mode = g5_get_boot_mode();
    int allow_oobe = g5_should_allow_fresh_kv_oobe();
    if (g4backup_is_post_oobe_main_screen(n)) {
        __atomic_store_n(&g_oobe_boot_phase_done, 1, __ATOMIC_RELEASE);
    }
    int oobe_phase_done = __atomic_load_n(&g_oobe_boot_phase_done, __ATOMIC_ACQUIRE);
    int menu_done = __atomic_load_n(&g_menu_boot_completed, __ATOMIC_ACQUIRE);
    int ui_ready_now = 0;
    int queue_menu_fb = 0;
    int log_oobe_pcm = 0;
    g4backup_oobe_eval_pcm_open(
        c, n, seq,
        boot_mode == ASTRA_BOOT_NORMAL,
        boot_mode == ASTRA_BOOT_MENU,
        menu_done,
        oobe_phase_done,
        allow_oobe,
        &ui_ready_now,
        &queue_menu_fb,
        &log_oobe_pcm);

    if (n == ASTRA_SCR_MENU_CTRL || n == ASTRA_SCR_MENU_UI) {
        __atomic_store_n(&g_menu_boot_completed, 1, __ATOMIC_RELEASE);
    } else if (log_oobe_pcm) {
        if (!__atomic_exchange_n(&g_oobe_pcm_logged, 1, __ATOMIC_ACQ_REL)) {
            logf_("BOOT_OOBE: pcm_open_screen 放行向导屏 0x%x，不触发 BOOT_MENU_FALLBACK (reason: fresh_kv && oobe_on_fresh_kv=1)", n);
        }
    } else if (queue_menu_fb &&
               !__atomic_exchange_n(&g_menu_fallback_queued, 1, __ATOMIC_ACQ_REL)) {
        logf_("BOOT_MENU_FALLBACK: 检测到向导屏 0x%x，排队自动切入 MENU (0x%x)", n, ASTRA_SCR_MENU_CTRL);
        __atomic_store_n(&g_pending_switch_target, 1, __ATOMIC_RELEASE);
        (void)g5_send_internal_event(ASTRA_WAKE_EVT_ID);
        g5_wake_render_driver();
    }
    if (!g4astra_is_safe_mode()) {
        g4menu_sync_emount_shutter_visibility(g_appfw_base, g4astra_cfg_get_unlock_emount());
        g4optics_sync_iso_and_qfhd_runtime(g_appfw_base, 0);
        g5_trace_iso_options(g_appfw_base);
    }
    int ret = 0;
    if (g_orig_pcm_open_screen) {
        ret = g_orig_pcm_open_screen(pcm_obj, cur_scr, next_scr, opt_scr, a4, b1, b2, a7, a8);
    }
    if (!g4astra_is_safe_mode()) {
        g4menu_sync_emount_shutter_visibility(g_appfw_base, g4astra_cfg_get_unlock_emount());
        g4optics_sync_iso_and_qfhd_runtime(g_appfw_base, 0);
        g5_trace_iso_options(g_appfw_base);
    }
    uint32_t top = ASTRA_SCR_INVALID;
    if (g5_get_active_screen_id(&top) == 0 && top > 0u && top < ASTRA_SCR_INVALID) {
        __atomic_store_n(&g_cached_top_scr, top, __ATOMIC_RELEASE);
    } else if (n > 0u && n < ASTRA_SCR_INVALID) {
        __atomic_store_n(&g_cached_top_scr, n, __ATOMIC_RELEASE);
    } else if (n == 0u && c > 0u && c < ASTRA_SCR_INVALID) {
        __atomic_store_n(&g_cached_top_scr, c, __ATOMIC_RELEASE);
    }
    if (ui_ready_now) {
        __atomic_store_n(&g_ui_ready_pcm_ok, 1u, __ATOMIC_RELEASE);
#ifdef ZVE10_REAL_DEVICE
        if (__atomic_exchange_n(&g_g5tp_ui_ready_woken, 1u, __ATOMIC_ACQ_REL) == 0u) {
            g5_real_ensure_touch_panel_awake("UI_READY", 1);
        }
#endif
    }
    {
        uint32_t scr_hint = __atomic_load_n(&g_cached_top_scr, __ATOMIC_RELAXED);
        if (scr_hint > 0u && scr_hint < ASTRA_SCR_INVALID) {
            __atomic_store_n(&g_ui_ready_scr_hint, scr_hint, __ATOMIC_RELEASE);
        }
    }
    return ret;
}

static void g5_hook_scr0039_open(void *scr_obj, const uint32_t *next_scr, const uint32_t *opt_scr,
                                 const uint32_t *extra_scr)
{
    uint32_t n = next_scr ? *next_scr : ASTRA_SCR_INVALID;
    g5_boot_mode_t mode = g5_get_boot_mode();
    g4oobe_scr0039_action_t act = g4backup_oobe_eval_scr0039(
        n,
        mode == ASTRA_BOOT_NORMAL,
        __atomic_load_n(&g_boot_bypass_done, __ATOMIC_ACQUIRE),
        g5_should_allow_fresh_kv_oobe());
    if (act == G4OOBE_SCR0039_ALLOW_OOBE) {
        if (!__atomic_exchange_n(&g_oobe_scr0039_logged, 1, __ATOMIC_ACQ_REL)) {
            uint32_t dt_st = g_appfw_base ? *(const volatile uint32_t *)(g_appfw_base + APPFW_OFF_DATE_TIME_SET_STATUS_BSS) : 0xffffffffu;
            logf_("BOOT_OOBE: scr0039_open 放行五代开机向导 scr=0x%x，不触发 BOOT_BYPASS (reason: fresh_kv && oobe_on_fresh_kv=1, boot_mode=%d, dt_status=%u)",
                  n, (int)mode, (unsigned)dt_st);
        }
    } else if (act == G4OOBE_SCR0039_BYPASS) {
        uint32_t boot_ctrl = ASTRA_SCR_BOOT_CTRL;
        uint32_t inv = ASTRA_SCR_INVALID;
        __atomic_store_n(&g_boot_bypass_done, 1, __ATOMIC_RELEASE);
        g5_set_prop_19ba_ready_once("scr0039_boot_bypass");
        logf_("BOOT_BYPASS: 跳过开机向导 scr=0x%x -> rep_boot(0x%x)", n, boot_ctrl);
        if (g_orig_scr0039_open) {
            g_orig_scr0039_open(scr_obj, &boot_ctrl, &inv, &inv);
        }
        return;
    }
    if (n == ASTRA_SCR_BOOT_CTRL) {
        if (g5_should_allow_fresh_kv_oobe() && g_appfw_base != 0u) {
            uint32_t dt_st = *(const volatile uint32_t *)(g_appfw_base + APPFW_OFF_DATE_TIME_SET_STATUS_BSS);
            logf_("BOOT_OOBE_DIAG: fresh_kv=1 仍直接进入 rep_boot(0x%x) (dt_status@0x%x=%u)",
                  n, (unsigned)APPFW_OFF_DATE_TIME_SET_STATUS_BSS, (unsigned)dt_st);
        }
        __atomic_store_n(&g_boot_bypass_done, 1, __ATOMIC_RELEASE);
        g5_set_prop_19ba_ready_once("scr0039_boot_ctrl");
    }
    if (g_orig_scr0039_open) {
        g_orig_scr0039_open(scr_obj, next_scr, opt_scr, extra_scr);
    }
}

static int g5_hook_rep_boot_init(void *rep_obj)
{
    if (g_appfw_base != 0) {
        g5_set_prop_19ba_ready_once("rep_boot_init");
        volatile uint32_t *boot_info = (volatile uint32_t *)(g_appfw_base + APPFW_OFF_BOOT_INFO_BSS);
        uint32_t orig_key = boot_info[0];
        g5_boot_mode_t mode = g5_get_boot_mode();
        if (mode == ASTRA_BOOT_MENU &&
            !__atomic_exchange_n(&g_rep_boot_key_patched, 1, __ATOMIC_ACQ_REL)) {
            boot_info[0] = 0x10u;
            logf_("REP_BOOT_PATCH: boot_key 0x%08x -> 0x10 (默认直达 rep_menu 0x%x)",
                  orig_key, ASTRA_SCR_MENU_CTRL);
        } else if (mode == ASTRA_BOOT_SHOOTING &&
                   !__atomic_exchange_n(&g_rep_boot_key_patched, 1, __ATOMIC_ACQ_REL)) {
            boot_info[0] = 0x00u;
            logf_("REP_BOOT_PATCH: boot_key 0x%08x -> 0x00 (默认进 rep_shooting 0x%x)",
                  orig_key, ASTRA_SCR_SHOOTING);
        } else if (orig_key > 0x1au) {
            /* 修复 QEMU 默认 boot_key=0x1b 导致 rep_boot::init 报 Not support boot key 后无界面卡死 */
            boot_info[0] = 0x00u;
            logf_("REP_BOOT_PATCH: 修正不支持的 boot_key=0x%08x -> 0x00 (rep_shooting 0x%x)",
                  orig_key, ASTRA_SCR_SHOOTING);
        }
    }
    if (g_orig_rep_boot_init) {
        return g_orig_rep_boot_init(rep_obj);
    }
    return 0;
}

static int g5_hook_rep_boot_can_open(void *rep_obj)
{
    int rc = g_orig_rep_boot_can_open ? g_orig_rep_boot_can_open(rep_obj) : 1;
    if (rc == 0) {
        static volatile int s_logged = 0;
        if (!__atomic_exchange_n(&s_logged, 1, __ATOMIC_ACQ_REL)) {
            logf_("REP_BOOT_CAN_OPEN: 原硬件状态检查返回 0，QEMU 环境放行 -> 1");
        }
        return 1;
    }
    return rc;
}

static void g5_check_poweroff_01000082_watchdog(uintptr_t app_base, uint32_t now_ms)
{
    if (!app_base || __atomic_load_n(&g_in_poweroff_seq, __ATOMIC_ACQUIRE) == 0) {
        return;
    }
    uint32_t off_ok_ts = __atomic_load_n(&g_poweroff_off_ok_ts_ms, __ATOMIC_ACQUIRE);
    if (off_ok_ts == 0u || (uint32_t)(now_ms - off_ok_ts) < G5_POWEROFF_01000082_FALLBACK_MS) {
        return;
    }
    if (__atomic_exchange_n(&g_poweroff_01000082_injected, 1, __ATOMIC_ACQ_REL) != 0) {
        return;
    }
    static const uint8_t sig_post_notify[8] = {
        0x80u, 0xb5u, 0x14u, 0x21u, 0x00u, 0xafu, 0xbdu, 0xe8u
    };
    uintptr_t fn_va = app_base + APPFW_OFF_POST_NOTIFY_EVT;
    if (memcmp((const void *)fn_va, sig_post_notify, sizeof(sig_post_notify)) != 0) {
        logf_("POWEROFF_WATCHDOG_WARN: post_notify_evt(0x%x) 签名不匹配，跳过 0x01000082 兜底注入",
              (unsigned)APPFW_OFF_POST_NOTIFY_EVT);
        return;
    }
    uint32_t evt20[5] = { 0x01000082u, 0u, 0u, 0u, 0u };
    logf_("POWEROFF_WATCHDOG: upm_cmp_off_ok 后 %u ms 仍未进入 write_power_state，补发 0x01000082 推进 scr0039->model_suspend",
          (unsigned)(now_ms - off_ok_ts));
    ((g5_post_notify_evt_fn_t)(fn_va | 1u))(evt20);
}

static int g5_hook_app_get_next_evt(void *ctx, uint32_t *out_evt, int wait_flag, uint64_t timeout)
{
    long tid = (long)syscall(SYS_gettid);
    if (__atomic_exchange_n(&g_evt_loop_tid, tid, __ATOMIC_ACQ_REL) == 0) {
        logf_("EVT_LOOP_INIT: tid=%ld pcm_tid=%ld", tid, __atomic_load_n(&g_pcm_tid, __ATOMIC_ACQUIRE));
    }

    uint64_t cur_tmo = timeout;
    for (int hop = 0; hop < 4; hop++) {
        long pcm_tid = __atomic_load_n(&g_pcm_tid, __ATOMIC_ACQUIRE);
        if ((pcm_tid == 0 || pcm_tid == tid) &&
            __atomic_load_n(&g_pending_bis_solidify, __ATOMIC_ACQUIRE) != 0) {
            if (__atomic_exchange_n(&g_pending_bis_solidify, 0, __ATOMIC_ACQ_REL) != 0) {
                logf_("POWEROFF_WBI_BIS: AppFw 主循环触发五代原生 OFF_BY_BIS ({0x21,0x3,0x1} -> factor=0x99) 自动多阶段 WBI1 固化...");
                logf_flush_sync();
                int brc = g4pwr_invoke_appfw_bis_shutdown(g_appfw_base);
                logf_("POWEROFF_WBI_BIS: request_shutdown({0x21,0x3,0x1}) 返回 rc=%d", brc);
                logf_flush_sync();
            }
        }
        if ((pcm_tid == 0 || pcm_tid == tid) &&
            __atomic_load_n(&g_pending_switch_target, __ATOMIC_ACQUIRE) != 0 &&
            __atomic_load_n(&g_pcm_obj, __ATOMIC_ACQUIRE) != NULL) {
            int pending = __atomic_exchange_n(&g_pending_switch_target, 0, __ATOMIC_ACQ_REL);
            if (pending != 0) {
                uint32_t dst = (pending == 2) ? ASTRA_SCR_SHOOTING : ASTRA_SCR_MENU_CTRL;
                (void)g5_switch_to_screen_on_app(dst, "app_loop_pre");
            }
        }

        int ret = g_orig_app_get_next_evt
                      ? g_orig_app_get_next_evt(ctx, out_evt, wait_flag, cur_tmo)
                      : 0;

        if ((pcm_tid == 0 || pcm_tid == tid) &&
            __atomic_load_n(&g_pending_switch_target, __ATOMIC_ACQUIRE) != 0 &&
            __atomic_load_n(&g_pcm_obj, __ATOMIC_ACQUIRE) != NULL) {
            int pending = __atomic_exchange_n(&g_pending_switch_target, 0, __ATOMIC_ACQ_REL);
            if (pending != 0) {
                uint32_t dst = (pending == 2) ? ASTRA_SCR_SHOOTING : ASTRA_SCR_MENU_CTRL;
                (void)g5_switch_to_screen_on_app(dst, "app_loop_post");
            }
        }

        if (ret != 0 && out_evt && out_evt[0] == 1u && out_evt[2] == ASTRA_WAKE_EVT_ID) {
            /* 吞掉内部切屏唤醒哨兵，不让主事件分发器将其误当设备事件 */
            memset(out_evt, 0, 24u);
            if (wait_flag != 0 || hop == 0) {
                if (wait_flag == 0) cur_tmo = 0ULL;
                continue;
            }
            return 0;
        }

        if (pcm_tid == 0 || pcm_tid == tid) {
            g5_check_poweroff_01000082_watchdog(g_appfw_base, (uint32_t)g5_msec_now());
            static volatile uint32_t s_top_poll_div = 0;
            if (ret != 0 || (__atomic_add_fetch(&s_top_poll_div, 1u, __ATOMIC_RELAXED) & 63u) == 0u) {
                uint32_t top = ASTRA_SCR_INVALID;
                if (g5_get_active_screen_id(&top) == 0 && top > 0u && top < ASTRA_SCR_INVALID) {
                    __atomic_store_n(&g_cached_top_scr, top, __ATOMIC_RELEASE);
                }
            }
        }
        return ret;
    }
    return 0;
}

static void g5_install_menu_boot_hooks(uintptr_t app_base)
{
    if (!app_base) return;
    static const uint8_t sig_pcm_open[8]         = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0xafu, 0xb0u, 0x8au, 0x46u };
    static const uint8_t sig_scr0039_open[8]     = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0x83u, 0xb0u, 0x92u, 0x46u };
    static const uint8_t sig_rep_boot[8]         = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0xadu, 0xf5u, 0x5fu, 0x7du };
    static const uint8_t sig_rep_boot_can[8]     = { 0x2du, 0xe9u, 0xb0u, 0x43u, 0x9cu, 0xb0u, 0x00u, 0xafu };
    static const uint8_t sig_app_get_next[8]     = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0x83u, 0xb0u, 0x02u, 0xafu };

    if (memcmp((const void *)(app_base + APPFW_OFF_PCM_OPEN_SCREEN), sig_pcm_open, 8) == 0) {
        g_orig_pcm_open_screen = (pcm_open_screen_fn_t)make_thumb_trampoline_8(
            app_base + APPFW_OFF_PCM_OPEN_SCREEN, (void *)g5_hook_pcm_open_screen, "appFw.so pcm::open_screen");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 pcm::open_screen hook", (unsigned)APPFW_OFF_PCM_OPEN_SCREEN);
    }

    if (memcmp((const void *)(app_base + APPFW_OFF_SCR0039_OPEN), sig_scr0039_open, 8) == 0) {
        g_orig_scr0039_open = (scr0039_open_fn_t)make_thumb_trampoline_8(
            app_base + APPFW_OFF_SCR0039_OPEN, (void *)g5_hook_scr0039_open, "appFw.so scr0039_boot_open");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 scr0039_boot_open hook", (unsigned)APPFW_OFF_SCR0039_OPEN);
    }

    if (memcmp((const void *)(app_base + APPFW_OFF_REP_BOOT_INIT), sig_rep_boot, 8) == 0) {
        g_orig_rep_boot_init = (rep_boot_init_fn_t)make_thumb_trampoline_8(
            app_base + APPFW_OFF_REP_BOOT_INIT, (void *)g5_hook_rep_boot_init, "appFw.so rep_boot::init");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 rep_boot::init hook", (unsigned)APPFW_OFF_REP_BOOT_INIT);
    }

    if (memcmp((const void *)(app_base + APPFW_OFF_REP_BOOT_CAN_OPEN), sig_rep_boot_can, 8) == 0) {
        g_orig_rep_boot_can_open = (rep_boot_can_open_fn_t)make_thumb_trampoline_8(
            app_base + APPFW_OFF_REP_BOOT_CAN_OPEN, (void *)g5_hook_rep_boot_can_open, "appFw.so rep_boot_can_open");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 rep_boot_can_open hook", (unsigned)APPFW_OFF_REP_BOOT_CAN_OPEN);
    }

    if (memcmp((const void *)(app_base + APPFW_OFF_APP_GET_NEXT_EVT), sig_app_get_next, 8) == 0) {
        g_orig_app_get_next_evt = (app_get_next_evt_fn_t)make_thumb_trampoline_8(
            app_base + APPFW_OFF_APP_GET_NEXT_EVT, (void *)g5_hook_app_get_next_evt, "appFw.so app_get_next_evt");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 app_get_next_evt hook", (unsigned)APPFW_OFF_APP_GET_NEXT_EVT);
    }

    static const uint8_t ven_tr3[16] = {
        0x04u, 0xc0u, 0x9fu, 0xe5u, 0x0cu, 0xc0u, 0x8fu, 0xe0u,
        0x1cu, 0xffu, 0x2fu, 0xe1u, 0x5du, 0xb7u, 0xc3u, 0xfeu
    };
    static const uint8_t tgt_tr3[8]  = { 0x2du, 0xe9u, 0xf8u, 0x4fu, 0x00u, 0xafu, 0xdfu, 0xf8u };
    g_orig_translate_3_evs = (g5_translate_3_evs_fn_t)patch_arm_veneer_jump(
        app_base + APPFW_OFF_VENEER_TRANSLATE_3_EVS, ven_tr3,
        app_base + APPFW_OFF_TRANSLATE_3_EVS_TGT, tgt_tr3,
        (void *)g5_hook_translate_3_evs, "appFw.so translate_3_evs");

    static const uint8_t ven_remap[16] = {
        0x04u, 0xc0u, 0x9fu, 0xe5u, 0x0cu, 0xc0u, 0x8fu, 0xe0u,
        0x1cu, 0xffu, 0x2fu, 0xe1u, 0x2du, 0xc2u, 0xc3u, 0xfeu
    };
    static const uint8_t tgt_remap[8]  = { 0x2du, 0xe9u, 0xf0u, 0x43u, 0x89u, 0xb0u, 0x05u, 0x46u };
    g_orig_custom_key_remap = (g5_custom_key_remap_fn_t)patch_arm_veneer_jump(
        app_base + APPFW_OFF_VENEER_CUSTOM_KEY_REMAP, ven_remap,
        app_base + APPFW_OFF_CUSTOM_KEY_REMAP_TGT, tgt_remap,
        (void *)g5_hook_custom_key_remap, "appFw.so custom_key_remap");

    static const uint8_t sig_inhibit_entry[12] = {
        0xb0u, 0xb5u, 0x8eu, 0xb0u, 0x00u, 0xafu,
        0x07u, 0xf1u, 0x34u, 0x00u, 0x0cu, 0x46u
    };
    uintptr_t inhibit_entry = app_base + APPFW_OFF_INHIBIT_FILTER_TGT;
    if (memcmp((const void *)inhibit_entry, sig_inhibit_entry, sizeof(sig_inhibit_entry)) == 0) {
        g_orig_global_inhibit = (g5_global_inhibit_fn_t)make_thumb_trampoline_12(
            inhibit_entry, (void *)g5_hook_global_inhibit_filter, "appFw.so global_inhibit_filter(real_entry)");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 global_inhibit_filter 12B 跳板",
              (unsigned)APPFW_OFF_INHIBIT_FILTER_TGT);
    }

    /* Verify the getter, relocated selector and shooting jump-table entry. */
    static const uint8_t area_sig[] = {0x2d,0xe9,0xf8,0x43,0x00,0x21,0x00,0xaf};
    uintptr_t area_entry = app_base + 0x0054d87cu;
    if (!g4astra_is_safe_mode() &&
        !memcmp((const void *)area_entry, area_sig, sizeof(area_sig)) &&
        *(const uintptr_t *)(app_base + 0x0379a18cu) == app_base + 0x03d53c28u &&
        *(const uint8_t *)(app_base + 0x0054d89eu) == 12u) {
        g5_orig_touch_area = (g5_touch_area_fn_t)make_thumb_trampoline_8(
            area_entry, (void *)g5_get_touch_area, "touch_input_service::get_enable_area");
    } else {
        logf_("G5_TOUCH_AREA: native only (safe mode or layout mismatch)");
    }

    static const uint8_t af_area_sig[8] = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0x8bu, 0xb0u, 0x00u, 0xafu};
    uintptr_t af_area_entry = app_base + 0x01c7c6e8u;
    if (!g4astra_is_safe_mode() &&
        memcmp((const void *)af_area_entry, af_area_sig, sizeof(af_area_sig)) == 0) {
        g5_orig_af_enable_area = (g5_af_enable_area_fn_t)make_thumb_trampoline_8(
            af_area_entry, (void *)g5_hook_af_enable_area, "appFw:af_enable_area(touch_fs)");
    }

    static const uint8_t osd2yuv_sig[8] = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0x95u, 0xb0u, 0x0au, 0xafu};
    uintptr_t osd2yuv_entry = app_base + 0x01c7c128u;
    if (!g4astra_is_safe_mode() &&
        memcmp((const void *)osd2yuv_entry, osd2yuv_sig, sizeof(osd2yuv_sig)) == 0) {
        g5_orig_touch_osd2yuv = (g5_touch_osd2yuv_fn_t)make_thumb_trampoline_8(
            osd2yuv_entry, (void *)g5_hook_touch_osd2yuv, "appFw:touch_osd2yuv_diag");
    }

    static const uint8_t sig_shoot_dial_fn[8] = {
        0x2du, 0xe9u, 0xf0u, 0x43u, 0xa1u, 0xb0u, 0x00u, 0xafu
    };
    uintptr_t shoot_dial_entry = app_base + 0x0112a438u;
    if (memcmp((const void *)shoot_dial_entry, sig_shoot_dial_fn, sizeof(sig_shoot_dial_fn)) == 0) {
        g_orig_shoot_dial_fn = (g5_shoot_dial_fn_t)make_thumb_trampoline_8(
            shoot_dial_entry, (void *)g5_hook_shoot_dial_fn, "appFw.so execute_dial_function");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 execute_dial_function 只读探针", 0x0112a438u);
    }

    /* 方案 B：接管 .data caution 表 PCM 0x2e3 (dlt25) 函数指针槽位 0x0388c8bc */
    uintptr_t caution_slot = app_base + APPFW_OFF_CAUTION_NOLENS_SLOT;
    uintptr_t caution_scr  = app_base + APPFW_OFF_CAUTION_NOLENS_SCR_ID;
    uint32_t slot_val = *(const uint32_t *)caution_slot;
    uint32_t scr_val  = *(const uint32_t *)caution_scr;
    uint32_t exp_fn   = (uint32_t)(app_base + APPFW_OFF_CAUTION_NOLENS_FN + 1u);
    if (slot_val == exp_fn && scr_val == 0x000002e3u) {
        g_orig_caution_nolens_check = (g5_caution_nolens_check_fn_t)(uintptr_t)slot_val;
        *(volatile uintptr_t *)caution_slot = (uintptr_t)&g5_hook_caution_nolens_check;
        __sync_synchronize();
        logf_("HOOK: appFw.so caution dlt25 (PCM 0x2e3) 槽位 0x0388c8bc 已接管 -> 方案 B 生效");
    } else {
        logf_("HOOK_WARN: caution dlt25 校验失败 slot=0x%08x (期望 0x%08x) scr=0x%x (期望 0x2e3)，跳过",
              slot_val, exp_fn, scr_val);
    }

    /* 硬件关机断电修复：跳过 0x02b1bce4 mpr::PowerOff(0x1024) 阻塞并追踪 UPM 0x0092014a/0x00920144/0x00920147 */
    static const uint8_t sig_mpr_poweroff[12] = {
        0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x10u, 0x20u, 0x36u, 0x21u
    };
    static const uint8_t sig_upm_cmp_i_inv[12] = {
        0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x1au, 0x20u, 0x24u, 0x21u
    };
    static const uint8_t sig_upm_cmp_off_ok[12] = {
        0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x1au, 0x20u, 0x25u, 0x21u
    };

    uintptr_t p_mpr_poff = app_base + APPFW_OFF_MPR_POWER_OFF_WRAP;
    if (memcmp((const void *)p_mpr_poff, sig_mpr_poweroff, sizeof(sig_mpr_poweroff)) == 0) {
        g_orig_mpr_power_off = (g5_infra_io_fn_t)make_thumb_trampoline_8(
            p_mpr_poff, (void *)g5_hook_mpr_power_off, "appFw.so mpr_power_off_wrap");
        (void)g_orig_mpr_power_off;
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 mpr_power_off_wrap hook",
              (unsigned)APPFW_OFF_MPR_POWER_OFF_WRAP);
    }

    uintptr_t p_upm_i_inv = app_base + APPFW_OFF_UPM_CMP_I_INV_WRAP;
    if (memcmp((const void *)p_upm_i_inv, sig_upm_cmp_i_inv, sizeof(sig_upm_cmp_i_inv)) == 0) {
        g_orig_upm_cmp_i_inv = (g5_infra_io_fn_t)make_thumb_trampoline_8(
            p_upm_i_inv, (void *)g5_hook_upm_cmp_i_inv, "appFw.so upm_cmp_input_invalid");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 upm_cmp_input_invalid hook",
              (unsigned)APPFW_OFF_UPM_CMP_I_INV_WRAP);
    }

    uintptr_t p_upm_off_ok = app_base + APPFW_OFF_UPM_CMP_OFF_OK_WRAP;
    if (memcmp((const void *)p_upm_off_ok, sig_upm_cmp_off_ok, sizeof(sig_upm_cmp_off_ok)) == 0) {
        g_orig_upm_cmp_off_ok = (g5_infra_io_fn_t)make_thumb_trampoline_8(
            p_upm_off_ok, (void *)g5_hook_upm_cmp_off_ok, "appFw.so upm_cmp_off_ok");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 upm_cmp_off_ok hook",
              (unsigned)APPFW_OFF_UPM_CMP_OFF_OK_WRAP);
    }

    /* WBI 热启动唤醒链与菜单页关机防死等修复 */
    static const uint8_t sig_mpr_poweron[12] = {
        0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x10u, 0x20u, 0x37u, 0x21u
    };
    static const uint8_t sig_upm_cmp_on_ok[12] = {
        0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x1au, 0x20u, 0x26u, 0x21u
    };
    static const uint8_t sig_seq_power_on_run[12] = {
        0x2du, 0xe9u, 0xf0u, 0x41u, 0x94u, 0xb0u, 0x04u, 0x46u, 0x04u, 0xafu, 0x90u, 0xf8u
    };
    static const uint8_t sig_seq_power_on_wbi_run[12] = {
        0x2du, 0xe9u, 0xf0u, 0x41u, 0x90u, 0xb0u, 0x04u, 0xafu, 0x00u, 0xf1u, 0xfcu, 0x03u
    };
    static const uint8_t sig_panel_out_busy[12] = {
        0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x00u, 0x20u, 0x21u, 0x21u
    };

    uintptr_t p_mpr_pon = app_base + APPFW_OFF_MPR_POWER_ON_WRAP;
    if (memcmp((const void *)p_mpr_pon, sig_mpr_poweron, sizeof(sig_mpr_poweron)) == 0) {
        g_orig_mpr_power_on = (g5_infra_io_fn_t)make_thumb_trampoline_8(
            p_mpr_pon, (void *)g5_hook_mpr_power_on, "appFw.so mpr_power_on_wrap");
        (void)g_orig_mpr_power_on;
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 mpr_power_on_wrap hook",
              (unsigned)APPFW_OFF_MPR_POWER_ON_WRAP);
    }

    uintptr_t p_upm_on_ok = app_base + APPFW_OFF_UPM_CMP_ON_OK_WRAP;
    if (memcmp((const void *)p_upm_on_ok, sig_upm_cmp_on_ok, sizeof(sig_upm_cmp_on_ok)) == 0) {
        g_orig_upm_cmp_on_ok = (g5_infra_io_fn_t)make_thumb_trampoline_8(
            p_upm_on_ok, (void *)g5_hook_upm_cmp_on_ok, "appFw.so upm_cmp_on_ok");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 upm_cmp_on_ok hook",
              (unsigned)APPFW_OFF_UPM_CMP_ON_OK_WRAP);
    }

    uintptr_t p_seq_pon = app_base + APPFW_OFF_SEQ_POWER_ON_RUN;
    if (memcmp((const void *)p_seq_pon, sig_seq_power_on_run, sizeof(sig_seq_power_on_run)) == 0) {
        g_orig_seq_power_on_run = (g5_seq_power_on_fn_t)make_thumb_trampoline_8(
            p_seq_pon, (void *)g5_hook_seq_power_on_run, "appFw.so sequence_power_on_run");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 sequence_power_on_run hook",
              (unsigned)APPFW_OFF_SEQ_POWER_ON_RUN);
    }

    uintptr_t p_seq_pon_wbi = app_base + APPFW_OFF_SEQ_POWER_ON_WBI_RUN;
    if (memcmp((const void *)p_seq_pon_wbi, sig_seq_power_on_wbi_run, sizeof(sig_seq_power_on_wbi_run)) == 0) {
        g_orig_seq_power_on_wbi_run = (g5_seq_power_on_fn_t)make_thumb_trampoline_8(
            p_seq_pon_wbi, (void *)g5_hook_seq_power_on_wbi_run, "appFw.so sequence_power_on_wbi_run");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 sequence_power_on_wbi_run hook",
              (unsigned)APPFW_OFF_SEQ_POWER_ON_WBI_RUN);
    }

    uintptr_t p_panel_busy = app_base + APPFW_OFF_PANEL_OUT_BUSY_WRAP;
    if (memcmp((const void *)p_panel_busy, sig_panel_out_busy, sizeof(sig_panel_out_busy)) == 0) {
        g_orig_panel_out_busy = (g5_infra_io_fn_t)make_thumb_trampoline_unaligned12(
            p_panel_busy, (void *)g5_hook_panel_out_busy, "appFw.so panel_out_busy_wrap");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 panel_out_busy_wrap hook",
              (unsigned)APPFW_OFF_PANEL_OUT_BUSY_WRAP);
    }

    /* GPS EXIF 除零崩溃防线 (0x01be0968 / 0x01be0a30 / 0x01be0a80)：防止 0x100f 跨代布局差异触发 SIGFPE */
    static const uint8_t sig_gps_lat[16] = {
        0x2du, 0xe9u, 0xf0u, 0x47u, 0x1du, 0x46u, 0x93u, 0xf8u,
        0x55u, 0x30u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x00u, 0x2bu
    };
    static const uint8_t sig_gps_dir[16] = {
        0x93u, 0xf8u, 0x68u, 0x20u, 0x98u, 0xb5u, 0x0cu, 0x46u,
        0x00u, 0xafu, 0xd2u, 0xb1u, 0x93u, 0xf8u, 0xc8u, 0x20u
    };
    static const uint8_t sig_gps_lon[16] = {
        0x2du, 0xe9u, 0xf0u, 0x47u, 0x1du, 0x46u, 0x93u, 0xf8u,
        0x68u, 0x30u, 0x00u, 0xafu, 0x0cu, 0x46u, 0x00u, 0x2bu
    };

    uintptr_t p_gps_lat = app_base + APPFW_OFF_GPS_LAT_FMT;
    if (memcmp((const void *)p_gps_lat, sig_gps_lat, sizeof(sig_gps_lat)) == 0) {
        g_orig_gps_lat_fmt = (g5_gps_exif_fmt_fn_t)make_thumb_trampoline_12(
            p_gps_lat, (void *)g5_hook_gps_lat_fmt, "appFw.so gps_lat_fmt");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 gps_lat_fmt hook", (unsigned)APPFW_OFF_GPS_LAT_FMT);
    }

    uintptr_t p_gps_dir = app_base + APPFW_OFF_GPS_DIR_FMT;
    if (memcmp((const void *)p_gps_dir, sig_gps_dir, sizeof(sig_gps_dir)) == 0) {
        g_orig_gps_dir_fmt = (g5_gps_exif_fmt_fn_t)make_thumb_trampoline_8(
            p_gps_dir, (void *)g5_hook_gps_dir_fmt, "appFw.so gps_dir_fmt");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 gps_dir_fmt hook", (unsigned)APPFW_OFF_GPS_DIR_FMT);
    }

    uintptr_t p_gps_lon = app_base + APPFW_OFF_GPS_LON_FMT;
    if (memcmp((const void *)p_gps_lon, sig_gps_lon, sizeof(sig_gps_lon)) == 0) {
        g_orig_gps_lon_fmt = (g5_gps_exif_fmt_fn_t)make_thumb_trampoline_12(
            p_gps_lon, (void *)g5_hook_gps_lon_fmt, "appFw.so gps_lon_fmt");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 gps_lon_fmt hook", (unsigned)APPFW_OFF_GPS_LON_FMT);
    }

    static const uint8_t sig_movie_trk_cancel[8] = {
        0x80u, 0xb5u, 0x42u, 0xf2u, 0xb5u, 0x00u, 0x00u, 0xafu
    };
    uintptr_t p_trk_cancel = app_base + APPFW_OFF_MOVIE_TRK_CANCEL_20B5;
    if (memcmp((const void *)p_trk_cancel, sig_movie_trk_cancel, sizeof(sig_movie_trk_cancel)) == 0) {
        g_orig_movie_trk_cancel_20b5 = (g5_void_fn_t)make_thumb_trampoline_8(
            p_trk_cancel, (void *)g5_hook_movie_trk_cancel_20b5, "appFw.so movie_trk_cancel_20b5");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 movie_trk_cancel_20b5 hook",
              (unsigned)APPFW_OFF_MOVIE_TRK_CANCEL_20B5);
    }

    static const uint8_t sig_hdmi_frate[8] = {
        0x2du, 0xe9u, 0xf0u, 0x4fu, 0x8du, 0xb0u, 0x0cu, 0x46u
    };
    uintptr_t p_hdmi_frate = app_base + APPFW_OFF_HDMI_GET_OUT_FRATE;
    if (memcmp((const void *)p_hdmi_frate, sig_hdmi_frate, sizeof(sig_hdmi_frate)) == 0) {
        g_orig_hdmi_get_out_frate = (g5_hdmi_get_frate_fn_t)make_thumb_trampoline_8(
            p_hdmi_frate, (void *)g5_hook_hdmi_get_out_frate, "appFw.so hdmi_get_out_frate");
    } else {
        logf_("HOOK_WARN: appFw+0x%x 签名不匹配，跳过 hdmi_get_out_frate hook", (unsigned)APPFW_OFF_HDMI_GET_OUT_FRATE);
    }

    /* 安装 VDF/CondVar/SDF 绿边自愈 + 休眠唤醒/重力 + 无线 5GHz/ODL/BLE + UI60 帧率优化 */
    g4pwr_set_wake_orient_enabled(g4astra_cfg_get_wake_orient_fix());
    g4pwr_set_usb_connected_cb(g4usb_is_host_connected);
    g4pwr_install_hooks(app_base, get_module_base_maps("libOb5.so"));
    g4ui60_set_touch_fullscreen(g4astra_cfg_get_touch_fullscreen());
    g4ui60_install(app_base, g4astra_cfg_get_ui60_touch_opt());
    g4wls_set_ble_spoof_u0(g4astra_cfg_get_ble_spoof_u0()); g4wls_install_hooks(app_base, g4astra_cfg_get_wifi_5ghz_unlock());
    if (!g4astra_is_safe_mode()) g4extras_install_hooks(app_base, g4astra_cfg_get_battery_pct(), g4astra_cfg_get_lcd_cal_preset(), g4astra_cfg_get_lcd_cal_temp());

    /* 拦截 im.elf 关机挂起分发器 (0xae1c) 与 /sys/power/state 写入器 (0x9548) */
    uintptr_t im_base = get_module_base_maps("/im.elf");
    if (im_base == IM_ELF_BASE_ADDR) {
        static const uint8_t sig_im_call_sym[16] = {
            0xf8u, 0xb5u, 0x04u, 0x46u, 0x00u, 0xafu, 0x15u, 0x46u,
            0x0eu, 0x46u, 0x21u, 0xb3u, 0x0bu, 0x78u, 0xe3u, 0xb1u
        };
        static const uint8_t sig_im_write_power_state[16] = {
            0xb0u, 0xb5u, 0x41u, 0xf2u, 0x01u, 0x01u, 0x00u, 0xafu,
            0x05u, 0x46u, 0x11u, 0x48u, 0xffu, 0xf7u, 0xeau, 0xedu
        };
        if (memcmp((const void *)IM_ELF_ADDR_CALL_SYM, sig_im_call_sym, sizeof(sig_im_call_sym)) == 0) {
            g_orig_im_call_sym = (im_call_sym_fn_t)make_thumb_trampoline_8(
                IM_ELF_ADDR_CALL_SYM, (void *)g5_hook_im_call_sym, "im.elf call_sym");
        } else {
            logf_("HOOK_WARN: im.elf 0x%x 签名不匹配，跳过 call_sym hook",
                  (unsigned)IM_ELF_ADDR_CALL_SYM);
        }
        if (memcmp((const void *)IM_ELF_ADDR_WRITE_POWER_STATE, sig_im_write_power_state,
                   sizeof(sig_im_write_power_state)) == 0) {
            g_orig_im_write_power_state = (im_write_power_state_fn_t)make_thumb_trampoline_8(
                IM_ELF_ADDR_WRITE_POWER_STATE, (void *)g5_hook_im_write_power_state, "im.elf write_power_state");
        } else {
            logf_("HOOK_WARN: im.elf 0x%x 签名不匹配，跳过 write_power_state hook",
                  (unsigned)IM_ELF_ADDR_WRITE_POWER_STATE);
        }
        if (memcmp((const void *)IM_ELF_ADDR_FSCK_SETTING, g4pwr_im_fsck_setting_sig16(), 16u) == 0) {
            patch_thumb_jump((void *)IM_ELF_ADDR_FSCK_SETTING, (void *)g5_hook_im_fsck_setting,
                             "im.elf fsck_setting_wbi");
        } else {
            logf_("HOOK_WARN: im.elf 0x%x 签名不匹配，跳过 fsck_setting_wbi hook",
                  (unsigned)IM_ELF_ADDR_FSCK_SETTING);
        }
    } else {
        logf_("HOOK: 非真机 im.elf 宿主 (im_base=0x%lx)，跳过 im.elf 关机挂起钩子",
              (unsigned long)im_base);
    }

    /* 全周期防护四代 libInfraRemote:MrpwAppBoardManager::RegistBoardInfo（支持已预载、RTLD_LOCAL 与后续 InfraRemote_Init 懒加载补挂） */
    (void)g5_try_hook_remote_regist_board_info(NULL, "BOOT");
}

#define G4HOST_TARGET_QEMU_PHASE_DRIVER
#include "g4host_target_qemu.h"
#undef G4HOST_TARGET_QEMU_PHASE_DRIVER
#define G4HOST_TARGET_REAL_PHASE_HEARTBEAT
#include "g4host_target_real.h"
#undef G4HOST_TARGET_REAL_PHASE_HEARTBEAT

__attribute__((minsize, cold))
static void *watchdog_thread(void *unused)
{
    (void)unused;
    /* 15 秒时仅在真实画面渲染健康或已进入主 UI 且有成帧输出时才确认清零 FAILCNT，防止黑屏死锁被误洗白 */
    sleep(15);
    if (!g_astra_running) return NULL;
    uint32_t frames, ui_ok;
    unsigned retries = 0;
    for (;;) {
#ifdef ZVE10_REAL_DEVICE
        frames = __atomic_load_n(&g_real_drawfb_done_cnt, __ATOMIC_ACQUIRE);
#else
        frames = __atomic_load_n(&g_draw_fb_cnt, __ATOMIC_ACQUIRE);
#endif
        ui_ok = __atomic_load_n(&g_ui_ready_pcm_ok, __ATOMIC_ACQUIRE);
        /* 两份 24c181b 日志的第二帧在首次检查后约 0.8 秒完成。
         * 只在看门狗线程复查，零帧、UI 未就绪仍立即告警。 */
        if (frames != 1u || !ui_ok || retries == 8u) break;
        if (!retries) logf_("ASTRA_WD_PENDING: frames=1 ui_ok=1");
        ++retries;
        usleep(250000);
        if (!g_astra_running) return NULL;
    }
    if (frames >= 100u || (frames >= 2u && ui_ok != 0u)) {
        int cleared = g4sched_clear_fail_v2_if_healthy(100u);
        logf_("ASTRA_WD: healthy frames=%u ui_ok=%u fail_reset=%d retries=%u", frames, ui_ok, cleared, retries);
    } else {
        logf_("ASTRA_WD_WARN: 未通过画面健康校验 (frames=%u ui_ok=%u retries=%u)，保留 %s 供下次重启触发自动回退",
              frames, ui_ok, retries, FAILCNT_PATH);
    }
    return NULL;
}

/* [scr0039_boot] 初次向导直通与主动脏矩形触发（双保险） */
__attribute__((minsize, cold))
static void *wizard_bypass_thread(void *unused)
{
    (void)unused;
    logf_("WIZARD_BYPASS: 启动向导直通监听线程，等待 UI 初始化完成...");
    /* 轮询等待 event suppression none 或主循环 drawFramebuffer >= 2 */
    for (int i = 0; i < 200; i++) {
        if (__atomic_load_n(&g_appfw_seqlog_saw_suppression_none, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&g_draw_fb_cnt, __ATOMIC_ACQUIRE) >= 2u) {
            break;
        }
        usleep(50000); /* 50ms */
    }
    g5_boot_mode_t mode = g5_get_boot_mode();
    int allow_oobe = g5_should_allow_fresh_kv_oobe();
    if (!g4backup_oobe_should_inject_wizard_menu_key(mode == ASTRA_BOOT_MENU, allow_oobe)) {
        if (allow_oobe) {
            logf_("WIZARD_BYPASS: 进入 OOBE 向导模式，不注入 MENU 键跳过向导 (reason: fresh_kv && oobe_on_fresh_kv=1, boot_mode=%d)",
                  (int)mode);
        } else {
            logf_("WIZARD_BYPASS: boot_mode=%d keep normal path", (int)mode);
        }
#ifndef ZVE10_REAL_DEVICE
        __atomic_store_n(&g_boost_render_flag, 1, __ATOMIC_RELEASE);
        g5_wake_render_driver();
#endif
        return NULL;
    }
    /* 进入主事件循环后延迟 1.5 秒，让初次向导 (scr0039_boot) 稳定展现 */
    usleep(1500000);

    logf_("WIZARD_BYPASS: 触发初次向导直通与主动脏矩形 (MENU 按下/抬起)...");
    g5_inject_g4_key(0x1b, 1);
    usleep(80000);
    g5_inject_g4_key(0x1b, 0);

    /* 唤醒渲染管线加速画面生成 (QEMU 软光栅模式下需要显式唤醒驱动) */
#ifndef ZVE10_REAL_DEVICE
    __atomic_store_n(&g_boost_render_flag, 1, __ATOMIC_RELEASE);
    g5_wake_render_driver();
#endif
    logf_("WIZARD_BYPASS: 初次向导直通注入完成！");
    return NULL;
}

static int spawn(void *(*fn)(void *), size_t stack, const char *name)
{
    pthread_attr_t at;
    pthread_t th;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (stack) pthread_attr_setstacksize(&at, stack);
    int rc = pthread_create(&th, &at, fn, NULL);
    pthread_attr_destroy(&at);
    logf_("pthread_create(%s) rc=%d", name, rc);
    return rc;
}

__attribute__((minsize, cold))
static int fallback_g4(const char *why)
{
    logf_("FALLBACK -> 四代 UI (%s)", why);
    void *h = dlopen(LIBDIR "libObj.so", RTLD_GLOBAL | RTLD_LAZY);
    if (!h) {
        logf_("  dlopen %slibObj.so 失败: %s", LIBDIR, dlerror());
    } else {
        init_fn g4 = (init_fn)dlsym(h, "Application_System_Init");
        if (!g4) g4 = (init_fn)dlsym(h, "Application_System_InjS");
        if (g4) {
            logf_("  四代原始入口成功装载，接管主循环...");
            return g4(g_init_arg);
        }
        logf_("  四代入口未找到: %s", dlerror());
    }
    logf_("  [CRITICAL] 无法直接启动四代主循环，进入宿主守护休眠以保住 im.elf 存活...");
    while (1) {
        sleep(10);
    }
    return 0;
}

__attribute__((visibility("default")))
int Application_System_Init(void *arg)
{
    g_init_arg = arg;
    mkdir(LOG_DIR, 0755);
    mkdir(STATE_DIR, 0755);
    (void)unlink(MAKE_WBI_PATH);

    /* 对齐 SD 卡多路径挂载点，确保五代访问 /mnt/sdcard 或 /media/sdcard 时能命中 /tmp/astra_sd */
    (void)mkdir("/mnt/sdcard", 0777);
    (void)symlink(G4ASTRA_SD_MNT_DIR, "/mnt/sdcard");
    (void)mkdir("/media", 0777);
    (void)mkdir("/media/sdcard", 0777);
    (void)symlink(G4ASTRA_SD_MNT_DIR, "/media/sdcard");
    (void)rename(LOG_DIR "/boot.prev2.log", LOG_DIR "/boot.prev3.log");
    (void)rename(LOG_DIR "/boot.prev.log",  LOG_DIR "/boot.prev2.log");
    (void)rename(LOG_PATH,                 LOG_DIR "/boot.prev.log");
    __atomic_store_n(&g_logfd, open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644), __ATOMIC_RELEASE);
    snprintf(g_runid, sizeof g_runid, "R%08lx-%d", (unsigned long)time(NULL), (int)getpid());
#ifdef ZVE10_USB_SANDBOX
    const char *target_tag = "USB-SANDBOX";
#elif defined(ZVE10_REAL_DEVICE)
    const char *target_tag = "REAL-DEVICE";
#else
    const char *target_tag = "QEMU-MODE";
#endif
    char bootmode[32];
    g5_read_upm_bootmode(bootmode, sizeof(bootmode));
    logf_("==== appFwBoot(g4host) ASTRA git=%s build=%s [%s] bootmode=%s Application_System_Init arg=%p ====",
          ASTRA_STR_(ASTRA_GIT_SHA), ASTRA_STR_(ASTRA_BUILD_TIME), target_tag, bootmode, arg);
    {
        int vfd = open(VERSION_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (vfd >= 0) {
            char vbuf[256];
            int vn = snprintf(vbuf, sizeof(vbuf),
                              "git=%s\nbuild=%s\ntarget=%s\nrunid=%s\nbootmode=%s\n",
                              ASTRA_STR_(ASTRA_GIT_SHA), ASTRA_STR_(ASTRA_BUILD_TIME),
                              target_tag, g_runid, bootmode);
            if (vn > 0) {
                if ((size_t)vn >= sizeof(vbuf)) vn = (int)sizeof(vbuf) - 1;
                (void)write(vfd, vbuf, (size_t)vn);
            }
            close(vfd);
        }
    }
    g4astra_cfg_init(ASTRA_INI_PATH);
    {
        int boot_sd_tok = g4astra_sd_mount_ro_acquire("early_boot");
        (void)g4astra_sd_gate_init();
        if (!g4astra_check_sd_escape_flags(G4ASTRA_SD_MNT_DIR, ASTRA_INI_PATH, LOG_DIR)) {
            (void)g4astra_check_sd_escape_flags(G4ASTRA_SD_LEGACY_MNT_DIR, ASTRA_INI_PATH, LOG_DIR);
        }
        g4astra_sd_mount_ro_release(boot_sd_tok, "early_boot");
    }

    if (access(DISABLE_PATH, F_OK) == 0)
        return fallback_g4("disable 标志存在");

    int fails = read_int(FAILCNT_PATH, 0);
    __atomic_store_n(&g_boot_prev_fails, fails, __ATOMIC_RELEASE);
    if (fails >= ASTRA_MAX_FAIL) {
        __atomic_store_n(&g4astra_safe_mode, 1, __ATOMIC_RELEASE);
        logf_("ASTRA_ESCAPE: %d failed boots, reduced Astra until healthy", fails);
    }
    if (write_int(FAILCNT_PATH, fails >= ASTRA_MAX_FAIL ? ASTRA_MAX_FAIL : fails + 1)) {
        g4sched_mark_boot_fail_accounted();
    } else {
        logf_("ASTRA_WARN: boot counter write failed (%s)", FAILCNT_PATH);
    }

    /* 严禁在物理闪存上重命名或破坏原厂 /setting/BACKUP.BIN (相机核心传感器与硬件标定必需品) */

    /* 核心护航：第一时间注入 libObj.so 的 Context 桩，彻底堵死后台并发线程空指针崩溃 */
    init_libobj_context_stub();

    /* 核心护航 2：全局拦截 libc 中的 __assert_fail 与 abort 入口，构筑断言免疫装甲 */
    void *pAssert = dlsym(RTLD_DEFAULT, "__assert_fail");
    if (pAssert) patch_function_noop(pAssert, "__assert_fail");
    void *pAbort = dlsym(RTLD_DEFAULT, "abort");
    if (pAbort) patch_function_noop(pAbort, "abort");

    install_crash_logger();
    if (spawn(astra_thread, ASTRA_STACK_SIZE, "AppFw") != 0)
        return fallback_g4("AppFw 线程创建失败");
    spawn(watchdog_thread, 64 * 1024, "AstraWd");
    spawn(wizard_bypass_thread, 64 * 1024, "AstraWizBypass");
#ifndef ZVE10_REAL_DEVICE
    spawn(render_driver_thread, 128 * 1024, "AstraRender");
#elif !defined(ZVE10_USB_SANDBOX)
    spawn(real_heartbeat_thread, 64 * 1024, "AstraRealHb");
#endif
    return 0;
}


__attribute__((visibility("default")))
int testcmd_scn_init(void *arg) { return Application_System_Init(arg); }
__attribute__((visibility("default")))
int testcmd_scn_exit(void *arg) { (void)arg; return 0; }
