#ifndef _G4HOST_BRIDGE_ISP_H_
#define _G4HOST_BRIDGE_ISP_H_

/* =========================================================================
 * g4host_bridge_isp.h —— Sony ZV-E10 (Gen 4) 宿主移植 Gen 5 ASTRA
 * 模块 5：ISP 色彩与白平衡管线跨代桥接层 (Production v1.0)
 *
 * 核心职责：
 *   1. 根治调色 Worker（TID 490）在 0x60e420 处因等待 0x0059000e 队列 ACK 陷入
 *      COND_WAIT_SLOW 导致的参数挂起与超时死等问题；
 *   2. 实现五代「创意外观 (Creative Look)」至四代「创意风格 (Creative Style / COLOR_MODE)」
 *      的协议线码转译器（PID_SET_COLOR_MODE 0x4039，对齐四代 0 起始 VALUEID_COLOR_* 枚举）；
 *   3. 白平衡（色温 K 值、AB 轴调谐、GM 轴调谐）经由 CamUserIf 0x00030001 透传。
 *   注：经逆向验证，ZV-1M2 (Gen 5) appFw.so .rel.plt 未导入 mpr::SetLutData（rodata 中的
 *       "mpr_setLutData" 仅为调试枚举名 0x56），故无需安装失效的 3D LUT 桩。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "g4host_bridge_isp_liro.h"

#ifndef ASTRA_ENABLE_IPC_PROBE
#define ASTRA_ENABLE_IPC_PROBE 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * 宿主底层工具前向声明（由 appFwBoot_g4host.c 宿主环境提供）
 * ------------------------------------------------------------------------- */
#ifndef G4HOST_TOOL_DECLS
#define G4HOST_TOOL_DECLS
static void logf_(const char *fmt, ...);
static void patch_thumb_jump(void *target, void *replacement, const char *name);
static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name);
#endif

/* -------------------------------------------------------------------------
 * 常量与命令字定义
 * ------------------------------------------------------------------------- */

/* VDF 视觉处理子系统与停靠下行队列 */
#define G4ISP_QUEUE_VDF_DN              0x0059000eu  /* 四代 grm_dn_vdf_if 队列 */
#define G4ISP_SUBSYS_VDF                0x2001u      /* VDF 子系统标识 */
#define G4ISP_CMD_VDF_SET_HDMI_EX       0x0117u      /* 五代独有 VDF 0x2001/0x0117 (四代无实现，4K HDMI 初始化超时 2.5s) */
#define G4ISP_CMD_VDF_GET_DEVICE_INFO   0x0121u      /* 五代独有命令 (四代 midConvTableToVdf 不存在) */
#define G4ISP_CMD_VDF_SET_HISTOGRAM     0x0204u      /* VDF_SRVC_SET_HISTOGRAM (直方图控制) */
#define G4ISP_CMD_VDF_SET               0x0211u      /* VDF 画质/矩阵设置命令 */
#define G4ISP_PARAM_SPOT_BOOST          0x02d1u      /* BKID_APP_MR_setting_custom_spot_boost_set (721) */
#define G4ISP_VDF_BL_MAX                32u          /* 动态超时的五代独有 VDF 命令黑名单容量 */
#define G4ISP_VDF_BL_THRESHOLD            2u         /* 普通命令连续超时阈值，防止偶发抖动误拉黑 */
#define G4ISP_VDF_BL_PROTECTED_THRESHOLD  4u         /* 已知四代原生命令(如 0x0204 直方图)保护阈值 */

/* P0 次级下行阻塞队列 (enter_rec_movie_mode_proc / enter_rec_still_mode_proc) */
#define G4ISP_QUEUE_ADF_DN              0x0058003fu  /* ADF (subsys=0x2004) 下行队列 */
#define G4ISP_SUBSYS_ADF                0x2004u
#define G4ISP_CMD_ADF_SET_MIC_DIR       0x0455u      /* 五代独有麦克风指向性设置 (四代 0 命中，超时 3000ms) */
#define G4ISP_CMD_ADF_0456              0x0456u      /* 五代独有 adf_get_mic_directivity 轮询命令 (四代超时 3000ms, r2=0xffffffe1; 非麦克风电平) */
#define G4ISP_CMD_ADF_0122              0x0122u      /* 0x2b27aa8 内联检查 resp[8]，绕过 0x2b22290 */
#define G4ISP_CMD_ADF_SET_PEAK_DETECT   0x0123u      /* ADF_PRM_SET_PEAK_DETECT (四/五代同协议，返回 0x38B 共享内存物理地址) */
#define G4ISP_CMD_ADF_OUTPIN_MUTE       0x0103u      /* adf_set_audio_outpin_mute (部分机身/唤醒态 DSP 超时 3000ms) */
#define G4ISP_CMD_ADF_SET_TTS_OUT       0x020eu      /* 五代独有 adf_sys_set_text_speech_output (四代 0 命中，超时 3000ms) */
#define G4ISP_APPFW_OFF_PEAK_THRESH_TBL 0x082b421eu  /* appFw.so .bss 16x uint16_t 电平条阈值表 (0x02b23478 查表) */
#define G4ISP_PEAK_THRESH_COUNT         16u
#define G4ISP_PEAK_SHM_SIZE             0x38u

#define G4ISP_QUEUE_STILL_EX_DN         0x009a015au  /* enter_rec_still_mode_proc 0x2b2db60 (timeout=-1 无限等待!) */
#define G4ISP_SUBSYS_STILL_EX           0x2500u
#define G4ISP_CMD_STILL_EX_0102         0x0102u

#define G4ISP_QUEUE_STILL_AUX_DN        0x005a0048u  /* enter_rec_still_mode_proc 0x2b2513c (subsys=0x2002) */
#define G4ISP_SUBSYS_STILL_AUX          0x2002u

/* 四代 DefObjCamera 消息 ID 与 CamUserIf COLOR_MODE / Picture Profile PID */
#define G4ISP_PID_SET_COLOR_MODE        0x4039u      /* CamUserIf PID_SET_COLOR_MODE */
#define G4ISP_PID_SET_CONTRAST          0x403au      /* CamUserIf PID_SET_CONTRAST (-9..+9) */
#define G4ISP_PID_SET_SATURATION        0x403bu      /* CamUserIf PID_SET_SATURATION (-9..+9) */
#define G4ISP_PID_SET_SHARPNESS         0x403cu      /* CamUserIf PID_SET_SHARPNESS (0..9) */
#define G4ISP_PID_SET_PICTURE_PROFILE   0x4066u      /* CamUserIf PID_SET_PICTURE_PROFILE (54 B) */
#define G4ISP_PID_SET_HIGHLIGHT         0x4172u      /* 五代独有 PID_SET_HIGHLIGHT (-9..+9) */
#define G4ISP_PID_SET_SHADOW            0x4173u      /* 五代独有 PID_SET_SHADOW (-9..+9) */
#define G4ISP_PID_SET_FADE              0x4174u      /* 五代独有 PID_SET_FADE (0..9) */
#define G4ISP_PID_SET_FINENESS          0x4175u      /* 五代独有 PID_SET_FINENESS / Sharpness Range (1..5) */
#define G4ISP_PID_SET_CLARITY           0x4176u      /* 五代独有 PID_SET_CLARITY (0..9) */
#define G4ISP_PP_MSG_SIZE               54u
#define G4ISP_4074_OFF_COLOR_MODE       0x17cu
#define G4ISP_4074_OFF_CONTRAST         0x185u
#define G4ISP_4074_OFF_SATURATION       0x18eu
#define G4ISP_4074_OFF_SHARPNESS        0x197u
#define G4ISP_4074_OFF_PP               0x24eu
/* 五代 0x4074 未截断原包中的 5 项新增创意外观微调字段偏移 */
#define G4ISP_4074_OFF_HIGHLIGHT        0x6a9u
#define G4ISP_4074_OFF_SHADOW           0x6b2u
#define G4ISP_4074_OFF_FADE             0x6bbu
#define G4ISP_4074_OFF_FINENESS         0x6c4u
#define G4ISP_4074_OFF_CLARITY          0x6cdu
#define G4ISP_LOOK_RECIPE_COUNT         10u
#define G4ISP_MSGID_SET_WB_MODE_CMD     95u          /* 0x5f: 设置白平衡模式 */
#define G4ISP_MSGID_SET_WB_MODE_CMP     96u          /* 0x60: 设置白平衡完成 */
#define G4ISP_MSGID_SET_WB_SHIFT_CMD    97u          /* 0x61: 设置白平衡偏移 */
#define G4ISP_MSGID_SET_WB_SHIFT_CMP    98u          /* 0x62: 设置白平衡偏移完成 */
#define G4ISP_MSGID_SET_COLOR_MODE_CMD  135u         /* 0x87: 设置创意风格 (COLOR_MODE) */
#define G4ISP_MSGID_SET_COLOR_MODE_CMP  136u         /* 0x88: 设置创意风格完成 */

/* 五代创意外观 (Creative Look) PID_SET_COLOR_MODE(0x4039) 全部 10 档线码 (appFw.so + 0x02b464da TBB) */
enum G4IspG5LookWireId {
    G4ISP_G5_WIRE_ST  = 0x00u, /* Standard (ST) */
    G4ISP_G5_WIRE_VV  = 0x01u, /* Vivid (VV) */
    G4ISP_G5_WIRE_NT  = 0x02u, /* Neutral (NT) */
    G4ISP_G5_WIRE_PT  = 0x03u, /* Portrait (PT) */
    G4ISP_G5_WIRE_BW  = 0x05u, /* Black & White (BW) */
    G4ISP_G5_WIRE_SE  = 0x0du, /* Sepia (SE) */
    G4ISP_G5_WIRE_FL  = 0x0fu, /* Film (胶片 FL) */
    G4ISP_G5_WIRE_VV2 = 0x10u, /* Vivid 2 (VV2) */
    G4ISP_G5_WIRE_IN  = 0x11u, /* Instant (拍立得 IN) */
    G4ISP_G5_WIRE_SH  = 0x12u, /* Soft Highkey (柔和高调 SH) */
    G4ISP_G5_WIRE_FL2 = 0x13u, /* Film 2 (怀旧胶片 FL2, ASTRA 扩展) */
    G4ISP_G5_WIRE_FL3 = 0x14u, /* Film 3 (冷调胶片 FL3, ASTRA 扩展) */
    G4ISP_G5_WIRE_OFF = 0xffu  /* Off */
};

/* 四代创意风格 (Creative Style / COLOR_MODE) 0 起始线码 (libObj.so VALUEID_COLOR_*) */
enum G4IspG4ColorModeId {
    G4ISP_G4_COLOR_STD        = 0x00u, /* VALUEID_COLOR_STD */
    G4ISP_G4_COLOR_VIVID      = 0x01u, /* VALUEID_COLOR_VIVID */
    G4ISP_G4_COLOR_NEUTRAL    = 0x02u, /* VALUEID_COLOR_NEUTRAL */
    G4ISP_G4_COLOR_PORTRAIT   = 0x03u, /* VALUEID_COLOR_PORTRAIT */
    G4ISP_G4_COLOR_LANDSCAPE  = 0x04u, /* VALUEID_COLOR_LANDSCAPE */
    G4ISP_G4_COLOR_BW         = 0x05u, /* VALUEID_COLOR_BW */
    G4ISP_G4_COLOR_CLEAR      = 0x06u, /* VALUEID_COLOR_CLEAR */
    G4ISP_G4_COLOR_DEEP       = 0x07u, /* VALUEID_COLOR_DEEP */
    G4ISP_G4_COLOR_LIGHT      = 0x08u, /* VALUEID_COLOR_LIGHT */
    G4ISP_G4_COLOR_SUNSET     = 0x09u, /* VALUEID_COLOR_SUNSET */
    G4ISP_G4_COLOR_NIGHT      = 0x0au, /* VALUEID_COLOR_NIGHT */
    G4ISP_G4_COLOR_RED_LEAVES = 0x0bu, /* VALUEID_COLOR_RED_LEAVES */
    G4ISP_G4_COLOR_REAL       = 0x0cu, /* VALUEID_COLOR_REAL */
    G4ISP_G4_COLOR_SEPIA      = 0x0du, /* VALUEID_COLOR_SEPIA */
    G4ISP_G4_COLOR_MONOTONE   = 0x0eu  /* VALUEID_COLOR_MONOTONE */
};

/* -------------------------------------------------------------------------
 * 数据结构体定义
 * ------------------------------------------------------------------------- */

/* 四代白平衡参数结构体 (MSGID_SET_WB_MODE_CMD 映射) */
typedef struct {
    uint32_t wb_mode;          /* 0x953d: PARAMID_WB_MODE_SET (VALUEID_WB_*) */
    uint32_t color_temp;       /* 0x953e: PARAMID_WB_COLOR_TEMP_SET (2500K - 9900K) */
    uint32_t color_filter;     /* 0x953f: PARAMID_WB_COLOR_FILTER */
    int32_t  tuning_axis_ab;   /* 0x9540: PARAMID_WB_TUNING_AXIS_0 (Amber-Blue) */
    int32_t  tuning_axis_gm;   /* 0x9b38: PARAMID_WB_TUNING_AXIS_1 (Green-Magenta) */
    int32_t  subdiv_axis_ab;   /* 0xa020: PARAMID_WB_TUNING_AXIS_SUBDIV_0 */
    int32_t  subdiv_axis_gm;   /* 0x9541: PARAMID_WB_TUNING_AXIS_SUBDIV_1 */
    uint32_t auto_priority;    /* 0x9542: PARAMID_WB_AUTO_COLOR_PRIORITY_SET */
    uint32_t custom_ch;        /* 0x9543: PARAMID_CUSTOM_WB_SAVE_CH */
} g4isp_g4_wb_mode_param_t;

/* VDF 命令连续超时状态项 */
typedef struct {
    uint16_t cmd;
    uint8_t  timeout_streak;
    uint8_t  blacklisted;
} g4isp_vdf_cmd_state_t;

typedef struct {
    int8_t  contrast;
    int8_t  highlight;
    int8_t  shadow;
    int8_t  fade;
    int8_t  saturation;
    int8_t  sharpness;
    uint8_t sharpness_set;
    int8_t  fineness;
    int8_t  clarity;
} g4isp_look_sliders_t;

/* ISP 桥接状态上下文 */
typedef struct {
    uintptr_t app_base;
    uintptr_t libobj_base;
    uint32_t  vdf_ack_count;
    uint32_t  vdf_pass_count;
    uint32_t  vdf_timeout_count;
    uint32_t  vdf_hist_count;
    uint32_t  adf_stub_count;
    uint32_t  adf_peak_log_count;
    uint32_t  still_ex_stub_count;
    uint32_t  still_aux_tmo_count;
    volatile int vdf_bl_lock;
    uint32_t              vdf_state_count;
    g4isp_vdf_cmd_state_t vdf_states[G4ISP_VDF_BL_MAX];
    uint32_t  look_trans_count;
    uint32_t  pp_synth_count;
    uint32_t  wb_trans_count;
    uint32_t  lut_stub_count;
    uint8_t   active_g5_look_wire;
    uint8_t   user_pp_active;
    uint8_t   synth_pp_active;
    g4isp_look_sliders_t sliders;
    
    /* 当前生效色彩状态缓存 */
    uint32_t  cur_look_id;
    int32_t   cur_contrast_g4;
    int32_t   cur_saturation_g4;
    int32_t   cur_sharpness_g4;
    uint32_t  cur_wb_mode;
    uint32_t  cur_color_temp;
    int32_t   cur_tuning_ab;
    int32_t   cur_tuning_gm;
} g4isp_context_t;

static g4isp_context_t g_g4isp_ctx;

/* -------------------------------------------------------------------------
 * 内部辅助函数
 * ------------------------------------------------------------------------- */

static inline uint64_t g4isp_msec_now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static inline uint16_t g4isp_rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t g4isp_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int g4isp_check_and_seed_peak_thresh_tbl(uint16_t *tbl) {
    if (tbl == NULL) {
        return 0;
    }
    /* 实测固件把前 15 档留在 0、仅第 16 档是 0xFFFF (=未初始化哨兵)，
     * 旧判定要求 16 项全 0 永远不成立，所以查表恒落到第 16 档 = 电平条恒满。
     * 改为前 15 档全 0 就补全默认阈值。 */
    int all_zero = 1;
    for (uint32_t i = 0u; i + 1u < G4ISP_PEAK_THRESH_COUNT; i++) {
        if (tbl[i] != 0u) {
            all_zero = 0;
            break;
        }
    }
    if (!all_zero) {
        return 0;
    }
    /* 默认 16 阶对数峰值阈值 (-48 dBFS ~ 0 dBFS，每阶 3 dB，对应 16-bit 峰值 0..32767) */
    static const uint16_t k_default_peak_tbl[G4ISP_PEAK_THRESH_COUNT] = {
        130u, 184u, 260u, 368u, 519u, 734u, 1036u, 1464u,
        2068u, 2920u, 4125u, 5827u, 8231u, 11626u, 16423u, 23197u
    };
    /* 表在 appFw RW LOAD 的 BSS 段内 (vaddr 0x082b421e)，查表函数 0x02b23478 读它。
     * 写入 16 阶对数阈值，修复电平条恒满。 */
    memcpy(tbl, k_default_peak_tbl, sizeof(k_default_peak_tbl));
    __sync_synchronize();
    return 1;
}

#if ASTRA_ENABLE_IPC_PROBE
static inline void g4isp_diag_peak_detect_shm(uint32_t phys_addr) {
    if (phys_addr == 0u) {
        return;
    }
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) {
        logf_("G4ISP: [ADF_PEAK] open(/dev/mem) 失败，无法读取 phys=0x%08x", phys_addr);
        return;
    }
    uintptr_t page = (uintptr_t)(phys_addr & ~0xfffu);
    size_t off = (size_t)(phys_addr & 0xfffu);
    size_t map_len = (off + G4ISP_PEAK_SHM_SIZE > 0x1000u) ? 0x2000u : 0x1000u;
    void *mapped = mmap(NULL, map_len, PROT_READ, MAP_SHARED, fd, (off_t)page);
    if (mapped == MAP_FAILED) {
        close(fd);
        logf_("G4ISP: [ADF_PEAK] mmap(/dev/mem phys=0x%08x) 失败", phys_addr);
        return;
    }
    uint8_t shm[G4ISP_PEAK_SHM_SIZE];
    memcpy(shm, (const uint8_t *)mapped + off, sizeof(shm));
    munmap(mapped, map_len);
    close(fd);

    logf_("G4ISP: [ADF_PEAK_SHM phys=0x%08x] seq=[%u %u] ch_en=0x%08x b8=%u cur=[%u %u %u %u] b1=[%u %u] b2=[%u %u] ridx=%u widx=%u",
          phys_addr,
          (unsigned)g4isp_rd16(shm + 0x00u), (unsigned)g4isp_rd16(shm + 0x02u),
          g4isp_rd32(shm + 0x04u), (unsigned)shm[0x08u],
          (unsigned)g4isp_rd16(shm + 0x0cu), (unsigned)g4isp_rd16(shm + 0x0eu),
          (unsigned)g4isp_rd16(shm + 0x10u), (unsigned)g4isp_rd16(shm + 0x12u),
          (unsigned)g4isp_rd16(shm + 0x18u), (unsigned)g4isp_rd16(shm + 0x1au),
          (unsigned)g4isp_rd16(shm + 0x24u), (unsigned)g4isp_rd16(shm + 0x26u),
          g4isp_rd32(shm + 0x30u), g4isp_rd32(shm + 0x34u));
}
#endif /* ASTRA_ENABLE_IPC_PROBE */

/* 四代 ZV-E10 音频 DSP 不支持五代 ADF cmd=0x0103 (adf_set_audio_outpin_mute)，实机每次下发必卡满 3000ms (r2=-31)，
 * 导致冷启动与每次 WBI 暖唤醒后的第一声合焦提示音固定延迟 3 秒；开机起默认常开熔断直返 0ms 成功回执。 */
static volatile uint32_t g_g4isp_adf_0103_circuit_open = 1u;

static inline void g4isp_reset_adf_wake_state(void)
{
    __atomic_store_n(&g_g4isp_adf_0103_circuit_open, 1u, __ATOMIC_RELEASE);
}

static inline int g4isp_is_adf_0103_circuit_open(void)
{
    return (__atomic_load_n(&g_g4isp_adf_0103_circuit_open, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

static inline int g4isp_handle_adf_peak_detect_resp(
    uintptr_t tbl_va, uint8_t en, int orig_rc, uint32_t err, uint32_t phys, uint64_t dt_ms)
{
    uint32_t pc = __sync_add_and_fetch(&g_g4isp_ctx.adf_peak_log_count, 1u);
    if (pc <= 16u) {
        logf_("G4ISP: [ADF_PEAK #%u] 0x0058003f cmd=0x0123 en=%u -> rc=%d err=0x%08x phys=0x%08x dt=%llu ms",
              pc, (unsigned)en, orig_rc, err, phys, (unsigned long long)dt_ms);
    }
    int seeded = 0;
    if (en == 1u && err == 0u) {
        if (tbl_va != 0u) {
            uint16_t *tbl = (uint16_t *)tbl_va;
            uint16_t b0 = tbl[0], b1 = tbl[1], b14 = tbl[14], b15 = tbl[15];
            seeded = g4isp_check_and_seed_peak_thresh_tbl(tbl);
            if (pc <= 16u || seeded != 0) {
                logf_("G4ISP: [ADF_PEAK_TBL @0x%lx] before=[%u %u .. %u %u] seeded=%d after=[%u %u .. %u %u]",
                      (unsigned long)tbl,
                      (unsigned)b0, (unsigned)b1, (unsigned)b14, (unsigned)b15,
                      seeded,
                      (unsigned)tbl[0], (unsigned)tbl[1], (unsigned)tbl[14], (unsigned)tbl[15]);
                logf_("G4ISP: [ADF_PEAK_TBL_FULL] [%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u]",
                      (unsigned)tbl[0], (unsigned)tbl[1], (unsigned)tbl[2], (unsigned)tbl[3],
                      (unsigned)tbl[4], (unsigned)tbl[5], (unsigned)tbl[6], (unsigned)tbl[7],
                      (unsigned)tbl[8], (unsigned)tbl[9], (unsigned)tbl[10], (unsigned)tbl[11],
                      (unsigned)tbl[12], (unsigned)tbl[13], (unsigned)tbl[14], (unsigned)tbl[15]);
            }
        }
#if ASTRA_ENABLE_IPC_PROBE
        if (pc <= 16u && phys != 0u) {
            g4isp_diag_peak_detect_shm(phys);
        }
#else
        (void)phys;
#endif
    }
    return seeded;
}

static inline void g4isp_fill_vdf_fake_ack(void *resp, uint32_t resp_len) {
    if (resp != NULL && resp_len >= 8u) {
        uint32_t clear_len = (resp_len <= 4096u) ? resp_len : 16u;
        memset(resp, 0, clear_len);
    }
}

static inline uint8_t g4isp_vdf_bl_threshold(uint16_t cmd) {
    return (cmd == G4ISP_CMD_VDF_SET_HISTOGRAM)
        ? (uint8_t)G4ISP_VDF_BL_PROTECTED_THRESHOLD
        : (uint8_t)G4ISP_VDF_BL_THRESHOLD;
}

static inline int g4isp_vdf_bl_contains(uint16_t cmd) {
    int found = 0;
    while (__sync_lock_test_and_set(&g_g4isp_ctx.vdf_bl_lock, 1)) {}
    uint32_t n = g_g4isp_ctx.vdf_state_count;
    if (n > G4ISP_VDF_BL_MAX) n = G4ISP_VDF_BL_MAX;
    for (uint32_t i = 0; i < n; i++) {
        const g4isp_vdf_cmd_state_t *s = &g_g4isp_ctx.vdf_states[i];
        if (s->cmd == cmd && s->blacklisted != 0u) {
            found = 1;
            break;
        }
    }
    __sync_lock_release(&g_g4isp_ctx.vdf_bl_lock);
    return found;
}

static inline int g4isp_vdf_bl_add(uint16_t cmd) {
    int added = 0;
    while (__sync_lock_test_and_set(&g_g4isp_ctx.vdf_bl_lock, 1)) {}
    uint32_t n = g_g4isp_ctx.vdf_state_count;
    if (n > G4ISP_VDF_BL_MAX) n = G4ISP_VDF_BL_MAX;
    g4isp_vdf_cmd_state_t *slot = NULL;
    g4isp_vdf_cmd_state_t *reclaim = NULL;
    for (uint32_t i = 0; i < n; i++) {
        g4isp_vdf_cmd_state_t *s = &g_g4isp_ctx.vdf_states[i];
        if (s->cmd == cmd) {
            slot = s;
            break;
        }
        if (reclaim == NULL && s->blacklisted == 0u && s->timeout_streak == 0u) {
            reclaim = s;
        }
    }
    if (slot == NULL) {
        if (n < G4ISP_VDF_BL_MAX) {
            slot = &g_g4isp_ctx.vdf_states[n];
            g_g4isp_ctx.vdf_state_count = n + 1u;
        } else if (reclaim != NULL) {
            slot = reclaim;
        }
    }
    if (slot != NULL) {
        if (slot->cmd != cmd || slot->blacklisted == 0u) {
            added = 1;
        }
        slot->cmd = cmd;
        slot->blacklisted = 1u;
        slot->timeout_streak = g4isp_vdf_bl_threshold(cmd);
    }
    __sync_lock_release(&g_g4isp_ctx.vdf_bl_lock);
    return added;
}

static inline int g4isp_vdf_record_timeout(uint16_t cmd, uint8_t *out_streak, uint8_t *out_threshold) {
    uint8_t th = g4isp_vdf_bl_threshold(cmd);
    uint8_t streak = 1u;
    int now_bl = 0;
    while (__sync_lock_test_and_set(&g_g4isp_ctx.vdf_bl_lock, 1)) {}
    uint32_t n = g_g4isp_ctx.vdf_state_count;
    if (n > G4ISP_VDF_BL_MAX) n = G4ISP_VDF_BL_MAX;
    g4isp_vdf_cmd_state_t *slot = NULL;
    g4isp_vdf_cmd_state_t *reclaim = NULL;
    for (uint32_t i = 0; i < n; i++) {
        g4isp_vdf_cmd_state_t *s = &g_g4isp_ctx.vdf_states[i];
        if (s->cmd == cmd) {
            slot = s;
            break;
        }
        if (reclaim == NULL && s->blacklisted == 0u && s->timeout_streak == 0u) {
            reclaim = s;
        }
    }
    if (slot == NULL) {
        if (n < G4ISP_VDF_BL_MAX) {
            slot = &g_g4isp_ctx.vdf_states[n];
            memset(slot, 0, sizeof(*slot));
            slot->cmd = cmd;
            g_g4isp_ctx.vdf_state_count = n + 1u;
        } else if (reclaim != NULL) {
            slot = reclaim;
            memset(slot, 0, sizeof(*slot));
            slot->cmd = cmd;
        }
    }
    if (slot != NULL) {
        if (slot->timeout_streak < 255u) {
            slot->timeout_streak++;
        }
        if (slot->timeout_streak >= th) {
            slot->blacklisted = 1u;
        }
        streak = slot->timeout_streak;
        now_bl = (slot->blacklisted != 0u) ? 1 : 0;
    }
    __sync_lock_release(&g_g4isp_ctx.vdf_bl_lock);
    if (out_streak != NULL) *out_streak = streak;
    if (out_threshold != NULL) *out_threshold = th;
    return now_bl;
}

static inline void g4isp_vdf_reset_streak(uint16_t cmd) {
    while (__sync_lock_test_and_set(&g_g4isp_ctx.vdf_bl_lock, 1)) {}
    uint32_t n = g_g4isp_ctx.vdf_state_count;
    if (n > G4ISP_VDF_BL_MAX) n = G4ISP_VDF_BL_MAX;
    for (uint32_t i = 0; i < n; i++) {
        g4isp_vdf_cmd_state_t *s = &g_g4isp_ctx.vdf_states[i];
        if (s->cmd == cmd && s->blacklisted == 0u) {
            s->timeout_streak = 0u;
            break;
        }
    }
    __sync_lock_release(&g_g4isp_ctx.vdf_bl_lock);
}

/* 将五代独有 PID_SET_COLOR_MODE(0x4039) 线码重映射为四代兼容的 VALUEID_COLOR_* (0x00..0x0e)
 * 共享线码 (0x00 STD / 0x01 VIVID / 0x02 NEUTRAL / 0x03 PORTRAIT / 0x05 BW / 0x0d SEPIA / 0xff OFF) 原样透传 */
static inline int g4isp_normalize_color_mode_wire(uint8_t *code) {
    if (code == NULL) return 0;
    uint8_t raw = *code;
    uint8_t mapped = raw;
    switch (raw) {
        case G4ISP_G5_WIRE_FL:  mapped = G4ISP_G4_COLOR_DEEP;  break; /* G5 FL  (0x0f) -> G4 DEEP  (0x07) */
        case G4ISP_G5_WIRE_VV2: mapped = G4ISP_G4_COLOR_CLEAR; break; /* G5 VV2 (0x10) -> G4 CLEAR (0x06), 与 VV(0x01) 区分 */
        case G4ISP_G5_WIRE_IN:  mapped = G4ISP_G4_COLOR_LIGHT; break; /* G5 IN  (0x11) -> G4 LIGHT (0x08) */
        case G4ISP_G5_WIRE_SH:  mapped = G4ISP_G4_COLOR_CLEAR; break; /* G5 SH  (0x12) -> G4 CLEAR (0x06) */
        case G4ISP_G5_WIRE_FL2: mapped = G4ISP_G4_COLOR_DEEP;  break; /* G5 FL2 (0x13) -> G4 DEEP  (0x07), 严禁原生越界下发 */
        case G4ISP_G5_WIRE_FL3: mapped = G4ISP_G4_COLOR_DEEP;  break; /* G5 FL3 (0x14) -> G4 DEEP  (0x07), 严禁原生越界下发 */
        default: return 0;
    }
    *code = mapped;
    g_g4isp_ctx.cur_look_id = (uint32_t)mapped;
    uint32_t tc = __sync_add_and_fetch(&g_g4isp_ctx.look_trans_count, 1u);
    if (tc <= 30u || (tc % 50u) == 0u) {
        logf_("G4ISP: [COLOR_MODE_FIX #%u] PID_SET_COLOR_MODE(0x4039) G5=0x%02x -> G4=0x%02x",
              tc, (unsigned)raw, (unsigned)mapped);
    }
    return 1;
}

/* -------------------------------------------------------------------------
 * F4: 五代 Creative Look (FL/VV2/IN/SH) -> 四代 PID 0x4066 54B 硬件 ISP 合成
 * ------------------------------------------------------------------------- */

/* appFw.so + 0x02b3de44 (PP_COLOR_MODE) 与 + 0x02b3db90 (PP_GAMMA_TYPE) 实测线码表 */
#define G4ISP_PP_CM_PRO           3u
#define G4ISP_PP_CM_ITU709_MATRIX 4u
#define G4ISP_PP_CM_MOVIE         5u
#define G4ISP_PP_CM_STILL         6u
#define G4ISP_PP_CM_CINEMA        7u
#define G4ISP_PP_CM_BW            8u
#define G4ISP_PP_CM_SGAMUT        9u
#define G4ISP_PP_CM_SGAMUT3       10u
#define G4ISP_PP_CM_SGAMUT3_CINE  11u
#define G4ISP_PP_CM_709           21u
#define G4ISP_PP_CM_BT2020        22u

#define G4ISP_PP_GAMMA_ITU709     3u
#define G4ISP_PP_GAMMA_MOVIE      4u
#define G4ISP_PP_GAMMA_STILL      5u
#define G4ISP_PP_GAMMA_CINE1      6u
#define G4ISP_PP_GAMMA_CINE2      7u
#define G4ISP_PP_GAMMA_CINE3      8u
#define G4ISP_PP_GAMMA_CINE4      9u
#define G4ISP_PP_GAMMA_SLOG2      10u
#define G4ISP_PP_GAMMA_ITU709_800 11u
#define G4ISP_PP_GAMMA_SLOG3      12u
#define G4ISP_PP_GAMMA_HLG1       13u
#define G4ISP_PP_GAMMA_HLG2       14u
#define G4ISP_PP_GAMMA_HLG3       15u
#define G4ISP_PP_GAMMA_HLG        16u

typedef struct {
    uint8_t color_mode;        /* +0x08: 3..11, 21, 22 (appFw 实测合法 PP_COLOR_MODE 线码) */
    int8_t  color_depth[6];    /* +0x0f..+0x14: R/G/B/C/M/Y (-7..+7) */
    int8_t  saturation;        /* +0x15: -32..+32 */
    int8_t  color_phase;       /* +0x16: -7..+7 */
    int8_t  black_level;       /* +0x17: -15..+15 */
    uint8_t black_gamma_range; /* +0x18: 0=WIDE, 1=MIDDLE, 2=NARROW */
    int8_t  black_gamma_level; /* +0x19: -7..+7 */
    uint8_t gamma;             /* +0x1a: 3..16 (appFw 实测合法 PP_GAMMA_TYPE 线码) */
    uint8_t knee_mode;         /* +0x1b: 0=AUTO, 1=MANUAL */
    uint8_t knee_auto_point;   /* +0x1c: 0..4 */
    uint8_t knee_auto_sens;    /* +0x1d: 0..2 */
    uint8_t knee_manual_point; /* +0x1e: 0..12 */
    int8_t  knee_manual_slope; /* +0x1f: -5..+5 */
    uint8_t detail_mode;       /* +0x20: 0..1 */
    int8_t  detail_level;      /* +0x21: -7..+7 */
} g4isp_pp_recipe_t;

static const g4isp_pp_recipe_t g4isp_builtin_look_recipes[G4ISP_LOOK_RECIPE_COUNT] = {
    /* [0] FL (Film): 胶片高对比冷暖分层 (CINEMA=7, CINE1=6) */
    { G4ISP_PP_CM_CINEMA,        { 2, 1, 3, 2, -1, 1 }, -4, -1, -4, 1u, -3, G4ISP_PP_GAMMA_CINE1,  0u, 4u, 1u, 8u, 0, 1u, -2 },
    /* [1] VV2 (Vivid 2): 现代通透鲜艳 (ITU709_MATRIX=4, CINE4=9) */
    { G4ISP_PP_CM_ITU709_MATRIX, { 1, 3, 4, 3, 0, 2 },  12, -2,  3, 0u,  3, G4ISP_PP_GAMMA_CINE4,  0u, 4u, 1u, 8u, 0, 1u,  2 },
    /* [2] IN (Instant): 拍立得褪色青绿 (PRO=3, CINE2=7) */
    { G4ISP_PP_CM_PRO,           { -1, 2, -2, 2, -1, 2 }, -8, 2, 3, 0u,  3, G4ISP_PP_GAMMA_CINE2,  0u, 4u, 1u, 8u, 0, 1u, -3 },
    /* [3] SH (Soft Highkey): 柔和高调日系 (STILL=6, CINE4=9) */
    { G4ISP_PP_CM_STILL,         { -1, 0, -2, -1, 1, -1 }, -6, -1, 5, 0u, 5, G4ISP_PP_GAMMA_CINE4,  0u, 4u, 1u, 8u, 0, 1u, -4 },
    /* [4] ST (Standard): 五代标准色彩 (STILL=6, STILL=5) */
    { G4ISP_PP_CM_STILL,         { 0, 0, 1, 0, 0, 0 },   2,  0,  0, 1u,  0, G4ISP_PP_GAMMA_STILL,  0u, 4u, 1u, 8u, 0, 1u,  0 },
    /* [5] PT (Portrait): 五代人像 (MOVIE=5, MOVIE=4) */
    { G4ISP_PP_CM_MOVIE,         { 1, 0, 0, 0, 1, -1 },  0, -1,  1, 1u,  1, G4ISP_PP_GAMMA_MOVIE,  0u, 4u, 1u, 8u, 0, 1u, -2 },
    /* [6] NT (Neutral): 五代中性 (PRO=3, ITU709=3) */
    { G4ISP_PP_CM_PRO,           { 0, 0, 0, 0, 0, 0 },  -6,  0,  2, 0u,  2, G4ISP_PP_GAMMA_ITU709, 0u, 4u, 1u, 8u, 0, 1u, -2 },
    /* [7] VV (Vivid): 经典高反差厚重鲜艳 (MOVIE=5, STILL=5) */
    { G4ISP_PP_CM_MOVIE,         { 3, 1, 2, 0, 2, 1 },   9,  1, -4, 2u, -3, G4ISP_PP_GAMMA_STILL,  0u, 4u, 1u, 8u, 0, 1u,  1 },
    /* [8] FL2 (Film 2): 暖调柔焦怀旧胶片兜底配方 (PRO=3, CINE2=7) */
    { G4ISP_PP_CM_PRO,           { 1, 2, -1, 1, -1, 2 }, -8, 1,  3, 0u,  3, G4ISP_PP_GAMMA_CINE2,  0u, 4u, 1u, 8u, 0, 1u, -3 },
    /* [9] FL3 (Film 3): 冷调高反差胶片兜底配方 (CINEMA=7, CINE1=6) */
    { G4ISP_PP_CM_CINEMA,        { 3, 0, 4, 3, -1, 1 },  4, -2, -5, 2u, -4, G4ISP_PP_GAMMA_CINE1,  0u, 4u, 1u, 8u, 0, 1u,  0 },
};

static g4isp_pp_recipe_t g4isp_look_recipes[G4ISP_LOOK_RECIPE_COUNT] = {
    { G4ISP_PP_CM_CINEMA,        { 2, 1, 3, 2, -1, 1 }, -4, -1, -4, 1u, -3, G4ISP_PP_GAMMA_CINE1,  0u, 4u, 1u, 8u, 0, 1u, -2 },
    { G4ISP_PP_CM_ITU709_MATRIX, { 1, 3, 4, 3, 0, 2 },  12, -2,  3, 0u,  3, G4ISP_PP_GAMMA_CINE4,  0u, 4u, 1u, 8u, 0, 1u,  2 },
    { G4ISP_PP_CM_PRO,           { -1, 2, -2, 2, -1, 2 }, -8, 2, 3, 0u,  3, G4ISP_PP_GAMMA_CINE2,  0u, 4u, 1u, 8u, 0, 1u, -3 },
    { G4ISP_PP_CM_STILL,         { -1, 0, -2, -1, 1, -1 }, -6, -1, 5, 0u, 5, G4ISP_PP_GAMMA_CINE4,  0u, 4u, 1u, 8u, 0, 1u, -4 },
    { G4ISP_PP_CM_STILL,         { 0, 0, 1, 0, 0, 0 },   2,  0,  0, 1u,  0, G4ISP_PP_GAMMA_STILL,  0u, 4u, 1u, 8u, 0, 1u,  0 },
    { G4ISP_PP_CM_MOVIE,         { 1, 0, 0, 0, 1, -1 },  0, -1,  1, 1u,  1, G4ISP_PP_GAMMA_MOVIE,  0u, 4u, 1u, 8u, 0, 1u, -2 },
    { G4ISP_PP_CM_PRO,           { 0, 0, 0, 0, 0, 0 },  -6,  0,  2, 0u,  2, G4ISP_PP_GAMMA_ITU709, 0u, 4u, 1u, 8u, 0, 1u, -2 },
    { G4ISP_PP_CM_MOVIE,         { 3, 1, 2, 0, 2, 1 },   9,  1, -4, 2u, -3, G4ISP_PP_GAMMA_STILL,  0u, 4u, 1u, 8u, 0, 1u,  1 },
    { G4ISP_PP_CM_PRO,           { 1, 2, -1, 1, -1, 2 }, -8, 1,  3, 0u,  3, G4ISP_PP_GAMMA_CINE2,  0u, 4u, 1u, 8u, 0, 1u, -3 },
    { G4ISP_PP_CM_CINEMA,        { 3, 0, 4, 3, -1, 1 },  4, -2, -5, 2u, -4, G4ISP_PP_GAMMA_CINE1,  0u, 4u, 1u, 8u, 0, 1u,  0 },
};

static inline void g4isp_reset_look_recipes(void)
{
    memcpy(g4isp_look_recipes, g4isp_builtin_look_recipes, sizeof(g4isp_look_recipes));
}

static inline void g4isp_reset_look_sliders(void)
{
    memset(&g_g4isp_ctx.sliders, 0, sizeof(g_g4isp_ctx.sliders));
}

static inline int g4isp_look_slot_from_wire(uint8_t g5_look_wire)
{
    switch (g5_look_wire) {
        case (uint8_t)G4ISP_G5_WIRE_FL:  return 0;
        case (uint8_t)G4ISP_G5_WIRE_VV2: return 1;
        case (uint8_t)G4ISP_G5_WIRE_IN:  return 2;
        case (uint8_t)G4ISP_G5_WIRE_SH:  return 3;
        case (uint8_t)G4ISP_G5_WIRE_ST:  return 4;
        case (uint8_t)G4ISP_G5_WIRE_PT:  return 5;
        case (uint8_t)G4ISP_G5_WIRE_NT:  return 6;
        case (uint8_t)G4ISP_G5_WIRE_VV:  return 7;
        case (uint8_t)G4ISP_G5_WIRE_FL2: return 8;
        case (uint8_t)G4ISP_G5_WIRE_FL3: return 9;
        default:                         return -1; /* BW(0x05)/SE(0x0d)/OFF(0xff) 保持四代原生黑白/棕褐通道 */
    }
}

static inline void g4isp_init_pp_54b_defaults(uint8_t pp[G4ISP_PP_MSG_SIZE])
{
    if (!pp) return;
    memset(pp, 0, G4ISP_PP_MSG_SIZE);
    /* 与 appFw.so @ 0x02b3cc88 默认 Picture Profile 布局严格一致 */
    pp[0x18u] = 1u; /* black_gamma_range = MIDDLE */
    pp[0x1cu] = 4u; /* knee_auto_point */
    pp[0x1du] = 1u; /* knee_auto_sens */
    pp[0x1eu] = 8u; /* knee_manual_point */
    pp[0x23u] = 2u; /* detail limit/crispness default */
    pp[0x24u] = 7u; /* detail bw balance default */
}

static inline int g4isp_clamp_i32(long v, int lo, int hi)
{
    if (v < (long)lo) return lo;
    if (v > (long)hi) return hi;
    return (int)v;
}

static inline int g4isp_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + ('a' - 'A')) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + ('a' - 'A')) : *b;
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static inline uint8_t g4isp_sanitize_pp_color_mode(long v)
{
    if ((v >= 3L && v <= 11L) || v == 21L || v == 22L) {
        return (uint8_t)v;
    }
    return G4ISP_PP_CM_STILL;
}

static inline uint8_t g4isp_sanitize_pp_gamma(long v)
{
    if (v >= 3L && v <= 16L) {
        return (uint8_t)v;
    }
    return G4ISP_PP_GAMMA_STILL;
}

static inline int g4isp_parse_pp_color_mode_value(const char *v, uint8_t *out)
{
    if (!v || !*v || !out) return 0;
    char *endp = NULL;
    long pv = strtol(v, &endp, 10);
    if (endp != v && *endp == '\0') {
        *out = g4isp_sanitize_pp_color_mode(pv);
        return 1;
    }
    static const struct { const char *name; uint8_t code; } k_cm[] = {
        { "PRO",          G4ISP_PP_CM_PRO           },
        { "ITU709_MATRIX",G4ISP_PP_CM_ITU709_MATRIX },
        { "ITU709",       G4ISP_PP_CM_ITU709_MATRIX },
        { "MOVIE",        G4ISP_PP_CM_MOVIE         },
        { "STILL",        G4ISP_PP_CM_STILL         },
        { "CINEMA",       G4ISP_PP_CM_CINEMA        },
        { "BW",           G4ISP_PP_CM_BW            },
        { "SGAMUT",       G4ISP_PP_CM_SGAMUT        },
        { "SGAMUT3",      G4ISP_PP_CM_SGAMUT3       },
        { "SGAMUT3_CINE", G4ISP_PP_CM_SGAMUT3_CINE  },
        { "709",          G4ISP_PP_CM_709           },
        { "BT2020",       G4ISP_PP_CM_BT2020        },
    };
    for (size_t i = 0u; i < sizeof(k_cm) / sizeof(k_cm[0]); i++) {
        if (g4isp_eq_ci(v, k_cm[i].name)) {
            *out = k_cm[i].code;
            return 1;
        }
    }
    return 0;
}

static inline int g4isp_parse_pp_gamma_value(const char *v, uint8_t *out)
{
    if (!v || !*v || !out) return 0;
    char *endp = NULL;
    long pv = strtol(v, &endp, 10);
    if (endp != v && *endp == '\0') {
        *out = g4isp_sanitize_pp_gamma(pv);
        return 1;
    }
    static const struct { const char *name; uint8_t code; } k_gm[] = {
        { "ITU709",     G4ISP_PP_GAMMA_ITU709     },
        { "MOVIE",      G4ISP_PP_GAMMA_MOVIE      },
        { "STILL",      G4ISP_PP_GAMMA_STILL      },
        { "CINE1",      G4ISP_PP_GAMMA_CINE1      },
        { "CINE2",      G4ISP_PP_GAMMA_CINE2      },
        { "CINE3",      G4ISP_PP_GAMMA_CINE3      },
        { "CINE4",      G4ISP_PP_GAMMA_CINE4      },
        { "SLOG2",      G4ISP_PP_GAMMA_SLOG2      },
        { "ITU709_800", G4ISP_PP_GAMMA_ITU709_800 },
        { "SLOG3",      G4ISP_PP_GAMMA_SLOG3      },
        { "HLG1",       G4ISP_PP_GAMMA_HLG1       },
        { "HLG2",       G4ISP_PP_GAMMA_HLG2       },
        { "HLG3",       G4ISP_PP_GAMMA_HLG3       },
        { "HLG",        G4ISP_PP_GAMMA_HLG        },
    };
    for (size_t i = 0u; i < sizeof(k_gm) / sizeof(k_gm[0]); i++) {
        if (g4isp_eq_ci(v, k_gm[i].name)) {
            *out = k_gm[i].code;
            return 1;
        }
    }
    return 0;
}

static inline void g4isp_parse_pp_recipe_buf(g4isp_pp_recipe_t *r, const char *buf, size_t len)
{
    if (!r || !buf || len == 0u) return;
    size_t pos = 0u;
    if (len >= 3u && (uint8_t)buf[0] == 0xEFu && (uint8_t)buf[1] == 0xBBu && (uint8_t)buf[2] == 0xBFu) {
        pos = 3u;
    }
    char line[256];
    while (pos < len) {
        size_t n = 0u;
        while (pos < len && buf[pos] != '\n' && buf[pos] != '\r') {
            if (n + 1u < sizeof(line)) line[n++] = buf[pos];
            pos++;
        }
        line[n] = '\0';
        while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r')) pos++;

        for (size_t i = 0u; line[i] != '\0'; i++) {
            if (line[i] == '#' || line[i] == ';') { line[i] = '\0'; break; }
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        while (*k == ' ' || *k == '\t') k++;
        size_t kl = strlen(k);
        while (kl > 0u && (k[kl - 1u] == ' ' || k[kl - 1u] == '\t')) k[--kl] = '\0';
        while (*v == ' ' || *v == '\t') v++;
        size_t vl = strlen(v);
        while (vl > 0u && (v[vl - 1u] == ' ' || v[vl - 1u] == '\t')) v[--vl] = '\0';
        if (*k == '\0' || *v == '\0') continue;

        if (g4isp_eq_ci(k, "color_mode")) {
            (void)g4isp_parse_pp_color_mode_value(v, &r->color_mode);
            continue;
        }
        if (g4isp_eq_ci(k, "gamma")) {
            (void)g4isp_parse_pp_gamma_value(v, &r->gamma);
            continue;
        }

        char *endp = NULL;
        long pv = strtol(v, &endp, 10);
        if (endp == v || *endp != '\0') continue;

        if (g4isp_eq_ci(k, "saturation")) r->saturation = (int8_t)g4isp_clamp_i32(pv, -32, 32);
        else if (g4isp_eq_ci(k, "color_phase")) r->color_phase = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "black_level")) r->black_level = (int8_t)g4isp_clamp_i32(pv, -15, 15);
        else if (g4isp_eq_ci(k, "black_gamma_range")) r->black_gamma_range = (uint8_t)g4isp_clamp_i32(pv, 0, 2);
        else if (g4isp_eq_ci(k, "black_gamma_level")) r->black_gamma_level = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "knee_mode")) r->knee_mode = (uint8_t)g4isp_clamp_i32(pv, 0, 1);
        else if (g4isp_eq_ci(k, "knee_auto_point")) r->knee_auto_point = (uint8_t)g4isp_clamp_i32(pv, 0, 4);
        else if (g4isp_eq_ci(k, "knee_auto_sens")) r->knee_auto_sens = (uint8_t)g4isp_clamp_i32(pv, 0, 2);
        else if (g4isp_eq_ci(k, "knee_manual_point")) r->knee_manual_point = (uint8_t)g4isp_clamp_i32(pv, 0, 12);
        else if (g4isp_eq_ci(k, "knee_manual_slope")) r->knee_manual_slope = (int8_t)g4isp_clamp_i32(pv, -5, 5);
        else if (g4isp_eq_ci(k, "detail_mode")) r->detail_mode = (uint8_t)g4isp_clamp_i32(pv, 0, 1);
        else if (g4isp_eq_ci(k, "detail_level")) r->detail_level = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "depth_r")) r->color_depth[0] = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "depth_g")) r->color_depth[1] = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "depth_b")) r->color_depth[2] = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "depth_c")) r->color_depth[3] = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "depth_m")) r->color_depth[4] = (int8_t)g4isp_clamp_i32(pv, -7, 7);
        else if (g4isp_eq_ci(k, "depth_y")) r->color_depth[5] = (int8_t)g4isp_clamp_i32(pv, -7, 7);
    }
}

static inline int g4isp_load_custom_look_recipes_from_sd(const char *sd_root)
{
    if (!sd_root || !*sd_root) return 0;
    static const char * const k_names[G4ISP_LOOK_RECIPE_COUNT] = {
        "fl.ini", "vv2.ini", "in.ini", "sh.ini",
        "st.ini", "pt.ini", "nt.ini", "vv.ini",
        "fl2.ini", "fl3.ini"
    };
    int loaded = 0;
    for (uint32_t i = 0u; i < G4ISP_LOOK_RECIPE_COUNT; i++) {
        char path[256];
        int pn = snprintf(path, sizeof(path), "%s/ASTRA/looks/%s", sd_root, k_names[i]);
        if (pn <= 0 || (size_t)pn >= sizeof(path)) continue;
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        char buf[4096];
        ssize_t rd = read(fd, buf, sizeof(buf));
        close(fd);
        if (rd > 0) {
            g4isp_parse_pp_recipe_buf(&g4isp_look_recipes[i], buf, (size_t)rd);
            loaded++;
            logf_("G4ISP: 从 SD 配方 '%s' 加载创意外观[%u] PP 参数成功", path, (unsigned)i);
        }
    }
    return loaded;
}

static inline void g4isp_set_active_g5_look(uint8_t g5_look_wire)
{
    g_g4isp_ctx.active_g5_look_wire = g5_look_wire;
}

static inline int g4isp_update_live_slider(uint16_t pid, int8_t val)
{
    switch (pid) {
        case G4ISP_PID_SET_CONTRAST:
            g_g4isp_ctx.sliders.contrast = (int8_t)g4isp_clamp_i32((long)val, -9, 9);
            return 1;
        case G4ISP_PID_SET_SATURATION:
            g_g4isp_ctx.sliders.saturation = (int8_t)g4isp_clamp_i32((long)val, -9, 9);
            return 1;
        case G4ISP_PID_SET_SHARPNESS:
            g_g4isp_ctx.sliders.sharpness = (int8_t)g4isp_clamp_i32((long)val, 0, 9);
            g_g4isp_ctx.sliders.sharpness_set = 1u;
            return 1;
        case G4ISP_PID_SET_HIGHLIGHT:
            g_g4isp_ctx.sliders.highlight = (int8_t)g4isp_clamp_i32((long)val, -9, 9);
            return 1;
        case G4ISP_PID_SET_SHADOW:
            g_g4isp_ctx.sliders.shadow = (int8_t)g4isp_clamp_i32((long)val, -9, 9);
            return 1;
        case G4ISP_PID_SET_FADE:
            g_g4isp_ctx.sliders.fade = (int8_t)g4isp_clamp_i32((long)val, 0, 9);
            return 1;
        case G4ISP_PID_SET_FINENESS:
            g_g4isp_ctx.sliders.fineness = (int8_t)g4isp_clamp_i32((long)val, 1, 5);
            return 1;
        case G4ISP_PID_SET_CLARITY:
            g_g4isp_ctx.sliders.clarity = (int8_t)g4isp_clamp_i32((long)val, 0, 9);
            return 1;
        default:
            return 0;
    }
}

static inline void g4isp_capture_sliders_from_4074(const uint8_t *buf, uint32_t sz)
{
    if (!buf || sz < 0x704u) return;
    static const struct {
        uint32_t off;
        uint16_t pid;
    } k_slots[8] = {
        { G4ISP_4074_OFF_CONTRAST,   G4ISP_PID_SET_CONTRAST   },
        { G4ISP_4074_OFF_SATURATION, G4ISP_PID_SET_SATURATION },
        { G4ISP_4074_OFF_SHARPNESS,  G4ISP_PID_SET_SHARPNESS  },
        { G4ISP_4074_OFF_HIGHLIGHT,  G4ISP_PID_SET_HIGHLIGHT  },
        { G4ISP_4074_OFF_SHADOW,     G4ISP_PID_SET_SHADOW     },
        { G4ISP_4074_OFF_FADE,       G4ISP_PID_SET_FADE       },
        { G4ISP_4074_OFF_FINENESS,   G4ISP_PID_SET_FINENESS   },
        { G4ISP_4074_OFF_CLARITY,    G4ISP_PID_SET_CLARITY    },
    };
    for (size_t i = 0u; i < sizeof(k_slots) / sizeof(k_slots[0]); i++) {
        uint32_t off = k_slots[i].off;
        if (buf[off] == 5u && g4isp_rd16(&buf[off + 2u]) == k_slots[i].pid) {
            (void)g4isp_update_live_slider(k_slots[i].pid, (int8_t)buf[off + 8u]);
        }
    }
}

static inline int g4isp_synthesize_creative_look_pp_54b(
    uint8_t g5_look_wire, uint8_t pp_msg[G4ISP_PP_MSG_SIZE], const uint8_t seq[4])
{
    if (!pp_msg) return 0;
    /* 用户手动启用原生 Picture Profile (PP1..10) 时，无条件让路绝不覆盖 */
    if (pp_msg[0x35u] != 0u) {
        return 0;
    }
    int slot = g4isp_look_slot_from_wire(g5_look_wire);
    if (slot < 0) {
        return 0;
    }
    const g4isp_pp_recipe_t *r = &g4isp_look_recipes[slot];
    const g4isp_look_sliders_t s = g_g4isp_ctx.sliders;
    uint8_t saved_seq[4] = { 0u, 0u, 0u, 0u };
    if (seq != NULL) {
        memcpy(saved_seq, seq, 4u);
    } else {
        memcpy(saved_seq, &pp_msg[4], 4u);
    }

    int sat        = (int)r->saturation + (int)s.saturation * 2;
    int black_lvl  = (int)r->black_level + ((int)s.fade * 3) / 2 - (int)s.contrast / 2;
    int bg_lvl     = (int)r->black_gamma_level + (int)s.fade / 2 + ((int)s.shadow * 7) / 9 - (int)s.contrast / 3;
    int knee_mode  = (int)r->knee_mode;
    int knee_mpt   = (int)r->knee_manual_point;
    int knee_mslp  = (int)r->knee_manual_slope + (int)s.contrast / 3;
    if (s.highlight != 0) {
        knee_mode = 1; /* MANUAL */
        knee_mpt  = g4isp_clamp_i32(8L + (long)s.highlight / 2L, 0, 12);
        knee_mslp -= (int)s.highlight / 2;
    }
    int detail_lvl = (int)r->detail_level + (s.sharpness_set ? (((int)s.sharpness - 4) / 2) : 0) + (int)s.clarity / 2;
    int crisp      = g4isp_clamp_i32(2L - (long)s.clarity / 3L, 0, 7);
    int bw_bal     = (s.fineness >= 1 && s.fineness <= 5) ? g4isp_clamp_i32(7L + ((long)s.fineness - 3L) * 2L, 0, 14) : 7;

    g4isp_init_pp_54b_defaults(pp_msg);
    pp_msg[0] = 5u;
    pp_msg[1] = 0u;
    pp_msg[2] = (uint8_t)(G4ISP_PID_SET_PICTURE_PROFILE & 0xffu);
    pp_msg[3] = (uint8_t)(G4ISP_PID_SET_PICTURE_PROFILE >> 8);
    memcpy(&pp_msg[4], saved_seq, 4u);

    pp_msg[0x08u] = g4isp_sanitize_pp_color_mode((long)r->color_mode);
    for (int i = 0; i < 6; i++) {
        pp_msg[0x0fu + (unsigned)i] = (uint8_t)r->color_depth[i];
    }
    pp_msg[0x15u] = (uint8_t)(int8_t)g4isp_clamp_i32((long)sat, -32, 32);
    pp_msg[0x16u] = (uint8_t)r->color_phase;
    pp_msg[0x17u] = (uint8_t)(int8_t)g4isp_clamp_i32((long)black_lvl, -15, 15);
    pp_msg[0x18u] = r->black_gamma_range;
    pp_msg[0x19u] = (uint8_t)(int8_t)g4isp_clamp_i32((long)bg_lvl, -7, 7);
    pp_msg[0x1au] = g4isp_sanitize_pp_gamma((long)r->gamma);
    pp_msg[0x1bu] = (uint8_t)g4isp_clamp_i32((long)knee_mode, 0, 1);
    pp_msg[0x1cu] = r->knee_auto_point;
    pp_msg[0x1du] = r->knee_auto_sens;
    pp_msg[0x1eu] = (uint8_t)g4isp_clamp_i32((long)knee_mpt, 0, 12);
    pp_msg[0x1fu] = (uint8_t)(int8_t)g4isp_clamp_i32((long)knee_mslp, -5, 5);
    pp_msg[0x20u] = r->detail_mode;
    pp_msg[0x21u] = (uint8_t)(int8_t)g4isp_clamp_i32((long)detail_lvl, -7, 7);
    pp_msg[0x23u] = (uint8_t)crisp;
    pp_msg[0x24u] = (uint8_t)bw_bal;
    pp_msg[0x35u] = 1u; /* PP Active */

    __sync_add_and_fetch(&g_g4isp_ctx.pp_synth_count, 1u);
    return 1;
}

static inline int g4isp_build_live_pp_msg(
    uint8_t out_pp[G4ISP_PP_MSG_SIZE], const uint8_t hdr4[4], int enable_pp_synth, int *out_active)
{
    if (out_active) *out_active = 0;
    if (!out_pp || g_g4isp_ctx.user_pp_active != 0u) {
        return 0;
    }
    uint8_t seq[4] = { 0u, 0u, 0u, 0u };
    if (hdr4 != NULL) {
        memcpy(seq, hdr4, 4u);
    }
    if (enable_pp_synth != 0 && g4isp_look_slot_from_wire(g_g4isp_ctx.active_g5_look_wire) >= 0) {
        memset(out_pp, 0, G4ISP_PP_MSG_SIZE);
        if (g4isp_synthesize_creative_look_pp_54b(g_g4isp_ctx.active_g5_look_wire, out_pp, seq)) {
            g_g4isp_ctx.synth_pp_active = 1u;
            if (out_active) *out_active = 1;
            return 1;
        }
        return 0;
    }
    if (g_g4isp_ctx.synth_pp_active != 0u) {
        g4isp_init_pp_54b_defaults(out_pp);
        out_pp[0] = 5u;
        out_pp[1] = 0u;
        out_pp[2] = (uint8_t)(G4ISP_PID_SET_PICTURE_PROFILE & 0xffu);
        out_pp[3] = (uint8_t)(G4ISP_PID_SET_PICTURE_PROFILE >> 8);
        memcpy(&out_pp[4], seq, 4u);
        out_pp[0x35u] = 0u; /* 切换至 BW/SE/OFF 或关闭合成时解除 PP 激活 */
        g_g4isp_ctx.synth_pp_active = 0u;
        if (out_active) *out_active = 0;
        return 1;
    }
    return 0;
}

static inline g4liro_adjust_t g4isp_cur_liro_adjust(void)
{
    g4liro_adjust_t a;
    a.contrast   = g_g4isp_ctx.sliders.contrast;
    a.highlight  = g_g4isp_ctx.sliders.highlight;
    a.shadow     = g_g4isp_ctx.sliders.shadow;
    a.fade       = g_g4isp_ctx.sliders.fade;
    a.saturation = g_g4isp_ctx.sliders.saturation;
    return a;
}

/* Cokee 菜单实时开关 LIRO 引擎：更新硬件/BYPASS 状态并计算需下发的四代 0x4039 与 PP 清除标识 */
static inline int g4isp_prepare_liro_runtime_toggle(int enabled, uint8_t *out_g4_cm, int *out_force_clear_pp)
{
    uint8_t cm = g_g4isp_ctx.active_g5_look_wire;
    int lrc = g4liro_apply_look(
        cm, g4isp_cur_liro_adjust(), g_g4isp_ctx.user_pp_active, enabled ? 1 : 0,
        enabled ? "cokee_liro_on" : "cokee_liro_off");
    if (enabled != 0) {
        if (lrc > 0) {
            if (out_g4_cm) *out_g4_cm = (uint8_t)G4ISP_G4_COLOR_STD;
            if (out_force_clear_pp) *out_force_clear_pp = 1;
            return 1;
        }
        if (lrc == 0) {
            if (out_force_clear_pp) *out_force_clear_pp = 1;
            return 0;
        }
    }
    (void)g4isp_normalize_color_mode_wire(&cm);
    if (out_g4_cm) *out_g4_cm = cm;
    if (out_force_clear_pp) *out_force_clear_pp = 0;
    return (g_g4isp_ctx.user_pp_active == 0u) ? 1 : 0;
}

static inline void g4isp_apply_creative_look_in_4074_ex(
    uint8_t *buf, uint32_t sz, int enable_liro, int enable_pp_synth,
    uint8_t *out_raw_look, int *out_pp_applied, int *out_liro_active)
{
    if (out_raw_look) *out_raw_look = 0u;
    if (out_pp_applied) *out_pp_applied = 0;
    if (out_liro_active) *out_liro_active = 0;
    if (!buf || sz < 0x704u) return;

    g_g4isp_ctx.user_pp_active = (buf[G4ISP_4074_OFF_PP + 0x35u] != 0u) ? 1u : 0u;
    uint8_t raw_look = buf[G4ISP_4074_OFF_COLOR_MODE + 8u];
    if (out_raw_look) *out_raw_look = raw_look;
    g4isp_set_active_g5_look(raw_look);

    if (enable_liro != 0) {
        int lrc = g4liro_apply_look(
            raw_look, g4isp_cur_liro_adjust(), g_g4isp_ctx.user_pp_active, 1, "4074");
        if (lrc > 0) {
            /* LIRO 已在硬件 4 管线接管真实五代色调：四代侧归零为 STD(0) 且清零 Contrast/Sat 避免双重叠加 */
            buf[G4ISP_4074_OFF_COLOR_MODE + 8u] = (uint8_t)G4ISP_G4_COLOR_STD;
            if (buf[G4ISP_4074_OFF_CONTRAST] == 5u &&
                g4isp_rd16(&buf[G4ISP_4074_OFF_CONTRAST + 2u]) == G4ISP_PID_SET_CONTRAST) {
                buf[G4ISP_4074_OFF_CONTRAST + 8u] = 0u;
            }
            if (buf[G4ISP_4074_OFF_SATURATION] == 5u &&
                g4isp_rd16(&buf[G4ISP_4074_OFF_SATURATION + 2u]) == G4ISP_PID_SET_SATURATION) {
                buf[G4ISP_4074_OFF_SATURATION + 8u] = 0u;
            }
            g_g4isp_ctx.synth_pp_active = 0u;
            if (out_liro_active) *out_liro_active = 1;
            return;
        }
        if (lrc == 0) {
            g_g4isp_ctx.synth_pp_active = 0u;
            return;
        }
    }

    (void)g4isp_normalize_color_mode_wire(&buf[G4ISP_4074_OFF_COLOR_MODE + 8u]);
    if (enable_pp_synth) {
        int app = g4isp_synthesize_creative_look_pp_54b(
            raw_look, &buf[G4ISP_4074_OFF_PP], &buf[4]);
        g_g4isp_ctx.synth_pp_active = (app != 0) ? 1u : 0u;
        if (out_pp_applied) *out_pp_applied = app;
    } else {
        g_g4isp_ctx.synth_pp_active = 0u;
    }
}

static inline void g4isp_apply_creative_look_in_4074(
    uint8_t *buf, uint32_t sz, int enable_pp_synth, uint8_t *out_raw_look, int *out_pp_applied)
{
    g4isp_apply_creative_look_in_4074_ex(
        buf, sz, 0, enable_pp_synth, out_raw_look, out_pp_applied, NULL);
}

static inline int g4isp_on_live_pp_tx(uint8_t *msg_rw, uint32_t msz, int enable_pp_synth)
{
    if (!msg_rw || msz < G4ISP_PP_MSG_SIZE) return 0;
    if (msg_rw[0x35u] != 0u) {
        g_g4isp_ctx.user_pp_active = 1u;
        g_g4isp_ctx.synth_pp_active = 0u;
        return 0;
    }
    g_g4isp_ctx.user_pp_active = 0u;
    if (!enable_pp_synth) {
        g_g4isp_ctx.synth_pp_active = 0u;
        return 0;
    }
    int app = g4isp_synthesize_creative_look_pp_54b(g_g4isp_ctx.active_g5_look_wire, msg_rw, NULL);
    g_g4isp_ctx.synth_pp_active = (app != 0) ? 1u : 0u;
    return app;
}

static inline int g4isp_on_live_cam_color_tx(
    uint8_t *msg_rw, uint32_t msz, uint16_t pid, int enable_liro, int enable_pp_synth,
    int *out_drop_msg, int *out_sync_pp_after, const char **out_sync_reason,
    int *out_pp_syn, int *out_liro_active)
{
    if (out_drop_msg) *out_drop_msg = 0;
    if (out_sync_pp_after) *out_sync_pp_after = 0;
    if (out_sync_reason) *out_sync_reason = NULL;
    if (out_pp_syn) *out_pp_syn = 0;
    if (out_liro_active) *out_liro_active = 0;
    if (!msg_rw || msg_rw[0] != 5u) return 0;

    if (pid == G4ISP_PID_SET_COLOR_MODE && (msz == 0u || msz >= 9u)) {
        g4isp_set_active_g5_look(msg_rw[8]);
        if (enable_liro != 0) {
            int lrc = g4liro_apply_look(
                msg_rw[8], g4isp_cur_liro_adjust(), g_g4isp_ctx.user_pp_active, 1, "live_4039");
            if (lrc > 0) {
                msg_rw[8] = (uint8_t)G4ISP_G4_COLOR_STD;
                if (out_liro_active) *out_liro_active = 1;
                if (g_g4isp_ctx.synth_pp_active != 0u) {
                    if (out_sync_pp_after) *out_sync_pp_after = -1;
                    if (out_sync_reason) *out_sync_reason = "liro_clear_pp";
                }
                return 1;
            }
            if (lrc == 0) {
                if (g_g4isp_ctx.synth_pp_active != 0u) {
                    if (out_sync_pp_after) *out_sync_pp_after = -1;
                    if (out_sync_reason) *out_sync_reason = "liro_clear_pp";
                }
                return 1;
            }
        }
        (void)g4isp_normalize_color_mode_wire(&msg_rw[8]);
        if (out_sync_pp_after) *out_sync_pp_after = 1;
        if (out_sync_reason) *out_sync_reason = "live_4039";
        return 1;
    }

    if ((pid == G4ISP_PID_SET_CONTRAST || pid == G4ISP_PID_SET_SATURATION ||
         pid == G4ISP_PID_SET_SHARPNESS) && (msz == 0u || msz >= 9u)) {
        (void)g4isp_update_live_slider(pid, (int8_t)msg_rw[8]);
        if (enable_liro != 0 && g4liro_is_active_now()) {
            if (pid == G4ISP_PID_SET_CONTRAST || pid == G4ISP_PID_SET_SATURATION) {
                msg_rw[8] = 0u;
                (void)g4liro_apply_look(
                    g_g4isp_ctx.active_g5_look_wire, g4isp_cur_liro_adjust(),
                    g_g4isp_ctx.user_pp_active, 1,
                    (pid == G4ISP_PID_SET_CONTRAST) ? "live_contrast" : "live_sat");
            }
            if (out_liro_active) *out_liro_active = 1;
            return 1;
        }
        if (g_g4isp_ctx.synth_pp_active != 0u) {
            if (out_sync_pp_after) *out_sync_pp_after = 1;
            if (out_sync_reason) *out_sync_reason = "live_slider_g4";
        }
        return 1;
    }

    if ((pid == G4ISP_PID_SET_HIGHLIGHT || pid == G4ISP_PID_SET_SHADOW ||
         pid == G4ISP_PID_SET_FADE || pid == G4ISP_PID_SET_FINENESS ||
         pid == G4ISP_PID_SET_CLARITY) && (msz == 0u || msz >= 9u)) {
        (void)g4isp_update_live_slider(pid, (int8_t)msg_rw[8]);
        if (out_drop_msg) *out_drop_msg = 1;
        if (enable_liro != 0) {
            int lrc = g4liro_apply_look(
                g_g4isp_ctx.active_g5_look_wire, g4isp_cur_liro_adjust(),
                g_g4isp_ctx.user_pp_active, 1, "live_slider_g5");
            if (lrc > 0 && out_liro_active) *out_liro_active = 1;
            if (lrc >= 0) return 1;
        }
        if (out_sync_pp_after) *out_sync_pp_after = 1;
        if (out_sync_reason) *out_sync_reason = "live_slider_g5";
        return 1;
    }

    if (pid == G4ISP_PID_SET_PICTURE_PROFILE && (msz == 0u || msz >= G4ISP_PP_MSG_SIZE)) {
        uint32_t pp_sz = (msz == 0u) ? G4ISP_PP_MSG_SIZE : msz;
        g_g4isp_ctx.user_pp_active = (msg_rw[0x35u] != 0u) ? 1u : 0u;
        if (enable_liro != 0) {
            int lrc = g4liro_apply_look(
                g_g4isp_ctx.active_g5_look_wire, g4isp_cur_liro_adjust(),
                g_g4isp_ctx.user_pp_active, 1, "live_4066");
            if (lrc >= 0) {
                g_g4isp_ctx.synth_pp_active = 0u;
                if (lrc > 0 && out_liro_active) *out_liro_active = 1;
                return 2;
            }
        }
        int pp_syn = g4isp_on_live_pp_tx(msg_rw, pp_sz, enable_pp_synth);
        if (out_pp_syn) *out_pp_syn = pp_syn;
        return 2;
    }

    return 0;
}

/* -------------------------------------------------------------------------
 * 核心 Hook 实现
 * ------------------------------------------------------------------------- */

/* 原函数跳板：infra_wrapper_bb::detail::send_and_wait_cmp_i */
typedef int (*g4isp_send_cmp_fn_t)(uint32_t queue_id, const void *req, uint32_t req_len,
                                    void *resp, uint32_t resp_len);
static g4isp_send_cmp_fn_t g_orig_g4isp_send_and_wait_cmp = NULL;

/*
 * 挂钩 send_and_wait_cmp_i (appFw.so @ 0x02b239cc)
 * 作用：选择性透传 0x0059000e 原生命令，仅拦截已知五代独有命令或连续超时达到阈值(普通 2 次，0x0204 保护 4 次)
 *       自动入黑名单的命令，避免全量伪造 ACK 阻断直方图 (0x0204) 及面板/YUV/OSD 配置，同时防住偶发抖动误拉黑。
 */
/* DG6_REC_VOL / DG6_REC_PLAY 状态：记录原生录像提示音 (slot 5/6) 最近播放时间戳与音量键持久化回调 */
typedef int (*g4isp_vol_key_persisted_fn_t)(uint32_t bkid);
static g4isp_vol_key_persisted_fn_t g_g4isp_vol_key_persisted_cb = NULL;
static volatile uint64_t g_g4isp_rec_native_play_ms[2] = { 0ULL, 0ULL };

static inline void g4isp_set_vol_key_persisted_cb(g4isp_vol_key_persisted_fn_t fn)
{
    g_g4isp_vol_key_persisted_cb = fn;
}

static inline uint64_t g4isp_get_rec_native_play_ms(uint32_t slot)
{
    if (slot == 5u || slot == 6u) {
        return __atomic_load_n(&g_g4isp_rec_native_play_ms[slot - 5u], __ATOMIC_ACQUIRE);
    }
    return 0ULL;
}

static int g4isp_hook_send_and_wait_cmp(uint32_t queue_id, const void *req, uint32_t req_len,
                                        void *resp, uint32_t resp_len) {
    if (queue_id == G4ISP_QUEUE_VDF_DN) {
        /* 提取请求中的子系统、命令字与首参数 */
        uint16_t subsys = 0;
        uint16_t cmd = 0;
        uint32_t param_id = 0;
        if (req != NULL && req_len >= 8u) {
            const uint16_t *hdr = (const uint16_t *)req;
            subsys = hdr[0];
            cmd = hdr[1];
            if (req_len >= 12u) {
                param_id = *(const uint32_t *)((const uint8_t *)req + 8);
            }
        }

        if (subsys == G4ISP_SUBSYS_VDF && g4isp_vdf_bl_contains(cmd)) {
            uint32_t sc = __sync_add_and_fetch(&g_g4isp_ctx.vdf_ack_count, 1u);
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            if (sc <= 20u || (sc % 50u) == 0u) {
                logf_("G4ISP: [VDF_STUB_BL #%u] 拦截黑名单命令 0x0059000e (subsys=0x%04x, cmd=0x%04x, param_id=0x%x) -> 伪造成功回执放行",
                      sc, subsys, cmd, param_id);
            }
            return 0;
        }

        if (g_orig_g4isp_send_and_wait_cmp == NULL) {
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            return 0;
        }

        uint64_t t0 = g4isp_msec_now();
        int orig_rc = g_orig_g4isp_send_and_wait_cmp(queue_id, req, req_len, resp, resp_len);
        uint64_t t1 = g4isp_msec_now();
        uint64_t dt = (t0 != 0u && t1 >= t0) ? (t1 - t0) : 0ULL;

        uint32_t r0 = 0, r1 = 0, r2 = 0, r3 = 0;
        if (resp != NULL) {
            const uint32_t *r32 = (const uint32_t *)resp;
            if (resp_len >= 4u)  r0 = r32[0];
            if (resp_len >= 8u)  r1 = r32[1];
            if (resp_len >= 12u) r2 = r32[2];
            if (resp_len >= 16u) r3 = r32[3];
        }

        /* send_and_wait_cmp_i 在 3000ms 超时时会向 resp+8 (r2) 写入 -31 (0xffffffe1) */
        int timed_out = (dt >= 2500ULL) || (resp != NULL && resp_len >= 12u && (int32_t)r2 == -31);
        if (timed_out && subsys == G4ISP_SUBSYS_VDF) {
            uint32_t tc = __sync_add_and_fetch(&g_g4isp_ctx.vdf_timeout_count, 1u);
            uint8_t streak = 0u, th = 0u;
            int now_bl = g4isp_vdf_record_timeout(cmd, &streak, &th);
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            if (now_bl != 0) {
                logf_("G4ISP: [VDF_AUTO_BL #%u] 0x0059000e cmd=0x%04x (subsys=0x%04x, param_id=0x%x) 连续透传超时 (dt=%llu ms, r2=0x%08x, streak=%u/%u) -> 加入动态黑名单并伪造成功回执",
                      tc, cmd, subsys, param_id, (unsigned long long)dt, r2, (unsigned)streak, (unsigned)th);
            } else {
                logf_("G4ISP: [VDF_TMO_WARN #%u] 0x0059000e cmd=0x%04x (subsys=0x%04x, param_id=0x%x) 偶发透传超时 (dt=%llu ms, r2=0x%08x, streak=%u/%u) -> 暂不拉黑，本次伪造成功回执",
                      tc, cmd, subsys, param_id, (unsigned long long)dt, r2, (unsigned)streak, (unsigned)th);
            }
            return 0;
        }

        if (subsys == G4ISP_SUBSYS_VDF) {
            g4isp_vdf_reset_streak(cmd);
        }

        uint32_t pc = __sync_add_and_fetch(&g_g4isp_ctx.vdf_pass_count, 1u);
        uint32_t hc = (cmd == G4ISP_CMD_VDF_SET_HISTOGRAM) ? __sync_add_and_fetch(&g_g4isp_ctx.vdf_hist_count, 1u) : 0u;
        if (pc <= 40u ||
            (cmd == G4ISP_CMD_VDF_SET_HISTOGRAM && (hc <= 30u || (hc % 50u) == 0u)) ||
            (cmd != G4ISP_CMD_VDF_SET && pc <= 120u) ||
            (pc % 200u) == 0u) {
            logf_("G4ISP: [VDF_PASS #%u] 0x0059000e (subsys=0x%04x, cmd=0x%04x, req=%u, resp=%u, param=0x%x) -> dt=%llu ms r0..3=[0x%08x 0x%08x 0x%08x 0x%08x]",
                  pc, subsys, cmd, req_len, resp_len, param_id, (unsigned long long)dt, r0, r1, r2, r3);
        }
        return orig_rc;
    }

    if (queue_id == G4ISP_QUEUE_ADF_DN) {
        /* 发送函数在下方才调用，副本必须存活到同步调用返回。 */
        uint32_t audio_words[3];
        uint8_t *a0202 = (uint8_t *)audio_words;
        uint16_t subsys = 0, cmd = 0;
        if (req && req_len >= 4u) {
            subsys = g4isp_rd16((const uint8_t *)req);
            cmd = g4isp_rd16((const uint8_t *)req + 2u);
        }
        /* 真正的 0x0058003f 音频下行走 send_and_wait_cmp 钩子（不是 osal_snd_msg）。
         * 5302955 把 0202 bit2 清洗放错了入口（G5_AUDIO_0202 从未命中），挪到这里生效。 */
        if (subsys == G4ISP_SUBSYS_ADF && cmd == 0x0202u && !g4astra_is_safe_mode()) {
            static volatile uint32_t s_a0202_isp_seen = 0u;
            uint32_t sv = __sync_add_and_fetch(&s_a0202_isp_seen, 1u);
            if (sv <= 16u) {
                uint32_t b8 = (req_len >= 9u) ? ((const uint8_t *)req)[8] : 0xffffffffu;
                logf_("G4ISP: [AUDIO_0202_VISIT #%u] len=%u b8=0x%02x", sv, req_len, (unsigned)b8);
            }
            if (req_len == 12u) {
                memcpy(a0202, req, sizeof(audio_words));
                if (g5_sanitize_audio_0202_inplace(a0202, 12u)) {
                    static volatile uint32_t s_a0202_isp_cnt = 0u;
                    uint32_t c = __sync_add_and_fetch(&s_a0202_isp_cnt, 1u);
                    if (c <= 16u) {
                        logf_("G4ISP: [AUDIO_0202 #%u] cleared bit2 -> 0x%02x", c, (unsigned)a0202[8]);
                    }
                    req = a0202;
                }
            }
        }
        /* DG6_REC_VOL: 录像开始/结束提示音 (cmd=0x0204, slot=5/6) 若原生下发 raw_vol==0 且未静音/未落盘音量键，回退至 3 */
        if (subsys == G4ISP_SUBSYS_ADF && cmd == 0x0204u && req != NULL && req_len >= 12u &&
            !g4astra_is_safe_mode() && g_g4isp_ctx.app_base != 0u) {
            uint32_t audio_sig   = *(const volatile uint32_t *)(g_g4isp_ctx.app_base + 0x074359ccu);
            uint32_t silent_mode = *(const volatile uint32_t *)(g_g4isp_ctx.app_base + 0x07437a70u);
            int vol_persisted = (g_g4isp_vol_key_persisted_cb != NULL)
                ? g_g4isp_vol_key_persisted_cb(0x02cf12c4u) : 0;
            uint8_t slot = 0u, raw_vol = 0u;
            int fb = g5_audio_rec_vol_should_fallback(
                (const uint8_t *)req, req_len, audio_sig, silent_mode, vol_persisted, &slot, &raw_vol);
            if (slot == 5u || slot == 6u) {
                if (fb) {
                    memcpy(a0202, req, sizeof(audio_words));
                    a0202[8] = 3u;
                    req = a0202;
                }
                logf_("DG6_REC_VOL slot=%u raw=%u signal=%u silent=%u fallback=%d",
                      (unsigned)slot, (unsigned)raw_vol, audio_sig, silent_mode, fb);
            }
        }
        /* DG6_REC_PLAY: 追踪原生录像提示音 (cmd=0x0203, slot=5/6) 播放时间戳，防止兜底重复播音 */
        if (subsys == G4ISP_SUBSYS_ADF && cmd == 0x0203u && req != NULL && req_len >= 16u &&
            !g4astra_is_safe_mode()) {
            uint8_t slot = 0u, op = 0u;
            if (g5_audio_rec_play_parse((const uint8_t *)req, req_len, &slot, &op)) {
                if (op == 1u) {
                    __atomic_store_n(&g_g4isp_rec_native_play_ms[slot - 5u], g4isp_msec_now(), __ATOMIC_RELEASE);
                }
                logf_("DG6_REC_PLAY slot=%u op=%u", (unsigned)slot, (unsigned)op);
            }
        }
        if (subsys == G4ISP_SUBSYS_ADF &&
            (cmd == G4ISP_CMD_ADF_SET_MIC_DIR ||
             cmd == G4ISP_CMD_ADF_0456 ||
             cmd == G4ISP_CMD_ADF_SET_TTS_OUT ||
             cmd == G4ISP_CMD_ADF_OUTPIN_MUTE)) {
            uint32_t ac = __sync_add_and_fetch(&g_g4isp_ctx.adf_stub_count, 1u);
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            if (ac <= 20u || (ac % 50u) == 0u) {
                logf_("G4ISP: [ADF_STUB #%u] 拦截五代独有/已熔断 0x0058003f (subsys=0x%04x, cmd=0x%04x) -> 立即伪造成功回执",
                      ac, subsys, cmd);
            }
            return 0;
        }
        if (g_orig_g4isp_send_and_wait_cmp == NULL) {
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            return 0;
        }
        uint64_t t0 = g4isp_msec_now();
        int orig_rc = g_orig_g4isp_send_and_wait_cmp(queue_id, req, req_len, resp, resp_len);
        uint64_t t1 = g4isp_msec_now();
        uint64_t dt = (t0 != 0u && t1 >= t0) ? (t1 - t0) : 0ULL;
        uint32_t r2 = (resp != NULL && resp_len >= 12u) ? ((const uint32_t *)resp)[2] : 0u;
        if (subsys == G4ISP_SUBSYS_ADF && (cmd == 0x0202u || cmd == 0x020eu)) {
            static volatile uint32_t audio_results;
            if (__sync_add_and_fetch(&audio_results, 1u) <= 16u) {
                uint32_t w2 = (req != NULL && req_len >= 12u) ? g4isp_rd32((const uint8_t *)req + 8u) : 0u;
                uint32_t w3 = (req != NULL && req_len >= 16u) ? g4isp_rd32((const uint8_t *)req + 12u) : 0u;
                logf_("G4ISP: AUDIO_RESULT cmd=0x%04x len=%u copied=%d w2=0x%08x w3=0x%08x dt=%llu ms rc=%d r2=0x%08x",
                      (unsigned)cmd, req_len, req == a0202, w2, w3, (unsigned long long)dt, orig_rc, r2);
            }
        }
        int timed_out = (dt >= 2500ULL) || (resp != NULL && resp_len >= 12u && (int32_t)r2 == -31);
        if (timed_out || (cmd == G4ISP_CMD_ADF_0122 && resp != NULL && resp_len >= 12u && r2 != 0u)) {
            if (timed_out && subsys == G4ISP_SUBSYS_ADF && cmd == G4ISP_CMD_ADF_OUTPIN_MUTE) {
                __atomic_store_n(&g_g4isp_adf_0103_circuit_open, 1u, __ATOMIC_RELEASE);
            }
            uint32_t ac = __sync_add_and_fetch(&g_g4isp_ctx.adf_stub_count, 1u);
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            if (ac <= 20u || (ac % 50u) == 0u) {
                logf_("G4ISP: [ADF_GUARD #%u] 0x0058003f cmd=0x%04x (subsys=0x%04x, dt=%llu ms, r2=0x%08x, rc=%d) -> 伪造成功回执放行",
                      ac, cmd, subsys, (unsigned long long)dt, r2, orig_rc);
            }
            return 0;
        }
        if (subsys == G4ISP_SUBSYS_ADF && cmd == G4ISP_CMD_ADF_SET_PEAK_DETECT) {
            uint8_t en = (req != NULL && req_len >= 9u) ? ((const uint8_t *)req)[8] : 0u;
            uint32_t err = (resp != NULL && resp_len >= 12u) ? ((const uint32_t *)resp)[2] : 0u;
            uint32_t phys = (resp != NULL && resp_len >= 16u) ? ((const uint32_t *)resp)[3] : 0u;
            uintptr_t tbl_va = (g_g4isp_ctx.app_base != 0u)
                ? (g_g4isp_ctx.app_base + G4ISP_APPFW_OFF_PEAK_THRESH_TBL) : 0u;
            (void)g4isp_handle_adf_peak_detect_resp(tbl_va, en, orig_rc, err, phys, dt);
        }
        return orig_rc;
    }

    if (queue_id == G4ISP_QUEUE_STILL_EX_DN) {
        uint16_t subsys = 0;
        uint16_t cmd = 0;
        if (req != NULL && req_len >= 4u) {
            const uint16_t *hdr = (const uint16_t *)req;
            subsys = hdr[0];
            cmd = hdr[1];
        }
        if ((subsys == G4ISP_SUBSYS_STILL_EX && cmd == G4ISP_CMD_STILL_EX_0102) ||
            g_orig_g4isp_send_and_wait_cmp == NULL) {
            uint32_t sc = __sync_add_and_fetch(&g_g4isp_ctx.still_ex_stub_count, 1u);
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            if (sc <= 20u || (sc % 50u) == 0u) {
                logf_("G4ISP: [STILL_EX_STUB #%u] 拦截 0x009a015a (subsys=0x%04x cmd=0x%04x) 防止 timeout=-1 永久挂起",
                      sc, subsys, cmd);
            }
            return 0;
        }
        return g_orig_g4isp_send_and_wait_cmp(queue_id, req, req_len, resp, resp_len);
    }

    if (queue_id == G4ISP_QUEUE_STILL_AUX_DN) {
        uint16_t subsys = 0;
        uint16_t cmd = 0;
        if (req != NULL && req_len >= 4u) {
            const uint16_t *hdr = (const uint16_t *)req;
            subsys = hdr[0];
            cmd = hdr[1];
        }
        if (g_orig_g4isp_send_and_wait_cmp == NULL) {
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            return 0;
        }
        uint64_t t0 = g4isp_msec_now();
        int orig_rc = g_orig_g4isp_send_and_wait_cmp(queue_id, req, req_len, resp, resp_len);
        uint64_t t1 = g4isp_msec_now();
        uint64_t dt = (t0 != 0u && t1 >= t0) ? (t1 - t0) : 0ULL;
        uint32_t r2 = (resp != NULL && resp_len >= 12u) ? ((const uint32_t *)resp)[2] : 0u;
        int timed_out = (dt >= 2500ULL) || (resp != NULL && resp_len >= 12u && (int32_t)r2 == -31);
        if (timed_out) {
            uint32_t tc = __sync_add_and_fetch(&g_g4isp_ctx.still_aux_tmo_count, 1u);
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            if (tc <= 20u || (tc % 50u) == 0u) {
                logf_("G4ISP: [STILL_AUX_TMO #%u] 0x005a0048 cmd=0x%04x (subsys=0x%04x, dt=%llu ms, r2=0x%08x, rc=%d) -> 伪造成功回执放行",
                      tc, cmd, subsys, (unsigned long long)dt, r2, orig_rc);
            }
            return 0;
        }
        return orig_rc;
    }

    /* 其余正常消息队列透传给原始实现 */
    if (g_orig_g4isp_send_and_wait_cmp) {
        return g_orig_g4isp_send_and_wait_cmp(queue_id, req, req_len, resp, resp_len);
    }
    return 0;
}

/* appFw.so @ 0x02b464c4u -> infra_wrapper_imaging::detail::set_color_mode_i(style_plus, look_opt, out_msg) */
#define G4ISP_APPFW_OFF_SET_COLOR_MODE_I 0x02b464c4u

typedef void (*g4isp_set_color_mode_i_fn_t)(uint32_t style_plus, uint32_t look_opt, uint8_t *out_msg);
static g4isp_set_color_mode_i_fn_t g_orig_g4isp_set_color_mode_i = NULL;

static inline int g4isp_resolve_fl23_color_mode_wire(uint32_t style_plus, uint32_t look_opt, uint8_t *out_wire)
{
    if (style_plus == 0x10u || out_wire == NULL) {
        return 0;
    }
    if (look_opt == 10u || (style_plus == 0x0eu && look_opt == 0u)) {
        *out_wire = (uint8_t)G4ISP_G5_WIRE_FL2;
        return 1;
    }
    if (look_opt == 11u || (style_plus == 0x0fu && look_opt == 0u)) {
        *out_wire = (uint8_t)G4ISP_G5_WIRE_FL3;
        return 1;
    }
    return 0;
}

static void g4isp_hook_set_color_mode_i(uint32_t style_plus, uint32_t look_opt, uint8_t *out_msg) {
    if (g4isp_resolve_fl23_color_mode_wire(style_plus, look_opt, out_msg) != 0) {
        return;
    }
    if (g_orig_g4isp_set_color_mode_i != NULL) {
        g_orig_g4isp_set_color_mode_i(style_plus, look_opt, out_msg);
    }
}

/* -------------------------------------------------------------------------
 * 对外接口：ISP 桥接层初始化入口
 * ------------------------------------------------------------------------- */
static inline void init_bridge_isp(uintptr_t app_base, uintptr_t libobj_base) {
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
    g_g4isp_ctx.app_base = app_base;
    g_g4isp_ctx.libobj_base = libobj_base;
    (void)g4isp_vdf_bl_add(G4ISP_CMD_VDF_GET_DEVICE_INFO); /* 预置五代独有命令 0x0121 */
    (void)g4isp_vdf_bl_add(G4ISP_CMD_VDF_SET_HDMI_EX);     /* 预置五代独有命令 0x0117，避免 4K HDMI 卡顿 2.5s */

    logf_("G4ISP: 开始初始化 ISP 色彩与白平衡管线跨代桥接层 (app_base=0x%lx, libobj_base=0x%lx)...",
          (unsigned long)app_base, (unsigned long)libobj_base);

    /* 1. 挂钩 send_and_wait_cmp_i (appFw.so + 0x02b239cc) 选择性透传 0x0059000e */
    if (app_base != 0) {
        uintptr_t target_va = app_base + 0x02b239ccu;
        static const unsigned char exp_send_cmp[8] = {
            0x2d, 0xe9, 0xf0, 0x4f, 0x89, 0xb0, 0x02, 0xaf
        };
        
        if (memcmp((const void *)target_va, exp_send_cmp, 8) == 0) {
            g_orig_g4isp_send_and_wait_cmp = (g4isp_send_cmp_fn_t)make_thumb_trampoline_8(
                target_va, (void *)g4isp_hook_send_and_wait_cmp, "appFw:send_and_wait_cmp_i");
            if (g_orig_g4isp_send_and_wait_cmp != NULL) {
                logf_("G4ISP: 成功挂钩 send_and_wait_cmp_i (0x%lx) -> 0x0059000e 选择性透传+连续超时动态黑名单就绪 (预置: 0x0121; 阈值: 普通%u次 / 0x0204保护%u次)",
                      (unsigned long)target_va, (unsigned)G4ISP_VDF_BL_THRESHOLD, (unsigned)G4ISP_VDF_BL_PROTECTED_THRESHOLD);
            }
        } else {
            logf_("G4ISP: send_and_wait_cmp_i 指令前言不匹配，尝试安装直接绝对跳转...");
            patch_thumb_jump((void *)target_va, (void *)g4isp_hook_send_and_wait_cmp, "appFw:send_and_wait_cmp_i");
        }

        /* 无条件安装 set_color_mode_i 跳板，保证即使安全模式启动也不因已持久化的 look=10/11 断言崩溃 */
        uintptr_t scm_va = app_base + G4ISP_APPFW_OFF_SET_COLOR_MODE_I;
        static const unsigned char exp_set_cm[8] = {
            0x10u, 0x28u, 0x2du, 0xe9u, 0xf0u, 0x41u, 0x00u, 0xafu
        };
        if (memcmp((const void *)scm_va, exp_set_cm, 8) == 0) {
            g_orig_g4isp_set_color_mode_i = (g4isp_set_color_mode_i_fn_t)make_thumb_trampoline_8(
                scm_va, (void *)g4isp_hook_set_color_mode_i, "appFw:set_color_mode_i");
            if (g_orig_g4isp_set_color_mode_i != NULL) {
                logf_("G4ISP: 成功挂钩 set_color_mode_i (0x%lx) -> 放行 FL2(10->0x13) / FL3(11->0x14)",
                      (unsigned long)scm_va);
            }
        } else {
            logf_("G4ISP_WARN: set_color_mode_i (0x%lx) 前言不匹配，跳过 FL2/FL3 wire 放行跳板",
                  (unsigned long)scm_va);
        }
    }

    /* 2. 校验四代白平衡与色彩参数区 */
    if (libobj_base != 0) {
        uintptr_t wb_desc_va = libobj_base + 0x136ddecu;
        static const unsigned char exp_wb_desc[8] = {
            0x0d, 0x00, 0x00, 0x00, 0x28, 0x3c, 0x0c, 0x01
        };
        if (memcmp((const void *)wb_desc_va, exp_wb_desc, 8) == 0) {
            logf_("G4ISP: 四代 libObj.so 白平衡参数描述区 (0x%lx) 校验通过", (unsigned long)wb_desc_va);
        } else {
            logf_("G4ISP: 四代 libObj.so 白平衡参数描述区偏移可能随版本偏移，保持软转译代理");
        }
    }

    logf_("G4ISP: ISP 色彩与白平衡管线跨代桥接层初始化完成！");
}

#ifdef __cplusplus
}
#endif

#endif /* _G4HOST_BRIDGE_ISP_H_ */
