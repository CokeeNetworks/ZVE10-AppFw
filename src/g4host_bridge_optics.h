/**
 * @file g4host_bridge_optics.h
 * @brief ZV-E10 四代宿主移植五代 ASTRA 跨代桥接层 —— 模块 3：光学拓扑与镜头控制桥接层
 *
 * 核心职责：
 *   1. 拦截 MWF::RsrcAcsr::Acquire（appFw.so GOT @ 0x0377b374 与 libMWF.so @ 0x2c4ad / 0x2c830）。
 *   2. 针对 acsr_id[48]（Lens/Hotshoe）与 acsr_id[400]（Remote Board）绕过四代未拉起的 Lens Manager 查表，
 *      伪造返回 0 (MWF_SUCCESS)，彻底消灭真机启动日志中的 "Out acsr_id[%d] mwf_err[0x9004]"。
 *   3. 构造四代规范的 G4LensHandshakePacket（cmd=0x20000001, cookie=0x87654321, sub_cmd=6, size=0x2000），
 *      透传真实 E 卡口镜头 10 字节 ROM 参数（LensID, MinFocal, MaxFocal, OpenAperture, MinAperture）；
 *      若物理卡口未连接则提供 Sony E PZ 16-50mm OSS (SEL1650) 标准安全 ROM。
 *   4. 向五代事件总线广播 NID_LENS_INFORMATION (0x00df0100)，保证底层 LIRO 硬件流水线不会切断
 *      AFADO0+（相位对焦点差分输出）引脚，并向 UI 注入真实光圈数值，彻底消解 F-- 警告。
 */

#ifndef G4HOST_BRIDGE_OPTICS_H
#define G4HOST_BRIDGE_OPTICS_H

#define _GNU_SOURCE
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <sys/mman.h>
#include <dlfcn.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 宿主环境基础工具前向声明与独立单测安全适配 */
#if !defined(ASTRA_MAX_FAIL) && !defined(G4HOST_TOOL_DECLS)
static inline void logf_(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}
static inline void hook_got_slot(uintptr_t fbase, uintptr_t got_off, void *new_fn, const char *label) {
    (void)fbase; (void)got_off; (void)new_fn; (void)label;
}
static inline void patch_thumb_jump(void *target, void *replacement, const char *name) {
    (void)target; (void)replacement; (void)name;
}
#else
/* 宿主或单元测试环境中已具备 logf_ / hook_got_slot / patch_thumb_jump */
#endif

#define g4optics_log logf_

/* ========================================================================= */
/* 1. 常量定义与跨代 IPC / 事件宏                                            */
/* ========================================================================= */

#define G4OPTICS_ACSR_ID_LENS           48u     /* 镜头/热靴资源 ID */
#define G4OPTICS_ACSR_ID_REMOTE_BOARD   400u    /* 机身遥控板资源 ID */

#define G4OPTICS_MWF_SUCCESS            0       /* MWF 操作成功状态码 */
#define G4OPTICS_MWF_ERR_NOT_READY      0x9004  /* MWF 资源管理器未就绪/未注册错误码 */

/* 五代 ASTRA 事件 NID 定义 */
#define G4OPTICS_NID_LENS_INFORMATION   0x00df0100u /* infra_wrapper_remote.cpp:8277 镜头挂载信息广播 */
#define G4OPTICS_NID_RETRACT_INIT_ERR   0x00c60100u /* infra_wrapper_remote.cpp:8270 镜头伸缩初始化错误 */

/* 四代协处理器通信协议命令与 Magic Cookie */
#define G4OPTICS_LENS_CMD_INIT          0x20000001u /* 协处理器卡口通道初始化握手指令 */
#define G4OPTICS_LENS_MAGIC_COOKIE      0x87654321u /* 四代镜头协处理器握手安全 Cookie */
#define G4OPTICS_LENS_SUB_CMD_CHANNEL   0x00000006u /* 卡口通信子指令通道号 */
#define G4OPTICS_LENS_BUF_SIZE          0x00002000u /* 共享 DMA 缓冲区大小 (8192 字节) */
#define G4OPTICS_LENS_CMD_GET_INFO      0x00000001u /* 获取挂载镜头 ROM 参数指令 */

/* 五代 appFw.so GOT 偏移（指向 MWF::RsrcAcsr::Acquire 与 Release） */
#define G4OPTICS_APPFW_GOT_ACQUIRE      0x0377b374u
#define G4OPTICS_APPFW_GOT_RELEASE      0x0377ae4cu

/* 五代 appFw.so E 卡口白名单解锁偏移 (appFw.so PRM/feature_manager 精确核验) */
#define G4OPTICS_APPFW_PRM_STILL_SHUTTER_TYPE_OFF 0x00b5ded4u /* PRM[0x0bd] 实体快门类型支持 */
#define G4OPTICS_APPFW_FM_LENS_MOUNT_OFF          0x0054e204u /* PRM[0x235] 可换镜头卡口支持 */
#define G4OPTICS_APPFW_MODEL_INDEX_OFF            0x037e39ecu /* uint32_t model_index (0..10) */
#define G4OPTICS_APPFW_FM_LENS_MOUNT_TBL_OFF      0x02ceb2e0u /* uint32_t[11] lens_mount 查找表 */
#define G4OPTICS_APPFW_FM_DIAL_TYPE_OFF           0x0054e194u /* 拨轮数量/模式 (4B对齐) */
#define G4OPTICS_APPFW_FM_DIAL_TYPE_TBL_OFF       0x02cebbf0u /* uint32_t[11] = [4,1,1,3,1,2,3,1,4,4,1] */
#define G4OPTICS_APPFW_FM_DIAL_EXP_MODE_RET1      0x0113f822u /* process_EXPOSURE_MODE_ON 调用返回点 1 */
#define G4OPTICS_APPFW_FM_DIAL_EXP_MODE_RET2      0x0113fd62u /* process_EXPOSURE_MODE_ON 调用返回点 2 */
#define G4OPTICS_APPFW_STILL_ISO_MAX_THUNK_OFF    0x01f4b3ccu /* 0xf62 normal_iso_range_max (0x07460aa0, 0x0161 opt sup) thunk */
#define G4OPTICS_APPFW_STILL_ISO_MAX_BSS_OFF      0x07460aa0u /* uint32_t still normal_iso_max BSS */
#define G4OPTICS_APPFW_STILL_ISO_MAX_WRITER_RET   0x023a019eu /* 0x023a019a BL 返回点 */
#define G4OPTICS_APPFW_NORMAL_ISO_MIN_THUNK_OFF   0x01f4b3fcu /* 0xf63 normal_iso_range_min (0x07460ad8, 0x0161 ISO 100 native/ext) thunk */
#define G4OPTICS_APPFW_NORMAL_ISO_MIN_BSS_OFF     0x07460ad8u /* uint32_t normal_iso_range_min BSS (iso_block[14]) */
#define G4OPTICS_APPFW_NORMAL_ISO_MIN2_BSS_OFF    0x07460adcu /* uint32_t normal_iso_range_min paired BSS (iso_block[15]) */
#define G4OPTICS_APPFW_NORMAL_ISO_MIN_WRITER_RET  0x023a01ceu /* 0x023a01ca BL 返回点 */
#define G4OPTICS_APPFW_NORMAL_ISO_MAX_THUNK_OFF   0x01f4b4bcu /* 0xf67 expand_iso_range_max (0x07460bb8) 读地址 thunk (4B对齐) */
#define G4OPTICS_APPFW_NORMAL_ISO_MAX_BSS_OFF     0x07460bb8u /* uint32_t normal_iso_range_max BSS */
#define G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF      0x07481a58u /* uint32_t iso_range_limit_max BSS */
#define G4OPTICS_APPFW_ISO_LIMIT_MAX_THUNK_OFF    0x01f51934u /* iso_range_limit_max (0x07481a58) 读地址 thunk (4B对齐) */
#define G4OPTICS_APPFW_ISO_LIMIT_MIN_BSS_OFF      0x07481b00u /* uint32_t iso_range_limit_min BSS */
#define G4OPTICS_APPFW_ISO_LIMIT_MIN_THUNK_OFF    0x01f519c4u /* iso_range_limit_min (0x07481b00) 读地址 thunk (4B对齐) */
#define G4OPTICS_APPFW_NORMAL_ISO_MAX_WRITER_RET  0x023a028eu /* 0x023a0280 构造/写回链调用返回点 */
#define G4OPTICS_APPFW_ISO_LIMIT_MAX_WRITER_RET   0x01c9e338u /* 0x01c9e334 (Key 0x11e5) 写回调用返回点 */
#define G4OPTICS_APPFW_ISO_LIMIT_MIN_WRITER_RET   0x01c9e308u /* 0x01c9e304 (Key 0x11e8) 写回调用返回点 */
#define G4OPTICS_APPFW_ISO_LIMIT_MIN_REG1_RET     0x0110a1a0u /* 0x0110a19c (Key 0x11e8) 属性表绑定点 */
#define G4OPTICS_APPFW_ISO_LIMIT_MIN_REG2_RET     0x0110ab5cu /* 0x0110ab58 (Key 0x11e8) 序列化器绑定点 */
#define G4OPTICS_APPFW_ISO_MENU_READER_LO         0x011e79e8u /* 经 0x011dbba0 转发的已核对 ISO 菜单读取区间下界 */
#define G4OPTICS_APPFW_ISO_MENU_READER_HI         0x0124bc20u /* 经 0x011dbba0 转发的已核对 ISO 菜单读取区间上界 */
#define G4OPTICS_ISO_ENUM_50                      0x02u       /* setting_iso_sensitivity_t: ISO 50 */
#define G4OPTICS_ISO_ENUM_80                      0x04u       /* setting_iso_sensitivity_t: ISO 80 */
#define G4OPTICS_ISO_ENUM_100                     0x05u       /* setting_iso_sensitivity_t: ISO 100 */
#define G4OPTICS_ISO_ENUM_125                     0x06u       /* setting_iso_sensitivity_t: ISO 125 */
#define G4OPTICS_ISO_ENUM_12800                   0x1au       /* setting_iso_sensitivity_t: ISO 12800 */
#define G4OPTICS_ISO_ENUM_32000                   0x1eu       /* setting_iso_sensitivity_t: ISO 32000 */
#define G4OPTICS_ISO_ENUM_51200                   0x20u       /* setting_iso_sensitivity_t: ISO 51200 */
#define G4OPTICS_MODEL_KEY_ISO_SENSITIVITY        0x0502u     /* model::setting_iso_sensitivity key */
#define G4OPTICS_APPFW_ISO_SETTING_ACT_OFF        0x07435f80u /* setting_iso_sensitivity active slot */
#define G4OPTICS_APPFW_ISO_SETTING_USER_OFF       0x07435f84u /* setting_iso_sensitivity user slot (mirrored to BKID 0x02cf0332) */
#define G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT0_OFF   0x0376d20cu /* model::exclusion_model_accesor vtable +0x04 -> 0x01c1f6c9 */
#define G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT1_OFF   0x0376d210u /* model::exclusion_model_accesor vtable +0x08 -> 0x01c1f6eb */
#define G4OPTICS_APPFW_EXCL_VTABLE_SET_VINH_OFF   0x0376d21cu /* model::exclusion_model_accesor vtable +0x14 -> 0x01c1ff33 */
#define G4OPTICS_APPFW_EXCL_VTABLE_SET_IINH_OFF   0x0376d220u /* model::exclusion_model_accesor vtable +0x18 -> 0x01c1fcb5 */
#define G4OPTICS_APPFW_EXCL_SET_ACT0_FN_OFF       0x01c1f6c9u /* exclusion_model_accesor::set_active_val (Thumb) */
#define G4OPTICS_APPFW_EXCL_SET_ACT1_FN_OFF       0x01c1f6ebu /* exclusion_model_accesor::set_active_val_2 (Thumb) */
#define G4OPTICS_APPFW_EXCL_SET_VINH_FN_OFF       0x01c1ff33u /* exclusion_model_accesor::set_value_inhibit (Thumb) */
#define G4OPTICS_APPFW_EXCL_SET_IINH_FN_OFF       0x01c1fcb5u /* exclusion_model_accesor::set_item_inhibit (Thumb) */
#define G4OPTICS_MODEL_KEY_PANEL_BRIGHT_WIFI_LOW  0x02c1u     /* display_panel_brightness_low_for_wifi_remote_movie_ee */
#define G4OPTICS_MODEL_KEY_PANEL_BRIGHT_UPPER_LIM 0x037fu     /* display_panel_brightness_upper_limit */
#define G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MODE    0x0680u     /* setting_monitor_brightness_mode (1=Manual, 2=Sunny) */
#define G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MANUAL  0x0740u     /* setting_monitor_brightness_manual (0..4 = -2..+2) */
#define G4OPTICS_APPFW_BRIGHT_WIFI_LOW_ACT_OFF    0x074329f4u /* 0x02c1 active slot */
#define G4OPTICS_APPFW_BRIGHT_UPPER_LIM_ACT_OFF   0x07433b94u /* 0x037f active slot */
#define G4OPTICS_APPFW_BRIGHT_MODE_ACT_OFF        0x07437884u /* 0x0680 active slot */
#define G4OPTICS_APPFW_BRIGHT_MODE_USER_OFF       0x07437888u /* 0x0680 user slot */
#define G4OPTICS_APPFW_BRIGHT_MANUAL_ACT_OFF      0x07438b94u /* 0x0740 active slot */
#define G4OPTICS_APPFW_BRIGHT_MANUAL_USER_OFF     0x07438b98u /* 0x0740 user slot */
#define G4OPTICS_APPFW_ISO_LIMIT_ARR_OFF          0x07435fc5u /* limit flags indexed by ISO enum */
#define G4OPTICS_APPFW_ISO_INH_ARR_OFF            0x07435f8du /* per-ISO enum 运行时禁用数组 (0=允许, 1=禁能) */
#define G4OPTICS_APPFW_PP_MODE_OFF                0x074363f8u /* 图片配置 PP 开关 (0=关) */
#define G4OPTICS_APPFW_APP_MODE_OFF               0x0742cc60u /* 2=拍照, 3=视频 */
#define G4OPTICS_APPFW_SHOOT_FAMILY_OFF           0x0743bf88u /* 0=拍照, 1=视频 */
#define G4OPTICS_APPFW_MOVIE_FORMAT_OFF           0x074346d8u /* 录像文件格式 (7=XAVC S 4K QFHD) */
#define G4OPTICS_APPFW_QFHD_LCD_CAP_OFF           0x0744096cu /* 4K QFHD LCD 上限对 (<=4 -> 5 NOLIMIT) */
#define G4OPTICS_APPFW_SEQ_BRIGHTNESS_PRE_INS_OFF 0x02ad0a12u /* sequence_set_monitor_brightness pre: ldrb.w r3,[r0,#0x104] */
#define G4OPTICS_APPFW_SEQ_BRIGHTNESS_RUN_OFF     0x02ad6774u /* sequence_set_monitor_brightness::run (VDF+UPM PWM) */
#define G4OPTICS_APPFW_SET_LCD_BRIGHTNESS_IPC_OFF 0x02b256ecu /* set_lcd_brightness_ipc (VDF 0x2001/0x0102) */
#define G4OPTICS_QFHD_LCD_NOLIMIT                 5u          /* PANEL_BRIGHTNESS_UPPER_LIMIT_FOR_QFHD_NOLIMIT */

#define G4OPTICS_APPFW_MYDIAL_TBL_OFF             0x02ddaf7cu /* 我的转盘分配矩阵表 */
#define G4OPTICS_APPFW_KEYDIAL_TBL_OFF            0x02deb890u /* 自定键/拨轮分配矩阵表 */
#define G4OPTICS_APPFW_DIAL_TYPE2_OFF             0x02ceba50u /* 拨轮配置槽 (2 -> 3) */
#define G4OPTICS_APPFW_TAB_TITLE_GUARD_OFF        0x01958984u /* 页签标题空指针防线 */

/* 四代 libMWF.so 核心函数偏移（参考） */
#define G4OPTICS_G4_MWF_ACQUIRE_PROC    0x0002c4adu /* MWF::RsrcAcsr::Acquire (+1 Thumb) */
#define G4OPTICS_G4_MWF_RELEASE_PROC    0x0002c2f1u /* MWF::RsrcAcsr::Release (+1 Thumb) */
#define G4OPTICS_G4_MWF_SUB_ACQUIRE     0x0002c830u /* MWF::RsrcAcsr::SubAcquireRsrcMgr */

/* ========================================================================= */
/* 2. 数据结构定义                                                           */
/* ========================================================================= */

/**
 * @brief 四代协处理器镜头握手包结构体（40 字节头 / 16 字节定长握手帧）
 */
typedef struct __attribute__((packed)) {
    uint32_t cmd_id;        /* 0x20000001: G4OPTICS_LENS_CMD_INIT */
    uint32_t magic_cookie;  /* 0x87654321: G4OPTICS_LENS_MAGIC_COOKIE */
    uint32_t sub_cmd;       /* 0x00000006: G4OPTICS_LENS_SUB_CMD_CHANNEL */
    uint32_t buf_size;      /* 0x00002000: 8192 字节缓冲区 */
} g4optics_lens_handshake_pkt_t;

/**
 * @brief 10 字节 E 卡口光学 ROM 标准参数（跨代严格对齐）
 */
typedef struct __attribute__((packed)) {
    uint16_t lens_id;         /* 镜头型号标识 (例如 0x0032 = E PZ 16-50mm F3.5-5.6 OSS) */
    uint16_t min_focal_len;   /* 最小焦距 (mm * 10, 如 160 = 16.0mm) */
    uint16_t max_focal_len;   /* 最大焦距 (mm * 10, 如 500 = 50.0mm) */
    uint16_t open_aperture;   /* 全开光圈 F 值 (F-number * 100, 如 350 = F3.5, 140 = F1.4) */
    uint16_t min_aperture;    /* 最小光圈 F 值 (F-number * 100, 如 2200 = F22.0, 1600 = F16) */
} g4optics_lens_rom_param_t;

/**
 * @brief 四代协处理器返回的挂载镜头完整响应包
 */
typedef struct __attribute__((packed)) {
    uint32_t msg_len;         /* 报文长度 (通常为 0x1ff0) */
    uint32_t seq_id;          /* 消息流水序列号 */
    uint32_t cmd_id;          /* 响应命令字 (0x00000001) */
    uint32_t status_flags;    /* 状态掩码 (0 为成功) */
    uint8_t  mount_state;     /* 物理卡紧状态 (1: 已挂载并锁紧, 0: 未卡紧) */
    uint8_t  lens_type;       /* 镜头类别 (1: E-Mount 原生电子触点镜头, 2: 机械转接环) */
    uint8_t  af_support;      /* 对焦能力 (1: 支持相位对焦 PDAF, 0: 仅反差/无) */
    uint8_t  iris_support;    /* 光圈能力 (1: 支持电子光圈马达控制, 0: 无) */
    g4optics_lens_rom_param_t rom; /* 10 字节光学参数 */
    uint8_t  reserved[6];     /* 协议预留字段 */
} g4optics_lens_info_resp_t;

/**
 * @brief 五代 ASTRA NID_LENS_INFORMATION 事件广播参数载荷
 */
typedef struct __attribute__((packed)) {
    uint32_t nid;             /* 0x00df0100: G4OPTICS_NID_LENS_INFORMATION */
    uint32_t payload_len;     /* 载荷长度 (sizeof(g4optics_nid_lens_payload_t)) */
    uint8_t  mount_state;     /* 1: 卡紧 */
    uint8_t  lens_type;       /* 1: 原生 E 卡口 */
    uint8_t  af_capable;      /* 1: 相位对焦引脚使能 */
    uint8_t  iris_capable;    /* 1: 电子光圈使能 */
    uint16_t cur_focal_len;   /* 当前焦距 (mm * 10) */
    uint16_t cur_f_number;    /* 当前光圈 F 值 (F-number * 100, 如 350 = F3.5) */
    g4optics_lens_rom_param_t rom; /* 10 字节基础 ROM */
} g4optics_nid_lens_payload_t;

/* ========================================================================= */
/* 3. 内部状态变量与函数指针                                                 */
/* ========================================================================= */

/* 原生 MWF::RsrcAcsr::Acquire 函数签名:
 * int Acquire(MWF::RsrcAcsr *this, MWF::ObjMsg *p_msg, MWF::RsrcAcsr::AcqAct_t act, bool wait);
 */
typedef int (*g4optics_mwf_acquire_fn)(void *this_ptr, void *p_msg, int act, bool wait);

/* 原生 MWF::RsrcAcsr::Release 函数签名:
 * int Release(MWF::RsrcAcsr *this);
 */
typedef int (*g4optics_mwf_release_fn)(void *this_ptr);
typedef void (*g4optics_excl_set_active_fn)(void *this_ptr, uint32_t model_key, uint32_t new_val, uint32_t notify_flag, uintptr_t arg4);
typedef void (*g4optics_excl_set_val_inh_fn)(void *this_ptr, uint32_t model_key, uint32_t enum_val, uint32_t reason);
typedef void (*g4optics_excl_set_item_inh_fn)(void *this_ptr, uint32_t model_key, uint32_t inhibit_code);

static g4optics_mwf_acquire_fn g4optics_real_mwf_acquire = NULL;
static g4optics_mwf_release_fn g4optics_real_mwf_release = NULL;
static g4optics_excl_set_active_fn g4optics_real_excl_set_active_0 = NULL;
static g4optics_excl_set_active_fn g4optics_real_excl_set_active_1 = NULL;
static g4optics_excl_set_val_inh_fn g4optics_real_excl_set_val_inh = NULL;
static g4optics_excl_set_item_inh_fn g4optics_real_excl_set_item_inh = NULL;
static volatile uint32_t g4optics_excl_iso_log_cnt = 0u;
static volatile uint32_t g4optics_excl_bright_log_cnt = 0u;
static uintptr_t g4optics_saved_app_base = 0;
static uintptr_t g4optics_saved_mwf_base = 0;
static int g4optics_intercept_count_lens = 0;
static int g4optics_intercept_count_remote = 0;
static int g4optics_intercept_release_count_lens = 0;
static int g4optics_intercept_release_count_remote = 0;
static volatile int g4optics_unlock_emount_enabled = 1;
static uint32_t g4optics_still_iso_max_shadow  = G4OPTICS_ISO_ENUM_32000;
static uint32_t g4optics_normal_iso_min_shadow = G4OPTICS_ISO_ENUM_100;
static uint32_t g4optics_normal_iso_max_shadow = G4OPTICS_ISO_ENUM_32000;
static uint32_t g4optics_iso_limit_max_shadow  = G4OPTICS_ISO_ENUM_32000;
static volatile uint32_t g4optics_still_iso_max_log_cnt = 0u;
static volatile uint32_t g4optics_iso_min_log_cnt = 0u;
static volatile uint32_t g4optics_iso_max_log_cnt = 0u;
static volatile uint32_t g4optics_iso_max_other_log_cnt = 0u;
static volatile uint32_t g4optics_iso_limit_log_cnt = 0u;

/* 默认合规 E 卡口标准镜头参数（Sony E PZ 16-50mm F3.5-5.6 OSS，SEL1650 标准套头标定数据） */
static const g4optics_lens_rom_param_t g4optics_default_sel1650_rom = {
    .lens_id       = 0x0032u, /* SEL1650 官方固件型号 ID */
    .min_focal_len = 160u,    /* 16.0 mm */
    .max_focal_len = 500u,    /* 50.0 mm */
    .open_aperture = 350u,    /* F3.5 (广角端最大光圈) */
    .min_aperture  = 2200u    /* F22.0 (最小光圈) */
};

/* 当前活跃的镜头信息缓存 */
static g4optics_lens_info_resp_t g4optics_active_lens_info = {
    .msg_len      = sizeof(g4optics_lens_info_resp_t),
    .seq_id       = 1u,
    .cmd_id       = G4OPTICS_LENS_CMD_GET_INFO,
    .status_flags = 0u,
    .mount_state  = 1u, /* 默认视为已卡紧 */
    .lens_type    = 1u, /* 原生 E-mount */
    .af_support   = 1u, /* 支持相位对焦 PDAF */
    .iris_support = 1u, /* 支持电传光圈 */
    .rom = {
        .lens_id       = 0x0032u,
        .min_focal_len = 160u,
        .max_focal_len = 500u,
        .open_aperture = 350u,
        .min_aperture  = 2200u
    },
    .reserved = {0}
};

/* ========================================================================= */
/* 4. 辅助工具与内存操作函数（已复用宿主 logf_ 与 hook_got_slot）            */
/* ========================================================================= */

/* ========================================================================= */
/* 5. 镜头参数查询与五代事件广播实现                                         */
/* ========================================================================= */

/**
 * @brief 向四代协处理器驱动或原生 libInfraLensCommunicator 探测真实镜头参数
 */
static inline void g4optics_query_g4_lens_communicator(void)
{
    /* 尝试在当前宿主进程中定位四代 LensCommunicator 导出符号 */
    typedef int (*g4_get_lens_info_fn)(g4optics_lens_info_resp_t *info);
    g4_get_lens_info_fn get_info_func = (g4_get_lens_info_fn)dlsym(RTLD_DEFAULT, "_ZN16LensCommunicator18GetMountedLensInfoEP18MountedLensRomInfo");

    if (!get_info_func) {
        get_info_func = (g4_get_lens_info_fn)dlsym(RTLD_DEFAULT, "LensCommunicator_GetMountedLensInfo");
    }

    if (get_info_func) {
        g4optics_lens_info_resp_t tmp_resp;
        memset(&tmp_resp, 0, sizeof(tmp_resp));
        int ret = get_info_func(&tmp_resp);
        if (ret == 0 && tmp_resp.mount_state == 1 && tmp_resp.rom.open_aperture > 0) {
            memcpy(&g4optics_active_lens_info, &tmp_resp, sizeof(g4optics_lens_info_resp_t));
            g4optics_log("[G4OPTICS] 从四代 LensCommunicator 读取物理镜头成功: LensID=0x%04x, F%u.%u ~ F%u.%u",
                         g4optics_active_lens_info.rom.lens_id,
                         g4optics_active_lens_info.rom.open_aperture / 100,
                         (g4optics_active_lens_info.rom.open_aperture % 100) / 10,
                         g4optics_active_lens_info.rom.min_aperture / 100,
                         (g4optics_active_lens_info.rom.min_aperture % 100) / 10);
            return;
        }
    }

    /* 若未读取到真实物理镜头数据，保底装载标准 Sony 16-50mm OSS 标定参数 */
    g4optics_active_lens_info.mount_state  = 1u;
    g4optics_active_lens_info.lens_type    = 1u;
    g4optics_active_lens_info.af_support   = 1u;
    g4optics_active_lens_info.iris_support = 1u;
    g4optics_active_lens_info.rom          = g4optics_default_sel1650_rom;

    g4optics_log("[G4OPTICS] 未检测到物理镜头通信回执，装载默认 SEL1650 安全标定数据 (LensID=0x0032, F3.5~F22)");
}

/* ========================================================================= */
/* 6. MWF::RsrcAcsr::Acquire 与 Release 拦截与安全放行钩子                  */
/* ========================================================================= */

/**
 * @brief MWF::RsrcAcsr::Release 替换函数
 *
 * 核心逻辑：
 * 1. 检查 this_ptr + 4 处的 acsr_id。
 * 2. 对于 acsr_id 为 48（镜头/热靴）或 400（遥控板），优先透传给四代真实 libMWF::RsrcAcsr::Release；
 *    仅当真实调用返回 0x9004 (未就绪/未注册) 时兜底返回 0 (MWF_SUCCESS)。
 * 3. 其他资源 ID 直接穿透调用原版 Release 函数。
 */
static int g4optics_hook_release(void *this_ptr)
{
    if (this_ptr != NULL) {
        /* 读取 MWF::RsrcAcsr 对象偏移 +0x04 处的 acsr_id */
        uint32_t acsr_id = *(uint32_t *)((uintptr_t)this_ptr + 4);

        if (acsr_id == G4OPTICS_ACSR_ID_LENS || acsr_id == G4OPTICS_ACSR_ID_REMOTE_BOARD) {
            int cnt = (acsr_id == G4OPTICS_ACSR_ID_LENS)
                ? __sync_add_and_fetch(&g4optics_intercept_release_count_lens, 1)
                : __sync_add_and_fetch(&g4optics_intercept_release_count_remote, 1);
            int real_rc = g4optics_real_mwf_release
                ? g4optics_real_mwf_release(this_ptr)
                : G4OPTICS_MWF_SUCCESS;

            if (real_rc == G4OPTICS_MWF_ERR_NOT_READY) {
                if (cnt <= 20 || (cnt % 100) == 0) {
                    g4optics_log("[G4OPTICS] 透传 acsr_id[%u] Release() 返回 0x9004 (未就绪) -> 兜底返回 0 [count=%d]",
                                 acsr_id, cnt);
                }
                return G4OPTICS_MWF_SUCCESS;
            }
            if (cnt <= 20 || (cnt % 100) == 0 || real_rc != 0) {
                g4optics_log("[G4OPTICS] 透传 acsr_id[%u] Release() -> real_rc=0x%x [count=%d]",
                             acsr_id, (unsigned)real_rc, cnt);
            }
            return real_rc;
        }
    }

    /* 非光学/遥控板资源，正常穿透调用底层原始 Release */
    if (g4optics_real_mwf_release) {
        return g4optics_real_mwf_release(this_ptr);
    }

    return G4OPTICS_MWF_SUCCESS;
}

/**
 * @brief MWF::RsrcAcsr::Acquire 替换函数
 *
 * 核心逻辑：
 * 1. 检查 this_ptr + 4 处的 acsr_id。
 * 2. 对于 acsr_id 为 48（镜头/热靴）或 400（遥控板），优先透传给四代真实 libMWF::RsrcAcsr::Acquire；
 *    不再阻塞触发 SEL1650 伪造广播或吞掉异步资源回调；仅当返回 0x9004 时兜底返回 0。
 * 3. 其他资源 ID 直接穿透调用原版 Acquire 函数。
 */
static int g4optics_hook_acquire(void *this_ptr, void *p_msg, int act, bool wait)
{
    if (this_ptr != NULL) {
        /* 读取 MWF::RsrcAcsr 对象偏移 +0x04 处的 acsr_id */
        uint32_t acsr_id = *(uint32_t *)((uintptr_t)this_ptr + 4);

        if (acsr_id == G4OPTICS_ACSR_ID_LENS || acsr_id == G4OPTICS_ACSR_ID_REMOTE_BOARD) {
            int cnt = (acsr_id == G4OPTICS_ACSR_ID_LENS)
                ? __sync_add_and_fetch(&g4optics_intercept_count_lens, 1)
                : __sync_add_and_fetch(&g4optics_intercept_count_remote, 1);
            int real_rc = g4optics_real_mwf_acquire
                ? g4optics_real_mwf_acquire(this_ptr, p_msg, act, wait)
                : G4OPTICS_MWF_SUCCESS;

            if (real_rc == G4OPTICS_MWF_ERR_NOT_READY) {
                if (cnt <= 20 || (cnt % 100) == 0) {
                    g4optics_log("[G4OPTICS] 透传 acsr_id[%u] Acquire(act=%d, wait=%d) 返回 0x9004 (未就绪) -> 兜底返回 0 [count=%d]",
                                 acsr_id, act, wait ? 1 : 0, cnt);
                }
                return G4OPTICS_MWF_SUCCESS;
            }
            if (cnt <= 20 || (cnt % 100) == 0 || real_rc != 0) {
                g4optics_log("[G4OPTICS] 透传 acsr_id[%u] Acquire(act=%d, wait=%d) -> real_rc=0x%x [count=%d]",
                             acsr_id, act, wait ? 1 : 0, (unsigned)real_rc, cnt);
            }
            return real_rc;
        }
    }

    /* 非光学/遥控板资源，正常穿透调用底层原始 Acquire */
    if (g4optics_real_mwf_acquire) {
        return g4optics_real_mwf_acquire(this_ptr, p_msg, act, wait);
    }

    return G4OPTICS_MWF_SUCCESS;
}

/* ========================================================================= */
/* 7. 模块公共初始化入口函数                                                 */
/* ========================================================================= */

/* ========================================================================= */
/* 7. E 卡口微单白名单能力定点解锁 (PRM 0x0bd 物理快门类型 + PRM 0x235 镜头卡口) */
/* ========================================================================= */

static inline void g4optics_set_unlock_emount(int enable)
{
    __atomic_store_n(&g4optics_unlock_emount_enabled, enable ? 1 : 0, __ATOMIC_RELEASE);
}

static uint32_t g4optics_hook_prm_still_shutter_type(void)
{
    return __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) ? 1u : 0u;
}

static uint32_t g4optics_hook_fm_lens_mount(void)
{
    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE)) {
        return 1u;
    }
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base) {
        return 0u;
    }
    uint32_t idx = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_MODEL_INDEX_OFF);
    if (idx >= 11u) {
        return 0u;
    }
    const uint32_t *tbl = (const uint32_t *)(app_base + G4OPTICS_APPFW_FM_LENS_MOUNT_TBL_OFF);
    return tbl[idx];
}

static inline uint32_t g4optics_resolve_fm_dial_type_for_caller(uintptr_t caller_va)
{
    uintptr_t app_base = g4optics_saved_app_base;
    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) != 0) {
        if (app_base != 0u &&
            (caller_va == app_base + G4OPTICS_APPFW_FM_DIAL_EXP_MODE_RET1 ||
             caller_va == app_base + G4OPTICS_APPFW_FM_DIAL_EXP_MODE_RET2)) {
            return 3u;
        }
        return 2u;
    }
    if (!app_base) {
        return 1u;
    }
    uint32_t idx = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_MODEL_INDEX_OFF);
    if (idx >= 11u) {
        return 1u;
    }
    const uint32_t *tbl = (const uint32_t *)(app_base + G4OPTICS_APPFW_FM_DIAL_TYPE_TBL_OFF);
    return tbl[idx];
}

static uint32_t g4optics_hook_fm_dial_type(void)
{
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    return g4optics_resolve_fm_dial_type_for_caller(lr);
}

static inline uint32_t *g4optics_resolve_still_iso_max_slot(uint32_t *real_slot, uintptr_t caller_va)
{
    if (real_slot == NULL) {
        return &g4optics_still_iso_max_shadow;
    }
    uintptr_t app_base = g4optics_saved_app_base;
    if (app_base != 0u && caller_va == app_base + G4OPTICS_APPFW_STILL_ISO_MAX_WRITER_RET) {
        return real_slot;
    }
    uint32_t cur = *(const volatile uint32_t *)real_slot;
    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) != 0 &&
        cur == G4OPTICS_ISO_ENUM_12800) {
        __atomic_store_n(&g4optics_still_iso_max_shadow, G4OPTICS_ISO_ENUM_32000, __ATOMIC_RELEASE);
        uint32_t cnt = __sync_add_and_fetch(&g4optics_still_iso_max_log_cnt, 1u);
        if (cnt <= 10u) {
            g4optics_log("G4OPTICS_STILL_ISO_MAX: still_iso_max 0x%x -> 0x%x (#%u)",
                         cur, G4OPTICS_ISO_ENUM_32000, cnt);
        }
        return &g4optics_still_iso_max_shadow;
    }
    return real_slot;
}

/* Saved common, still and movie ceilings/floors override the donor default. */
static uint32_t g4optics_saved_limit_mask;
static uint32_t g4optics_saved_floor_mask;

/* 0x29 is ISO 409600. Explicit limits above 51200 do not constrain this sensor.
 * For lower limits (0x02cf0b63/67/6b), values <= ISO 125 (6, donor ZV-1M2 default floor)
 * do not represent an explicit user floor above ZV-E10 native ISO 100/50. */
static inline void g4optics_record_limit(uint32_t id, uint8_t value)
{
    uint32_t max_bit = id == 0x02cf0b61u ? 1u : id == 0x02cf0b65u ? 2u :
                       id == 0x02cf0b69u ? 4u : 0u;
    if (max_bit) {
        if (value > G4OPTICS_ISO_ENUM_51200 && value <= 0x29u)
            __atomic_fetch_and(&g4optics_saved_limit_mask, ~max_bit, __ATOMIC_RELEASE);
        else
            __atomic_fetch_or(&g4optics_saved_limit_mask, max_bit, __ATOMIC_RELEASE);
        return;
    }
    uint32_t min_bit = id == 0x02cf0b63u ? 1u : id == 0x02cf0b67u ? 2u :
                       id == 0x02cf0b6bu ? 4u : 0u;
    if (!min_bit) return;
    if (value <= G4OPTICS_ISO_ENUM_125)
        __atomic_fetch_and(&g4optics_saved_floor_mask, ~min_bit, __ATOMIC_RELEASE);
    else
        __atomic_fetch_or(&g4optics_saved_floor_mask, min_bit, __ATOMIC_RELEASE);
}

static inline int g4optics_has_user_ceiling(uintptr_t base)
{
    uint32_t mask = __atomic_load_n(&g4optics_saved_limit_mask, __ATOMIC_ACQUIRE);
    if (!base || !mask) return 0;
    uint32_t mode = *(const volatile uint32_t *)(base + 0x0743c498u);
    return (mask & (mode <= 11u ? 3u : 5u)) != 0;
}

static inline int g4optics_has_user_floor(uintptr_t base)
{
    uint32_t mask = __atomic_load_n(&g4optics_saved_floor_mask, __ATOMIC_ACQUIRE);
    if (!base || !mask) return 0;
    uint32_t mode = *(const volatile uint32_t *)(base + 0x0743c498u);
    return (mask & (mode <= 11u ? 3u : 5u)) != 0;
}

static inline uint32_t g4optics_effective_min(uint32_t value, uint32_t family, uint32_t shoot_mode, int saved)
{
    if (!saved && value == G4OPTICS_ISO_ENUM_125) {
        if (family == 0u && shoot_mode >= 1u && shoot_mode <= 4u) return G4OPTICS_ISO_ENUM_50;
        return G4OPTICS_ISO_ENUM_100;
    }
    return value;
}

/* f66 is the expanded range, separate from normal ISO and user limits.
 * Use a read shadow only, so switching into movie never retains ISO 50. */
static uint32_t g4optics_iso50_shadow = 2u;
static inline int g4optics_offer_iso50(uint32_t mode, uint32_t minimum)
{
    return mode >= 1u && mode <= 4u && (minimum == 4u || minimum == 5u);
}

static uint32_t *g4optics_hook_expand_iso_min(void)
{
    uintptr_t base = g4optics_saved_app_base;
    if (!base) return &g4optics_iso50_shadow;
    uint32_t *slot = (uint32_t *)(base + 0x07460b80u);
    uintptr_t caller = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    if (caller != base + 0x023a025eu && __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) &&
        g4optics_offer_iso50(*(const volatile uint32_t *)(base + 0x0743c498u),
                             *(const volatile uint32_t *)slot))
        return &g4optics_iso50_shadow;
    return slot;
}

static inline void g4optics_promote_iso_ceiling(uint32_t *slot)
{
    uint32_t expected = G4OPTICS_ISO_ENUM_12800;
    (void)__atomic_compare_exchange_n(slot, &expected, G4OPTICS_ISO_ENUM_32000,
                                      0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static inline void g4optics_promote_iso_floor(uint32_t *slot)
{
    uint32_t expected = G4OPTICS_ISO_ENUM_125;
    (void)__atomic_compare_exchange_n(slot, &expected, G4OPTICS_ISO_ENUM_100,
                                      0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static inline uint32_t *g4optics_resolve_normal_iso_min_slot(uint32_t *real_slot, uintptr_t caller_va)
{
    if (real_slot == NULL) {
        return &g4optics_normal_iso_min_shadow;
    }
    uintptr_t app_base = g4optics_saved_app_base;
    if (app_base != 0u && caller_va == app_base + G4OPTICS_APPFW_NORMAL_ISO_MIN_WRITER_RET) {
        return real_slot;
    }
    if (app_base != 0u &&
        real_slot == (uint32_t *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MIN_BSS_OFF) &&
        *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_PP_MODE_OFF) != 0u) {
        return real_slot;
    }
    uint32_t cur = *(const volatile uint32_t *)real_slot;
    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) != 0 &&
        cur == G4OPTICS_ISO_ENUM_125) {
        __atomic_store_n(&g4optics_normal_iso_min_shadow, G4OPTICS_ISO_ENUM_100, __ATOMIC_RELEASE);
        uint32_t cnt = __sync_add_and_fetch(&g4optics_iso_min_log_cnt, 1u);
        if (cnt <= 10u) {
            g4optics_log("G4OPTICS_ISO_MIN: normal_iso_min 0x%x -> 0x%x (#%u)",
                         cur, G4OPTICS_ISO_ENUM_100, cnt);
        }
        return &g4optics_normal_iso_min_shadow;
    }
    return real_slot;
}

static uint32_t *g4optics_hook_normal_iso_range_min(void)
{
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base) {
        return &g4optics_normal_iso_min_shadow;
    }
    uint32_t *real_slot = (uint32_t *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MIN_BSS_OFF);
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uint32_t *ret = g4optics_resolve_normal_iso_min_slot(real_slot, lr);
    if (ret == &g4optics_normal_iso_min_shadow) {
        g4optics_promote_iso_floor(real_slot);
        g4optics_promote_iso_floor((uint32_t *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MIN2_BSS_OFF));
    }
    return ret;
}

static uint32_t *g4optics_hook_still_iso_range_max(void)
{
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base) {
        return &g4optics_still_iso_max_shadow;
    }
    uint32_t *real_slot = (uint32_t *)(app_base + G4OPTICS_APPFW_STILL_ISO_MAX_BSS_OFF);
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uint32_t *ret = g4optics_resolve_still_iso_max_slot(real_slot, lr);
    if (ret == &g4optics_still_iso_max_shadow) {
        g4optics_promote_iso_ceiling(real_slot);
        if (!g4optics_has_user_ceiling(app_base))
            g4optics_promote_iso_ceiling((uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF));
    }
    return ret;
}

static inline uint32_t *g4optics_resolve_normal_iso_max_slot(uint32_t *real_slot, uintptr_t caller_va)
{
    if (real_slot == NULL) {
        return &g4optics_normal_iso_max_shadow;
    }
    uintptr_t app_base = g4optics_saved_app_base;
    if (app_base != 0u && caller_va == app_base + G4OPTICS_APPFW_NORMAL_ISO_MAX_WRITER_RET) {
        return real_slot;
    }
    uint32_t cur = *(const volatile uint32_t *)real_slot;
    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) != 0 &&
        cur == G4OPTICS_ISO_ENUM_12800) {
        __atomic_store_n(&g4optics_normal_iso_max_shadow, G4OPTICS_ISO_ENUM_32000, __ATOMIC_RELEASE);
        uint32_t cnt = __sync_add_and_fetch(&g4optics_iso_max_log_cnt, 1u);
        if (cnt <= 10u) {
            uint32_t lim = (app_base != 0u &&
                            real_slot == (uint32_t *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MAX_BSS_OFF))
                ? *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF)
                : 0u;
            g4optics_log("G4OPTICS_ISO_MAX: normal_iso_max 0x%x -> 0x%x (iso_limit_max=0x%x, #%u)",
                         cur, G4OPTICS_ISO_ENUM_32000, lim, cnt);
        }
        return &g4optics_normal_iso_max_shadow;
    } else if (cur != 0u) {
        uint32_t cnt = __sync_add_and_fetch(&g4optics_iso_max_other_log_cnt, 1u);
        if (cnt <= 5u) {
            g4optics_log("G4OPTICS_ISO_MAX: passthrough normal_iso_max=0x%x (#%u)", cur, cnt);
        }
    }
    return real_slot;
}

static uint32_t *g4optics_hook_normal_iso_range_max(void)
{
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base) {
        return &g4optics_normal_iso_max_shadow;
    }
    uint32_t *real_slot = (uint32_t *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MAX_BSS_OFF);
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uint32_t *ret = g4optics_resolve_normal_iso_max_slot(real_slot, lr);
    if (ret == &g4optics_normal_iso_max_shadow) {
        g4optics_promote_iso_ceiling(real_slot);
        if (!g4optics_has_user_ceiling(app_base))
            g4optics_promote_iso_ceiling((uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF));
    }
    return ret;
}

static inline int g4optics_iso_bounds_are_promoted(const uint32_t *iso_block, uint32_t family);
static inline int g4optics_sync_iso_bounds_block(uint32_t *iso_block, uint32_t family);
static uint32_t g4optics_still_limit_shadow = G4OPTICS_ISO_ENUM_51200;

static inline uint32_t *g4optics_resolve_iso_limit_max_slot(uint32_t *real_slot, uintptr_t caller_va)
{
    if (real_slot == NULL) {
        return &g4optics_iso_limit_max_shadow;
    }
    uintptr_t app_base = g4optics_saved_app_base;
    if (g4optics_has_user_ceiling(app_base) || (app_base != 0u && caller_va == app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_WRITER_RET)) {
        return real_slot;
    }
    uint32_t cur = *(const volatile uint32_t *)real_slot;
    /* Keep the reader in sync with the extended still range used by PID 4032.
     * Never store this still-only ceiling in the shared movie limit slot. */
    if (app_base && real_slot == (uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF) &&
        (cur == G4OPTICS_ISO_ENUM_12800 || cur == G4OPTICS_ISO_ENUM_32000) &&
        __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) &&
        *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_APP_MODE_OFF) == 2u &&
        *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_SHOOT_FAMILY_OFF) == 0u &&
        *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_PP_MODE_OFF) == 0u &&
        g4optics_iso_bounds_are_promoted((const uint32_t *)(app_base + G4OPTICS_APPFW_STILL_ISO_MAX_BSS_OFF), 0u)) {
        __atomic_store_n(&g4optics_still_limit_shadow, G4OPTICS_ISO_ENUM_51200, __ATOMIC_RELEASE);
        return &g4optics_still_limit_shadow;
    }
    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) != 0 &&
        cur == G4OPTICS_ISO_ENUM_12800) {
        __atomic_store_n(&g4optics_iso_limit_max_shadow, G4OPTICS_ISO_ENUM_32000, __ATOMIC_RELEASE);
        uint32_t cnt = __sync_add_and_fetch(&g4optics_iso_limit_log_cnt, 1u);
        if (cnt <= 10u) {
            g4optics_log("G4OPTICS_ISO_LIMIT_MAX: iso_limit_max 0x%x -> 0x%x (#%u)",
                         cur, G4OPTICS_ISO_ENUM_32000, cnt);
        }
        return &g4optics_iso_limit_max_shadow;
    }
    return real_slot;
}

static uint32_t *g4optics_hook_iso_limit_max(void)
{
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base) {
        return &g4optics_iso_limit_max_shadow;
    }
    uint32_t *real_slot = (uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF);
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    uint32_t *ret = g4optics_resolve_iso_limit_max_slot(real_slot, lr);
    if (ret == &g4optics_iso_limit_max_shadow && lr != app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_WRITER_RET) {
        g4optics_promote_iso_ceiling(real_slot);
    }
    return ret;
}

/* Read-only shadow for independent ISO range lower limit (0x07481b00 / 0x01f519c4).
 * Applies only to verified ISO menu readers (0x011e79e8..0x0124bc20 via veneer 0x011dbba0),
 * never mutates real_slot or saved BKIDs, and preserves any explicit user floor. */
static uint32_t g4optics_iso_limit_min_shadow = G4OPTICS_ISO_ENUM_100;
static volatile uint32_t g4optics_iso_limit_min_log_cnt = 0u;

static inline int g4optics_iso_bounds_are_promoted(const uint32_t *iso_block, uint32_t family);
static inline int g4optics_sync_iso_bounds_block(uint32_t *iso_block, uint32_t family);

static inline uint32_t *g4optics_resolve_iso_limit_min_slot(uint32_t *real_slot, uintptr_t caller_va)
{
    if (real_slot == NULL) {
        return &g4optics_iso_limit_min_shadow;
    }
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base || real_slot != (uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MIN_BSS_OFF)) {
        return real_slot;
    }
    if (caller_va == app_base + G4OPTICS_APPFW_ISO_LIMIT_MIN_WRITER_RET ||
        caller_va == app_base + G4OPTICS_APPFW_ISO_LIMIT_MIN_REG1_RET ||
        caller_va == app_base + G4OPTICS_APPFW_ISO_LIMIT_MIN_REG2_RET ||
        caller_va < app_base + G4OPTICS_APPFW_ISO_MENU_READER_LO ||
        caller_va > app_base + G4OPTICS_APPFW_ISO_MENU_READER_HI) {
        return real_slot;
    }
    if (g4optics_has_user_floor(app_base) ||
        !__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE)) {
        return real_slot;
    }
    uint32_t cur = *(const volatile uint32_t *)real_slot;
    if (cur != G4OPTICS_ISO_ENUM_125) {
        return real_slot;
    }
    uint32_t app_mode = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_APP_MODE_OFF);
    uint32_t fam = app_mode - 2u;
    uint32_t shoot_fam = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_SHOOT_FAMILY_OFF);
    uint32_t pp = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_PP_MODE_OFF);
    if (fam > 1u || fam != shoot_fam || pp != 0u) {
        return real_slot;
    }
    uint32_t *iso_block = (uint32_t *)(app_base + G4OPTICS_APPFW_STILL_ISO_MAX_BSS_OFF);
    if (!g4optics_iso_bounds_are_promoted(iso_block, fam)) {
        (void)g4optics_sync_iso_bounds_block(iso_block, fam);
    }
    if (!g4optics_iso_bounds_are_promoted(iso_block, fam)) {
        return real_slot;
    }
    uint32_t mode = *(const volatile uint32_t *)(app_base + 0x0743c498u);
    uint32_t eff = g4optics_effective_min(cur, fam, mode, 0);
    if (eff == cur) {
        return real_slot;
    }
    __atomic_store_n(&g4optics_iso_limit_min_shadow, eff, __ATOMIC_RELEASE);
    uint32_t cnt = __sync_add_and_fetch(&g4optics_iso_limit_min_log_cnt, 1u);
    if (cnt <= 10u) {
        g4optics_log("G4OPTICS_ISO_LIMIT_MIN: iso_limit_min 0x%x -> 0x%x (fam=%u mode=%u #%u)",
                     cur, eff, fam, mode, cnt);
    }
    return &g4optics_iso_limit_min_shadow;
}

static uint32_t *g4optics_hook_iso_limit_min(void)
{
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base) {
        return &g4optics_iso_limit_min_shadow;
    }
    uint32_t *real_slot = (uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MIN_BSS_OFF);
    uintptr_t lr = (uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1u;
    return g4optics_resolve_iso_limit_min_slot(real_slot, lr);
}

/* 校验 0x07460aa0 ISO 能力块是否已升级至 ZV-E10 原生区间:
 *   拍照 (family=0): 普通 100(5)..32000(0x1e), 扩展 50(2)..51200(0x20)
 *   视频 (family=1): 普通 100(5)..32000(0x1e), 扩展 100(5)..32000(0x1e)
 */
static inline int g4optics_iso_bounds_are_promoted(const uint32_t *iso_block, uint32_t family)
{
    if (iso_block == NULL || family > 1u) {
        return 0;
    }
    uint32_t want_ext_min = (family == 0u) ? G4OPTICS_ISO_ENUM_50 : G4OPTICS_ISO_ENUM_100;
    uint32_t want_ext_max = (family == 0u) ? G4OPTICS_ISO_ENUM_51200 : G4OPTICS_ISO_ENUM_32000;
    return (iso_block[0] == iso_block[1] && iso_block[14] == iso_block[15] &&
            iso_block[56] == iso_block[57] && iso_block[70] == iso_block[71] &&
            iso_block[0] == G4OPTICS_ISO_ENUM_32000 &&
            iso_block[14] == G4OPTICS_ISO_ENUM_100 &&
            iso_block[56] == want_ext_min &&
            iso_block[70] == want_ext_max) ? 1 : 0;
}

static inline int g4optics_is_nonpp_norm_max_enum(uint32_t v)
{
    return (v == G4OPTICS_ISO_ENUM_12800 || v == G4OPTICS_ISO_ENUM_32000) ? 1 : 0;
}

static inline int g4optics_is_nonpp_norm_min_enum(uint32_t v)
{
    return (v == G4OPTICS_ISO_ENUM_100 || v == G4OPTICS_ISO_ENUM_125) ? 1 : 0;
}

static inline int g4optics_is_nonpp_ext_min_enum(uint32_t v)
{
    return (v == G4OPTICS_ISO_ENUM_50 || v == G4OPTICS_ISO_ENUM_80 ||
            v == G4OPTICS_ISO_ENUM_100 || v == G4OPTICS_ISO_ENUM_125) ? 1 : 0;
}

static inline int g4optics_is_nonpp_ext_max_enum(uint32_t v)
{
    return (v == G4OPTICS_ISO_ENUM_12800 || v == G4OPTICS_ISO_ENUM_32000 ||
            v == G4OPTICS_ISO_ENUM_51200) ? 1 : 0;
}

static inline int g4optics_sync_iso_bounds_block(uint32_t *iso_block, uint32_t family)
{
    if (iso_block == NULL || family > 1u) {
        return 0;
    }
    if (g4optics_iso_bounds_are_promoted(iso_block, family)) {
        return 0;
    }
    /* 拍照<->视频切换或 getter 局部提升后，各槽对可能处于 ZV-1M2 原厂值或上一模式的已提升值
     * (如 30/30 5/5 5/6 30/30 或 30/30 5/5 4/4 30/30)；仅当 4 组上下界均属于非 PP 标准区间
     * (绝不触碰 0 或 S-Log/PP >=13 下限) 时统一归正到当前 family 原生区间。 */
    if (iso_block[14] != iso_block[15] ||
        !g4optics_is_nonpp_norm_max_enum(iso_block[0]) ||
        !g4optics_is_nonpp_norm_max_enum(iso_block[1]) ||
        !g4optics_is_nonpp_norm_min_enum(iso_block[14]) ||
        !g4optics_is_nonpp_norm_min_enum(iso_block[15]) ||
        !g4optics_is_nonpp_ext_min_enum(iso_block[56]) ||
        !g4optics_is_nonpp_ext_min_enum(iso_block[57]) ||
        !g4optics_is_nonpp_ext_max_enum(iso_block[70]) ||
        !g4optics_is_nonpp_ext_max_enum(iso_block[71])) {
        return 0;
    }
    uint32_t ext_max = (family == 0u) ? G4OPTICS_ISO_ENUM_51200 : G4OPTICS_ISO_ENUM_32000;
    uint32_t ext_min = (family == 0u) ? G4OPTICS_ISO_ENUM_50 : G4OPTICS_ISO_ENUM_100;
    iso_block[0]  = G4OPTICS_ISO_ENUM_32000;
    iso_block[1]  = G4OPTICS_ISO_ENUM_32000;
    iso_block[14] = G4OPTICS_ISO_ENUM_100;
    iso_block[15] = G4OPTICS_ISO_ENUM_100;
    iso_block[70] = ext_max;
    iso_block[71] = ext_max;
    iso_block[56] = ext_min;
    iso_block[57] = ext_min;
    return 1;
}

/* 清除 0x07435f8d 运行时 per-ISO 禁能位 (仅将 1 -> 0，不覆盖更高优先级的其他禁能码) */
static inline uint32_t g4optics_effective_max(uint32_t value, uint32_t family, int saved)
{
    if (!saved && (value == G4OPTICS_ISO_ENUM_12800 || value == G4OPTICS_ISO_ENUM_32000))
        return family == 0u ? G4OPTICS_ISO_ENUM_51200 : G4OPTICS_ISO_ENUM_32000;
    return value;
}

/* 拦截 exclusion::exclusion_manager -> model::exclusion_model_accesor::set_active_val:
 * ZV-1M2 编译态 HAITA 排他表将 setting_iso_sensitivity (0x0502) 活动值钳位回 12800 (26)
 * 或低感 125 (6)/80 (4)，导致 UI 列表虽可选 16000..51200 且用户槽位 (0x07435f84 / 0x02cf0332)
 * 已写入新值，但活动槽位 (0x07435f80) 与 PID 0x4032 立即跳回 12800。
 * 仅在 PP=Off、有效拍照/视频（含冷启动恢复阶段）、未触碰用户上限/下限且 limits[cand]==0 时
 * 放行 ZV-E10 原生 ISO 区间，不干扰 AUTO(0)/PP/场景模式等合法排他。 */
static inline uint32_t g4optics_resolve_excl_active_iso(
    uint32_t model_key, uint32_t new_val, uint32_t user_val,
    uint32_t app_mode, uint32_t shoot_fam, uint32_t shoot_mode, uint32_t pp_mode,
    uint32_t lim_max_raw, uint32_t lim_min_raw,
    int has_user_ceiling, int has_user_floor,
    const volatile uint8_t *limits, int unlock_emount)
{
    if (!unlock_emount || model_key != G4OPTICS_MODEL_KEY_ISO_SENSITIVITY || pp_mode != 0u) {
        return new_val;
    }
    if (shoot_fam > 1u || app_mode > 3u) {
        return new_val;
    }
    if (app_mode >= 2u && (app_mode - 2u) != shoot_fam) {
        return new_val;
    }
    if ((new_val == G4OPTICS_ISO_ENUM_12800 ||
         (shoot_fam == 0u && new_val == G4OPTICS_ISO_ENUM_32000)) &&
        user_val > new_val && user_val <= G4OPTICS_ISO_ENUM_51200) {
        uint32_t hard_max = (shoot_fam == 0u) ? G4OPTICS_ISO_ENUM_51200 : G4OPTICS_ISO_ENUM_32000;
        uint32_t eff_max = (lim_max_raw == 0u && !has_user_ceiling)
            ? hard_max
            : g4optics_effective_max(lim_max_raw, shoot_fam, has_user_ceiling);
        uint32_t allowed_max = (eff_max < hard_max) ? eff_max : hard_max;
        uint32_t cand = (user_val <= allowed_max) ? user_val : allowed_max;
        if (cand > new_val && (limits == NULL || limits[cand] == 0u)) {
            return cand;
        }
        return new_val;
    }
    if ((new_val == G4OPTICS_ISO_ENUM_125 ||
         (shoot_fam == 0u && new_val == G4OPTICS_ISO_ENUM_80)) &&
        user_val >= G4OPTICS_ISO_ENUM_50 && user_val < new_val) {
        uint32_t hard_min = (shoot_fam == 0u && shoot_mode >= 1u && shoot_mode <= 4u)
            ? G4OPTICS_ISO_ENUM_50 : G4OPTICS_ISO_ENUM_100;
        uint32_t eff_min = (lim_min_raw == 0u && !has_user_floor)
            ? hard_min
            : g4optics_effective_min(lim_min_raw, shoot_fam, shoot_mode, has_user_floor);
        uint32_t allowed_min = (eff_min > hard_min) ? eff_min : hard_min;
        uint32_t cand = (user_val >= allowed_min) ? user_val : allowed_min;
        if (cand < new_val && (limits == NULL || limits[cand] == 0u)) {
            return cand;
        }
    }
    return new_val;
}

static inline int g4optics_should_block_excl_brightness_inhibit(uint32_t model_key, int unlock_emount)
{
    if (!unlock_emount) {
        return 0;
    }
    return (model_key == G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MODE ||
            model_key == G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MANUAL) ? 1 : 0;
}

static inline uint32_t g4optics_resolve_excl_active_brightness(
    uint32_t model_key, uint32_t new_val,
    uint32_t user_mode, uint32_t user_manual, int unlock_emount)
{
    if (!unlock_emount) {
        return new_val;
    }
    if (model_key == G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MODE) {
        if (user_mode >= 1u && user_mode <= 2u && new_val != user_mode) {
            return user_mode;
        }
        return new_val;
    }
    if (model_key == G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MANUAL) {
        if (user_manual <= 4u && new_val < user_manual) {
            return user_manual;
        }
        return new_val;
    }
    if (model_key == G4OPTICS_MODEL_KEY_PANEL_BRIGHT_UPPER_LIM ||
        model_key == G4OPTICS_MODEL_KEY_PANEL_BRIGHT_WIFI_LOW) {
        return 0u;
    }
    return new_val;
}

static inline uint32_t g4optics_filter_excl_active_iso_runtime(uint32_t model_key, uint32_t new_val)
{
    uintptr_t app_base = g4optics_saved_app_base;
    if (!app_base) {
        return new_val;
    }
    int unlock = __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE);
    if (model_key == G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MODE ||
        model_key == G4OPTICS_MODEL_KEY_MONITOR_BRIGHT_MANUAL ||
        model_key == G4OPTICS_MODEL_KEY_PANEL_BRIGHT_UPPER_LIM ||
        model_key == G4OPTICS_MODEL_KEY_PANEL_BRIGHT_WIFI_LOW) {
        uint32_t user_mode = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_BRIGHT_MODE_USER_OFF);
        uint32_t user_man  = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_BRIGHT_MANUAL_USER_OFF);
        uint32_t b_out = g4optics_resolve_excl_active_brightness(
            model_key, new_val, user_mode, user_man, unlock);
        if (b_out != new_val) {
            uint32_t bc = __sync_add_and_fetch(&g4optics_excl_bright_log_cnt, 1u);
            if (bc <= 24u || (bc % 50u) == 0u) {
                g4optics_log("G4OPTICS_EXCL_BRIGHT: key=0x%x active %u->%u (user_mode=%u user_man=%u #%u)",
                             model_key, new_val, b_out, user_mode, user_man, bc);
            }
        }
        return b_out;
    }
    if (model_key != G4OPTICS_MODEL_KEY_ISO_SENSITIVITY) {
        return new_val;
    }
    uint32_t user_val   = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_ISO_SETTING_USER_OFF);
    uint32_t app_mode   = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_APP_MODE_OFF);
    uint32_t shoot_fam  = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_SHOOT_FAMILY_OFF);
    uint32_t shoot_mode = *(const volatile uint32_t *)(app_base + 0x0743c498u);
    uint32_t pp_mode    = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_PP_MODE_OFF);
    uint32_t lim_max    = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF);
    uint32_t lim_min    = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MIN_BSS_OFF);
    const volatile uint8_t *limits = (const volatile uint8_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_ARR_OFF);
    uint32_t out = g4optics_resolve_excl_active_iso(
        model_key, new_val, user_val, app_mode, shoot_fam, shoot_mode, pp_mode,
        lim_max, lim_min, g4optics_has_user_ceiling(app_base), g4optics_has_user_floor(app_base),
        limits, unlock);
    if (out != new_val) {
        uint32_t cnt = __sync_add_and_fetch(&g4optics_excl_iso_log_cnt, 1u);
        if (cnt <= 24u || (cnt % 50u) == 0u) {
            g4optics_log("G4OPTICS_EXCL_ISO: key=0x502 active %u->%u (user=%u app=%u fam=%u mode=%u lim=%u/%u #%u)",
                         new_val, out, user_val, app_mode, shoot_fam, shoot_mode, lim_max, lim_min, cnt);
        }
    }
    return out;
}

static void g4optics_hook_excl_set_active_0(void *this_ptr, uint32_t model_key, uint32_t new_val, uint32_t notify_flag, uintptr_t arg4)
{
    uint32_t adj = g4optics_filter_excl_active_iso_runtime(model_key, new_val);
    if (g4optics_real_excl_set_active_0) {
        g4optics_real_excl_set_active_0(this_ptr, model_key, adj, notify_flag, arg4);
    }
}

static void g4optics_hook_excl_set_active_1(void *this_ptr, uint32_t model_key, uint32_t new_val, uint32_t notify_flag, uintptr_t arg4)
{
    uint32_t adj = g4optics_filter_excl_active_iso_runtime(model_key, new_val);
    if (g4optics_real_excl_set_active_1) {
        g4optics_real_excl_set_active_1(this_ptr, model_key, adj, notify_flag, arg4);
    }
}

static void g4optics_hook_excl_set_val_inh(void *this_ptr, uint32_t model_key, uint32_t enum_val, uint32_t reason)
{
    int unlock = __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE);
    if (g4optics_should_block_excl_brightness_inhibit(model_key, unlock)) {
        uint32_t bc = __sync_add_and_fetch(&g4optics_excl_bright_log_cnt, 1u);
        if (bc <= 24u || (bc % 50u) == 0u) {
            g4optics_log("G4OPTICS_EXCL_BRIGHT_VINH: blocked key=0x%x val=%u reason=0x%x (#%u)",
                         model_key, enum_val, reason, bc);
        }
        return;
    }
    if (g4optics_real_excl_set_val_inh) {
        g4optics_real_excl_set_val_inh(this_ptr, model_key, enum_val, reason);
    }
}

static void g4optics_hook_excl_set_item_inh(void *this_ptr, uint32_t model_key, uint32_t inhibit_code)
{
    int unlock = __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE);
    if (inhibit_code != 0u && g4optics_should_block_excl_brightness_inhibit(model_key, unlock)) {
        uint32_t bc = __sync_add_and_fetch(&g4optics_excl_bright_log_cnt, 1u);
        if (bc <= 24u || (bc % 50u) == 0u) {
            g4optics_log("G4OPTICS_EXCL_BRIGHT_IINH: cleared key=0x%x inh=0x%x->0 (#%u)",
                         model_key, inhibit_code, bc);
        }
        inhibit_code = 0u;
    }
    if (g4optics_real_excl_set_item_inh) {
        g4optics_real_excl_set_item_inh(this_ptr, model_key, inhibit_code);
    }
}

static inline int g4optics_clear_iso_inhibit_array_ex(
    uint8_t *inh, uint32_t lim_max, uint32_t lim_min, uint32_t family,
    const volatile uint8_t *limits, int has_user_floor)
{
    if (inh == NULL || family > 1u || lim_max < G4OPTICS_ISO_ENUM_12800) {
        return 0;
    }
    uint32_t hard_max = (family == 0u) ? G4OPTICS_ISO_ENUM_51200 : G4OPTICS_ISO_ENUM_32000;
    uint32_t cap = lim_max;
    if (cap > hard_max) {
        cap = hard_max;
    }
    int cleared = 0;
    if (inh[G4OPTICS_ISO_ENUM_12800] == 0u) {
        for (uint32_t v = 0x1bu; v <= cap; ++v) {
            if (inh[v] == 1u && (!limits || !limits[v])) {
                inh[v] = 0u;
                ++cleared;
            }
        }
    }
    if (inh[G4OPTICS_ISO_ENUM_125] == 0u && lim_min <= G4OPTICS_ISO_ENUM_125) {
        uint32_t lo = (family == 0u) ? G4OPTICS_ISO_ENUM_50 : G4OPTICS_ISO_ENUM_100;
        if ((has_user_floor || lim_min != G4OPTICS_ISO_ENUM_125) && lim_min > lo) lo = lim_min;
        for (uint32_t v = lo; v < G4OPTICS_ISO_ENUM_125; ++v) {
            if (inh[v] == 1u && (!limits || !limits[v])) {
                inh[v] = 0u;
                ++cleared;
            }
        }
    }
    return cleared;
}

static inline int g4optics_clear_iso_inhibit_array(
    uint8_t *inh, uint32_t lim_max, uint32_t lim_min, uint32_t family, const volatile uint8_t *limits)
{
    return g4optics_clear_iso_inhibit_array_ex(inh, lim_max, lim_min, family, limits, 0);
}

/* 解除 4K (QFHD) 与 HFR/S&Q 录像下的 ZV-1M2 LCD 显示上限 (<=4 -> 5 NOLIMIT) */
static inline int g4optics_apply_qfhd_lcd_cap(
    uint32_t *qfhd_cap_pair, uint32_t app_mode, uint32_t family, uint32_t movie_format)
{
    (void)movie_format;
    if (qfhd_cap_pair == NULL || app_mode != 3u || family != 1u) {
        return 0;
    }
    uint32_t v0 = qfhd_cap_pair[0];
    if (v0 < G4OPTICS_QFHD_LCD_NOLIMIT && qfhd_cap_pair[1] == v0) {
        qfhd_cap_pair[0] = G4OPTICS_QFHD_LCD_NOLIMIT;
        qfhd_cap_pair[1] = G4OPTICS_QFHD_LCD_NOLIMIT;
        return 1;
    }
    return 0;
}

/* 拦截 appFw:0x02ad6774 (sequence_set_monitor_brightness::run) 与 0x02b256ec (set_lcd_brightness_ipc):
 *   - seq[0x104] (uint8_t): 视频/排他态手动亮度中止标志（非 0 时会置零 key 0x1127 并直接跳过手动亮度调节）
 *   - seq[0x10c] / req[0x0c] (uint32_t): 视频热功耗降亮标志（==1 时强制 VDF 亮度=10/6 且 UPM cmd=10 PWM=37）
 *   - seq[0x110] / req[0x10] (uint8_t): 4K/HFR 屏幕亮度上限压制标志
 * 统一清零三处降亮限幅位，恢复全视频模式下的原厂手动屏幕亮度与 UPM 背光控制。 */
typedef void (*g4optics_seq_monitor_brightness_run_fn_t)(void *seq_obj);
typedef void (*g4optics_set_lcd_brightness_ipc_fn_t)(const void *in_req, void *out_err);
static g4optics_seq_monitor_brightness_run_fn_t g4optics_orig_seq_monitor_brightness_run = NULL;
static g4optics_set_lcd_brightness_ipc_fn_t g4optics_orig_set_lcd_brightness_ipc = NULL;
static volatile uint32_t g4optics_lcd_bright_unclamp_cnt = 0u;

static inline int g4optics_sanitize_seq_monitor_brightness(uint8_t *seq_obj, int unlock_emount)
{
    if (!seq_obj || !unlock_emount) {
        return 0;
    }
    int changed = 0;
    uintptr_t app_base = g4optics_saved_app_base;
    if (app_base != 0u) {
        uint32_t cur_mode = 0u, cur_man = 0u;
        memcpy(&cur_mode, seq_obj + 0xfcu, sizeof(cur_mode));
        memcpy(&cur_man,  seq_obj + 0x100u, sizeof(cur_man));
        uint32_t user_mode = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_BRIGHT_MODE_USER_OFF);
        uint32_t user_man  = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_BRIGHT_MANUAL_USER_OFF);
        if (user_mode >= 1u && user_mode <= 2u && cur_mode != user_mode) {
            memcpy(seq_obj + 0xfcu, &user_mode, sizeof(user_mode));
            changed = 1;
        }
        if (user_man <= 4u && cur_man < user_man) {
            memcpy(seq_obj + 0x100u, &user_man, sizeof(user_man));
            changed = 1;
        }
    }
    if (seq_obj[0x104u] != 0u) {
        seq_obj[0x104u] = 0u;
        changed = 1;
    }
    uint32_t dim_flag = 0u;
    memcpy(&dim_flag, seq_obj + 0x10cu, sizeof(dim_flag));
    if (dim_flag != 0u) {
        uint32_t zero = 0u;
        memcpy(seq_obj + 0x10cu, &zero, sizeof(zero));
        changed = 1;
    }
    if (seq_obj[0x110u] != 0u) {
        seq_obj[0x110u] = 0u;
        changed = 1;
    }
    return changed;
}

static void g4optics_hook_seq_monitor_brightness_run(void *seq_obj)
{
    if (!g4optics_orig_seq_monitor_brightness_run) {
        return;
    }
    int unlock = __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE);
    if (seq_obj != NULL && g4optics_sanitize_seq_monitor_brightness((uint8_t *)seq_obj, unlock)) {
        uint32_t c = __sync_add_and_fetch(&g4optics_lcd_bright_unclamp_cnt, 1u);
        if (c <= 16u || (c % 50u) == 0u) {
            uint32_t mode = 0u, man = 0u;
            memcpy(&mode, (const uint8_t *)seq_obj + 0xfcu, sizeof(mode));
            memcpy(&man,  (const uint8_t *)seq_obj + 0x100u, sizeof(man));
            g4optics_log("G4OPTICS_SEQ_BRIGHT #%u: unclamped movie brightness seq (+0x104/+0x10c/+0x110 -> 0, mode=%u man=%u)",
                         c, mode, man);
        }
    }
    g4optics_orig_seq_monitor_brightness_run(seq_obj);
}

static inline int g4optics_sanitize_lcd_brightness_req(
    const uint8_t in_req[24], uint8_t out_req[24], int unlock_emount)
{
    if (!in_req || !out_req) {
        return 0;
    }
    memcpy(out_req, in_req, 24u);
    if (!unlock_emount) {
        return 0;
    }
    int changed = 0;
    uint32_t dim_flag = 0u;
    memcpy(&dim_flag, out_req + 0x0cu, sizeof(dim_flag));
    if (dim_flag != 0u) {
        uint32_t zero = 0u;
        memcpy(out_req + 0x0cu, &zero, sizeof(zero));
        changed = 1;
    }
    if (out_req[0x10u] != 0u) {
        out_req[0x10u] = 0u;
        changed = 1;
    }
    return changed;
}

static void g4optics_hook_set_lcd_brightness_ipc(const void *in_req, void *out_err)
{
    if (!g4optics_orig_set_lcd_brightness_ipc) {
        return;
    }
    if (!in_req) {
        g4optics_orig_set_lcd_brightness_ipc(in_req, out_err);
        return;
    }
    uint8_t adj[24];
    int unlock = __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE);
    int changed = g4optics_sanitize_lcd_brightness_req((const uint8_t *)in_req, adj, unlock);
    if (changed) {
        uint32_t c = __sync_add_and_fetch(&g4optics_lcd_bright_unclamp_cnt, 1u);
        if (c <= 16u || (c % 50u) == 0u) {
            uint32_t mode = 0u, man = 0u, lim = 0u;
            memcpy(&mode, adj + 0u, 4u);
            memcpy(&man,  adj + 4u, 4u);
            memcpy(&lim,  adj + 0x14u, 4u);
            g4optics_log("G4OPTICS_4K_BRIGHT #%u: cleared QFHD/HFR cap flag (mode=%u man=%u orig_lim=%u -> native)",
                         c, mode, man, lim);
        }
        g4optics_orig_set_lcd_brightness_ipc(adj, out_err);
        return;
    }
    g4optics_orig_set_lcd_brightness_ipc(in_req, out_err);
}

static inline void g4optics_sync_iso_and_qfhd_runtime(uintptr_t app_base, int log_diag)
{
    if (app_base == 0u || __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) == 0) {
        return;
    }
    uint32_t app_mode = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_APP_MODE_OFF);
    uint32_t fam = app_mode - 2u;
    uint32_t shoot_fam = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_SHOOT_FAMILY_OFF);
    uint32_t pp = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_PP_MODE_OFF);
    if (fam > 1u || fam != shoot_fam || pp != 0u) {
        static volatile uint32_t skips;
        if (__sync_add_and_fetch(&skips, 1u) <= 8u)
            g4optics_log("G4OPTICS_ISO_GATE: app=%u fam=%u pp=%u", app_mode, shoot_fam, pp);
    }
    if (fam > 1u || fam != shoot_fam) {
        return;
    }
    uint32_t fmt = *(const volatile uint32_t *)(app_base + G4OPTICS_APPFW_MOVIE_FORMAT_OFF);
    uint32_t *qfhd_pair = (uint32_t *)(app_base + G4OPTICS_APPFW_QFHD_LCD_CAP_OFF);
    uint32_t prev_qfhd = qfhd_pair[0];
    if (g4optics_apply_qfhd_lcd_cap(qfhd_pair, app_mode, fam, fmt)) {
        static volatile uint32_t s_qfhd_log_cnt = 0u;
        uint32_t c = __sync_add_and_fetch(&s_qfhd_log_cnt, 1u);
        if (c <= 16u) {
            g4optics_log("G4OPTICS_QFHD_LCD: cap %u -> %u (format=%u #%u)",
                         prev_qfhd, G4OPTICS_QFHD_LCD_NOLIMIT, fmt, c);
        }
    }
    if (pp != 0u) {
        return;
    }
    uint32_t *iso_block = (uint32_t *)(app_base + G4OPTICS_APPFW_STILL_ISO_MAX_BSS_OFF);
    int promoted = g4optics_sync_iso_bounds_block(iso_block, fam);
    if (!promoted && !g4optics_iso_bounds_are_promoted(iso_block, fam)) {
        static volatile uint32_t misses;
        if (__sync_add_and_fetch(&misses, 1u) <= 8u)
            g4optics_log("G4OPTICS_ISO_SKIP: fam=%u pairs=%u/%u %u/%u %u/%u %u/%u", fam,
                iso_block[0], iso_block[1], iso_block[14], iso_block[15],
                iso_block[56], iso_block[57], iso_block[70], iso_block[71]);
        return;
    }
    if (promoted) {
        static volatile uint32_t s_bounds_log_cnt = 0u;
        uint32_t c = __sync_add_and_fetch(&s_bounds_log_cnt, 1u);
        if (c <= 16u) {
            g4optics_log("G4OPTICS_ISO_BOUNDS: fam=%u extMin=%u normalMin=%u normalMax=%u extMax=%u (#%u)",
                         fam, iso_block[56], iso_block[14], iso_block[0], iso_block[70], c);
        }
    }
    if (promoted || g4optics_iso_bounds_are_promoted(iso_block, fam)) {
        const volatile uint32_t *lim_base = (const volatile uint32_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF);
        uint32_t lim_max = lim_base[0];
        uint32_t lim_min = lim_base[0xa8u / 4u];
        uint8_t *inh = (uint8_t *)(app_base + G4OPTICS_APPFW_ISO_INH_ARR_OFF);
        uint32_t cap = g4optics_effective_max(lim_max, fam, g4optics_has_user_ceiling(app_base));
        int user_floor = g4optics_has_user_floor(app_base);
        int cleared = g4optics_clear_iso_inhibit_array_ex(inh, cap, lim_min, fam,
            (const volatile uint8_t *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_ARR_OFF), user_floor);
        if (cleared > 0 || log_diag) {
            static volatile uint32_t s_inh_log_cnt = 0u;
            uint32_t c = __sync_add_and_fetch(&s_inh_log_cnt, 1u);
            if (c <= 16u) {
                g4optics_log("G4OPTICS_ISO_INH: fam=%u cleared=%d lim=%u/%u normalMin=%u extMin=%u cap=%u inh2=%u inh5=%u inh27=%u inh32=%u (#%u)",
                             fam, cleared, lim_max, lim_min, iso_block[14], iso_block[56], cap,
                             (unsigned)inh[2], (unsigned)inh[5], (unsigned)inh[0x1bu], (unsigned)inh[0x20u], c);
            }
        }
    }
}

static inline uint16_t g4optics_u16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t g4optics_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void g4optics_diag_log_nid_2014_2040(uint8_t mtype, uint16_t mid,
                                                   const uint8_t *msg, uint32_t msz)
{
    if (mtype == 6u && mid == 0x2040u && msg != NULL && msz >= 10u) {
        static uint8_t s_last_idx = 0xffu, s_last_flag = 0xffu;
        static volatile uint32_t s_2040_cnt = 0u;
        if (msg[8] != s_last_idx || msg[9] != s_last_flag || s_2040_cnt < 8u) {
            uint32_t cnt = __sync_add_and_fetch(&s_2040_cnt, 1u);
            if (cnt <= 32u) {
                s_last_idx = msg[8];
                s_last_flag = msg[9];
                g4optics_log("G5_CAM_RX_2040_RAW #%u: sz=%u b8..15=[%02x %02x %02x %02x %02x %02x %02x %02x]",
                             cnt, msz,
                             (msz > 8u) ? msg[8] : 0u,   (msz > 9u) ? msg[9] : 0u,
                             (msz > 10u) ? msg[10] : 0u, (msz > 11u) ? msg[11] : 0u,
                             (msz > 12u) ? msg[12] : 0u, (msz > 13u) ? msg[13] : 0u,
                             (msz > 14u) ? msg[14] : 0u, (msz > 15u) ? msg[15] : 0u);
            }
        }
    } else if (mtype == 6u && mid == 0x2014u && msg != NULL && msz >= 32u) {
        uint16_t cur_num = g4optics_u16le(&msg[8]);
        uint32_t cur_den = g4optics_u32le(&msg[12]);
        uint16_t min_num = g4optics_u16le(&msg[16]);
        uint32_t min_den = g4optics_u32le(&msg[20]);
        uint16_t max_num = g4optics_u16le(&msg[24]);
        uint32_t max_den = g4optics_u32le(&msg[28]);
        static uint16_t s_l_cn = 0xffffu, s_l_mn = 0xffffu;
        static uint32_t s_l_cd = 0u, s_l_md = 0u;
        static volatile uint32_t s_2014_cnt = 0u;
        static volatile uint32_t s_2014_slow_cnt = 0u;
        int is_slow = (cur_den > 0u && (uint32_t)cur_num * 2u >= cur_den) ? 1 : 0;
        if (cur_num != s_l_cn || cur_den != s_l_cd ||
            max_num != s_l_mn || max_den != s_l_md || s_2014_cnt < 6u) {
            uint32_t cnt = __sync_add_and_fetch(&s_2014_cnt, 1u);
            uint32_t scnt = is_slow ? __sync_add_and_fetch(&s_2014_slow_cnt, 1u) : 0u;
            if (cnt <= 40u || (is_slow && scnt <= 24u)) {
                s_l_cn = cur_num; s_l_cd = cur_den;
                s_l_mn = max_num; s_l_md = max_den;
                g4optics_log("G5_CAM_RX_2014_RAW #%u: sz=%u cur=%u/%u min=%u/%u max=%u/%u b20..23=[%02x %02x %02x %02x]",
                             cnt, msz,
                             (unsigned)cur_num, cur_den,
                             (unsigned)min_num, min_den,
                             (unsigned)max_num, max_den,
                             (msz > 32u) ? msg[32] : 0u, (msz > 33u) ? msg[33] : 0u,
                             (msz > 34u) ? msg[34] : 0u, (msz > 35u) ? msg[35] : 0u);
            }
        }
    }
}

static volatile int g4optics_dual_dial_patched = 0;

static inline int g4optics_dial_unprot(uintptr_t addr, size_t len)
{
    if (len == 0u || addr < 0x10000u) {
        return 0;
    }
#if UINTPTR_MAX == 0xffffffffu
    if (addr >= 0xc0000000u) {
        return 0;
    }
#endif
    uintptr_t p0 = addr & ~(uintptr_t)4095u;
    uintptr_t p1 = (addr + len - 1u) & ~(uintptr_t)4095u;
    return (mprotect((void *)p0, (size_t)((p1 - p0) + 4096u), PROT_READ | PROT_WRITE) == 0) ? 1 : 0;
}

static inline int g4optics_patch_rx4(uintptr_t va, const uint8_t exp_b[4], const uint8_t new_b[4], int is_exec)
{
    if (va < 0x10000u) {
        return 0;
    }
#if UINTPTR_MAX == 0xffffffffu
    if (va >= 0xc0000000u) {
        return 0;
    }
#endif
    if (memcmp((const void *)va, new_b, 4u) == 0) {
        return 1;
    }
    if (memcmp((const void *)va, exp_b, 4u) != 0) {
        return 0;
    }
    uintptr_t page = va & ~(uintptr_t)4095u;
    size_t len = ((va + 4u) > (page + 4096u)) ? 8192u : 4096u;
    int prot = is_exec ? (PROT_READ | PROT_WRITE | PROT_EXEC) : (PROT_READ | PROT_WRITE);
    if (mprotect((void *)page, len, prot) != 0) {
        return 0;
    }
    memcpy((void *)va, new_b, 4u);
    if (is_exec) {
        __builtin___clear_cache((char *)va, (char *)(va + 4u));
        (void)mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    }
    return (memcmp((const void *)va, new_b, 4u) == 0) ? 1 : 0;
}

/* ZV-E10 无对应硬件的 ZV-1M2 专属自定键绑定项 (ND 滤镜 0x016e、三胶囊麦克风指向性 0x011a/0x011b、0x0399) */
static inline int g4optics_is_hidden_zve10_key_fid(uint32_t fid)
{
    return (fid == 0x016eu || fid == 0x011au || fid == 0x011bu || fid == 0x0399u) ? 1 : 0;
}

/* ZV-E10 有原生硬件支持的自定键绑定项 (含切换/按住我的转盘 1..3、转盘锁定、热靴闪光、AF/MF 等) */
static inline int g4optics_want_zve1_key_fid(uint32_t fid)
{
    if (fid >= 0x049fu && fid <= 0x04a5u) return 1;
    if (fid >= 0x047fu && fid <= 0x0482u) return 1;
    if (fid >= 0x0462u && fid <= 0x0466u) return 1;
    switch (fid) {
    case 0x008du: case 0x0093u:
    case 0x0133u: case 0x0134u: case 0x0137u: case 0x0138u: case 0x013cu: case 0x013du:
    case 0x017fu: case 0x0185u:
    case 0x019fu: case 0x01a1u: case 0x01bbu: case 0x01bcu: case 0x01bfu:
    case 0x039au: case 0x0499u:
        return 1;
    default:
        return 0;
    }
}

static inline int g4optics_copy_mydial_assign_table(uint8_t *tbl_ptr, int do_mprotect)
{
    if (!tbl_ptr) {
        return 0;
    }
    uintptr_t tbl = (uintptr_t)tbl_ptr;
    uint32_t top_cnt = *(const volatile uint32_t *)tbl;
    if (top_cnt == 0u || top_cnt > 8u) {
        return 0;
    }
    int patched = 0;
    for (uint32_t outer = 0u; outer < top_cnt; ++outer) {
        uintptr_t obase = tbl + 4u + (uintptr_t)outer * 0x9a8u;
        uint32_t gcnt = *(const volatile uint32_t *)(obase + 8u);
        if (gcnt > 12u) {
            continue;
        }
        for (uint32_t g = 0u; g < gcnt; ++g) {
            uint32_t icnt = *(const volatile uint32_t *)(obase + (uintptr_t)g * 0x1ecu + 0x14u);
            if (icnt > 24u) {
                continue;
            }
            for (uint32_t i = 0u; i < icnt; ++i) {
                uintptr_t ient = tbl + 0x1cu + (uintptr_t)outer * 0x9a8u + (uintptr_t)g * 0x1ecu + (uintptr_t)i * 0x3cu;
                const uint8_t *v4 = (const uint8_t *)(ient + 28u);
                if ((v4[0] | v4[1] | v4[2] | v4[3] | v4[4]) == 0u) {
                    continue;
                }
                if (do_mprotect == 0 || g4optics_dial_unprot(ient + 18u, 5u)) {
                    memcpy((void *)(ient + 18u), v4, 5u);
                    ++patched;
                }
            }
        }
    }
    return patched;
}

static inline void g4optics_copy_keydial_assign_table(
    uint8_t *tbl_ptr,
    int (*want_key_fn)(uint32_t),
    int do_mprotect,
    int *out_dial,
    int *out_key)
{
    int d_cnt = 0, k_cnt = 0;
    if (tbl_ptr != NULL) {
        uintptr_t tbl = (uintptr_t)tbl_ptr;
        uint32_t top_cnt = *(const volatile uint32_t *)tbl;
        if (top_cnt > 0u && top_cnt <= 8u) {
            for (uint32_t outer = 0u; outer < top_cnt; ++outer) {
                uintptr_t obase = tbl + 4u + (uintptr_t)outer * 0xa8d8u;
                uint32_t gcnt = *(const volatile uint32_t *)(obase + 8u);
                if (gcnt > 20u) {
                    continue;
                }
                for (uint32_t g = 0u; g < gcnt; ++g) {
                    uint32_t icnt = *(const volatile uint32_t *)(obase + (uintptr_t)g * 0xcfcu + 0x14u);
                    if (icnt > 40u) {
                        continue;
                    }
                    for (uint32_t i = 0u; i < icnt; ++i) {
                        uintptr_t ient = tbl + 0x1cu + (uintptr_t)outer * 0xa8d8u + (uintptr_t)g * 0xcfcu + (uintptr_t)i * 0x90u;
                        uint32_t fid = *(const volatile uint32_t *)ient;
                        const uint8_t *v4 = (const uint8_t *)(ient + 60u);
                        uint8_t *v2 = (uint8_t *)(ient + 32u);
                        if (g4optics_is_hidden_zve10_key_fid(fid)) {
                            int any_cur = 0;
                            for (unsigned c = 0u; c < 14u; ++c) {
                                any_cur |= (int)v2[c];
                            }
                            if (any_cur != 0 && (do_mprotect == 0 || g4optics_dial_unprot(ient + 32u, 14u))) {
                                memset(v2, 0, 14u);
                            }
                            continue;
                        }
                        int has_dial = ((v4[2] | v4[4] | v4[8] | v4[10]) != 0u) ? 1 : 0;
                        int want_key = (want_key_fn != NULL) ? want_key_fn(fid) : g4optics_want_zve1_key_fid(fid);
                        int any_v2 = 0;
                        for (unsigned c = 0u; c < 12u; ++c) {
                            any_v2 |= (int)v2[c];
                        }
                        int has_lens = (any_v2 != 0 && ((v4[12] | v4[13]) != 0u)) ? 1 : 0;
                        if (!has_dial && !want_key && !has_lens) {
                            continue;
                        }
                        if (do_mprotect != 0 && !g4optics_dial_unprot(ient + 32u, 14u)) {
                            continue;
                        }
                        if (has_dial) {
                            v2[2]  = v4[2];
                            v2[4]  = v4[4];
                            v2[8]  = v4[8];
                            v2[10] = v4[10];
                            ++d_cnt;
                        }
                        if (want_key) {
                            for (unsigned c = 0u; c < 14u; ++c) {
                                v2[c] = (uint8_t)(v2[c] | v4[c]);
                            }
                            ++k_cnt;
                        } else if (has_lens) {
                            v2[12] = (uint8_t)(v2[12] | v4[12]);
                            v2[13] = (uint8_t)(v2[13] | v4[13]);
                        }
                    }
                }
            }
        }
    }
    if (out_dial) *out_dial = d_cnt;
    if (out_key)  *out_key  = k_cnt;
}

static inline int g4optics_patch_dual_dial_and_assign_tables(uintptr_t app_base)
{
    if (!app_base) {
        return 0;
    }
    static const uint8_t exp_dt[4] = { 0x02u, 0x00u, 0x00u, 0x00u };
    static const uint8_t pat_dt[4] = { 0x03u, 0x00u, 0x00u, 0x00u };
    static const uint8_t exp_md[4] = { 0x73u, 0xf7u, 0xfau, 0xd6u };
    static const uint8_t pat_m5[4] = { 0x4fu, 0xf0u, 0x05u, 0x00u };
    static const uint8_t exp_m1[4] = { 0xceu, 0xf0u, 0x70u, 0xefu };
    static const uint8_t exp_m2[4] = { 0xccu, 0xf0u, 0x90u, 0xecu };
    static const uint8_t exp_w1[4] = { 0xa5u, 0xf5u, 0x30u, 0xffu };
    static const uint8_t exp_w2[4] = { 0xa5u, 0xf5u, 0x05u, 0xffu };
    static const uint8_t exp_wl[4] = { 0xa4u, 0xf5u, 0x0fu, 0xf9u };
    static const uint8_t pat_z0[4] = { 0x4fu, 0xf0u, 0x00u, 0x00u };
    static const uint8_t exp_tb[4] = { 0x01u, 0x2bu, 0x03u, 0xd1u };
    static const uint8_t pat_tb[4] = { 0x01u, 0x2bu, 0x00u, 0xbfu };

    int d0 = g4optics_patch_rx4(app_base + G4OPTICS_APPFW_DIAL_TYPE2_OFF, exp_dt, pat_dt, 0);
    int d1 = g4optics_patch_rx4(app_base + 0x011da2bcu, exp_md, pat_m5, 1);
    int d2 = g4optics_patch_rx4(app_base + 0x01840970u, exp_m1, pat_m5, 1);
    int d3 = g4optics_patch_rx4(app_base + 0x01842f30u, exp_m2, pat_m5, 1);
    int w1 = g4optics_patch_rx4(app_base + 0x007a82dcu, exp_w1, pat_z0, 1);
    int w2 = g4optics_patch_rx4(app_base + 0x007a8332u, exp_w2, pat_z0, 1);
    int wl = g4optics_patch_rx4(app_base + 0x007a9f1eu, exp_wl, pat_z0, 1);
    int tb = g4optics_patch_rx4(app_base + G4OPTICS_APPFW_TAB_TITLE_GUARD_OFF, exp_tb, pat_tb, 1);

    int md_cnt = g4optics_copy_mydial_assign_table((uint8_t *)(app_base + G4OPTICS_APPFW_MYDIAL_TBL_OFF), 1);
    int kd_cnt = 0, kk_cnt = 0;
    g4optics_copy_keydial_assign_table((uint8_t *)(app_base + G4OPTICS_APPFW_KEYDIAL_TBL_OFF),
                                       g4optics_want_zve1_key_fid, 1, &kd_cnt, &kk_cnt);

    if (d0 || d1 || d2 || d3 || w1 || w2 || wl || tb || md_cnt || kd_cnt || kk_cnt) {
        __atomic_store_n(&g4optics_dual_dial_patched, 1, __ATOMIC_RELEASE);
        g4optics_log("[G4OPTICS_DIAL] dt=%d md=%d map=(%d,%d) whl=(%d,%d,%d) tb=%d tbl(my=%d dial=%d key=%d)",
                     d0, d1, d2, d3, w1, w2, wl, tb, md_cnt, kd_cnt, kk_cnt);
    }
    return (d0 || d1 || md_cnt || kd_cnt) ? 1 : 0;
}

static inline void g4optics_install_emount_unlock_hooks(uintptr_t app_base)
{
    if (!app_base) return;
    /* 0x00b5ded4: push {r7,lr}; movs r0,#0; add r7,sp,#0; pop {r7,pc} */
    static const uint8_t exp_shutter_type[8] = { 0x80u, 0xb5u, 0x00u, 0x20u, 0x00u, 0xafu, 0x80u, 0xbdu };
    /* 0x0054e204 / 0x0054e194: ldr r3,[pc,#16]; ldr r2,[pc,#20]; add r3,pc; add r2,pc */
    static const uint8_t exp_lens_mount[8]   = { 0x04u, 0x4bu, 0x05u, 0x4au, 0x7bu, 0x44u, 0x7au, 0x44u };
    /* 0x01f4b4bc: ldr r0,[pc,#16]; push {r7,lr}; add r0,pc; add.w r0,r0,#0x3d800 */
    static const uint8_t exp_iso_max[8]      = { 0x04u, 0x48u, 0x80u, 0xb5u, 0x78u, 0x44u, 0x00u, 0xf5u };
    /* 0x01f51934: ldr r3,[pc,#16]; ldr r0,[pc,#12]; add r3,pc; push {r7,lr} */
    static const uint8_t exp_iso_limit[8]    = { 0x04u, 0x4bu, 0x03u, 0x48u, 0x7bu, 0x44u, 0x80u, 0xb5u };

    const void *p_shutter = (const void *)(app_base + G4OPTICS_APPFW_PRM_STILL_SHUTTER_TYPE_OFF);
    if (memcmp(p_shutter, exp_shutter_type, sizeof(exp_shutter_type)) == 0) {
        patch_thumb_jump((void *)(app_base + G4OPTICS_APPFW_PRM_STILL_SHUTTER_TYPE_OFF),
                         (void *)g4optics_hook_prm_still_shutter_type,
                         "appFw:PRM_still_shutter_type(0x0bd)");
    } else {
        g4optics_log("[G4OPTICS_WARN] PRM_still_shutter_type (+0x%x) 序言不匹配，跳过解锁",
                     G4OPTICS_APPFW_PRM_STILL_SHUTTER_TYPE_OFF);
    }

    const void *p_mount = (const void *)(app_base + G4OPTICS_APPFW_FM_LENS_MOUNT_OFF);
    if (memcmp(p_mount, exp_lens_mount, sizeof(exp_lens_mount)) == 0) {
        patch_thumb_jump((void *)(app_base + G4OPTICS_APPFW_FM_LENS_MOUNT_OFF),
                         (void *)g4optics_hook_fm_lens_mount,
                         "appFw:FM_lens_mount(0x235)");
    } else {
        g4optics_log("[G4OPTICS_WARN] FM_lens_mount (+0x%x) 序言不匹配，跳过解锁",
                     G4OPTICS_APPFW_FM_LENS_MOUNT_OFF);
    }

    const void *p_dial = (const void *)(app_base + G4OPTICS_APPFW_FM_DIAL_TYPE_OFF);
    if (memcmp(p_dial, exp_lens_mount, sizeof(exp_lens_mount)) == 0) {
        patch_thumb_jump((void *)(app_base + G4OPTICS_APPFW_FM_DIAL_TYPE_OFF),
                         (void *)g4optics_hook_fm_dial_type,
                         "appFw:FM_dial_type(0x0054e194)");
    } else {
        g4optics_log("[G4OPTICS_WARN] FM_dial_type (+0x%x) 序言不匹配，跳过解锁",
                     G4OPTICS_APPFW_FM_DIAL_TYPE_OFF);
    }

    const void *p_still_isomax = (const void *)(app_base + G4OPTICS_APPFW_STILL_ISO_MAX_THUNK_OFF);
    if (memcmp(p_still_isomax, exp_iso_max, sizeof(exp_iso_max)) == 0) {
        patch_thumb_jump((void *)(app_base + G4OPTICS_APPFW_STILL_ISO_MAX_THUNK_OFF),
                         (void *)g4optics_hook_still_iso_range_max,
                         "appFw:still_iso_range_max(0x01f4b3cc)");
    } else {
        g4optics_log("[G4OPTICS_WARN] still_iso_range_max (+0x%x) 序言不匹配，跳过解锁",
                     G4OPTICS_APPFW_STILL_ISO_MAX_THUNK_OFF);
    }

    const void *p_isomax = (const void *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MAX_THUNK_OFF);
    if (memcmp(p_isomax, exp_iso_max, sizeof(exp_iso_max)) == 0) {
        patch_thumb_jump((void *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MAX_THUNK_OFF),
                         (void *)g4optics_hook_normal_iso_range_max,
                         "appFw:normal_iso_range_max(0x01f4b4bc)");
    } else {
        g4optics_log("[G4OPTICS_WARN] normal_iso_range_max (+0x%x) 序言不匹配，跳过解锁",
                     G4OPTICS_APPFW_NORMAL_ISO_MAX_THUNK_OFF);
    }

    static const uint8_t exp_norm_min[16] = {
        0x04,0x48,0x80,0xb5,0x78,0x44,0x00,0xf5,0x76,0x30,0x00,0xaf,0x00,0xf5,0x32,0x70
    };
    void *norm_min_entry = (void *)(app_base + G4OPTICS_APPFW_NORMAL_ISO_MIN_THUNK_OFF);
    if (memcmp(norm_min_entry, exp_norm_min, sizeof(exp_norm_min)) == 0) {
        patch_thumb_jump(norm_min_entry, (void *)g4optics_hook_normal_iso_range_min,
                         "appFw:normal_iso_range_min(0x01f4b3fc)");
    } else {
        g4optics_log("[G4OPTICS_WARN] normal_iso_range_min (+0x%x) 序言不匹配，跳过解锁",
                     G4OPTICS_APPFW_NORMAL_ISO_MIN_THUNK_OFF);
    }

    static const uint8_t exp_min[16] = {
        0x04,0x48,0x80,0xb5,0x78,0x44,0x00,0xf5,0x76,0x30,0x00,0xaf,0x00,0xf5,0x5c,0x70
    };
    void *min_entry = (void *)(app_base + 0x01f4b48cu);
    if (memcmp(min_entry, exp_min, sizeof(exp_min)) == 0) {
        patch_thumb_jump(min_entry, (void *)g4optics_hook_expand_iso_min,
                         "appFw:expand_iso_range_min(0x01f4b48c)");
    }

    const void *p_isolim = (const void *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_THUNK_OFF);
    if (memcmp(p_isolim, exp_iso_limit, sizeof(exp_iso_limit)) == 0) {
        patch_thumb_jump((void *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MAX_THUNK_OFF),
                         (void *)g4optics_hook_iso_limit_max,
                         "appFw:iso_limit_max(0x01f51934)");
    } else {
        g4optics_log("[G4OPTICS_WARN] iso_limit_max (+0x%x) 序言不匹配，跳过解锁",
                     G4OPTICS_APPFW_ISO_LIMIT_MAX_THUNK_OFF);
    }

    static const uint8_t exp_iso_lim_min[16] = {
        0x04u, 0x48u, 0x80u, 0xb5u, 0x78u, 0x44u, 0x00u, 0xf5u,
        0xbcu, 0x20u, 0x00u, 0xafu, 0x00u, 0xf5u, 0x2fu, 0x60u
    };
    void *p_isolim_min = (void *)(app_base + G4OPTICS_APPFW_ISO_LIMIT_MIN_THUNK_OFF);
    if (memcmp(p_isolim_min, exp_iso_lim_min, sizeof(exp_iso_lim_min)) == 0) {
        patch_thumb_jump(p_isolim_min, (void *)g4optics_hook_iso_limit_min,
                         "appFw:iso_limit_min(0x01f519c4)");
    } else {
        g4optics_log("[G4OPTICS_WARN] iso_limit_min (+0x%x) 序言不匹配，跳过只读修正",
                     G4OPTICS_APPFW_ISO_LIMIT_MIN_THUNK_OFF);
    }

    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) != 0) {
        (void)g4optics_patch_dual_dial_and_assign_tables(app_base);
    }

    uintptr_t *p_excl_vt0 = (uintptr_t *)(app_base + G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT0_OFF);
    uintptr_t *p_excl_vt1 = (uintptr_t *)(app_base + G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT1_OFF);
    uintptr_t exp_act0 = app_base + G4OPTICS_APPFW_EXCL_SET_ACT0_FN_OFF;
    uintptr_t exp_act1 = app_base + G4OPTICS_APPFW_EXCL_SET_ACT1_FN_OFF;
    if (*p_excl_vt0 == exp_act0) {
        g4optics_real_excl_set_active_0 = (g4optics_excl_set_active_fn)exp_act0;
        hook_got_slot(app_base, G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT0_OFF,
                      (void *)g4optics_hook_excl_set_active_0,
                      "appFw:excl_model_accessor::set_active0");
    } else if (*p_excl_vt0 != (uintptr_t)g4optics_hook_excl_set_active_0) {
        g4optics_log("[G4OPTICS_WARN] excl_model_accessor::set_active0 (+0x%x) 槽位不匹配 (got=0x%lx exp=0x%lx)，跳过",
                     G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT0_OFF,
                     (unsigned long)*p_excl_vt0, (unsigned long)exp_act0);
    }
    if (*p_excl_vt1 == exp_act1) {
        g4optics_real_excl_set_active_1 = (g4optics_excl_set_active_fn)exp_act1;
        hook_got_slot(app_base, G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT1_OFF,
                      (void *)g4optics_hook_excl_set_active_1,
                      "appFw:excl_model_accessor::set_active1");
    } else if (*p_excl_vt1 != (uintptr_t)g4optics_hook_excl_set_active_1) {
        g4optics_log("[G4OPTICS_WARN] excl_model_accessor::set_active1 (+0x%x) 槽位不匹配 (got=0x%lx exp=0x%lx)，跳过",
                     G4OPTICS_APPFW_EXCL_VTABLE_SET_ACT1_OFF,
                     (unsigned long)*p_excl_vt1, (unsigned long)exp_act1);
    }

    uintptr_t *p_excl_vinh = (uintptr_t *)(app_base + G4OPTICS_APPFW_EXCL_VTABLE_SET_VINH_OFF);
    uintptr_t *p_excl_iinh = (uintptr_t *)(app_base + G4OPTICS_APPFW_EXCL_VTABLE_SET_IINH_OFF);
    uintptr_t exp_vinh = app_base + G4OPTICS_APPFW_EXCL_SET_VINH_FN_OFF;
    uintptr_t exp_iinh = app_base + G4OPTICS_APPFW_EXCL_SET_IINH_FN_OFF;
    if (*p_excl_vinh == exp_vinh) {
        g4optics_real_excl_set_val_inh = (g4optics_excl_set_val_inh_fn)exp_vinh;
        hook_got_slot(app_base, G4OPTICS_APPFW_EXCL_VTABLE_SET_VINH_OFF,
                      (void *)g4optics_hook_excl_set_val_inh,
                      "appFw:excl_model_accessor::set_value_inhibit");
    } else if (*p_excl_vinh != (uintptr_t)g4optics_hook_excl_set_val_inh) {
        g4optics_log("[G4OPTICS_WARN] excl_model_accessor::set_value_inhibit (+0x%x) 槽位不匹配 (got=0x%lx exp=0x%lx)，跳过",
                     G4OPTICS_APPFW_EXCL_VTABLE_SET_VINH_OFF,
                     (unsigned long)*p_excl_vinh, (unsigned long)exp_vinh);
    }
    if (*p_excl_iinh == exp_iinh) {
        g4optics_real_excl_set_item_inh = (g4optics_excl_set_item_inh_fn)exp_iinh;
        hook_got_slot(app_base, G4OPTICS_APPFW_EXCL_VTABLE_SET_IINH_OFF,
                      (void *)g4optics_hook_excl_set_item_inh,
                      "appFw:excl_model_accessor::set_item_inhibit");
    } else if (*p_excl_iinh != (uintptr_t)g4optics_hook_excl_set_item_inh) {
        g4optics_log("[G4OPTICS_WARN] excl_model_accessor::set_item_inhibit (+0x%x) 槽位不匹配 (got=0x%lx exp=0x%lx)，跳过",
                     G4OPTICS_APPFW_EXCL_VTABLE_SET_IINH_OFF,
                     (unsigned long)*p_excl_iinh, (unsigned long)exp_iinh);
    }

    static const uint8_t exp_seq_bright_pre[4] = { 0x90u, 0xf8u, 0x04u, 0x31u }; /* ldrb.w r3, [r0, #0x104] */
    static const uint8_t pat_seq_bright_pre[4] = { 0x4fu, 0xf0u, 0x00u, 0x03u }; /* mov.w  r3, #0 */
    if (__atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE) != 0) {
        (void)g4optics_patch_rx4(app_base + G4OPTICS_APPFW_SEQ_BRIGHTNESS_PRE_INS_OFF,
                                 exp_seq_bright_pre, pat_seq_bright_pre, 1);
    }

    static const uint8_t exp_seq_bright_run[8] = {
        0x2du, 0xe9u, 0xf0u, 0x41u, 0x98u, 0xb0u, 0x04u, 0x46u
    };
    uintptr_t seq_bright_va = app_base + G4OPTICS_APPFW_SEQ_BRIGHTNESS_RUN_OFF;
    if (g4optics_orig_seq_monitor_brightness_run == NULL &&
        memcmp((const void *)seq_bright_va, exp_seq_bright_run, sizeof(exp_seq_bright_run)) == 0) {
        g4optics_orig_seq_monitor_brightness_run = (g4optics_seq_monitor_brightness_run_fn_t)make_thumb_trampoline_8(
            seq_bright_va, (void *)g4optics_hook_seq_monitor_brightness_run, "appFw:seq_monitor_brightness_run");
        g4optics_log("[G4OPTICS] 视频模式手动屏幕亮度与 UPM 背光解锁跳板就绪 (orig=%p)",
                     (void *)g4optics_orig_seq_monitor_brightness_run);
    } else if (g4optics_orig_seq_monitor_brightness_run == NULL) {
        g4optics_log("[G4OPTICS_WARN] seq_monitor_brightness_run (+0x%x) 序言不匹配，跳过跳板",
                     G4OPTICS_APPFW_SEQ_BRIGHTNESS_RUN_OFF);
    }

    static const uint8_t exp_lcd_bright[8] = {
        0x2du, 0xe9u, 0xf0u, 0x43u, 0x89u, 0xb0u, 0x05u, 0x46u
    };
    uintptr_t lcd_bright_va = app_base + G4OPTICS_APPFW_SET_LCD_BRIGHTNESS_IPC_OFF;
    if (g4optics_orig_set_lcd_brightness_ipc == NULL &&
        memcmp((const void *)lcd_bright_va, exp_lcd_bright, sizeof(exp_lcd_bright)) == 0) {
        g4optics_orig_set_lcd_brightness_ipc = (g4optics_set_lcd_brightness_ipc_fn_t)make_thumb_trampoline_8(
            lcd_bright_va, (void *)g4optics_hook_set_lcd_brightness_ipc, "appFw:set_lcd_brightness_ipc");
        g4optics_log("[G4OPTICS] 4K/HFR 原厂屏幕亮度恢复跳板就绪 (orig=%p)",
                     (void *)g4optics_orig_set_lcd_brightness_ipc);
    } else if (g4optics_orig_set_lcd_brightness_ipc == NULL) {
        g4optics_log("[G4OPTICS_WARN] set_lcd_brightness_ipc (+0x%x) 序言不匹配，跳过 4K 亮度恢复跳板",
                     G4OPTICS_APPFW_SET_LCD_BRIGHTNESS_IPC_OFF);
    }
}

/**
 * @brief 初始化光学拓扑与镜头控制跨代桥接层
 *
 * @param app_base 五代 appFw.so 加载基址
 * @param mwf_base 四代 libMWF.so 加载基址（若未独立加载可传 0）
 */
static inline void init_bridge_optics(uintptr_t app_base, uintptr_t mwf_base)
{
    g4optics_saved_app_base = app_base;
    g4optics_saved_mwf_base = mwf_base;

    g4optics_log("===============================================================");
    g4optics_log("[G4OPTICS] 正在初始化光学拓扑与镜头控制跨代桥接层 (Module 3)...");
    g4optics_log("[G4OPTICS] app_base = 0x%lx, mwf_base = 0x%lx",
                 (unsigned long)app_base, (unsigned long)mwf_base);

    /* 1. 先解析真实底层 MWF::RsrcAcsr::Acquire 原函数指针（绝不读取未绑定 GOT 槽位！） */
    const char *acq_sym = "_ZN3MWF8RsrcAcsr7AcquireEPNS_6ObjMsgENS0_8AcqAct_tEb";
    g4optics_real_mwf_acquire = (g4optics_mwf_acquire_fn)dlsym(RTLD_DEFAULT, acq_sym);
    if (!g4optics_real_mwf_acquire) {
        void *h_mwf = dlopen("libMWF.so", RTLD_NOLOAD | RTLD_LAZY);
        if (h_mwf) {
            g4optics_real_mwf_acquire = (g4optics_mwf_acquire_fn)dlsym(h_mwf, acq_sym);
            dlclose(h_mwf);
        }
    }
    if (!g4optics_real_mwf_acquire && mwf_base >= 0x10000u && (mwf_base & 0xfffu) == 0u) {
        static const uint8_t exp_acq[4] = {0x2du, 0xe9u, 0xf0u, 0x41u}; /* push.w {r4-r8, lr} */
        if (memcmp((const void *)(mwf_base + 0x0002c4acu), exp_acq, sizeof(exp_acq)) == 0) {
            g4optics_real_mwf_acquire = (g4optics_mwf_acquire_fn)(mwf_base + G4OPTICS_G4_MWF_ACQUIRE_PROC);
            g4optics_log("[G4OPTICS] 通过 libMWF 基址偏移 + 前言校验定位 Acquire: %p",
                         (void *)g4optics_real_mwf_acquire);
        }
    } else if (g4optics_real_mwf_acquire) {
        g4optics_log("[G4OPTICS] 成功通过 dlsym 获得底层 MWF::RsrcAcsr::Acquire 指针: %p",
                     (void *)g4optics_real_mwf_acquire);
    }

    /* 2. 只有当真实原函数指针就绪且 app_base 有效时，才使用宿主安全的 hook_got_slot */
    if (g4optics_real_mwf_acquire != NULL && app_base != 0) {
        hook_got_slot(
            app_base,
            G4OPTICS_APPFW_GOT_ACQUIRE,
            (void *)g4optics_hook_acquire,
            "appFw.so GOT[MWF::RsrcAcsr::Acquire]"
        );
    } else {
        g4optics_log("[G4OPTICS_WARN] 未能安全解析 MWF::RsrcAcsr::Acquire (orig=%p app_base=0x%lx)，跳过 Acquire GOT Hook 以保宿主稳定",
                     (void *)g4optics_real_mwf_acquire, (unsigned long)app_base);
    }

    /* 3. 解析真实底层 MWF::RsrcAcsr::Release 原函数指针（先 dlsym 后基址+前言校验兜底） */
    const char *rel_sym = "_ZN3MWF8RsrcAcsr7ReleaseEv";
    g4optics_real_mwf_release = (g4optics_mwf_release_fn)dlsym(RTLD_DEFAULT, rel_sym);
    if (!g4optics_real_mwf_release) {
        void *h_mwf = dlopen("libMWF.so", RTLD_NOLOAD | RTLD_LAZY);
        if (h_mwf) {
            g4optics_real_mwf_release = (g4optics_mwf_release_fn)dlsym(h_mwf, rel_sym);
            dlclose(h_mwf);
        }
    }
    if (!g4optics_real_mwf_release && mwf_base >= 0x10000u && (mwf_base & 0xfffu) == 0u) {
        /* 四代 libMWF.so 的 0x0002c2f0 处前言: 98 b5 04 46 (push {r3,r4,r7,lr}; mov r4,r0) */
        static const uint8_t exp_rel[4] = {0x98u, 0xb5u, 0x04u, 0x46u};
        if (memcmp((const void *)(mwf_base + 0x0002c2f0u), exp_rel, sizeof(exp_rel)) == 0) {
            g4optics_real_mwf_release = (g4optics_mwf_release_fn)(mwf_base + G4OPTICS_G4_MWF_RELEASE_PROC);
            g4optics_log("[G4OPTICS] 通过 libMWF 基址偏移 + 前言校验定位 Release: %p",
                         (void *)g4optics_real_mwf_release);
        }
    } else if (g4optics_real_mwf_release) {
        g4optics_log("[G4OPTICS] 成功通过 dlsym 获得底层 MWF::RsrcAcsr::Release 指针: %p",
                     (void *)g4optics_real_mwf_release);
    }

    /* 4. 挂钩 appFw.so 的 Release GOT 槽位: 0x0377ae4c */
    if (g4optics_real_mwf_release != NULL && app_base != 0) {
        hook_got_slot(
            app_base,
            G4OPTICS_APPFW_GOT_RELEASE,
            (void *)g4optics_hook_release,
            "appFw.so GOT[MWF::RsrcAcsr::Release]"
        );
    } else {
        g4optics_log("[G4OPTICS_WARN] 未能安全解析 MWF::RsrcAcsr::Release (orig=%p app_base=0x%lx)，跳过 Release GOT Hook",
                     (void *)g4optics_real_mwf_release, (unsigned long)app_base);
    }

    g4optics_install_emount_unlock_hooks(app_base);

    g4optics_log("[G4OPTICS] 光学拓扑与镜头控制桥接层初始化完成: acsr_id[48/400] Acquire/Release 已切换为透传原生 libMWF + 0x9004 兜底 (unlock_emount=%d)",
                 __atomic_load_n(&g4optics_unlock_emount_enabled, __ATOMIC_ACQUIRE));
    g4optics_log("===============================================================");
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_OPTICS_H */
