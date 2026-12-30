#ifndef G4HOST_BRIDGE_INPUT_H
#define G4HOST_BRIDGE_INPUT_H

/**
 * @file g4host_bridge_input.h
 * @brief 模块 6：输入子系统与真机触屏/按键/电源桥接层 (Phase 2 实现)
 * 
 * 核心功能：
 * 1. 彻底解决“修复 UI 卡顿后触屏不能使用”的严重退化：
 *    - 查明并制止对四代硬件触控驱动线程 I-TpMain (0x007b002b) 的错误哨兵清退；
 *    - 主动激活四代 InfraTp 硬件总开关 SetTpEventSw(true) 与 Raw 事件流 SetTpRawEvent(true)；
 *    - 拦截 libObj:InputService::callback_tp_raw (0x11cb75)，解析 (x, y) 坐标与动作类型 (Down/Move/Up)；
 *    - 桥接注入五代 WindowSurface (postMouseMove / postMousePress / postMouseRelease) 并推入 g_touch_q，
 *      加入节流实机触屏坐标诊断日志；
 * 2. 物理按键精准转译：
 *    - 覆盖 Fn (0x7095)、C1 (0x0066)、Play (0x01f7)、Delete (0x01f8)、Disp (0x01f9)、Menu (0x01ab)、
 *      Center (0x01ac)、方向键 (0x0003/0x0030/0x0015/0x01af)、快门 S1/S2、录制 REC；
 * 3. 二段拨动电源开关 (SLIKEY_SLI_POWER_OFF 0x01d2) 转换：
 *    - 识别拨片拨到 OFF，立即合成并双发五代 EVENT_INPUT_TACT_POWER_ON (0x020f0005) 与
 *      EVENT_INPUT_TACT_POWER_OFF (0x020f0006)，促使五代状态机平稳进入 [Master][Shutdown] 关机！
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/time.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 宿主环境基础工具声明 */
#ifndef G4HOST_TOOL_DECLS
#define G4HOST_TOOL_DECLS
static void logf_(const char *fmt, ...);
static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name);
#endif

#ifndef G5_EV_TACT_POWER_ON
#define G5_EV_TACT_POWER_ON  0x020f0005u
#define G5_EV_TACT_POWER_OFF 0x020f0004u
#endif

#ifndef G5_EV_TACT_EXPOSURE_MODE_ON
#define G5_EV_TACT_EXPOSURE_MODE_ON   0x02240001u
#define G5_EV_TACT_EXPOSURE_MODE_OFF  0x0216008eu
#define G5_EV_TACT_TELE_ON            0x020f00e7u
#define G5_EV_TACT_TELE_OFF           0x020f00e9u
#define G5_EV_TACT_WIDE_ON            0x020f00eau
#define G5_EV_TACT_WIDE_OFF           0x020f00ecu
#endif

/* ZV-E10 顶部 Still/Movie/S&Q 模式键与 W/T 变焦杆硬件原码解析 */
static inline int g4input_resolve_vlog_raw_key(
    uint32_t raw_code, int32_t status, uint32_t custom_mode_code,
    int has_appfw_mode, int has_appfw_tele, int has_appfw_wide,
    uint32_t *out_forward_raw_code, uint32_t *out_g5_ev)
{
    if (custom_mode_code != 0u && raw_code == custom_mode_code) {
        if (raw_code != 0x01c0u || !has_appfw_mode) {
            if (out_forward_raw_code) *out_forward_raw_code = 0x01c0u;
            if (out_g5_ev) *out_g5_ev = (status != 0) ? G5_EV_TACT_EXPOSURE_MODE_ON : G5_EV_TACT_EXPOSURE_MODE_OFF;
            return 1;
        }
        return 0;
    }
    if (raw_code == 0x0021u && !has_appfw_tele) {
        if (out_forward_raw_code) *out_forward_raw_code = 0x0021u;
        if (out_g5_ev) *out_g5_ev = (status != 0) ? G5_EV_TACT_TELE_ON : G5_EV_TACT_TELE_OFF;
        return 1;
    }
    if (raw_code == 0x001fu && !has_appfw_wide) {
        if (out_forward_raw_code) *out_forward_raw_code = 0x001fu;
        if (out_g5_ev) *out_g5_ev = (status != 0) ? G5_EV_TACT_WIDE_ON : G5_EV_TACT_WIDE_OFF;
        return 1;
    }
    return 0;
}

/* ZV-E10 侧翻屏霍尔姿态事件原码 (逻辑码 0x01bb..0x01bf 与 libOb5 物理码 0x70ff/0x7102..0x7105) */
#define G4INPUT_RAW_PANEL_POS_CLOSE   0x01bbu
#define G4INPUT_RAW_PANEL_FLIP_V      0x01bcu
#define G4INPUT_RAW_PANEL_FLIP_H      0x01bdu
#define G4INPUT_RAW_PANEL_POS_SIDEWAY 0x01beu
#define G4INPUT_RAW_PANEL_HINGE_DET   0x01bfu
#define G4INPUT_PHY_PANEL_POSTURE     0x70ffu
#define G4INPUT_PHY_PANEL_SELFIE_180  0x7102u
#define G4INPUT_PHY_PANEL_NORMAL_REAR 0x7103u
#define G4INPUT_PHY_PANEL_CLOSE_IN    0x7104u
#define G4INPUT_PHY_PANEL_HINGE_OPEN  0x7105u

#define G4DISP_PANEL_FLAG_CLOSE   (1u << 0)
#define G4DISP_PANEL_FLAG_FLIP_V  (1u << 1)
#define G4DISP_PANEL_FLAG_FLIP_H  (1u << 2)
#define G4DISP_PANEL_FLAG_SIDEWAY (1u << 3)
#define G4DISP_PANEL_FLAG_HINGE   (1u << 4)

typedef struct {
    int      baseline_valid;
    uint32_t baseline_rot;
    int      last_raw_valid;
    uint32_t last_raw_rot;
    uint32_t last_out_rot;
    uint32_t flip_flags;
} g4disp_osd_rot_state_t;

static inline void g4disp_osd_rot_reset(g4disp_osd_rot_state_t *st)
{
    if (st) memset(st, 0, sizeof(*st));
}

static inline int g4disp_update_panel_flip_flags(g4disp_osd_rot_state_t *st, uint32_t raw_code, int32_t status)
{
    if (!st) return 0;
    if (raw_code == G4INPUT_PHY_PANEL_POSTURE) {
        /* ZV-E10 0x70ff 3-bit 硬件快照 = (0x7104<<2) | (0x7102<<1) | 0x7103:
         * 1=贴机背正向, 0=侧翻展开正向, 2=侧翻自拍180°, 4/6=扣合朝内 */
        if (status == 2) st->flip_flags |= G4DISP_PANEL_FLAG_FLIP_H;
        else             st->flip_flags &= ~G4DISP_PANEL_FLAG_FLIP_H;
        if (status >= 0 && ((uint32_t)status & 4u) != 0u) st->flip_flags |= G4DISP_PANEL_FLAG_CLOSE;
        else                                              st->flip_flags &= ~G4DISP_PANEL_FLAG_CLOSE;
        if (status >= 0 && ((uint32_t)status & 1u) != 0u) st->flip_flags |= G4DISP_PANEL_FLAG_FLIP_V;
        else                                              st->flip_flags &= ~G4DISP_PANEL_FLAG_FLIP_V;
        return 1;
    }
    uint32_t bit = 0u;
    switch (raw_code) {
        case G4INPUT_RAW_PANEL_POS_CLOSE:
        case G4INPUT_PHY_PANEL_CLOSE_IN:    bit = G4DISP_PANEL_FLAG_CLOSE;   break;
        case G4INPUT_RAW_PANEL_FLIP_V:
        case G4INPUT_PHY_PANEL_NORMAL_REAR: bit = G4DISP_PANEL_FLAG_FLIP_V;  break;
        case G4INPUT_RAW_PANEL_FLIP_H:
        case G4INPUT_PHY_PANEL_SELFIE_180:  bit = G4DISP_PANEL_FLAG_FLIP_H;  break;
        case G4INPUT_RAW_PANEL_POS_SIDEWAY: bit = G4DISP_PANEL_FLAG_SIDEWAY; break;
        case G4INPUT_RAW_PANEL_HINGE_DET:
        case G4INPUT_PHY_PANEL_HINGE_OPEN:  bit = G4DISP_PANEL_FLAG_HINGE;   break;
        default: return 0;
    }
    if (status != 0) {
        st->flip_flags |= bit;
    } else {
        st->flip_flags &= ~bit;
    }
    return 1;
}

static inline void g4disp_osd_rot_reanchor(g4disp_osd_rot_state_t *st, int is_selfie)
{
    if (!st) return;
    if (st->last_raw_valid) {
        st->baseline_rot = is_selfie ? ((st->last_raw_rot ^ 3u) & 0x3u) : (st->last_raw_rot & 0x3u);
        st->baseline_valid = 1;
    } else {
        st->baseline_valid = 0;
        st->baseline_rot = 0u;
    }
}

static inline uint32_t g4disp_compute_osd_desc5_ex(
    g4disp_osd_rot_state_t *st, uint32_t desc5, int enable_xor, int known_selfie, int *out_changed)
{
    if (out_changed) *out_changed = 0;
    uint32_t raw_rot = desc5 & 0x3u;
    uint32_t out_rot = 0u;

    if (!st) {
        return desc5 & ~0x3u;
    }

    if (!enable_xor) {
        if (!st->last_raw_valid || st->last_raw_rot != raw_rot || st->last_out_rot != 0u) {
            if (out_changed) *out_changed = 1;
        }
        st->last_raw_valid = 1;
        st->last_raw_rot = raw_rot;
        st->last_out_rot = 0u;
        return desc5 & ~0x3u;
    }

    if (!st->baseline_valid) {
        /* 仅当开机已知处于自拍 180° 态时，将基线锚定为 raw_rot^3 以保证首帧输出 3(180°)，
         * 避免合盖/直接翻屏开机时把翻转态错锚定为 0° 导致上下画面颠倒。 */
        st->baseline_rot = (known_selfie != 0) ? ((raw_rot ^ 3u) & 0x3u) : raw_rot;
        st->baseline_valid = 1;
    }
    out_rot = (raw_rot ^ st->baseline_rot) & 0x3u;
    if (!st->last_raw_valid || st->last_raw_rot != raw_rot || st->last_out_rot != out_rot) {
        if (out_changed) *out_changed = 1;
    }
    st->last_raw_valid = 1;
    st->last_raw_rot = raw_rot;
    st->last_out_rot = out_rot;
    return (desc5 & ~0x3u) | out_rot;
}

static inline uint32_t g4disp_compute_osd_desc5(
    g4disp_osd_rot_state_t *st, uint32_t desc5, int enable_xor, int *out_changed)
{
    return g4disp_compute_osd_desc5_ex(st, desc5, enable_xor, 0, out_changed);
}

static inline void g4disp_compute_tp_dirs(
    uint8_t base_dir0, uint8_t base_dir1, uint32_t out_rot, int enable_tp_xor,
    uint8_t *out_dir0, uint8_t *out_dir1)
{
    uint8_t d0 = base_dir0;
    uint8_t d1 = base_dir1;
    if (enable_tp_xor) {
        d0 ^= (uint8_t)(out_rot & 1u);
        d1 ^= (uint8_t)((out_rot >> 1) & 1u);
    }
    if (out_dir0) *out_dir0 = d0;
    if (out_dir1) *out_dir1 = d1;
}

/* 前向声明宿主已有按键注入接口（与宿主 static 保持完全一致） */
static int g5_send_internal_event(uint32_t ev_id);
static int g5_inject_g4_key(uint32_t g4_code, int is_press);

/* 四代通用输入事件结构体 (24 字节) */
typedef struct {
    uint32_t header;     /* 0x00: 事件头 */
    uint32_t reserved;   /* 0x04: 保留/通道 */
    uint32_t keycode;    /* 0x08: 键码/事件类型 */
    int32_t  status;     /* 0x0C: 状态/按压标志 (1=Press, 0=Release, or signed delta) */
    uint32_t timestamp;  /* 0x10: 时间戳 */
    uint32_t extra;      /* 0x14: 附加数据 */
} g4input_infra_event_t;

/* 内部状态记录 */
static volatile uint32_t g4input_power_switch_state = 1; /* 1=ON, 0=OFF */

/**
 * @brief 四代物理按键/电源拨片过滤与转译分发
 */
static inline int g4input_process_key_event(uint32_t keycode, int32_t status)
{
    /* 1. 二段机械拨动电源开关特殊处理 */
    if (keycode == 0x01d2u) { /* SLIKEY_SLI_POWER_OFF: 拨片拨至 OFF */
        g4input_power_switch_state = 0;
        logf_("[G4INPUT] >>> 检测到电源拨片拨至 OFF (0x01d2)！触发五代安全关机流程 <<<");
        /* 合成五代 EVENT_INPUT_TACT_POWER_ON (0x020f0005) 与 EVENT_INPUT_TACT_POWER_OFF (0x020f0004) */
        g5_send_internal_event(G5_EV_TACT_POWER_ON);
        usleep(30000); /* 30ms 脉宽 */
        g5_send_internal_event(G5_EV_TACT_POWER_OFF);
        return 1;
    } else if (keycode == 0x01d1u) { /* SLIKEY_SLI_POWER: 拨片拨至 ON */
        g4input_power_switch_state = 1;
        logf_("[G4INPUT] 电源拨片处于 ON 状态 (0x01d1)");
        return 1;
    } else if (keycode == 0x0002u) { /* KEY_TACT_POWER: 轻触电源按键 */
        int is_press = (status != 0);
        logf_("[G4INPUT] 收到电源按键事件 (0x0002, press=%d)", is_press);
        if (is_press) {
            g5_send_internal_event(G5_EV_TACT_POWER_ON);
        } else {
            g5_send_internal_event(G5_EV_TACT_POWER_OFF);
        }
        return 1;
    }

    /* 2. 滚轮/拨轮事件处理 (保持 WHEEL1 / WHEEL2 双拨轮语义一致) */
    if (keycode == 0x10000016u) {
        if (status > 0) {
            g5_inject_g4_key(0x10000004u /* WHEEL_RIGHT -> WHEEL2_RIGHT */, 1);
        } else if (status < 0) {
            g5_inject_g4_key(0x10000003u /* WHEEL_LEFT -> WHEEL2_LEFT */, 1);
        }
        return 1;
    }
    if (keycode == 0x20u || keycode == 0x10000011u || keycode == 0x7023u) {
        if (status > 0) {
            g5_inject_g4_key(0x21u /* WHEEL_R / 顺时针 */, 1);
        } else if (status < 0) {
            g5_inject_g4_key(0x22u /* WHEEL_L / 逆时针 */, 1);
        }
        return 1;
    }

    /* 3. 标准按键分发（带 60ms 脉冲防抖） */
    int is_press = (status != 0) ? 1 : 0;
    g5_inject_g4_key(keycode, is_press);

    return 0;
}

/**
 * @brief 挂载于四代 InfraInput 的核心事件回调
 */
static void g4input_real_infra_input_cb(int channel, void *ev_ptr)
{
    if (!ev_ptr) return;
    const uint32_t *ev = (const uint32_t *)ev_ptr;
    uint32_t keycode = ev[2];
    int32_t  status  = (int32_t)ev[3];

    static uint32_t s_key_cnt = 0;
    uint32_t seq = __sync_add_and_fetch(&s_key_cnt, 1u);
    if (seq <= 20u || (seq % 100u) == 0u || keycode == 0x01d1u || keycode == 0x01d2u || keycode == 0x7095u) {
        logf_("[G4INPUT_KEY #%u] ch=%d keycode=0x%04x (%u) status=%d",
              seq, channel, keycode, keycode, (int)status);
    }

    g4input_process_key_event(keycode, status);
}

/**
 * @brief 通过 dlsym + Thumb-2 指令文字池解码，跨底包版本只读解析四代输入单例指针
 *
 * 在四代 libObj.so 的 _ZN10InfraInput11GetInstanceEv / _ZN7InfraTp11GetInstanceEv 中，
 * 静态单例槽位由固定 Thumb-2 序列读取：
 *   ldr r3, [pc, #imm8] ; add r3, pc ; ldr r3, [r3] ; cbnz r3, ...
 * 运行期动态解码文字池偏移，可统一兼容 2025-03 (0x14924b0/0x14924dc)、
 * 2026-06 (后移 0x48 字节) 及其他批次底包，且不会误触发单例新建。
 */
static inline void *g4input_read_singleton_from_getinst(
    void *hObj,
    uintptr_t libobj_base,
    const char *sym_name,
    uint32_t fallback_fn_off,
    uint32_t fallback_bss_off,
    uintptr_t *out_slot_va)
{
    uintptr_t fn_addr = 0;
    if (hObj) {
        fn_addr = (uintptr_t)dlsym(hObj, sym_name);
    }
    if (!fn_addr) {
        fn_addr = (uintptr_t)dlsym(RTLD_DEFAULT, sym_name);
    }
    if (!fn_addr && libobj_base && fallback_fn_off) {
        fn_addr = libobj_base + fallback_fn_off;
    }

    uintptr_t slot_va = 0;
    if (fn_addr && (fn_addr & 1u) != 0u) {
        uintptr_t va = fn_addr & ~(uintptr_t)1u;
        const uint16_t *code = (const uint16_t *)va;
        for (size_t i = 0; i < 64u; i++) {
            uint16_t hw0 = code[i];
            uint16_t hw1 = code[i + 1u];
            uint16_t hw2 = code[i + 2u];
            uint16_t hw3 = code[i + 3u];
            if ((hw0 & 0xff00u) == 0x4b00u && hw1 == 0x447bu &&
                hw2 == 0x681bu && (hw3 & 0xfd07u) == 0xb903u) {
                uintptr_t insn_va = va + i * 2u;
                uint32_t imm8 = (uint32_t)(hw0 & 0xffu);
                uintptr_t lit_va = ((insn_va + 4u) & ~(uintptr_t)3u) + imm8 * 4u;
                uint32_t lit_val = *(const uint32_t *)lit_va;
                uintptr_t add_pc = (va + (i + 1u) * 2u) + 4u;
                uintptr_t cand = add_pc + (uintptr_t)(intptr_t)(int32_t)lit_val;
                if (!libobj_base || (cand >= libobj_base + 0x01000000u && cand < libobj_base + 0x02000000u)) {
                    slot_va = cand;
                }
                break;
            }
        }
    }

    if (!slot_va && libobj_base && fallback_bss_off) {
        slot_va = libobj_base + fallback_bss_off;
    }
    if (out_slot_va) {
        *out_slot_va = slot_va;
    }
    if (!slot_va) {
        return NULL;
    }
    return *(void *volatile *)slot_va;
}

/**
 * @brief 模块 6 统一入口：初始化真机输入与触屏桥接层
 * 
 * @param libobj_base 四代 libObj.so 加载基址
 * @param app_base    五代 appFw.so 加载基址
 */
static inline void init_bridge_input(uintptr_t libobj_base, uintptr_t app_base)
{
    (void)app_base;
    if (!libobj_base) {
        logf_("[G4INPUT_WARN] init_bridge_input: libobj_base 为空，跳过初始化");
        return;
    }

    logf_("[G4INPUT] 开始初始化输入与触屏桥接层 (libObj=%p)...", (void *)libobj_base);

    /* 1. 触摸屏已交由五代 libOb5:InfraTp 原生接管，此处不再激活四代 libObj:InfraTp 防止状态机冲突 */
    logf_("[G4INPUT] 跳过四代 InfraTp 激活，交由五代 libOb5:InfraTp 原生独占接管触屏");

    /* 2. 挂载四代底层 InfraInput 回调（优先 dlsym 解析，跨底包兼容） */
    typedef void *(*input_get_instance_fn_t)(void);
    typedef int (*input_set_callback_fn_t)(void *self, int *out_id, void (*cb)(int, void *));

    input_get_instance_fn_t pInGetInstance =
        (input_get_instance_fn_t)dlsym(RTLD_DEFAULT, "_ZN10InfraInput11GetInstanceEv");
    if (!pInGetInstance) {
        pInGetInstance = (input_get_instance_fn_t)(libobj_base + 0x8c22a1u);
    }
    input_set_callback_fn_t pInSetCallback =
        (input_set_callback_fn_t)dlsym(RTLD_DEFAULT, "_ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE");
    if (!pInSetCallback) {
        pInSetCallback = (input_set_callback_fn_t)(libobj_base + 0x8c2825u);
    }

    void *pIn = pInGetInstance ? pInGetInstance() : NULL;
    if (!pIn) {
        pIn = g4input_read_singleton_from_getinst(
            NULL, libobj_base, "_ZN10InfraInput11GetInstanceEv", 0x8c22a1u, 0x014924dcu, NULL);
    }

    if (pIn && pInSetCallback) {
        static int s_g4_cb_id = -1;
        int rc = pInSetCallback(pIn, &s_g4_cb_id, g4input_real_infra_input_cb);
        logf_("[G4INPUT] 四代 InfraInput::SetCallback 注册成功！pIn=%p cb_id=%d rc=%d", pIn, s_g4_cb_id, rc);
    } else {
        logf_("[G4INPUT_WARN] 四代 InfraInput::GetInstance 或 SetCallback 未就绪");
    }

    logf_("[G4INPUT] 输入子系统与触屏/按键/电源桥接层初始化完毕！");
}

/* =========================================================================
 * A4: 帧渲染健康复位与冷/热启动触控激活去重生命周期 (合并原 g4host_bridge_sched.h)
 * ========================================================================= */

static volatile uint32_t g4sched_fail_cleared = 0u;
static volatile int      g4sched_boot_fail_accounted = 0;
static volatile uint32_t g4sched_fail_clear_err_logs = 0u;

/* 标记本次启动已向 FAILCNT_PATH 记入 1 次失败，防止早期主线程崩溃重复计次 */
static inline void g4sched_mark_boot_fail_accounted(void)
{
    __atomic_store_n(&g4sched_boot_fail_accounted, 1, __ATOMIC_RELEASE);
}

/* 异步信号安全抢占一次崩溃计次名额：仅在健康清零后（未记次状态）返回 1 允许 +1 */
static inline int g4sched_claim_crash_fail_slot(void)
{
    return (__atomic_exchange_n(&g4sched_boot_fail_accounted, 1, __ATOMIC_ACQ_REL) == 0) ? 1 : 0;
}

/**
 * @brief 冷启动安全计数保护：稳定渲染满 100 帧后，单次覆写容灾标记清除故障累积
 */
static inline int g4sched_clear_fail_path(uint32_t frame_idx, const char *fail_path)
{
    if (frame_idx < 100u) return 0;
    /* 0 pending, 1 writing, 2 successfully replaced. */
    if (!__sync_bool_compare_and_swap(&g4sched_fail_cleared, 0u, 1u))
        return __atomic_load_n(&g4sched_fail_cleared, __ATOMIC_ACQUIRE) == 2u;
    int ok = g4astra_write_atomic_buf(fail_path, "0\n", 2u) == 0;
    if (ok) __atomic_store_n(&g4sched_boot_fail_accounted, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4sched_fail_cleared, ok ? 2u : 0u, __ATOMIC_RELEASE);
    if (ok || __sync_add_and_fetch(&g4sched_fail_clear_err_logs, 1u) <= 8u) {
        logf_("[G4SCHED] fail counter reset path=%s ok=%d", fail_path, ok);
    }
    return ok;
}

static inline int g4sched_clear_fail_v2_if_healthy(uint32_t frame_idx)
{
#ifdef FAILCNT_PATH
    return g4sched_clear_fail_path(frame_idx, FAILCNT_PATH);
#else
    return g4sched_clear_fail_path(frame_idx, "/setting/astra/fail_v2");
#endif
}

/**
 * @brief 真实 drawFramebuffer 完成回调：驱动冷启动健康计数清零（写失败时每 128 帧节流重试，避免 60fps 刷盘）
 */
static inline void g4sched_on_frame_drawn(uint32_t frame_idx)
{
    if (frame_idx < 100u || __atomic_load_n(&g4sched_fail_cleared, __ATOMIC_ACQUIRE) == 2u) {
        return;
    }
    if (frame_idx == 100u || (frame_idx & 127u) == 0u) {
        (void)g4sched_clear_fail_v2_if_healthy(frame_idx);
    }
}

/**
 * @brief 原生硬件 GPU 调度模式就绪日志入口
 */
static inline void init_bridge_sched(uintptr_t ob5_base)
{
    if (!ob5_base) {
        logf_("[G4SCHED_WARN] init_bridge_sched: 传入 ob5_base 为空，跳过初始化");
        return;
    }
    logf_("[G4SCHED] 原生硬件 GPU 调度模式就绪 (已解除 rm_wait 阻塞，由真实 drawFramebuffer 计数触发健康复位)");
}

/* get_enable_area returns inclusive x0,x1,y0,y1. Preserve touchpad partitions. */
static inline int g4input_touch_fullscreen(int32_t *r, uint32_t area, int enabled)
{
    if (!enabled || !r || area != 0u ||
        r[0] < 0 || r[1] >= 640 || r[2] < 0 || r[3] >= 480 ||
        r[0] > r[1] || r[2] > r[3] ||
        r[1] - r[0] + 1 < 480 || r[3] - r[2] + 1 < 360 ||
        (r[0] == 0 && r[1] == 639 && r[2] == 0 && r[3] == 479))
        return 0;
    r[0] = r[2] = 0;
    r[1] = 639;
    r[3] = 479;
    return 1;
}

/* #11: 放开五代 YUV 触控对焦/跟踪有效区边缘死区 (appFw+0x01c7c6e8):
 * 仅扩展常规全画幅外框 ([46..594, 41..439] / [12..628, 41..439] / [46..594, 4..476] 等,
 * 满足 x0<=64, x1>=576, y0<=64, y1>=416)，不篡改数码变焦/裁切态的窄内框 ([176..464, 78..402])。
 * 0x01c7e90c 仍会叠加半个对焦框边距，防止发送越界 AF 坐标。 */
static inline int g4input_expand_af_enable_area(
    int32_t *x0, int32_t *x1, int32_t *y0, int32_t *y1, int enabled)
{
    if (!enabled || !x0 || !x1 || !y0 || !y1) {
        return 0;
    }
    if (*x0 < 0 || *y0 < 0 || *x1 > 640 || *y1 > 480 || *x0 >= *x1 || *y0 >= *y1) {
        return 0;
    }
    if (*x0 <= 64 && *x1 >= 576 && *y0 <= 64 && *y1 >= 416 &&
        (*x0 > 0 || *x1 < 640 || *y0 > 0 || *y1 < 480)) {
        *x0 = 0;
        *x1 = 640;
        *y0 = 0;
        *y1 = 480;
        return 1;
    }
    return 0;
}

/* #11: LIRO 0x01010227 InfraTp::SetResourceTpMode 目标模式:
 * 四代 libObj.so (InputService::setQuadPositionEvent 0x11bf40 + InfraTp init/resume 0x8b98d4/0x8b9bba)
 * 实证 mode=0 为标准全屏 LCD 触控，mode=1..4 为 QuadPosition/边缘死区滤波模式 (会拦截 X<37/X>601/Y<46/Y>443)。
 * 开启全屏触控时恢复原厂 mode=0 消除硬件边缘死区；关闭时维持边缘滤波模式 (saved 1..4 或 1)。 */
static inline uint32_t g4input_target_tp_mode(int touch_fs, int saved_valid, uint32_t saved_mode)
{
    if (touch_fs != 0) {
        return 0u;
    }
    return (saved_valid != 0 && saved_mode >= 1u && saved_mode <= 4u) ? saved_mode : 1u;
}

typedef struct {
    uint32_t wake_count;
    uint32_t last_reason; /* 1=UI_READY, 2=WBI_WAKE */
    uint64_t last_wake_ms;
} g4input_touch_wake_state_t;

/**
 * @brief 冷/热启动触控激活去重门控，避免 SetTpEventSw 被同源事件短时风暴重复触发
 */
static inline int g4input_touch_wake_should_fire(g4input_touch_wake_state_t *st,
                                                 uint32_t reason,
                                                 uint64_t now_ms,
                                                 uint64_t min_gap_ms)
{
    if (!st || reason == 0u) {
        return 0;
    }
    if (st->wake_count == 0u || st->last_reason != reason ||
        (now_ms >= st->last_wake_ms && (now_ms - st->last_wake_ms) >= min_gap_ms)) {
        st->wake_count++;
        st->last_reason = reason;
        st->last_wake_ms = now_ms;
        return 1;
    }
    return 0;
}

typedef struct {
    uint64_t last_ms[3];
    int      last_fam[3];
} g4input_dial_debounce_t;

/**
 * @brief 将 ZV-E10 物理双拨轮对齐到五代 dial_config=3 (WHEEL2=顶转盘, WHEEL3=机背拨轮)
 *        并执行同轴多族防抖与副槽去重
 * @return  1=已输出拨轮事件, -1=同轴重复被抑制(已置 0x143), 0=非拨轮事件未改写
 */
static inline int g4input_remap_dual_dial_ev(
    g4input_dial_debounce_t *db,
    uint32_t code,
    int32_t st,
    uint64_t now_ms,
    uint32_t *ev1,
    uint32_t *ev2,
    uint32_t *ev3,
    unsigned *out_axis,
    int32_t *ev1_step)
{
    if (!ev1) return 0;

    uint32_t orig_ev1 = *ev1;
    uint32_t mapped = orig_ev1;

    if (code == 0x10000000u) {
        if (st != 0) mapped = 0x02050003u; /* 顶转盘逆时针 -> WHEEL2_LEFT */
    } else if (code == 0x02d2u || code == 0x10000001u) {
        if (st != 0) mapped = 0x02050002u; /* 顶转盘顺时针 -> WHEEL2_RIGHT */
    } else if (code == 0x02e1u || code == 0x10000011u || code == 0x02e9u || code == 0x10000017u) {
        if (st != 0) mapped = (st > 0) ? 0x02050002u : 0x02050003u; /* 顶转盘 -> WHEEL2 */
    } else if (code == 0x02d3u || code == 0x10000003u) {
        if (st != 0) mapped = 0x02050005u; /* 机背拨轮逆时针 -> WHEEL3_LEFT */
    } else if (code == 0x02d4u || code == 0x10000004u) {
        if (st != 0) mapped = 0x02050004u; /* 机背拨轮顺时针 -> WHEEL3_RIGHT */
    } else if (code == 0x02e7u || code == 0x10000016u) {
        if (st != 0) mapped = (st > 0) ? 0x02050004u : 0x02050005u; /* 机背拨轮 -> WHEEL3 */
    }

    if ((mapped & 0xfffffff8u) == 0x02050000u) {
        unsigned axis = (mapped >= 0x02050004u) ? 2u : ((mapped >= 0x02050002u) ? 1u : 0u);
        if (out_axis) *out_axis = axis;
        int fam = (code == 0x02e1u || code == 0x02e7u || code == 0x02e9u) ? 1 :
                  ((code >= 0x10000010u) ? 2 : 3);
        if (db) {
            int prev_fam = __atomic_load_n(&db->last_fam[axis], __ATOMIC_ACQUIRE);
            uint64_t prev_ms = __atomic_load_n(&db->last_ms[axis], __ATOMIC_ACQUIRE);
            uint64_t dt = (now_ms >= prev_ms) ? (now_ms - prev_ms) : 0ULL;
            if ((prev_fam != 0 && prev_fam != fam && dt < 45ULL) ||
                (prev_fam == fam && dt < 18ULL)) {
                *ev1 = 0x143u;
                if (ev2) *ev2 = 0x143u;
                if (ev3) *ev3 = 0x143u;
                return -1;
            }
            __atomic_store_n(&db->last_ms[axis], now_ms, __ATOMIC_RELEASE);
            __atomic_store_n(&db->last_fam[axis], fam, __ATOMIC_RELEASE);
        }
        *ev1 = mapped;
        if (ev1_step) {
            int32_t want_dir = (mapped & 1u) ? -1 : 1;
            int32_t cur_stp = *ev1_step;
            if (orig_ev1 == 0x143u || cur_stp == 0 || cur_stp > 64 || cur_stp < -64) {
                *ev1_step = want_dir;
            } else if ((want_dir < 0 && cur_stp > 0) || (want_dir > 0 && cur_stp < 0)) {
                *ev1_step = -cur_stp;
            }
        }
        if (ev2 && (*ev2 & 0xfffffff8u) == 0x02050000u) *ev2 = 0x143u;
        if (ev3 && (*ev3 & 0xfffffff8u) == 0x02050000u) *ev3 = 0x143u;
        return 1;
    }

    return 0;
}

/**
 * @brief 仅修复五代拨轮事件无效步进值 out_evt[5]（0 或越界 [-64, 64] 之外时按奇偶补 -1/+1）
 *        必须保留 [-64, 64] 内非零有符号步进值，以免覆盖回放二次派发的偶 ID 逆时针事件 (ev=0x02050004, step=-1)
 * @return 1=已修正, 0=无需修正或非拨轮事件
 */
static inline int g4input_fix_dial_step(
    uint32_t *out_evt,
    int32_t *out_old_step,
    int32_t *out_new_step)
{
    if (!out_evt) return 0;
    uint32_t ev = out_evt[2];
    if (ev >= 0x02050000u && ev <= 0x02050007u) {
        int32_t stp = (int32_t)out_evt[5];
        if (stp == 0 || stp > 64 || stp < -64) {
            int32_t want = (ev & 1u) ? -1 : 1;
            out_evt[5] = (uint32_t)want;
            if (out_old_step) *out_old_step = stp;
            if (out_new_step) *out_new_step = want;
            return 1;
        }
    }
    return 0;
}

/**
 * 拍照/视频页 Shoot_controller::execute_dial_function (0x0112a438) 双拨轮功能映射修复：
 * ZV-1M2 在 dial_config=3 且未定制转盘时默认传入未分配 item_id=0x49c（直接空返回）。
 * 0x0743bf88 (gsm / shoot_family) 在拍照模式 (<12) 为 0、在视频/S&Q/延时/灵活曝光 (>=12) 为 1。
 * 仅在静态 A/S/M (2..4)、视频 A/S/M (14..16)、S&Q A/S/M (19..21)、延时 A/S/M (24..26)
 * 与灵活曝光 (27..29)，且 family 匹配、非我的转盘 (mydial=0)、实时取景开启 (ee_en=1) 时：
 *   A 挡 (2/14/19/24) -> 0x452 (光圈)
 *   S 挡 (3/15/20/25) -> 0x453 (快门)
 *   M / 灵活曝光      -> dial_type=1 (顶转盘 WHEEL2) 0x452 / dial_type=4 (机背拨轮 WHEEL3) 0x453
 * 自动模式 (0/12/17/22/23) 与 P 挡 (1/13/18) 原样保留，避免弹出无效提示。
 */
static inline uint32_t g4input_remap_shoot_dial_item(
    uint32_t item_id,
    int32_t step,
    uint32_t dial_type,
    uint32_t shoot_mode,
    uint32_t gsm,
    uint32_t mydial,
    uint32_t ee_en)
{
    uint32_t expected_gsm = (shoot_mode >= 12u) ? 1u : 0u;
    if (item_id != 0x49cu || gsm != expected_gsm || mydial != 0u || ee_en != 1u) {
        return item_id;
    }
    if (step == 0 || step < -64 || step > 64) {
        return item_id;
    }
    int mode_ok = (shoot_mode >= 2u && shoot_mode <= 4u) ||
                  (shoot_mode >= 14u && shoot_mode <= 16u) ||
                  (shoot_mode >= 19u && shoot_mode <= 21u) ||
                  (shoot_mode >= 24u && shoot_mode <= 26u) ||
                  (shoot_mode >= 27u && shoot_mode <= 29u); /* MOVIE/S&Q/TIMELAPSE FLEXIBLE */
    if (!mode_ok || (dial_type != 1u && dial_type != 4u)) {
        return item_id;
    }
    /* Aperture/Shutter priority modes have only one adjustable exposure parameter.
     * Keep the native manual locks and all explicit user assignments. */
    if (shoot_mode == 2u || shoot_mode == 14u || shoot_mode == 19u || shoot_mode == 24u) return 0x452u;
    if (shoot_mode == 3u || shoot_mode == 15u || shoot_mode == 20u || shoot_mode == 25u) return 0x453u;
    return dial_type == 1u ? 0x452u : 0x453u;
}

/* 五代 InfraInput::SetCallback 包装槽位上限 (32 槽位匹配 g4pwr_swallow_s1/s2 32-bit 位图，
 * 并在多次 WBI 暖启动溢出 32 次注册后自动复用相同回调地址槽位，彻底杜绝回调脱壳失效) */
#define G4INPUT_APPFW_IN_MAX_SLOTS 32u

static inline unsigned g4input_alloc_cb_slot(
    uintptr_t *orig_cbs,
    volatile uint32_t *slot_cnt,
    unsigned max_slots,
    uintptr_t cb_addr,
    int *out_reused)
{
    if (out_reused) {
        *out_reused = 0;
    }
    if (!orig_cbs || !slot_cnt || max_slots == 0u || cb_addr == 0u) {
        return max_slots;
    }
    for (;;) {
        uint32_t cur = __atomic_load_n(slot_cnt, __ATOMIC_ACQUIRE);
        if (cur < max_slots) {
            if (__atomic_compare_exchange_n(slot_cnt, &cur, cur + 1u, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                orig_cbs[cur] = cb_addr;
                return (unsigned)cur;
            }
            continue;
        }
        for (unsigned k = max_slots; k > 0u; --k) {
            unsigned idx = k - 1u;
            if (orig_cbs[idx] == cb_addr) {
                if (out_reused) {
                    *out_reused = 1;
                }
                return idx;
            }
        }
        return max_slots;
    }
}

/* =========================================================================
 * DG7-TP: 四点触摸边缘线性拉伸校准 (零中心漂移, 原子持久化 /setting/astra/dg2tp.bin)
 *   - 默认未校准状态严格为恒等映射 (0,0,0,0)，避免与 SetResourceTpMode(0) 叠加过拉伸。
 *   - 45 秒顺序无关四角采点，支持自拍翻转姿态映射，采满四角自动计算并原子落盘。
 * ========================================================================= */
#define G4INPUT_TP_CAL_MAGIC            0x32504744u /* "DGP2" */
#define G4INPUT_TP_CAL_MAX_INSET        56u         /* 0x38 (~22% 角点感应区: <56 / >=200) */
#define G4INPUT_TP_CAL_X_PASSTHRU_MAX   16u         /* ZV-E10 RTOS st=1 左右点击物理边界为 raw_x=[15..240] (~38px) */
#define G4INPUT_TP_CAL_X_EFF_MAX_INSET  17u         /* X 轴补偿上限 (~43px)，确保左右边缘单击直达 0..16px / 623..639px */
#define G4INPUT_TP_CAL_Y_PASSTHRU_MAX   13u         /* Y 轴 <=13 (~24px) 直通 */
#define G4INPUT_TP_CAL_Y_EFF_MAX_INSET  14u         /* Y 轴补偿上限 (~26px)，保证顶栏 raw_y=24..37 落在 24..53px 不压扁取消跟踪按钮 */
#define G4INPUT_TP_FS_DEFAULT_PACKED    (15u | (15u << 8u) | (12u << 16u) | (12u << 24u))
#define G4INPUT_TP_CAL_ARM_MS           45000ULL
#define G4INPUT_TP_CAL_TAP_MAX_MS       1908ULL     /* 0x774 */
#define G4INPUT_TP_CAL_DRIFT_MAX        24u         /* 放宽手指按压滚动漂移容差 */

#define G4INPUT_TPCAL_IDLE_UNSET    0
#define G4INPUT_TPCAL_SAVED         1
#define G4INPUT_TPCAL_TEMP          2
#define G4INPUT_TPCAL_INCOMPLETE    3

typedef struct {
    uint32_t magic;
    uint32_t packed_lrtb;
    uint32_t inv_lrtb;
} g4input_tp_cal_disk_t;

typedef struct {
    int      loaded;
    uint32_t packed_lrtb; /* L | (R<<8) | (T<<16) | (B<<24) */
    int      status;
    int      armed;
    uint64_t arm_ms;
    uint8_t  tracking;
    uint8_t  bad;
    uint8_t  track_dir;
    uint8_t  track_x;
    uint8_t  track_y;
    uint64_t press_ms;
    uint8_t  corner_mask; /* bit0=TL, bit1=TR, bit2=BR, bit3=BL */
    uint8_t  pts_x[4];
    uint8_t  pts_y[4];
    const char *bin_path;
    const char *tmp_path;
} g4input_tp_cal_state_t;

static g4input_tp_cal_state_t g_g4input_tp_cal = {
    0, 0u, G4INPUT_TPCAL_IDLE_UNSET, 0, 0ULL,
    0u, 0u, 0u, 0u, 0u, 0ULL, 0u, {0u, 0u, 0u, 0u}, {0u, 0u, 0u, 0u},
    "/setting/astra/dg2tp.bin", "/setting/astra/dg2tp.tmp"
};
/* 单调递增的四角校准成功完成序号，供自定义菜单浮层区分“成功采满”与取消/超时。 */
static volatile uint32_t g_g4input_tp_cal_complete_seq = 0u;

static inline void g4input_tp_cal_set_paths(const char *bin_path, const char *tmp_path)
{
    g_g4input_tp_cal.bin_path = bin_path ? bin_path : "/setting/astra/dg2tp.bin";
    g_g4input_tp_cal.tmp_path = tmp_path ? tmp_path : "/setting/astra/dg2tp.tmp";
}

static inline void g4input_tp_cal_reset_state_for_test(const char *bin_path, const char *tmp_path)
{
    memset(&g_g4input_tp_cal, 0, sizeof(g_g4input_tp_cal));
    g4input_tp_cal_set_paths(bin_path, tmp_path);
}

static inline int g4input_tp_cal_valid_packed(uint32_t packed)
{
    uint32_t l = packed & 0xffu;
    uint32_t r = (packed >> 8u) & 0xffu;
    uint32_t t = (packed >> 16u) & 0xffu;
    uint32_t b = (packed >> 24u) & 0xffu;
    return (l < G4INPUT_TP_CAL_MAX_INSET &&
            r < G4INPUT_TP_CAL_MAX_INSET &&
            t < G4INPUT_TP_CAL_MAX_INSET &&
            b < G4INPUT_TP_CAL_MAX_INSET) ? 1 : 0;
}

static inline uint32_t g4input_tp_cal_combine_pair(uint32_t a, uint32_t b)
{
    uint32_t diff = (a >= b) ? (a - b) : (b - a);
    if (diff > 22u) {
        return 0xffu;
    }
    if (diff <= 14u) {
        return (a + b + 1u) >> 1u;
    }
    return (a >= b) ? a : b;
}

static inline uint32_t g4input_tp_cal_remap_axis(uint32_t raw, uint8_t lo_inset, uint8_t hi_inset)
{
    int hi = (raw > 127u) ? 1 : 0;
    uint32_t d = hi ? (255u - raw) : raw;
    uint32_t inset = hi ? (uint32_t)hi_inset : (uint32_t)lo_inset;
    if (inset == 0u || d > 63u) {
        return raw;
    }
    uint32_t m = 0u;
    if (d > inset) {
        uint32_t span = 64u - inset;
        m = ((d - inset) * 64u + (span >> 1u)) / span;
        if (m > 63u) m = 63u;
    }
    return hi ? (255u - m) : m;
}

/* 指腹中心半径分轴补偿（实机 230809 日志验证）：
 *   - X 轴 (L/R): ZV-E10 RTOS LIRO 固件在 mode=0 下将初始单击 (st=1) 限制在 raw_x=[15..240] (~38..602px)，
 *     保持 15..16 原值并将 >16 大指腹采点收敛至 [15..17]，使边缘单击直接命中 X=0 / 639px；
 *   - Y 轴 (T/B): RTOS st=1 顶边约 raw_y=24..37，将 >13 大指腹采点收敛至 [12..14]，
 *     防止 T=37 将顶栏 ~70px 全部压扁为 Y=0 而导致视频取消跟踪按钮 (Y≈20..48px) 漏点。 */
static inline uint32_t g4input_tp_cal_compensate_inset_x(uint32_t raw_inset)
{
    if (raw_inset <= G4INPUT_TP_CAL_X_PASSTHRU_MAX ||
        raw_inset >= G4INPUT_TP_CAL_MAX_INSET) {
        return raw_inset;
    }
    uint32_t eff = 15u + ((raw_inset - G4INPUT_TP_CAL_X_PASSTHRU_MAX) >> 3u);
    return (eff > G4INPUT_TP_CAL_X_EFF_MAX_INSET) ? G4INPUT_TP_CAL_X_EFF_MAX_INSET : eff;
}

static inline uint32_t g4input_tp_cal_compensate_inset_y(uint32_t raw_inset)
{
    if (raw_inset <= G4INPUT_TP_CAL_Y_PASSTHRU_MAX ||
        raw_inset >= G4INPUT_TP_CAL_MAX_INSET) {
        return raw_inset;
    }
    uint32_t eff = 12u + ((raw_inset - G4INPUT_TP_CAL_Y_PASSTHRU_MAX) >> 3u);
    return (eff > G4INPUT_TP_CAL_Y_EFF_MAX_INSET) ? G4INPUT_TP_CAL_Y_EFF_MAX_INSET : eff;
}

static inline uint32_t g4input_tp_cal_compensate_packed(uint32_t packed)
{
    uint32_t l = g4input_tp_cal_compensate_inset_x(packed & 0xffu);
    uint32_t r = g4input_tp_cal_compensate_inset_x((packed >> 8u) & 0xffu);
    uint32_t t = g4input_tp_cal_compensate_inset_y((packed >> 16u) & 0xffu);
    uint32_t b = g4input_tp_cal_compensate_inset_y((packed >> 24u) & 0xffu);
    return (l & 0xffu) | ((r & 0xffu) << 8u) | ((t & 0xffu) << 16u) | ((b & 0xffu) << 24u);
}

static inline int g4input_tp_cal_save_atomic(uint32_t packed);

static inline void g4input_tp_cal_load_once(void)
{
    if (__atomic_load_n(&g_g4input_tp_cal.loaded, __ATOMIC_ACQUIRE) != 0) {
        return;
    }
    __atomic_store_n(&g_g4input_tp_cal.loaded, 1, __ATOMIC_RELEASE);
    const char *path = g_g4input_tp_cal.bin_path ? g_g4input_tp_cal.bin_path : "/setting/astra/dg2tp.bin";
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        /* 未校准时严格保持 (0,0,0,0) 恒等映射，配合 SetResourceTpMode(0) 无过拉伸 */
        __atomic_store_n(&g_g4input_tp_cal.packed_lrtb, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4input_tp_cal.status, G4INPUT_TPCAL_IDLE_UNSET, __ATOMIC_RELEASE);
        return;
    }
    g4input_tp_cal_disk_t rec;
    memset(&rec, 0, sizeof(rec));
    ssize_t n = read(fd, &rec, sizeof(rec));
    close(fd);
    if (n == (ssize_t)sizeof(rec) &&
        rec.magic == G4INPUT_TP_CAL_MAGIC &&
        (rec.packed_lrtb ^ rec.inv_lrtb) == 0xffffffffu &&
        g4input_tp_cal_valid_packed(rec.packed_lrtb)) {
        uint32_t healed = g4input_tp_cal_compensate_packed(rec.packed_lrtb);
        __atomic_store_n(&g_g4input_tp_cal.packed_lrtb, healed, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4input_tp_cal.status, G4INPUT_TPCAL_SAVED, __ATOMIC_RELEASE);
        if (healed != rec.packed_lrtb) {
            (void)g4input_tp_cal_save_atomic(healed);
            logf_("DG7_LOAD %08x -> healed %08x", rec.packed_lrtb, healed);
        } else {
            logf_("DG7_LOAD %08x", healed);
        }
    } else {
        __atomic_store_n(&g_g4input_tp_cal.packed_lrtb, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_g4input_tp_cal.status, G4INPUT_TPCAL_IDLE_UNSET, __ATOMIC_RELEASE);
    }
}

static inline int g4input_tp_cal_save_atomic(uint32_t packed)
{
    const char *bin_p = g_g4input_tp_cal.bin_path ? g_g4input_tp_cal.bin_path : "/setting/astra/dg2tp.bin";
    const char *tmp_p = g_g4input_tp_cal.tmp_path ? g_g4input_tp_cal.tmp_path : "/setting/astra/dg2tp.tmp";
    g4input_tp_cal_disk_t rec;
    rec.magic       = G4INPUT_TP_CAL_MAGIC;
    rec.packed_lrtb = packed;
    rec.inv_lrtb    = ~packed;
    (void)unlink(tmp_p);
    int fd = open(tmp_p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return 0;
    }
    ssize_t nw = write(fd, &rec, sizeof(rec));
    int frc = (nw == (ssize_t)sizeof(rec)) ? fsync(fd) : -1;
    int crc = close(fd);
    if (nw != (ssize_t)sizeof(rec) || frc != 0 || crc != 0) {
        (void)unlink(tmp_p);
        return 0;
    }
    if (rename(tmp_p, bin_p) != 0) {
        (void)unlink(tmp_p);
        return 0;
    }
    return 1;
}

static inline void g4input_tp_cal_arm(uint64_t now_ms)
{
    g4input_tp_cal_load_once();
    g_g4input_tp_cal.tracking    = 0u;
    g_g4input_tp_cal.bad         = 0u;
    g_g4input_tp_cal.corner_mask = 0u;
    g_g4input_tp_cal.arm_ms      = now_ms;
    __atomic_store_n(&g_g4input_tp_cal.armed, 1, __ATOMIC_RELEASE);
    logf_("DG7_ARM 45s");
}

static inline void g4input_tp_cal_cancel(void)
{
    if (__atomic_exchange_n(&g_g4input_tp_cal.armed, 0, __ATOMIC_ACQ_REL) != 0) {
        g_g4input_tp_cal.tracking    = 0u;
        g_g4input_tp_cal.bad         = 0u;
        g_g4input_tp_cal.corner_mask = 0u;
        if (__atomic_load_n(&g_g4input_tp_cal.packed_lrtb, __ATOMIC_ACQUIRE) == 0u) {
            __atomic_store_n(&g_g4input_tp_cal.status, G4INPUT_TPCAL_IDLE_UNSET, __ATOMIC_RELEASE);
        }
    }
}

static inline void g4input_tp_cal_reset_default(void)
{
    __atomic_store_n(&g_g4input_tp_cal.armed, 0, __ATOMIC_RELEASE);
    g_g4input_tp_cal.tracking    = 0u;
    g_g4input_tp_cal.bad         = 0u;
    g_g4input_tp_cal.corner_mask = 0u;
    __atomic_store_n(&g_g4input_tp_cal.packed_lrtb, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4input_tp_cal.status, G4INPUT_TPCAL_IDLE_UNSET, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4input_tp_cal.loaded, 1, __ATOMIC_RELEASE);
    const char *bin_p = g_g4input_tp_cal.bin_path ? g_g4input_tp_cal.bin_path : "/setting/astra/dg2tp.bin";
    (void)unlink(bin_p);
}

static inline int g4input_tp_cal_is_armed(void)
{
    return __atomic_load_n(&g_g4input_tp_cal.armed, __ATOMIC_ACQUIRE);
}

static inline uint32_t g4input_tp_cal_get_complete_seq(void)
{
    return __atomic_load_n(&g_g4input_tp_cal_complete_seq, __ATOMIC_ACQUIRE);
}

static inline uint8_t g4input_tp_cal_get_corner_mask(void)
{
    g4input_tp_cal_load_once();
    if (__atomic_load_n(&g_g4input_tp_cal.armed, __ATOMIC_ACQUIRE) == 0) {
        return 0u;
    }
    return (uint8_t)(g_g4input_tp_cal.corner_mask & 0x0fu);
}

static inline uint8_t g4input_tp_cal_get_missing_mask(void)
{
    return (uint8_t)((~g4input_tp_cal_get_corner_mask()) & 0x0fu);
}

static inline int g4input_tp_cal_get_status(void)
{
    g4input_tp_cal_load_once();
    return __atomic_load_n(&g_g4input_tp_cal.status, __ATOMIC_ACQUIRE);
}

static inline uint32_t g4input_tp_cal_get_packed(void)
{
    g4input_tp_cal_load_once();
    return __atomic_load_n(&g_g4input_tp_cal.packed_lrtb, __ATOMIC_ACQUIRE);
}

static inline const char *g4input_tp_cal_get_title(uint64_t now_ms)
{
    g4input_tp_cal_load_once();
    if (__atomic_load_n(&g_g4input_tp_cal.armed, __ATOMIC_ACQUIRE) != 0) {
        if (now_ms >= g_g4input_tp_cal.arm_ms &&
            (now_ms - g_g4input_tp_cal.arm_ms) >= G4INPUT_TP_CAL_ARM_MS) {
            __atomic_store_n(&g_g4input_tp_cal.armed, 0, __ATOMIC_RELEASE);
            g_g4input_tp_cal.corner_mask = 0u;
            g_g4input_tp_cal.tracking    = 0u;
            __atomic_store_n(&g_g4input_tp_cal.status, G4INPUT_TPCAL_INCOMPLETE, __ATOMIC_RELEASE);
            return "触摸校准·未完成";
        }
        uint8_t m = g_g4input_tp_cal.corner_mask & 0x0fu;
        if (m == 0u) return "触摸校准·请补点";
        if (m == 0x0eu) return "触摸校准·缺左上";
        if (m == 0x0du) return "触摸校准·缺右上";
        if (m == 0x0bu) return "触摸校准·缺右下";
        if (m == 0x07u) return "触摸校准·缺左下";
        if ((m & (uint8_t)(m - 1u)) == 0u) return "触摸校准·1/4";
        return "触摸校准·2/4";
    }
    int st = __atomic_load_n(&g_g4input_tp_cal.status, __ATOMIC_ACQUIRE);
    if (st == G4INPUT_TPCAL_SAVED)      return "触摸校准·已校准";
    if (st == G4INPUT_TPCAL_TEMP)       return "触摸校准·临时";
    if (st == G4INPUT_TPCAL_INCOMPLETE) return "触摸校准·未完成";
    return "触摸校准·待校准";
}

/* 在 libOb5 I-TpRecv 原始 16B 包 (pkt[0]=0x01000000, pkt[1]=(rx<<16)|ry, pkt[2]=state, pkt[3]=slot) 上执行采点与边缘拉伸
 * out_cal_event: 0=无校准事件, 1=捕获单角点(1..3/4), 2=四角采满并完成校准(4/4), -1=校准态点击被拒绝 */
static inline int g4input_tp_cal_process_pkt_ex(
    uint32_t *pkt, uint8_t dir0, uint8_t dir1,
    int safe_mode, uint64_t now_ms, int *out_dirty_notify, int *out_cal_event)
{
    if (out_dirty_notify) *out_dirty_notify = 0;
    if (out_cal_event)    *out_cal_event    = 0;
    if (safe_mode || pkt == NULL || pkt[0] != 0x01000000u) {
        return 0;
    }
    g4input_tp_cal_load_once();

    uint32_t xy    = pkt[1];
    uint32_t state = pkt[2];
    uint32_t slot  = pkt[3] & 0x0fu;
    int xy_valid   = (xy != 0xffffffffu && (xy >> 16u) <= 255u && (xy & 0xffffu) <= 255u);
    uint32_t raw_x = xy_valid ? ((xy >> 16u) & 0xffu) : 0u;
    uint32_t raw_y = xy_valid ? (xy & 0xffu) : 0u;
    uint8_t  dir   = (uint8_t)((dir0 & 1u) | ((dir1 & 1u) << 1u));

    if (__atomic_load_n(&g_g4input_tp_cal.armed, __ATOMIC_ACQUIRE) != 0) {
        if (now_ms >= g_g4input_tp_cal.arm_ms &&
            (now_ms - g_g4input_tp_cal.arm_ms) >= G4INPUT_TP_CAL_ARM_MS) {
            __atomic_store_n(&g_g4input_tp_cal.armed, 0, __ATOMIC_RELEASE);
            g_g4input_tp_cal.corner_mask = 0u;
            g_g4input_tp_cal.tracking    = 0u;
            g_g4input_tp_cal.bad         = 0u;
            __atomic_store_n(&g_g4input_tp_cal.status, G4INPUT_TPCAL_INCOMPLETE, __ATOMIC_RELEASE);
            if (out_dirty_notify) *out_dirty_notify = 1;
            logf_("DG7_TIMEOUT");
        } else {
            uint32_t lx = (dir & 1u) ? raw_x : (255u - raw_x);
            uint32_t ly = (dir & 2u) ? raw_y : (255u - raw_y);
            if (state == 0u) {
                /* 抬手确认单指无漂移角点 */
                if (g_g4input_tp_cal.tracking != 0u) {
                    uint64_t dur = (now_ms >= g_g4input_tp_cal.press_ms)
                        ? (now_ms - g_g4input_tp_cal.press_ms) : 0ULL;
                    uint32_t cx = (uint32_t)g_g4input_tp_cal.track_x;
                    uint32_t cy = (uint32_t)g_g4input_tp_cal.track_y;
                    if (g_g4input_tp_cal.bad != 0u ||
                        !(xy_valid || xy == 0xffffffffu) ||
                        g_g4input_tp_cal.track_dir != dir) {
                        if (out_cal_event) *out_cal_event = -1;
                        logf_("DG7_TAP_IGNORE reason=drift_or_slot x=%u y=%u dur=%llu bad=%u",
                              cx, cy, (unsigned long long)dur, (unsigned)g_g4input_tp_cal.bad);
                    } else if (now_ms < g_g4input_tp_cal.press_ms || dur > G4INPUT_TP_CAL_TAP_MAX_MS) {
                        if (out_cal_event) *out_cal_event = -1;
                        logf_("DG7_TAP_IGNORE reason=hold_too_long x=%u y=%u dur=%llu",
                              cx, cy, (unsigned long long)dur);
                    } else {
                        int x_edge = (cx < G4INPUT_TP_CAL_MAX_INSET || cx >= (256u - G4INPUT_TP_CAL_MAX_INSET));
                        int y_edge = (cy < G4INPUT_TP_CAL_MAX_INSET || cy >= (256u - G4INPUT_TP_CAL_MAX_INSET));
                        if (!x_edge || !y_edge) {
                            if (out_cal_event) *out_cal_event = -1;
                            logf_("DG7_TAP_IGNORE reason=not_in_corner x=%u y=%u inset_lim=%u dur=%llu",
                                  cx, cy, (unsigned)G4INPUT_TP_CAL_MAX_INSET, (unsigned long long)dur);
                        } else {
                            uint32_t idx = (cx < 128u) ? ((cy < 128u) ? 0u : 3u) : ((cy < 128u) ? 1u : 2u);
                            g_g4input_tp_cal.pts_x[idx] = (uint8_t)cx;
                            g_g4input_tp_cal.pts_y[idx] = (uint8_t)cy;
                            g_g4input_tp_cal.corner_mask |= (uint8_t)(1u << idx);
                            if (out_dirty_notify) *out_dirty_notify = 1;
                            if (out_cal_event)    *out_cal_event    = 1;
                            logf_("DG7_POINT #%u x=%u y=%u mask=%x",
                                  idx + 1u, cx, cy, (unsigned)g_g4input_tp_cal.corner_mask);

                            if ((g_g4input_tp_cal.corner_mask & 0x0fu) == 0x0fu) {
                                uint32_t l_log = g4input_tp_cal_combine_pair(g_g4input_tp_cal.pts_x[0], g_g4input_tp_cal.pts_x[3]);
                                uint32_t r_log = g4input_tp_cal_combine_pair(255u - g_g4input_tp_cal.pts_x[1], 255u - g_g4input_tp_cal.pts_x[2]);
                                uint32_t t_log = g4input_tp_cal_combine_pair(g_g4input_tp_cal.pts_y[0], g_g4input_tp_cal.pts_y[1]);
                                uint32_t b_log = g4input_tp_cal_combine_pair(255u - g_g4input_tp_cal.pts_y[2], 255u - g_g4input_tp_cal.pts_y[3]);
                                uint32_t raw_l = (g_g4input_tp_cal.track_dir & 1u) ? l_log : r_log;
                                uint32_t raw_r = (g_g4input_tp_cal.track_dir & 1u) ? r_log : l_log;
                                uint32_t raw_t = (g_g4input_tp_cal.track_dir & 2u) ? t_log : b_log;
                                uint32_t raw_b = (g_g4input_tp_cal.track_dir & 2u) ? b_log : t_log;
                                uint32_t raw_packed = (raw_l & 0xffu) |
                                                      ((raw_r & 0xffu) << 8u) |
                                                      ((raw_t & 0xffu) << 16u) |
                                                      ((raw_b & 0xffu) << 24u);
                                if (g4input_tp_cal_valid_packed(raw_packed)) {
                                    uint32_t packed = g4input_tp_cal_compensate_packed(raw_packed);
                                    __atomic_store_n(&g_g4input_tp_cal.armed, 0, __ATOMIC_RELEASE);
                                    g_g4input_tp_cal.corner_mask = 0u;
                                    int saved = g4input_tp_cal_save_atomic(packed);
                                    __atomic_store_n(&g_g4input_tp_cal.packed_lrtb, packed, __ATOMIC_RELEASE);
                                    __atomic_store_n(&g_g4input_tp_cal.status,
                                                     saved ? G4INPUT_TPCAL_SAVED : G4INPUT_TPCAL_TEMP,
                                                     __ATOMIC_RELEASE);
                                    __sync_add_and_fetch(&g_g4input_tp_cal_complete_seq, 1u);
                                    if (out_cal_event) *out_cal_event = 2;
                                    logf_("DG7_CAL raw=(%u,%u,%u,%u) eff=(%u,%u,%u,%u) saved=%d",
                                          raw_l, raw_r, raw_t, raw_b,
                                          packed & 0xffu, (packed >> 8u) & 0xffu,
                                          (packed >> 16u) & 0xffu, (packed >> 24u) & 0xffu, saved);
                                } else {
                                    g_g4input_tp_cal.corner_mask = 0u;
                                    if (out_cal_event) *out_cal_event = -1;
                                    logf_("DG7_REJECT inset=%08x retry=1", raw_packed);
                                }
                            }
                        }
                    }
                }
                g_g4input_tp_cal.tracking = 0u;
                g_g4input_tp_cal.bad      = 0u;
            } else if (!xy_valid || slot != 0u || state >= 3u) {
                g_g4input_tp_cal.bad = 1u;
            } else if (g_g4input_tp_cal.tracking == 0u) {
                if (g_g4input_tp_cal.track_dir != dir) {
                    g_g4input_tp_cal.corner_mask = 0u;
                }
                g_g4input_tp_cal.tracking  = 1u;
                g_g4input_tp_cal.bad       = 0u;
                g_g4input_tp_cal.track_dir = dir;
                g_g4input_tp_cal.track_x   = (uint8_t)lx;
                g_g4input_tp_cal.track_y   = (uint8_t)ly;
                g_g4input_tp_cal.press_ms  = now_ms;
            } else {
                uint32_t dx = (lx >= g_g4input_tp_cal.track_x) ? (lx - g_g4input_tp_cal.track_x) : (g_g4input_tp_cal.track_x - lx);
                uint32_t dy = (ly >= g_g4input_tp_cal.track_y) ? (ly - g_g4input_tp_cal.track_y) : (g_g4input_tp_cal.track_y - ly);
                if (dx > G4INPUT_TP_CAL_DRIFT_MAX || dy > G4INPUT_TP_CAL_DRIFT_MAX ||
                    g_g4input_tp_cal.track_dir != dir) {
                    g_g4input_tp_cal.bad = 1u;
                }
            }
        }
        /* 处于四角校准采点态时不叠加旧校准拉伸，保持原始物理采样不受历史残值干扰 */
        if (__atomic_load_n(&g_g4input_tp_cal.armed, __ATOMIC_ACQUIRE) != 0) {
            return 0;
        }
    }

    uint32_t packed = __atomic_load_n(&g_g4input_tp_cal.packed_lrtb, __ATOMIC_ACQUIRE);
    if (packed != 0u && xy_valid && g4input_tp_cal_valid_packed(packed)) {
        uint32_t nx = g4input_tp_cal_remap_axis(raw_x, (uint8_t)(packed & 0xffu), (uint8_t)((packed >> 8u) & 0xffu));
        uint32_t ny = g4input_tp_cal_remap_axis(raw_y, (uint8_t)((packed >> 16u) & 0xffu), (uint8_t)((packed >> 24u) & 0xffu));
        uint32_t new_xy = (nx << 16u) | ny;
        if (new_xy != xy) {
            pkt[1] = new_xy;
            return 1;
        }
    }
    return 0;
}

/* 全屏触控边缘补偿封装：当开启全屏触控且尚未校准 (packed==0) 时，
 * 使用温和默认边框补偿 (12,12,10,10) 将 RTOS st=1 物理边缘单击 [15..240] 伸展至 [10..629]px，消除左右最边缘单击无响应 */
static inline int g4input_tp_cal_process_pkt_fs(
    uint32_t *pkt, uint8_t dir0, uint8_t dir1,
    int safe_mode, int touch_fs, uint64_t now_ms, int *out_dirty_notify, int *out_cal_event)
{
    int rc = g4input_tp_cal_process_pkt_ex(
        pkt, dir0, dir1, safe_mode, now_ms, out_dirty_notify, out_cal_event);
    if (rc != 0 || safe_mode || !touch_fs || pkt == NULL || pkt[0] != 0x01000000u ||
        __atomic_load_n(&g_g4input_tp_cal.armed, __ATOMIC_ACQUIRE) != 0 ||
        __atomic_load_n(&g_g4input_tp_cal.packed_lrtb, __ATOMIC_ACQUIRE) != 0u) {
        return rc;
    }
    uint32_t xy = pkt[1];
    if (xy == 0xffffffffu || (xy >> 16u) > 255u || (xy & 0xffffu) > 255u) {
        return 0;
    }
    uint32_t raw_x = (xy >> 16u) & 0xffu;
    uint32_t raw_y = xy & 0xffu;
    uint32_t def_p = G4INPUT_TP_FS_DEFAULT_PACKED;
    uint32_t nx = g4input_tp_cal_remap_axis(raw_x, (uint8_t)(def_p & 0xffu), (uint8_t)((def_p >> 8u) & 0xffu));
    uint32_t ny = g4input_tp_cal_remap_axis(raw_y, (uint8_t)((def_p >> 16u) & 0xffu), (uint8_t)((def_p >> 24u) & 0xffu));
    uint32_t new_xy = (nx << 16u) | ny;
    if (new_xy != xy) {
        pkt[1] = new_xy;
        return 1;
    }
    return 0;
}

static inline int g4input_tp_cal_process_pkt(
    uint32_t *pkt, uint8_t dir0, uint8_t dir1,
    int safe_mode, uint64_t now_ms, int *out_dirty_notify)
{
    return g4input_tp_cal_process_pkt_ex(pkt, dir0, dir1, safe_mode, now_ms, out_dirty_notify, NULL);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_INPUT_H */
