#ifndef G4HOST_BRIDGE_USB_H
#define G4HOST_BRIDGE_USB_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <signal.h>
#include <dirent.h>
#include <errno.h>

#ifndef RTLD_NOLOAD
#define RTLD_NOLOAD 0x00004
#endif

/*
 * ============================================================================
 * ZV-E10 Gen 4 宿主移植 Gen 5 ASTRA 跨代兼容桥接层 (Phase 2)
 * 模块 4：USB 模式（Mass Storage / ExtCmd）与供电状态桥接层 (g4host_bridge_usb.h)
 *
 * 核心修复职责（基于 Gen4/Gen5 ARM/Thumb-2 指令级逆向与真机日志实锤）：
 * 1. 修正五代 USB 插拔事件码与 InfraInput::GetPhyKeyStatus (623/626) 状态校准：
 *    - USB_JACK_ON=0x02100001, USB_JACK_OFF=0x02100000
 *    - CHARGER_ON=0x020f0056, CHARGER_OFF=0x020f0055
 * 2. 修复 GetMediaIDByAttribute (0x02b1afc8) / Cmd_11008_02b1b19c (0x02b1b19c) / UpmSet (0x02b1e450)：
 *    - 真机宿主存在时透传四代 libObj::InfraMediaConfig (0x00cf016d, cmd=0x1004) 返回真实 Slot1 media_id；
 *    - QEMU 模式下安全清零完整 0x48B 响应区，避免同步队列阻塞。
 * 3. 解除 BusPower (mask=0x4, 054C:096F) 对 libUsbControl 状态机的抢占并清洗 MscConfigureFunc media_id_list：
 *    - 发送 CONFIGURE_FUNC(1) 前调用 BusPower::StopBusPowerFuctions() 优雅释放 mask=0x4；
 *    - 过滤 media_id_list 中的 0 / 0xffffffff 无效项，避免 DriveListMaking() 拒绝启动 MSC；
 *    - 消除 chkStartGadgetOK 无条件覆写掩码引起的模式切换误触发。
 * 4. 补全 libUsbControl 与 MSC/ExtCmd 关键节点 4B 对齐安全跳板与诊断日志。
 * ============================================================================
 */

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * 1. 外部依赖与防御性声明 (External / Defensive Declarations)
 * ---------------------------------------------------------------------------- */

#ifdef G4USB_STANDALONE_TEST
static inline void logf_(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}
#else
/* 宿主环境中定义为 static void logf_(const char *fmt, ...); 此处进行前向防御性声明 */
static void logf_(const char *fmt, ...);
#endif

#define g4usb_log(fmt, ...) logf_("[G4USB] " fmt, ##__VA_ARGS__)

/* 全局基址与运行态缓存 */
static uintptr_t g_g4usb_app_base = 0;
static uintptr_t g_g4usb_usb_base = 0;
static uintptr_t g_g4usb_ob5_base = 0;
static volatile int g_g4usb_real_host_ready = 0;

static void * volatile g_g4usb_usb_ctrl_this = NULL;
static volatile int g_g4usb_jack_state[5] = { 0, 0, 0, 0, 0 }; /* 索引 1..4 对应 local jack_type */
static volatile int g_g4usb_jack_seen = 0;
static volatile uint32_t g_g4usb_last_expected_mask = 0u;
static volatile uint32_t g_g4usb_last_started_mask = 0u;
static volatile uint32_t g_g4usb_cached_slot1_media_id = 0x00001000u;
static volatile uint32_t g_g4usb_cached_simulate_media_id = 0u;
static volatile int g_g4usb_real_media_seen = 0;

/* seq 0x297 (MSC) / 0x294 (MTP) / 0x298 (MSC Stop) 全链路追踪与防卡死状态 */
static volatile int g_g4usb_seq297_pending = 0;
static volatile uint32_t g_g4usb_seq297_enq_cnt = 0u;
static volatile uint32_t g_g4usb_seq294_enq_cnt = 0u;
static volatile uint32_t g_g4usb_seq297_disp_cnt = 0u;
static volatile uint32_t g_g4usb_seq294_disp_cnt = 0u;
static volatile uint32_t g_g4usb_seq298_disp_cnt = 0u;
static volatile uint32_t g_g4usb_seq297_run_cnt = 0u;
static volatile uint32_t g_g4usb_seq294_run_cnt = 0u;
static volatile uint32_t g_g4usb_qdisp_stall_ticks = 0u;

/* I5: ConflictLock 等待保护与 USB 键态缓存命中计数器 */
typedef int (*g4usb_pre_msc_flush_cb_t)(void);
static g4usb_pre_msc_flush_cb_t g_g4usb_pre_msc_flush_cb = NULL;
static volatile uint32_t        g_g4usb_conflict_wait_max_ms = 3000u;
static volatile uint32_t        g_g4usb_conflict_step_ms = 50u;
static volatile uint32_t        g_g4usb_jack_cache_hits = 0u;
static volatile uint32_t        g_g4usb_jack_query_calls = 0u;

/* F6: Micro-HDMI 热插拔与 USB UVC/UAC Streaming 状态追踪 */
static volatile int             g_g4usb_hdmi_connected = 0;
static volatile int             g_g4usb_hdmi_seen = 0;
static volatile int             g_g4usb_uvc_streaming_enabled = 1;
static volatile int             g_g4usb_uvc_state = 0; /* 0=OFF, 1=OPEN, 2=CFG, 3=STREAMING */
static volatile uint32_t        g_g4usb_uvc_buspower_handoffs = 0u;

static inline void g4usb_set_conflict_wait_ms(uint32_t max_ms)
{
    if (max_ms < 80u) max_ms = 80u;
    if (max_ms > 10000u) max_ms = 10000u;
    __atomic_store_n(&g_g4usb_conflict_wait_max_ms, max_ms, __ATOMIC_RELEASE);
}

/* ----------------------------------------------------------------------------
 * 2. 常量与协议命令字定义 (Constants & IPC Signatures)
 * ---------------------------------------------------------------------------- */

/* 五代 ASTRA 精确 USB 插拔与供电事件码 (appFw.so .data @ 0x037e358c & .data.rel.ro 实锤) */
#define G5_EVENT_INPUT_KEY_USB_JACK_ON          0x02100001u /* USB 插头物理插入 */
#define G5_EVENT_INPUT_KEY_USB_JACK_OFF         0x02100000u /* USB 插头物理拔出 */
#define G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_ON  0x020f0056u /* 外部充电器接入 */
#define G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_OFF 0x020f0055u /* 外部充电器断开 */
#define G5_MODEL_REPROCESS_EVENT_USB_JACK_ON    0x010001aau
#define G5_MODEL_REPROCESS_EVENT_USB_JACK_OFF   0x010001abu

/* 五代 InfraInput USB/HDMI 逻辑键码与底层物理键码 (appFw.so 0x00533cc0 / 0x034c95fc / 0x034ed438 实锤) */
#define G5_PHY_KEYCODE_USB_JACK                 0x0000026fu /* 623 (appFw 逻辑键码) */
#define G5_PHY_KEYCODE_USB_JACK_CHARGER         0x00000272u /* 626 (appFw 逻辑键码) */
#define G5_PHY_KEYCODE_HDMI_JACK                0x00000273u /* 627 (UIBIZ_KEY_HDMI_JACK) */
#define G5_RAW_PHY_KEYCODE_USB_JACK             0x07000001u /* Dev 7 Local 1 底层物理键码 */
#define G5_RAW_PHY_KEYCODE_USB_JACK_CHARGER     0x07000004u /* Dev 7 Local 4 底层物理键码 */
#define G5_RAW_PHY_KEYCODE_HDMI_JACK            0x08010001u /* Dev 8 Local 1 底层 HDMI 键码 */

#define G5_EVENT_INPUT_HDMI_JACK_ON             0x020f0008u /* EVENT_INPUT_HDMI_JACK_ON */
#define G5_EVENT_INPUT_HDMI_JACK_OFF            0x020f0009u /* EVENT_INPUT_HDMI_JACK_OFF */

/* 四代 USB 控制器命令与状态常量 (libUsbControl.so Category 0x6103) */
#define G4_USB_CATEGORY_ID                      0x6103u
#define G4_MSGID_START_GADGET_CMD               0x00083001u
#define G4_MSGID_STOP_GADGET_CMD                0x00083002u
#define G4_MSGID_CONFIGURE_FUNC_CMD             0x00083003u
#define G4_MSGID_START_GADGET_CMP               0x00093001u

/* ----------------------------------------------------------------------------
 * 3. 底层 Thumb 挂钩与跳板基础设施 (Self-contained Hook Utilities)
 * ---------------------------------------------------------------------------- */

/* Thumb 绝对跳转与跳板安装器：宿主已引入 g4host_core_hook.h 时共享单页 W^X 跳板池 */
static inline void g4usb_patch_thumb_jump(void *target, void *replacement, const char *name)
{
#ifdef G4HOST_CORE_HOOK_H
    g4hook_patch_thumb_jump(target, replacement, name);
#else
    uintptr_t addr = (uintptr_t)target & ~1u;
    uintptr_t page = addr & ~4095u;
    if (mprotect((void *)page, 4096 * 2, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        unsigned char *p = (unsigned char *)addr;
        p[0] = 0xdf; p[1] = 0xf8; p[2] = 0x00; p[3] = 0xf0; /* ldr.w pc, [pc, #0] */
        uint32_t to = (uint32_t)(uintptr_t)replacement;
        memcpy(p + 4, &to, 4);
        __builtin___clear_cache((char *)addr, (char *)addr + 8);
        g4usb_log("HOOK: %s (%p -> %p) 安装成功", name, (void *)addr, replacement);
    } else {
        g4usb_log("HOOK: %s (%p) mprotect 失败 errno=%d", name, (void *)addr, errno);
    }
#endif
}

/* 备份并跳转前 8 字节（要求 4 字节对齐且前 8B 无 PC 相对寻址或跨界指令），返回可执行原函数跳板 (+1 Thumb) */
static inline void *g4usb_make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name)
{
#ifdef G4HOST_CORE_HOOK_H
    return g4hook_make_thumb_trampoline_8(va, hook_fn, name);
#else
    uintptr_t addr = va & ~1u;
    if ((addr & 3u) != 0u) {
        g4usb_log("HOOK: %s (%p) 未按 4 字节对齐，无法安全生成 8B 跳板", name, (void *)addr);
        return NULL;
    }
    uint8_t *pool = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pool == MAP_FAILED) {
        g4usb_log("HOOK: %s mmap 失败 errno=%d", name, errno);
        return NULL;
    }
    memcpy(pool, (const void *)addr, 8);
    uint16_t *t16 = (uint16_t *)(pool + 8);
    t16[0] = 0xF8DFu; /* ldr.w pc, [pc, #0] */
    t16[1] = 0xF000u;
    *(uint32_t *)(pool + 12) = (uint32_t)(addr + 8u + 1u);
    __builtin___clear_cache((char *)pool, (char *)pool + 16);
    g4usb_patch_thumb_jump((void *)addr, hook_fn, name);
    g4usb_log("HOOK: %s (%p -> %p, tramp=%p) 跳板安装成功", name, (void *)addr, hook_fn, (void *)pool);
    return (void *)(pool + 1);
#endif
}

/* 动态获取模块加载基址 (实时无缓存查询，兼容 libOnDemandLoader 卸载/重载后基址变化) */
static inline uintptr_t g4usb_get_module_base(const char *name)
{
#ifdef G4HOST_CORE_HOOK_H
    return g4hook_find_module_base_live(name);
#else
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, name)) {
            char *dash = strchr(line, '-');
            if (dash) {
                *dash = '\0';
                base = (uintptr_t)strtoul(line, NULL, 16);
            }
            break;
        }
    }
    fclose(fp);
    return base;
#endif
}

/* ----------------------------------------------------------------------------
 * 4. 五代内部事件发送通道 (Gen 5 Event Injection Pipeline)
 * ---------------------------------------------------------------------------- */

/* 向五代 ASTRA 事件总线注入内部事件（appFw.so @ 0x0054e9d9u，统一 pkt[6]={ev,0,1,0,0,0}） */
static inline int g4usb_send_internal_event(uint32_t event_id)
{
#ifdef G4HOST_CORE_HOOK_H
    int rc = g4hook_send_g5_internal_event(g_g4usb_app_base, event_id);
    g4usb_log("向五代总线注入事件: event_id=0x%08x, rc=%d", event_id, rc);
    return rc;
#else
    if (!g_g4usb_app_base) {
        g4usb_log("事件发送失败: g_g4usb_app_base 为空 (event=0x%08x)", event_id);
        return -1;
    }
    const uint8_t *fn_addr = (const uint8_t *)(g_g4usb_app_base + 0x0054e9d8u);
    static const uint8_t expected[4] = { 0x2du, 0xe9u, 0xf0u, 0x41u }; /* push.w {r4-r8, lr} */
    if (memcmp(fn_addr, expected, sizeof(expected)) != 0) {
        g4usb_log("事件发送失败: appFw+0x54e9d8 签名不匹配 (%02x %02x %02x %02x)",
                  fn_addr[0], fn_addr[1], fn_addr[2], fn_addr[3]);
        return -2;
    }
    typedef int (*g5_send_ev_fn_t)(const void *payload, uint32_t size);
    g5_send_ev_fn_t send_fn = (g5_send_ev_fn_t)(g_g4usb_app_base + 0x0054e9d9u);
    uint32_t pkt[6] = { event_id, 0u, 1u, 0u, 0u, 0u };
    int rc = send_fn(pkt, (uint32_t)sizeof(pkt));
    g4usb_log("向五代总线注入事件: event_id=0x%08x, rc=%d", event_id, rc);
    return rc;
#endif
}

/* ----------------------------------------------------------------------------
 * 5. USB Jack 插拔事件穿透、白名单转码与 InfraInput 状态校准
 * ---------------------------------------------------------------------------- */

/* 拦截四代 libUsbControl.so @ 0x00012c6d (sendJackStatusToInput) */
typedef int (*g4usb_send_jack_fn_t)(void *this_ptr, uint32_t jack_type, int status);
static g4usb_send_jack_fn_t g4usb_orig_sendJackStatusToInput = NULL;

static int g4usb_hook_sendJackStatusToInput(void *this_ptr, uint32_t jack_type, int status)
{
    int normalized = (status != 0) ? 1 : 0;
    if (this_ptr) {
        g_g4usb_usb_ctrl_this = this_ptr;
    }
    if (jack_type >= 1u && jack_type <= 4u) {
        g_g4usb_jack_state[jack_type] = normalized;
        g_g4usb_jack_seen = 1;
    }

    g4usb_log("sendJackStatusToInput 拦截: this=%p jack_type=%u status=%d", this_ptr, jack_type, status);

    int orig_rc = 0;
    if (g4usb_orig_sendJackStatusToInput) {
        orig_rc = g4usb_orig_sendJackStatusToInput(this_ptr, jack_type, status);
    }

    if (jack_type == 1u) {
        uint32_t ev = normalized ? G5_EVENT_INPUT_KEY_USB_JACK_ON : G5_EVENT_INPUT_KEY_USB_JACK_OFF;
        uint32_t reproc_ev = normalized ? G5_MODEL_REPROCESS_EVENT_USB_JACK_ON : G5_MODEL_REPROCESS_EVENT_USB_JACK_OFF;
        g4usb_log("USB_JACK 物理状态变化 (status=%d) -> 注入 0x%08x + 0x%08x", normalized, ev, reproc_ev);
        g4usb_send_internal_event(ev);
        g4usb_send_internal_event(reproc_ev);
    } else if (jack_type == 2u || jack_type == 3u) {
        uint32_t ev = normalized ? G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_ON : G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_OFF;
        g4usb_log("USB_CHARGER 状态变化 (jack_type=%u, status=%d) -> 注入 0x%08x", jack_type, normalized, ev);
        g4usb_send_internal_event(ev);
    }
    return orig_rc;
}

/* 拦截四代 libUsbControl.so @ 0x00012b21 (keyLocal2PhysCode)，仅捕获实例与首轮诊断 */
typedef uint32_t (*g4usb_key_local2phys_fn_t)(void *this_ptr, uint32_t local_code);
static g4usb_key_local2phys_fn_t g4usb_orig_keyLocal2PhysCode = NULL;
static volatile uint32_t g_g4usb_logged_local_mask = 0u;

static uint32_t g4usb_hook_keyLocal2PhysCode(void *this_ptr, uint32_t local_code)
{
    if (this_ptr) {
        g_g4usb_usb_ctrl_this = this_ptr;
    }
    uint32_t orig_phys = g4usb_orig_keyLocal2PhysCode ? g4usb_orig_keyLocal2PhysCode(this_ptr, local_code) : 0u;
    if (local_code < 16u) {
        uint32_t bit = 1u << local_code;
        if ((g_g4usb_logged_local_mask & bit) == 0u) {
            g_g4usb_logged_local_mask |= bit;
            g4usb_log("keyLocal2PhysCode: local=%u -> orig_phys=0x%x", local_code, orig_phys);
        }
    }
    return orig_phys;
}

/* 主动获取四代 UsbControl::GetInstance() (libUsbControl.so + 0x00011a6du) 单例并查询 GetJackStatus */
static inline void *g4usb_resolve_usb_ctrl_instance(void)
{
    void *ctrl = g_g4usb_usb_ctrl_this;
    if (!ctrl && g_g4usb_usb_base) {
        typedef void *(*g4usb_get_inst_fn_t)(void);
        static g4usb_get_inst_fn_t s_get_inst = NULL;
        static int s_inst_resolved = 0;
        if (!s_inst_resolved) {
            void *hUsb = dlopen("libUsbControl.so", RTLD_NOLOAD | RTLD_LAZY);
            if (hUsb) {
                void *sym = dlsym(hUsb, "_ZN10UsbControl11GetInstanceEv");
                if (sym) {
                    s_get_inst = (g4usb_get_inst_fn_t)sym;
                }
            }
            if (!s_get_inst) {
                /* 0x00011a6d (+1 Thumb) 来自 libUsbControl.so .dynsym */
                s_get_inst = (g4usb_get_inst_fn_t)(g_g4usb_usb_base + 0x00011a6du);
            }
            s_inst_resolved = 1;
        }
        if (s_get_inst) {
            ctrl = s_get_inst();
            if (ctrl) {
                g_g4usb_usb_ctrl_this = ctrl;
            }
        }
    }
    return ctrl;
}

/* 读取四代 libUsbControl::GetJackStatus(this, local_type) 实时状态 */
static inline int g4usb_query_g4_jack_status(uint32_t local_type)
{
    __sync_add_and_fetch(&g_g4usb_jack_query_calls, 1u);
    void *ctrl = g4usb_resolve_usb_ctrl_instance();
    if (ctrl && g_g4usb_usb_base) {
        typedef int (*g4usb_get_jack_fn_t)(void *this_ptr, uint32_t jack_type);
        static g4usb_get_jack_fn_t cached_fn = NULL;
        static int resolved = 0;
        if (!resolved) {
            void *hUsb = dlopen("libUsbControl.so", RTLD_NOLOAD | RTLD_LAZY);
            if (hUsb) {
                void *sym = dlsym(hUsb, "_ZN10UsbControl13GetJackStatusEj");
                if (sym) {
                    cached_fn = (g4usb_get_jack_fn_t)sym;
                }
            }
            if (!cached_fn) {
                /* 0x00012901 (+1 Thumb) 来自 libUsbControl.so .dynsym */
                cached_fn = (g4usb_get_jack_fn_t)(g_g4usb_usb_base + 0x00012901u);
            }
            resolved = 1;
        }
        if (cached_fn) {
            int st = cached_fn(ctrl, local_type);
            int norm = (st != 0) ? 1 : 0;
            if (local_type >= 1u && local_type <= 4u) {
                __atomic_store_n(&g_g4usb_jack_state[local_type], norm, __ATOMIC_RELEASE);
                __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
            }
            return norm;
        }
    }
    if (local_type >= 1u && local_type <= 4u) {
        return __atomic_load_n(&g_g4usb_jack_state[local_type], __ATOMIC_ACQUIRE) ? 1 : 0;
    }
    return 0;
}

static inline int g4usb_is_host_connected(void)
{
    return (__atomic_load_n(&g_g4usb_jack_state[1], __ATOMIC_ACQUIRE) != 0 ||
            g4usb_query_g4_jack_status(1u) != 0) ? 1 : 0;
}

/* 判断是否为 USB_JACK (623 / 0x07000001) 或 USB_CHARGER (626 / 0x07000004) 键码 */
static inline int g4usb_keycode_to_local_jack(uint32_t keycode, uint32_t *out_local)
{
    if (keycode == G5_PHY_KEYCODE_USB_JACK || keycode == G5_RAW_PHY_KEYCODE_USB_JACK) {
        if (out_local) *out_local = 1u;
        return 1;
    }
    if (keycode == G5_PHY_KEYCODE_USB_JACK_CHARGER || keycode == G5_RAW_PHY_KEYCODE_USB_JACK_CHARGER) {
        if (out_local) *out_local = 3u;
        return 1;
    }
    return 0;
}

static inline int g4usb_is_hdmi_keycode(uint32_t keycode)
{
    return (keycode == G5_PHY_KEYCODE_HDMI_JACK || keycode == G5_RAW_PHY_KEYCODE_HDMI_JACK);
}

static inline int g4usb_is_hdmi_connected(void)
{
    return (__atomic_load_n(&g_g4usb_hdmi_connected, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static inline void g4usb_set_hdmi_connected(int connected)
{
    int norm = connected ? 1 : 0;
    int prev = __atomic_exchange_n(&g_g4usb_hdmi_connected, norm, __ATOMIC_ACQ_REL);
    int was_seen = __atomic_exchange_n(&g_g4usb_hdmi_seen, 1, __ATOMIC_ACQ_REL);
    if (!was_seen || prev != norm) {
        uint32_t ev = norm ? G5_EVENT_INPUT_HDMI_JACK_ON : G5_EVENT_INPUT_HDMI_JACK_OFF;
        g4usb_log("HDMI_JACK 状态更新 (connected=%d -> %d) -> 注入 0x%08x", prev, norm, ev);
        g4usb_send_internal_event(ev);
    }
}

/* #9: ZV-E10 侧翻屏四霍尔传感器真值校准器 (实机 230809 日志 + libObj 0x144eb10 + appFw 0x01d1c1ce 严格验证):
 *   slot 0: phys 0x70ff <-> log 0x01b4 (436) 硬件 3-bit 复合快照 = (0x7104<<2) | (0x7102<<1) | 0x7103
 *           (1=贴机背正向[r4=0], 0=侧翻展开朝向摄影师[r4=2], 2=侧翻自拍180°[r4=2+镜像], 4/6=扣合面朝内)
 *   slot 1: phys 0x7104 <-> log 0x01bb (443) KEY_PANEL_VALI_ANGLE_POS_CLOSE (扣合面朝内=1, 其余=0)
 *   slot 2: phys 0x7103 <-> log 0x01bc (444) KEY_PANEL_VALI_ANGLE_FLIP_VERTICAL (贴合机背朝外=1, 侧翻展开/扣合=0)
 *   slot 3: phys 0x7102 <-> log 0x01bd (445) KEY_PANEL_VALI_ANGLE_FLIP_HORIZONTAL (侧翻自拍180°=1, 正向展开/贴机背=0)
 *   slot 4: phys 0x7101 <-> log 0x01be (446) 扩展姿态霍尔 (ZV-E10 恒为 0)
 *   slot 5: phys 0x7106 <-> log 0x01bf (447) 扩展姿态霍尔 (ZV-E10 恒为 0)
 *   slot 6: 保留空槽 (注意: 0x7100 / 0x01c0 (448) 是 ZV-E10 机顶照片/视频/S&Q实体模式键，绝非霍尔!)
 *   slot 7: phys 0x7105 <-> log 0x01c1 (449) KEY_PANEL_PWR_ON_CHECK (贴合机身/扣合=0, 侧翻铰链打开=1)
 */
#define G4USB_PANEL_HALL_SLOTS 8u
static volatile int     g_g4usb_panel_hall_armed = 0;
static volatile int32_t g_g4usb_panel_hall_val[G4USB_PANEL_HALL_SLOTS] = { 1, 0, 1, 0, 0, 0, 0, 0 };
static volatile int     g_g4usb_panel_hall_live[G4USB_PANEL_HALL_SLOTS] = { 0, 0, 0, 0, 0, 0, 0, 0 };

static inline int g4usb_panel_hall_slot_from_code(uint32_t code)
{
    switch (code) {
    case 0x70ffu: case 0x01b4u: return 0;
    case 0x7104u: case 0x01bbu: return 1;
    case 0x7103u: case 0x01bcu: return 2;
    case 0x7102u: case 0x01bdu: return 3;
    case 0x7101u: case 0x01beu: return 4;
    case 0x7106u: case 0x01bfu: return 5;
    case 0x7105u: case 0x01c1u: return 7;
    default:                    return -1;
    }
}

static inline void g4usb_panel_hall_reset_for_test(void)
{
    __atomic_store_n(&g_g4usb_panel_hall_armed, 0, __ATOMIC_RELEASE);
    const int32_t defs[G4USB_PANEL_HALL_SLOTS] = { 1, 0, 1, 0, 0, 0, 0, 0 };
    for (unsigned i = 0u; i < G4USB_PANEL_HALL_SLOTS; i++) {
        __atomic_store_n(&g_g4usb_panel_hall_val[i], defs[i], __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_live[i], 0, __ATOMIC_RELEASE);
    }
}

static inline int g4usb_panel_hall_any_live(void)
{
    return (__atomic_load_n(&g_g4usb_panel_hall_live[0], __ATOMIC_ACQUIRE) != 0 ||
            __atomic_load_n(&g_g4usb_panel_hall_live[1], __ATOMIC_ACQUIRE) != 0 ||
            __atomic_load_n(&g_g4usb_panel_hall_live[2], __ATOMIC_ACQUIRE) != 0 ||
            __atomic_load_n(&g_g4usb_panel_hall_live[3], __ATOMIC_ACQUIRE) != 0 ||
            __atomic_load_n(&g_g4usb_panel_hall_live[7], __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static inline uint32_t g4usb_panel_hall_code_from_slot(unsigned slot)
{
    static const uint32_t k_codes[G4USB_PANEL_HALL_SLOTS] = {
        0x70ffu, 0x7104u, 0x7103u, 0x7102u, 0x7101u, 0x7106u, 0u, 0x7105u
    };
    return (slot < G4USB_PANEL_HALL_SLOTS) ? k_codes[slot] : 0u;
}

static inline int g4usb_panel_hall_is_closed(void)
{
    if (__atomic_load_n(&g_g4usb_panel_hall_armed, __ATOMIC_ACQUIRE) == 0) {
        return 0;
    }
    int32_t posture = __atomic_load_n(&g_g4usb_panel_hall_val[0], __ATOMIC_ACQUIRE);
    int32_t close4  = __atomic_load_n(&g_g4usb_panel_hall_val[1], __ATOMIC_ACQUIRE);
    /* ZV-E10 真机配备独立扣合霍尔 0x7104 (bit2 of 0x70ff)：仅 7104!=0 或 70ff bit2!=0 为真扣合朝内；
     * (7104=0, 7103=0, 7102=1, 70ff=2) 是侧翻自拍态，绝不可判为 closed 否则会彻底切断触屏收包! */
    if (close4 != 0 || (posture >= 0 && ((uint32_t)posture & 4u) != 0u)) {
        return 1;
    }
    return 0;
}

static inline int g4usb_panel_hall_is_selfie(void)
{
    if (__atomic_load_n(&g_g4usb_panel_hall_armed, __ATOMIC_ACQUIRE) == 0) {
        return 0;
    }
    if (g4usb_panel_hall_is_closed()) {
        return 0;
    }
    int32_t posture = __atomic_load_n(&g_g4usb_panel_hall_val[0], __ATOMIC_ACQUIRE);
    int32_t upright = __atomic_load_n(&g_g4usb_panel_hall_val[2], __ATOMIC_ACQUIRE);
    int32_t folded  = __atomic_load_n(&g_g4usb_panel_hall_val[3], __ATOMIC_ACQUIRE);
    return (posture == 2 || (upright == 0 && folded != 0)) ? 1 : 0;
}

/* 校验 libObj/libOb5 InfraInput::GetPhyKeyStatus 输出：
 * 反汇编 libOb5+0x00207724 证实仅当键存在于物理表且 IPC 命中时才将 phy_data[0] 写成 code、phy_data[2] 写成电平；
 * 未命中时保持缓冲区原值并返回 rc=0，绝不能将 rc==0 回退当作有效 0 电平（否则 7103=0/7104=0 会误推导为侧翻 180° 颠倒）。 */
static inline int g4usb_parse_phy_key_query(
    uint32_t expected_code, int rc, const uint32_t phy_data[4], int32_t *out_level)
{
    if (expected_code == 0u || phy_data == NULL || rc < 0 || (uint32_t)rc >= 0x7ffffff0u) {
        return 0;
    }
    if (phy_data[0] != expected_code || phy_data[2] >= 0x100u) {
        return 0;
    }
    if (out_level != NULL) {
        *out_level = (int32_t)phy_data[2];
    }
    return 1;
}

/* 根据四代/五代硬件 GetPhyKeyStatus 实测霍尔电平初始化基线（按 ZV-E10 四霍尔 3-bit 真值表补齐） */
static inline int g4usb_panel_hall_init_from_hw_levels(
    const int32_t hw_vals[G4USB_PANEL_HALL_SLOTS],
    const uint8_t hw_valid[G4USB_PANEL_HALL_SLOTS],
    int fallback_dir0, int fallback_dir1)
{
    int valid_cnt = 0;
    /* 冷启动贴合机背朝外基线: 0x70ff=1, 0x7104=0, 0x7103=1, 0x7102=0 -> appFw State 1 (r4=0, tp_dir=(1,1) 正向) */
    int32_t vals[G4USB_PANEL_HALL_SLOTS] = { 1, 0, 1, 0, 0, 0, 0, 0 };
    if (hw_vals && hw_valid) {
        for (unsigned i = 0u; i < G4USB_PANEL_HALL_SLOTS; i++) {
            if (i == 6u) {
                continue;
            }
            if (hw_valid[i] && hw_vals[i] >= 0 && (uint32_t)hw_vals[i] < 0x7ffffff0u) {
                vals[i] = hw_vals[i];
                valid_cnt++;
            }
        }
    }
    if (valid_cnt == 0) {
        /* 若此前已收到过实机实时霍尔边沿事件 (live==1)，保留既有实时姿态，避免 WBI 唤醒无读数时被冷启动基线覆盖 */
        if (g4usb_panel_hall_any_live()) {
            __atomic_store_n(&g_g4usb_panel_hall_armed, 1, __ATOMIC_RELEASE);
            return 0;
        }
        int is_side_open = (fallback_dir0 == 0 && fallback_dir1 == 0) ? 1 : 0;
        if (is_side_open) {
            /* 侧翻屏展开朝向摄影师开机: 7104=0, 7103=0, 7102=0, 70ff=0, 7105=1 -> appFw State 7 (r4=2, tp_dir=(0,0)) */
            vals[0] = 0; vals[1] = 0; vals[2] = 0; vals[3] = 0;
            vals[4] = 0; vals[5] = 0; vals[6] = 0; vals[7] = 1;
        }
    } else {
        if (hw_valid[0] && vals[0] >= 0 && vals[0] <= 7) {
            if (!hw_valid[1]) vals[1] = (vals[0] >> 2) & 1;
            if (!hw_valid[2]) vals[2] = vals[0] & 1;
            if (!hw_valid[3]) vals[3] = (vals[0] >> 1) & 1;
        }
        if (hw_valid[7] && vals[7] != 0 && !hw_valid[1]) {
            vals[1] = 0; /* 铰链打开时不可能处于扣合朝内态 */
        }
        if (!hw_valid[0] || (hw_valid[1] && hw_valid[2] && hw_valid[3])) {
            vals[0] = ((vals[1] != 0) ? 4 : 0) |
                      ((vals[3] != 0) ? 2 : 0) |
                      ((vals[2] != 0) ? 1 : 0);
        } else if (hw_valid[7] && vals[7] != 0) {
            vals[0] &= ~4;
        }
        if (!hw_valid[7]) {
            vals[7] = (vals[1] == 0 && vals[2] == 0) ? 1 : 0;
        }
    }
    for (unsigned i = 0u; i < G4USB_PANEL_HALL_SLOTS; i++) {
        if (__atomic_load_n(&g_g4usb_panel_hall_live[i], __ATOMIC_ACQUIRE) == 0 ||
            (hw_valid && hw_valid[i])) {
            __atomic_store_n(&g_g4usb_panel_hall_val[i], vals[i], __ATOMIC_RELEASE);
            if (hw_valid && hw_valid[i] && i != 6u) {
                __atomic_store_n(&g_g4usb_panel_hall_live[i], 1, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&g_g4usb_panel_hall_armed, 1, __ATOMIC_RELEASE);
    g4usb_log("G4PANEL_HALL_INIT: hw_valid=%d tp_dir=(%d,%d) -> 0x70ff=%d 0x7104=%d 0x7103(v)=%d 0x7102(h)=%d 0x7105=%d",
              valid_cnt, fallback_dir0, fallback_dir1,
              (int)vals[0], (int)vals[1], (int)vals[2], (int)vals[3], (int)vals[7]);
    return valid_cnt;
}

/* 依据四代 pInfraTp 交接前捕获的真实触摸方向 (dir=(1,1)=贴机背正向, dir=(0,0)=侧翻展开) 初始化霍尔基线 */
static inline void g4usb_panel_hall_init_from_g4_tp_dir(int dir0, int dir1)
{
    int32_t dummy_v[G4USB_PANEL_HALL_SLOTS] = { 0 };
    uint8_t dummy_ok[G4USB_PANEL_HALL_SLOTS] = { 0 };
    (void)g4usb_panel_hall_init_from_hw_levels(dummy_v, dummy_ok, dir0, dir1);
}

/* 真机收到真实霍尔边沿事件后立即接管为实时硬件电平，0x70ff 3-bit 复合快照同步刷新 7104/7103/7102 */
static inline int g4usb_panel_hall_note_edge(uint32_t code, int32_t status)
{
    int slot = g4usb_panel_hall_slot_from_code(code);
    if (slot < 0 || status < 0 || (uint32_t)status >= 0x7ffffff0u) {
        return 0;
    }
    if (slot == 0) {
        int32_t p = status & 7;
        __atomic_store_n(&g_g4usb_panel_hall_val[0], p, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_live[0], 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_val[1], (p >> 2) & 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_val[2], p & 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_val[3], (p >> 1) & 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_live[1], 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_live[2], 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_live[3], 1, __ATOMIC_RELEASE);
    } else if (slot >= 1 && slot <= 3) {
        int32_t b = (status != 0) ? 1 : 0;
        __atomic_store_n(&g_g4usb_panel_hall_val[slot], b, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_live[slot], 1, __ATOMIC_RELEASE);
        int32_t c4 = __atomic_load_n(&g_g4usb_panel_hall_val[1], __ATOMIC_ACQUIRE);
        int32_t v3 = __atomic_load_n(&g_g4usb_panel_hall_val[2], __ATOMIC_ACQUIRE);
        int32_t h2 = __atomic_load_n(&g_g4usb_panel_hall_val[3], __ATOMIC_ACQUIRE);
        int32_t derived = ((c4 != 0) ? 4 : 0) | ((h2 != 0) ? 2 : 0) | ((v3 != 0) ? 1 : 0);
        __atomic_store_n(&g_g4usb_panel_hall_val[0], derived, __ATOMIC_RELEASE);
    } else {
        int32_t b = (status != 0) ? 1 : 0;
        __atomic_store_n(&g_g4usb_panel_hall_val[slot], b, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_panel_hall_live[slot], 1, __ATOMIC_RELEASE);
        if (slot == 7 && b != 0) {
            /* STR 休眠期间拉开侧翻屏唤醒时，0x7105=1 到达即证明已脱离扣合朝内态，立即清除残留 closed=1 */
            __atomic_store_n(&g_g4usb_panel_hall_val[1], 0, __ATOMIC_RELEASE);
            __atomic_store_n(&g_g4usb_panel_hall_live[1], 1, __ATOMIC_RELEASE);
            int32_t old_p = __atomic_load_n(&g_g4usb_panel_hall_val[0], __ATOMIC_ACQUIRE);
            if (old_p >= 0 && (old_p & 4) != 0) {
                __atomic_store_n(&g_g4usb_panel_hall_val[0], old_p & ~4, __ATOMIC_RELEASE);
                __atomic_store_n(&g_g4usb_panel_hall_live[0], 1, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&g_g4usb_panel_hall_armed, 1, __ATOMIC_RELEASE);
    return 1;
}

static inline int g4usb_panel_hall_lookup(uint32_t code, int32_t *out_val, int *out_is_live)
{
    if (__atomic_load_n(&g_g4usb_panel_hall_armed, __ATOMIC_ACQUIRE) == 0) {
        return 0;
    }
    int slot = g4usb_panel_hall_slot_from_code(code);
    if (slot < 0) {
        return 0;
    }
    if (out_val)     *out_val     = __atomic_load_n(&g_g4usb_panel_hall_val[slot], __ATOMIC_ACQUIRE);
    if (out_is_live) *out_is_live = __atomic_load_n(&g_g4usb_panel_hall_live[slot], __ATOMIC_ACQUIRE);
    return 1;
}

/* 拦截五代 appFw.so @ 0x01c7a89c (get_input_status)，直接校准 keycode=623/626/627 与侧翻屏霍尔 436/443..449 状态 */
typedef uint32_t *(*g4usb_appfw_get_input_status_fn_t)(uint32_t *out_pair, uint32_t keycode);
static g4usb_appfw_get_input_status_fn_t g4usb_orig_appfw_get_input_status = NULL;

static uint32_t *g4usb_hook_appfw_get_input_status(uint32_t *out_pair, uint32_t keycode)
{
    uint32_t *ret = g4usb_orig_appfw_get_input_status
        ? g4usb_orig_appfw_get_input_status(out_pair, keycode)
        : out_pair;

    uint32_t local = 0u;
    int32_t hall_st = 0;
    int hall_live = 0;
    if (g_g4usb_real_host_ready && out_pair && g4usb_keycode_to_local_jack(keycode, &local)) {
        uint32_t orig_st = out_pair[0];
        int real_st = g4usb_query_g4_jack_status(local);
        out_pair[0] = (uint32_t)real_st;
        out_pair[1] = 0u;

        static volatile uint32_t s_gis_log_cnt = 0u;
        uint32_t c = __sync_add_and_fetch(&s_gis_log_cnt, 1u);
        if (c <= 20u || orig_st != out_pair[0]) {
            g4usb_log("appFw::get_input_status 校准: key=0x%x (%u) orig=%u -> real=%u (ctrl=%p)",
                      keycode, keycode, orig_st, out_pair[0], g_g4usb_usb_ctrl_this);
        }
    } else if (out_pair && g4usb_is_hdmi_keycode(keycode) &&
               __atomic_load_n(&g_g4usb_hdmi_seen, __ATOMIC_ACQUIRE) != 0) {
        out_pair[0] = (uint32_t)g4usb_is_hdmi_connected();
        out_pair[1] = 0u;
    } else if (out_pair && g4usb_panel_hall_lookup(keycode, &hall_st, &hall_live)) {
        /* 仅在原查询返回未注册/无效值 (0x7fffffff 或 err!=0) 时兜底返回霍尔基线；绝不覆盖合法的 0 低电平！ */
        uint32_t orig_st = out_pair[0];
        if (orig_st >= 0x7ffffff0u || out_pair[1] != 0u) {
            out_pair[0] = (uint32_t)hall_st;
            out_pair[1] = 0u;
            static volatile uint32_t s_hall_gis_logs = 0u;
            uint32_t hc = __sync_add_and_fetch(&s_hall_gis_logs, 1u);
            if (hc <= 24u && orig_st != out_pair[0]) {
                g4usb_log("G4PANEL_HALL_CAL[get_input_status]: key=0x%x (%u) orig=%u -> cal=%d (live=%d)",
                          keycode, keycode, orig_st, (int)hall_st, hall_live);
            }
        }
    }
    return ret;
}

/* 拦截五代 libOb5.so @ 0x00208d30 (InfraInput::GetPhyKeyStatusCache) 与 0x00207724 (GetPhyKeyStatus) */
typedef int (*g4usb_ob5_get_phy_key_fn_t)(void *self, int phys_keycode, uint32_t *out_data);
static g4usb_ob5_get_phy_key_fn_t g4usb_orig_ob5_GetPhyKeyStatus      = NULL;
static g4usb_ob5_get_phy_key_fn_t g4usb_orig_ob5_GetPhyKeyStatusCache = NULL;

static int g4usb_hook_ob5_GetPhyKeyStatus(void *self, int phys_keycode, uint32_t *out_data)
{
    int orig_ret = g4usb_orig_ob5_GetPhyKeyStatus
        ? g4usb_orig_ob5_GetPhyKeyStatus(self, phys_keycode, out_data)
        : 0;

    uint32_t local = 0u;
    if (g_g4usb_real_host_ready && g4usb_keycode_to_local_jack((uint32_t)phys_keycode, &local)) {
        int real_st = g4usb_query_g4_jack_status(local);
        if (out_data) {
            out_data[0] = (uint32_t)phys_keycode;
            out_data[1] = 0u;
            out_data[2] = (uint32_t)real_st;
            out_data[3] = 0u;
        }
        if (orig_ret != real_st) {
            g4usb_log("GetPhyKeyStatus 校准: key=0x%x orig_ret=0x%x -> real_st=%d",
                      (unsigned)phys_keycode, (unsigned)orig_ret, real_st);
        }
        return real_st;
    }
    if (g4usb_is_hdmi_keycode((uint32_t)phys_keycode) &&
        __atomic_load_n(&g_g4usb_hdmi_seen, __ATOMIC_ACQUIRE) != 0) {
        int hdmi_st = g4usb_is_hdmi_connected();
        if (out_data) {
            out_data[0] = (uint32_t)phys_keycode;
            out_data[1] = 0u;
            out_data[2] = (uint32_t)hdmi_st;
            out_data[3] = 0u;
        }
        return hdmi_st;
    }
    {
        int32_t hall_st = 0;
        int hall_live = 0;
        if ((orig_ret < 0 || (uint32_t)orig_ret >= 0x7ffffff0u) &&
            g4usb_panel_hall_lookup((uint32_t)phys_keycode, &hall_st, &hall_live)) {
            if (out_data) {
                out_data[0] = (uint32_t)phys_keycode;
                out_data[1] = 0u;
                out_data[2] = (uint32_t)hall_st;
                out_data[3] = 0u;
            }
            static volatile uint32_t s_hall_phy_logs = 0u;
            if (__sync_add_and_fetch(&s_hall_phy_logs, 1u) <= 16u) {
                g4usb_log("G4PANEL_HALL_CAL[GetPhyKeyStatus]: key=0x%x orig=0x%x -> cal=%d (live=%d)",
                          (unsigned)phys_keycode, (unsigned)orig_ret, (int)hall_st, hall_live);
            }
            return (int)hall_st;
        }
    }
    return orig_ret;
}

static int g4usb_hook_ob5_GetPhyKeyStatusCache(void *self, int phys_keycode, uint32_t *out_data)
{
    int orig_ret = g4usb_orig_ob5_GetPhyKeyStatusCache
        ? g4usb_orig_ob5_GetPhyKeyStatusCache(self, phys_keycode, out_data)
        : 0;

    uint32_t local = 0u;
    if (g_g4usb_real_host_ready && g4usb_keycode_to_local_jack((uint32_t)phys_keycode, &local)) {
        int real_st;
        if (__atomic_load_n(&g_g4usb_jack_seen, __ATOMIC_ACQUIRE) != 0 &&
            local >= 1u && local <= 4u) {
            __sync_add_and_fetch(&g_g4usb_jack_cache_hits, 1u);
            real_st = (__atomic_load_n(&g_g4usb_jack_state[local], __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
        } else {
            real_st = g4usb_query_g4_jack_status(local);
            __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
        }
        if (out_data) {
            out_data[0] = (uint32_t)phys_keycode;
            out_data[1] = 0u;
            out_data[2] = (uint32_t)real_st;
            out_data[3] = 0u;
        }
        static volatile uint32_t s_cache_log_cnt = 0u;
        uint32_t c = __sync_add_and_fetch(&s_cache_log_cnt, 1u);
        if (c <= 20u || orig_ret != real_st) {
            g4usb_log("GetPhyKeyStatusCache 校准: key=0x%x orig_ret=0x%x -> real_st=%d",
                      (unsigned)phys_keycode, (unsigned)orig_ret, real_st);
        }
        return real_st;
    }
    if (g4usb_is_hdmi_keycode((uint32_t)phys_keycode) &&
        __atomic_load_n(&g_g4usb_hdmi_seen, __ATOMIC_ACQUIRE) != 0) {
        int hdmi_st = g4usb_is_hdmi_connected();
        if (out_data) {
            out_data[0] = (uint32_t)phys_keycode;
            out_data[1] = 0u;
            out_data[2] = (uint32_t)hdmi_st;
            out_data[3] = 0u;
        }
        return hdmi_st;
    }
    {
        int32_t hall_st = 0;
        int hall_live = 0;
        if ((orig_ret < 0 || (uint32_t)orig_ret >= 0x7ffffff0u) &&
            g4usb_panel_hall_lookup((uint32_t)phys_keycode, &hall_st, &hall_live)) {
            if (out_data) {
                out_data[0] = (uint32_t)phys_keycode;
                out_data[1] = 0u;
                out_data[2] = (uint32_t)hall_st;
                out_data[3] = 0u;
            }
            static volatile uint32_t s_hall_cache_logs = 0u;
            if (__sync_add_and_fetch(&s_hall_cache_logs, 1u) <= 16u) {
                g4usb_log("G4PANEL_HALL_CAL[GetPhyKeyStatusCache]: key=0x%x orig=0x%x -> cal=%d (live=%d)",
                          (unsigned)phys_keycode, (unsigned)orig_ret, (int)hall_st, hall_live);
            }
            return (int)hall_st;
        }
    }
    return orig_ret;
}

/* USB/HDMI 事件白名单判别（供宿主 hook_callback_direct 调用） */
static inline bool g4usb_is_usb_allowed_event(uint32_t keycode)
{
    return (keycode == G5_EVENT_INPUT_KEY_USB_JACK_ON ||
            keycode == G5_EVENT_INPUT_KEY_USB_JACK_OFF ||
            keycode == G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_ON ||
            keycode == G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_OFF ||
            keycode == G5_EVENT_INPUT_HDMI_JACK_ON ||
            keycode == G5_EVENT_INPUT_HDMI_JACK_OFF ||
            keycode == G5_PHY_KEYCODE_USB_JACK ||
            keycode == G5_PHY_KEYCODE_USB_JACK_CHARGER ||
            keycode == G5_PHY_KEYCODE_HDMI_JACK ||
            keycode == G5_RAW_PHY_KEYCODE_USB_JACK ||
            keycode == G5_RAW_PHY_KEYCODE_USB_JACK_CHARGER ||
            keycode == G5_RAW_PHY_KEYCODE_HDMI_JACK);
}

/* 回调事件过滤与转码：若为 USB/HDMI 事件则直接转发五代，返回 0 表示已接管 */
static inline int g4usb_filter_callback_event(uint32_t keycode, int32_t status)
{
    if (!g4usb_is_usb_allowed_event(keycode)) {
        return -1; /* 非 USB/HDMI 白名单事件，交由宿主继续处理 */
    }
    int norm = (status != 0) ? 1 : 0;
    uint32_t ev = keycode;
    if (keycode == G5_PHY_KEYCODE_USB_JACK || keycode == G5_RAW_PHY_KEYCODE_USB_JACK) {
        __atomic_store_n(&g_g4usb_jack_state[1], norm, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
        ev = norm ? G5_EVENT_INPUT_KEY_USB_JACK_ON : G5_EVENT_INPUT_KEY_USB_JACK_OFF;
    } else if (keycode == G5_PHY_KEYCODE_USB_JACK_CHARGER || keycode == G5_RAW_PHY_KEYCODE_USB_JACK_CHARGER) {
        __atomic_store_n(&g_g4usb_jack_state[3], norm, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
        ev = norm ? G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_ON : G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_OFF;
    } else if (keycode == G5_PHY_KEYCODE_HDMI_JACK || keycode == G5_RAW_PHY_KEYCODE_HDMI_JACK) {
        __atomic_store_n(&g_g4usb_hdmi_connected, norm, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_hdmi_seen, 1, __ATOMIC_RELEASE);
        ev = norm ? G5_EVENT_INPUT_HDMI_JACK_ON : G5_EVENT_INPUT_HDMI_JACK_OFF;
    } else if (keycode == G5_EVENT_INPUT_HDMI_JACK_ON) {
        __atomic_store_n(&g_g4usb_hdmi_connected, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_hdmi_seen, 1, __ATOMIC_RELEASE);
    } else if (keycode == G5_EVENT_INPUT_HDMI_JACK_OFF) {
        __atomic_store_n(&g_g4usb_hdmi_connected, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_hdmi_seen, 1, __ATOMIC_RELEASE);
    } else if (keycode == G5_EVENT_INPUT_KEY_USB_JACK_ON) {
        __atomic_store_n(&g_g4usb_jack_state[1], 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
    } else if (keycode == G5_EVENT_INPUT_KEY_USB_JACK_OFF) {
        __atomic_store_n(&g_g4usb_jack_state[1], 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
    } else if (keycode == G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_ON) {
        __atomic_store_n(&g_g4usb_jack_state[3], 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
    } else if (keycode == G5_EVENT_INPUT_KEY_USB_JACK_CHARGER_OFF) {
        __atomic_store_n(&g_g4usb_jack_state[3], 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
    }
    g4usb_log("hook_callback_direct 放行 USB 事件: keycode=0x%08x status=%d -> inject=0x%08x",
              keycode, (int)status, ev);
    g4usb_send_internal_event(ev);
    if (ev == G5_EVENT_INPUT_KEY_USB_JACK_ON) {
        g4usb_send_internal_event(G5_MODEL_REPROCESS_EVENT_USB_JACK_ON);
    } else if (ev == G5_EVENT_INPUT_KEY_USB_JACK_OFF) {
        g4usb_send_internal_event(G5_MODEL_REPROCESS_EVENT_USB_JACK_OFF);
    }
    return 0;
}

/* ----------------------------------------------------------------------------
 * 6. libBusPower (054C:096F) 优雅停机让权与 libUsbControl 全链路监控
 * ---------------------------------------------------------------------------- */

static inline void g4usb_stop_buspower_if_active(void)
{
    if (!g_g4usb_real_host_ready || !g_g4usb_usb_base) {
        return;
    }

    uint32_t cur_exp = g_g4usb_last_expected_mask;
    uint32_t cur_st  = g_g4usb_last_started_mask;
    void *ctrl = g_g4usb_usb_ctrl_this;
    if (ctrl) {
        cur_exp = *(const volatile uint32_t *)((uintptr_t)ctrl + 0x94u);
        cur_st  = *(const volatile uint32_t *)((uintptr_t)ctrl + 0x98u);
    }

    if (ctrl && (cur_st & 0x4u) == 0u && (cur_exp & 0x4u) == 0u) {
        g4usb_log("BusPower 未占用 Gadget (expected=0x%x started=0x%x)，无需停机让权", cur_exp, cur_st);
        return;
    }

    void *hBp = dlopen("libBusPower.so", RTLD_NOLOAD | RTLD_LAZY);
    if (!hBp) {
        g4usb_log("警告: 未在进程中找到已加载的 libBusPower.so，跳过 BusPower 停机让权");
        return;
    }

    typedef void *(*bp_get_inst_fn_t)(void);
    typedef int (*bp_stop_fn_t)(void *this_ptr);

    bp_get_inst_fn_t get_inst = (bp_get_inst_fn_t)dlsym(hBp, "_ZN8BusPower11GetInstanceEv");
    bp_stop_fn_t stop_all     = (bp_stop_fn_t)dlsym(hBp, "_ZN8BusPower20StopBusPowerFuctionsEv");
    bp_stop_fn_t stop_usb     = (bp_stop_fn_t)dlsym(hBp, "_ZN8BusPower28UsbCtrl_StopBusPowerFunctionEv");

    void *bp = get_inst ? get_inst() : NULL;
    if (!bp) {
        g4usb_log("警告: BusPower::GetInstance() 为空，无法调用 StopBusPowerFuctions");
        return;
    }

    g4usb_log("检测到 BusPower (mask=0x4, 054C:096F) 激活 (expected=0x%x started=0x%x)，触发优雅停机让权...",
              cur_exp, cur_st);

    int rc = -1;
    if (stop_all) {
        rc = stop_all(bp);
        g4usb_log("调用 BusPower::StopBusPowerFuctions(bp=%p) -> rc=%d", bp, rc);
    }
    if (rc != 0 && stop_usb) {
        rc = stop_usb(bp);
        g4usb_log("调用备用 BusPower::UsbCtrl_StopBusPowerFunction(bp=%p) -> rc=%d", bp, rc);
    }

    /* 等待 libUsbControl 异步卸载 BusPower Gadget 并归零掩码（最长 25 * 20ms = 500ms） */
    int cleared = 0;
    for (int i = 0; i < 25; i++) {
        usleep(20000);
        ctrl = g_g4usb_usb_ctrl_this;
        if (ctrl) {
            cur_exp = *(const volatile uint32_t *)((uintptr_t)ctrl + 0x94u);
            cur_st  = *(const volatile uint32_t *)((uintptr_t)ctrl + 0x98u);
            if ((cur_st & 0x4u) == 0u && cur_exp == 0u) {
                cleared = 1;
                g4usb_log("BusPower 停机完成 (第 %d 次轮询): expected=0x%x started=0x%x，等待 UDC 断开稳定 80ms",
                          i + 1, cur_exp, cur_st);
                usleep(80000);
                break;
            }
        }
    }
    if (!cleared) {
        g4usb_log("警告: 等待 BusPower 停机 500ms 超时 (expected=0x%x started=0x%x)，继续尝试启动 MSC",
                  cur_exp, cur_st);
    }
}

/* libUsbControl:chkStartGadgetOK (0x00010cc9) 仅在必要时同步，不破坏模式切换 */
typedef void (*g4usb_chk_start_gadget_fn_t)(void *usb_ctrl);
static g4usb_chk_start_gadget_fn_t g4usb_orig_chkStartGadgetOK = NULL;

static void g4usb_hook_chkStartGadgetOK(void *usb_ctrl)
{
    if (usb_ctrl) {
        g_g4usb_usb_ctrl_this = usb_ctrl;
        uint32_t expected = *(uint32_t *)((uintptr_t)usb_ctrl + 0x94u);
        uint32_t started  = *(uint32_t *)((uintptr_t)usb_ctrl + 0x98u);
        g_g4usb_last_expected_mask = expected;
        g_g4usb_last_started_mask  = started;

        if (expected != 0u && started != 0u && started != expected && (expected & 0x4u) == 0u) {
            g4usb_log("chkStartGadgetOK 告警校准: expected_mask=0x%x != started_mask=0x%x -> 同步为 expected",
                      expected, started);
            *(uint32_t *)((uintptr_t)usb_ctrl + 0x98u) = expected;
            g_g4usb_last_started_mask = expected;
        } else {
            g4usb_log("chkStartGadgetOK: expected_mask=0x%x started_mask=0x%x", expected, started);
        }
    }
    if (g4usb_orig_chkStartGadgetOK) {
        g4usb_orig_chkStartGadgetOK(usb_ctrl);
    }
}

typedef int (*g4usb_action_gadget_fn_t)(void *fsm, int ev, void *param);
static g4usb_action_gadget_fn_t g4usb_orig_actionGStartGadget    = NULL;
static g4usb_action_gadget_fn_t g4usb_orig_actionGConfigureFunc  = NULL;
static g4usb_action_gadget_fn_t g4usb_orig_actionGStopGadget     = NULL;

/* ----------------------------------------------------------------------------
 * 6.5 Creators' App USB PTP/MTP 机型上报伪装层 ("ZV-E10" -> "ZV-1M2")
 *     全部 GOT 偏移均从 ZV-E10 FW 2.03 /lib ELF .rel.plt 精确核实
 * ---------------------------------------------------------------------------- */

#define G4USB_ONDEMAND_GOT_DLOPEN          0x00011560u /* libOnDemandLoader.so GOT[dlopen] */
#define G4USB_OBJ_GOT_DLOPEN               0x013d9a44u /* libObj.so GOT[dlopen] (FW 2.03 兜底) */
#define G4USB_MWF_GOT_DLOPEN               0x00043464u /* libMWF.so GOT[dlopen] (FW 2.03 兜底) */
#define G4USB_REMOTE_GOT_PTP_PUT_STR       0x0084a250u /* libInfraRemote.so GOT[ptp_put_str] */
#define G4USB_REMOTE_GOT_MRPW_READ_BACKUP  0x0084f854u /* libInfraRemote.so GOT[MrpwDeviceManager::ReadBackup] */
#define G4USB_MTP_GOT_PTP_PUT_STR          0x00028ddcu /* libInfraMtpServer.so GOT[ptp_put_str] */
#define G4USB_MTP_GOT_READ_BACKUP          0x00028e6cu /* libInfraMtpServer.so GOT[read_backup] */
#define G4USB_PTPCTRL_GOT_BACKUP_READ      0x0001b38cu /* libInfraPtpControl.so GOT[Backup_read] */
#define G4USB_BLE_GOT_SET_ADV_DATA         0x00042394u /* libInfraBluetoothLowEnergy.so GOT[pvtCoreDmSetConfigAdvData] */
#define G4USB_BTCORE_GOT_BSA_DM_SET_CONFIG 0x00030898u /* libInfraBluetoothCore.so GOT[BSA_DmSetConfig] */
#define G4USB_BTCORE_GOT_BLE_SE_APP_REG    0x000305e0u /* libInfraBluetoothCore.so GOT[BSA_BleSeAppRegister] */
#define G4USB_BTCORE_GOT_BLE_SE_ADD_CHAR   0x0003075cu /* libInfraBluetoothCore.so GOT[BSA_BleSeAddChar] */
#define G4USB_BTCORE_GOT_START_PROC_IM     0x0003084cu /* libInfraBluetoothCore.so GOT[BTUtils_::CProcess::startProcessViaIM] */
#define G4USB_BTCORE_GOT_BLE_SE_CREATE_SVC 0x00030a48u /* libInfraBluetoothCore.so GOT[BSA_BleSeCreateService] */
#define G4USB_BTCORE_GOT_BLE_SE_SEND_RSP   0x00030ae4u /* libInfraBluetoothCore.so GOT[BSA_BleSeSendRsp] */
#define G4USB_BTCORE_GOT_BLE_SE_SEND_IND   0x00030b20u /* libInfraBluetoothCore.so GOT[BSA_BleSeSendInd] */
#define G4USB_BTCORE_GOT_BLE_SE_START_SVC  0x00030bfcu /* libInfraBluetoothCore.so GOT[BSA_BleSeStartService] */
#define G4USB_BT_GOT_BSA_MGT_CLOSE         0x0001d86cu /* libInfraBluetooth.so GOT[BSA_MgtClose] */
#define G4USB_BTCORE_GOT_STOP_PROC         0x0002a844u /* libInfraBluetoothCore.so GOT[BTUtils_::CProcess::stopProcess] */
#define G4USB_BTCORE_GOT_BSA_MGT_CLOSE     0x0002ab5cu /* libInfraBluetoothCore.so GOT[BSA_MgtClose] */
#define G4USB_BSA_CFG_STRUCT_SZ            0x2d0u
#define G4USB_BSA_CFG_OFF_MASK             0x000u
#define G4USB_BSA_CFG_OFF_NAME             0x00du
#define G4USB_BSA_CFG_OFF_ADV_LEN          0x214u
#define G4USB_BSA_CFG_OFF_ADV_VAL          0x216u
#define G4USB_BSA_CFG_OFF_IS_SCAN_RSP      0x283u
#define G4USB_BSA_SE_REG_OFF_CBACK         0x018u
#define G4USB_BT_DEBUG_SD_FLAG             "/mnt/sd/ASTRA/cfg/bt_debug"
#define G4USB_BKID_MODEL_NAME              0x003e0005u
#define G4USB_SPOOF_MODEL_SRC              "ZV-E10"
#define G4USB_SPOOF_MODEL_DST              "ZV-1M2"

typedef uint8_t *(*g4usb_ptp_put_str_fn_t)(uint8_t *dst, const char *src);
typedef int      (*g4usb_read_backup3_fn_t)(unsigned long backup_id, void *buf, int max_len);
typedef int      (*g4usb_backup_read2_fn_t)(unsigned long backup_id, void *buf);
typedef int      (*g4usb_ble_set_adv_fn_t)(void *this_ptr, uint8_t *data, uint8_t len, bool is_scan_rsp);
typedef void     (*g4usb_ble_set_pairing_fn_t)(void *this_ptr, bool enable);
typedef int      (*g4usb_bsa_dm_set_config_fn_t)(void *p_config);
typedef void     (*g4usb_ble_se_cback_fn_t)(int event, void *p_data);
typedef int      (*g4usb_ble_se_app_reg_fn_t)(void *p_req);
typedef int      (*g4usb_ble_se_send_rsp_fn_t)(void *p_req);
typedef int      (*g4usb_ble_se_create_svc_fn_t)(void *p_req);
typedef int      (*g4usb_ble_se_add_char_fn_t)(void *p_req);
typedef int      (*g4usb_ble_se_start_svc_fn_t)(void *p_req);
typedef int      (*g4usb_ble_se_init_fn_t)(void *p_req);
typedef int      (*g4usb_bt_start_proc_im_fn_t)(void *this_ptr, uint16_t proc_id);
typedef int      (*g4usb_bt_stop_proc_fn_t)(void *this_ptr, int pid, const char *name);
typedef int      (*g4usb_bsa_mgt_close_fn_t)(void *p_req);
typedef void     (*g4usb_ptp_got_hook_cb_t)(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label);

static pthread_mutex_t        g_g4usb_ptp_spoof_mu       = PTHREAD_MUTEX_INITIALIZER;
static int                    g_g4usb_usb_spoof_zv1m2    = 1;
static int                    g_g4usb_ble_spoof_u0       = 1;
static int                    g_g4usb_bt_debug           = 0;
static int                    g_g4usb_ptp_ondemand_hooked = 0;
static int                    g_g4usb_ptp_obj_dlopen_hooked = 0;
static int                    g_g4usb_ptp_mwf_dlopen_hooked = 0;
static int                    g_g4usb_ptp_remote_hooked   = 0;
static int                    g_g4usb_ptp_mtp_hooked      = 0;
static int                    g_g4usb_ptp_ptpctrl_hooked  = 0;
static uintptr_t              g_g4usb_ptp_remote_base     = 0u;
static uintptr_t              g_g4usb_ptp_mtp_base        = 0u;
static uintptr_t              g_g4usb_ptp_ptpctrl_base    = 0u;
static int                    g_g4usb_ble_adv_hooked      = 0;
static int                    g_g4usb_ble_btcore_hooked   = 0;
static int                    g_g4usb_bt_hooked           = 0;
static uintptr_t              g_g4usb_ble_adv_base        = 0u;
static uintptr_t              g_g4usb_ble_btcore_base     = 0u;
static uintptr_t              g_g4usb_bt_base             = 0u;
static volatile uint32_t      g_g4usb_ptp_spoof_logs     = 0u;
static volatile uint32_t      g_g4usb_ble_spoof_logs     = 0u;
static volatile uint32_t      g_g4usb_ble_pass_logs      = 0u;
static volatile uint32_t      g_g4usb_ble_scan_spoof_logs = 0u;
static volatile uint32_t      g_g4usb_ble_wait_logs      = 0u;
static volatile uint32_t      g_g4usb_ble_bsa_spoof_logs = 0u;
static volatile uint32_t      g_g4usb_ble_bsa_scan_logs  = 0u;
static volatile uint32_t      g_g4usb_ble_bsa_pass_logs  = 0u;
static volatile uint32_t      g_g4usb_ble_se_evt_logs    = 0u;
static volatile uint32_t      g_g4usb_ble_se_rsp_logs    = 0u;

static g4usb_ptp_put_str_fn_t g4usb_orig_ptp_put_str     = NULL;
static g4usb_read_backup3_fn_t g4usb_orig_mrpw_read_backup = NULL;
static g4usb_read_backup3_fn_t g4usb_orig_mtp_read_backup  = NULL;
static g4usb_backup_read2_fn_t g4usb_orig_ptpctrl_backup_read = NULL;
static g4usb_ble_set_adv_fn_t  g4usb_orig_ble_set_adv_data = NULL;
static g4usb_ble_set_pairing_fn_t g4usb_ble_set_pairing_enable = NULL;
static g4usb_bsa_dm_set_config_fn_t g4usb_orig_bsa_dm_set_config = NULL;
static g4usb_ble_se_cback_fn_t g4usb_orig_ble_se_cback    = NULL;
static g4usb_ble_se_app_reg_fn_t g4usb_orig_ble_se_app_reg = NULL;
static g4usb_ble_se_send_rsp_fn_t g4usb_orig_ble_se_send_rsp = NULL;
static g4usb_ble_se_send_rsp_fn_t g4usb_orig_ble_se_send_ind = NULL;
static g4usb_ble_se_create_svc_fn_t g4usb_orig_ble_se_create_svc = NULL;
static g4usb_ble_se_add_char_fn_t g4usb_orig_ble_se_add_char = NULL;
static g4usb_ble_se_start_svc_fn_t g4usb_orig_ble_se_start_svc = NULL;
static g4usb_ble_se_init_fn_t    g4usb_orig_ble_se_add_char_init = NULL;
static g4usb_ble_se_init_fn_t    g4usb_orig_ble_se_send_rsp_init = NULL;
static g4usb_ble_se_init_fn_t    g4usb_orig_ble_se_send_ind_init = NULL;

typedef struct {
    uint8_t  server_if;
    uint16_t kind;       /* 0xCC00 or 0xEE00 */
} g4ble_svc_create_item_t;

typedef struct {
    uint8_t  server_if;
    uint16_t service_id;
    uint16_t kind;       /* 0xCC00 or 0xEE00 */
    uint8_t  injected;
} g4ble_g5_svc_t;

typedef struct {
    uint16_t service_id;
    uint16_t uuid_tag;
    uint8_t  is_descr;
} g4ble_inj_item_t;

typedef struct {
    uint8_t  valid;
    uint8_t  server_if;
    uint16_t service_id;
    uint16_t attr_id;
    uint16_t uuid_tag;
} g4ble_g5_handle_t;

static pthread_mutex_t   g_g4ble_g5_mu = PTHREAD_MUTEX_INITIALIZER;
static g4ble_svc_create_item_t g_g4ble_svc_create_q[8];
static uint32_t          g_g4ble_svc_create_head = 0u;
static uint32_t          g_g4ble_svc_create_cnt  = 0u;
static g4ble_g5_svc_t    g_g4ble_g5_svcs[4];
static g4ble_inj_item_t  g_g4ble_inj_q[32];
static uint32_t          g_g4ble_inj_head = 0u;
static uint32_t          g_g4ble_inj_cnt  = 0u;
static g4ble_g5_handle_t g_g4ble_g5_handles[24];
static uint8_t           g_g4ble_cccd_cc09[2] = { 0u, 0u };
static uint8_t           g_g4ble_cccd_ee03[2] = { 0u, 0u };
static uint16_t          g_g4ble_ee01_native_attr = 0u;
static uint16_t          g_g4ble_ee03_attr        = 0u;
static uint16_t          g_g4ble_cc00_conn_id     = 0u;
static uint16_t          g_g4ble_ee00_conn_id     = 0u;
static uint8_t           g_g4ble_pair_handle[8]   = { 0u };
static uint8_t           g_g4ble_pair_handle_valid = 0u;
static g4usb_bt_start_proc_im_fn_t g4usb_orig_bt_start_proc_im = NULL;
static g4usb_bt_stop_proc_fn_t     g4usb_orig_bt_stop_proc     = NULL;
static g4usb_bsa_mgt_close_fn_t    g4usb_orig_bsa_mgt_close    = NULL;
static g4usb_ptp_got_hook_cb_t g4usb_ptp_got_hook_cb     = NULL;

static inline void g4usb_set_usb_spoof_zv1m2(int enabled)
{
    __atomic_store_n(&g_g4usb_usb_spoof_zv1m2, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

static inline int g4usb_get_usb_spoof_zv1m2(void)
{
    return (__atomic_load_n(&g_g4usb_usb_spoof_zv1m2, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static inline void g4usb_set_ble_spoof_u0(int enabled)
{
    __atomic_store_n(&g_g4usb_ble_spoof_u0, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

static inline int g4usb_get_ble_spoof_u0(void)
{
    return (__atomic_load_n(&g_g4usb_ble_spoof_u0, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static inline void g4usb_set_bt_debug(int enabled)
{
    __atomic_store_n(&g_g4usb_bt_debug, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

static inline int g4usb_get_bt_debug(void)
{
    return (__atomic_load_n(&g_g4usb_bt_debug, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static inline void g4usb_reset_ptp_spoof_for_test(void)
{
    pthread_mutex_lock(&g_g4usb_ptp_spoof_mu);
    g_g4usb_ptp_ondemand_hooked = 0;
    g_g4usb_ptp_obj_dlopen_hooked = 0;
    g_g4usb_ptp_mwf_dlopen_hooked = 0;
    g_g4usb_ptp_remote_hooked = 0;
    g_g4usb_ptp_mtp_hooked = 0;
    g_g4usb_ptp_ptpctrl_hooked = 0;
    g_g4usb_ptp_remote_base = 0u;
    g_g4usb_ptp_mtp_base = 0u;
    g_g4usb_ptp_ptpctrl_base = 0u;
    g_g4usb_ble_adv_hooked = 0;
    g_g4usb_ble_btcore_hooked = 0;
    g_g4usb_bt_hooked = 0;
    g_g4usb_ble_adv_base = 0u;
    g_g4usb_ble_btcore_base = 0u;
    g_g4usb_bt_base = 0u;
    g4usb_orig_ptp_put_str = NULL;
    g4usb_orig_mrpw_read_backup = NULL;
    g4usb_orig_mtp_read_backup = NULL;
    g4usb_orig_ptpctrl_backup_read = NULL;
    g4usb_orig_ble_set_adv_data = NULL;
    g4usb_ble_set_pairing_enable = NULL;
    g4usb_orig_bsa_dm_set_config = NULL;
    g4usb_orig_ble_se_cback = NULL;
    g4usb_orig_ble_se_app_reg = NULL;
    g4usb_orig_ble_se_send_rsp = NULL;
    g4usb_orig_ble_se_send_ind = NULL;
    g4usb_orig_ble_se_create_svc = NULL;
    g4usb_orig_ble_se_add_char = NULL;
    g4usb_orig_ble_se_start_svc = NULL;
    g4usb_orig_ble_se_add_char_init = NULL;
    g4usb_orig_ble_se_send_rsp_init = NULL;
    g4usb_orig_ble_se_send_ind_init = NULL;
    pthread_mutex_lock(&g_g4ble_g5_mu);
    memset(g_g4ble_svc_create_q, 0, sizeof(g_g4ble_svc_create_q));
    g_g4ble_svc_create_head = 0u;
    g_g4ble_svc_create_cnt = 0u;
    memset(g_g4ble_g5_svcs, 0, sizeof(g_g4ble_g5_svcs));
    memset(g_g4ble_inj_q, 0, sizeof(g_g4ble_inj_q));
    g_g4ble_inj_head = 0u;
    g_g4ble_inj_cnt = 0u;
    memset(g_g4ble_g5_handles, 0, sizeof(g_g4ble_g5_handles));
    g_g4ble_cccd_cc09[0] = 0u; g_g4ble_cccd_cc09[1] = 0u;
    g_g4ble_cccd_ee03[0] = 0u; g_g4ble_cccd_ee03[1] = 0u;
    g_g4ble_ee01_native_attr = 0u;
    g_g4ble_ee03_attr = 0u;
    g_g4ble_cc00_conn_id = 0u;
    g_g4ble_ee00_conn_id = 0u;
    memset(g_g4ble_pair_handle, 0, sizeof(g_g4ble_pair_handle));
    g_g4ble_pair_handle_valid = 0u;
    pthread_mutex_unlock(&g_g4ble_g5_mu);
    g4usb_orig_bt_start_proc_im = NULL;
    g4usb_orig_bt_stop_proc = NULL;
    g4usb_orig_bsa_mgt_close = NULL;
    g4usb_ptp_got_hook_cb = NULL;
    pthread_mutex_unlock(&g_g4usb_ptp_spoof_mu);
    __atomic_store_n(&g_g4usb_usb_spoof_zv1m2, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_spoof_u0, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_bt_debug, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ptp_spoof_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_spoof_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_pass_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_scan_spoof_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_wait_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_bsa_spoof_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_bsa_scan_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_bsa_pass_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_se_evt_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_ble_se_rsp_logs, 0u, __ATOMIC_RELEASE);
}

static uint8_t *g4usb_hook_ptp_put_str(uint8_t *dst, const char *src)
{
    const char *use_src = src;
    if (g4usb_get_usb_spoof_zv1m2() && src != NULL && strcmp(src, G4USB_SPOOF_MODEL_SRC) == 0) {
        use_src = G4USB_SPOOF_MODEL_DST;
        uint32_t c = __atomic_add_fetch(&g_g4usb_ptp_spoof_logs, 1u, __ATOMIC_RELAXED);
        if (c <= 20u || (c % 50u) == 0u) {
            logf_("G4USB_PTP_SPOOF: ptp_put_str 'ZV-E10' -> 'ZV-1M2' (#%u)", c);
        }
    }
    return g4usb_orig_ptp_put_str ? g4usb_orig_ptp_put_str(dst, use_src) : dst;
}

static int g4usb_hook_mrpw_read_backup(unsigned long backup_id, void *buf, int max_len)
{
    if (g4usb_get_usb_spoof_zv1m2() && backup_id == (unsigned long)G4USB_BKID_MODEL_NAME &&
        buf != NULL && max_len >= 7) {
        memcpy(buf, G4USB_SPOOF_MODEL_DST, 7u);
        uint32_t c = __atomic_add_fetch(&g_g4usb_ptp_spoof_logs, 1u, __ATOMIC_RELAXED);
        if (c <= 20u || (c % 50u) == 0u) {
            logf_("G4USB_PTP_SPOOF: MrpwDeviceManager::ReadBackup(0x003e0005) -> 'ZV-1M2' (#%u)", c);
        }
        return 0;
    }
    return g4usb_orig_mrpw_read_backup ? g4usb_orig_mrpw_read_backup(backup_id, buf, max_len) : -1;
}

static int g4usb_hook_mtp_read_backup(unsigned long backup_id, void *buf, int max_len)
{
    if (g4usb_get_usb_spoof_zv1m2() && backup_id == (unsigned long)G4USB_BKID_MODEL_NAME &&
        buf != NULL && max_len >= 7) {
        memcpy(buf, G4USB_SPOOF_MODEL_DST, 7u);
        uint32_t c = __atomic_add_fetch(&g_g4usb_ptp_spoof_logs, 1u, __ATOMIC_RELAXED);
        if (c <= 20u || (c % 50u) == 0u) {
            logf_("G4USB_PTP_SPOOF: mtp::read_backup(0x003e0005) -> 'ZV-1M2' (#%u)", c);
        }
        return 0;
    }
    return g4usb_orig_mtp_read_backup ? g4usb_orig_mtp_read_backup(backup_id, buf, max_len) : -1;
}

static int g4usb_hook_ptpctrl_backup_read(unsigned long backup_id, void *buf)
{
    int rc = g4usb_orig_ptpctrl_backup_read ? g4usb_orig_ptpctrl_backup_read(backup_id, buf) : -1;
    if ((rc == 0 || rc >= 7) && g4usb_get_usb_spoof_zv1m2() && backup_id == (unsigned long)G4USB_BKID_MODEL_NAME &&
        buf != NULL && memcmp(buf, G4USB_SPOOF_MODEL_SRC, 7u) == 0) {
        memcpy(buf, G4USB_SPOOF_MODEL_DST, 7u);
        uint32_t c = __atomic_add_fetch(&g_g4usb_ptp_spoof_logs, 1u, __ATOMIC_RELAXED);
        if (c <= 20u || (c % 50u) == 0u) {
            logf_("G4USB_PTP_SPOOF: PtpControl::Backup_read(0x003e0005) -> 'ZV-1M2' (#%u)", c);
        }
    }
    return rc;
}

static inline void g4usb_fmt_hex(const uint8_t *buf, size_t len, char *out, size_t out_sz)
{
    static const char k_hex[] = "0123456789abcdef";
    if (out == NULL || out_sz == 0u) {
        return;
    }
    if (buf == NULL || len == 0u) {
        out[0] = '\0';
        return;
    }
    size_t max_bytes = (len > 31u) ? 31u : len;
    size_t pos = 0u;
    for (size_t i = 0u; i < max_bytes && pos + 3u < out_sz; i++) {
        uint8_t b = buf[i];
        out[pos++] = k_hex[(b >> 4) & 0x0fu];
        out[pos++] = k_hex[b & 0x0fu];
    }
    out[pos] = '\0';
}

static inline int g4usb_rewrite_sony_ble_adv_payload(
    const uint8_t *data,
    uint8_t len,
    uint8_t out_buf[32],
    uint8_t *out_len,
    uint8_t *out_orig_m0,
    uint8_t *out_orig_m1,
    int     *out_found_tag2,
    uint8_t *out_orig_tag2,
    uint8_t *out_new_tag2)
{
    if (data == NULL || len < 8u || len > 31u ||
        data[0] != 0x2du || data[1] != 0x01u || data[2] != 0x03u || data[3] != 0x00u) {
        return 0;
    }
    memset(out_buf, 0, 32u);
    memcpy(out_buf, data, (size_t)len);
    uint8_t new_len = len;
    uint8_t orig_m0 = out_buf[6];
    uint8_t orig_m1 = out_buf[7];
    out_buf[6] = (uint8_t)'U';
    out_buf[7] = (uint8_t)'0';

    int found_tag2 = 0;
    uint8_t orig_tag2 = 0u;
    uint8_t new_tag2 = 0u;
    size_t i = 8u;
    while (i < (size_t)len) {
        uint8_t hdr = out_buf[i];
        if (hdr == 0u) {
            break;
        }
        uint8_t tag = (uint8_t)(hdr & 0x0fu);
        uint8_t tlen = (uint8_t)((hdr >> 4) & 0x0fu);
        if (tlen == 0u || i + 1u + (size_t)tlen > (size_t)len) {
            break;
        }
        if (tag == 2u) {
            orig_tag2 = out_buf[i + 1u];
            /* 仅补齐 PairingSupported (0x80)，保留相机原生 PairingEnabled (0x40) 状态以免配对完成后锁死广播 */
            out_buf[i + 1u] = (uint8_t)(orig_tag2 | 0x80u);
            new_tag2 = out_buf[i + 1u];
            found_tag2 = 1;
            break;
        }
        i += (size_t)(1u + tlen);
    }
    if (!found_tag2 && i + 3u <= 22u) {
        out_buf[i] = 0x22u;
        out_buf[i + 1u] = 0x80u;
        out_buf[i + 2u] = 0x00u;
        new_tag2 = 0x80u;
        if (i + 3u > (size_t)new_len) {
            new_len = (uint8_t)(i + 3u);
        }
    }
    if (out_len)        *out_len = new_len;
    if (out_orig_m0)    *out_orig_m0 = orig_m0;
    if (out_orig_m1)    *out_orig_m1 = orig_m1;
    if (out_found_tag2) *out_found_tag2 = found_tag2;
    if (out_orig_tag2)  *out_orig_tag2 = orig_tag2;
    if (out_new_tag2)   *out_new_tag2 = new_tag2;
    return 1;
}

static inline int g4usb_rewrite_sony_ble_scan_rsp(const uint8_t *data, uint8_t len, uint8_t out_buf[32])
{
    if (data == NULL || len < 6u || len > 31u) {
        return 0;
    }
    if (memcmp(data, G4USB_SPOOF_MODEL_SRC, 6u) != 0 || (len > 6u && data[6] != 0u)) {
        return 0;
    }
    memset(out_buf, 0, 32u);
    memcpy(out_buf, data, (size_t)len);
    memcpy(out_buf, G4USB_SPOOF_MODEL_DST, 6u);
    return 1;
}

static int g4usb_hook_ble_set_adv_data(void *this_ptr, uint8_t *data, uint8_t len, bool is_scan_rsp)
{
    uint8_t buf[32];
    uint8_t new_len = len;
    uint8_t orig_m0 = 0u, orig_m1 = 0u, orig_tag2 = 0u, new_tag2 = 0u;
    int found_tag2 = 0;
    if (g4usb_get_ble_spoof_u0() && is_scan_rsp &&
        g4usb_rewrite_sony_ble_scan_rsp(data, len, buf) != 0) {
        int ret = g4usb_orig_ble_set_adv_data ? g4usb_orig_ble_set_adv_data(this_ptr, buf, len, true) : 0;
        uint32_t sc = __atomic_add_fetch(&g_g4usb_ble_scan_spoof_logs, 1u, __ATOMIC_RELAXED);
        if (sc <= 16u || ret != 0) {
            logf_("G4BLE_SCAN_RSP_SPOOF: len=%u 'ZV-E10'->'ZV-1M2' ret=%d (#%u)", (unsigned)len, ret, sc);
        }
        return ret;
    }
    if (g4usb_get_ble_spoof_u0() && !is_scan_rsp &&
        g4usb_rewrite_sony_ble_adv_payload(data, len, buf, &new_len,
                                           &orig_m0, &orig_m1,
                                           &found_tag2, &orig_tag2, &new_tag2) != 0) {
        int ret = g4usb_orig_ble_set_adv_data ? g4usb_orig_ble_set_adv_data(this_ptr, buf, new_len, false) : 0;
        uint32_t c = __atomic_add_fetch(&g_g4usb_ble_spoof_logs, 1u, __ATOMIC_RELAXED);
        if (c <= 20u || (c % 50u) == 0u || ret != 0) {
            char raw_hex[64], out_hex[64];
            g4usb_fmt_hex(data, (size_t)len, raw_hex, sizeof(raw_hex));
            g4usb_fmt_hex(buf, (size_t)new_len, out_hex, sizeof(out_hex));
            logf_("G4BLE_ADV_SPOOF: len=%u->%u model=%02x%02x->U0 tag2=%d(0x%02x->0x%02x) pair_en=0 ret=%d raw=[%s] out=[%s] (#%u)",
                  (unsigned)len, (unsigned)new_len, (unsigned)orig_m0, (unsigned)orig_m1,
                  found_tag2, (unsigned)orig_tag2, (unsigned)new_tag2, ret, raw_hex, out_hex, c);
        }
        return ret;
    }
    int spoof_en = g4usb_get_ble_spoof_u0();
    int ret = g4usb_orig_ble_set_adv_data ? g4usb_orig_ble_set_adv_data(this_ptr, data, len, is_scan_rsp) : 0;
    uint32_t pc = __atomic_add_fetch(&g_g4usb_ble_pass_logs, 1u, __ATOMIC_RELAXED);
    if (pc <= 16u || (pc % 100u) == 0u || ret != 0) {
        char raw_hex[64];
        g4usb_fmt_hex(data, (size_t)len, raw_hex, sizeof(raw_hex));
        logf_("G4BLE_ADV_PASS: spoof_en=%d scan_rsp=%d len=%u ret=%d raw=[%s] (#%u)",
              spoof_en, is_scan_rsp ? 1 : 0, (unsigned)len, ret, raw_hex, pc);
    }
    return ret;
}

static int g4usb_hook_ble_bsa_set_config(void *p_config)
{
    if (p_config == NULL) {
        return g4usb_orig_bsa_dm_set_config ? g4usb_orig_bsa_dm_set_config(NULL) : 0;
    }
    const uint8_t *cfg = (const uint8_t *)p_config;
    uint32_t cfg_mask = 0u;
    memcpy(&cfg_mask, cfg + G4USB_BSA_CFG_OFF_MASK, sizeof(cfg_mask));
    uint8_t adv_len = cfg[G4USB_BSA_CFG_OFF_ADV_LEN];
    uint8_t is_scan = cfg[G4USB_BSA_CFG_OFF_IS_SCAN_RSP];
    const uint8_t *adv_val = cfg + G4USB_BSA_CFG_OFF_ADV_VAL;

    uint8_t buf[32];
    uint8_t new_len = adv_len;
    uint8_t orig_m0 = 0u, orig_m1 = 0u, orig_tag2 = 0u, new_tag2 = 0u;
    int found_tag2 = 0;

    if (g4usb_get_ble_spoof_u0() && is_scan != 0u &&
        (cfg_mask & 0x00000004u) != 0u &&
        memcmp(cfg + G4USB_BSA_CFG_OFF_NAME, G4USB_SPOOF_MODEL_SRC, 6u) == 0 &&
        cfg[G4USB_BSA_CFG_OFF_NAME + 6u] == 0u) {
        uint8_t cfg_copy[G4USB_BSA_CFG_STRUCT_SZ];
        memcpy(cfg_copy, cfg, G4USB_BSA_CFG_STRUCT_SZ);
        memcpy(cfg_copy + G4USB_BSA_CFG_OFF_NAME, G4USB_SPOOF_MODEL_DST, 6u);
        int ret = g4usb_orig_bsa_dm_set_config ? g4usb_orig_bsa_dm_set_config(cfg_copy) : 0;
        uint32_t sc = __atomic_add_fetch(&g_g4usb_ble_bsa_scan_logs, 1u, __ATOMIC_RELAXED);
        if (sc <= 16u || ret != 0) {
            logf_("G4BLE_BSA_SCAN_SPOOF: mask=0x%x 'ZV-E10'->'ZV-1M2' ret=%d (#%u)", (unsigned)cfg_mask, ret, sc);
        }
        return ret;
    }

    if (g4usb_get_ble_spoof_u0() && is_scan == 0u &&
        (cfg_mask & 0x00008000u) != 0u && adv_len >= 8u && adv_len <= 31u &&
        g4usb_rewrite_sony_ble_adv_payload(adv_val, adv_len, buf, &new_len,
                                           &orig_m0, &orig_m1,
                                           &found_tag2, &orig_tag2, &new_tag2) != 0) {
        uint8_t cfg_copy[G4USB_BSA_CFG_STRUCT_SZ];
        memcpy(cfg_copy, cfg, G4USB_BSA_CFG_STRUCT_SZ);
        cfg_copy[G4USB_BSA_CFG_OFF_ADV_LEN] = new_len;
        memset(cfg_copy + G4USB_BSA_CFG_OFF_ADV_VAL, 0, 31u);
        memcpy(cfg_copy + G4USB_BSA_CFG_OFF_ADV_VAL, buf, (size_t)new_len);

        int ret = g4usb_orig_bsa_dm_set_config ? g4usb_orig_bsa_dm_set_config(cfg_copy) : 0;
        uint32_t c = __atomic_add_fetch(&g_g4usb_ble_bsa_spoof_logs, 1u, __ATOMIC_RELAXED);
        if (c <= 20u || (c % 50u) == 0u || ret != 0) {
            char raw_hex[64], out_hex[64];
            g4usb_fmt_hex(adv_val, (size_t)adv_len, raw_hex, sizeof(raw_hex));
            g4usb_fmt_hex(buf, (size_t)new_len, out_hex, sizeof(out_hex));
            logf_("G4BLE_BSA_SPOOF: mask=0x%x len=%u->%u model=%02x%02x->U0 tag2=%d(0x%02x->0x%02x) ret=%d raw=[%s] out=[%s] (#%u)",
                  (unsigned)cfg_mask, (unsigned)adv_len, (unsigned)new_len,
                  (unsigned)orig_m0, (unsigned)orig_m1, found_tag2,
                  (unsigned)orig_tag2, (unsigned)new_tag2, ret, raw_hex, out_hex, c);
        }
        return ret;
    }

    int spoof_en = g4usb_get_ble_spoof_u0();
    int ret = g4usb_orig_bsa_dm_set_config ? g4usb_orig_bsa_dm_set_config(p_config) : 0;
    uint32_t pc = __atomic_add_fetch(&g_g4usb_ble_bsa_pass_logs, 1u, __ATOMIC_RELAXED);
    /* Collect transport context without retrying a failed request or masking errors. */
    if (ret != 0 && cfg_mask == 0x31086u) {
        logf_("G4BLE_CONFIG_FAIL: mask=0x%x ret=%d usb_expected=%x usb_started=%x caller=%p",
              (unsigned)cfg_mask, ret, (unsigned)g_g4usb_last_expected_mask,
              (unsigned)g_g4usb_last_started_mask, __builtin_return_address(0));
    }
    if (pc <= 16u || (pc % 100u) == 0u || ret != 0) {
        logf_("G4BLE_BSA_PASS: spoof_en=%d mask=0x%x scan=%u len=%u ret=%d (#%u)",
              spoof_en, (unsigned)cfg_mask, (unsigned)is_scan, (unsigned)adv_len, ret, pc);
    }
    return ret;
}

static inline uint16_t g4usb_ble_g5_match_svc_uuid(const uint8_t *uu, uint16_t len)
{
    /* 四代 libInfraBluetoothLowEnergy.so 真实 128-bit 服务 UUID (0x374c3 / 0x374e4):
     *   DICameraDeviceControlService: 8000CC00-CC00-FFFF-FFFF-FFFFFFFFFFFF
     *   DIPairingService:             8000EE00-EE00-FFFF-FFFF-FFFFFFFFFFFF
     * ChangeUUIDToStructure (0x2b050) 倒序写入 tBT_UUID.uu.uuid128[0..15] (LE)；
     * 同时兼容 BE 及历史 ff00 变体，防止服务漏匹配导致 Gen5 GATT 特征未注入。 */
    static const uint8_t k_cc00_real_be[16] = {
        0x80u, 0x00u, 0xccu, 0x00u, 0xccu, 0x00u, 0xffu, 0xffu,
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
    };
    static const uint8_t k_ee00_real_be[16] = {
        0x80u, 0x00u, 0xeeu, 0x00u, 0xeeu, 0x00u, 0xffu, 0xffu,
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
    };
    static const uint8_t k_cc00_real_le[16] = {
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
        0xffu, 0xffu, 0x00u, 0xccu, 0x00u, 0xccu, 0x00u, 0x80u
    };
    static const uint8_t k_ee00_real_le[16] = {
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
        0xffu, 0xffu, 0x00u, 0xeeu, 0x00u, 0xeeu, 0x00u, 0x80u
    };
    static const uint8_t k_cc00_be[16] = {
        0x80u, 0x00u, 0xccu, 0x00u, 0xffu, 0x00u, 0xffu, 0xffu,
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
    };
    static const uint8_t k_ee00_be[16] = {
        0x80u, 0x00u, 0xeeu, 0x00u, 0xffu, 0x00u, 0xffu, 0xffu,
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
    };
    static const uint8_t k_cc00_le[16] = {
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
        0xffu, 0xffu, 0x00u, 0xffu, 0x00u, 0xccu, 0x00u, 0x80u
    };
    static const uint8_t k_ee00_le[16] = {
        0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
        0xffu, 0xffu, 0x00u, 0xffu, 0x00u, 0xeeu, 0x00u, 0x80u
    };
    if (!uu || len != 16u) {
        return 0u;
    }
    if (memcmp(uu, k_cc00_real_le, 16u) == 0 || memcmp(uu, k_cc00_real_be, 16u) == 0 ||
        memcmp(uu, k_cc00_be, 16u) == 0 || memcmp(uu, k_cc00_le, 16u) == 0) {
        return 0xcc00u;
    }
    if (memcmp(uu, k_ee00_real_le, 16u) == 0 || memcmp(uu, k_ee00_real_be, 16u) == 0 ||
        memcmp(uu, k_ee00_be, 16u) == 0 || memcmp(uu, k_ee00_le, 16u) == 0) {
        return 0xee00u;
    }
    return 0u;
}

static inline void g4usb_ble_g5_set_pair_handle_judge_info(const uint8_t *h8)
{
    if (!h8) {
        return;
    }
    pthread_mutex_lock(&g_g4ble_g5_mu);
    memcpy(g_g4ble_pair_handle, h8, 8u);
    g_g4ble_pair_handle_valid = 1u;
    pthread_mutex_unlock(&g_g4ble_g5_mu);
}

static inline uint16_t g4usb_ble_g5_build_read_payload(uint16_t uuid_tag, uint8_t *out, uint16_t max_len)
{
    static const uint8_t k_cc0a[] = { '2', '.', '0', '0' };
    static const uint8_t k_cc0b[] = { 'Z', 'V', '-', '1', 'M', '2' };
    static const uint8_t k_cc0d[] = { 0x01u, 0x00u, 0x10u };
    static const uint8_t k_cc09[] = { 0x01u, 0x01u, 0x01u, 0x00u };
    static const uint8_t k_cca2[16] = {
        0x5au, 0x56u, 0x31u, 0x4du, 0x32u, 0x2du, 0x41u, 0x53u,
        0x54u, 0x52u, 0x41u, 0x2du, 0x00u, 0x01u, 0x02u, 0x03u
    };
    static const uint8_t k_ccab[] = { 0x01u, 0x00u, 0x01u, 0x00u };
    static const uint8_t k_zero2[] = { 0x00u, 0x00u };
    static const char k_hex[] = "0123456789abcdef";

    if (!out || max_len == 0u) {
        return 0u;
    }
    if (uuid_tag == 0xee04u) {
        uint8_t h_copy[8];
        uint8_t h_valid = 0u;
        pthread_mutex_lock(&g_g4ble_g5_mu);
        h_valid = g_g4ble_pair_handle_valid;
        if (h_valid != 0u) {
            memcpy(h_copy, g_g4ble_pair_handle, sizeof(h_copy));
        }
        pthread_mutex_unlock(&g_g4ble_g5_mu);
        if (h_valid != 0u) {
            uint16_t hn = (max_len < 8u) ? max_len : 8u;
            memcpy(out, h_copy, hn);
            return hn;
        }
    }
    const uint8_t *src = NULL;
    uint16_t n = 0u;
    switch (uuid_tag) {
    case 0xcc0au: src = k_cc0a;  n = (uint16_t)sizeof(k_cc0a);  break;
    case 0xcc0bu: src = k_cc0b;  n = (uint16_t)sizeof(k_cc0b);  break;
    case 0xcc0du: src = k_cc0d;  n = (uint16_t)sizeof(k_cc0d);  break;
    case 0xcc09u: src = k_cc09;  n = (uint16_t)sizeof(k_cc09);  break;
    case 0xcca2u: src = k_cca2;  n = (uint16_t)sizeof(k_cca2);  break;
    case 0xccabu: src = k_ccab;  n = (uint16_t)sizeof(k_ccab);  break;
    case 0xcc99u:
    case 0xee39u:
    case 0xee03u:
    case 0xee04u: src = k_zero2; n = (uint16_t)sizeof(k_zero2); break;
    case 0xcca7u: {
        uint16_t total = (max_len < 66u) ? max_len : 66u;
        out[0] = 0x00u;
        if (total > 1u) {
            out[1] = 0x00u;
        }
        for (uint16_t i = 2u; i < total; i++) {
            out[i] = (uint8_t)k_hex[(i - 2u) & 0x0fu];
        }
        return total;
    }
    default:
        return 0u;
    }
    if (n > max_len) {
        n = max_len;
    }
    memcpy(out, src, n);
    return n;
}

static void g4usb_ble_g5_send_rsp(uint16_t conn_id, uint16_t trans_id, uint16_t handle,
                                  uint16_t offset, const uint8_t *val, uint16_t len)
{
    if (!g4usb_orig_ble_se_send_rsp) {
        return;
    }
    uint8_t rsp[0x266];
    if (g4usb_orig_ble_se_send_rsp_init) {
        (void)g4usb_orig_ble_se_send_rsp_init(rsp);
    } else {
        memset(rsp, 0, sizeof(rsp));
    }
    uint16_t send_len = 0u;
    if (val != NULL && offset < len) {
        send_len = (uint16_t)(len - offset);
        if (send_len > 0x258u) {
            send_len = 0x258u;
        }
        memcpy(rsp + 0x0du, val + offset, send_len);
    }
    uint8_t status = 0u;
    uint8_t auth_req = 0u;
    memcpy(rsp + 0x00u, &conn_id, sizeof(conn_id));
    memcpy(rsp + 0x02u, &trans_id, sizeof(trans_id));
    memcpy(rsp + 0x04u, &status, sizeof(status));
    memcpy(rsp + 0x06u, &handle, sizeof(handle));
    memcpy(rsp + 0x08u, &offset, sizeof(offset));
    memcpy(rsp + 0x0au, &send_len, sizeof(send_len));
    memcpy(rsp + 0x0cu, &auth_req, sizeof(auth_req));
    (void)g4usb_orig_ble_se_send_rsp(rsp);
}

static void g4usb_ble_g5_add_one(uint16_t service_id, uint8_t is_descr,
                                 uint16_t uuid16, uint16_t uuid_tag,
                                 uint16_t perm, uint8_t prop)
{
    if (!g4usb_orig_ble_se_add_char) {
        return;
    }
    pthread_mutex_lock(&g_g4ble_g5_mu);
    if (g_g4ble_inj_cnt >= 32u) {
        pthread_mutex_unlock(&g_g4ble_g5_mu);
        return;
    }
    uint32_t tail = (g_g4ble_inj_head + g_g4ble_inj_cnt) % 32u;
    g_g4ble_inj_q[tail].service_id = service_id;
    g_g4ble_inj_q[tail].uuid_tag = uuid_tag;
    g_g4ble_inj_q[tail].is_descr = is_descr;
    g_g4ble_inj_cnt++;
    pthread_mutex_unlock(&g_g4ble_g5_mu);

    uint8_t req[32];
    if (g4usb_orig_ble_se_add_char_init) {
        (void)g4usb_orig_ble_se_add_char_init(req);
    } else {
        memset(req, 0, sizeof(req));
    }
    uint16_t ulen = 2u;
    req[0x00u] = is_descr;
    memcpy(req + 0x02u, &service_id, sizeof(service_id));
    memcpy(req + 0x04u, &ulen, sizeof(ulen));
    memcpy(req + 0x08u, &uuid16, sizeof(uuid16));
    memcpy(req + 0x18u, &perm, sizeof(perm));
    req[0x1au] = prop;

    int rc = g4usb_orig_ble_se_add_char(req);
    if (rc != 0) {
        pthread_mutex_lock(&g_g4ble_g5_mu);
        if (g_g4ble_inj_cnt > 0u) {
            uint32_t last = (g_g4ble_inj_head + g_g4ble_inj_cnt - 1u) % 32u;
            if (g_g4ble_inj_q[last].service_id == service_id &&
                g_g4ble_inj_q[last].uuid_tag == uuid_tag) {
                g_g4ble_inj_cnt--;
            }
        }
        pthread_mutex_unlock(&g_g4ble_g5_mu);
        logf_("G4BLE_G5_ADDCHAR_ERR: svc=%u tag=0x%04x descr=%u rc=%d",
              (unsigned)service_id, (unsigned)uuid_tag, (unsigned)is_descr, rc);
    }
}

static int g4usb_hook_ble_se_create_service(void *p_req)
{
    if (p_req != NULL && g4usb_get_ble_spoof_u0() != 0) {
        uint8_t *req = (uint8_t *)p_req;
        uint8_t server_if = req[0x00u];
        uint16_t ulen = 0u;
        memcpy(&ulen, req + 0x04u, sizeof(ulen));
        uint16_t kind = g4usb_ble_g5_match_svc_uuid(req + 0x08u, ulen);
        if (kind != 0u) {
            uint16_t num_handle = 0u;
            memcpy(&num_handle, req + 0x1au, sizeof(num_handle));
            uint16_t min_handles = (kind == 0xcc00u) ? 48u : 24u;
            if (num_handle < min_handles) {
                num_handle = min_handles;
                memcpy(req + 0x1au, &num_handle, sizeof(num_handle));
            }
            pthread_mutex_lock(&g_g4ble_g5_mu);
            if (g_g4ble_svc_create_cnt < 8u) {
                uint32_t tail = (g_g4ble_svc_create_head + g_g4ble_svc_create_cnt) % 8u;
                g_g4ble_svc_create_q[tail].server_if = server_if;
                g_g4ble_svc_create_q[tail].kind = kind;
                g_g4ble_svc_create_cnt++;
            }
            pthread_mutex_unlock(&g_g4ble_g5_mu);
            logf_("G4BLE_G5_CREATE_SVC: kind=0x%04x server_if=%u num_handle=%u",
                  (unsigned)kind, (unsigned)server_if, (unsigned)num_handle);
        }
    }
    return g4usb_orig_ble_se_create_svc ? g4usb_orig_ble_se_create_svc(p_req) : 0;
}

static int g4usb_hook_ble_se_start_service(void *p_req)
{
    if (p_req != NULL && g4usb_get_ble_spoof_u0() != 0 && g4usb_orig_ble_se_add_char != NULL) {
        const uint8_t *req = (const uint8_t *)p_req;
        uint16_t service_id = 0u;
        memcpy(&service_id, req + 0x00u, sizeof(service_id));
        uint16_t kind = 0u;
        pthread_mutex_lock(&g_g4ble_g5_mu);
        for (uint32_t i = 0u; i < 4u; i++) {
            if (g_g4ble_g5_svcs[i].service_id == service_id &&
                g_g4ble_g5_svcs[i].kind != 0u &&
                g_g4ble_g5_svcs[i].injected == 0u) {
                g_g4ble_g5_svcs[i].injected = 1u;
                kind = g_g4ble_g5_svcs[i].kind;
                break;
            }
        }
        pthread_mutex_unlock(&g_g4ble_g5_mu);
        if (kind == 0xcc00u) {
            logf_("G4BLE_G5_INJECT: svc=%u kind=0xCC00 (CC0A/CC0B/CC0D/CC09+CCCD/CCA2/CCA7/CCAB)",
                  (unsigned)service_id);
            g4usb_ble_g5_add_one(service_id, 0u, 0xcc0au, 0xcc0au, 0x01u, 0x02u);
            g4usb_ble_g5_add_one(service_id, 0u, 0xcc0bu, 0xcc0bu, 0x01u, 0x02u);
            g4usb_ble_g5_add_one(service_id, 0u, 0xcc0du, 0xcc0du, 0x01u, 0x02u);
            g4usb_ble_g5_add_one(service_id, 0u, 0xcc09u, 0xcc09u, 0x01u, 0x12u);
            g4usb_ble_g5_add_one(service_id, 1u, 0x2902u, 0xcc99u, 0x11u, 0x00u);
            g4usb_ble_g5_add_one(service_id, 0u, 0xcca2u, 0xcca2u, 0x01u, 0x02u);
            g4usb_ble_g5_add_one(service_id, 0u, 0xcca7u, 0xcca7u, 0x01u, 0x02u);
            g4usb_ble_g5_add_one(service_id, 0u, 0xccabu, 0xccabu, 0x01u, 0x02u);
        } else if (kind == 0xee00u) {
            logf_("G4BLE_G5_INJECT: svc=%u kind=0xEE00 (EE03+CCCD/EE04[enc=0x22])", (unsigned)service_id);
            g4usb_ble_g5_add_one(service_id, 0u, 0xee03u, 0xee03u, 0x01u, 0x12u);
            g4usb_ble_g5_add_one(service_id, 1u, 0x2902u, 0xee39u, 0x11u, 0x00u);
            /* 0xEE04 必须以加密权限 (0x22 = BTA_GATT_PERM_READ_ENCRYPTED | BTA_GATT_PERM_WRITE_ENCRYPTED) 注册：
             * iOS CoreBluetooth 订阅 0xEE03 后立即读取 0xEE04，依赖 bsa_server 返回 INSUFFICIENT_AUTHENTICATION
             * 触发 BLE SMP 配对握手，从而弹出相机 [确定] 配对确认框与手机系统蓝牙配对弹窗。 */
            g4usb_ble_g5_add_one(service_id, 0u, 0xee04u, 0xee04u, 0x22u, 0x0au);
        }
    }
    return g4usb_orig_ble_se_start_svc ? g4usb_orig_ble_se_start_svc(p_req) : 0;
}

/* 四代 bsa_server (0x000a53c0) + libInfraBluetoothCore (0x0001c016) + libInfraBluetoothLowEnergy (0x00028ac6) 实证:
 *   UIPC 0x46d0 -> event 17 (0x11) = BSA_BLE_SE_WRITE_EVT (sizeof = 0x270; core_cb_ble 拷贝 0x2b0B)
 *   UIPC 0x46cf -> event 18 (0x12) = BSA_BLE_SE_READ_EVT  (sizeof = 0x18) */
#define G4USB_BLE_SE_WRITE_EVT      17
#define G4USB_BLE_SE_READ_EVT       18
#define G4USB_BLE_SE_WRITE_MSG_SZ   0x270u
#define G4USB_BLE_SE_FWD_BUF_BYTES  0x2b0u
#define G4USB_BLE_SE_OP_OTHER       0
#define G4USB_BLE_SE_OP_WRITE       1
#define G4USB_BLE_SE_OP_READ        2

static inline int g4usb_ble_se_classify_evt(int event)
{
    if (event == G4USB_BLE_SE_WRITE_EVT) {
        return G4USB_BLE_SE_OP_WRITE;
    }
    if (event == G4USB_BLE_SE_READ_EVT) {
        return G4USB_BLE_SE_OP_READ;
    }
    return G4USB_BLE_SE_OP_OTHER;
}

static void g4usb_hook_ble_se_cback(int event, void *p_data)
{
    uint32_t w[4] = { 0u, 0u, 0u, 0u };
    if (p_data != NULL) {
        memcpy(w, p_data, sizeof(w));
    }
    if (p_data != NULL && g4usb_get_ble_spoof_u0() != 0) {
        const uint8_t *p = (const uint8_t *)p_data;
        if (event == 13) { /* DEREGISTER */
            uint8_t sif = p[0];
            pthread_mutex_lock(&g_g4ble_g5_mu);
            for (uint32_t i = 0u; i < 4u; i++) {
                if (g_g4ble_g5_svcs[i].server_if == sif) {
                    if (g_g4ble_g5_svcs[i].kind == 0xee00u) {
                        g_g4ble_ee01_native_attr = 0u;
                        g_g4ble_ee03_attr = 0u;
                        g_g4ble_ee00_conn_id = 0u;
                        g_g4ble_cccd_ee03[0] = 0u;
                        g_g4ble_cccd_ee03[1] = 0u;
                        g_g4ble_pair_handle_valid = 0u;
                    } else if (g_g4ble_g5_svcs[i].kind == 0xcc00u) {
                        g_g4ble_cc00_conn_id = 0u;
                        g_g4ble_cccd_cc09[0] = 0u;
                        g_g4ble_cccd_cc09[1] = 0u;
                    }
                    memset(&g_g4ble_g5_svcs[i], 0, sizeof(g_g4ble_g5_svcs[i]));
                }
            }
            for (uint32_t i = 0u; i < 24u; i++) {
                if (g_g4ble_g5_handles[i].valid && g_g4ble_g5_handles[i].server_if == sif) {
                    memset(&g_g4ble_g5_handles[i], 0, sizeof(g_g4ble_g5_handles[i]));
                }
            }
            pthread_mutex_unlock(&g_g4ble_g5_mu);
        } else if (event == 20) { /* BSA_BLE_SE_OPEN_EVT: +0=server_if, +8=conn_id(u16), +10=status(u16) */
            uint8_t sif = p[0];
            uint16_t conn_id = 0u, st = 0u;
            memcpy(&conn_id, p + 8u, sizeof(conn_id));
            memcpy(&st, p + 10u, sizeof(st));
            if (st == 0u && conn_id != 0u) {
                pthread_mutex_lock(&g_g4ble_g5_mu);
                if (g_g4ble_g5_svcs[1].kind == 0xee00u && g_g4ble_g5_svcs[1].server_if == sif) {
                    g_g4ble_ee00_conn_id = conn_id;
                } else if (g_g4ble_g5_svcs[0].kind == 0xcc00u && g_g4ble_g5_svcs[0].server_if == sif) {
                    g_g4ble_cc00_conn_id = conn_id;
                }
                pthread_mutex_unlock(&g_g4ble_g5_mu);
            }
        } else if (event == 21) { /* BSA_BLE_SE_CLOSE_EVT: +0=server_if, +8=conn_id(u16), +10=reason(u16) */
            uint8_t sif = p[0];
            uint16_t conn_id = 0u;
            memcpy(&conn_id, p + 8u, sizeof(conn_id));
            pthread_mutex_lock(&g_g4ble_g5_mu);
            if ((g_g4ble_g5_svcs[1].kind == 0xee00u && g_g4ble_g5_svcs[1].server_if == sif) ||
                (conn_id != 0u && conn_id == g_g4ble_ee00_conn_id)) {
                g_g4ble_ee00_conn_id = 0u;
                g_g4ble_cccd_ee03[0] = 0u;
                g_g4ble_cccd_ee03[1] = 0u;
            }
            if ((g_g4ble_g5_svcs[0].kind == 0xcc00u && g_g4ble_g5_svcs[0].server_if == sif) ||
                (conn_id != 0u && conn_id == g_g4ble_cc00_conn_id)) {
                g_g4ble_cc00_conn_id = 0u;
                g_g4ble_cccd_cc09[0] = 0u;
                g_g4ble_cccd_cc09[1] = 0u;
            }
            pthread_mutex_unlock(&g_g4ble_g5_mu);
        } else if (event == 14) { /* CREATE */
            uint8_t sif = p[0];
            uint16_t sid = 0u, status = 0u;
            memcpy(&sid, p + 2u, sizeof(sid));
            memcpy(&status, p + 4u, sizeof(status));
            uint16_t matched_kind = 0u;
            pthread_mutex_lock(&g_g4ble_g5_mu);
            if (g_g4ble_svc_create_cnt > 0u &&
                g_g4ble_svc_create_q[g_g4ble_svc_create_head].server_if == sif) {
                matched_kind = g_g4ble_svc_create_q[g_g4ble_svc_create_head].kind;
                g_g4ble_svc_create_head = (g_g4ble_svc_create_head + 1u) % 8u;
                g_g4ble_svc_create_cnt--;
                if (status == 0u && matched_kind != 0u) {
                    uint32_t slot = (matched_kind == 0xcc00u) ? 0u : 1u;
                    g_g4ble_g5_svcs[slot].server_if = sif;
                    g_g4ble_g5_svcs[slot].service_id = sid;
                    g_g4ble_g5_svcs[slot].kind = matched_kind;
                    g_g4ble_g5_svcs[slot].injected = 0u;
                }
            }
            pthread_mutex_unlock(&g_g4ble_g5_mu);
            if (matched_kind != 0u) {
                logf_("G4BLE_G5_SVC_READY: kind=0x%04x server_if=%u svc=%u status=%u",
                      (unsigned)matched_kind, (unsigned)sif, (unsigned)sid, (unsigned)status);
            }
        } else if (event == 15) { /* ADDCHAR */
            uint8_t sif = p[0];
            uint16_t sid = 0u, attr_id = 0u, status = 0u;
            memcpy(&sid, p + 2u, sizeof(sid));
            memcpy(&attr_id, p + 4u, sizeof(attr_id));
            memcpy(&status, p + 6u, sizeof(status));
            int swallow = 0;
            uint16_t tag = 0u;
            uint8_t is_descr = 0u;
            pthread_mutex_lock(&g_g4ble_g5_mu);
            if (g_g4ble_inj_cnt > 0u &&
                g_g4ble_inj_q[g_g4ble_inj_head].service_id == sid) {
                tag = g_g4ble_inj_q[g_g4ble_inj_head].uuid_tag;
                is_descr = g_g4ble_inj_q[g_g4ble_inj_head].is_descr;
                g_g4ble_inj_head = (g_g4ble_inj_head + 1u) % 32u;
                g_g4ble_inj_cnt--;
                swallow = 1;
                if (status == 0u && attr_id != 0u) {
                    if (tag == 0xee03u) {
                        g_g4ble_ee03_attr = attr_id;
                    }
                    for (uint32_t i = 0u; i < 24u; i++) {
                        if (!g_g4ble_g5_handles[i].valid ||
                            g_g4ble_g5_handles[i].attr_id == attr_id) {
                            g_g4ble_g5_handles[i].valid = 1u;
                            g_g4ble_g5_handles[i].server_if = sif;
                            g_g4ble_g5_handles[i].service_id = sid;
                            g_g4ble_g5_handles[i].attr_id = attr_id;
                            g_g4ble_g5_handles[i].uuid_tag = tag;
                            break;
                        }
                    }
                }
            } else if (status == 0u && attr_id != 0u && sid != 0u &&
                       g_g4ble_g5_svcs[1].kind == 0xee00u &&
                       g_g4ble_g5_svcs[1].service_id == sid &&
                       g_g4ble_ee01_native_attr == 0u) {
                /* 捕获四代 DIPairingService 原生注册在 0xEE00 服务下的 0xEE01 配对特征句柄 */
                g_g4ble_ee01_native_attr = attr_id;
            }
            pthread_mutex_unlock(&g_g4ble_g5_mu);
            if (swallow) {
                logf_("G4BLE_G5_CHAR_READY: svc=%u tag=0x%04x descr=%u attr_id=%u status=%u",
                      (unsigned)sid, (unsigned)tag, (unsigned)is_descr, (unsigned)attr_id, (unsigned)status);
                return;
            }
        } else if (g4usb_ble_se_classify_evt(event) == G4USB_BLE_SE_OP_READ) { /* BSA_BLE_SE_READ_EVT (18) */
            uint32_t trans_id = 0u;
            uint16_t conn_id = 0u, attr_id = 0u, offset = 0u;
            memcpy(&trans_id, p + 8u, sizeof(trans_id));
            memcpy(&conn_id, p + 12u, sizeof(conn_id));
            memcpy(&attr_id, p + 14u, sizeof(attr_id));
            memcpy(&offset, p + 16u, sizeof(offset));
            uint16_t tag = 0u;
            pthread_mutex_lock(&g_g4ble_g5_mu);
            for (uint32_t i = 0u; i < 24u; i++) {
                if (g_g4ble_g5_handles[i].valid && g_g4ble_g5_handles[i].attr_id == attr_id) {
                    tag = g_g4ble_g5_handles[i].uuid_tag;
                    break;
                }
            }
            if ((tag == 0xee03u || tag == 0xee39u || tag == 0xee04u) && conn_id != 0u) {
                g_g4ble_ee00_conn_id = conn_id;
            }
            pthread_mutex_unlock(&g_g4ble_g5_mu);
            if (tag != 0u) {
                uint8_t val[80];
                uint16_t vlen = g4usb_ble_g5_build_read_payload(tag, val, (uint16_t)sizeof(val));
                if (tag == 0xcc99u && vlen >= 2u) {
                    pthread_mutex_lock(&g_g4ble_g5_mu);
                    val[0] = g_g4ble_cccd_cc09[0];
                    val[1] = g_g4ble_cccd_cc09[1];
                    pthread_mutex_unlock(&g_g4ble_g5_mu);
                } else if (tag == 0xee39u && vlen >= 2u) {
                    pthread_mutex_lock(&g_g4ble_g5_mu);
                    val[0] = g_g4ble_cccd_ee03[0];
                    val[1] = g_g4ble_cccd_ee03[1];
                    pthread_mutex_unlock(&g_g4ble_g5_mu);
                }
                g4usb_ble_g5_send_rsp(conn_id, (uint16_t)trans_id, attr_id, offset, val, vlen);
                logf_("G4BLE_G5_READ: tag=0x%04x attr=%u conn=%u trans=%u off=%u len=%u",
                      (unsigned)tag, (unsigned)attr_id, (unsigned)conn_id, (unsigned)trans_id,
                      (unsigned)offset, (unsigned)vlen);
                return;
            }
        } else if (g4usb_ble_se_classify_evt(event) == G4USB_BLE_SE_OP_WRITE) { /* BSA_BLE_SE_WRITE_EVT (17) */
            uint32_t trans_id = 0u;
            uint16_t conn_id = 0u, attr_id = 0u, offset = 0u, wlen = 0u;
            /* libInfraBluetoothLowEnergy+0x2545c 反汇编实证 tBSA_BLE_SE_WRITE_MSG:
             * +0x10=offset, +0x12=len, +0x14=value[0x258], +0x26c=need_rsp, +0x26d=is_prep */
            uint8_t need_rsp = p[0x26cu];
            uint8_t is_prep  = p[0x26du];
            memcpy(&trans_id, p + 8u, sizeof(trans_id));
            memcpy(&conn_id, p + 12u, sizeof(conn_id));
            memcpy(&attr_id, p + 14u, sizeof(attr_id));
            memcpy(&offset, p + 16u, sizeof(offset));
            memcpy(&wlen, p + 18u, sizeof(wlen));
            uint16_t safe_len = (wlen <= 0x258u) ? wlen : 0x258u;
            uint16_t tag = 0u;
            uint16_t ee01_attr = 0u;
            pthread_mutex_lock(&g_g4ble_g5_mu);
            for (uint32_t i = 0u; i < 24u; i++) {
                if (g_g4ble_g5_handles[i].valid && g_g4ble_g5_handles[i].attr_id == attr_id) {
                    tag = g_g4ble_g5_handles[i].uuid_tag;
                    break;
                }
            }
            if (tag == 0xcc99u && safe_len >= 2u) {
                g_g4ble_cccd_cc09[0] = p[20u];
                g_g4ble_cccd_cc09[1] = p[21u];
                if (conn_id != 0u) g_g4ble_cc00_conn_id = conn_id;
            } else if (tag == 0xee39u && safe_len >= 2u) {
                g_g4ble_cccd_ee03[0] = p[20u];
                g_g4ble_cccd_ee03[1] = p[21u];
                if (conn_id != 0u) g_g4ble_ee00_conn_id = conn_id;
            } else if (tag == 0xee04u && conn_id != 0u) {
                g_g4ble_ee00_conn_id = conn_id;
            }
            ee01_attr = g_g4ble_ee01_native_attr;
            pthread_mutex_unlock(&g_g4ble_g5_mu);
            if (tag != 0u) {
                if (need_rsp != 0u) {
                    g4usb_ble_g5_send_rsp(conn_id, (uint16_t)trans_id, attr_id, offset, NULL, 0u);
                }
                char whex[32];
                g4usb_fmt_hex(p + 20u, (safe_len > 12u) ? 12u : (size_t)safe_len, whex, sizeof(whex));
                logf_("G4BLE_G5_WRITE: tag=0x%04x attr=%u conn=%u trans=%u prep=%u need_rsp=%u off=%u len=%u data=[%s]",
                      (unsigned)tag, (unsigned)attr_id, (unsigned)conn_id, (unsigned)trans_id,
                      (unsigned)is_prep, (unsigned)need_rsp, (unsigned)offset, (unsigned)wlen, whex);
                /* 将 Creators' App 写入五代配对特征 0xEE04 的握手帧桥接转发给四代原生 DIPairingService (0xEE01) */
                if (tag == 0xee04u && ee01_attr != 0u) {
                    g4usb_ble_se_cback_fn_t orig_cb_ee = __atomic_load_n(&g4usb_orig_ble_se_cback, __ATOMIC_ACQUIRE);
                    if (orig_cb_ee != NULL) {
                        uint8_t fwd[G4USB_BLE_SE_FWD_BUF_BYTES];
                        memset(fwd, 0, sizeof(fwd));
                        memcpy(fwd, p, G4USB_BLE_SE_WRITE_MSG_SZ);
                        memcpy(fwd + 14u, &ee01_attr, sizeof(ee01_attr));
                        fwd[0x26cu] = 0u; /* 已按真实 0xEE04 句柄回执 ATT Write Rsp (+0x26c=need_rsp)，禁止原厂重复回执 */
                        orig_cb_ee(event, fwd);
                    }
                }
                return;
            }
        }
    }
    uint32_t c = __atomic_add_fetch(&g_g4usb_ble_se_evt_logs, 1u, __ATOMIC_RELAXED);
    if (c <= 120u || (c % 50u) == 0u) {
        logf_("G4BLE_SE_EVT #%u: ev=%d w0..3=[0x%08x 0x%08x 0x%08x 0x%08x]",
              c, event, w[0], w[1], w[2], w[3]);
    }
    g4usb_ble_se_cback_fn_t orig_cb = __atomic_load_n(&g4usb_orig_ble_se_cback, __ATOMIC_ACQUIRE);
    if (orig_cb != NULL) {
        orig_cb(event, p_data);
    }
}

static int g4usb_hook_ble_se_app_reg(void *p_req)
{
    g4usb_ble_se_cback_fn_t orig_cb = NULL;
    int wrapped = 0;
    if (p_req != NULL) {
        uint8_t *req = (uint8_t *)p_req;
        memcpy(&orig_cb, req + G4USB_BSA_SE_REG_OFF_CBACK, sizeof(orig_cb));
        if (orig_cb != NULL && orig_cb != g4usb_hook_ble_se_cback) {
            __atomic_store_n(&g4usb_orig_ble_se_cback, orig_cb, __ATOMIC_RELEASE);
            g4usb_ble_se_cback_fn_t wrap_cb = g4usb_hook_ble_se_cback;
            memcpy(req + G4USB_BSA_SE_REG_OFF_CBACK, &wrap_cb, sizeof(wrap_cb));
            wrapped = 1;
        }
    }
    int ret = g4usb_orig_ble_se_app_reg ? g4usb_orig_ble_se_app_reg(p_req) : 0;
    if (wrapped) {
        uint8_t *req = (uint8_t *)p_req;
        memcpy(req + G4USB_BSA_SE_REG_OFF_CBACK, &orig_cb, sizeof(orig_cb));
        logf_("G4BLE_SE_REG: hooked p_cback=%p -> %p ret=%d",
              (void *)orig_cb, (void *)g4usb_hook_ble_se_cback, ret);
    }
    return ret;
}

static int g4usb_hook_ble_se_send_ind(void *p_req)
{
    if (p_req != NULL && g4usb_get_ble_spoof_u0() != 0) {
        const uint8_t *req = (const uint8_t *)p_req;
        uint16_t conn_id = 0u, attr_id = 0u, dlen = 0u;
        memcpy(&conn_id, req + 0x00u, sizeof(conn_id));
        memcpy(&attr_id, req + 0x02u, sizeof(attr_id));
        memcpy(&dlen,    req + 0x04u, sizeof(dlen));
        uint16_t ee01_attr = 0u, ee03_attr = 0u;
        uint8_t cccd0 = 0u;
        pthread_mutex_lock(&g_g4ble_g5_mu);
        ee01_attr = g_g4ble_ee01_native_attr;
        ee03_attr = g_g4ble_ee03_attr;
        cccd0     = g_g4ble_cccd_ee03[0];
        pthread_mutex_unlock(&g_g4ble_g5_mu);
        if (ee01_attr != 0u && ee03_attr != 0u && attr_id == ee01_attr) {
            uint8_t ind_copy[0x260];
            memcpy(ind_copy, req, sizeof(ind_copy));
            memcpy(ind_copy + 0x02u, &ee03_attr, sizeof(ee03_attr));
            if ((cccd0 & 0x03u) != 0u) {
                ind_copy[0x25eu] = (cccd0 & 0x02u) ? 1u : 0u;
            }
            int ret = g4usb_orig_ble_se_send_ind ? g4usb_orig_ble_se_send_ind(ind_copy) : 0;
            logf_("G4BLE_G5_IND_BRIDGE: EE01(attr=%u)->EE03(attr=%u) conn=%u len=%u cccd=0x%02x ret=%d",
                  (unsigned)ee01_attr, (unsigned)ee03_attr, (unsigned)conn_id,
                  (unsigned)dlen, (unsigned)cccd0, ret);
            return ret;
        }
    }
    return g4usb_orig_ble_se_send_ind ? g4usb_orig_ble_se_send_ind(p_req) : 0;
}

/* 桥接五代 appFw 专属 DIPS 通知 (ct_id=0x00030000: info=1 PAIRING_STATE, info=2 PAIRING_RESULT) -> 0xEE03 SendInd:
 * 按 Sony DI BLE pvtEncodePacketData (0x030fa8) 协议帧格式封装 4 字节: [0x03, 0x01, info_type, (uint8_t)val] */
static inline int g4usb_ble_g5_notify_dips(uint32_t info_type, uint32_t val)
{
    if (info_type != 1u && info_type != 2u) {
        return 0;
    }
    uint16_t conn_id = 0u, ee03_attr = 0u;
    uint8_t cccd0 = 0u;
    pthread_mutex_lock(&g_g4ble_g5_mu);
    conn_id   = g_g4ble_ee00_conn_id;
    ee03_attr = g_g4ble_ee03_attr;
    cccd0     = g_g4ble_cccd_ee03[0];
    pthread_mutex_unlock(&g_g4ble_g5_mu);

    int sent = 0, ret = 0;
    if (g4usb_get_ble_spoof_u0() != 0 && g4usb_orig_ble_se_send_ind != NULL &&
        conn_id != 0u && ee03_attr != 0u && (cccd0 & 0x03u) != 0u) {
        uint8_t ind_req[0x260];
        if (g4usb_orig_ble_se_send_ind_init) {
            (void)g4usb_orig_ble_se_send_ind_init(ind_req);
        } else {
            memset(ind_req, 0, sizeof(ind_req));
        }
        uint16_t dlen = 4u;
        uint8_t pkt[4] = { 0x03u, 0x01u, (uint8_t)info_type, (uint8_t)val };
        memcpy(ind_req + 0x00u, &conn_id, sizeof(conn_id));
        memcpy(ind_req + 0x02u, &ee03_attr, sizeof(ee03_attr));
        memcpy(ind_req + 0x04u, &dlen, sizeof(dlen));
        memcpy(ind_req + 0x06u, pkt, sizeof(pkt));
        ind_req[0x25eu] = (cccd0 & 0x02u) ? 1u : 0u;
        ret = g4usb_orig_ble_se_send_ind(ind_req);
        sent = 1;
    }
    logf_("G4BLE_G5_DIPS_NOTIFY: info=%u val=%u conn=%u attr=%u cccd=0x%02x sent=%d ret=%d",
          info_type, val, (unsigned)conn_id, (unsigned)ee03_attr, (unsigned)cccd0, sent, ret);
    return 0;
}

static int g4usb_hook_ble_se_send_rsp(void *p_req)
{
    uint32_t w[4] = { 0u, 0u, 0u, 0u };
    if (p_req != NULL) {
        memcpy(w, p_req, sizeof(w));
    }
    int ret = g4usb_orig_ble_se_send_rsp ? g4usb_orig_ble_se_send_rsp(p_req) : 0;
    uint32_t c = __atomic_add_fetch(&g_g4usb_ble_se_rsp_logs, 1u, __ATOMIC_RELAXED);
    if (c <= 120u || (c % 50u) == 0u || ret != 0) {
        logf_("G4BLE_SE_RSP #%u: w0..3=[0x%08x 0x%08x 0x%08x 0x%08x] ret=%d",
              c, w[0], w[1], w[2], w[3], ret);
    }
    return ret;
}

static inline int g4usb_arm_bt_debug_token(void)
{
    (void)mkdir("/tmp_bt", 0755);
    int fd = open("/tmp_bt/DEBUG", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        close(fd);
        return 1;
    }
    return 0;
}

/* 解析 /proc/<pid>/stat 状态字符（跳过最后一个 ')' 防止进程名含空格/括号）：
 * 返回 1 = 已退出或僵尸态 ('Z'/'X'/'x')，0 = 仍存活 ('R'/'S'/'D'/'T' 等)，-1 = 格式非法 */
static inline int g4usb_bt_parse_proc_stat_is_dead(const char *stat_buf)
{
    if (stat_buf == NULL || stat_buf[0] == '\0') {
        return -1;
    }
    const char *rp = strrchr(stat_buf, ')');
    if (rp == NULL) {
        return -1;
    }
    const char *p = rp + 1;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == '\0') {
        return -1;
    }
    return (*p == 'Z' || *p == 'X' || *p == 'x') ? 1 : 0;
}

static inline int g4usb_bt_is_pid_alive(int pid)
{
    if (pid <= 1) {
        return 0;
    }
#if defined(_WIN32)
    return 0;
#else
    if (kill(pid, 0) != 0 && errno == ESRCH) {
        return 0;
    }
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    char buf[160];
    ssize_t n = read(fd, buf, sizeof(buf) - 1u);
    close(fd);
    if (n <= 0) {
        return 0;
    }
    buf[n] = '\0';
    return (g4usb_bt_parse_proc_stat_is_dead(buf) == 1) ? 0 : 1;
#endif
}

static inline int g4usb_bt_terminate_pid_sync(int pid, int send_initial_sigterm, const char *tag)
{
    if (pid <= 1 || !g4usb_bt_is_pid_alive(pid)) {
        return 0;
    }
#if !defined(_WIN32)
    if (send_initial_sigterm) {
        (void)kill(pid, SIGTERM);
    }
    uint32_t waited_ms = 0u;
    int escalated = 0;
    for (int i = 0; i < 80; ++i) {
        if (!g4usb_bt_is_pid_alive(pid)) {
            break;
        }
        usleep(10000);
        waited_ms += 10u;
    }
    if (g4usb_bt_is_pid_alive(pid)) {
        escalated = 1;
        (void)kill(pid, SIGKILL);
        for (int i = 0; i < 30; ++i) {
            if (!g4usb_bt_is_pid_alive(pid)) {
                break;
            }
            usleep(10000);
            waited_ms += 10u;
        }
    }
    int still_alive = g4usb_bt_is_pid_alive(pid);
    logf_("G4BLE_BSA_WAIT[%s]: pid=%d exited=%d waited_ms=%u sigkill=%d",
          tag ? tag : "?", pid, still_alive ? 0 : 1, waited_ms, escalated);
    return still_alive ? -1 : 1;
#else
    (void)send_initial_sigterm;
    (void)tag;
    return 0;
#endif
}

/* 扫描 /proc 清理所有残留存活的 bsa_server 守护进程（修复 STR 多轮挂起前串口/唤醒锁占用与双实例冲突）。
 * 注意：在 CBTCoreProcess::stopBcmBsaServer 内部的 stopProcess 回调中传 unlink_pid_file=0，
 * 保留 /tmp_bt/bsa_s_pid 供原厂 0x00c4da deletePidFile 正常删除并触发 ~CTmpDir umount("/tmp_bt")。 */
static inline int g4usb_reap_all_bsa_servers(const char *stage, int unlink_pid_file)
{
#if defined(_WIN32)
    (void)stage;
    (void)unlink_pid_file;
    return 0;
#else
    DIR *dir = opendir("/proc");
    if (dir == NULL) {
        return 0;
    }
    int self_pid = (int)getpid();
    int reaped = 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        char c0 = de->d_name[0];
        if (c0 < '1' || c0 > '9') {
            continue;
        }
        int pid = 0;
        int valid = 1;
        for (const char *p = de->d_name; *p != '\0'; ++p) {
            if (*p < '0' || *p > '9') {
                valid = 0;
                break;
            }
            pid = pid * 10 + (*p - '0');
        }
        if (!valid || pid <= 1 || pid == self_pid) {
            continue;
        }
        char cpath[64];
        snprintf(cpath, sizeof(cpath), "/proc/%d/comm", pid);
        int fd = open(cpath, O_RDONLY);
        if (fd < 0) {
            continue;
        }
        char comm[32];
        ssize_t n = read(fd, comm, sizeof(comm) - 1u);
        close(fd);
        if (n < 10) {
            continue;
        }
        comm[n] = '\0';
        if (strncmp(comm, "bsa_server", 10u) == 0 &&
            (comm[10] == '\0' || comm[10] == '\n' || comm[10] == '\r')) {
            if (g4usb_bt_is_pid_alive(pid)) {
                (void)g4usb_bt_terminate_pid_sync(pid, 1, stage ? stage : "reap");
                ++reaped;
            }
        }
    }
    closedir(dir);
    if (reaped > 0) {
        (void)unlink("/tmp_bt/bt-daemon-socket");
        if (unlink_pid_file) {
            (void)unlink("/tmp_bt/bsa_s_pid");
        }
        logf_("G4BLE_BSA_REAP[%s]: reaped=%d unlink_pid=%d",
              stage ? stage : "?", reaped, unlink_pid_file);
    }
    return reaped;
#endif
}

static inline int g4usb_bt_patch_site(
    uint8_t *base,
    uintptr_t off,
    const uint8_t *exp_orig,
    const uint8_t *exp_patched,
    size_t sig_len,
    size_t patch_rel,
    const uint8_t *patch_bytes,
    size_t patch_len,
    int do_mprotect,
    const char *label)
{
    if (base == NULL || exp_orig == NULL || exp_patched == NULL || patch_bytes == NULL) {
        return 0;
    }
    uint8_t *site = base + off;
    if (memcmp(site, exp_patched, sig_len) == 0) {
        return 1;
    }
    if (memcmp(site, exp_orig, sig_len) != 0) {
        logf_("G4BLE_PATCH_SKIP: %s (+0x%lx) 签名不匹配 (%02x %02x %02x %02x)",
              label ? label : "?", (unsigned long)off,
              site[0], site[1], site[2], site[3]);
        return 0;
    }
    uintptr_t target = (uintptr_t)(site + patch_rel);
    uintptr_t page_lo = target & ~(uintptr_t)4095u;
    uintptr_t page_hi = (target + patch_len - 1u) & ~(uintptr_t)4095u;
    size_t mlen = (page_hi > page_lo) ? 8192u : 4096u;
    if (do_mprotect && mprotect((void *)page_lo, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        logf_("G4BLE_PATCH_ERR: %s (+0x%lx) mprotect 失败 errno=%d",
              label ? label : "?", (unsigned long)off, errno);
        return 0;
    }
    memcpy((void *)target, patch_bytes, patch_len);
#if defined(__arm__)
    __builtin___clear_cache((char *)target, (char *)(target + patch_len));
#endif
    if (do_mprotect) {
        (void)mprotect((void *)page_lo, mlen, PROT_READ | PROT_EXEC);
    }
    return 1;
}

/* 对原厂未篡改蓝牙库施加签名校验的内存级多轮 STR 挂起/唤醒补丁（严禁离线改盘上原厂 .so）：
 *  bit0 (0x01): libInfraBluetooth.so + 0x006f30 解除 *NULL=0 主动崩溃陷阱
 *  bit1 (0x02): libInfraBluetooth.so + 0x00dd3a 使 pvtStopBT 在 jobSuspend(type=1) 时调用 stopProcess 停止 bsa_server
 *  bit2 (0x04): libInfraBluetooth.so + 0x00f2ce 使 jobResume 无条件以 START_TYPE=2 重新拉起 bsa_server
 *  bit3 (0x08): libInfraBluetoothLowEnergy.so + 0x0229b2 解除 pvtCoreDmSetConfigAdvData 断连时 *NULL=0 崩溃陷阱
 *  bit4 (0x10): libInfraBluetoothCore.so + 0x0115f2 阻止 uipc_cl_socket_init 重连时 memset 清空活动通道表 */
static inline uint32_t g4usb_bt_apply_mem_patches(
    uint8_t *bt_base, uint8_t *ble_base, uint8_t *btcore_base, int do_mprotect)
{
    static const uint8_t k_nop2[2] = { 0x00u, 0xbfu };
    static const uint8_t k_nop4[4] = { 0x00u, 0xbfu, 0x00u, 0xbfu };
    static const uint8_t k_res4[4] = { 0x00u, 0xbfu, 0x02u, 0x20u };
    uint32_t mask = 0u;

    if (bt_base != NULL) {
        static const uint8_t s_bt_6f30_orig[8] = { 0x04u, 0xb9u, 0x24u, 0x70u, 0x07u, 0xf1u, 0x0cu, 0x07u };
        static const uint8_t s_bt_6f30_pat[8]  = { 0x04u, 0xb9u, 0x00u, 0xbfu, 0x07u, 0xf1u, 0x0cu, 0x07u };
        if (g4usb_bt_patch_site(bt_base, 0x006f30u, s_bt_6f30_orig, s_bt_6f30_pat, 8u, 2u, k_nop2, 2u,
                                do_mprotect, "libInfraBluetooth:null_guard_6f32")) {
            mask |= 0x01u;
        }
        static const uint8_t s_bt_dd3a_orig[8] = { 0xbau, 0xf1u, 0x00u, 0x0fu, 0x1cu, 0xd1u, 0x2fu, 0x4bu };
        static const uint8_t s_bt_dd3a_pat[8]  = { 0xbau, 0xf1u, 0x00u, 0x0fu, 0x00u, 0xbfu, 0x2fu, 0x4bu };
        if (g4usb_bt_patch_site(bt_base, 0x00dd3au, s_bt_dd3a_orig, s_bt_dd3a_pat, 8u, 4u, k_nop2, 2u,
                                do_mprotect, "libInfraBluetooth:pvtStopBT_sus_stop")) {
            mask |= 0x02u;
        }
        static const uint8_t s_bt_f2ce_orig[8] = { 0x7bu, 0x7bu, 0x93u, 0xb1u, 0x01u, 0x20u, 0x31u, 0x46u };
        static const uint8_t s_bt_f2ce_pat[8]  = { 0x7bu, 0x7bu, 0x00u, 0xbfu, 0x02u, 0x20u, 0x31u, 0x46u };
        if (g4usb_bt_patch_site(bt_base, 0x00f2ceu, s_bt_f2ce_orig, s_bt_f2ce_pat, 8u, 2u, k_res4, 4u,
                                do_mprotect, "libInfraBluetooth:jobResume_start2")) {
            mask |= 0x04u;
        }
    }
    if (ble_base != NULL) {
        static const uint8_t s_ble_229b2_orig[6] = { 0xbcu, 0xb9u, 0x24u, 0x70u, 0x16u, 0xe0u };
        static const uint8_t s_ble_229b2_pat[6]  = { 0xbcu, 0xb9u, 0x00u, 0xbfu, 0x16u, 0xe0u };
        if (g4usb_bt_patch_site(ble_base, 0x0229b2u, s_ble_229b2_orig, s_ble_229b2_pat, 6u, 2u, k_nop2, 2u,
                                do_mprotect, "libInfraBLE:null_guard_229b4")) {
            mask |= 0x08u;
        }
    }
    if (btcore_base != NULL) {
        static const uint8_t s_btc_115f2_orig[12] = {
            0x7cu, 0x44u, 0x20u, 0x46u, 0xf7u, 0xf7u, 0x4cu, 0xe9u, 0xc4u, 0xf8u, 0xd4u, 0x51u
        };
        static const uint8_t s_btc_115f2_pat[12]  = {
            0x7cu, 0x44u, 0x20u, 0x46u, 0x00u, 0xbfu, 0x00u, 0xbfu, 0xc4u, 0xf8u, 0xd4u, 0x51u
        };
        if (g4usb_bt_patch_site(btcore_base, 0x0115f2u, s_btc_115f2_orig, s_btc_115f2_pat, 12u, 4u, k_nop4, 4u,
                                do_mprotect, "libInfraBTCore:uipc_init_no_memset")) {
            mask |= 0x10u;
        }
    }
    return mask;
}

/* 归一化 BSA_MgtClose 断连返回码 (例如 ret=105 BSA_ERROR_SRV_NOT_CONNECTED -> 0)：
 * 防止二次热启动关机时 pvtCoreMgtClose(0x00918a) 返回 7 触发 pvtSendFatalErrToMyself(7) 并跳过 stopProcess() */
static int g4usb_hook_bsa_mgt_close(void *p_req)
{
    int rc = g4usb_orig_bsa_mgt_close ? g4usb_orig_bsa_mgt_close(p_req) : 0;
    if (rc != 0) {
        logf_("G4BLE_MGT_CLOSE_FIX: BSA_MgtClose orig_rc=%d -> 0 (继续执行 stopProcess 与 m_isBsaOpen=0)", rc);
        return 0;
    }
    return 0;
}

/* 同步等待 bsa_server 进程真正退出后再返回 stopBcmBsaServer：
 * 保留 /tmp_bt/bsa_s_pid 供 0x00c4da deletePidFile 删除并顺利完成 ~CTmpDir umount("/tmp_bt") */
static int g4usb_hook_bt_stop_proc(void *this_ptr, int pid, const char *name)
{
    int rc = g4usb_orig_bt_stop_proc ? g4usb_orig_bt_stop_proc(this_ptr, pid, name) : -1;
    (void)g4usb_bt_terminate_pid_sync(pid, (rc != 0) ? 1 : 0, "stopProcess");
    (void)unlink("/tmp_bt/bt-daemon-socket");
    return 0;
}

static int g4usb_hook_bt_start_proc_im(void *this_ptr, uint16_t proc_id)
{
    (void)g4usb_reap_all_bsa_servers("pre_start_im", 0);
    (void)unlink("/tmp_bt/bt-daemon-socket");
    if (g4usb_get_bt_debug() || access(G4USB_BT_DEBUG_SD_FLAG, F_OK) == 0) {
        int armed = g4usb_arm_bt_debug_token();
        logf_("G4BLE_BT_DEBUG: armed=%d /tmp_bt/DEBUG before startProcessViaIM(id=%u)",
              armed, (unsigned)proc_id);
    }
    return g4usb_orig_bt_start_proc_im ? g4usb_orig_bt_start_proc_im(this_ptr, proc_id) : 0;
}

static inline void g4usb_ptp_apply_got_slot(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    if (mod_base == 0u || new_fn == NULL) {
        return;
    }
    if (g4usb_ptp_got_hook_cb != NULL) {
        g4usb_ptp_got_hook_cb(mod_base, got_off, new_fn, label);
        return;
    }
    uintptr_t slot = mod_base + got_off;
    uintptr_t page = slot & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4USB_PTP_SPOOF_WARN: mprotect GOT %s (0x%lx) 失败 errno=%d",
              label ? label : "?", (unsigned long)slot, errno);
        return;
    }
    *(void **)slot = new_fn;
}

static inline void *g4usb_ptp_resolve_sym(const char *soname, const char *sym)
{
    if (!soname || !sym) return NULL;
    void *h = dlopen(soname, RTLD_NOLOAD | RTLD_LAZY);
    if (h == NULL) return NULL;
    void *fn = dlsym(h, sym);
    dlclose(h);
    return fn;
}

static inline void g4usb_ptp_install_for_bases(uintptr_t remote_base, uintptr_t mtp_base, uintptr_t ptpctrl_base)
{
    pthread_mutex_lock(&g_g4usb_ptp_spoof_mu);
    int mock_mode = (g4usb_ptp_got_hook_cb != NULL);

    if (remote_base != 0u && (!g_g4usb_ptp_remote_hooked || g_g4usb_ptp_remote_base != remote_base)) {
        if (!mock_mode && !g4usb_orig_ptp_put_str) {
            g4usb_orig_ptp_put_str = (g4usb_ptp_put_str_fn_t)g4usb_ptp_resolve_sym("libptp.so", "ptp_put_str");
        }
        if (!mock_mode && !g4usb_orig_mrpw_read_backup) {
            g4usb_orig_mrpw_read_backup = (g4usb_read_backup3_fn_t)g4usb_ptp_resolve_sym(
                "libInfraRemote.so", "_ZN17MrpwDeviceManager10ReadBackupEmPvi");
        }
        int patched = 0;
        if (mock_mode || g4usb_orig_ptp_put_str != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                remote_base, "ptp_put_str", G4USB_REMOTE_GOT_PTP_PUT_STR, mock_mode);
            g4usb_ptp_apply_got_slot(remote_base, off,
                                     (void *)g4usb_hook_ptp_put_str, "libInfraRemote.so GOT[ptp_put_str]");
            patched++;
        } else {
            logf_("G4USB_PTP_SPOOF_WARN: 解析 libptp.so::ptp_put_str 失败，跳过 Remote GOT[0x%x]",
                  G4USB_REMOTE_GOT_PTP_PUT_STR);
        }
        if (mock_mode || g4usb_orig_mrpw_read_backup != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                remote_base, "_ZN17MrpwDeviceManager10ReadBackupEmPvi",
                G4USB_REMOTE_GOT_MRPW_READ_BACKUP, mock_mode);
            g4usb_ptp_apply_got_slot(remote_base, off,
                                     (void *)g4usb_hook_mrpw_read_backup,
                                     "libInfraRemote.so GOT[MrpwDeviceManager::ReadBackup]");
            patched++;
        } else {
            logf_("G4USB_PTP_SPOOF_WARN: 解析 libInfraRemote.so::ReadBackup 失败，跳过 GOT[0x%x]",
                  G4USB_REMOTE_GOT_MRPW_READ_BACKUP);
        }
        if (patched > 0) {
            g_g4usb_ptp_remote_base = remote_base;
            g_g4usb_ptp_remote_hooked = 1;
            logf_("G4USB_PTP_SPOOF: 已挂载 libInfraRemote.so (base=0x%lx)", (unsigned long)remote_base);
        }
    }

    if (mtp_base != 0u && (!g_g4usb_ptp_mtp_hooked || g_g4usb_ptp_mtp_base != mtp_base)) {
        if (!mock_mode && !g4usb_orig_ptp_put_str) {
            g4usb_orig_ptp_put_str = (g4usb_ptp_put_str_fn_t)g4usb_ptp_resolve_sym("libptp.so", "ptp_put_str");
        }
        if (!mock_mode && !g4usb_orig_mtp_read_backup) {
            g4usb_orig_mtp_read_backup = (g4usb_read_backup3_fn_t)g4usb_ptp_resolve_sym(
                "libInfraMtpServer.so", "read_backup");
        }
        int patched = 0;
        if (mock_mode || g4usb_orig_ptp_put_str != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                mtp_base, "ptp_put_str", G4USB_MTP_GOT_PTP_PUT_STR, mock_mode);
            g4usb_ptp_apply_got_slot(mtp_base, off,
                                     (void *)g4usb_hook_ptp_put_str, "libInfraMtpServer.so GOT[ptp_put_str]");
            patched++;
        } else {
            logf_("G4USB_PTP_SPOOF_WARN: 解析 libptp.so::ptp_put_str 失败，跳过 MTP GOT[0x%x]",
                  G4USB_MTP_GOT_PTP_PUT_STR);
        }
        if (mock_mode || g4usb_orig_mtp_read_backup != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                mtp_base, "read_backup", G4USB_MTP_GOT_READ_BACKUP, mock_mode);
            g4usb_ptp_apply_got_slot(mtp_base, off,
                                     (void *)g4usb_hook_mtp_read_backup,
                                     "libInfraMtpServer.so GOT[read_backup]");
            patched++;
        } else {
            logf_("G4USB_PTP_SPOOF_WARN: 解析 libInfraMtpServer.so::read_backup 失败，跳过 GOT[0x%x]",
                  G4USB_MTP_GOT_READ_BACKUP);
        }
        if (patched > 0) {
            g_g4usb_ptp_mtp_base = mtp_base;
            g_g4usb_ptp_mtp_hooked = 1;
            logf_("G4USB_PTP_SPOOF: 已挂载 libInfraMtpServer.so (base=0x%lx)", (unsigned long)mtp_base);
        }
    }

    if (ptpctrl_base != 0u && (!g_g4usb_ptp_ptpctrl_hooked || g_g4usb_ptp_ptpctrl_base != ptpctrl_base)) {
        if (!mock_mode && !g4usb_orig_ptpctrl_backup_read) {
            g4usb_orig_ptpctrl_backup_read = (g4usb_backup_read2_fn_t)g4usb_ptp_resolve_sym(
                "libbackup.so", "Backup_read");
        }
        if (mock_mode || g4usb_orig_ptpctrl_backup_read != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                ptpctrl_base, "Backup_read", G4USB_PTPCTRL_GOT_BACKUP_READ, mock_mode);
            g4usb_ptp_apply_got_slot(ptpctrl_base, off,
                                     (void *)g4usb_hook_ptpctrl_backup_read,
                                     "libInfraPtpControl.so GOT[Backup_read]");
            g_g4usb_ptp_ptpctrl_base = ptpctrl_base;
            g_g4usb_ptp_ptpctrl_hooked = 1;
            logf_("G4USB_PTP_SPOOF: 已挂载 libInfraPtpControl.so (base=0x%lx, got_off=0x%lx)",
                  (unsigned long)ptpctrl_base, (unsigned long)off);
        } else {
            logf_("G4USB_PTP_SPOOF_WARN: 解析 libbackup.so::Backup_read 失败，跳过 PtpControl GOT[0x%x]",
                  G4USB_PTPCTRL_GOT_BACKUP_READ);
        }
    }

    pthread_mutex_unlock(&g_g4usb_ptp_spoof_mu);
}

static inline void g4usb_try_install_ptp_model_spoof_hooks(void)
{
    if (!g_g4usb_real_host_ready) {
        return;
    }
    uintptr_t r_base = g4usb_get_module_base("libInfraRemote.so");
    uintptr_t m_base = g4usb_get_module_base("libInfraMtpServer.so");
    uintptr_t c_base = g4usb_get_module_base("libInfraPtpControl.so");
    int need_r = (r_base != 0u && (__atomic_load_n(&g_g4usb_ptp_remote_hooked, __ATOMIC_RELAXED) == 0 ||
                                   __atomic_load_n(&g_g4usb_ptp_remote_base, __ATOMIC_RELAXED) != r_base));
    int need_m = (m_base != 0u && (__atomic_load_n(&g_g4usb_ptp_mtp_hooked, __ATOMIC_RELAXED) == 0 ||
                                   __atomic_load_n(&g_g4usb_ptp_mtp_base, __ATOMIC_RELAXED) != m_base));
    int need_c = (c_base != 0u && (__atomic_load_n(&g_g4usb_ptp_ptpctrl_hooked, __ATOMIC_RELAXED) == 0 ||
                                   __atomic_load_n(&g_g4usb_ptp_ptpctrl_base, __ATOMIC_RELAXED) != c_base));
    if (need_r || need_m || need_c) {
        g4usb_ptp_install_for_bases(need_r ? r_base : 0u, need_m ? m_base : 0u, need_c ? c_base : 0u);
    }
}

static inline void g4usb_bt_install_for_base(uintptr_t bt_base)
{
    if (bt_base == 0u) {
        return;
    }
    pthread_mutex_lock(&g_g4usb_ptp_spoof_mu);
    if (!g_g4usb_bt_hooked || g_g4usb_bt_base != bt_base) {
        int mock_mode = (g4usb_ptp_got_hook_cb != NULL);
        uint32_t pmask = mock_mode ? 0u : g4usb_bt_apply_mem_patches((uint8_t *)bt_base, NULL, NULL, 1);
        if (!mock_mode && !g4usb_orig_bsa_mgt_close) {
            g4usb_orig_bsa_mgt_close = (g4usb_bsa_mgt_close_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_MgtClose");
        }
        if (!mock_mode && !g4usb_orig_bsa_mgt_close) {
            g4usb_orig_bsa_mgt_close = (g4usb_bsa_mgt_close_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_MgtClose");
        }
        uintptr_t off = 0u;
        if (mock_mode || g4usb_orig_bsa_mgt_close != NULL) {
            off = g4hook_resolve_got_or_fallback(
                bt_base, "BSA_MgtClose", G4USB_BT_GOT_BSA_MGT_CLOSE, mock_mode);
            g4usb_ptp_apply_got_slot(bt_base, off,
                                     (void *)g4usb_hook_bsa_mgt_close,
                                     "libInfraBluetooth.so GOT[BSA_MgtClose]");
        }
        g_g4usb_bt_base = bt_base;
        g_g4usb_bt_hooked = 1;
        logf_("G4BLE_BT_STR_FIX: 已挂载 libInfraBluetooth.so (base=0x%lx, patch_mask=0x%x, mgt_close_got=0x%lx)",
              (unsigned long)bt_base, pmask, (unsigned long)off);
    }
    pthread_mutex_unlock(&g_g4usb_ptp_spoof_mu);
}

static inline void g4usb_ble_install_for_base(uintptr_t ble_base)
{
    if (ble_base == 0u) {
        return;
    }
    pthread_mutex_lock(&g_g4usb_ptp_spoof_mu);
    if (!g_g4usb_ble_adv_hooked || g_g4usb_ble_adv_base != ble_base) {
        int mock_mode = (g4usb_ptp_got_hook_cb != NULL);
        uint32_t pmask = mock_mode ? 0u : g4usb_bt_apply_mem_patches(NULL, (uint8_t *)ble_base, NULL, 1);
        if (!mock_mode && !g4usb_orig_ble_set_adv_data) {
            g4usb_orig_ble_set_adv_data = (g4usb_ble_set_adv_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothLowEnergy.so",
                "_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb");
        }
        if (!mock_mode && !g4usb_ble_set_pairing_enable) {
            g4usb_ble_set_pairing_enable = (g4usb_ble_set_pairing_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothLowEnergy.so",
                "_ZN29InfraBluetoothLowEnergyCommon16SetPairingEnableEb");
        }
        if (mock_mode || g4usb_orig_ble_set_adv_data != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                ble_base, "_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb",
                G4USB_BLE_GOT_SET_ADV_DATA, mock_mode);
            g4usb_ptp_apply_got_slot(ble_base, off,
                                     (void *)g4usb_hook_ble_set_adv_data,
                                     "libInfraBluetoothLowEnergy.so GOT[pvtCoreDmSetConfigAdvData]");
            g_g4usb_ble_adv_base = ble_base;
            g_g4usb_ble_adv_hooked = 1;
            logf_("G4BLE_ADV_SPOOF: 已挂载 libInfraBluetoothLowEnergy.so (base=0x%lx, got_off=0x%lx, pair_sym=%d, patch=0x%x)",
                  (unsigned long)ble_base, (unsigned long)off, g4usb_ble_set_pairing_enable != NULL ? 1 : 0, pmask);
        } else {
            logf_("G4BLE_ADV_SPOOF_WARN: 解析 pvtCoreDmSetConfigAdvData 失败，跳过 GOT[0x%x]",
                  G4USB_BLE_GOT_SET_ADV_DATA);
        }
    }
    pthread_mutex_unlock(&g_g4usb_ptp_spoof_mu);
}

static inline void g4usb_ble_btcore_install_for_base(uintptr_t btcore_base)
{
    if (btcore_base == 0u) {
        return;
    }
    pthread_mutex_lock(&g_g4usb_ptp_spoof_mu);
    if (!g_g4usb_ble_btcore_hooked || g_g4usb_ble_btcore_base != btcore_base) {
        int mock_mode = (g4usb_ptp_got_hook_cb != NULL);
        uint32_t pmask = mock_mode ? 0u : g4usb_bt_apply_mem_patches(NULL, NULL, (uint8_t *)btcore_base, 1);
        (void)pmask;
        if (!mock_mode && !g4usb_orig_bsa_dm_set_config) {
            g4usb_orig_bsa_dm_set_config = (g4usb_bsa_dm_set_config_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_DmSetConfig");
        }
        if (!mock_mode && !g4usb_orig_bsa_dm_set_config) {
            g4usb_orig_bsa_dm_set_config = (g4usb_bsa_dm_set_config_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_DmSetConfig");
        }
        if (mock_mode || g4usb_orig_bsa_dm_set_config != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "BSA_DmSetConfig", G4USB_BTCORE_GOT_BSA_DM_SET_CONFIG, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_ble_bsa_set_config,
                                     "libInfraBluetoothCore.so GOT[BSA_DmSetConfig]");
            g_g4usb_ble_btcore_base = btcore_base;
            g_g4usb_ble_btcore_hooked = 1;
            logf_("G4BLE_BSA_SPOOF: 已挂载 libInfraBluetoothCore.so (base=0x%lx, got_off=0x%lx, orig=%p)",
                  (unsigned long)btcore_base, (unsigned long)off, (void *)g4usb_orig_bsa_dm_set_config);
        } else {
            logf_("G4BLE_BSA_SPOOF_WARN: 解析 BSA_DmSetConfig 失败，跳过 GOT[0x%x]",
                  G4USB_BTCORE_GOT_BSA_DM_SET_CONFIG);
        }
        if (!mock_mode && !g4usb_orig_ble_se_app_reg) {
            g4usb_orig_ble_se_app_reg = (g4usb_ble_se_app_reg_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeAppRegister");
        }
        if (!mock_mode && !g4usb_orig_ble_se_app_reg) {
            g4usb_orig_ble_se_app_reg = (g4usb_ble_se_app_reg_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeAppRegister");
        }
        if (g4usb_orig_ble_se_app_reg != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "BSA_BleSeAppRegister", G4USB_BTCORE_GOT_BLE_SE_APP_REG, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_ble_se_app_reg,
                                     "libInfraBluetoothCore.so GOT[BSA_BleSeAppRegister]");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_rsp) {
            g4usb_orig_ble_se_send_rsp = (g4usb_ble_se_send_rsp_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeSendRsp");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_rsp) {
            g4usb_orig_ble_se_send_rsp = (g4usb_ble_se_send_rsp_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeSendRsp");
        }
        if (g4usb_orig_ble_se_send_rsp != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "BSA_BleSeSendRsp", G4USB_BTCORE_GOT_BLE_SE_SEND_RSP, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_ble_se_send_rsp,
                                     "libInfraBluetoothCore.so GOT[BSA_BleSeSendRsp]");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_ind) {
            g4usb_orig_ble_se_send_ind = (g4usb_ble_se_send_rsp_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeSendInd");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_ind) {
            g4usb_orig_ble_se_send_ind = (g4usb_ble_se_send_rsp_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeSendInd");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_ind_init) {
            g4usb_orig_ble_se_send_ind_init = (g4usb_ble_se_init_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeSendIndInit");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_ind_init) {
            g4usb_orig_ble_se_send_ind_init = (g4usb_ble_se_init_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeSendIndInit");
        }
        if (g4usb_orig_ble_se_send_ind != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "BSA_BleSeSendInd", G4USB_BTCORE_GOT_BLE_SE_SEND_IND, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_ble_se_send_ind,
                                     "libInfraBluetoothCore.so GOT[BSA_BleSeSendInd]");
        }
        if (!mock_mode && !g4usb_orig_ble_se_add_char) {
            g4usb_orig_ble_se_add_char = (g4usb_ble_se_add_char_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeAddChar");
        }
        if (!mock_mode && !g4usb_orig_ble_se_add_char) {
            g4usb_orig_ble_se_add_char = (g4usb_ble_se_add_char_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeAddChar");
        }
        if (!mock_mode && !g4usb_orig_ble_se_add_char_init) {
            g4usb_orig_ble_se_add_char_init = (g4usb_ble_se_init_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeAddCharInit");
        }
        if (!mock_mode && !g4usb_orig_ble_se_add_char_init) {
            g4usb_orig_ble_se_add_char_init = (g4usb_ble_se_init_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeAddCharInit");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_rsp_init) {
            g4usb_orig_ble_se_send_rsp_init = (g4usb_ble_se_init_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeSendRspInit");
        }
        if (!mock_mode && !g4usb_orig_ble_se_send_rsp_init) {
            g4usb_orig_ble_se_send_rsp_init = (g4usb_ble_se_init_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeSendRspInit");
        }
        if (!mock_mode && !g4usb_orig_ble_se_create_svc) {
            g4usb_orig_ble_se_create_svc = (g4usb_ble_se_create_svc_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeCreateService");
        }
        if (!mock_mode && !g4usb_orig_ble_se_create_svc) {
            g4usb_orig_ble_se_create_svc = (g4usb_ble_se_create_svc_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeCreateService");
        }
        if (g4usb_orig_ble_se_create_svc != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "BSA_BleSeCreateService", G4USB_BTCORE_GOT_BLE_SE_CREATE_SVC, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_ble_se_create_service,
                                     "libInfraBluetoothCore.so GOT[BSA_BleSeCreateService]");
        }
        if (!mock_mode && !g4usb_orig_ble_se_start_svc) {
            g4usb_orig_ble_se_start_svc = (g4usb_ble_se_start_svc_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_BleSeStartService");
        }
        if (!mock_mode && !g4usb_orig_ble_se_start_svc) {
            g4usb_orig_ble_se_start_svc = (g4usb_ble_se_start_svc_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_BleSeStartService");
        }
        if (g4usb_orig_ble_se_start_svc != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "BSA_BleSeStartService", G4USB_BTCORE_GOT_BLE_SE_START_SVC, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_ble_se_start_service,
                                     "libInfraBluetoothCore.so GOT[BSA_BleSeStartService]");
        }
        if (!mock_mode && !g4usb_orig_bt_start_proc_im) {
            g4usb_orig_bt_start_proc_im = (g4usb_bt_start_proc_im_fn_t)g4usb_ptp_resolve_sym(
                "libBTUtils.so", "_ZN8BTUtils_8CProcess17startProcessViaIMEt");
        }
        if (g4usb_orig_bt_start_proc_im != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "_ZN8BTUtils_8CProcess17startProcessViaIMEt",
                G4USB_BTCORE_GOT_START_PROC_IM, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_bt_start_proc_im,
                                     "libInfraBluetoothCore.so GOT[startProcessViaIM]");
        }
        if (!mock_mode && !g4usb_orig_bt_stop_proc) {
            g4usb_orig_bt_stop_proc = (g4usb_bt_stop_proc_fn_t)g4usb_ptp_resolve_sym(
                "libBTUtils.so", "_ZN8BTUtils_8CProcess11stopProcessEiPKc");
        }
        if (g4usb_orig_bt_stop_proc != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "_ZN8BTUtils_8CProcess11stopProcessEiPKc",
                G4USB_BTCORE_GOT_STOP_PROC, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_bt_stop_proc,
                                     "libInfraBluetoothCore.so GOT[stopProcess]");
        }
        if (!mock_mode && !g4usb_orig_bsa_mgt_close) {
            g4usb_orig_bsa_mgt_close = (g4usb_bsa_mgt_close_fn_t)g4usb_ptp_resolve_sym(
                "libInfraBluetoothCore.so", "BSA_MgtClose");
        }
        if (!mock_mode && !g4usb_orig_bsa_mgt_close) {
            g4usb_orig_bsa_mgt_close = (g4usb_bsa_mgt_close_fn_t)g4usb_ptp_resolve_sym(
                "libbsa.so", "BSA_MgtClose");
        }
        if (g4usb_orig_bsa_mgt_close != NULL) {
            uintptr_t off = g4hook_resolve_got_or_fallback(
                btcore_base, "BSA_MgtClose", G4USB_BTCORE_GOT_BSA_MGT_CLOSE, mock_mode);
            g4usb_ptp_apply_got_slot(btcore_base, off,
                                     (void *)g4usb_hook_bsa_mgt_close,
                                     "libInfraBluetoothCore.so GOT[BSA_MgtClose]");
        }
    }
    pthread_mutex_unlock(&g_g4usb_ptp_spoof_mu);
}

static inline void g4usb_try_install_ble_adv_spoof_hook(void)
{
    if (!g_g4usb_real_host_ready) {
        return;
    }
    uintptr_t c_base = g4usb_get_module_base("libInfraBluetoothCore.so");
    if (c_base != 0u &&
        (__atomic_load_n(&g_g4usb_ble_btcore_hooked, __ATOMIC_RELAXED) == 0 ||
         __atomic_load_n(&g_g4usb_ble_btcore_base, __ATOMIC_RELAXED) != c_base)) {
        g4usb_ble_btcore_install_for_base(c_base);
    }
    uintptr_t bt_base = g4usb_get_module_base("libInfraBluetooth.so");
    if (bt_base != 0u &&
        (__atomic_load_n(&g_g4usb_bt_hooked, __ATOMIC_RELAXED) == 0 ||
         __atomic_load_n(&g_g4usb_bt_base, __ATOMIC_RELAXED) != bt_base)) {
        g4usb_bt_install_for_base(bt_base);
    }
    uintptr_t b_base = g4usb_get_module_base("libInfraBluetoothLowEnergy.so");
    if (b_base != 0u) {
        if (__atomic_load_n(&g_g4usb_ble_adv_hooked, __ATOMIC_RELAXED) == 0 ||
            __atomic_load_n(&g_g4usb_ble_adv_base, __ATOMIC_RELAXED) != b_base) {
            g4usb_ble_install_for_base(b_base);
        }
    } else if (__atomic_load_n(&g_g4usb_ble_adv_hooked, __ATOMIC_RELAXED) == 0) {
        uint32_t wc = __atomic_add_fetch(&g_g4usb_ble_wait_logs, 1u, __ATOMIC_RELAXED);
        if (wc <= 4u) {
            logf_("G4BLE_ADV_SPOOF_WAIT: libInfraBluetoothLowEnergy.so 未在 /proc/self/maps 中 (#%u)", wc);
        }
    }
}

typedef void (*g4usb_ondemand_dlopen_cb_t)(const char *filename);
static g4usb_ondemand_dlopen_cb_t g4usb_on_ondemand_dlopen_cb = NULL;
static inline void g4usb_set_ondemand_dlopen_cb(g4usb_ondemand_dlopen_cb_t cb)
{
    g4usb_on_ondemand_dlopen_cb = cb;
}

static void *g4usb_hook_ondemand_dlopen(const char *filename, int flags)
{
    void *h = dlopen(filename, flags);
    if (h != NULL && filename != NULL) {
        if (strstr(filename, "libInfraRemote.so") != NULL ||
            strstr(filename, "libInfraMtpServer.so") != NULL ||
            strstr(filename, "libInfraPtpControl.so") != NULL) {
            g4usb_try_install_ptp_model_spoof_hooks();
        }
        if (strstr(filename, "libInfraBluetoothLowEnergy.so") != NULL ||
            strstr(filename, "libInfraBluetoothCore.so") != NULL ||
            strstr(filename, "libInfraBluetooth.so") != NULL) {
            g4usb_try_install_ble_adv_spoof_hook();
        }
        if (g4usb_on_ondemand_dlopen_cb != NULL) {
            g4usb_on_ondemand_dlopen_cb(filename);
        }
    }
    return h;
}

static inline void g4usb_install_ondemand_dlopen_hook(uintptr_t ondemand_base)
{
    int mock_mode = (g4usb_ptp_got_hook_cb != NULL);
    pthread_mutex_lock(&g_g4usb_ptp_spoof_mu);
    if (ondemand_base != 0u && !g_g4usb_ptp_ondemand_hooked) {
        uintptr_t off = g4hook_resolve_got_or_fallback(
            ondemand_base, "dlopen", G4USB_ONDEMAND_GOT_DLOPEN, mock_mode);
        g4usb_ptp_apply_got_slot(ondemand_base, off,
                                 (void *)g4usb_hook_ondemand_dlopen,
                                 "libOnDemandLoader.so GOT[dlopen]");
        g_g4usb_ptp_ondemand_hooked = 1;
        logf_("G4USB_PTP_SPOOF: 已挂钩 libOnDemandLoader.so GOT[dlopen] (base=0x%lx, got_off=0x%lx)",
              (unsigned long)ondemand_base, (unsigned long)off);
    }
    if (!mock_mode) {
        if (!g_g4usb_ptp_obj_dlopen_hooked) {
            uintptr_t obj_base = g4usb_get_module_base("libObj.so");
            if (obj_base != 0u) {
                uintptr_t off = g4hook_resolve_got_or_fallback(
                    obj_base, "dlopen", G4USB_OBJ_GOT_DLOPEN, 0);
                g4usb_ptp_apply_got_slot(obj_base, off,
                                         (void *)g4usb_hook_ondemand_dlopen,
                                         "libObj.so GOT[dlopen]");
                g_g4usb_ptp_obj_dlopen_hooked = 1;
                logf_("G4USB_PTP_SPOOF: 已挂钩 libObj.so GOT[dlopen] (base=0x%lx, got_off=0x%lx)",
                      (unsigned long)obj_base, (unsigned long)off);
            }
        }
        if (!g_g4usb_ptp_mwf_dlopen_hooked) {
            uintptr_t mwf_base = g4usb_get_module_base("libMWF.so");
            if (mwf_base != 0u) {
                uintptr_t off = g4hook_resolve_got_or_fallback(
                    mwf_base, "dlopen", G4USB_MWF_GOT_DLOPEN, 0);
                g4usb_ptp_apply_got_slot(mwf_base, off,
                                         (void *)g4usb_hook_ondemand_dlopen,
                                         "libMWF.so GOT[dlopen]");
                g_g4usb_ptp_mwf_dlopen_hooked = 1;
                logf_("G4USB_PTP_SPOOF: 已挂钩 libMWF.so GOT[dlopen] (base=0x%lx, got_off=0x%lx)",
                      (unsigned long)mwf_base, (unsigned long)off);
            }
        }
    }
    pthread_mutex_unlock(&g_g4usb_ptp_spoof_mu);
}

static int g4usb_hook_actionGConfigureFunc(void *fsm, int ev, void *param)
{
    void *ctrl = g_g4usb_usb_ctrl_this;
    uint32_t exp_before = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x94u) : g_g4usb_last_expected_mask;
    uint32_t st_before  = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x98u) : g_g4usb_last_started_mask;
    int rc = g4usb_orig_actionGConfigureFunc ? g4usb_orig_actionGConfigureFunc(fsm, ev, param) : 0;
    ctrl = g_g4usb_usb_ctrl_this;
    uint32_t exp_after = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x94u) : g_g4usb_last_expected_mask;
    uint32_t st_after  = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x98u) : g_g4usb_last_started_mask;
    g4usb_log("actionGConfigureFunc(ev=%d): mask before=(exp=0x%x,st=0x%x) after=(exp=0x%x,st=0x%x) rc=%d",
              ev, exp_before, st_before, exp_after, st_after, rc);
    g4usb_try_install_ptp_model_spoof_hooks();
    return rc;
}

static int g4usb_hook_actionGStartGadget(void *fsm, int ev, void *param)
{
    g4usb_log("actionGStartGadget 触发: fsm=%p ev=%d param=%p", fsm, ev, param);
    g4usb_try_install_ptp_model_spoof_hooks();
    int rc = g4usb_orig_actionGStartGadget ? g4usb_orig_actionGStartGadget(fsm, ev, param) : 0;
    g4usb_try_install_ptp_model_spoof_hooks();
    g4usb_log("actionGStartGadget 执行完毕: rc=%d", rc);
    return rc;
}

static int g4usb_hook_actionGStopGadget(void *fsm, int ev, void *param)
{
    void *ctrl = g_g4usb_usb_ctrl_this;
    uint32_t exp_before = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x94u) : g_g4usb_last_expected_mask;
    uint32_t st_before  = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x98u) : g_g4usb_last_started_mask;
    int rc = g4usb_orig_actionGStopGadget ? g4usb_orig_actionGStopGadget(fsm, ev, param) : 0;
    ctrl = g_g4usb_usb_ctrl_this;
    uint32_t exp_after = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x94u) : g_g4usb_last_expected_mask;
    uint32_t st_after  = ctrl ? *(uint32_t *)((uintptr_t)ctrl + 0x98u) : g_g4usb_last_started_mask;
    g4usb_log("actionGStopGadget(ev=%d): mask before=(exp=0x%x,st=0x%x) after=(exp=0x%x,st=0x%x) rc=%d",
              ev, exp_before, st_before, exp_after, st_after, rc);
    return rc;
}

typedef int (*g4usb_if_start_gadget_fn_t)(void *this_ptr, int mask, int param);
static g4usb_if_start_gadget_fn_t g4usb_orig_IfStartGadget = NULL;

static int g4usb_hook_IfStartGadget(void *this_ptr, int mask, int param)
{
    g4usb_try_install_ptp_model_spoof_hooks();
    int rc = g4usb_orig_IfStartGadget ? g4usb_orig_IfStartGadget(this_ptr, mask, param) : 0;
    g4usb_try_install_ptp_model_spoof_hooks();
    g4usb_log("UsbIfWrapper::StartGadget(mask=0x%x, param=%d) -> rc=%d", mask, param, rc);
    return rc;
}

/* ----------------------------------------------------------------------------
 * 7. 五代 appFw.so MSC 前置查询、UPM 保护、media_id_list 清洗与 BusPower 让权
 * ---------------------------------------------------------------------------- */

typedef int (*g4usb_media_by_attr_fn_t)(uint32_t *attr_in, uint32_t *resp_0x48);
static g4usb_media_by_attr_fn_t g4usb_orig_GetMediaIDByAttribute = NULL;

static inline int g4usb_is_simulate_id(uint32_t id)
{
    if (id == 0u || id == 0xffffffffu) {
        return 0;
    }
    if (g_g4usb_cached_simulate_media_id != 0u && id == g_g4usb_cached_simulate_media_id) {
        return 1;
    }
#ifdef G4HOST_BRIDGE_MEDIA_H
    if (g4media_is_simulate_media(id)) {
        return 1;
    }
#endif
    return 0;
}

static inline void g4usb_ensure_simulate_id_cached(void)
{
    if (g_g4usb_cached_simulate_media_id != 0u || !g4usb_orig_GetMediaIDByAttribute) {
        return;
    }
    uint32_t sim_attr = 0x27u;
    uint32_t sim_resp[18];
    memset(sim_resp, 0, sizeof(sim_resp));
    (void)g4usb_orig_GetMediaIDByAttribute(&sim_attr, sim_resp);
    if (sim_resp[0] > 0u && sim_resp[1] != 0u && sim_resp[1] != 0xffffffffu) {
        g_g4usb_cached_simulate_media_id = sim_resp[1];
#ifdef G4HOST_BRIDGE_MEDIA_H
        g4media_set_simulate_media_id(sim_resp[1]);
#endif
        g4usb_log("预缓存 SIMULATE media_id=0x%x (用于 attr=0x8 过滤)", sim_resp[1]);
    }
}

/* appFw.so @ 0x02b1afc8 -> GetMediaIDByAttribute(attr_in, resp_0x48) */
static int g4usb_hook_GetMediaIDByAttribute(uint32_t *attr_in, uint32_t *resp_0x48)
{
    uint32_t attr = attr_in ? *attr_in : 0u;
    if (!g_g4usb_real_host_ready || !g4usb_orig_GetMediaIDByAttribute) {
        if (resp_0x48) {
            memset(resp_0x48, 0, 0x48u); /* 含 +0x44 err_code 完整 0x48B 清零 */
        }
        g4usb_log("GetMediaIDByAttribute(QEMU安全路径): attr=0x%x -> 完整清零 0x48B", attr);
        return 0;
    }

    int rc = g4usb_orig_GetMediaIDByAttribute(attr_in, resp_0x48);
    if (resp_0x48) {
        uint32_t count = resp_0x48[0];
        uint32_t id0   = resp_0x48[1];
        uint32_t id1   = resp_0x48[2];
        uint32_t err   = resp_0x48[17]; /* +0x44 */
        g4usb_log("GetMediaIDByAttribute(attr=0x%x) -> rc=%d count=%u id=[0x%x,0x%x] err=0x%x",
                  attr, rc, count, id0, id1, err);

        if (attr == 0x27u) {
            /* SIMULATE (/nondev/simulate): 与 Slot1 严格隔离，绝不污染真实 SD 缓存 */
            if (count > 0u && id0 != 0u && id0 != 0xffffffffu) {
                g_g4usb_cached_simulate_media_id = id0;
#ifdef G4HOST_BRIDGE_MEDIA_H
                g4media_set_simulate_media_id(id0);
#endif
                g4usb_log("记录 SIMULATE media_id=0x%x (严格隔离，不写入 Slot1 缓存)", id0);
            }
        } else if (attr == 8u) {
            /* 若尚未感知 simulate_id，先查询一次 0x27 缓存，防止冷启动顺序倒置导致 0x4000 漏网 */
            g4usb_ensure_simulate_id_cached();
            /* Gen5 SLOT_1 (0x08) -> 跨代映射 Gen4 ADJ_SLOT_1 (0x48) / REMOVABLEMEDIA1 (0x42)，严禁映射到 0x27 */
            if (count > 0u && id0 != 0u && id0 != 0xffffffffu && !g4usb_is_simulate_id(id0)) {
                g_g4usb_cached_slot1_media_id = id0;
                g_g4usb_real_media_seen = 1;
#ifdef G4HOST_BRIDGE_MEDIA_H
                g4media_set_slot1_media_id(id0);
#endif
                g4usb_log("直接命中真实 Slot1 media_id=0x%x (attr=0x8)", id0);
            } else {
                static const uint32_t g4_slot1_attrs[2] = { 0x48u, 0x42u };
                uint32_t valid_ids[16];
                uint32_t valid_cnt = 0u;
                uint32_t hit_attr = 0u;

                for (size_t a = 0u; a < 2u && valid_cnt == 0u; a++) {
                    uint32_t probe_attr = g4_slot1_attrs[a];
                    uint32_t probe_resp[18];
                    memset(probe_resp, 0, sizeof(probe_resp));
                    (void)g4usb_orig_GetMediaIDByAttribute(&probe_attr, probe_resp);

                    uint32_t p_cnt = probe_resp[0];
                    if (p_cnt > 16u) {
                        p_cnt = 16u;
                    }
                    for (uint32_t i = 0u; i < p_cnt; i++) {
                        uint32_t cand_id = probe_resp[1u + i];
                        if (cand_id == 0u || cand_id == 0xffffffffu) {
                            continue;
                        }
                        if (g4usb_is_simulate_id(cand_id)) {
                            continue;
                        }
                        valid_ids[valid_cnt++] = cand_id;
                    }
                    if (valid_cnt > 0u) {
                        hit_attr = probe_attr;
                    }
                }

                if (valid_cnt > 0u) {
                    resp_0x48[0] = valid_cnt;
                    for (uint32_t i = 0u; i < valid_cnt; i++) {
                        resp_0x48[1u + i] = valid_ids[i];
                    }
                    for (uint32_t i = valid_cnt; i < 16u; i++) {
                        resp_0x48[1u + i] = 0u;
                    }
                    resp_0x48[17] = 0u;
                    err = 0u;
                    g_g4usb_cached_slot1_media_id = valid_ids[0];
                    g_g4usb_real_media_seen = 1;
#ifdef G4HOST_BRIDGE_MEDIA_H
                    g4media_set_slot1_media_id(valid_ids[0]);
#endif
                    g4usb_log("GetMediaIDByAttribute(attr=0x8) 跨代映射 attr=0x%x 命中 Slot1 (cnt=%u, id0=0x%x)",
                              hit_attr, valid_cnt, valid_ids[0]);
                } else {
                    memset(resp_0x48, 0, 0x48u);
                    err = 0u;
                    g_g4usb_real_media_seen = 0;
#ifdef G4HOST_BRIDGE_MEDIA_H
                    g_g4usb_cached_slot1_media_id = g4media_get_slot1_media_id();
#else
                    g_g4usb_cached_slot1_media_id = 0x00001000u;
#endif
                    g4usb_log("GetMediaIDByAttribute(attr=0x8) 探测 attr=0x48/0x42 无真实 Slot1");
                }
            }
        } else if (attr == 9u) {
            /* Gen5 SLOT_2 (0x09) -> 尝试 Gen4 ADJ_SLOT_2 (0x49)，单卡机无卡槽保持 count=0 并清零数组，绝不伪造或污染 Slot1 */
            if (count == 0u) {
                uint32_t probe_attr = 0x49u;
                uint32_t probe_resp[18];
                memset(probe_resp, 0, sizeof(probe_resp));
                (void)g4usb_orig_GetMediaIDByAttribute(&probe_attr, probe_resp);
                if (probe_resp[0] > 0u && probe_resp[1] != 0u && probe_resp[1] != 0xffffffffu &&
                    !g4usb_is_simulate_id(probe_resp[1])) {
                    uint32_t p_cnt = (probe_resp[0] > 16u) ? 16u : probe_resp[0];
                    resp_0x48[0] = p_cnt;
                    for (uint32_t i = 0u; i < p_cnt; i++) {
                        resp_0x48[1u + i] = probe_resp[1u + i];
                    }
                    for (uint32_t i = p_cnt; i < 16u; i++) {
                        resp_0x48[1u + i] = 0u;
                    }
                    resp_0x48[17] = 0u;
                    err = 0u;
                    g4usb_log("GetMediaIDByAttribute(attr=0x9) 映射 attr=0x49 命中 Slot2 (id0=0x%x)",
                              resp_0x48[1]);
                } else {
                    memset(resp_0x48, 0, 0x48u);
                    err = 0u;
                }
            }
        }

        /* 兜底清零 err 规避 0x02aeadd8 FATAL 断言 */
        if (err != 0u) {
            g4usb_log("警告: GetMediaIDByAttribute(attr=0x%x) 返回 err=0x%x，兜底清零 err 规避 0x02aeadd8 断言",
                      attr, err);
            resp_0x48[17] = 0u;
        }
    }
    return rc;
}

typedef int (*g4usb_media_mount_info_fn_t)(uint32_t *req, uint32_t *status_out);
static g4usb_media_mount_info_fn_t g4usb_orig_GetMediaMountInfo = NULL;

/* appFw.so @ 0x02b1b19c -> Cmd_11008 wrapper (bl #0x2b738c8, req={media_id, out_name}, status_out) */
static int g4usb_hook_GetMediaMountInfo(uint32_t *req, uint32_t *status_out)
{
    uint32_t media_id = req ? req[0] : 0u;
    if (!g_g4usb_real_host_ready || !g4usb_orig_GetMediaMountInfo) {
        if (status_out) {
            *status_out = 0u;
        }
        return 0;
    }
    int rc = g4usb_orig_GetMediaMountInfo(req, status_out);
    g4usb_log("Cmd_11008_02b1b19c(media_id=0x%x) -> rc=%d status=%u",
              media_id, rc, status_out ? *status_out : 0u);
    return rc;
}

typedef int (*g4usb_upm_set_fn_t)(uint32_t *req, uint32_t *err_out);
static g4usb_upm_set_fn_t g4usb_orig_UpmSet = NULL;

/* =========================================================================
 * 6b. DG5 USB MSC /dev/mmca 块设备容量预检与 libInfraMediaCommon.so 驱动接管
 * ========================================================================= */
#define G4USB_MMCA_DEV_PATH        "/dev/mmca"
#define G4USB_ARM_BLKGETSIZE64     0x80041272UL
#define G4USB_MMCA_PROLOG_OPEN     0x4ff0e92du
#define G4USB_MMCA_PROLOG_CLOSE    0x41f0e92du
#define G4USB_MMCA_CLOSE_DELTA     0x0000052cu

typedef int (*g4usb_mcmn_drv_open_fn_t)(const char *dev, uint32_t flags, void **out_handle);
typedef int (*g4usb_mcmn_drv_close_fn_t)(void *handle);

typedef struct {
    int  (*probe_cap)(const char *dev, uint64_t *out_bytes, int *out_stage);
    int  (*drv_open)(const char *dev, uint32_t flags, void **out_handle);
    int  (*drv_close)(void *handle);
    void (*sleep_us)(unsigned int usec);
} g4usb_msc_mmca_ops_t;

static volatile int                g_g4usb_mmca_drv_state  = 0; /* 0=IDLE, 1=OPENING, 2=OPEN, 3=CLOSING */
static void                       *g_g4usb_mmca_drv_handle = NULL;
static void                       *g_g4usb_mmca_dl_handle  = NULL;
static g4usb_mcmn_drv_close_fn_t   g_g4usb_mmca_close_fn   = NULL;
static const g4usb_msc_mmca_ops_t *g_g4usb_mmca_custom_ops = NULL;
static volatile int                g_g4usb_mmca_safe_mode  = 0;

static inline void g4usb_set_mmca_safe_mode(int safe_mode)
{
    __atomic_store_n(&g_g4usb_mmca_safe_mode, safe_mode ? 1 : 0, __ATOMIC_RELEASE);
}

static inline void g4usb_msc_set_mmca_ops(const g4usb_msc_mmca_ops_t *ops)
{
    g_g4usb_mmca_custom_ops = ops;
}

static inline int g4usb_msc_mmca_is_open(void)
{
    return (__atomic_load_n(&g_g4usb_mmca_drv_state, __ATOMIC_ACQUIRE) == 2) ? 1 : 0;
}

static inline int g4usb_msc_probe_mmca_once(const char *dev, uint64_t *out_bytes, int *out_stage)
{
    if (out_bytes) *out_bytes = 0ULL;
    if (out_stage) *out_stage = 1;
    if (g_g4usb_mmca_custom_ops && g_g4usb_mmca_custom_ops->probe_cap) {
        return g_g4usb_mmca_custom_ops->probe_cap(dev, out_bytes, out_stage);
    }
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
    int fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return -errno;
    }
    if (out_stage) *out_stage = 2;
    uint64_t bytes = 0ULL;
    unsigned long req_cmd = (unsigned long)G4USB_ARM_BLKGETSIZE64;
#if !defined(__arm__) && defined(BLKGETSIZE64)
    req_cmd = (unsigned long)BLKGETSIZE64;
#endif
    int irc = ioctl(fd, req_cmd, &bytes);
    int saved_err = (irc != 0) ? errno : 0;
    close(fd);
    if (irc != 0) {
        return -(saved_err ? saved_err : EIO);
    }
    if (out_bytes) *out_bytes = bytes;
    if (bytes == 0ULL || (bytes & 511ULL) != 0ULL) {
        return -EINVAL;
    }
    return 0;
}

static inline int g4usb_msc_is_retryable_mmca_err(int rc)
{
    return (rc == -ENXIO || rc == -EBUSY
#ifdef ENOMEDIUM
            || rc == -ENOMEDIUM
#else
            || rc == -123
#endif
    );
}

static inline int g4usb_msc_probe_mmca_cap(int step, uint64_t *out_bytes, int *out_stage)
{
    uint64_t bytes = 0ULL;
    int stage = 1;
    int rc = -EIO;
    for (int attempt = 0; attempt < 3; ++attempt) {
        rc = g4usb_msc_probe_mmca_once(G4USB_MMCA_DEV_PATH, &bytes, &stage);
        if (rc == 0) {
            break;
        }
        if (!g4usb_msc_is_retryable_mmca_err(rc) || attempt == 2) {
            break;
        }
        if (g_g4usb_mmca_custom_ops && g_g4usb_mmca_custom_ops->sleep_us) {
            g_g4usb_mmca_custom_ops->sleep_us(25000u);
        } else {
            usleep(25000);
        }
    }
    if (out_bytes) *out_bytes = bytes;
    if (out_stage) *out_stage = stage;
    g4usb_log("DG5_CAP step=%d stage=%d rc=%d bytes=%08x%08x",
              step, stage, rc, (unsigned)(bytes >> 32), (unsigned)(bytes & 0xffffffffULL));
    return rc;
}

static inline void g4usb_msc_release_mmca(const char *why)
{
    int expected = 2;
    if (!__atomic_compare_exchange_n(&g_g4usb_mmca_drv_state, &expected, 3, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }
    int rc = 0;
    void *hdl = g_g4usb_mmca_drv_handle;
    void *dlh = g_g4usb_mmca_dl_handle;
    g4usb_mcmn_drv_close_fn_t close_fn = g_g4usb_mmca_close_fn;
    g_g4usb_mmca_drv_handle = NULL;
    g_g4usb_mmca_dl_handle  = NULL;
    g_g4usb_mmca_close_fn   = NULL;

    if (hdl != NULL) {
        if (g_g4usb_mmca_custom_ops && g_g4usb_mmca_custom_ops->drv_close) {
            rc = g_g4usb_mmca_custom_ops->drv_close(hdl);
        } else if (close_fn != NULL) {
            rc = close_fn(hdl);
        }
    }
    if (dlh != NULL) {
        dlclose(dlh);
    }
    __atomic_store_n(&g_g4usb_mmca_drv_state, 0, __ATOMIC_RELEASE);
    g4usb_log("DG5_RELEASE why=%s rc=%d", why ? why : "?", rc);
}

static inline int g4usb_msc_prepare_mmca(void)
{
    if (__atomic_load_n(&g_g4usb_mmca_safe_mode, __ATOMIC_ACQUIRE) != 0) {
        return 0;
    }
    uint64_t bytes = 0ULL;
    int stage = 1;
    int rc = g4usb_msc_probe_mmca_cap(0, &bytes, &stage);
    if (rc == 0) {
        return 0;
    }
    if (!(stage == 1 && rc == -ENXIO)) {
        return rc;
    }

    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_g4usb_mmca_drv_state, &expected, 1, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return (expected == 2) ? g4usb_msc_probe_mmca_cap(1, &bytes, &stage) : -EBUSY;
    }

    void *dlh = NULL;
    g4usb_mcmn_drv_open_fn_t open_fn = NULL;
    g4usb_mcmn_drv_close_fn_t close_fn = NULL;
    if (g_g4usb_mmca_custom_ops && g_g4usb_mmca_custom_ops->drv_open && g_g4usb_mmca_custom_ops->drv_close) {
        open_fn = g_g4usb_mmca_custom_ops->drv_open;
        close_fn = g_g4usb_mmca_custom_ops->drv_close;
    } else {
        dlh = dlopen("libInfraMediaCommon.so", RTLD_LAZY | RTLD_NOLOAD);
        if (!dlh) {
            __atomic_store_n(&g_g4usb_mmca_drv_state, 0, __ATOMIC_RELEASE);
            g4usb_log("DG5_DRIVER open=-1 valid=0 (libInfraMediaCommon.so not loaded)");
            return -ENOENT;
        }
        open_fn  = (g4usb_mcmn_drv_open_fn_t)dlsym(dlh, "mcmn_drv_open");
        close_fn = (g4usb_mcmn_drv_close_fn_t)dlsym(dlh, "mcmn_drv_close");
        int valid = (open_fn != NULL && close_fn != NULL);
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
        if (valid) {
            uintptr_t oa = ((uintptr_t)open_fn) & ~(uintptr_t)1u;
            uintptr_t ca = ((uintptr_t)close_fn) & ~(uintptr_t)1u;
            uint32_t po = *(const volatile uint32_t *)oa;
            uint32_t pc = *(const volatile uint32_t *)ca;
            valid = (po == G4USB_MMCA_PROLOG_OPEN && pc == G4USB_MMCA_PROLOG_CLOSE &&
                     ca > oa && (ca - oa) == G4USB_MMCA_CLOSE_DELTA);
        }
#endif
        if (!valid) {
            dlclose(dlh);
            __atomic_store_n(&g_g4usb_mmca_drv_state, 0, __ATOMIC_RELEASE);
            g4usb_log("DG5_DRIVER open=-1 valid=0 (sym/prologue mismatch)");
            return -ENOENT;
        }
    }

    void *hdl = NULL;
    int orc = open_fn(G4USB_MMCA_DEV_PATH, 0u, &hdl);
    g4usb_log("DG5_DRIVER open=%d valid=%u", orc, (hdl != NULL) ? 1u : 0u);
    if (orc != 0 || hdl == NULL) {
        if (dlh) dlclose(dlh);
        __atomic_store_n(&g_g4usb_mmca_drv_state, 0, __ATOMIC_RELEASE);
        return (orc != 0) ? orc : -EIO;
    }

    g_g4usb_mmca_drv_handle = hdl;
    g_g4usb_mmca_dl_handle  = dlh;
    g_g4usb_mmca_close_fn   = close_fn;
    __atomic_store_n(&g_g4usb_mmca_drv_state, 2, __ATOMIC_RELEASE);

    rc = g4usb_msc_probe_mmca_cap(1, &bytes, &stage);
    if (rc == 0) {
        g4usb_log("DG5_DRIVER ready");
        return 0;
    }
    g4usb_msc_release_mmca("cap_fail");
    return rc;
}

/* appFw.so @ 0x02b1e450 -> infra_wrapper_upm(req, err_out) 防止 line 139 断言 */
static int g4usb_hook_UpmSet(uint32_t *req, uint32_t *err_out)
{
    uint32_t cmd = req ? req[0] : 0u;
    uint32_t arg = req ? req[1] : 0u;
    if (!g_g4usb_real_host_ready || !g4usb_orig_UpmSet) {
        if (err_out) {
            *err_out = 0u;
        }
        return 0;
    }
    if (cmd == 0u) {
        g4usb_msc_release_mmca("upm_exit");
    }
    int rc = g4usb_orig_UpmSet(req, err_out);
    uint32_t err = err_out ? *err_out : 0u;
    static volatile uint32_t s_upm_log_cnt = 0u;
    uint32_t c = __sync_add_and_fetch(&s_upm_log_cnt, 1u);
    if (c <= 8u || cmd == 0u || err != 0u) {
        g4usb_log("UpmSet(cmd=%u, arg=%u) -> rc=%d err=0x%x", cmd, arg, rc, err);
    }
    if (err_out && err != 0u) {
        g4usb_log("警告: UpmSet(cmd=%u, arg=%u) err=0x%x，兜底清零规避 line 139 断言", cmd, arg, err);
        *err_out = 0u;
    }
    return rc;
}

typedef int (*g4usb_msc_2arg_fn_t)(void *a0, void *a1);
static g4usb_msc_2arg_fn_t g4usb_orig_MscConfigureFunc  = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_MscImOpen         = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_MscStartOrExtCmd  = NULL;

/* appFw.so @ 0x02b1eb7c -> MscConfigureFunc(media_req[4], out) */
static int g4usb_hook_MscConfigureFunc(uint32_t *media_req, void *out)
{
    if (!g_g4usb_real_host_ready || !g4usb_orig_MscConfigureFunc) {
        if (out) {
            *(uint32_t *)out = 0u;
        }
        g4usb_log("MscConfigureFunc(QEMU安全路径): 直接返回成功");
        return 0;
    }

    /* 动作 A: 优雅停止四代自启动的 BusPower (054C:096F) 使 libUsbControl 回到 STATE_ID_STOP */
    g4usb_stop_buspower_if_active();

    /* 动作 B: 过滤无效 media_id (0 / 0xffffffff) 并去重，防止 DriveListMaking() 返回错误 1 */
    uint32_t raw0 = media_req ? media_req[0] : 0u;
    uint32_t raw1 = media_req ? media_req[1] : 0u;
    uint32_t raw2 = media_req ? media_req[2] : 0u;
    uint32_t raw_cnt = media_req ? media_req[3] : 0u;

    uint32_t clean_req[4] = { 0u, 0u, 0u, 0u };
    uint32_t scan_cnt = (raw_cnt > 3u) ? 3u : raw_cnt;
    uint32_t out_cnt = 0u;
    if (media_req) {
        for (uint32_t i = 0u; i < scan_cnt; i++) {
            uint32_t id = media_req[i];
            if (id == 0u || id == 0xffffffffu) {
                continue;
            }
            if (g_g4usb_cached_simulate_media_id != 0u && id == g_g4usb_cached_simulate_media_id) {
                continue;
            }
#ifdef G4HOST_BRIDGE_MEDIA_H
            if (g4media_is_simulate_media(id)) {
                continue;
            }
#endif
            bool dup = false;
            for (uint32_t j = 0u; j < out_cnt; j++) {
                if (clean_req[j] == id) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                clean_req[out_cnt++] = id;
            }
        }
    }

    uint32_t slot1_id = g_g4usb_cached_slot1_media_id;
    int phys_present = 1;
#ifdef G4HOST_BRIDGE_MEDIA_H
    slot1_id = g4media_get_slot1_media_id();
    phys_present = g4media_probe_phys_card_present_in_g4(slot1_id, NULL, 0u, NULL);
#else
    phys_present = (g_g4usb_real_media_seen != 0);
#endif

    /* 仅当确认物理卡在位时才在列表被滤空时补真实 Slot1；无卡时保持 n=0，严禁塞入假卡或 simulate */
    int used_fallback = 0;
    if (out_cnt == 0u && phys_present && (g_g4usb_real_media_seen != 0 || raw_cnt > 0u)) {
        clean_req[0] = slot1_id;
        out_cnt = 1u;
        used_fallback = 1;
    }
    clean_req[3] = out_cnt;

    g4usb_log("MscConfigureFunc: raw=[0x%x,0x%x,0x%x](n=%u) -> clean=[0x%x,0x%x,0x%x](n=%u, seen=%d, phys=%d)",
              raw0, raw1, raw2, raw_cnt, clean_req[0], clean_req[1], clean_req[2], clean_req[3],
              g_g4usb_real_media_seen, phys_present);

    if (phys_present && out_cnt > 0u) {
        (void)g4usb_msc_prepare_mmca();
    }

    int rc = g4usb_orig_MscConfigureFunc(clean_req, out);
    uint32_t out_err = out ? *(const volatile uint32_t *)out : 0u;
    if (out_cnt == 0u && !used_fallback && phys_present && (rc != 0 || out_err != 0u)) {
        clean_req[0] = slot1_id;
        clean_req[3] = 1u;
        g4usb_log("MscConfigureFunc 物理卡在位但 n=0 返回 rc=%d err=0x%x，尝试回退 Slot1=0x%x",
                  rc, out_err, clean_req[0]);
        rc = g4usb_orig_MscConfigureFunc(clean_req, out);
        out_err = out ? *(const volatile uint32_t *)out : 0u;
    }
    g4usb_log("MscConfigureFunc 调用完毕 -> rc=%d out_err=0x%x", rc, out_err);
    return rc;
}

/* 共享 MSC 2 参数 wrapper 包装辅助（QEMU 安全清零 out 并透传真机日志） */
static inline int g4usb_wrap_msc_2arg(const char *tag,
                                      g4usb_msc_2arg_fn_t orig_fn,
                                      void *a0,
                                      void *a1)
{
    if (!g_g4usb_real_host_ready || !orig_fn) {
        if (a1) {
            *(uint32_t *)a1 = 0u;
        }
        g4usb_log("%s(QEMU安全路径): 直接返回 0", tag);
        return 0;
    }
    int rc = orig_fn(a0, a1);
    uint32_t err = a1 ? *(const volatile uint32_t *)a1 : 0u;
    g4usb_log("%s -> rc=%d out=0x%x", tag, rc, err);
    return rc;
}

static g4usb_msc_2arg_fn_t g4usb_orig_MscImClose   = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_MscWrap6     = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_MscWrap10    = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_MscRegCb1    = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_MscRegCb2    = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_FsysUnmount  = NULL;
static g4usb_upm_set_fn_t  g4usb_orig_MscStartTimer = NULL;
static g4usb_upm_set_fn_t  g4usb_orig_MscStopTimer  = NULL;

static int g4usb_hook_MscImOpen(void *a0, void *a1)
{
    return g4usb_wrap_msc_2arg("MscImOpen(0x02b1eb10)", g4usb_orig_MscImOpen, a0, a1);
}

static int g4usb_hook_MscImClose(void *a0, void *a1)
{
    int rc = g4usb_wrap_msc_2arg("MscImClose(0x02b1eb34)", g4usb_orig_MscImClose, a0, a1);
    g4usb_msc_release_mmca("msc_close");
    return rc;
}

static int g4usb_hook_MscStartOrExtCmd(void *a0, void *a1)
{
    return g4usb_wrap_msc_2arg("MscStartOrExtCmd(0x02b1eba0)", g4usb_orig_MscStartOrExtCmd, a0, a1);
}

static int g4usb_hook_MscWrap6(void *a0, void *a1)
{
    return g4usb_wrap_msc_2arg("MscWrap6(0x02b1eb58)", g4usb_orig_MscWrap6, a0, a1);
}

static int g4usb_hook_MscWrap10(void *a0, void *a1)
{
    return g4usb_wrap_msc_2arg("MscWrap10(0x02b1ecc0)", g4usb_orig_MscWrap10, a0, a1);
}

static int g4usb_hook_MscRegCb1(void *a0, void *a1)
{
    return g4usb_wrap_msc_2arg("MscRegCb_stat_activated(0x02b1ed2c)", g4usb_orig_MscRegCb1, a0, a1);
}

static int g4usb_hook_MscRegCb2(void *a0, void *a1)
{
    return g4usb_wrap_msc_2arg("MscRegCb_conn_failed(0x02b1ed50)", g4usb_orig_MscRegCb2, a0, a1);
}

static int g4usb_hook_FsysUnmount(void *a0, void *a1)
{
    int rc = g4usb_wrap_msc_2arg("Fsys_Unmount(0x02b1b1e4)", g4usb_orig_FsysUnmount, a0, a1);
    if (g_g4usb_real_host_ready) {
        g4usb_log("Fsys_Unmount 详情: arg0=%p rc=%d caller=%p", a0, rc, __builtin_return_address(0));
    }
    return rc;
}

/* 保护 seq_0x297::run 内的 start_timer(0x02b1ea58) / stop_timer(0x02b1ea7c)，非 0 err 会直接触发 0x02bc3174 断言 */
static inline int g4usb_wrap_msc_timer(const char *tag,
                                       g4usb_upm_set_fn_t orig_fn,
                                       uint32_t *req,
                                       uint32_t *err_out)
{
    uint32_t tid = req ? req[0] : 0u;
    if (!g_g4usb_real_host_ready || !orig_fn) {
        if (err_out) {
            *err_out = 0u;
        }
        return 0;
    }
    int rc = orig_fn(req, err_out);
    uint32_t err = err_out ? *err_out : 0u;
    if (tid == 0xcu || tid == 0xdu || err != 0u) {
        g4usb_log("%s(timer_id=0x%x) -> rc=%d err=0x%x", tag, tid, rc, err);
    }
    if (err_out && err != 0u && (tid == 0xcu || tid == 0xdu)) {
        g4usb_log("警告: %s(timer_id=0x%x) err=0x%x，兜底清零规避 0x02bc3174 断言", tag, tid, err);
        *err_out = 0u;
    }
    return rc;
}

static int g4usb_hook_MscStartTimer(uint32_t *req, uint32_t *err_out)
{
    return g4usb_wrap_msc_timer("MscStartTimer(0x02b1ea58)", g4usb_orig_MscStartTimer, req, err_out);
}

static int g4usb_hook_MscStopTimer(uint32_t *req, uint32_t *err_out)
{
    return g4usb_wrap_msc_timer("MscStopTimer(0x02b1ea7c)", g4usb_orig_MscStopTimer, req, err_out);
}

/* ----------------------------------------------------------------------------
 * 7a. F6: Category 0x21 USB UVC/UAC Streaming Wrapper Hooks + BusPower Handover
 * ---------------------------------------------------------------------------- */

static g4usb_msc_2arg_fn_t g4usb_orig_UvcOpen        = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_UvcClose       = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_UvcStartCfg    = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_UvcStopCfg     = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_UvcStartStream = NULL;
static g4usb_msc_2arg_fn_t g4usb_orig_UvcStopStream  = NULL;

static inline void g4usb_set_uvc_streaming_enabled(int enable)
{
    __atomic_store_n(&g_g4usb_uvc_streaming_enabled, enable ? 1 : 0, __ATOMIC_RELEASE);
}

static inline int g4usb_get_uvc_state(void)
{
    return __atomic_load_n(&g_g4usb_uvc_state, __ATOMIC_ACQUIRE);
}

static inline int g4usb_wrap_uvc_2arg(const char *tag,
                                      g4usb_msc_2arg_fn_t orig_fn,
                                      void *a0,
                                      void *a1,
                                      int handoff_buspower,
                                      int target_state)
{
    int enabled = __atomic_load_n(&g_g4usb_uvc_streaming_enabled, __ATOMIC_ACQUIRE);
    if (!g_g4usb_real_host_ready || !orig_fn || !enabled) {
        if (a1) {
            *(uint32_t *)a1 = 0u;
        }
        if (!enabled) {
            __atomic_store_n(&g_g4usb_uvc_state, 0, __ATOMIC_RELEASE);
        }
        g4usb_log("%s(%s): 安全旁路返回 0", tag, enabled ? "QEMU" : "DISABLED");
        return 0;
    }
    if (handoff_buspower) {
        if (g_g4usb_pre_msc_flush_cb != NULL) {
            (void)g_g4usb_pre_msc_flush_cb();
        }
        g4usb_stop_buspower_if_active();
        __sync_add_and_fetch(&g_g4usb_uvc_buspower_handoffs, 1u);
    }
    int rc = orig_fn(a0, a1);
    uint32_t out_err = a1 ? *(const volatile uint32_t *)a1 : 0u;
    if (rc == 0) {
        __atomic_store_n(&g_g4usb_uvc_state, target_state, __ATOMIC_RELEASE);
    }
    g4usb_log("%s -> rc=%d out=0x%x state=%d", tag, rc, out_err, target_state);
    return rc;
}

static int g4usb_hook_UvcOpen(void *a0, void *a1)
{
    return g4usb_wrap_uvc_2arg("UvcOpen(0x02b1f430)", g4usb_orig_UvcOpen, a0, a1, 1, 1);
}

static int g4usb_hook_UvcClose(void *a0, void *a1)
{
    return g4usb_wrap_uvc_2arg("UvcClose(0x02b1f454)", g4usb_orig_UvcClose, a0, a1, 0, 0);
}

static int g4usb_hook_UvcStartCfg(void *a0, void *a1)
{
    return g4usb_wrap_uvc_2arg("UvcStartCfg(0x02b1f4c0)", g4usb_orig_UvcStartCfg, a0, a1, 1, 2);
}

static int g4usb_hook_UvcStopCfg(void *a0, void *a1)
{
    return g4usb_wrap_uvc_2arg("UvcStopCfg(0x02b1f4e4)", g4usb_orig_UvcStopCfg, a0, a1, 0, 1);
}

static int g4usb_hook_UvcStartStream(void *a0, void *a1)
{
    return g4usb_wrap_uvc_2arg("UvcStartStream(0x02b1f508)", g4usb_orig_UvcStartStream, a0, a1, 1, 3);
}

static int g4usb_hook_UvcStopStream(void *a0, void *a1)
{
    return g4usb_wrap_uvc_2arg("UvcStopStream(0x02b1f52c)", g4usb_orig_UvcStopStream, a0, a1, 0, 2);
}

/* ----------------------------------------------------------------------------
 * 7b. 五代 seq 0x297 / 0x294 / 0x298 调度链路穿透、冲突死锁自愈与执行监控
 * ---------------------------------------------------------------------------- */

typedef int (*g4usb_seq_enq_fn_t)(void *mgr, uint32_t a1, uint32_t a2);
typedef int (*g4usb_seq_disp_fn_t)(void *item);
typedef int (*g4usb_seq_0arg_fn_t)(void);
typedef int (*g4usb_seq_1arg_fn_t)(void *arg0);
typedef int (*g4usb_add_runq_fn_t)(void *mgr, void *seq_obj, uint32_t seq_id, uintptr_t arg3, uint32_t arg4);

static g4usb_seq_enq_fn_t  g4usb_orig_seq297_enq    = NULL;
static g4usb_seq_enq_fn_t  g4usb_orig_seq294_enq    = NULL;
static g4usb_seq_disp_fn_t g4usb_orig_seq297_disp   = NULL;
static g4usb_seq_disp_fn_t g4usb_orig_seq294_disp   = NULL;
static g4usb_seq_disp_fn_t g4usb_orig_seq298_disp   = NULL;
static g4usb_seq_0arg_fn_t g4usb_orig_queue_disp    = NULL;
static g4usb_add_runq_fn_t g4usb_orig_add_runq      = NULL;
static g4usb_seq_1arg_fn_t g4usb_orig_wait_conflict = NULL;
static g4usb_seq_1arg_fn_t g4usb_orig_seq297_run    = NULL;
static g4usb_seq_1arg_fn_t g4usb_orig_seq294_run    = NULL;

/* 确保全局序列开关 [appFw + 0x06e23080] 在 USB 入队时保持开启 */
static inline void g4usb_ensure_seq_gate_open(const char *who)
{
    if (!g_g4usb_app_base) {
        return;
    }
    volatile uint8_t *gate = (volatile uint8_t *)(g_g4usb_app_base + 0x06e23080u);
    if (*gate == 0u) {
        g4usb_log("警告: %s 检测到全局序列开关 [0x06e23080]==0，强制置 1", who);
        *gate = 1u;
    }
}

static int g4usb_hook_seq297_enq(void *mgr, uint32_t a1, uint32_t a2)
{
    g4usb_ensure_seq_gate_open("seq_0x297_enq");
    uint32_t cnt = __sync_add_and_fetch(&g_g4usb_seq297_enq_cnt, 1u);
    g_g4usb_seq297_pending = 1;
    g_g4usb_qdisp_stall_ticks = 0u;
    g4usb_log(">>> seq_0x297_enq(MSC_START) #%u: mgr=%p a1=%u a2=%u", cnt, mgr, a1, a2);
    return g4usb_orig_seq297_enq ? g4usb_orig_seq297_enq(mgr, a1, a2) : 0;
}

static int g4usb_hook_seq294_enq(void *mgr, uint32_t a1, uint32_t a2)
{
    g4usb_ensure_seq_gate_open("seq_0x294_enq");
    uint32_t cnt = __sync_add_and_fetch(&g_g4usb_seq294_enq_cnt, 1u);
    g_g4usb_seq297_pending = 1;
    g_g4usb_qdisp_stall_ticks = 0u;
    g4usb_log(">>> seq_0x294_enq(MTP_START) #%u: mgr=%p a1=%u a2=%u", cnt, mgr, a1, a2);
    return g4usb_orig_seq294_enq ? g4usb_orig_seq294_enq(mgr, a1, a2) : 0;
}

static int g4usb_hook_seq297_disp(void *item)
{
    uint32_t cnt = __sync_add_and_fetch(&g_g4usb_seq297_disp_cnt, 1u);
    uint32_t sid = item ? *(const volatile uint32_t *)item : 0u;
    uint32_t p1  = item ? *(const volatile uint32_t *)((uintptr_t)item + 4u) : 0u;
    uint8_t en   = item ? *(const volatile uint8_t *)((uintptr_t)item + 0x60u) : 0u;
    g_g4usb_seq297_pending = 0;
    g4usb_log(">>> seq_0x297_disp #%u: item=%p sid=0x%x p1=%u flag60=%u", cnt, item, sid, p1, en);
    return g4usb_orig_seq297_disp ? g4usb_orig_seq297_disp(item) : 0;
}

static int g4usb_hook_seq294_disp(void *item)
{
    uint32_t cnt = __sync_add_and_fetch(&g_g4usb_seq294_disp_cnt, 1u);
    uint32_t sid = item ? *(const volatile uint32_t *)item : 0u;
    g_g4usb_seq297_pending = 0;
    g4usb_log(">>> seq_0x294_disp #%u: item=%p sid=0x%x", cnt, item, sid);
    return g4usb_orig_seq294_disp ? g4usb_orig_seq294_disp(item) : 0;
}

static int g4usb_hook_seq298_disp(void *item)
{
    uint32_t cnt = __sync_add_and_fetch(&g_g4usb_seq298_disp_cnt, 1u);
    uint32_t sid = item ? *(const volatile uint32_t *)item : 0u;
    g4usb_log(">>> seq_0x298_disp(MSC_STOP) #%u: item=%p sid=0x%x", cnt, item, sid);
    return g4usb_orig_seq298_disp ? g4usb_orig_seq298_disp(item) : 0;
}

/* appFw.so @ 0x01c1cf78 -> 主队列派发器（0 参数），仅在待执行 USB 序列滞留时输出观测 */
static int g4usb_hook_queue_disp(void)
{
    int pending_before = g_g4usb_seq297_pending;
    int rc = g4usb_orig_queue_disp ? g4usb_orig_queue_disp() : 0;
    if (pending_before && g_g4usb_seq297_pending) {
        uint32_t ticks = __sync_add_and_fetch(&g_g4usb_qdisp_stall_ticks, 1u);
        if (ticks == 1u || ticks == 10u || ticks == 50u || ticks == 200u) {
            /* 检查 0x06e230a8 队列当前项数量与首项 seq_id/flag60（vector: [0]=begin, [1]=end） */
            uintptr_t q_base = g_g4usb_app_base ? (g_g4usb_app_base + 0x06e230a8u) : 0u;
            uint32_t q_cnt = 0u;
            uint32_t head_sid = 0u;
            uint8_t head_flag60 = 0u;
            if (q_base) {
                uintptr_t q_obj = *(const volatile uintptr_t *)q_base;
                if (q_obj > 0x10000u) {
                    const volatile uintptr_t *vec = (const volatile uintptr_t *)(q_obj + 8u);
                    uintptr_t beg = vec[0];
                    uintptr_t end = vec[1];
                    if (beg > 0x10000u && end >= beg && (end - beg) <= 0x1000u && ((end - beg) & 3u) == 0u) {
                        q_cnt = (uint32_t)((end - beg) >> 2);
                        if (q_cnt > 0u) {
                            uintptr_t sp_item = *(const volatile uintptr_t *)beg;
                            if (sp_item > 0x10000u) {
                                head_sid = *(const volatile uint32_t *)sp_item;
                                head_flag60 = *(const volatile uint8_t *)(sp_item + 0x60u);
                            }
                        }
                    }
                }
            }
            g4usb_log("警告: queue_disp(0x01c1cf78) 滞留 tick=%u (0x06e230a8 q_cnt=%u head_sid=0x%x flag60=%u)",
                      ticks, q_cnt, head_sid, head_flag60);
        }
    }
    return rc;
}

/* 判断是否为需重点护航的 USB 启停序列 */
static inline int g4usb_is_usb_seq_id(uint32_t sid)
{
    return (sid == 0x297u || sid == 0x294u || sid == 0x298u);
}

/* 检查 future_state+4 完成标记：非零表示冲突序列已结束（静态 vector 不会缩容） */
static inline int g4usb_wait_entry_active(const void *future_state)
{
    if (future_state != NULL &&
        *(const volatile uint32_t *)((const uint8_t *)future_state + 4u) != 0u) {
        return 0;
    }
    return 1;
}

/* 读取 seq_obj + 0xec/0xf0 的 12B 结构体 wait_list (stride=0xc，+0 future_ptr，+8 conflict_seq_id) */
static inline uint32_t g4usb_read_active_wait_list(
    const void *seq_obj, uint32_t *out_cids, uint32_t max_cids, uint32_t *out_total)
{
    if (out_total) {
        *out_total = 0u;
    }
    if (!seq_obj) {
        return 0u;
    }
    uintptr_t beg = (uintptr_t)(*(const volatile uint32_t *)((uintptr_t)seq_obj + 0xecu));
    uintptr_t end = (uintptr_t)(*(const volatile uint32_t *)((uintptr_t)seq_obj + 0xf0u));
    if (beg <= 0x10000u || end <= beg || (end - beg) > 0x1000u || ((end - beg) % 12u) != 0u) {
        return 0u;
    }
    uint32_t cnt = (uint32_t)((end - beg) / 12u);
    if (out_total) {
        *out_total = cnt;
    }
    uint32_t active = 0u;
    for (uint32_t i = 0u; i < cnt; i++) {
        uintptr_t e = beg + (uintptr_t)i * 12u;
        uint32_t fptr_raw = *(const volatile uint32_t *)(e + 0u);
        if (fptr_raw > 0x10000u && (sizeof(uintptr_t) != 4u || fptr_raw < 0xc0000000u)) {
            if (!g4usb_wait_entry_active((const void *)(uintptr_t)fptr_raw)) {
                continue;
            }
        }
        if (out_cids && active < max_cids) {
            out_cids[active] = *(const volatile uint32_t *)(e + 8u);
        }
        active++;
    }
    return active;
}

static inline uint32_t g4usb_read_wait_list(const void *seq_obj, uint32_t *out_cids, uint32_t max_cids)
{
    return g4usb_read_active_wait_list(seq_obj, out_cids, max_cids, NULL);
}

/* appFw.so @ 0x02a0e4f0 -> 完整 5 参数 add_runq(mgr, seq_obj, seq_id, arg3, arg4) */
static int g4usb_hook_add_runq(void *mgr, void *seq_obj, uint32_t seq_id, uintptr_t arg3, uint32_t arg4)
{
    int rc = g4usb_orig_add_runq ? g4usb_orig_add_runq(mgr, seq_obj, seq_id, arg3, arg4) : 0;
    if (g4usb_is_usb_seq_id(seq_id)) {
        uint32_t cids[4] = { 0u, 0u, 0u, 0u };
        uint32_t total = 0u;
        uint32_t wcnt = g4usb_read_active_wait_list(seq_obj, cids, 4u, &total);
        g4usb_log("add_runq(0x02a0e4f0): seq_id=0x%x seq_obj=%p arg3=0x%lx arg4=%u -> active=%u/%u [0x%x,0x%x] rc=%d",
                  seq_id, seq_obj, (unsigned long)arg3, arg4, wcnt, total, cids[0], cids[1], rc);
    }
    return rc;
}

/* appFw.so @ 0x028747a8 -> wait_conflict(seq_obj)：跳过已完成冲突条目，仅等待活跃冲突 (<=3s) */
static int g4usb_hook_wait_conflict(void *seq_obj)
{
    uint32_t sid = seq_obj ? *(const volatile uint32_t *)((uintptr_t)seq_obj + 4u) : 0u;
    if (!g4usb_is_usb_seq_id(sid)) {
        return g4usb_orig_wait_conflict ? g4usb_orig_wait_conflict(seq_obj) : 0;
    }

    if (g_g4usb_pre_msc_flush_cb != NULL) {
        (void)g_g4usb_pre_msc_flush_cb();
    }

    uint32_t cids[4] = { 0u, 0u, 0u, 0u };
    uint32_t total = 0u;
    uint32_t wcnt = g4usb_read_active_wait_list(seq_obj, cids, 4u, &total);
    if (wcnt == 0u) {
        g4usb_log("wait_conflict(0x028747a8): seq_id=0x%x 无活跃冲突等待 (total=%u)，直接放行 run()", sid, total);
        return g4usb_orig_wait_conflict ? g4usb_orig_wait_conflict(seq_obj) : 0;
    }

    uint32_t max_ms = __atomic_load_n(&g_g4usb_conflict_wait_max_ms, __ATOMIC_ACQUIRE);
    uint32_t step_ms = __atomic_load_n(&g_g4usb_conflict_step_ms, __ATOMIC_ACQUIRE);
    if (step_ms < 10u) step_ms = 10u;
    if (max_ms < step_ms) max_ms = step_ms;

    g4usb_log("wait_conflict(0x028747a8): seq_id=0x%x 被 %u/%u 个活跃冲突序列阻塞 [0x%x,0x%x,0x%x,0x%x]，开始轮询等待释放 (max=%u ms step=%u ms)",
              sid, wcnt, total, cids[0], cids[1], cids[2], cids[3], max_ms, step_ms);

    uint32_t waited_ms = 0u;
    while (waited_ms < max_ms) {
        usleep((useconds_t)step_ms * 1000u);
        waited_ms += step_ms;
        memset(cids, 0, sizeof(cids));
        wcnt = g4usb_read_active_wait_list(seq_obj, cids, 4u, &total);
        if (wcnt == 0u) {
            g4usb_log("wait_conflict(0x028747a8): seq_id=0x%x 活跃冲突已在 %u ms 后释放 (total=%u)，放行 run()",
                      sid, waited_ms, total);
            return g4usb_orig_wait_conflict ? g4usb_orig_wait_conflict(seq_obj) : 0;
        }
    }

    g4usb_log("wait_conflict_WARN(0x028747a8): seq_id=0x%x 等待 %u ms 后仍余 %u/%u 个活跃冲突序列 [0x%x,0x%x,0x%x,0x%x]，判定跨代僵死冲突并兜底放行",
              sid, waited_ms, wcnt, total, cids[0], cids[1], cids[2], cids[3]);
    return 0;
}

static int g4usb_hook_seq297_run(void *seq_obj)
{
    uint32_t cnt = __sync_add_and_fetch(&g_g4usb_seq297_run_cnt, 1u);
    g4usb_log(">>> seq_0x297::run(0x02aeac4c) ENTER #%u seq_obj=%p", cnt, seq_obj);
    int rc = g4usb_orig_seq297_run ? g4usb_orig_seq297_run(seq_obj) : 0;
    g4usb_log("<<< seq_0x297::run(0x02aeac4c) EXIT #%u rc=%d", cnt, rc);
    return rc;
}

static int g4usb_hook_seq294_run(void *seq_obj)
{
    uint32_t cnt = __sync_add_and_fetch(&g_g4usb_seq294_run_cnt, 1u);
    g4usb_log(">>> seq_0x294::run(0x02aeb894 MTP) ENTER #%u seq_obj=%p", cnt, seq_obj);
    int rc = g4usb_orig_seq294_run ? g4usb_orig_seq294_run(seq_obj) : 0;
    g4usb_log("<<< seq_0x294::run(0x02aeb894 MTP) EXIT #%u rc=%d", cnt, rc);
    return rc;
}

/* 替换 seq_dispatch_tbl[seq_id] 指针槽位的通用安全辅助函数（避免 2B 对齐跳板限制） */
static inline void *g4usb_patch_dispatch_slot(uintptr_t app_base,
                                              uint32_t seq_id,
                                              uintptr_t expected_fn_off,
                                              void *hook_fn,
                                              const char *name)
{
    uintptr_t slot_va = app_base + 0x0344e550u + (uintptr_t)seq_id * 4u;
    uintptr_t *slot = (uintptr_t *)slot_va;
    uintptr_t expected = app_base + expected_fn_off;
    if (*slot != expected) {
        g4usb_log("警告: %s slot(%p)=0x%lx != 期望 0x%lx，跳过槽位替换",
                  name, (void *)slot, (unsigned long)*slot, (unsigned long)expected);
        return NULL;
    }
    uintptr_t page = slot_va & ~4095u;
    if (mprotect((void *)page, 4096u * 2u, PROT_READ | PROT_WRITE) != 0) {
        g4usb_log("警告: %s slot(%p) mprotect 失败 errno=%d", name, (void *)slot, errno);
        return NULL;
    }
    void *orig = (void *)(*slot);
    *slot = (uintptr_t)hook_fn;
    __builtin___clear_cache((char *)slot, (char *)(slot + 1));
    g4usb_log("HOOK: %s slot(%p: 0x%lx -> %p) 替换成功",
              name, (void *)slot, (unsigned long)orig, hook_fn);
    return orig;
}

/* ----------------------------------------------------------------------------
 * 8. 通用 8B 前言校验并安装跳板的轻量辅助宏/函数
 * ---------------------------------------------------------------------------- */

static inline void *g4usb_install_tramp8_checked(uintptr_t addr,
                                                 const uint8_t sig[8],
                                                 void *hook_fn,
                                                 const char *name)
{
    if (memcmp((const void *)addr, sig, 8u) == 0) {
        return g4usb_make_thumb_trampoline_8(addr, hook_fn, name);
    }
    const uint8_t *b = (const uint8_t *)addr;
    g4usb_log("警告: %s (%p) 前言不匹配 (%02x %02x %02x %02x %02x %02x %02x %02x)，跳过跳板",
              name, (void *)addr, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
    return NULL;
}

/* ----------------------------------------------------------------------------
 * 9. 模块总入口：init_bridge_usb
 * ---------------------------------------------------------------------------- */

static inline void init_bridge_usb(uintptr_t app_base, uintptr_t usb_base)
{
    g4usb_log("=================================================");
    g4usb_log("启动 USB 模式与供电状态桥接层 (init_bridge_usb)");
    g4usb_log("=================================================");

    g_g4usb_app_base = app_base;

    /* 仅使用映射/RTLD_NOLOAD 探测已加载的 libUsbControl.so，禁止强行 dlopen 破坏 QEMU 环境 */
    if (!usb_base) {
        usb_base = g4usb_get_module_base("libUsbControl.so");
        if (!usb_base) {
            void *hUsb = dlopen("libUsbControl.so", RTLD_NOLOAD | RTLD_LAZY);
            if (hUsb) {
                usb_base = g4usb_get_module_base("libUsbControl.so");
                dlclose(hUsb);
            }
        }
    }
    g_g4usb_usb_base = usb_base;
    g_g4usb_ob5_base = g4usb_get_module_base("libOb5.so");
    g_g4usb_real_host_ready = (usb_base != 0u) ? 1 : 0;

    if (usb_base) {
        g4usb_log("检测到真机宿主 libUsbControl.so=0x%lx libOb5.so=0x%lx",
                  (unsigned long)usb_base, (unsigned long)g_g4usb_ob5_base);

        static const uint8_t sig_chk[8]      = { 0x90u, 0xb5u, 0x83u, 0xb0u, 0x04u, 0x46u, 0x00u, 0xafu };
        static const uint8_t sig_start[8]    = { 0xf0u, 0xb5u, 0x83u, 0xb0u, 0x00u, 0xafu, 0x14u, 0x46u };
        static const uint8_t sig_cfg_stop[8] = { 0xf0u, 0xb5u, 0x85u, 0xb0u, 0x00u, 0xafu, 0x14u, 0x46u };
        static const uint8_t sig_if_start[8] = { 0xb0u, 0xb5u, 0x84u, 0xb0u, 0x04u, 0x29u, 0x13u, 0x46u };
        static const uint8_t sig_jack[8]     = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x82u, 0xb0u, 0x00u, 0xafu };
        static const uint8_t sig_l2p[8]      = { 0xf8u, 0xb5u, 0x05u, 0x46u, 0xd0u, 0xf8u, 0xb8u, 0x40u };

        g4usb_orig_chkStartGadgetOK = (g4usb_chk_start_gadget_fn_t)g4usb_install_tramp8_checked(
            usb_base + 0x00010cc8u, sig_chk, (void *)g4usb_hook_chkStartGadgetOK, "libUsbControl:chkStartGadgetOK");

        g4usb_orig_actionGConfigureFunc = (g4usb_action_gadget_fn_t)g4usb_install_tramp8_checked(
            usb_base + 0x00011ee0u, sig_cfg_stop, (void *)g4usb_hook_actionGConfigureFunc, "libUsbControl:actionGConfigureFunc");

        g4usb_orig_actionGStopGadget = (g4usb_action_gadget_fn_t)g4usb_install_tramp8_checked(
            usb_base + 0x000120b0u, sig_cfg_stop, (void *)g4usb_hook_actionGStopGadget, "libUsbControl:actionGStopGadget");

        g4usb_orig_actionGStartGadget = (g4usb_action_gadget_fn_t)g4usb_install_tramp8_checked(
            usb_base + 0x000121d0u, sig_start, (void *)g4usb_hook_actionGStartGadget, "libUsbControl:actionGStartGadget");

        g4usb_orig_IfStartGadget = (g4usb_if_start_gadget_fn_t)g4usb_install_tramp8_checked(
            usb_base + 0x00012dc0u, sig_if_start, (void *)g4usb_hook_IfStartGadget, "libUsbControl:UsbIfWrapper::StartGadget");

        g4usb_orig_keyLocal2PhysCode = (g4usb_key_local2phys_fn_t)g4usb_install_tramp8_checked(
            usb_base + 0x00012b20u, sig_l2p, (void *)g4usb_hook_keyLocal2PhysCode, "libUsbControl:keyLocal2PhysCode");

        g4usb_orig_sendJackStatusToInput = (g4usb_send_jack_fn_t)g4usb_install_tramp8_checked(
            usb_base + 0x00012c6cu, sig_jack, (void *)g4usb_hook_sendJackStatusToInput, "libUsbControl:sendJackStatusToInput");

        /* 主动预解析四代 UsbControl 单例并探查初始 USB 插线状态（覆盖带线冷开机场景） */
        void *init_ctrl = g4usb_resolve_usb_ctrl_instance();
        int init_jack1 = g4usb_query_g4_jack_status(1u);
        int init_jack3 = g4usb_query_g4_jack_status(3u);
        g4usb_log("初始化探测 UsbControl 单例=%p: USB_JACK(1)=%d CHARGER(3)=%d",
                  init_ctrl, init_jack1, init_jack3);

        /* 安装 libOb5:InfraInput::GetPhyKeyStatus 与 GetPhyKeyStatusCache 校准跳板 */
        if (g_g4usb_ob5_base) {
            static const uint8_t sig_phy_key[8]       = { 0x2du, 0xe9u, 0xf0u, 0x43u, 0x95u, 0xb0u, 0x04u, 0xafu };
            static const uint8_t sig_phy_key_cache[8] = { 0xb0u, 0xb5u, 0x00u, 0xafu, 0x05u, 0x46u, 0x14u, 0x46u };
            g4usb_orig_ob5_GetPhyKeyStatus = (g4usb_ob5_get_phy_key_fn_t)g4usb_install_tramp8_checked(
                g_g4usb_ob5_base + 0x00207724u, sig_phy_key, (void *)g4usb_hook_ob5_GetPhyKeyStatus, "libOb5:GetPhyKeyStatus");
            g4usb_orig_ob5_GetPhyKeyStatusCache = (g4usb_ob5_get_phy_key_fn_t)g4usb_install_tramp8_checked(
                g_g4usb_ob5_base + 0x00208d30u, sig_phy_key_cache, (void *)g4usb_hook_ob5_GetPhyKeyStatusCache, "libOb5:GetPhyKeyStatusCache");
        }

        g4usb_install_ondemand_dlopen_hook(g4usb_get_module_base("libOnDemandLoader.so"));
        g4usb_try_install_ptp_model_spoof_hooks();
        g4usb_try_install_ble_adv_spoof_hook();
    } else {
        g4usb_log("当前为非真机宿主模式 (usb_base=0)，GetMedia/UPM 将走 QEMU 安全路径");
    }

    /* 为五代 appFw.so MSC/媒体查询/UPM wrapper 及 seq 0x297/0x294/0x298 调度链安装 4B 对齐安全跳板 */
    if (app_base) {
        static const uint8_t sig_wrap[8]   = { 0xb0u, 0xb5u, 0x05u, 0x46u, 0x00u, 0xafu, 0x0cu, 0x46u };
        static const uint8_t sig_gis[8]    = { 0xf8u, 0xb5u, 0x06u, 0x46u, 0x00u, 0x23u, 0x00u, 0xafu };
        static const uint8_t sig_enq[8]    = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x84u, 0xb0u, 0x00u, 0xafu };
        static const uint8_t sig_qdisp[8]  = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x8cu, 0xb0u, 0x22u, 0x20u };
        static const uint8_t sig_runq[8]   = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0x8fu, 0xb0u, 0x02u, 0xafu };
        static const uint8_t sig_wait[8]   = { 0xb0u, 0xb5u, 0x00u, 0xf1u, 0xecu, 0x04u, 0x82u, 0xb0u };
        static const uint8_t sig_297run[8] = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0xf3u, 0xb0u, 0x04u, 0x46u };
        static const uint8_t sig_294run[8] = { 0x2du, 0xe9u, 0xf0u, 0x4fu, 0xadu, 0xf5u, 0x45u, 0x7du };

        g4usb_orig_appfw_get_input_status = (g4usb_appfw_get_input_status_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x01c7a89cu, sig_gis, (void *)g4usb_hook_appfw_get_input_status, "appFw:get_input_status_01c7a89c");

        g4usb_orig_GetMediaIDByAttribute = (g4usb_media_by_attr_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1afc8u, sig_wrap, (void *)g4usb_hook_GetMediaIDByAttribute, "appFw:GetMediaIDByAttribute_02b1afc8");

        g4usb_orig_GetMediaMountInfo = (g4usb_media_mount_info_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1b19cu, sig_wrap, (void *)g4usb_hook_GetMediaMountInfo, "appFw:Cmd_11008_02b1b19c");

        g4usb_orig_FsysUnmount = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1b1e4u, sig_wrap, (void *)g4usb_hook_FsysUnmount, "appFw:FsysUnmount_02b1b1e4");

        g4usb_orig_UpmSet = (g4usb_upm_set_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1e450u, sig_wrap, (void *)g4usb_hook_UpmSet, "appFw:UpmSet_02b1e450");

        g4usb_orig_MscStartTimer = (g4usb_upm_set_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1ea58u, sig_wrap, (void *)g4usb_hook_MscStartTimer, "appFw:MscStartTimer_02b1ea58");

        g4usb_orig_MscStopTimer = (g4usb_upm_set_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1ea7cu, sig_wrap, (void *)g4usb_hook_MscStopTimer, "appFw:MscStopTimer_02b1ea7c");

        g4usb_orig_MscImOpen = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1eb10u, sig_wrap, (void *)g4usb_hook_MscImOpen, "appFw:MscImOpen_02b1eb10");

        g4usb_orig_MscImClose = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1eb34u, sig_wrap, (void *)g4usb_hook_MscImClose, "appFw:MscImClose_02b1eb34");

        g4usb_orig_MscWrap6 = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1eb58u, sig_wrap, (void *)g4usb_hook_MscWrap6, "appFw:MscWrap6_02b1eb58");

        g4usb_orig_MscConfigureFunc = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1eb7cu, sig_wrap, (void *)g4usb_hook_MscConfigureFunc, "appFw:MscConfigureFunc_02b1eb7c");

        g4usb_orig_MscStartOrExtCmd = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1eba0u, sig_wrap, (void *)g4usb_hook_MscStartOrExtCmd, "appFw:MscStartOrExtCmd_02b1eba0");

        g4usb_orig_MscWrap10 = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1ecc0u, sig_wrap, (void *)g4usb_hook_MscWrap10, "appFw:MscWrap10_02b1ecc0");

        g4usb_orig_MscRegCb1 = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1ed2cu, sig_wrap, (void *)g4usb_hook_MscRegCb1, "appFw:MscRegCb1_02b1ed2c");

        g4usb_orig_MscRegCb2 = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1ed50u, sig_wrap, (void *)g4usb_hook_MscRegCb2, "appFw:MscRegCb2_02b1ed50");

        /* F6: Category 0x21 USB UVC/UAC Streaming Wrapper Hooks */
        g4usb_orig_UvcOpen = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1f430u, sig_wrap, (void *)g4usb_hook_UvcOpen, "appFw:UvcOpen_02b1f430");

        g4usb_orig_UvcClose = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1f454u, sig_wrap, (void *)g4usb_hook_UvcClose, "appFw:UvcClose_02b1f454");

        g4usb_orig_UvcStartCfg = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1f4c0u, sig_wrap, (void *)g4usb_hook_UvcStartCfg, "appFw:UvcStartCfg_02b1f4c0");

        g4usb_orig_UvcStopCfg = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1f4e4u, sig_wrap, (void *)g4usb_hook_UvcStopCfg, "appFw:UvcStopCfg_02b1f4e4");

        g4usb_orig_UvcStartStream = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1f508u, sig_wrap, (void *)g4usb_hook_UvcStartStream, "appFw:UvcStartStream_02b1f508");

        g4usb_orig_UvcStopStream = (g4usb_msc_2arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02b1f52cu, sig_wrap, (void *)g4usb_hook_UvcStopStream, "appFw:UvcStopStream_02b1f52c");

        /* 全链路穿透：seq 0x297 / 0x294 入队 -> 主队列派发 -> thread[5] 冲突等待解除 -> run() */
        g4usb_orig_seq297_enq = (g4usb_seq_enq_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x01c23aa4u, sig_enq, (void *)g4usb_hook_seq297_enq, "appFw:seq_0x297_enq_01c23aa4");

        g4usb_orig_seq294_enq = (g4usb_seq_enq_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x01c23c00u, sig_enq, (void *)g4usb_hook_seq294_enq, "appFw:seq_0x294_enq_01c23c00");

        g4usb_orig_seq297_disp = (g4usb_seq_disp_fn_t)g4usb_patch_dispatch_slot(
            app_base, 0x297u, 0x01bebbcfu, (void *)g4usb_hook_seq297_disp, "appFw:seq_0x297_disp");

        g4usb_orig_seq294_disp = (g4usb_seq_disp_fn_t)g4usb_patch_dispatch_slot(
            app_base, 0x294u, 0x01bebc23u, (void *)g4usb_hook_seq294_disp, "appFw:seq_0x294_disp");

        g4usb_orig_seq298_disp = (g4usb_seq_disp_fn_t)g4usb_patch_dispatch_slot(
            app_base, 0x298u, 0x01bebbb3u, (void *)g4usb_hook_seq298_disp, "appFw:seq_0x298_disp");

        g4usb_orig_queue_disp = (g4usb_seq_0arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x01c1cf78u, sig_qdisp, (void *)g4usb_hook_queue_disp, "appFw:queue_disp_01c1cf78");

        g4usb_orig_add_runq = (g4usb_add_runq_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02a0e4f0u, sig_runq, (void *)g4usb_hook_add_runq, "appFw:add_runq_02a0e4f0");

        g4usb_orig_wait_conflict = (g4usb_seq_1arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x028747a8u, sig_wait, (void *)g4usb_hook_wait_conflict, "appFw:wait_conflict_028747a8");

        g4usb_orig_seq297_run = (g4usb_seq_1arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02aeac4cu, sig_297run, (void *)g4usb_hook_seq297_run, "appFw:seq_0x297_run_02aeac4c");

        g4usb_orig_seq294_run = (g4usb_seq_1arg_fn_t)g4usb_install_tramp8_checked(
            app_base + 0x02aeb894u, sig_294run, (void *)g4usb_hook_seq294_run, "appFw:seq_0x294_run_02aeb894");
    } else {
        g4usb_log("警告: app_base 为空，跳过 appFw.so MSC 桥接跳板");
    }

    g4usb_log("=================================================");
    g4usb_log("USB 模式与供电状态桥接层初始化完成 (real_host=%d)", g_g4usb_real_host_ready);
    g4usb_log("=================================================");
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_USB_H */
