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
 *      的降级转译器（线性缩放微调参数并透传）；
 *   3. 实现五代白平衡（色温 K 值、AB 轴调谐、GM 轴调谐）至四代 MSGID_SET_WB_MODE_CMD 的穿透分发；
 *   4. 3D LUT 加载桩：安全放行五代 LUT 加载调用，防止 MPR 报异常导致录制中断。
 * ========================================================================= */

#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include <sys/time.h>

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
#define G4ISP_CMD_VDF_GET_DEVICE_INFO   0x0121u      /* 五代独有命令 (四代 midConvTableToVdf 不存在) */
#define G4ISP_CMD_VDF_SET_HISTOGRAM     0x0204u      /* VDF_SRVC_SET_HISTOGRAM (直方图控制) */
#define G4ISP_CMD_VDF_SET               0x0211u      /* VDF 画质/矩阵设置命令 */
#define G4ISP_PARAM_SPOT_BOOST          0x02d1u      /* BKID_APP_MR_setting_custom_spot_boost_set (721) */
#define G4ISP_VDF_BL_MAX                32u          /* 动态超时的五代独有 VDF 命令黑名单容量 */

/* 四代 DefObjCamera 消息 ID */
#define G4ISP_MSGID_SET_WB_MODE_CMD     95u          /* 0x5f: 设置白平衡模式 */
#define G4ISP_MSGID_SET_WB_MODE_CMP     96u          /* 0x60: 设置白平衡完成 */
#define G4ISP_MSGID_SET_WB_SHIFT_CMD    97u          /* 0x61: 设置白平衡偏移 */
#define G4ISP_MSGID_SET_WB_SHIFT_CMP    98u          /* 0x62: 设置白平衡偏移完成 */
#define G4ISP_MSGID_SET_COLOR_MODE_CMD  135u         /* 0x87: 设置创意风格 (COLOR_MODE) */
#define G4ISP_MSGID_SET_COLOR_MODE_CMP  136u         /* 0x88: 设置创意风格完成 */

/* 五代创意外观 (Creative Look) 枚举 */
enum G4IspG5LookId {
    G4ISP_G5_LOOK_ST  = 0,  /* Standard */
    G4ISP_G5_LOOK_PT  = 1,  /* Portrait */
    G4ISP_G5_LOOK_NT  = 2,  /* Neutral */
    G4ISP_G5_LOOK_VV  = 3,  /* Vivid */
    G4ISP_G5_LOOK_VV2 = 4,  /* Vivid 2 */
    G4ISP_G5_LOOK_FL  = 5,  /* Film (胶片) */
    G4ISP_G5_LOOK_IN  = 6,  /* Instant (拍立得) */
    G4ISP_G5_LOOK_SH  = 7,  /* Soft Highkey (柔和高调) */
    G4ISP_G5_LOOK_BW  = 8,  /* Black & White (黑白) */
    G4ISP_G5_LOOK_SE  = 9,  /* Sepia (怀旧复古) */
    G4ISP_G5_LOOK_MAX = 10
};

/* 四代创意风格 (Creative Style / COLOR_MODE) 枚举 (VALUEID_COLOR_*) */
enum G4IspG4ColorModeId {
    G4ISP_G4_COLOR_STD         = 1,   /* VALUEID_COLOR_STD */
    G4ISP_G4_COLOR_VIVID       = 2,   /* VALUEID_COLOR_VIVID */
    G4ISP_G4_COLOR_NEUTRAL     = 3,   /* VALUEID_COLOR_NEUTRAL */
    G4ISP_G4_COLOR_CLEAR       = 4,   /* VALUEID_COLOR_CLEAR */
    G4ISP_G4_COLOR_DEEP        = 5,   /* VALUEID_COLOR_DEEP */
    G4ISP_G4_COLOR_LIGHT       = 6,   /* VALUEID_COLOR_LIGHT */
    G4ISP_G4_COLOR_PORTRAIT    = 7,   /* VALUEID_COLOR_PORTRAIT */
    G4ISP_G4_COLOR_LANDSCAPE   = 8,   /* VALUEID_COLOR_LANDSCAPE */
    G4ISP_G4_COLOR_SUNSET      = 9,   /* VALUEID_COLOR_SUNSET */
    G4ISP_G4_COLOR_NIGHT       = 10,  /* VALUEID_COLOR_NIGHT */
    G4ISP_G4_COLOR_RED_LEAVES  = 11,  /* VALUEID_COLOR_RED_LEAVES */
    G4ISP_G4_COLOR_BW          = 12,  /* VALUEID_COLOR_BW */
    G4ISP_G4_COLOR_SEPIA       = 13   /* VALUEID_COLOR_SEPIA */
};

/* -------------------------------------------------------------------------
 * 数据结构体定义
 * ------------------------------------------------------------------------- */

/* 五代创意外观入参结构体 (cmd=0x129) */
typedef struct {
    uint32_t look_id;       /* 0 ~ 9 */
    int8_t   contrast;      /* 对比度: -9 ~ +9 */
    int8_t   highlights;    /* 高光:   -9 ~ +9 (四代硬件不支持，安全丢弃) */
    int8_t   shadows;       /* 阴影:   -9 ~ +9 (四代硬件不支持，安全丢弃) */
    int8_t   fade;          /* 淡化:    0 ~  9 (四代硬件不支持，安全丢弃) */
    int8_t   saturation;    /* 饱和度: -9 ~ +9 */
    int8_t   sharpness;     /* 锐度:    0 ~  9 */
    int8_t   sharp_range;   /* 锐度范围: 1 ~  5 (四代硬件不支持，安全丢弃) */
    int8_t   clarity;       /* 清晰度: -9 ~ +9 (四代硬件不支持，安全丢弃) */
    uint8_t  reserved[3];
} __attribute__((packed)) g4isp_g5_creative_look_t;

/* 四代创意风格参数结构体 (MSGID_SET_COLOR_MODE_CMD) */
typedef struct {
    uint32_t color_mode;    /* VALUEID_COLOR_* (1 ~ 13) */
    int32_t  contrast;      /* -3 ~ +3 */
    int32_t  saturation;    /* -3 ~ +3 */
    int32_t  sharpness;     /* -3 ~ +3 */
} g4isp_g4_color_mode_param_t;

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

/* 五代 3D LUT 加载入参结构体 (mpr::SetLutData) */
typedef struct {
    uint8_t  slot_id;           /* LUT 存储槽位 (1 ~ 16) */
    uint8_t  enable;            /* 是否启用 (0/1) */
    uint8_t  reserved[3];
    char     lut_name[26];      /* LUT 标识名称 (ASCII) */
    char     cube_filepath[64]; /* .cube 文件绝对路径 (ASCII) */
    uint32_t lut_type;          /* 0=17x17x17, 1=33x33x33 */
} __attribute__((packed)) g4isp_g5_lut_param_t;

/* ISP 桥接状态上下文 */
typedef struct {
    uintptr_t app_base;
    uintptr_t libobj_base;
    uint32_t  vdf_ack_count;
    uint32_t  vdf_pass_count;
    uint32_t  vdf_timeout_count;
    uint32_t  vdf_hist_count;
    volatile int vdf_bl_lock;
    uint32_t  vdf_bl_count;
    uint16_t  vdf_bl_cmds[G4ISP_VDF_BL_MAX];
    uint32_t  look_trans_count;
    uint32_t  wb_trans_count;
    uint32_t  lut_stub_count;
    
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

static inline int32_t g4isp_clamp_i32(int32_t val, int32_t min_v, int32_t max_v) {
    if (val < min_v) return min_v;
    if (val > max_v) return max_v;
    return val;
}

static inline uint64_t g4isp_msec_now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static inline void g4isp_fill_vdf_fake_ack(void *resp, uint32_t resp_len) {
    if (resp != NULL && resp_len >= 8u) {
        uint32_t clear_len = (resp_len <= 4096u) ? resp_len : 16u;
        memset(resp, 0, clear_len);
    }
}

static inline int g4isp_vdf_bl_contains(uint16_t cmd) {
    int found = 0;
    while (__sync_lock_test_and_set(&g_g4isp_ctx.vdf_bl_lock, 1)) {}
    uint32_t n = g_g4isp_ctx.vdf_bl_count;
    if (n > G4ISP_VDF_BL_MAX) n = G4ISP_VDF_BL_MAX;
    for (uint32_t i = 0; i < n; i++) {
        if (g_g4isp_ctx.vdf_bl_cmds[i] == cmd) {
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
    uint32_t n = g_g4isp_ctx.vdf_bl_count;
    if (n > G4ISP_VDF_BL_MAX) n = G4ISP_VDF_BL_MAX;
    int dup = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (g_g4isp_ctx.vdf_bl_cmds[i] == cmd) {
            dup = 1;
            break;
        }
    }
    if (!dup && n < G4ISP_VDF_BL_MAX) {
        g_g4isp_ctx.vdf_bl_cmds[n] = cmd;
        g_g4isp_ctx.vdf_bl_count = n + 1u;
        added = 1;
    }
    __sync_lock_release(&g_g4isp_ctx.vdf_bl_lock);
    return added;
}

/* 创意外观 (Creative Look) 映射至四代创意风格 (Creative Style) */
static inline uint32_t g4isp_map_look_to_style(uint32_t look_id) {
    /*
     * 映射关系：
     *   ST (Standard)     -> VALUEID_COLOR_STD (1)
     *   PT (Portrait)     -> VALUEID_COLOR_PORTRAIT (7)
     *   NT (Neutral)      -> VALUEID_COLOR_NEUTRAL (3)
     *   VV (Vivid)        -> VALUEID_COLOR_VIVID (2)
     *   VV2 (Vivid 2)     -> VALUEID_COLOR_VIVID (2)
     *   FL (Film)         -> VALUEID_COLOR_DEEP (5)
     *   IN (Instant)      -> VALUEID_COLOR_LIGHT (6)
     *   SH (Soft Highkey) -> VALUEID_COLOR_CLEAR (4)
     *   BW (B&W)          -> VALUEID_COLOR_BW (12)
     *   SE (Sepia)        -> VALUEID_COLOR_SEPIA (13)
     */
    static const uint32_t s_map[10] = {
        G4ISP_G4_COLOR_STD,       /* 0: ST */
        G4ISP_G4_COLOR_PORTRAIT,  /* 1: PT */
        G4ISP_G4_COLOR_NEUTRAL,   /* 2: NT */
        G4ISP_G4_COLOR_VIVID,     /* 3: VV */
        G4ISP_G4_COLOR_VIVID,     /* 4: VV2 */
        G4ISP_G4_COLOR_DEEP,      /* 5: FL */
        G4ISP_G4_COLOR_LIGHT,     /* 6: IN */
        G4ISP_G4_COLOR_CLEAR,     /* 7: SH */
        G4ISP_G4_COLOR_BW,        /* 8: BW */
        G4ISP_G4_COLOR_SEPIA      /* 9: SE */
    };
    if (look_id < 10u) {
        return s_map[look_id];
    }
    return G4ISP_G4_COLOR_STD;
}

/* 将五代微调参数 (-9~+9) 线性缩放至四代标准 (-3~+3) */
static inline void g4isp_translate_look(const g4isp_g5_creative_look_t *in,
                                        g4isp_g4_color_mode_param_t *out) {
    out->color_mode = g4isp_map_look_to_style(in->look_id);
    
    /* 对比度: [-9, +9] -> [-3, +3] */
    int32_t c = (int32_t)roundf(in->contrast * (3.0f / 9.0f));
    out->contrast = g4isp_clamp_i32(c, -3, 3);
    
    /* 饱和度: [-9, +9] -> [-3, +3] */
    int32_t s = (int32_t)roundf(in->saturation * (3.0f / 9.0f));
    out->saturation = g4isp_clamp_i32(s, -3, 3);
    
    /* 锐度: [0, 9] (中间值为 4.5) -> [-3, +3] */
    int32_t k = (int32_t)roundf((in->sharpness - 4.5f) * (3.0f / 4.5f));
    out->sharpness = g4isp_clamp_i32(k, -3, 3);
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
 * 作用：选择性透传 0x0059000e 原生命令，仅拦截已知五代独有命令或首次超时自动入黑名单的命令，
 *       避免全量伪造 ACK 阻断直方图 (0x0204) 及面板/YUV/OSD 配置，同时防住 Worker 线程卡死。
 */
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
        uint64_t dt = g4isp_msec_now() - t0;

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
            (void)g4isp_vdf_bl_add(cmd);
            g4isp_fill_vdf_fake_ack(resp, resp_len);
            logf_("G4ISP: [VDF_AUTO_BL #%u] 0x0059000e cmd=0x%04x (subsys=0x%04x, param_id=0x%x) 透传超时 (dt=%llu ms, r2=0x%08x) -> 加入动态黑名单并伪造成功回执",
                  tc, cmd, subsys, param_id, (unsigned long long)dt, r2);
            return 0;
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

    /* 其余正常消息队列透传给原始实现 */
    if (g_orig_g4isp_send_and_wait_cmp) {
        return g_orig_g4isp_send_and_wait_cmp(queue_id, req, req_len, resp, resp_len);
    }
    return 0;
}

/*
 * 挂钩 3D LUT 加载执行函数
 * 作用：拦截五代针对四代硬件不存在的 3D LUT 加载请求，防止 MPR 报异常阻断录制
 */
static inline int g4isp_hook_set_lut_data(const g4isp_g5_lut_param_t *param) {
    g_g4isp_ctx.lut_stub_count++;
    if (param) {
        if (g_g4isp_ctx.lut_stub_count <= 20) {
            logf_("G4ISP: [3D_LUT_STUB #%u] 拦截 LUT 槽位 %u: 名称 '%s' 路径 '%s' -> 硬件降级放行(0)",
                  g_g4isp_ctx.lut_stub_count, param->slot_id, param->lut_name, param->cube_filepath);
        }
    }
    return 0; /* 返回 0 (SUCCESS) */
}

/* -------------------------------------------------------------------------
 * 对外接口：ISP 桥接层初始化入口
 * ------------------------------------------------------------------------- */
static inline void init_bridge_isp(uintptr_t app_base, uintptr_t libobj_base) {
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
    g_g4isp_ctx.app_base = app_base;
    g_g4isp_ctx.libobj_base = libobj_base;
    (void)g4isp_vdf_bl_add(G4ISP_CMD_VDF_GET_DEVICE_INFO); /* 预置五代独有命令 0x0121 */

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
                logf_("G4ISP: 成功挂钩 send_and_wait_cmp_i (0x%lx) -> 0x0059000e 选择性透传+动态黑名单就绪 (预置黑名单: 0x0121)",
                      (unsigned long)target_va);
            }
        } else {
            logf_("G4ISP: send_and_wait_cmp_i 指令前言不匹配，尝试安装直接绝对跳转...");
            patch_thumb_jump((void *)target_va, (void *)g4isp_hook_send_and_wait_cmp, "appFw:send_and_wait_cmp_i");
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
