/**
 * @file g4host_bridge_media.h
 * @brief ZV-E10 四代宿主移植五代 ASTRA 跨代桥接层 —— 模块 2：存储与联锁层桥接实现 (v34 录像 0min MovieRecParam 参数规范化与全链路诊断版)
 *
 * 根因与架构说明 (经实机日志、appFw.so 及四代 libObj.so/libInfraMediaDetect.so/libInfraFsys.so 二进制交叉实证)：
 * 1. 属性索引代际失配 (libObj.so @ 0x172760 vs libOb5.so @ 0x2a4180):
 *    - 五代新增 0x08=SLOT_1, 0x09=SLOT_2, 0x0a=SLOT_UTL_ONLY, 0x0b=SLOT_SSD；四代 libObj.so 在 0x08..0x0b 全空。
 *    - 四代 Slot1 物理 SD 卡 (0x1000) 使用 0x48=ADJ_SLOT_1 (以及 0x42=REMOVABLEMEDIA1, 0x45=REMOVABLE)，
 *      而 0x4000 为 /nondev/simulate (带 0x27=SIMULATE)。
 *    - 旧版 InitMedia (0x02b72ca0) 仅检查 flags[0x08]/flags[0x09]，导致真实 Slot1 (0x1000) 被判为 type=3 屏蔽，
 *      同时旧版将 G4MEDIA_G4_MEDIA_ID_SD 错误硬编码为 0x4000，把 /nondev/simulate 误当真实 SD 卡。
 * 2. 物理卡在位检测根因修复 (严防对空槽或 /nondev/simulate 造假):
 *    - libObj.so:GetMediaInfo (0x1000 -> 0x00cf016d) 仅查询静态配置表，无论是否插卡恒返回 err=0, valid=1，
 *      绝不能用作物理卡在位判据！
 *    - 真实硬件在位判据仅来自：(a) libInfraFsys.so:Fsys_GetDriveLetter(dev_name) != 0 (PrFILE2 已挂载)，或
 *      (b) 向四代 libInfraMediaDetect.so (0x00af816f) 发送同步 UIPC 0x11002 (GetInOutStatus) 查询 ThreadRM，
 *      其底层调用 mcmn_drv_checkmediaexist 返回 inserted==1 (且显式排除 media_type==2 SIMULATE / /nondev/)。
 * 3. StartInOut / ExecMount / Fsys / 联锁对齐：
 *    - 修复 InitMedia (0x02b72ca0) 将 flags[0x48]/[0x49] 识别为 Slot1/Slot2 并动态捕获真实 Slot1 media_id；
 *    - 修复 GetMediaInfo (0x02b72fc8) 跨代映射 flags[0x48]->flags[0x08]、flags[0x49]->flags[0x09]，绝不污染 SIMULATE；
 *    - 修复 GetStatus (0x02b73700) 0x11002->0x11003、Cmd_11009/Cmd_11008、Fsys_* 结构体翻译及 check_media_status 条件联锁。
 *
 * 规范约束：
 * - 纯头文件封装，所有内部符号均以 g4media_ 为前缀并加 static / static inline，零全局符号污染。
 * - 严禁对空卡槽或 /nondev/simulate 伪造卡在位；QEMU 下无 libInfraFsys.so 时安全透传。
 */

#ifndef G4HOST_BRIDGE_MEDIA_H
#define G4HOST_BRIDGE_MEDIA_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef RTLD_NOLOAD
#define RTLD_NOLOAD 0x00004
#endif

/* ========================================================================= */
/* 1. 宿主基础工具前向声明                                                    */
/* ========================================================================= */
#ifndef G4HOST_TOOL_DECLS
#define G4HOST_TOOL_DECLS
static void logf_(const char *fmt, ...);
static void patch_thumb_jump(void *target, void *replacement, const char *name);
static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name);
#endif

/* ========================================================================= */
/* 2. 偏移、签名与协议常量定义                                                */
/* ========================================================================= */

/* 五代 ASTRA appFw.so 媒体控制与联锁相关偏移 (4B 对齐 Thumb 入口) */
#define G4MEDIA_OFF_INFRA_INPUT_CB         0x02b72accu /* libOb5:InfraInput 媒体插拔事件回调 */
#define G4MEDIA_OFF_INIT_MEDIA             0x02b72ca0u /* MediaInit: 填充 g_media_tbl 并注册 InfraInputCb */
#define G4MEDIA_OFF_INIT_FLAG_SLOT1_INSN   0x02b72d90u /* ldrb.w r3, [r7, #0x68] (flags[0x08] -> 0xa8 flags[0x48]) */
#define G4MEDIA_OFF_INIT_FLAG_SLOT2_INSN   0x02b72d9au /* ldrb.w r3, [r7, #0x69] (flags[0x09] -> 0xa9 flags[0x49]) */
#define G4MEDIA_OFF_GET_MEDIA_INFO         0x02b72fc8u /* MediaCommon::GetMediaInfo (Cmd 0x1000) */
#define G4MEDIA_OFF_RPC_11000              0x02b730b8u /* MediaDetect::StartInOut (Cmd 0x11000) */
#define G4MEDIA_OFF_RPC_12001              0x02b73424u /* MediaDetect::StartTemp (Cmd 0x12001) */
#define G4MEDIA_OFF_RPC_12002              0x02b734d8u /* MediaDetect::StopTemp (Cmd 0x12002) */
#define G4MEDIA_OFF_MOUNT                  0x02b7358cu /* MediaMount::Mount (Cmd 0x21000) */
#define G4MEDIA_OFF_GET_STATUS             0x02b73700u /* MediaMount::GetStatus (五代 0x11002 -> 四代 0x11003) */
#define G4MEDIA_OFF_GET_STATUS_CMD_LIT     0x02b737e8u /* GetStatus 字面量池中的命令字 (0x11002) */
#define G4MEDIA_OFF_CMD_11009              0x02b73800u /* MediaMount::Cmd_11009 (exec_mount 前置校验) */
#define G4MEDIA_OFF_CMD_11008              0x02b738c8u /* MediaMount::Cmd_11008 (设备路径名查询) */
#define G4MEDIA_OFF_FSYS_MOUNT             0x02b7392cu /* Fsys::Mount 包装器 */
#define G4MEDIA_OFF_FSYS_GET_DRIVE_LETTER  0x02b73a2cu /* Fsys::GetDriveLetter 包装器 */
#define G4MEDIA_OFF_FSYS_GET_DRIVE_INFO    0x02b73a3cu /* Fsys::GetDriveInfo 包装器 */
#define G4MEDIA_OFF_FSYS_GET_DEVICE_INFO   0x02b73b00u /* Fsys::GetDeviceInfo 包装器 */
#define G4MEDIA_OFF_FSYS_GET_FREE_SPACE    0x02b73ce8u /* Fsys::GetFreeSpace 包装器 #1 (0x38B 输出) */
#define G4MEDIA_OFF_FSYS_GET_FREE_SPACE2   0x02b73e80u /* Fsys::GetFreeSpace 包装器 #2 (0x14B avail/total/status) */
#define G4MEDIA_OFF_OSAL_SND_SYNC          0x02bb60bcu /* appFw 同步 MWF 发送封装 (msg, sz, target, cb, wait) */
#define G4MEDIA_OFF_NOTIFY_MEDIA_STATUS    0x02af9e04u /* sequence_still_record::notify_initial_media_status */
#define G4MEDIA_OFF_CHECK_MEDIA_STATUS     0x02af95e8u /* sequence_still_record 内部媒体联锁检查器 */
#define G4MEDIA_OFF_ALLOW_REC_BNE          0x02b8af5eu /* mpr_SetMovieRecParam builder 中 allowRecord 分支 */

/* 五代 appFw.so 全局媒体条目表 (InitMedia @ 0x02b72ca0 填充, 0x02b728c8 检索) */
#define G4MEDIA_OFF_MEDIA_TBL              0x082b86e0u /* 媒体条目数组基址 (每项 0x24 字节) */
#define G4MEDIA_OFF_MEDIA_CNT              0x082b8920u /* 有效条目数量 (uint32_t) */
#define G4MEDIA_MAX_MEDIA_ENTRIES          16u
#define G4MEDIA_DEV_CACHE_CAP              4u

/* Gen4 libObj.so vs Gen5 libOb5.so 媒体属性标志位索引 (二进制交叉实证) */
#define G4MEDIA_ATTR_ALLMEDIAID            0x00u
#define G4MEDIA_ATTR_SLOT_1_G5             0x08u
#define G4MEDIA_ATTR_SLOT_2_G5             0x09u
#define G4MEDIA_ATTR_USE_FSYS              0x10u
#define G4MEDIA_ATTR_USE_MEDIAMOUNT        0x11u
#define G4MEDIA_ATTR_MOVIESTILL            0x20u
#define G4MEDIA_ATTR_PC_APP                0x23u
#define G4MEDIA_ATTR_SIMULATE              0x27u
#define G4MEDIA_ATTR_FIXED                 0x40u
#define G4MEDIA_ATTR_REMOVABLEMEDIA1       0x42u
#define G4MEDIA_ATTR_REMOVABLE             0x45u
#define G4MEDIA_ATTR_ADJ_SLOT_1_G4         0x48u
#define G4MEDIA_ATTR_ADJ_SLOT_2_G4         0x49u

/* 协议与错误码常量 */
#define G4MEDIA_TARGET_MEDIA_DETECT        0x00af816fu /* 四代 libInfraMediaDetect.so MWF 目标 ID */
#define G4MEDIA_CMD_GET_INOUT_STATUS       0x00011002u /* 四代 MediaDetect::GetInOutStatus (min_sz=0x18) */
#define G4MEDIA_CMD_GET_STATUS_G5          0x00011002u /* 五代 MediaMount::GetStatus */
#define G4MEDIA_CMD_GET_STATUS_G4          0x00011003u /* 四代 MediaMount::GetStatus */
#define G4MEDIA_G4_MEDIA_ID_SD_DEFAULT     0x00001000u /* 四代真实 Slot1 SD 卡默认 media_id (0x4000 为 /nondev/simulate) */
#define G4MEDIA_G4_MEDIA_ID_SIMULATE_DEF   0x00004000u /* /nondev/simulate 典型 media_id */
#define G4MEDIA_FALLBACK_DCF_HANDLE        0x40000002u
#define G4MEDIA_ERR_ALREADY_STARTED_G5     0x00000016u /* conv_detect(0x2 = ER_ALREADY_START) = 22 */
#define G4MEDIA_ERR_ALREADY_MOUNT_G5       0x00000024u /* conv(0xa = ER_ALREADY_MOUNT) */
#define G4MEDIA_ERR_UNSUPPORTED_G5         0x0000001bu /* conv(0x1) = 27 */
#define G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G4  0x80000021u /* conv_fsys_err -> 0x2d */
#define G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G5  0x0000002du

/* ========================================================================= */
/* 3. 跨代数据结构体定义                                                      */
/* ========================================================================= */

/** 五代 g_media_tbl 单项布局 (0x24 = 36 字节) */
typedef struct {
    uint32_t media_id;    /* +0x00 */
    uint32_t ev_attr;     /* +0x04 */
    uint32_t media_type;  /* +0x08 (3 为跳过/虚拟项; 0=slotA, 1=slotB) */
    uint32_t handle;      /* +0x0c */
    uint32_t pad10[2];    /* +0x10..+0x17 */
    uint32_t drv_id;      /* +0x18 */
    uint32_t pad1c;       /* +0x1c */
    uint8_t  mounted;     /* +0x20 */
    uint8_t  pad21[3];    /* +0x21..+0x23 */
} g4media_tbl_entry_t;

_Static_assert(sizeof(g4media_tbl_entry_t) == 0x24u, "g4media_tbl_entry_t must be 36 bytes");

/** 五代 GetMediaInfo (0x02b72fc8) 输入结构体 (8 字节) */
typedef struct {
    uint32_t media_id;     /* +0x00 */
    char    *out_dev_name; /* +0x04 (至少 21 字节缓冲区) */
} g4media_get_info_in_t;

/** 五代 GetMediaInfo (0x02b72fc8) 输出结构体 (0x8c 字节) */
typedef struct {
    uint8_t  valid;        /* +0x00 */
    uint8_t  pad1[3];      /* +0x01..+0x03 */
    uint32_t dev_type;     /* +0x04 */
    uint8_t  flags[0x80];  /* +0x08..+0x87 (其中 +0x19 对应 flags[0x11]) */
    uint32_t err;          /* +0x88 */
} g4media_get_info_out_t;

_Static_assert(sizeof(g4media_get_info_out_t) == 0x8cu, "g4media_get_info_out_t must be 0x8c bytes");

/** 五代 GetStatus (0x02b73700) 输出结构体 (0x0c 字节) */
typedef struct {
    uint32_t status;       /* +0x00 */
    uint8_t  mounted;      /* +0x04 */
    uint8_t  badblk;       /* +0x05 */
    uint8_t  wp;           /* +0x06 */
    uint8_t  ro;           /* +0x07 */
    uint32_t drv_id;       /* +0x08 */
} g4media_get_status_out_t;

_Static_assert(sizeof(g4media_get_status_out_t) == 0x0cu, "g4media_get_status_out_t must be 0x0c bytes");

/** 五代 Cmd_11009 (0x02b73800) 输出结构体 (0x14 字节) */
typedef struct {
    uint32_t status;       /* +0x00 (须为 0) */
    uint8_t  ok_flag;      /* +0x04 (须非 0) */
    uint8_t  pad5[3];      /* +0x05..+0x07 */
    uint32_t val8;         /* +0x08 (须 <= 0x63) */
    uint32_t valC;         /* +0x0c (须非 0) */
    uint32_t val10;        /* +0x10 */
} g4media_cmd11009_out_t;

_Static_assert(sizeof(g4media_cmd11009_out_t) == 0x14u, "g4media_cmd11009_out_t must be 0x14 bytes");

/** 五代 Cmd_11008 (0x02b738c8) 输入结构体 */
typedef struct {
    uint32_t media_id;     /* +0x00 */
    char    *out_name;     /* +0x04 (至少 21 字节缓冲区, out_name[20] 须为 0) */
} g4media_cmd11008_in_t;

/** 五代 Fsys_Mount (0x02b7392c) 输入/输出结构体 (实证: +0x00 为 const char *dev_name) */
typedef struct {
    const char *dev_name;  /* +0x00 (如 "/dev/mmca") */
    uint8_t     rw_flag;   /* +0x04 (0->0x100, 非0->0x300) */
    uint8_t     pad5[3];   /* +0x05..+0x07 */
} g4media_fsys_mount_in_t;

typedef struct {
    uint32_t status;       /* +0x00 */
    uint8_t  drv_letter;   /* +0x04 */
    uint8_t  pad5[3];      /* +0x05..+0x07 */
} g4media_fsys_mount_out_t;

/** 五代 Fsys_GetDriveLetter (0x02b73a2c) & Fsys_GetDeviceInfo (0x02b73b00) 输入结构体 */
typedef struct {
    const char *dev_name;  /* +0x00 */
} g4media_fsys_devname_in_t;

/** 五代 Fsys_GetDriveInfo (0x02b73a3c) 与 Fsys_GetDeviceInfo (0x02b73b00) 输出结构体 (0x54 字节) */
typedef struct {
    uint32_t status;            /* +0x00 */
    uint8_t  b4;                /* +0x04 */
    uint8_t  b5;                /* +0x05 */
    uint8_t  b6;                /* +0x06 */
    uint8_t  b7;                /* +0x07 */
    uint32_t media_type;        /* +0x08 */
    uint32_t volume_id;         /* +0x0c */
    char     volume_label[0x40];/* +0x10..+0x4f */
    uint8_t  fs_type_g5;        /* +0x50 (0x40=exFAT, 0x10=FAT, 0x14=0x8200) */
    uint8_t  pad51[3];          /* +0x51..+0x53 */
} g4media_fsys_info_out_t;

_Static_assert(sizeof(g4media_fsys_info_out_t) == 0x54u, "g4media_fsys_info_out_t must be 0x54 bytes");

/** 五代 Fsys_GetFreeSpace #1 (0x02b73ce8) 输出结构体 (0x38 字节) */
typedef struct {
    uint32_t status;
    uint32_t pad4;
    uint64_t bytes_08;
    uint64_t bytes_10;
    uint64_t bytes_18;
    uint64_t bytes_20;
    uint64_t bytes_28;
    uint64_t bytes_30;
} g4media_fsys_freespace_out_t;

_Static_assert(sizeof(g4media_fsys_freespace_out_t) == 0x38u, "g4media_fsys_freespace_out_t must be 0x38 bytes");

/** 五代 Fsys_GetFreeSpace #2 (0x02b73e80) 输出结构体 (严格 0x14 字节: 避免 uint64_t 尾对齐导致 0x18 踩栈) */
typedef struct {
    uint32_t avail_lo; /* +0x00 */
    uint32_t avail_hi; /* +0x04 */
    uint32_t total_lo; /* +0x08 */
    uint32_t total_hi; /* +0x0c */
    uint32_t status;   /* +0x10 */
} g4media_fsys_freespace2_out_t;

_Static_assert(sizeof(g4media_fsys_freespace2_out_t) == 0x14u, "g4media_fsys_freespace2_out_t must be 0x14 bytes");

/** 四代 libInfraFsys.so 导出符号函数表 (真实原型实证对齐) */
typedef uint32_t (*g4media_g4_get_mount_drives_fn_t)(void);
typedef uint8_t  (*g4media_g4_get_drive_letter_fn_t)(const char *dev_name);
typedef int      (*g4media_g4_fsys_mount_fn_t)(const char *dev_name, uint32_t mode, uint8_t *out_drv);
typedef int      (*g4media_g4_fsys_mount4_fn_t)(const char *dev_name, uint32_t mode, uint8_t *out_drv, void *opt);
typedef int      (*g4media_g4_fsys_unmount_fn_t)(uint8_t drv_letter, uint32_t opt);
typedef int      (*g4media_g4_fsys_format_fn_t)(uint8_t drv_letter, uint32_t opt);
typedef int      (*g4media_g4_fsys_drive_info_fn_t)(uint8_t drv_letter, void *g4_buf);
typedef int      (*g4media_g4_fsys_device_info_fn_t)(const char *dev_name, void *g4_buf);
typedef int      (*g4media_g4_fsys_free_fn_t)(uint8_t drv_letter, void *g4_buf);
typedef int      (*g4media_g4_fsys_find_first_fn_t)(const char *pattern, uint32_t attr, void *out_find_info);
typedef int      (*g4media_g4_fsys_find_next_fn_t)(void *find_info);
typedef int      (*g4media_g4_fsys_stat_fn_t)(const char *path, void *out_stat);
typedef int      (*g4media_g4_fsys_open_fn_t)(const char *path, uint32_t *out_fd, uint32_t mode);
typedef int      (*g4media_g4_fsys_close_fn_t)(uint32_t fd);
typedef int      (*g4media_g4_fsys_path_fn_t)(const char *path);
typedef int      (*g4media_g4_fsys_chmod_fn_t)(const char *path, uint32_t mode);
typedef int      (*g4media_g4_fsys_read_fn_t)(uint32_t fd, void *buf, uint32_t len);
typedef int      (*g4media_g4_fsys_write_fn_t)(uint32_t fd, const void *buf, uint32_t len);
typedef int      (*g4media_g4_get_drive_info_from_path_fn_t)(const char *path, void **out_drv);
typedef int      (*g4media_g4_get_device_mutex_id_fn_t)(void *mutex_slot);
typedef void     (*g4media_g4_unlock_device_fn_t)(int mutex_id);
typedef void     (*g4media_g4_set_context_fn_t)(void *ctx);
typedef int      (*g4media_g4_pf2_combine_fn_t)(const char *dst_pf2, const char *src_pf2);
typedef int      (*g4media_g4_pf2_errnum_fn_t)(void);

typedef struct {
    int                                       resolved;
    int                                       available;
    g4media_g4_get_mount_drives_fn_t          get_mount_drives;
    g4media_g4_get_drive_letter_fn_t          get_drive_letter;
    g4media_g4_fsys_mount_fn_t                fsys_mount;
    g4media_g4_fsys_drive_info_fn_t           get_drive_info;
    g4media_g4_fsys_device_info_fn_t          get_device_info;
    g4media_g4_fsys_free_fn_t                 get_free_space;
    g4media_g4_fsys_mount4_fn_t               fsys_mount4;
    g4media_g4_fsys_unmount_fn_t              fsys_unmount;
    g4media_g4_fsys_format_fn_t               fsys_format;
    g4media_g4_fsys_find_first_fn_t           find_first;
    g4media_g4_fsys_find_next_fn_t            find_next;
    g4media_g4_fsys_stat_fn_t                 f_stat;
    g4media_g4_fsys_open_fn_t                 f_open;
    g4media_g4_fsys_close_fn_t                f_close;
    g4media_g4_fsys_path_fn_t                 f_mkdir;
    g4media_g4_fsys_path_fn_t                 f_remove;
    g4media_g4_fsys_chmod_fn_t                f_chmod;
    g4media_g4_fsys_read_fn_t                 f_read;
    g4media_g4_fsys_write_fn_t                f_write;
    g4media_g4_fsys_write_fn_t                f_write_and_flush;
    g4media_g4_get_drive_info_from_path_fn_t  get_drive_info_from_path;
    g4media_g4_get_device_mutex_id_fn_t       get_device_mutex_id;
    g4media_g4_unlock_device_fn_t             unlock_device;
    g4media_g4_set_context_fn_t               set_context;
    g4media_g4_pf2_combine_fn_t               pf2_combine;
    g4media_g4_pf2_errnum_fn_t                pf2_errnum;
} g4media_fsys_api_t;

typedef struct {
    uint32_t media_id;
    uint8_t  drv_letter;
    char     dev_name[32];
} g4media_dev_cache_entry_t;

/** 四代 libInfraMediaDetect.so 0x11002 (GetInOutStatus) 同步 UIPC 消息 (0x30 = 48 字节) */
typedef struct {
    uint32_t cmd;          /* +0x00: 0x00011002 */
    uint16_t ver;          /* +0x04: 1 */
    uint16_t payload_sz;   /* +0x06: 0x18 */
    uint32_t media_id;     /* +0x08 */
    uint32_t err_code;     /* +0x0c */
    uint32_t pad10[2];     /* +0x10..+0x17 */
    uint8_t  hold_flag;    /* +0x18 (out[0]) */
    uint8_t  inserted;     /* +0x19 (out[1]: 1=物理卡在位, 0=空卡槽) */
    uint8_t  media_type;   /* +0x1a (out[2]: 2=MS, 3=SD, 4=SSD) */
    uint8_t  ev_attr;      /* +0x1b (out[3]) */
    uint16_t device_id;    /* +0x1c (out[4..5]: 0xd100=/dev/mmca, 0xd110=/dev/mmcaa) */
    uint8_t  tail[18];     /* +0x1e..+0x2f */
} g4media_inout_status_msg_t;

_Static_assert(sizeof(g4media_inout_status_msg_t) == 0x30u, "g4media_inout_status_msg_t must be 0x30 bytes");

/* 原函数跳板原型 */
typedef void (*g4media_infra_input_cb_t)(int ch, void *ev_ptr);
typedef int  (*g4media_query_inout_fn_t)(uint32_t media_id, uint8_t *out_inserted, uint16_t *out_dev_id);
typedef int  (*g4media_osal_snd_sync_fn_t)(void *msg_buf, uint32_t msg_size, uint32_t target_id, void *cb, uint32_t wait_reply);
typedef void (*g4media_init_media_fn_t)(void);
typedef void (*g4media_get_media_info_fn_t)(g4media_get_info_in_t *in, g4media_get_info_out_t *out);
typedef int  (*g4media_rpc_fn_t)(void *param_in, uint32_t *status_out);
typedef void (*g4media_mount_fn_t)(uint32_t *media_id_in, uint32_t *status_out);
typedef void (*g4media_get_status_fn_t)(uint32_t *media_id_in, g4media_get_status_out_t *out);
typedef void (*g4media_cmd11009_fn_t)(uint32_t *media_id_in, g4media_cmd11009_out_t *out);
typedef void (*g4media_cmd11008_fn_t)(g4media_cmd11008_in_t *in, uint32_t *status_out);
typedef void (*g4media_fsys_mount_fn_t)(g4media_fsys_mount_in_t *in, g4media_fsys_mount_out_t *out);
typedef void (*g4media_fsys_get_drv_letter_fn_t)(g4media_fsys_devname_in_t *in, uint8_t *out_drv);
typedef void (*g4media_fsys_drive_info_fn_t)(uint8_t *drv_letter_ptr, g4media_fsys_info_out_t *out);
typedef void (*g4media_fsys_device_info_fn_t)(g4media_fsys_devname_in_t *in, g4media_fsys_info_out_t *out);
typedef void (*g4media_fsys_freespace_fn_t)(uint8_t *drv_letter_ptr, g4media_fsys_freespace_out_t *out);
typedef void (*g4media_fsys_freespace2_fn_t)(uint8_t *drv_letter_ptr, g4media_fsys_freespace2_out_t *out);
typedef void (*g4media_notify_media_status_fn_t)(void *self, uint32_t slot1, uint32_t slot2);

/* ========================================================================= */
/* 4. 模块内部状态与全局缓存                                                  */
/* ========================================================================= */

static uintptr_t                         g4media_app_base                 = 0;
static uintptr_t                         g4media_mpr_base                 = 0;
static volatile uint32_t                 g4media_bridge_initialized       = 0;
static volatile uint32_t                 g4media_injected_mask            = 0;
/* WBI 回调可能早于文件系统恢复。只标记，等正常 StartInOut 再核对。 */
static volatile uint32_t g4media_recheck_slot1 = 0;
static volatile uint32_t g4media_write_epoch = 0;
static volatile uint32_t g4media_verified_epoch = 0;
static volatile uint64_t g4media_last_wbi_wake_ms = 0ULL;
static volatile uint64_t g4media_unmount_recover_due_ms = 0ULL;
typedef uint64_t (*g4media_mono_ms_fn_t)(void);
static g4media_mono_ms_fn_t g4media_custom_mono_ms = NULL;
static inline uint64_t g4media_mpr_mono_ms(void);
static inline void g4media_mpr_inflight_snapshot(uint32_t *out_op, long *out_tid, uint64_t *out_since_ms);

#define G4MEDIA_WBI_UNMOUNT_GUARD_WINDOW_MS 15000ULL
#define G4MEDIA_UNMOUNT_RECOVER_DELAY_MS    600ULL

static inline void g4media_request_slot1_recheck(void)
{
    __atomic_add_fetch(&g4media_write_epoch, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g4media_recheck_slot1, 1u, __ATOMIC_RELEASE);
}

static inline void g4media_note_wbi_wake(uint64_t now_ms)
{
    __atomic_store_n(&g4media_last_wbi_wake_ms, (now_ms != 0ULL) ? now_ms : 1ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g4media_unmount_recover_due_ms, 0ULL, __ATOMIC_RELEASE);
}

static inline void g4media_cancel_unmount_recovery(void)
{
    __atomic_store_n(&g4media_unmount_recover_due_ms, 0ULL, __ATOMIC_RELEASE);
}

static inline void g4media_arm_post_wake_unmount_recovery(uint32_t opt, uint64_t now_ms)
{
    uint64_t wbi_ms = __atomic_load_n(&g4media_last_wbi_wake_ms, __ATOMIC_ACQUIRE);
    int in_wbi_window = (wbi_ms != 0ULL && now_ms >= wbi_ms &&
                         (now_ms - wbi_ms) <= G4MEDIA_WBI_UNMOUNT_GUARD_WINDOW_MS);
    /* opt==1 为 appFw 收到瞬态 st=0 ex=0x3 后的异常强卸；唤醒窗口内卸载亦纳入自愈核对 */
    if (opt == 1u || in_wbi_window) {
        uint64_t base_ms = (now_ms != 0ULL) ? now_ms : 1ULL;
        __atomic_store_n(&g4media_unmount_recover_due_ms,
                         base_ms + G4MEDIA_UNMOUNT_RECOVER_DELAY_MS, __ATOMIC_RELEASE);
    }
}

static volatile uint32_t                 g4media_slot1_media_id           = G4MEDIA_G4_MEDIA_ID_SD_DEFAULT;
static volatile uint32_t                 g4media_simulate_media_id        = 0u;
static g4media_fsys_api_t                g4media_g4_fsys                  = {0};
static g4media_infra_input_cb_t          g4media_custom_input_cb          = NULL;
static g4media_query_inout_fn_t          g4media_custom_query_inout       = NULL;
static g4media_dev_cache_entry_t         g4media_dev_cache[G4MEDIA_DEV_CACHE_CAP] = {{0}};
static pthread_mutex_t                   g4media_cache_lock               = PTHREAD_MUTEX_INITIALIZER;
typedef void (*g4media_unmount_cb_t)(uint8_t drv_letter);
static g4media_unmount_cb_t              g4media_on_unmount_cb            = NULL;
typedef void (*g4media_pre_mount_mmca_cb_t)(const char *why);
static g4media_pre_mount_mmca_cb_t       g4media_pre_mount_mmca_cb        = NULL;
typedef void (*g4media_movie_rec_evt_cb_t)(uint32_t evt_id, uint32_t err_code);
static g4media_movie_rec_evt_cb_t        g4media_movie_rec_evt_cb         = NULL;
static volatile int                      g4media_enter_rec_synth_on_err   = 0;
static volatile int                      g4media_allow_in_camera_format   = 1;

static inline void g4media_set_allow_in_camera_format(int en)
{
    __atomic_store_n(&g4media_allow_in_camera_format, en ? 1 : 0, __ATOMIC_RELEASE);
}

static inline void g4media_set_enter_rec_synth_on_err(int en)
{
    __atomic_store_n(&g4media_enter_rec_synth_on_err, en ? 1 : 0, __ATOMIC_RELEASE);
}

static inline int g4media_is_enter_rec_benign_rc(int rc)
{
    if (__atomic_load_n(&g4media_enter_rec_synth_on_err, __ATOMIC_ACQUIRE) != 0) {
        return 1;
    }
    return (rc == -1 || (uint32_t)rc == 0x80010002u || rc == -38 || rc == -95);
}

static g4media_init_media_fn_t           g4media_orig_init_media          = NULL;
static g4media_get_media_info_fn_t       g4media_orig_get_media_info      = NULL;
static g4media_rpc_fn_t                  g4media_orig_rpc_11000           = NULL;
static g4media_rpc_fn_t                  g4media_orig_rpc_12001           = NULL;
static g4media_rpc_fn_t                  g4media_orig_rpc_12002           = NULL;
static g4media_mount_fn_t                g4media_orig_mount               = NULL;
static g4media_get_status_fn_t           g4media_orig_get_status          = NULL;
static g4media_cmd11009_fn_t             g4media_orig_cmd_11009           = NULL;
static g4media_cmd11008_fn_t             g4media_orig_cmd_11008           = NULL;
static g4media_fsys_mount_fn_t           g4media_orig_fsys_mount          = NULL;
static g4media_fsys_get_drv_letter_fn_t  g4media_orig_fsys_get_drv_letter = NULL;
static g4media_fsys_drive_info_fn_t      g4media_orig_fsys_get_drive_info = NULL;
static g4media_fsys_device_info_fn_t     g4media_orig_fsys_get_device_info= NULL;
static g4media_fsys_freespace_fn_t       g4media_orig_fsys_get_free_space = NULL;
static g4media_fsys_freespace2_fn_t      g4media_orig_fsys_get_free_space2= NULL;
static g4media_notify_media_status_fn_t  g4media_orig_notify_media_status = NULL;

static const char * const g4media_sd_cand_devs[] = {
    "/dev/mmca",
    "/dev/mmcaa",
    "/dev/mmca1",
    "/dev/mmcab",
    "/dev/msa",
    "/dev/msb"
};
#define G4MEDIA_SD_CAND_COUNT (sizeof(g4media_sd_cand_devs) / sizeof(g4media_sd_cand_devs[0]))

/* ========================================================================= */
/* 5. 内存读写、设备路径缓存与四代 libInfraFsys.so 惰性解析辅助                */
/* ========================================================================= */

static inline int g4media_patch_thumb16(uintptr_t va, uint16_t new_insn, const char *name)
{
    uintptr_t addr = va & ~(uintptr_t)1u;
    uintptr_t page = addr & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u * 2u, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        *(volatile uint16_t *)addr = new_insn;
        __builtin___clear_cache((char *)addr, (char *)addr + 4);
        logf_("G4_MEDIA: patch 16-bit Thumb @ %p (%s) -> 0x%04x 成功", (void *)addr, name, (unsigned)new_insn);
        return 0;
    }
    logf_("G4_MEDIA_WARN: mprotect 失败 @ %p (%s) errno=%d", (void *)addr, name, errno);
    return -1;
}

static inline int g4media_patch_u32(uintptr_t va, uint32_t new_val, const char *name)
{
    uintptr_t addr = va & ~(uintptr_t)3u;
    uintptr_t page = addr & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u * 2u, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        *(volatile uint32_t *)addr = new_val;
        __builtin___clear_cache((char *)addr, (char *)addr + 4);
        logf_("G4_MEDIA: patch u32 @ %p (%s) -> 0x%08x 成功", (void *)addr, name, new_val);
        return 0;
    }
    logf_("G4_MEDIA_WARN: patch u32 mprotect 失败 @ %p (%s) errno=%d", (void *)addr, name, errno);
    return -1;
}

static inline void *g4media_install_tramp8(uintptr_t va, const uint8_t sig[8], void *hook_fn, const char *name)
{
    if (memcmp((const void *)va, sig, 8u) != 0) {
        const uint8_t *b = (const uint8_t *)va;
        logf_("G4_MEDIA_WARN: %s @ %p 签名前言不匹配 (%02x %02x %02x %02x %02x %02x %02x %02x)，跳过挂钩",
              name, (void *)va, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        return NULL;
    }
    void *tramp = make_thumb_trampoline_8(va, hook_fn, name);
    if (tramp) {
        logf_("G4_MEDIA: %s @ %p 跳板安装成功 (tramp=%p)", name, (void *)va, tramp);
    } else {
        logf_("G4_MEDIA_WARN: %s @ %p make_thumb_trampoline_8 返回 NULL", name, (void *)va);
    }
    return tramp;
}

/**
 * @brief 检查指针值是否可能是有效用户态字符串指针 (严防将小整数 media_id 误当指针解引用崩溃)
 */
static inline int g4media_is_plausible_cstr(const char *s)
{
    uintptr_t p = (uintptr_t)s;
    if (p < 0x10000u) {
        return 0;
    }
    return s[0] != '\0';
}

static inline void g4media_copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = 0u;
    while (n + 1u < cap && src[n] != '\0') {
        n++;
    }
    if (n > 0u && dst != src) {
        memmove(dst, src, n);
    }
    dst[n] = '\0';
}

static inline int g4media_is_slot1_dev_name_eligible(const char *dev_name)
{
    if (!dev_name || dev_name[0] == '\0') {
        return 1;
    }
    if (strncmp(dev_name, "/nondev/", 8) == 0 ||
        strncmp(dev_name, "/dev/mmcb", 9) == 0 ||
        strncmp(dev_name, "/dev/mmcc", 9) == 0 ||
        strncmp(dev_name, "/dev/nflash", 11) == 0 ||
        strncmp(dev_name, "/dev/sata", 9) == 0 ||
        strncmp(dev_name, "/dev/sd", 7) == 0 ||
        strncmp(dev_name, "/dev/sr", 7) == 0) {
        return 0;
    }
    return (strncmp(dev_name, "/dev/mmca", 9) == 0 ||
            strcmp(dev_name, "/dev/ms") == 0 ||
            strncmp(dev_name, "/dev/msa", 8) == 0 ||
            strncmp(dev_name, "/dev/msb", 8) == 0);
}

/* Fsys_Mount 的重复挂载回包可能填入空格。不能用非零代替盘符验证。 */
static inline int g4media_drive_in_mask(uint8_t drv, uint32_t mask)
{
    return drv >= 'A' && drv <= 'Z' && (mask & (1u << (drv - 'A'))) != 0u;
}

static inline uint8_t g4media_verified_drive(const g4media_fsys_api_t *api, const char *dev)
{
    if (!api->available || !api->get_drive_letter || !api->get_mount_drives ||
        !dev || !dev[0] || !g4media_is_slot1_dev_name_eligible(dev)) return 0u;
    uint8_t drv = api->get_drive_letter(dev);
    return g4media_drive_in_mask(drv, api->get_mount_drives()) ? drv : 0u;
}

static inline void g4media_cache_clear(uint32_t media_id)
{
    if (media_id == 0u) {
        return;
    }
    pthread_mutex_lock(&g4media_cache_lock);
    for (uint32_t i = 0u; i < G4MEDIA_DEV_CACHE_CAP; i++) {
        if (g4media_dev_cache[i].media_id == media_id) {
            memset(&g4media_dev_cache[i], 0, sizeof(g4media_dev_cache[i]));
        }
    }
    pthread_mutex_unlock(&g4media_cache_lock);
}

static inline void g4media_cache_clear_by_drv(uint8_t drv_letter)
{
    if (drv_letter == 0u) {
        return;
    }
    pthread_mutex_lock(&g4media_cache_lock);
    for (uint32_t i = 0u; i < G4MEDIA_DEV_CACHE_CAP; i++) {
        if (g4media_dev_cache[i].media_id != 0u && g4media_dev_cache[i].drv_letter == drv_letter) {
            memset(&g4media_dev_cache[i], 0, sizeof(g4media_dev_cache[i]));
        }
    }
    pthread_mutex_unlock(&g4media_cache_lock);
}

static inline void g4media_cache_clear_all(void)
{
    pthread_mutex_lock(&g4media_cache_lock);
    memset(g4media_dev_cache, 0, sizeof(g4media_dev_cache));
    pthread_mutex_unlock(&g4media_cache_lock);
}

static inline void g4media_cache_store(uint32_t media_id, const char *dev_name, uint8_t drv_letter)
{
    if (media_id == 0u) {
        return;
    }
    char dev_copy[32];
    int has_dev = 0;
    if (g4media_is_plausible_cstr(dev_name)) {
        g4media_copy_str(dev_copy, sizeof(dev_copy), dev_name);
        has_dev = 1;
    }

    pthread_mutex_lock(&g4media_cache_lock);
    int slot = -1;
    for (uint32_t i = 0u; i < G4MEDIA_DEV_CACHE_CAP; i++) {
        if (g4media_dev_cache[i].media_id == media_id) {
            slot = (int)i;
            break;
        }
        if (slot < 0 && g4media_dev_cache[i].media_id == 0u) {
            slot = (int)i;
        }
    }
    if (slot < 0) {
        slot = 0;
    }
    if (g4media_dev_cache[slot].media_id != media_id)
        memset(&g4media_dev_cache[slot], 0, sizeof(g4media_dev_cache[slot]));
    g4media_dev_cache[slot].media_id = media_id;
    if (drv_letter != 0u) {
        g4media_dev_cache[slot].drv_letter = drv_letter;
    }
    if (has_dev) {
        /* 避免静态默认 "/dev/ms" 覆盖已探明的物理 "/dev/mmca*" 节点 */
        if (!(strcmp(dev_copy, "/dev/ms") == 0 &&
              strncmp(g4media_dev_cache[slot].dev_name, "/dev/mmc", 8) == 0)) {
            if (!drv_letter && strcmp(g4media_dev_cache[slot].dev_name, dev_copy) != 0)
                g4media_dev_cache[slot].drv_letter = 0u;
            g4media_copy_str(g4media_dev_cache[slot].dev_name,
                             sizeof(g4media_dev_cache[slot].dev_name), dev_copy);
        }
    }
    pthread_mutex_unlock(&g4media_cache_lock);
}

static inline int g4media_cache_lookup_copy(uint32_t media_id, g4media_dev_cache_entry_t *out)
{
    if (media_id == 0u || !out) {
        return 0;
    }
    int found = 0;
    pthread_mutex_lock(&g4media_cache_lock);
    for (uint32_t i = 0u; i < G4MEDIA_DEV_CACHE_CAP; i++) {
        if (g4media_dev_cache[i].media_id == media_id) {
            *out = g4media_dev_cache[i];
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g4media_cache_lock);
    return found;
}

/**
 * @brief 惰性解析宿主中已驻留的四代 libInfraFsys.so 导出函数 (QEMU 下不加载并安全置 available=0)
 */
static inline const g4media_fsys_api_t *g4media_resolve_g4_fsys(void)
{
    if (g4media_g4_fsys.resolved) {
        return &g4media_g4_fsys;
    }

    void *h = dlopen("libInfraFsys.so", RTLD_NOLOAD | RTLD_LAZY);
    if (!h) {
        void *probe_sym = dlsym(RTLD_DEFAULT, "Fsys_GetDriveLetter");
        if (probe_sym) {
            Dl_info dli;
            memset(&dli, 0, sizeof(dli));
            if (dladdr(probe_sym, &dli) && dli.dli_fname && strstr(dli.dli_fname, "libInfraFsys")) {
                h = RTLD_DEFAULT;
            }
        }
    }

    if (h) {
        g4media_g4_fsys.get_mount_drives = (g4media_g4_get_mount_drives_fn_t)dlsym(h, "Fsys_GetMountDrives");
        g4media_g4_fsys.get_drive_letter = (g4media_g4_get_drive_letter_fn_t)dlsym(h, "Fsys_GetDriveLetter");
        g4media_g4_fsys.fsys_mount       = (g4media_g4_fsys_mount_fn_t)dlsym(h, "Fsys_Mount");
        g4media_g4_fsys.fsys_mount4      = (g4media_g4_fsys_mount4_fn_t)dlsym(h, "Fsys_Mount");
        g4media_g4_fsys.fsys_unmount     = (g4media_g4_fsys_unmount_fn_t)dlsym(h, "Fsys_Unmount");
        g4media_g4_fsys.fsys_format      = (g4media_g4_fsys_format_fn_t)dlsym(h, "Fsys_FormatV2");
        if (!g4media_g4_fsys.fsys_format) {
            g4media_g4_fsys.fsys_format  = (g4media_g4_fsys_format_fn_t)dlsym(h, "Fsys_Format");
        }
        g4media_g4_fsys.get_drive_info   = (g4media_g4_fsys_drive_info_fn_t)dlsym(h, "Fsys_GetDriveInfo");
        g4media_g4_fsys.get_device_info  = (g4media_g4_fsys_device_info_fn_t)dlsym(h, "Fsys_GetDeviceInfo");
        g4media_g4_fsys.get_free_space   = (g4media_g4_fsys_free_fn_t)dlsym(h, "Fsys_GetFreeSpace");
        g4media_g4_fsys.find_first       = (g4media_g4_fsys_find_first_fn_t)dlsym(h, "Fsys_FindFirst");
        g4media_g4_fsys.find_next        = (g4media_g4_fsys_find_next_fn_t)dlsym(h, "Fsys_FindNext");
        g4media_g4_fsys.f_stat           = (g4media_g4_fsys_stat_fn_t)dlsym(h, "Fsys_Stat");
        g4media_g4_fsys.f_open           = (g4media_g4_fsys_open_fn_t)dlsym(h, "Fsys_Open");
        g4media_g4_fsys.f_close          = (g4media_g4_fsys_close_fn_t)dlsym(h, "Fsys_Close");
        g4media_g4_fsys.f_mkdir          = (g4media_g4_fsys_path_fn_t)dlsym(h, "Fsys_Mkdir");
        g4media_g4_fsys.f_remove         = (g4media_g4_fsys_path_fn_t)dlsym(h, "Fsys_Remove");
        g4media_g4_fsys.f_chmod          = (g4media_g4_fsys_chmod_fn_t)dlsym(h, "Fsys_Chmod");
        g4media_g4_fsys.f_read           = (g4media_g4_fsys_read_fn_t)dlsym(h, "Fsys_Read");
        g4media_g4_fsys.f_write          = (g4media_g4_fsys_write_fn_t)dlsym(h, "Fsys_Write");
        g4media_g4_fsys.f_write_and_flush = (g4media_g4_fsys_write_fn_t)dlsym(h, "Fsys_WriteAndFlush");
        g4media_g4_fsys.get_drive_info_from_path = (g4media_g4_get_drive_info_from_path_fn_t)dlsym(h, "fsys_GetDriveInfoFromPath");
        g4media_g4_fsys.get_device_mutex_id      = (g4media_g4_get_device_mutex_id_fn_t)dlsym(h, "fsys_GetDeviceMutexId");
        g4media_g4_fsys.unlock_device            = (g4media_g4_unlock_device_fn_t)dlsym(h, "fsysDep_UnlockDevice");
        g4media_g4_fsys.set_context              = (g4media_g4_set_context_fn_t)dlsym(h, "fsysDep_SetContext");
        g4media_g4_fsys.pf2_combine              = (g4media_g4_pf2_combine_fn_t)dlsym(h, "pf2_combine");
        g4media_g4_fsys.pf2_errnum               = (g4media_g4_pf2_errnum_fn_t)dlsym(h, "pf2_errnum");
        if (g4media_g4_fsys.get_drive_letter || g4media_g4_fsys.get_mount_drives) {
            g4media_g4_fsys.available = 1;
            logf_("G4_MEDIA: 解析四代 libInfraFsys.so 成功 (Drives=%p Letter=%p Mount=%p DriveInfo=%p DevInfo=%p Free=%p Find=%p Stat=%p Open=%p)",
                  (void *)g4media_g4_fsys.get_mount_drives,
                  (void *)g4media_g4_fsys.get_drive_letter,
                  (void *)g4media_g4_fsys.fsys_mount,
                  (void *)g4media_g4_fsys.get_drive_info,
                  (void *)g4media_g4_fsys.get_device_info,
                  (void *)g4media_g4_fsys.get_free_space,
                  (void *)g4media_g4_fsys.find_first,
                  (void *)g4media_g4_fsys.f_stat,
                  (void *)g4media_g4_fsys.f_open);
        }
    }
    g4media_g4_fsys.resolved = 1;
    return &g4media_g4_fsys;
}

static inline uint32_t g4media_get_slot1_media_id(void)
{
    uint32_t id = g4media_slot1_media_id;
    return (id != 0u) ? id : G4MEDIA_G4_MEDIA_ID_SD_DEFAULT;
}

static inline void g4media_set_slot1_media_id(uint32_t media_id)
{
    if (media_id != 0u && media_id != g4media_simulate_media_id) {
        g4media_slot1_media_id = media_id;
    }
}

static inline uint32_t g4media_get_simulate_media_id(void)
{
    return g4media_simulate_media_id;
}

static inline void g4media_set_simulate_media_id(uint32_t media_id)
{
    if (media_id != 0u) {
        g4media_simulate_media_id = media_id;
    }
}

static inline int g4media_is_simulate_media(uint32_t media_id)
{
    if (media_id == 0u) {
        return 0;
    }
    if (g4media_simulate_media_id != 0u && media_id == g4media_simulate_media_id) {
        return 1;
    }
    if (g4media_app_base) {
        uint32_t cnt = *(const volatile uint32_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_CNT);
        if (cnt > 0u && cnt <= G4MEDIA_MAX_MEDIA_ENTRIES) {
            const g4media_tbl_entry_t *entries =
                (const g4media_tbl_entry_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_TBL);
            for (uint32_t i = 0u; i < cnt; i++) {
                if (entries[i].media_id == media_id) {
                    return (entries[i].media_type == 2u) ? 1 : 0;
                }
            }
        }
    }
    return 0;
}

static inline int g4media_is_allowed_slot1_media(uint32_t media_id)
{
    if (media_id == 0u || g4media_is_simulate_media(media_id)) {
        return 0;
    }
    if (g4media_app_base) {
        uint32_t cnt = *(const volatile uint32_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_CNT);
        if (cnt > 0u && cnt <= G4MEDIA_MAX_MEDIA_ENTRIES) {
            const g4media_tbl_entry_t *entries =
                (const g4media_tbl_entry_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_TBL);
            for (uint32_t i = 0u; i < cnt; i++) {
                if (entries[i].media_id == media_id) {
                    return (entries[i].media_type == 0u) ? 1 : 0;
                }
            }
        }
    }
    return (media_id == g4media_get_slot1_media_id()) ? 1 : 0;
}

/* 已确认卸载或拔卡。只清除 Slot1 的挂载标志，不主动发起挂载。 */
static inline void g4media_slot1_offline(uint32_t media_id)
{
    g4media_request_slot1_recheck();
    g4media_cache_clear(media_id);
    if (!g4media_app_base || media_id != g4media_get_slot1_media_id()) return;
    uint32_t count = *(const volatile uint32_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_CNT);
    if (count > G4MEDIA_MAX_MEDIA_ENTRIES) return;
    g4media_tbl_entry_t *table = (g4media_tbl_entry_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_TBL);
    for (uint32_t i = 0; i < count; ++i) {
        if (table[i].media_id == media_id && table[i].media_type == 0u) {
            __atomic_store_n(&table[i].mounted, 0u, __ATOMIC_RELEASE);
            __sync_and_and_fetch(&g4media_injected_mask, ~(1u << i));
        }
    }
}

static inline const char *g4media_dev_id_to_path(uint16_t dev_id)
{
    switch (dev_id) {
    case 0xd100u: return "/dev/mmca";
    case 0xd110u: return "/dev/mmcaa";
    case 0xd120u: return "/dev/mmcab";
    case 0xd200u: return "/dev/mmcb";
    case 0xd210u: return "/dev/mmcba";
    case 0xd010u: return "/dev/msa";
    case 0xd020u: return "/dev/msb";
    default:      return NULL;
    }
}

/**
 * @brief 向四代 libInfraMediaDetect.so (0x00af816f) 发送同步 0x11002 (GetInOutStatus) 查询物理卡真实在位状态
 *
 * 返回 0 表示 MWF/UIPC 通信成功，out_inserted (1=在位, 0=空槽) 与 out_dev_id (0xd100 等) 有效；
 * 返回负值表示无法查询（如 QEMU 环境或非真机）。
 */
static inline int g4media_query_inout_status_g4(uint32_t media_id,
                                                uint8_t *out_inserted,
                                                uint16_t *out_dev_id)
{
    if (out_inserted) *out_inserted = 0u;
    if (out_dev_id)   *out_dev_id   = 0u;
    if (!g4media_is_allowed_slot1_media(media_id)) {
        return -1;
    }
    if (g4media_custom_query_inout) {
        return g4media_custom_query_inout(media_id, out_inserted, out_dev_id);
    }

    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available || !g4media_app_base) {
        return -2;
    }

    uintptr_t fn_va = g4media_app_base + G4MEDIA_OFF_OSAL_SND_SYNC;
    static const uint8_t sig_snd_sync[8] = { 0x2du, 0xe9u, 0xf0u, 0x47u, 0x84u, 0xb0u, 0x88u, 0x46u };
    if (memcmp((const void *)fn_va, sig_snd_sync, sizeof(sig_snd_sync)) != 0) {
        return -3;
    }

    g4media_inout_status_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.cmd        = G4MEDIA_CMD_GET_INOUT_STATUS; /* 0x00011002 */
    msg.ver        = 1u;
    msg.payload_sz = 0x18u;
    msg.media_id   = media_id;

    g4media_osal_snd_sync_fn_t snd_sync = (g4media_osal_snd_sync_fn_t)(fn_va | 1u);
    int rc = snd_sync(&msg, (uint32_t)sizeof(msg), G4MEDIA_TARGET_MEDIA_DETECT, NULL, 1u);
    if (rc != 0 || msg.err_code != 0u) {
        logf_("G4_MEDIA: GetInOutStatus(0x11002, id=0x%x) 失败 rc=%d err=0x%x",
              media_id, rc, msg.err_code);
        return -4;
    }

    if (out_inserted) *out_inserted = msg.inserted ? 1u : 0u;
    if (out_dev_id)   *out_dev_id   = msg.device_id;
    return 0;
}

/**
 * @brief 通过四代 Fsys_GetDriveLetter(const char *dev_name) 真实探测指定 media_id 是否已挂载并拿到真实盘符/设备名
 *
 * 严禁将 uint32_t media_id 直接传入 Fsys_GetDriveLetter(const char *)！
 * 仅查询合法 Slot1 的已缓存 dev_name 或合法静态 SD 设备字符串；对空槽及 /nondev/simulate 绝不造假。
 */
static inline int g4media_probe_real_sd(uint32_t media_id,
                                        char *out_dev_name,
                                        size_t out_dev_cap,
                                        uint8_t *out_drv_letter)
{
    if (out_drv_letter) {
        *out_drv_letter = 0u;
    }
    if (out_dev_name && out_dev_cap > 0u) {
        out_dev_name[0] = '\0';
    }
    if (!g4media_is_allowed_slot1_media(media_id)) {
        return 0;
    }

    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available || !api->get_drive_letter) {
        return 0;
    }
    uint32_t mask = api->get_mount_drives ? api->get_mount_drives() : 0u;
    if (!mask) {
        return 0;
    }

    g4media_dev_cache_entry_t cached;
    if (g4media_cache_lookup_copy(media_id, &cached) &&
        cached.dev_name[0] != '\0' && g4media_is_slot1_dev_name_eligible(cached.dev_name)) {
        uint8_t drv = api->get_drive_letter(cached.dev_name);
        if (g4media_drive_in_mask(drv, mask)) {
            g4media_cache_store(media_id, cached.dev_name, drv);
            if (out_drv_letter) *out_drv_letter = drv;
            if (out_dev_name && out_dev_cap > 0u) {
                g4media_copy_str(out_dev_name, out_dev_cap, cached.dev_name);
            }
            return 1;
        }
    }

    if (media_id == g4media_get_slot1_media_id()) {
        for (size_t i = 0u; i < G4MEDIA_SD_CAND_COUNT; i++) {
            const char *cand = g4media_sd_cand_devs[i];
            uint8_t drv = api->get_drive_letter(cand);
            if (g4media_drive_in_mask(drv, mask)) {
                g4media_cache_store(media_id, cand, drv);
                if (out_drv_letter) *out_drv_letter = drv;
                if (out_dev_name && out_dev_cap > 0u) {
                    g4media_copy_str(out_dev_name, out_dev_cap, cand);
                }
                return 1;
            }
        }
    }
    return 0;
}

/**
 * @brief 将四代 PrFILE2 文件系统类型字 (0x8300 exFAT / 0x800x FAT 等) 转换为五代 ConvFsType (0x02b72900) 输出
 */
static inline uint8_t g4media_translate_fs_type(uint16_t fs_g4)
{
    if (fs_g4 == 0x8300u || fs_g4 == 0x8101u || fs_g4 == 0x3fffu ||
        (fs_g4 >= 0x8500u && fs_g4 <= 0x8602u)) {
        return 0x40u; /* exFAT */
    }
    if (fs_g4 == 0x8200u) {
        return 0x14u;
    }
    if (fs_g4 == 0u) {
        return 0u;
    }
    return 0x10u; /* FAT16 / FAT32 */
}

/**
 * @brief 简化版四代 Fsys 错误码转换 (对齐 appFw.so @ 0x02b726fc: 0 -> 0, 0x80000021 -> 0x2d, 其余非 0 -> 0x29)
 */
static inline uint32_t g4media_conv_fsys_err(int g4_err)
{
    if (g4_err == 0) {
        return 0u;
    }
    if ((uint32_t)g4_err == G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G4) {
        return G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G5; /* 0x2d */
    }
    return 0x29u;
}

/**
 * @brief 启动及运行期存储栈诊断（仅做合法字符串指针查询与只读观测，杜绝小整数指针崩溃和 errno=30 噪音）
 */
static void g4media_diagnose_storage_state(const char *tag)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available) {
        logf_("G4_MEDIA_DIAG[%s]: libInfraFsys.so 未加载 (QEMU 或非真机环境)", tag);
        return;
    }
    uint32_t slot1_id = g4media_get_slot1_media_id();
    uint32_t drives_mask = api->get_mount_drives ? api->get_mount_drives() : 0u;
    uint8_t drv_mmca  = api->get_drive_letter ? api->get_drive_letter("/dev/mmca")  : 0u;
    uint8_t drv_mmcaa = api->get_drive_letter ? api->get_drive_letter("/dev/mmcaa") : 0u;
    uint8_t drv_mmcb  = api->get_drive_letter ? api->get_drive_letter("/dev/mmcb")  : 0u;
    if (g4media_drive_in_mask(drv_mmca, drives_mask)) {
        g4media_cache_store(slot1_id, "/dev/mmca", drv_mmca);
    } else if (g4media_drive_in_mask(drv_mmcaa, drives_mask)) {
        g4media_cache_store(slot1_id, "/dev/mmcaa", drv_mmcaa);
    }
    logf_("G4_MEDIA_DIAG[%s]: slot1=0x%x sim=0x%x PrFILE2 drives_mask=0x%x, drv(/dev/mmca)=0x%02x('%c'), drv(/dev/mmcaa)=0x%02x('%c'), drv(/dev/mmcb)=0x%02x",
          tag, slot1_id, g4media_get_simulate_media_id(), drives_mask,
          (unsigned)drv_mmca,  (drv_mmca  >= 0x20u && drv_mmca  < 0x7fu) ? (int)drv_mmca  : '.',
          (unsigned)drv_mmcaa, (drv_mmcaa >= 0x20u && drv_mmcaa < 0x7fu) ? (int)drv_mmcaa : '.',
          (unsigned)drv_mmcb);
}

/**
 * @brief 探测四代是否已挂载或底层物理卡确实在位 (v29 零造假版)
 *
 * 严禁使用 GetMediaInfo (0x1000 -> 0x00cf016d) 判在位 (其仅查静态配置表，空槽与 simulate 恒返 valid=1)！
 * 仅在真机宿主存在 libInfraFsys.so 且 media_id 为合法 Slot1 (非 SIMULATE/非空 Slot2) 时探测：
 *  1) 优先查 Fsys_GetDriveLetter(dev_name) != 0 (PrFILE2 已挂载)；
 *  2) 若尚未挂载，向四代 libInfraMediaDetect.so (0x00af816f) 发送同步 0x11002 (GetInOutStatus)，
 *     查询 ThreadRM 底层 mcmn_drv_checkmediaexist 返回的 inserted 字段 (1=物理卡在位, 0=空槽)。
 * 在 QEMU (!api->available)、物理空槽 (inserted==0) 或 /nondev/simulate 下严格返回 0。
 */
static inline int g4media_probe_phys_card_present_in_g4(uint32_t media_id,
                                                      char *out_dev_name,
                                                      size_t out_dev_cap,
                                                      uint8_t *out_drv_letter)
{
    if (out_drv_letter) {
        *out_drv_letter = 0u;
    }
    if (out_dev_name && out_dev_cap > 0u) {
        out_dev_name[0] = '\0';
    }
    if (!g4media_is_allowed_slot1_media(media_id)) {
        return 0;
    }
    if (g4media_probe_real_sd(media_id, out_dev_name, out_dev_cap, out_drv_letter)) {
        return 1;
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available) {
        return 0;
    }

    uint8_t inserted = 0u;
    uint16_t dev_id = 0u;
    if (g4media_query_inout_status_g4(media_id, &inserted, &dev_id) == 0) {
        if (inserted != 0u) {
            const char *mapped = g4media_dev_id_to_path(dev_id);
            const char *chosen = NULL;
            g4media_dev_cache_entry_t c;
            if (mapped && mapped[0] != '\0') {
                chosen = mapped;
            } else if (g4media_cache_lookup_copy(media_id, &c) &&
                       c.dev_name[0] != '\0' && strncmp(c.dev_name, "/nondev/", 8) != 0) {
                chosen = c.dev_name;
            } else {
                chosen = "/dev/mmca";
            }
            g4media_cache_store(media_id, chosen, 0u);
            if (out_dev_name && out_dev_cap > 0u) {
                g4media_copy_str(out_dev_name, out_dev_cap, chosen);
            }
            logf_("G4_MEDIA: GetInOutStatus(0x11002, id=0x%x) 确认物理卡在位 (inserted=1 dev_id=0x%04x -> '%s')",
                  media_id, (unsigned)dev_id, chosen);
            return 1;
        }
        /* 热拔卡 (inserted==0) 时立即清除旧设备名与盘符缓存，防止换卡后误用旧节点 */
        g4media_slot1_offline(media_id);
    }
    return 0;
}

/**
 * @brief 获取某个在位 media_id 的最佳四代设备名 (用于 Cmd_11008 / Fsys_Mount / Fsys_GetDeviceInfo)
 */
static inline const char *g4media_pick_dev_name_for_media(uint32_t media_id, char *buf, size_t cap)
{
    if (!buf || cap == 0u) {
        return "";
    }
    buf[0] = '\0';
    if (!g4media_is_allowed_slot1_media(media_id)) {
        return "";
    }
    if (g4media_probe_phys_card_present_in_g4(media_id, buf, cap, NULL) && buf[0] != '\0') {
        return buf;
    }
    g4media_dev_cache_entry_t c;
    if (g4media_cache_lookup_copy(media_id, &c) &&
        c.dev_name[0] != '\0' && strncmp(c.dev_name, "/nondev/", 8) != 0) {
        g4media_copy_str(buf, cap, c.dev_name);
        return buf;
    }
    if (media_id == g4media_get_slot1_media_id()) {
        g4media_copy_str(buf, cap, "/dev/mmca");
        return buf;
    }
    return "";
}

/**
 * @brief 主动检索五代 g_media_tbl 并投递缺失的 MEDIA_IN 事件至 appFw+0x02b72acc，唤醒 sequence_media_mount
 */
static void g4media_inject_media_in_if_ready(uint32_t media_id)
{
    if (!g4media_app_base || !g4media_is_allowed_slot1_media(media_id)) {
        return;
    }
    uint8_t drv = 0u;
    char dev_name[32];
    memset(dev_name, 0, sizeof(dev_name));
    if (!g4media_probe_phys_card_present_in_g4(media_id, dev_name, sizeof(dev_name), &drv)) {
        logf_("G4_MEDIA: StartInOut(0x%x) 四代未检测到有效盘符或物理卡在位，绝不投递假 MEDIA_IN", media_id);
        return;
    }

    uintptr_t cnt_va = g4media_app_base + G4MEDIA_OFF_MEDIA_CNT;
    uintptr_t tbl_va = g4media_app_base + G4MEDIA_OFF_MEDIA_TBL;
    uint32_t cnt = *(const volatile uint32_t *)cnt_va;
    if (cnt == 0u || cnt > G4MEDIA_MAX_MEDIA_ENTRIES) {
        logf_("G4_MEDIA_WARN: g_media_cnt=%u 异常 (超出 [1..%u])，跳过 MEDIA_IN 注入",
              cnt, G4MEDIA_MAX_MEDIA_ENTRIES);
        return;
    }

    const g4media_tbl_entry_t *entries = (const g4media_tbl_entry_t *)tbl_va;
    int found_idx = -1;
    for (uint32_t i = 0u; i < cnt; i++) {
        logf_("G4_MEDIA_TBL[%u]: id=0x%x attr=0x%x type=%u drv_id=%u mounted=%u",
              i, entries[i].media_id, entries[i].ev_attr, entries[i].media_type,
              entries[i].drv_id, (unsigned)entries[i].mounted);
        if (entries[i].media_id == media_id && entries[i].media_type == 0u) {
            found_idx = (int)i;
        }
    }

    if (found_idx < 0) {
        logf_("G4_MEDIA_WARN: g_media_tbl 中未找到有效 Slot1 media_id=0x%x，无法注入 MEDIA_IN",
              media_id);
        return;
    }

    uintptr_t cb_va = g4media_app_base + G4MEDIA_OFF_INFRA_INPUT_CB;
    static const uint8_t sig_in_cb[8] = { 0xb0u, 0xb5u, 0x0cu, 0x46u, 0x0du, 0x68u, 0x00u, 0xafu };
    if (memcmp((const void *)cb_va, sig_in_cb, sizeof(sig_in_cb)) != 0) {
        logf_("G4_MEDIA_WARN: InfraInputCb @ %p 签名不匹配，无法安全投递 MEDIA_IN", (void *)cb_va);
        return;
    }

    uint32_t bit = 1u << (uint32_t)found_idx;
    int retry = __atomic_exchange_n(&g4media_recheck_slot1, 0u, __ATOMIC_ACQ_REL) && drv == 0u;
    uint32_t previous = __sync_fetch_and_or(&g4media_injected_mask, bit);
    if (!retry && (previous & bit)) {
        logf_("G4_MEDIA: media_id=0x%x (logical=%d) 本轮已投递过 MEDIA_IN，跳过重复注入",
              media_id, found_idx + 1);
        return;
    }

    g4media_infra_input_cb_t cb_fn = g4media_custom_input_cb
        ? g4media_custom_input_cb
        : (g4media_infra_input_cb_t)(cb_va | 1u);
    uint32_t ev[4] = { (uint32_t)(found_idx + 1), 0u, 1u, 0x7fffffffu };
    logf_("G4_MEDIA: 真实 SD 卡 (media_id=0x%x, dev='%s', drv=0x%02x'%c') 触发五代 MEDIA_IN -> cb(logical=%u, st=1)",
          media_id, dev_name, (unsigned)drv, (drv >= 0x20u && drv < 0x7fu) ? (int)drv : '.', ev[0]);
    cb_fn(0, ev);
}

/**
 * @brief 过滤冷启动 StartInOut 1~2ms 竞态及休眠唤醒 StartTemp 产生的伪拔卡 MEDIA_OUT (cb=2, logical=1, st=0)
 *
 * 严格直查底层 0x11002 GetInOutStatus 物理卡槽微动开关 (inserted)，不查 PrFILE2 挂载盘符缓存：
 *  - inserted == 1（物理 SD 卡仍在槽内）且非机内格式化/非关机：吞掉伪 MEDIA_OUT，返回 1；
 *  - inserted == 0（用户真拔卡）：立即将 Slot1 置离线并原样放行 MEDIA_OUT，返回 0。
 */
static inline int g4media_should_swallow_spurious_media_out(uint32_t logical_slot,
                                                            int32_t status,
                                                            int is_poweroff)
{
    if (logical_slot != 1u || status != 0 || is_poweroff != 0) {
        return 0;
    }
    uint32_t mpr_op = 0u;
    g4media_mpr_inflight_snapshot(&mpr_op, NULL, NULL);
    if (mpr_op == 13u) {
        return 0; /* 机内格式化期间严禁拦截原厂卸载事件 */
    }
    uint32_t s1_id = g4media_get_slot1_media_id();
    uint8_t inserted = 0u;
    uint16_t dev_id = 0u;
    int qrc = g4media_query_inout_status_g4(s1_id, &inserted, &dev_id);
    if (qrc != 0) {
        return 0;
    }
    if (inserted != 0u) {
        logf_("G4_MEDIA: 拦截伪拔卡 MEDIA_OUT(logical=%u, st=0): GetInOutStatus(0x11002, id=0x%x) 确认物理卡仍在槽内 (inserted=1, dev_id=0x%04x)",
              logical_slot, s1_id, (unsigned)dev_id);
        return 1;
    }
    g4media_slot1_offline(s1_id);
    return 0;
}

/* ========================================================================= */
/* 6. Hook 函数实现                                                           */
/* ========================================================================= */

/** 0. InitMedia (0x02b72ca0) — 跨代修正 Gen4 flags[0x48]/[0x49] -> Slot1/Slot2 分类并捕获真实 media_id */
static void g4media_hook_init_media(void)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    static int g4media_libobj_present = -1;
    if (api->available == 0 && g4media_libobj_present < 0) {
        void *h_obj = dlopen("libObj.so", RTLD_NOLOAD | RTLD_LAZY);
        if (h_obj != NULL) {
            dlclose(h_obj);
            g4media_libobj_present = 1;
        } else {
            g4media_libobj_present = 0;
        }
    }
    int is_g4_host = (api->available != 0) || (g4media_libobj_present == 1);

    if (g4media_app_base && is_g4_host) {
        uintptr_t insn1 = g4media_app_base + G4MEDIA_OFF_INIT_FLAG_SLOT1_INSN;
        uintptr_t insn2 = g4media_app_base + G4MEDIA_OFF_INIT_FLAG_SLOT2_INSN;
        /* ldrb.w r3, [r7, #0x68] = 97 f8 68 30 -> 改为 #0xa8 (flags[0x48] ADJ_SLOT_1) */
        if (*(const volatile uint16_t *)insn1 == 0xf897u &&
            *(const volatile uint16_t *)(insn1 + 2u) == 0x3068u) {
            g4media_patch_thumb16(insn1 + 2u, 0x30a8u, "InitMedia:flags[0x08]->flags[0x48]");
        }
        /* ldrb.w r3, [r7, #0x69] = 97 f8 69 30 -> 改为 #0xa9 (flags[0x49] ADJ_SLOT_2) */
        if (*(const volatile uint16_t *)insn2 == 0xf897u &&
            *(const volatile uint16_t *)(insn2 + 2u) == 0x3069u) {
            g4media_patch_thumb16(insn2 + 2u, 0x30a9u, "InitMedia:flags[0x09]->flags[0x49]");
        }
    }

    if (g4media_orig_init_media) {
        g4media_orig_init_media();
    }

    if (!g4media_app_base) {
        return;
    }

    uint32_t cnt = *(const volatile uint32_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_CNT);
    if (cnt == 0u || cnt > G4MEDIA_MAX_MEDIA_ENTRIES) {
        logf_("G4_MEDIA_WARN: InitMedia 完成但 g_media_cnt=%u 异常", cnt);
        return;
    }

    g4media_tbl_entry_t *entries = (g4media_tbl_entry_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_TBL);
    uint32_t primary_slot1_id = 0u;
    uint32_t fallback_slot1_id = 0u;
    for (uint32_t i = 0u; i < cnt; i++) {
        char dev_buf[32];
        memset(dev_buf, 0, sizeof(dev_buf));
        g4media_get_info_out_t info;
        memset(&info, 0, sizeof(info));

        if (g4media_orig_get_media_info) {
            g4media_get_info_in_t req = { entries[i].media_id, dev_buf };
            g4media_orig_get_media_info(&req, &info);
        }

        if (info.err == 0u && info.valid != 0u) {
            if (info.flags[G4MEDIA_ATTR_SIMULATE] != 0u || strncmp(dev_buf, "/nondev/", 8) == 0) {
                if (info.flags[G4MEDIA_ATTR_SIMULATE] != 0u || strcmp(dev_buf, "/nondev/simulate") == 0) {
                    g4media_set_simulate_media_id(entries[i].media_id);
                }
                if (entries[i].media_type == 0u || entries[i].media_type == 1u) {
                    entries[i].media_type = 2u; /* 严禁 /nondev/ 节点混为卡槽 */
                }
            } else if (info.flags[G4MEDIA_ATTR_FIXED] == 0u &&
                       info.flags[G4MEDIA_ATTR_PC_APP] == 0u &&
                       (info.flags[G4MEDIA_ATTR_SLOT_1_G5] != 0u ||
                        info.flags[G4MEDIA_ATTR_ADJ_SLOT_1_G4] != 0u ||
                        info.flags[G4MEDIA_ATTR_REMOVABLEMEDIA1] != 0u)) {
                if (entries[i].media_type == 3u) {
                    entries[i].media_type = 0u;
                }
                if (entries[i].media_type == 0u) {
                    if (info.flags[G4MEDIA_ATTR_SLOT_1_G5] != 0u ||
                        info.flags[G4MEDIA_ATTR_ADJ_SLOT_1_G4] != 0u) {
                        if (primary_slot1_id == 0u) {
                            primary_slot1_id = entries[i].media_id;
                        }
                    } else if (fallback_slot1_id == 0u) {
                        fallback_slot1_id = entries[i].media_id;
                    }
                    if (dev_buf[0] != '\0') {
                        g4media_cache_store(entries[i].media_id, dev_buf, 0u);
                    }
                }
            } else if (entries[i].media_type == 0u) {
                if (fallback_slot1_id == 0u) {
                    fallback_slot1_id = entries[i].media_id;
                }
                if (dev_buf[0] != '\0') {
                    g4media_cache_store(entries[i].media_id, dev_buf, 0u);
                }
            }
        } else if (entries[i].media_type == 0u && fallback_slot1_id == 0u) {
            fallback_slot1_id = entries[i].media_id;
        }

        logf_("G4_MEDIA_INIT[%u]: id=0x%x ev_attr=0x%x type=%u handle=0x%x dev='%s'",
              i, entries[i].media_id, entries[i].ev_attr, entries[i].media_type,
              entries[i].handle, dev_buf);
    }
    if (primary_slot1_id != 0u) {
        g4media_set_slot1_media_id(primary_slot1_id);
    } else if (fallback_slot1_id != 0u) {
        g4media_set_slot1_media_id(fallback_slot1_id);
    }
    logf_("G4_MEDIA: InitMedia 校准完毕 -> slot1_id=0x%x simulate_id=0x%x",
          g4media_get_slot1_media_id(), g4media_get_simulate_media_id());
}

/** 1. StartInOut (0x02b730b8, Cmd 0x11000) */
static int g4media_hook_rpc_11000(void *param_in, uint32_t *status_out)
{
    uint32_t slot_val = param_in ? *(const volatile uint32_t *)param_in : 0u;
    logf_("G4_MEDIA: StartInOut(0x11000) 进入: slot_val=0x%x", slot_val);
    g4media_diagnose_storage_state("StartInOut");

    int rc = 0;
    if (g4media_orig_rpc_11000) {
        rc = g4media_orig_rpc_11000(param_in, status_out);
        logf_("G4_MEDIA: StartInOut 原函数返回: rc=%d, status_out=%u",
              rc, status_out ? *status_out : 0xffffffffu);
    } else if (status_out) {
        *status_out = 0u;
    }

    int phys_present = g4media_probe_phys_card_present_in_g4(slot_val, NULL, 0u, NULL);
    if (status_out && *status_out != 0u) {
        if (phys_present) {
            logf_("G4_MEDIA: StartInOut(0x%x) 原返回 status=%u，四代真实有卡，旁路置 status=0",
                  slot_val, *status_out);
            *status_out = 0u;
        } else if (*status_out == G4MEDIA_ERR_ALREADY_STARTED_G5 &&
                   g4media_is_allowed_slot1_media(slot_val)) {
            /* 四代 ThreadRM 已提前 StartInOut(0x1000) 导致返回 ER_ALREADY_START(2->22)，空槽也须置 0 防 FATAL 断言，但绝不投递 MEDIA_IN */
            logf_("G4_MEDIA: StartInOut(0x%x) 四代已启动监听 (status=22) 且当前空槽，置 status=0 但绝不注 MEDIA_IN",
                  slot_val);
            *status_out = 0u;
        }
    }

    if (phys_present) {
        g4media_inject_media_in_if_ready(slot_val);
    }
    /* 仅 GetInOutStatus 明确返回空槽时才失效，查询失败不等于拔卡。 */
    return rc;
}

/** 2. StartTemp (0x02b73424, Cmd 0x12001) */
static int g4media_hook_rpc_12001(void *param_in, uint32_t *status_out)
{
    uint32_t slot_val = param_in ? *(const volatile uint32_t *)param_in : 0u;
    int rc = 0;
    if (g4media_orig_rpc_12001) {
        rc = g4media_orig_rpc_12001(param_in, status_out);
    } else if (status_out) {
        *status_out = 0u;
    }
    logf_("G4_MEDIA: StartTemp(0x12001, slot=0x%x) -> rc=%d, status=%u",
          slot_val, rc, status_out ? *status_out : 0xffffffffu);
    if (status_out && *status_out != 0u &&
        g4media_probe_phys_card_present_in_g4(slot_val, NULL, 0u, NULL)) {
        *status_out = 0u;
    }
    return rc;
}

/** 3. StopTemp (0x02b734d8, Cmd 0x12002) */
static int g4media_hook_rpc_12002(void *param_in, uint32_t *status_out)
{
    uint32_t slot_val = param_in ? *(const volatile uint32_t *)param_in : 0u;
    int rc = 0;
    if (g4media_orig_rpc_12002) {
        rc = g4media_orig_rpc_12002(param_in, status_out);
    } else if (status_out) {
        *status_out = 0u;
    }
    logf_("G4_MEDIA: StopTemp(0x12002, slot=0x%x) -> rc=%d, status=%u",
          slot_val, rc, status_out ? *status_out : 0xffffffffu);
    if (status_out && *status_out != 0u &&
        g4media_probe_phys_card_present_in_g4(slot_val, NULL, 0u, NULL)) {
        *status_out = 0u;
    }
    return rc;
}

/** 4. GetMediaInfo (0x02b72fc8) — 输入 { media_id, out_dev_name } */
static void g4media_hook_get_media_info(g4media_get_info_in_t *in, g4media_get_info_out_t *out)
{
    uint32_t media_id = in ? in->media_id : 0u;
    char safe_dev_buf[32];
    memset(safe_dev_buf, 0, sizeof(safe_dev_buf));

    g4media_get_info_in_t local_in;
    local_in.media_id = media_id;
    local_in.out_dev_name = (in && in->out_dev_name) ? in->out_dev_name : safe_dev_buf;
    if (local_in.out_dev_name) {
        local_in.out_dev_name[0] = '\0';
    }

    if (g4media_orig_get_media_info) {
        g4media_orig_get_media_info(&local_in, out);
    }
    if (!out) {
        return;
    }

    const char *got_name = local_in.out_dev_name ? local_in.out_dev_name : "";
    int is_sim = (out->flags[G4MEDIA_ATTR_SIMULATE] != 0u ||
                  strncmp(got_name, "/nondev/", 8) == 0 ||
                  g4media_is_simulate_media(media_id));
    if (is_sim) {
        if (out->flags[G4MEDIA_ATTR_SIMULATE] != 0u || strcmp(got_name, "/nondev/simulate") == 0) {
            g4media_set_simulate_media_id(media_id);
        }
        /* 严禁对 SIMULATE 或 /nondev/ 设备翻译 SLOT_1 或缓存成 SD 设备 */
        out->flags[G4MEDIA_ATTR_SLOT_1_G5] = 0u;
        out->flags[G4MEDIA_ATTR_SLOT_2_G5] = 0u;
        logf_("G4_MEDIA: GetMediaInfo(0x%x, SIMULATE) 原返回: err=%u valid=%u dev='%s' f27=%u",
              media_id, out->err, (unsigned)out->valid, got_name, (unsigned)out->flags[G4MEDIA_ATTR_SIMULATE]);
        return;
    }

    if (out->err == 0u && out->valid != 0u && got_name[0] != '\0') {
        g4media_cache_store(media_id, got_name, 0u);
    }

    /* 跨代静态属性位翻译：Gen4 ADJ_SLOT_1(0x48)/ADJ_SLOT_2(0x49) -> Gen5 SLOT_1(0x08)/SLOT_2(0x09) */
    if (out->err == 0u && out->valid != 0u && out->flags[G4MEDIA_ATTR_FIXED] == 0u) {
        if (out->flags[G4MEDIA_ATTR_ADJ_SLOT_1_G4] != 0u && out->flags[G4MEDIA_ATTR_SLOT_1_G5] == 0u) {
            out->flags[G4MEDIA_ATTR_SLOT_1_G5] = 1u;
        }
        if (out->flags[G4MEDIA_ATTR_ADJ_SLOT_2_G4] != 0u && out->flags[G4MEDIA_ATTR_SLOT_2_G5] == 0u) {
            out->flags[G4MEDIA_ATTR_SLOT_2_G5] = 1u;
        }
        if (out->flags[G4MEDIA_ATTR_SLOT_1_G5] != 0u && out->flags[G4MEDIA_ATTR_PC_APP] == 0u) {
            g4media_set_slot1_media_id(media_id);
        }
    }

    logf_("G4_MEDIA: GetMediaInfo(0x%x) 原返回: err=%u valid=%u dev='%s' dev_type=%u f08=%u f48=%u f11(0x19)=%u",
          media_id, out->err, (unsigned)out->valid, got_name, out->dev_type,
          (unsigned)out->flags[G4MEDIA_ATTR_SLOT_1_G5],
          (unsigned)out->flags[G4MEDIA_ATTR_ADJ_SLOT_1_G4],
          (unsigned)out->flags[G4MEDIA_ATTR_USE_MEDIAMOUNT]);

    /* 若四代真实物理卡在位 (Fsys 已挂或 GetInOutStatus 在位)，确保 exec_mount 所需字段及真实设备名就绪 */
    char phys_dev[32];
    if (g4media_probe_phys_card_present_in_g4(media_id, phys_dev, sizeof(phys_dev), NULL)) {
        out->err = 0u;
        out->valid = 1u;
        if (out->dev_type == 0u) {
            out->dev_type = 2u; /* SD */
        }
        out->flags[G4MEDIA_ATTR_USE_MEDIAMOUNT] = 1u; /* offset +0x19 in struct */
        out->flags[G4MEDIA_ATTR_SLOT_1_G5] = 1u;
        if (phys_dev[0] != '\0') {
            if (in && in->out_dev_name && strcmp(in->out_dev_name, phys_dev) != 0) {
                g4media_copy_str(in->out_dev_name, 21u, phys_dev);
            }
            g4media_cache_store(media_id, phys_dev, 0u);
        }
    } else if (out->err == 0u && out->valid != 0u && g4media_is_allowed_slot1_media(media_id)) {
        if (out->dev_type == 0u) {
            out->dev_type = 2u;
        }
        if (out->flags[G4MEDIA_ATTR_USE_MEDIAMOUNT] == 0u) {
            out->flags[G4MEDIA_ATTR_USE_MEDIAMOUNT] = 1u;
        }
    }
}

/** 5. Mount (0x02b7358c) */
static void g4media_hook_mount(uint32_t *media_id_in, uint32_t *status_out)
{
    uint32_t media_id = media_id_in ? *media_id_in : 0u;
    if (g4media_orig_mount) {
        g4media_orig_mount(media_id_in, status_out);
    } else if (status_out) {
        *status_out = 0u;
    }
    uint32_t st = status_out ? *status_out : 0u;
    uint8_t drv = 0u;
    int phys_ok = g4media_probe_phys_card_present_in_g4(media_id, NULL, 0u, &drv);
    logf_("G4_MEDIA: Mount(0x%x) 原返回 status=%u (phys_ok=%d, drv=0x%02x)",
          media_id, st, phys_ok, (unsigned)drv);

    /* 24c181b BOOTPR_1: status=35 在 Fsys_Mount 之前。允许继续握手，但不提前声明挂载。 */
    if (phys_ok && (st == 0u || st == 35u || st == G4MEDIA_ERR_ALREADY_MOUNT_G5)) {
        int mounted = drv >= 'A' && drv <= 'Z';
        if (mounted && g4media_app_base) {
            uint32_t cnt = *(const volatile uint32_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_CNT);
            if (cnt > 0u && cnt <= G4MEDIA_MAX_MEDIA_ENTRIES) {
                g4media_tbl_entry_t *entries = (g4media_tbl_entry_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_TBL);
                for (uint32_t i = 0u; i < cnt; i++) {
                    if (entries[i].media_id == media_id) {
                        entries[i].mounted = 1u;
                        break;
                    }
                }
            }
        }
        if (status_out && st != 0u) {
            *status_out = 0u;
            logf_("G4_MEDIA: Mount(0x%x) 兼容握手，将 status=%u 归一为 0", media_id, st);
        }
    }
}

/** 6. GetStatus (0x02b73700) — 已将命令字字面量从 0x11002 修补为 0x11003 */
static void g4media_hook_get_status(uint32_t *media_id_in, g4media_get_status_out_t *out)
{
    uint32_t media_id = media_id_in ? *media_id_in : 0u;
    if (g4media_orig_get_status) {
        g4media_orig_get_status(media_id_in, out);
    }
    if (!out) {
        return;
    }
    logf_("G4_MEDIA: GetStatus(0x%x, 0x11003) 原返回: status=%u mounted=%u bad=%u wp=%u ro=%u drv=%u",
          media_id, out->status, (unsigned)out->mounted, (unsigned)out->badblk,
          (unsigned)out->wp, (unsigned)out->ro, out->drv_id);

    uint8_t real_drv = 0u;
    if (g4media_probe_real_sd(media_id, NULL, 0u, &real_drv) && real_drv >= (uint8_t)'A' && real_drv <= (uint8_t)'Z') {
        /* 盘符在线不能排除坏块、写保护或其它介质错误。 */
        if (out->badblk || out->wp || out->ro ||
            (out->status != 0u && out->status != G4MEDIA_ERR_UNSUPPORTED_G5 && out->status != 37u)) return;
        if (out->status != 0u || out->mounted == 0u) {
            out->status = 0u;
            out->mounted = 1u;
            logf_("G4_MEDIA: GetStatus(0x%x) 四代 PrFILE2 真实挂载在线(drv='%c' 0x%02x)，补全 status=0 mounted=1",
                  media_id, (char)real_drv, (unsigned)real_drv);
        }
        if (out->drv_id == 0u && g4media_app_base) {
            uint32_t cnt = *(const volatile uint32_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_CNT);
            if (cnt > 0u && cnt <= G4MEDIA_MAX_MEDIA_ENTRIES) {
                const g4media_tbl_entry_t *entries = (const g4media_tbl_entry_t *)(g4media_app_base + G4MEDIA_OFF_MEDIA_TBL);
                for (uint32_t i = 0u; i < cnt; i++) {
                    if (entries[i].media_id == media_id && entries[i].drv_id != 0u) {
                        out->drv_id = entries[i].drv_id;
                        break;
                    }
                }
            }
        }
    } else if (out->mounted != 0u) {
        /* Fsys_Mount 尚未完成分配真实盘符时，禁止提前报 mounted=1，避免上层拿无效盘符调 GetFreeSpace(0x80000040) 与重复挂载 */
        logf_("G4_MEDIA: GetStatus(0x%x) 真实盘符未就绪(real_drv=0x%02x)，保持 mounted=0 (原 status=%u mounted=%u)",
              media_id, (unsigned)real_drv, out->status, (unsigned)out->mounted);
        out->mounted = 0u;
    }
}

/** 7. Cmd_11009 (0x02b73800) — exec_mount 调用 Fsys_Mount 前的 MediaMount 预检 */
static void g4media_hook_cmd_11009(uint32_t *media_id_in, g4media_cmd11009_out_t *out)
{
    uint32_t media_id = media_id_in ? *media_id_in : 0u;
    uint8_t drv = 0u;
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();

    if (!api->available) {
        if (g4media_orig_cmd_11009) {
            g4media_orig_cmd_11009(media_id_in, out);
        } else if (out) {
            memset(out, 0, sizeof(*out));
        }
        return;
    }

    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (g4media_probe_phys_card_present_in_g4(media_id, NULL, 0u, &drv)) {
        if (out) {
            out->status  = 0u;
            out->ok_flag = 1u;
            out->val8    = 0u; /* <= 0x63 */
            out->valC    = 1u; /* != 0 */
            out->val10   = 0u; /* valC >= val10 -> OK */
        }
        logf_("G4_MEDIA: Cmd_11009(0x%x) 真卡在线 (drv=0x%02x)，跨代应答 status=0 ok=1",
              media_id, (unsigned)drv);
        return;
    }

    /* 未检测到真卡：透传原函数返回错误，绝不造假 */
    if (g4media_orig_cmd_11009) {
        g4media_orig_cmd_11009(media_id_in, out);
    } else if (out) {
        out->status = G4MEDIA_ERR_UNSUPPORTED_G5;
    }
    logf_("G4_MEDIA: Cmd_11009(0x%x) 无真卡，保持 status=%u",
          media_id, out ? out->status : 0xffffffffu);
}

/** 8. Cmd_11008 (0x02b738c8) — MediaMount 设备路径名查询 (输出 "/dev/mmca" 等设备名, 绝非 "A:\\") */
static void g4media_hook_cmd_11008(g4media_cmd11008_in_t *in, uint32_t *status_out)
{
    uint32_t media_id = in ? in->media_id : 0u;
    if (g4media_orig_cmd_11008) {
        g4media_orig_cmd_11008(in, status_out);
    } else if (status_out) {
        *status_out = 0u;
    }

    uint32_t st = status_out ? *status_out : 0u;
    char dev_buf[32];
    if (st == 0u && in && in->out_name && in->out_name[0] != '\0') {
        if (!g4media_is_simulate_media(media_id) && strncmp(in->out_name, "/nondev/", 8) != 0) {
            if (strcmp(in->out_name, "/dev/ms") == 0 &&
                g4media_probe_phys_card_present_in_g4(media_id, dev_buf, sizeof(dev_buf), NULL) &&
                dev_buf[0] != '\0' && strcmp(dev_buf, "/dev/ms") != 0) {
                memset(in->out_name, 0, 21u);
                g4media_copy_str(in->out_name, 20u, dev_buf);
            }
            g4media_cache_store(media_id, in->out_name, 0u);
        }
        return;
    }

    if (st != 0u && g4media_probe_phys_card_present_in_g4(media_id, dev_buf, sizeof(dev_buf), NULL)) {
        const char *picked = (dev_buf[0] != '\0') ? dev_buf : g4media_pick_dev_name_for_media(media_id, dev_buf, sizeof(dev_buf));
        if (picked[0] != '\0') {
            if (in && in->out_name) {
                /* 严格满足 0x02b729b4 检查 (strlen <= 19, 第 20 字节为 0 避免 0x02bc3174 断言) */
                memset(in->out_name, 0, 21u);
                g4media_copy_str(in->out_name, 20u, picked);
            }
            if (status_out) {
                *status_out = 0u;
            }
            logf_("G4_MEDIA: Cmd_11008(0x%x) 跨代适配 (原 status=%u -> 0, dev_name='%s')",
                  media_id, st, (in && in->out_name) ? in->out_name : "");
        }
    } else if (st != 0u && in && in->out_name) {
        memset(in->out_name, 0, 21u);
    }
}

/** 9..12. PrFILE2 / Fsys_* 跨代翻译钩子已拆分至 g4host_bridge_fsys.h (A5) */

/* MEDIA_IN 可以先于挂载。仅当挂载位和 DriveInfo 均验证通过时补写权限。 */
static inline int g4media_slot1_writable(uint8_t *drv)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    uint8_t info[64] = {0};
    return g4media_probe_real_sd(g4media_get_slot1_media_id(), NULL, 0u, drv) &&
           *drv >= 'A' && *drv <= 'Z' && api->get_mount_drives &&
           (api->get_mount_drives() & (1u << (*drv - 'A'))) &&
           api->get_drive_info && api->get_drive_info(*drv, info) == 0 &&
           (info[0] & 0x07u) == 0u; /* 与 DriveInfo 翻译的只读位一致 */
}

/** 13. notify_initial_media_status (0x02af9e04) — 仅依据四代真实探测，绝不假冒空槽 */
static void g4media_hook_notify_media_status(void *self, uint32_t slot1, uint32_t slot2)
{
    logf_("G4_MEDIA: notify_initial_media_status 触发 (原始通知: slot1=0x%x, slot2=0x%x)", slot1, slot2);

    uint8_t drv = 0u;
    const uint8_t *seq = (const uint8_t *)self;
    int locked = seq && seq[0x32f] && !seq[0x32d] &&
                 (*(const uint32_t *)(seq + 0x330u) - 1u <= 1u);
    if (slot1 == 0u && !locked && g4media_slot1_writable(&drv)) {
        slot1 = 1u;
        if (self) {
            *(volatile uint8_t *)((uintptr_t)self + 0x32du) = 1u; /* slot1_writable_flag */
            *(volatile uint8_t *)((uintptr_t)self + 0x32fu) = 1u; /* is_media_status_valid */
        }
        logf_("G4_MEDIA: 四代确认 Slot1 真卡在线 (drv=0x%02x)，同步 slot1=0x1, writable=1, valid=1",
              (unsigned)drv);
    } else if (slot1 == 0u) {
        logf_("G4_MEDIA: 未确认 SD 卡可写 (slot1=0x%x 保持不变)", slot1);
    }

    if (g4media_orig_notify_media_status) {
        g4media_orig_notify_media_status(self, slot1, slot2);
    }
}

static inline int g4media_try_recover_unmounted_slot1(uint64_t now_ms)
{
    uint64_t due = __atomic_load_n(&g4media_unmount_recover_due_ms, __ATOMIC_ACQUIRE);
    if (due == 0ULL || now_ms < due) {
        return 0;
    }
    if (!__atomic_compare_exchange_n(&g4media_unmount_recover_due_ms, &due, 0ULL,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return 0;
    }
    uint32_t mpr_op = 0u;
    g4media_mpr_inflight_snapshot(&mpr_op, NULL, NULL);
    if (mpr_op == 13u) {
        return 0; /* 机内格式化期间严禁插手重挂 */
    }
    if (__atomic_load_n(&g4media_recheck_slot1, __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }
    uint32_t s1_id = g4media_get_slot1_media_id();
    char dev_name[32];
    memset(dev_name, 0, sizeof(dev_name));
    uint8_t drv = 0u;
    if (!g4media_probe_phys_card_present_in_g4(s1_id, dev_name, sizeof(dev_name), &drv)) {
        return 0; /* 物理卡已拔出，保持离线 */
    }
    if (drv != 0u && (__atomic_load_n(&g4media_injected_mask, __ATOMIC_ACQUIRE) & 1u) != 0u) {
        return 0; /* PrFILE2 与五代 MEDIA_IN 状态均已在线，无需重复投递 */
    }
    logf_("G4_MEDIA: 唤醒/异常卸载后物理 SD 卡仍在位 (id=0x%x, dev='%s', drv=0x%02x)，补发 MEDIA_IN 自愈恢复 A:",
          s1_id, dev_name, (unsigned)drv);
    g4media_inject_media_in_if_ready(s1_id);
    return 1;
}

/** 14. 媒体联锁检查器 (0x02af95e8) 条件钩子 — 严防空槽伪造在位，仅真卡缺失通知时兜底 */
static int g4media_hook_check_media_status(void *p_self)
{
    if (!p_self) {
        return 0;
    }
    uint8_t *self = *(uint8_t *const *)p_self;
    if (!self) {
        return 0;
    }

    uint8_t  valid = *(const volatile uint8_t *)(self + 0x32fu);
    uint32_t slot1 = *(const volatile uint32_t *)(self + 0x330u);
    uint8_t  w1    = *(const volatile uint8_t *)(self + 0x32du);
    uint32_t slot2 = *(const volatile uint32_t *)(self + 0x334u);
    uint8_t  w2    = *(const volatile uint8_t *)(self + 0x32eu);

    int orig_res = 1;
    if (valid == 0u) {
        orig_res = 0;
    } else if ((slot1 - 1u) <= 1u && w1 == 0u) {
        orig_res = 0;
    } else if ((slot2 - 1u) <= 1u) {
        orig_res = (int)w2;
    }

    /* 唤醒或卸载后旧序列可能仍保留 valid=1、writable=1。
     * 与 MEDIA_IN 去重分开，首次真实可写后才认可旧标志。 */
    uint32_t epoch = __atomic_load_n(&g4media_write_epoch, __ATOMIC_ACQUIRE);
    if (orig_res && (slot1 - 1u) <= 1u &&
        epoch != __atomic_load_n(&g4media_verified_epoch, __ATOMIC_ACQUIRE)) {
        uint8_t drv = 0u;
        if (!g4media_slot1_writable(&drv) ||
            epoch != __atomic_load_n(&g4media_write_epoch, __ATOMIC_ACQUIRE)) return 0;
        __atomic_store_n(&g4media_verified_epoch, epoch, __ATOMIC_RELEASE);
    }

    if (orig_res == 0 && valid == 0u) {
        (void)g4media_try_recover_unmounted_slot1(g4media_mpr_mono_ms());
        uint8_t drv = 0u;
        if (slot1 <= 1u && !((slot2 - 1u) <= 1u && !w2) && g4media_slot1_writable(&drv)) {
            if (*(const volatile uint32_t *)(self + 0x330u) == 0u) {
                *(volatile uint32_t *)(self + 0x330u) = 1u;
            }
            if (*(const volatile uint8_t *)(self + 0x32du) == 0u) {
                *(volatile uint8_t *)(self + 0x32du) = 1u;
            }
            if (epoch != __atomic_load_n(&g4media_write_epoch, __ATOMIC_ACQUIRE)) return 0;
            *(volatile uint8_t *)(self + 0x32fu) = 1u;
            __atomic_store_n(&g4media_verified_epoch, epoch, __ATOMIC_RELEASE);
            logf_("G4_MEDIA: check_media_status valid=0 但真卡在线 (drv=0x%02x)，补齐联锁返回 1",
                  (unsigned)drv);
            return 1;
        }
    }

    return orig_res;
}

/* (init_bridge_media 移至 fsys/dmm/avbbc 子模块引入之后，确保单遍可见性) */

/* ========================================================================= */
/* 8. v32 C-API Fsys_* 跨代结构体/错误码翻译与 GOT/DMM/AVBBC 桥接公共基础     */
/* ========================================================================= */

#define G4MEDIA_DCF_SLOT_COUNT            4u
#define G4MEDIA_DCF_SLOT_STRIDE           0x54e0u

typedef int      (*g4media_mpr_init_fn_t)(const void *init_in_param);
typedef int      (*g4media_mpr_load_fn_t)(const void *load_in_param);
typedef int      (*g4media_mpr_set_issue_event_fn_t)(uint32_t evt_id, const void *param, uint32_t size);
typedef int      (*g4media_mpr_get_movie_remain_fn_t)(const void *in_param, void *out_param);
typedef int      (*g4media_mpr_set_movie_rec_param_fn_t)(const void *param);
typedef int      (*g4media_mpr_get_movie_rec_param_fn_t)(void *out_param);
typedef int      (*g4media_mpr_set_playback_param_fn_t)(const void *param);
typedef int      (*g4media_mpr_enter_rec_fn_t)(const void *in_param);
typedef int      (*g4media_mpr_exit_rec_fn_t)(const void *in_param);
typedef int      (*g4media_mpr_record_still_fn_t)(const void *in_param, void *out_param);
typedef int      (*g4media_mpr_get_movie_rec_status_internal_fn_t)(void *out_param);
typedef int      (*g4media_calc_movie_remain_fn_t)(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
typedef int      (*g4media_sidb_get_remain_fn_t)(uint32_t slot_id, uint32_t content_type, uint32_t *out_remain);
typedef struct { uint32_t w[15]; } g4media_mov_remain_in_val_t;
typedef struct __attribute__((aligned(8))) { uint64_t q[49]; } g4media_movie_rec_val_t;
typedef int      (*g4media_calc_recordable_time_fn_t)(g4media_mov_remain_in_val_t in_val, uint32_t *out_rem);
typedef int      (*g4media_rate_check_fn_t)(uint32_t drv_char, g4media_movie_rec_val_t rec_val, uint8_t *out_flag, uint32_t *out_inh);
typedef int      (*g4media_dcf_load_fn_t)(uint32_t slot_idx, uint32_t enable, const void *dir_str, uint32_t r3, uint32_t sp0);
typedef uint32_t (*g4media_dcf_remain_folders_fn_t)(const void *slot_mask_arr, uint32_t mode, void *out_arr);

typedef int      (*g4media_mpr_in_only_fn_t)(const void *in_param);
typedef void     (*g4media_mpr_notify_movie_rec_err_fn_t)(uint32_t id, uint32_t err);
typedef void     (*g4media_mpr_movie_writer_cb_fn_t)(uint32_t p0, uint32_t evt, int p2, void *p3, uint32_t p4, void *p5);
typedef int      (*g4media_xdmac_transfer_fn_t)(void *self);
typedef int      (*g4media_xavcs_blog_fn_t)(const void *pkt, uint32_t size);
typedef uint32_t (*g4media_codec_get_audio_info_read_list_fn_t)(uint32_t stream_id, uint32_t user_id, void *out_vec, uint32_t add_end_info);
typedef void     (*g4media_got_hook_cb_t)(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label);

#define G4MEDIA_MP5_OFF_WP_AREA                 0x00b2912cu
#define G4MEDIA_MP5_OFF_AI_PTR0                 0x00b29154u
#define G4MEDIA_MP5_OFF_AI_PTR1                 0x00b29370u
#define G4MEDIA_MP5_OFF_AI_WP_WRAPPER0          0x00b294bcu
#define G4MEDIA_MP5_OFF_AI_WP_WRAPPER1          0x00b291d0u
#define G4MEDIA_MP5_OFF_AI_AREA0                0x00b293e8u
#define G4MEDIA_MP5_OFF_AI_AREA1                0x00b293a4u
#define G4MEDIA_MP5_GOT_GET_AUDIO_INFO_READ_LIST 0x00282ce0u
#define G4MEDIA_MP5_SYM_GET_AUDIO_INFO_READ_LIST 0x00211cf5u
#define G4MEDIA_GEN4_AUDIO_INFO_STRIDE          0x18u
#define G4MEDIA_GEN5_AUDIO_INFO_STRIDE          0x40u
#define G4MEDIA_AUDIO_INFO_MAX_COUNT            4096u

static g4media_mpr_init_fn_t                         g4media_orig_mpr_init                        = NULL;
static g4media_mpr_load_fn_t                         g4media_orig_mpr_load                        = NULL;
static g4media_mpr_set_issue_event_fn_t              g4media_orig_mpr_set_issue_event             = NULL;
static g4media_mpr_get_movie_remain_fn_t             g4media_orig_mpr_get_movie_remain            = NULL;
static g4media_mpr_set_movie_rec_param_fn_t          g4media_orig_mpr_set_movie_rec_param         = NULL;
static g4media_mpr_get_movie_rec_param_fn_t          g4media_orig_mpr_get_movie_rec_param         = NULL;
static g4media_mpr_set_playback_param_fn_t           g4media_orig_mpr_set_playback_param          = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_read_still_image            = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_cancel_read_still_image     = NULL;
static g4media_mpr_enter_rec_fn_t                    g4media_orig_mpr_enter_rec                   = NULL;
static g4media_mpr_exit_rec_fn_t                     g4media_orig_mpr_exit_rec                    = NULL;
static g4media_mpr_record_still_fn_t                 g4media_orig_mpr_record_still                = NULL;
static g4media_mpr_get_movie_rec_status_internal_fn_t g4media_orig_mpr_get_movie_rec_status_internal = NULL;
static g4media_calc_movie_remain_fn_t                g4media_orig_calc_movie_remain               = NULL;
static g4media_sidb_get_remain_fn_t                  g4media_orig_sidb_get_remain                 = NULL;
static g4media_calc_recordable_time_fn_t             g4media_orig_calc_recordable_time            = NULL;
static g4media_rate_check_fn_t                       g4media_orig_rate_check                      = NULL;
static g4media_dcf_load_fn_t                         g4media_orig_dcf_load                        = NULL;
static g4media_dcf_remain_folders_fn_t               g4media_orig_dcf_remain_folders              = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_pb_start                    = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_pb_stop                     = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_audio_dec_start             = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_audio_dec_stop              = NULL;
static g4media_mpr_record_still_fn_t                 g4media_orig_mpr_prepare_rec_start           = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_rec_start                   = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_rec_stop                    = NULL;
typedef int (*g4media_mpr_mgmt5_fn_t)(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4);
typedef int (*g4media_mpr_flush_db_fn_t)(uint32_t slot_mask);

static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_pb_pause                    = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_pb_pause_release            = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_set_essence_mark_in_rec     = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_set_essence_mark_in_play    = NULL;
static g4media_mpr_mgmt5_fn_t                        g4media_orig_mpr_delete                      = NULL;
static g4media_mpr_mgmt5_fn_t                        g4media_orig_mpr_protect                     = NULL;
static g4media_mpr_mgmt5_fn_t                        g4media_orig_mpr_rotate                      = NULL;
static g4media_mpr_mgmt5_fn_t                        g4media_orig_mpr_rating                      = NULL;
static g4media_mpr_in_only_fn_t                      g4media_orig_mpr_repair                      = NULL;
static g4media_mpr_flush_db_fn_t                     g4media_orig_mpr_flush_db                    = NULL;
static g4media_mpr_notify_movie_rec_err_fn_t         g4media_orig_mpr_notify_movie_rec_err        = NULL;
static g4media_mpr_movie_writer_cb_fn_t              g4media_orig_mpr_movie_writer_cb             = NULL;
static g4media_xdmac_transfer_fn_t                   g4media_orig_xdmac_transfer                  = NULL;
static g4media_xavcs_blog_fn_t                       g4media_orig_xavcs_blog                      = NULL;
static g4media_codec_get_audio_info_read_list_fn_t   g4media_orig_codec_get_audio_info_read_list  = NULL;
static g4media_got_hook_cb_t                         g4media_custom_got_hook_cb                   = NULL;
static uintptr_t                                     g4media_mp5_base                             = 0u;
static volatile uint32_t                             g4media_cfys_log_budget                      = 256u;
static volatile uint32_t                             g4media_movie_diag_budget                    = 96u;
static volatile uint32_t                             g4media_drive_raw_logged                   = 0u;
static volatile uint32_t                             g4media_xdmac_transfer_calls                 = 0u;
static volatile uint32_t                             g4media_xdmac_transfer_err_logs              = 0u;
static volatile uint32_t                             g4media_xavcs_blog_ee_logs                   = 0u;
static volatile uint32_t                             g4media_xavcs_blog_misc_logs                 = 0u;
static volatile uint32_t                             g4media_codec_dump_calls                     = 0u;
static volatile uint32_t                             g4media_ai_shadow_gen                        = 0u;
static volatile uint32_t                             g4media_ai_adapt_log_cnt                     = 0u;

static inline void g4media_codec_audio_shadow_invalidate(void)
{
    (void)__atomic_add_fetch(&g4media_ai_shadow_gen, 1u, __ATOMIC_RELEASE);
}

static inline uint16_t g4media_rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t g4media_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void g4media_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void g4media_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline int g4media_cfys_take_log_slot(int force)
{
    if (force) {
        return 1;
    }
    for (;;) {
        uint32_t cur = __atomic_load_n(&g4media_cfys_log_budget, __ATOMIC_RELAXED);
        if (cur == 0u) {
            return 0;
        }
        if (__sync_bool_compare_and_swap(&g4media_cfys_log_budget, cur, cur - 1u)) {
            return 1;
        }
    }
}

static int g4media_wrap_mpr_init(const void *init_in_param)
{
    int rc = -1;
    if (g4media_orig_mpr_init) {
        rc = g4media_orig_mpr_init(init_in_param);
    }
    logf_("G4_MEDIA_MPR: mpr::Init(param=%p) -> rc=%d", init_in_param, rc);
    return rc;
}

#define G4MEDIA_MPR_TRACK_SLOTS 16u

typedef struct {
    uint32_t op_id;
    long     tid;
    uint64_t since_ms;
} g4media_mpr_inflight_slot_t;

static pthread_mutex_t g4media_mpr_inflight_mu = PTHREAD_MUTEX_INITIALIZER;
static g4media_mpr_inflight_slot_t g4media_mpr_inflight_slots[G4MEDIA_MPR_TRACK_SLOTS];

static inline uint64_t g4media_mpr_mono_ms(void)
{
    if (g4media_custom_mono_ms != NULL) {
        return g4media_custom_mono_ms();
    }
    struct timespec ts = {0, 0};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return 0ULL;
}

static inline long g4media_mpr_cur_tid(void)
{
    return (long)syscall(SYS_gettid);
}

static inline const char *g4media_mpr_op_name(uint32_t op_id)
{
    switch (op_id) {
        case 1u:  return "SetPlaybackParam";
        case 2u:  return "EnterRec";
        case 3u:  return "ExitRec";
        case 4u:  return "Load";
        case 5u:  return "RecordStill";
        case 6u:  return "SetMovieRecParam";
        case 7u:  return "Delete";
        case 8u:  return "Protect";
        case 9u:  return "Rotate";
        case 10u: return "Rating";
        case 11u: return "Repair";
        case 12u: return "FlushDB";
        case 13u: return "Fsys_FormatV2";
        case 14u: return "ReadStillImage";
        case 15u: return "CancelReadStillImage";
        default:  return "none";
    }
}

static inline void g4media_mpr_inflight_reset_for_test(void)
{
    pthread_mutex_lock(&g4media_mpr_inflight_mu);
    memset(g4media_mpr_inflight_slots, 0, sizeof(g4media_mpr_inflight_slots));
    pthread_mutex_unlock(&g4media_mpr_inflight_mu);
}

static inline void g4media_mpr_inflight_enter(uint32_t op_id, long tid, uint64_t now_ms)
{
    if (op_id == 0u) return;
    if (now_ms == 0ULL) now_ms = g4media_mpr_mono_ms();
    pthread_mutex_lock(&g4media_mpr_inflight_mu);
    int dst = -1;
    for (unsigned i = 0u; i < G4MEDIA_MPR_TRACK_SLOTS; i++) {
        if (g4media_mpr_inflight_slots[i].op_id == 0u) {
            dst = (int)i;
            break;
        }
    }
    if (dst < 0) {
        /* Keep the oldest pending call visible during a playback stall. */
        pthread_mutex_unlock(&g4media_mpr_inflight_mu);
        return;
    }
    g4media_mpr_inflight_slots[dst].op_id = op_id;
    g4media_mpr_inflight_slots[dst].tid = tid;
    g4media_mpr_inflight_slots[dst].since_ms = now_ms;
    pthread_mutex_unlock(&g4media_mpr_inflight_mu);
}

static inline void g4media_mpr_inflight_exit_tid(uint32_t op_id, long tid)
{
    pthread_mutex_lock(&g4media_mpr_inflight_mu);
    g4media_mpr_inflight_slot_t *latest = NULL;
    for (unsigned i = 0; i < G4MEDIA_MPR_TRACK_SLOTS; ++i) {
        g4media_mpr_inflight_slot_t *s = &g4media_mpr_inflight_slots[i];
        if (s->op_id == op_id && s->tid == tid && (!latest || latest->since_ms <= s->since_ms))
            latest = s;
    }
    if (latest) memset(latest, 0, sizeof(*latest));
    pthread_mutex_unlock(&g4media_mpr_inflight_mu);
}

static inline void g4media_mpr_inflight_exit(uint32_t op_id)
{
    g4media_mpr_inflight_exit_tid(op_id, g4media_mpr_cur_tid());
}

static inline void g4media_mpr_inflight_snapshot(uint32_t *out_op, long *out_tid, uint64_t *out_since_ms)
{
    uint32_t best_op = 0u;
    long best_tid = 0L;
    uint64_t best_since = 0ULL;

    pthread_mutex_lock(&g4media_mpr_inflight_mu);
    for (unsigned i = 0u; i < G4MEDIA_MPR_TRACK_SLOTS; i++) {
        uint32_t op = g4media_mpr_inflight_slots[i].op_id;
        uint64_t sc = g4media_mpr_inflight_slots[i].since_ms;
        if (op != 0u && (best_op == 0u || sc < best_since)) {
            best_op = op;
            best_tid = g4media_mpr_inflight_slots[i].tid;
            best_since = sc;
        }
    }
    pthread_mutex_unlock(&g4media_mpr_inflight_mu);

    if (out_op) *out_op = best_op;
    if (out_tid) *out_tid = best_tid;
    if (out_since_ms) *out_since_ms = best_since;
}

static void g4media_dump_codec_rec_state(const char *tag);

#include "g4host_bridge_fsys.h"
#include "g4host_bridge_dmm.h"
#include "g4host_bridge_avbbc.h"

/* ========================================================================= */
/* 7. 主初始化入口                                                            */
/* ========================================================================= */

static inline void init_bridge_media(uintptr_t app_base, uintptr_t mpr_base)
{
    if (!app_base) {
        logf_("G4_MEDIA_WARN: app_base 为空，取消初始化");
        return;
    }

    if (__sync_lock_test_and_set(&g4media_bridge_initialized, 1u)) {
        logf_("G4_MEDIA: 媒体桥接层已初始化，跳过重复装载");
        return;
    }

    g4media_app_base = app_base;
    g4media_mpr_base = mpr_base;
    (void)g4media_mpr_base;

    logf_("G4_MEDIA: 初始化存储与联锁桥接层 (v33 MovieRemain 与 Playback 全链路诊断版, app_base=%p, mpr_base=%p)...",
          (void *)app_base, (void *)mpr_base);

    g4media_diagnose_storage_state("init");

    static const uint8_t sig_init_media[8] = {0x2du, 0xe9u, 0xf0u, 0x43u, 0xdfu, 0xb0u, 0x02u, 0xafu};
    static const uint8_t sig_get_info[8]   = {0xf0u, 0xb5u, 0xbfu, 0xb0u, 0x06u, 0x46u, 0x02u, 0xafu};
    static const uint8_t sig_rpc_11000[8]  = {0x2du, 0xe9u, 0xf0u, 0x43u, 0x8du, 0xb0u, 0x05u, 0x46u};
    static const uint8_t sig_rpc_12001[8]  = {0x2du, 0xe9u, 0xf0u, 0x43u, 0x8du, 0xb0u, 0x05u, 0x46u};
    static const uint8_t sig_rpc_12002[8]  = {0x2du, 0xe9u, 0xf0u, 0x43u, 0x8du, 0xb0u, 0x05u, 0x46u};
    static const uint8_t sig_mount[8]      = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x8cu, 0xb0u, 0x05u, 0x46u};
    static const uint8_t sig_status[8]     = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x92u, 0xb0u, 0x0cu, 0x46u};
    static const uint8_t sig_11009[8]      = {0xf0u, 0xb5u, 0x91u, 0xb0u, 0x05u, 0x46u, 0x02u, 0xafu};
    static const uint8_t sig_11008[8]      = {0xf0u, 0xb5u, 0x97u, 0xb0u, 0x40u, 0x26u, 0x02u, 0xafu};
    static const uint8_t sig_fs_mount[8]   = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x84u, 0xb0u, 0x02u, 0xafu};
    static const uint8_t sig_fs_letter[8]  = {0x98u, 0xb5u, 0x00u, 0xafu, 0x00u, 0x68u, 0x0cu, 0x46u};
    static const uint8_t sig_fs_drv[8]     = {0xb0u, 0xb5u, 0xa2u, 0xb0u, 0x02u, 0xafu, 0x0cu, 0x46u};
    static const uint8_t sig_fs_dev[8]     = {0xf0u, 0xb5u, 0xa3u, 0xb0u, 0x02u, 0xafu, 0x0cu, 0x46u};
    static const uint8_t sig_fs_free[8]    = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x90u, 0xb0u, 0x80u, 0x46u};
    static const uint8_t sig_fs_free2[8]   = {0x2du, 0xe9u, 0xf0u, 0x43u, 0x91u, 0xb0u, 0x02u, 0xafu};
    static const uint8_t sig_notify[8]     = {0xf0u, 0xb5u, 0x85u, 0xb0u, 0x04u, 0x46u, 0x02u, 0xafu};

    g4media_orig_init_media = (g4media_init_media_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_INIT_MEDIA, sig_init_media, (void *)g4media_hook_init_media, "appFw:InitMedia");

    g4media_orig_get_media_info = (g4media_get_media_info_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_GET_MEDIA_INFO, sig_get_info, (void *)g4media_hook_get_media_info, "appFw:GetMediaInfo");

    g4media_orig_rpc_11000 = (g4media_rpc_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_RPC_11000, sig_rpc_11000, (void *)g4media_hook_rpc_11000, "appFw:StartInOut_0x11000");

    g4media_orig_rpc_12001 = (g4media_rpc_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_RPC_12001, sig_rpc_12001, (void *)g4media_hook_rpc_12001, "appFw:StartTemp_0x12001");

    g4media_orig_rpc_12002 = (g4media_rpc_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_RPC_12002, sig_rpc_12002, (void *)g4media_hook_rpc_12002, "appFw:StopTemp_0x12002");

    g4media_orig_mount = (g4media_mount_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_MOUNT, sig_mount, (void *)g4media_hook_mount, "appFw:Mount_0x21000");

    /* 修补 GetStatus 命令字: 五代 0x11002 -> 四代 GetStatus 0x11003 */
    uintptr_t status_lit_va = app_base + G4MEDIA_OFF_GET_STATUS_CMD_LIT;
    if (*(const volatile uint32_t *)status_lit_va == G4MEDIA_CMD_GET_STATUS_G5) {
        g4media_patch_u32(status_lit_va, G4MEDIA_CMD_GET_STATUS_G4, "appFw:GetStatus_cmd_0x11003");
    } else {
        logf_("G4_MEDIA_WARN: GetStatus lit @ %p = 0x%08x (非 0x11002)，跳过改写",
              (void *)status_lit_va, *(const volatile uint32_t *)status_lit_va);
    }
    g4media_orig_get_status = (g4media_get_status_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_GET_STATUS, sig_status, (void *)g4media_hook_get_status, "appFw:GetStatus_0x11003");

    g4media_orig_cmd_11009 = (g4media_cmd11009_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_CMD_11009, sig_11009, (void *)g4media_hook_cmd_11009, "appFw:Cmd_11009");

    g4media_orig_cmd_11008 = (g4media_cmd11008_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_CMD_11008, sig_11008, (void *)g4media_hook_cmd_11008, "appFw:Cmd_11008");

    g4media_orig_fsys_mount = (g4media_fsys_mount_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_FSYS_MOUNT, sig_fs_mount, (void *)g4media_hook_fsys_mount, "appFw:Fsys_Mount");

    g4media_orig_fsys_get_drv_letter = (g4media_fsys_get_drv_letter_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_FSYS_GET_DRIVE_LETTER, sig_fs_letter, (void *)g4media_hook_fsys_get_drive_letter, "appFw:Fsys_GetDriveLetter");

    g4media_orig_fsys_get_drive_info = (g4media_fsys_drive_info_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_FSYS_GET_DRIVE_INFO, sig_fs_drv, (void *)g4media_hook_fsys_get_drive_info, "appFw:Fsys_GetDriveInfo");

    g4media_orig_fsys_get_device_info = (g4media_fsys_device_info_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_FSYS_GET_DEVICE_INFO, sig_fs_dev, (void *)g4media_hook_fsys_get_device_info, "appFw:Fsys_GetDeviceInfo");

    g4media_orig_fsys_get_free_space = (g4media_fsys_freespace_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_FSYS_GET_FREE_SPACE, sig_fs_free, (void *)g4media_hook_fsys_get_free_space, "appFw:Fsys_GetFreeSpace");

    g4media_orig_fsys_get_free_space2 = (g4media_fsys_freespace2_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_FSYS_GET_FREE_SPACE2, sig_fs_free2, (void *)g4media_hook_fsys_get_free_space2, "appFw:Fsys_GetFreeSpace2");

    g4media_orig_notify_media_status = (g4media_notify_media_status_fn_t)g4media_install_tramp8(
        app_base + G4MEDIA_OFF_NOTIFY_MEDIA_STATUS, sig_notify, (void *)g4media_hook_notify_media_status, "appFw:notify_initial_media_status");

    /* 媒体联锁条件钩子 */
    uintptr_t check_media_va = app_base + G4MEDIA_OFF_CHECK_MEDIA_STATUS;
    static const uint8_t sig_check_media_status[8] = {0x03u, 0x68u, 0x80u, 0xb5u, 0x00u, 0xafu, 0x93u, 0xf8u};
    if (memcmp((const void *)check_media_va, sig_check_media_status, sizeof(sig_check_media_status)) == 0) {
        patch_thumb_jump((void *)check_media_va, (void *)g4media_hook_check_media_status, "appFw:check_media_status");
        logf_("G4_MEDIA: sequence_still_record 媒体联锁条件钩子 @ %p 安装成功", (void *)check_media_va);
    } else {
        logf_("G4_MEDIA_WARN: check_media_status @ %p 签名不匹配，安全跳过", (void *)check_media_va);
    }

    logf_("G4_MEDIA: 存储与联锁桥接层全部 Hook 装载完成 (已撤回 0x02b8af5e 双卡分支补丁)");
}

static int g4media_wrap_mpr_load(const void *load_in_param)
{
    const uint8_t *p = (const uint8_t *)load_in_param;
    uint8_t drv = p ? p[0x1du] : 0u;
    uint32_t slot = p ? g4media_rd32(p + 0x20u) : 0u;
    const char *dev = p ? (const char *)(p + 0x08u) : "";
    logf_("G4_MEDIA_MPR: mpr::Load ENTER(slot=%u drv='%c'/0x%02x dev='%s')",
          slot, (drv >= 0x20u && drv < 0x7fu) ? (int)drv : '.', (unsigned)drv,
          (dev[0] >= 0x20 && dev[0] < 0x7f) ? dev : "");
    g4media_mpr_inflight_enter(4u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = -1;
    if (g4media_orig_mpr_load) {
        rc = g4media_orig_mpr_load(load_in_param);
    }
    g4media_mpr_inflight_exit(4u);
    logf_("G4_MEDIA_MPR: mpr::Load EXIT(slot=%u) -> rc=%d", slot, rc);
    return rc;
}

static inline int g4media_take_movie_diag_slot(void)
{
    for (;;) {
        uint32_t cur = __atomic_load_n(&g4media_movie_diag_budget, __ATOMIC_RELAXED);
        if (cur == 0u) {
            return 0;
        }
        if (__sync_bool_compare_and_swap(&g4media_movie_diag_budget, cur, cur - 1u)) {
            return 1;
        }
    }
}

static inline void g4media_log_movie_rec_status(const char *tag, int extra_rc)
{
    if (!g4media_orig_mpr_get_movie_rec_status_internal) {
        return;
    }
    uint8_t st[0x90];
    memset(st, 0, sizeof(st));
    int rc = g4media_orig_mpr_get_movie_rec_status_internal(st);
    logf_("G4_MEDIA_MOV[%s]: extra=%d st_rc=%d rem0=%u inh0=0x%08x rem1=%u inh1=0x%08x b48=%u w4c=0x%08x",
          tag, extra_rc, rc,
          g4media_rd32(st + 0x10u), g4media_rd32(st + 0x50u),
          g4media_rd32(st + 0x20u), g4media_rd32(st + 0x60u),
          (unsigned)st[0x48u], g4media_rd32(st + 0x4cu));
}

static int g4media_wrap_mpr_set_issue_event(uint32_t evt_id, const void *param, uint32_t size)
{
    if (evt_id == 0x1002u && param != NULL && size >= 0x14u) {
        const uint8_t *ep = (const uint8_t *)param;
        logf_("G4_MEDIA_MPR: SetIssueEvent(0x1002 LoadFinished): r04=0x%x ev_err=0x%x slot=%u err_flag=%u rep_dcf=%u rep_m4=%u",
              g4media_rd32(ep + 0x04u), g4media_rd32(ep + 0x08u), g4media_rd32(ep + 0x0cu),
              (unsigned)ep[0x10u], (unsigned)ep[0x11u], (unsigned)ep[0x12u]);
    } else if (evt_id == 0x1003u) {
        uint32_t mpr_op = 0u;
        g4media_mpr_inflight_snapshot(&mpr_op, NULL, NULL);
        logf_("G4_MEDIA_MPR: SetIssueEvent(0x1003 UnloadFinished): param=%p size=0x%x mpr_op=%u",
              param, size, mpr_op);
        if (mpr_op != 13u) {
            (void)__sync_fetch_and_and(&g4media_injected_mask, ~1u);
            g4media_request_slot1_recheck();
            g4media_arm_post_wake_unmount_recovery(1u, g4media_mpr_mono_ms());
        }
    } else if (evt_id == 0x1004u) {
        const uint8_t *ep = (const uint8_t *)param;
        if (ep != NULL && size >= 0x10u) {
            logf_("G4_MEDIA_MOV: SetIssueEvent(0x1004): w0..3=[0x%x 0x%x 0x%x 0x%x]",
                  g4media_rd32(ep + 0x00u), g4media_rd32(ep + 0x04u),
                  g4media_rd32(ep + 0x08u), g4media_rd32(ep + 0x0cu));
        }
        g4media_log_movie_rec_status("evt1004", 0);
    } else if (evt_id == 0x100fu) {
        static uint32_t g4media_evt100f_log_cnt = 0u;
        uint32_t c100f = __sync_add_and_fetch(&g4media_evt100f_log_cnt, 1u);
        if (c100f <= 6u) {
            const uint8_t *ep = (const uint8_t *)param;
            if (ep != NULL && size >= 0x480u) {
                const uint8_t *a0 = ep + 0xa0u;
                const uint8_t *e3e8 = ep + 0x3e8u;
                uint16_t lon_d0 = (uint16_t)e3e8[0x72u] | ((uint16_t)e3e8[0x73u] << 8);
                uint16_t lon_d1 = (uint16_t)e3e8[0x76u] | ((uint16_t)e3e8[0x77u] << 8);
                uint16_t lon_d2 = (uint16_t)e3e8[0x7au] | ((uint16_t)e3e8[0x7bu] << 8);
                logf_("G4_MEDIA_MPR: SetIssueEvent(0x100f #%u): sz=0x%x hdr=[%08x %08x %08x %08x] a0=[%08x %08x %08x %08x] e3e8=[%08x %08x %08x %08x] gps_3e8(lat_v=%u lon_v=%u lon_d=[%u %u %u])",
                      c100f, size,
                      g4media_rd32(ep + 0x00u), g4media_rd32(ep + 0x04u),
                      g4media_rd32(ep + 0x08u), g4media_rd32(ep + 0x0cu),
                      g4media_rd32(a0 + 0x00u), g4media_rd32(a0 + 0x04u),
                      g4media_rd32(a0 + 0x08u), g4media_rd32(a0 + 0x0cu),
                      g4media_rd32(e3e8 + 0x00u), g4media_rd32(e3e8 + 0x04u),
                      g4media_rd32(e3e8 + 0x08u), g4media_rd32(e3e8 + 0x0cu),
                      (unsigned)e3e8[0x55u], (unsigned)e3e8[0x68u],
                      (unsigned)lon_d0, (unsigned)lon_d1, (unsigned)lon_d2);
            } else {
                logf_("G4_MEDIA_MPR: SetIssueEvent(0x100f #%u): param=%p size=0x%x",
                      c100f, param, size);
            }
        }
    } else if (g4media_cfys_take_log_slot(0)) {
        logf_("G4_MEDIA_MPR: SetIssueEvent(evt=0x%x, param=%p, size=0x%x)", evt_id, param, size);
    }
    int rc = g4media_orig_mpr_set_issue_event ? g4media_orig_mpr_set_issue_event(evt_id, param, size) : -1;
    if (rc == 0 && (evt_id == 0x1006u || evt_id == 0x1007u) &&
        param != NULL && (((uintptr_t)param & 3u) == 0u) &&
        size == ((evt_id == 0x1006u) ? 0x30u : 0x20u) &&
        g4media_rd32((const uint8_t *)param) == evt_id &&
        g4media_movie_rec_evt_cb != NULL) {
        g4media_movie_rec_evt_cb(evt_id, g4media_rd32((const uint8_t *)param + 8u));
    }
    return rc;
}

/* g4media_video_bitrate_kbps .. g4media_sanitize_movie_remain_in 已拆分至 g4host_bridge_avbbc.h (A5) */

static int g4media_wrap_mpr_get_movie_remain(const void *in_param, void *out_param)
{
    uint8_t fixed_in[G4MEDIA_MOVIE_REMAIN_IN_SIZE];
    const void *call_in = in_param;
    uint32_t fixed_mask = 0u;
    if (in_param != NULL) {
        memcpy(fixed_in, in_param, sizeof(fixed_in));
        g4media_sanitize_movie_remain_in(fixed_in, sizeof(fixed_in), &fixed_mask);
        if (fixed_mask != 0u) {
            call_in = fixed_in;
        }
    }
    int rc = g4media_orig_mpr_get_movie_remain ? g4media_orig_mpr_get_movie_remain(call_in, out_param) : -1;
    /* 只清除失效的时长，不改原始错误码和相邻字段。 */
    if (rc != 0 && out_param) g4media_wr32((uint8_t *)out_param + 0x04u, 0u);
    if (g4media_take_movie_diag_slot() || fixed_mask != 0u || rc != 0) {
        const uint8_t *ip = (const uint8_t *)call_in;
        const uint8_t *op = (const uint8_t *)out_param;
        logf_("G4_MEDIA_MOV: GetMovieRemain(in0=%u in4=%u in8=%u vq=0x%x sim=%u sub_vq=0x%x fixed=0x%x) -> rc=%d out=[st=0x%x rem=%u w8=0x%x wc=0x%x w10=0x%x w14=0x%x]",
              ip ? g4media_rd32(ip + 0x00u) : 0u,
              ip ? g4media_rd32(ip + 0x04u) : 0u,
              ip ? g4media_rd32(ip + 0x08u) : 0u,
              ip ? g4media_rd32(ip + 0x14u) : 0u,
              ip ? (unsigned)ip[0x20u] : 0u,
              ip ? g4media_rd32(ip + 0x30u) : 0u,
              fixed_mask, rc,
              op ? g4media_rd32(op + 0x00u) : 0u,
              op ? g4media_rd32(op + 0x04u) : 0u,
              op ? g4media_rd32(op + 0x08u) : 0u,
              op ? g4media_rd32(op + 0x0cu) : 0u,
              op ? g4media_rd32(op + 0x10u) : 0u,
              op ? g4media_rd32(op + 0x14u) : 0u);
    }
    return rc;
}

static int g4media_wrap_mpr_set_movie_rec_param(const void *param)
{
    uint8_t fixed[G4MEDIA_MOVIE_REC_PARAM_SIZE];
    const void *call_param = param;
    uint32_t fixed_mask = 0u;
    uint32_t raw_relay = 0u, raw_iso = 0u, raw_allow = 0u, raw_sim = 0u, raw_sub156 = 0u;
    uint32_t raw_mvq = 0u, raw_mac = 0u, raw_mach = 0u, raw_svq = 0u;
    if (param != NULL) {
        memcpy(fixed, param, sizeof(fixed));
        raw_relay  = (uint32_t)fixed[0x00u];
        raw_sim    = (uint32_t)fixed[0x0cu];
        raw_allow  = (uint32_t)fixed[0x24u];
        raw_iso    = (uint32_t)fixed[0x38u];
        raw_sub156 = (uint32_t)fixed[0x156u];
        raw_mvq    = g4media_rd32(fixed + 0x12cu);
        raw_mac    = g4media_rd32(fixed + 0x13cu);
        raw_mach   = g4media_rd32(fixed + 0x140u);
        raw_svq    = g4media_rd32(fixed + 0x15cu);
        g4media_sanitize_movie_rec_param(fixed, sizeof(fixed), &fixed_mask);
        if (fixed_mask != 0u) {
            call_param = fixed;
        }
    }
    g4media_mpr_inflight_enter(6u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_set_movie_rec_param ? g4media_orig_mpr_set_movie_rec_param(call_param) : -1;
    g4media_mpr_inflight_exit(6u);
    if (g4media_take_movie_diag_slot() || fixed_mask != 0u) {
        const uint8_t *p = (const uint8_t *)call_param;
        logf_("G4_MEDIA_MOV: SetMovieRecParam(slot=0x%x raw=[relay=%u iso=%u allow=%u sim=%u sub156=%u vq=0x%x ac=%u ach=%u svq=0x%x] fix=[relay=%u iso=%u allow=%u sim=%u w28=%u sub156=%u st=%u vq=0x%x fps=%u ac=%u ach=%u] mask=0x%x) -> rc=%d",
              p ? g4media_rd32(p + 0x04u) : 0u,
              raw_relay, raw_iso, raw_allow, raw_sim, raw_sub156, raw_mvq, raw_mac, raw_mach, raw_svq,
              p ? (unsigned)p[0x00u] : 0u, p ? (unsigned)p[0x38u] : 0u,
              p ? (unsigned)p[0x24u] : 0u, p ? (unsigned)p[0x0cu] : 0u,
              p ? g4media_rd32(p + 0x28u) : 0u, p ? (unsigned)p[0x156u] : 0u,
              p ? g4media_rd32(p + 0x128u) : 0u, p ? g4media_rd32(p + 0x12cu) : 0u,
              p ? g4media_rd32(p + 0x130u) : 0u, p ? g4media_rd32(p + 0x13cu) : 0u,
              p ? g4media_rd32(p + 0x140u) : 0u,
              fixed_mask, rc);
        g4media_log_movie_rec_status("SetMovieRecParam", rc);
    }
    return rc;
}

static int g4media_wrap_mpr_get_movie_rec_param(void *out_param)
{
    int rc = g4media_orig_mpr_get_movie_rec_param ? g4media_orig_mpr_get_movie_rec_param(out_param) : -1;
    if (rc == 0 && out_param != NULL) {
        uint32_t fixed_mask = 0u;
        uint8_t *p = (uint8_t *)out_param;
        g4media_sanitize_movie_rec_param(p, G4MEDIA_MOVIE_REC_PARAM_SIZE, &fixed_mask);
        if (fixed_mask != 0u && g4media_take_movie_diag_slot()) {
            logf_("G4_MEDIA_MOV: GetMovieRecParam sanitized(mask=0x%x relay=%u iso=%u allow=%u sim=%u sub156=%u vq=0x%x ac=%u ach=%u)",
                  fixed_mask, (unsigned)p[0x00u], (unsigned)p[0x38u], (unsigned)p[0x24u],
                  (unsigned)p[0x0cu], (unsigned)p[0x156u],
                  g4media_rd32(p + 0x12cu), g4media_rd32(p + 0x13cu), g4media_rd32(p + 0x140u));
        }
    }
    return rc;
}

static inline int g4media_synth_read_still_err_event(const char *why, int err_code)
{
    if (!g4media_orig_mpr_set_issue_event) {
        return -1;
    }
    /* libmp5.so+0xbf398 派发 EVTID 0x100f 时要求完整 0xb60B 载荷并检查 [ev+0xb58] 回调指针；
     * 全零初始化 0xb60B 可确保 [ev+0xb58]==0，安全走全局默认回调分支 */
    uint8_t ev[0xb60u];
    memset(ev, 0, sizeof(ev));
    uint32_t ec = (err_code != 0) ? (uint32_t)err_code : 2u;
    g4media_wr32(ev + 0x00u, 0x100fu);
    g4media_wr32(ev + 0x04u, ec);
    int ev_rc = g4media_orig_mpr_set_issue_event(0x100fu, ev, (uint32_t)sizeof(ev));
    logf_("G4_MEDIA_PB: [%s] synth EVTID 0x100f(err=%u, sz=0x%x) -> ev_rc=%d",
          why ? why : "?", (unsigned)ec, (unsigned)sizeof(ev), ev_rc);
    return ev_rc;
}

static int g4media_wrap_mpr_read_still_image(const void *in_param)
{
    uint64_t t0 = g4media_mpr_mono_ms();
    g4media_mpr_inflight_enter(14u, g4media_mpr_cur_tid(), t0);
    int rc = g4media_orig_mpr_read_still_image ? g4media_orig_mpr_read_still_image(in_param) : -1;
    g4media_mpr_inflight_exit(14u);
    uint64_t dt = g4media_mpr_mono_ms() - t0;
    if (rc != 0) {
        /* #10: appFw+0x02b8c374 忽略 ReadStillImage 返回值直接进入无限 cond_wait(0x100f)，
         * 若 libmp5 返回失败则主动补发 0x100f 错误事件防止回放线程永久死锁 */
        logf_("G4_MEDIA_PB_ERR: mpr::ReadStillImage(param=%p) -> rc=%d (%llums)",
              in_param, rc, (unsigned long long)dt);
        (void)g4media_synth_read_still_err_event("ReadStillImage_rc", 2);
    } else if (dt >= 300ULL) {
        static volatile uint32_t s_slow_rs = 0u;
        uint32_t c = __sync_add_and_fetch(&s_slow_rs, 1u);
        if (c <= 32u) {
            logf_("G4_MEDIA_PB_SLOW #%u: mpr::ReadStillImage(param=%p) -> rc=0 (%llums)",
                  c, in_param, (unsigned long long)dt);
        }
    }
    return rc;
}

static int g4media_wrap_mpr_cancel_read_still_image(const void *in_param)
{
    uint64_t t0 = g4media_mpr_mono_ms();
    g4media_mpr_inflight_enter(15u, g4media_mpr_cur_tid(), t0);
    int rc = g4media_orig_mpr_cancel_read_still_image ? g4media_orig_mpr_cancel_read_still_image(in_param) : 0;
    g4media_mpr_inflight_exit(15u);
    uint64_t dt = g4media_mpr_mono_ms() - t0;
    if (rc != 0 || dt >= 200ULL) {
        static volatile uint32_t s_cancel_rs = 0u;
        uint32_t c = __sync_add_and_fetch(&s_cancel_rs, 1u);
        if (c <= 32u) {
            logf_("G4_MEDIA_PB: mpr::CancelReadStillImage #%u(param=%p) -> rc=%d (%llums)",
                  c, in_param, rc, (unsigned long long)dt);
        }
    }
    return rc;
}

static int g4media_wrap_mpr_set_playback_param(const void *param)
{
    const uint8_t *p = (const uint8_t *)param;
    logf_("G4_MEDIA_PB: SetPlaybackParam ENTER(p0..3=[0x%x 0x%x 0x%x 0x%x])",
          p ? g4media_rd32(p + 0x00u) : 0u, p ? g4media_rd32(p + 0x04u) : 0u,
          p ? g4media_rd32(p + 0x08u) : 0u, p ? g4media_rd32(p + 0x0cu) : 0u);
    g4media_mpr_inflight_enter(1u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_set_playback_param ? g4media_orig_mpr_set_playback_param(param) : -1;
    g4media_mpr_inflight_exit(1u);
    logf_("G4_MEDIA_PB: SetPlaybackParam(p0..3=[0x%x 0x%x 0x%x 0x%x]) -> rc=%d",
          p ? g4media_rd32(p + 0x00u) : 0u, p ? g4media_rd32(p + 0x04u) : 0u,
          p ? g4media_rd32(p + 0x08u) : 0u, p ? g4media_rd32(p + 0x0cu) : 0u, rc);
    return rc;
}

static int g4media_wrap_mpr_enter_rec(const void *in_param)
{
    const uint8_t *p = (const uint8_t *)in_param;
    uint32_t p0 = p ? g4media_rd32(p + 0x00u) : 0u;
    uint32_t p4 = p ? g4media_rd32(p + 0x04u) : 0u;
    g4media_mpr_inflight_enter(2u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    if (g4media_orig_mpr_enter_rec != NULL) {
        logf_("G4_MEDIA_MPR: EnterRec ENTER(param=%p p0=0x%x p4=0x%x)", in_param, p0, p4);
        int rc = g4media_orig_mpr_enter_rec(in_param);
        if (rc == 0) {
            logf_("G4_MEDIA_MPR: EnterRec EXIT -> rc=0");
            g4media_mpr_inflight_exit(2u);
            return 0;
        }
        const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
        int card_ok = (!api->available)
            ? 1
            : g4media_probe_phys_card_present_in_g4(g4media_get_slot1_media_id(), NULL, 0u, NULL);
        int synth_cfg = __atomic_load_n(&g4media_enter_rec_synth_on_err, __ATOMIC_ACQUIRE);
        logf_("G4_MEDIA_MPR: EnterRec EXIT -> rc=%d (0x%08x) card_ok=%d synth_cfg=%d",
              rc, (unsigned)rc, card_ok, synth_cfg);
        if (!card_ok || !g4media_is_enter_rec_benign_rc(rc)) {
            logf_("G4_MEDIA_MPR_WARN: EnterRec 返回真实故障码 rc=%d (0x%08x)，原样透传绝不伪造 0x1030",
                  rc, (unsigned)rc);
            g4media_mpr_inflight_exit(2u);
            return rc;
        }
        logf_("G4_MEDIA_MPR: EnterRec 返回白名单跨代虚警 (%d)，回退合成 EVTID 0x1030", rc);
    } else {
        logf_("G4_MEDIA_MPR: EnterRec orig=NULL (p0=0x%x p4=0x%x) -> synth EVTID 0x1030", p0, p4);
    }
    if (g4media_orig_mpr_set_issue_event) {
        uint32_t ev[4] = { 0x1030u, 0u, 0u, 0u };
        int ev_rc = g4media_orig_mpr_set_issue_event(0x1030u, ev, 0x0cu);
        logf_("G4_MEDIA_MPR: EnterRec synth SetIssueEvent(0x1030) -> rc=%d", ev_rc);
    }
    g4media_mpr_inflight_exit(2u);
    return 0;
}

static int g4media_wrap_mpr_exit_rec(const void *in_param)
{
    const uint8_t *p = (const uint8_t *)in_param;
    uint32_t p0 = p ? g4media_rd32(p + 0x00u) : 0u;
    g4media_mpr_inflight_enter(3u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    if (g4media_orig_mpr_exit_rec != NULL) {
        logf_("G4_MEDIA_MPR: ExitRec ENTER(param=%p p0=0x%x)", in_param, p0);
        int rc = g4media_orig_mpr_exit_rec(in_param);
        if (rc == 0) {
            logf_("G4_MEDIA_MPR: ExitRec EXIT -> rc=0");
            g4media_mpr_inflight_exit(3u);
            return 0;
        }
        int synth_cfg = __atomic_load_n(&g4media_enter_rec_synth_on_err, __ATOMIC_ACQUIRE);
        logf_("G4_MEDIA_MPR: ExitRec EXIT -> rc=%d (0x%08x) synth_cfg=%d", rc, (unsigned)rc, synth_cfg);
        if (!g4media_is_enter_rec_benign_rc(rc)) {
            logf_("G4_MEDIA_MPR_WARN: ExitRec 返回非白名单错误 rc=%d (0x%08x)，原样透传",
                  rc, (unsigned)rc);
            g4media_mpr_inflight_exit(3u);
            return rc;
        }
        logf_("G4_MEDIA_MPR: ExitRec 返回白名单非0 (%d)，回退合成 EVTID 0x1031", rc);
    } else {
        logf_("G4_MEDIA_MPR: ExitRec orig=NULL (p0=0x%x) -> synth EVTID 0x1031", p0);
    }
    if (g4media_orig_mpr_set_issue_event) {
        uint32_t ev[4] = { 0x1031u, 0u, 0u, 0u };
        int ev_rc = g4media_orig_mpr_set_issue_event(0x1031u, ev, 0x0cu);
        logf_("G4_MEDIA_MPR: ExitRec synth SetIssueEvent(0x1031) -> rc=%d", ev_rc);
    }
    g4media_mpr_inflight_exit(3u);
    return 0;
}

/* Best-effort diagnostic only. A full press can reach several input slots.
 * Consume it once and never attribute an entire burst to one press. */
static uint64_t g4media_last_s2_ms;
static inline void g4media_note_s2(uint64_t now)
{
    uint64_t old = __atomic_load_n(&g4media_last_s2_ms, __ATOMIC_RELAXED);
    if (now && (!old || (now > old && now - old > 10u)))
        (void)__atomic_compare_exchange_n(&g4media_last_s2_ms, &old, now, 0,
                                          __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

static inline int g4media_take_s2_age(uint64_t now)
{
    uint64_t start = __atomic_load_n(&g4media_last_s2_ms, __ATOMIC_RELAXED);
    if (!start || now < start || !__atomic_compare_exchange_n(&g4media_last_s2_ms, &start, 0,
            0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return -1;
    return now - start <= 5000u ? (int)(now - start) : -1;
}

static int g4media_wrap_mpr_record_still(const void *in_param, void *out_param)
{
    int s2_age = g4media_take_s2_age(g4media_mpr_mono_ms());
    const uint8_t *p = (const uint8_t *)in_param;
    logf_("G4_MEDIA_STILL: RecordStill ENTER(p0..3=[0x%x 0x%x 0x%x 0x%x] raw0=0x%x raw1=0x%x meta=0x%x)",
          p ? g4media_rd32(p + 0x00u) : 0u, p ? g4media_rd32(p + 0x04u) : 0u,
          p ? g4media_rd32(p + 0x08u) : 0u, p ? g4media_rd32(p + 0x0cu) : 0u,
          p ? g4media_rd32(p + 0x10u) : 0u, p ? g4media_rd32(p + 0x14u) : 0u,
          p ? g4media_rd32(p + 0x20u) : 0u);
    g4media_mpr_inflight_enter(5u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    uint64_t begin = g4media_mpr_mono_ms();
    int rc = g4media_orig_mpr_record_still ? g4media_orig_mpr_record_still(in_param, out_param) : -1;
    uint64_t end = g4media_mpr_mono_ms();
    g4media_mpr_inflight_exit(5u);
    const uint8_t *op = (const uint8_t *)out_param;
    logf_("G4_MEDIA_STILL: RecordStill EXIT -> rc=%d out0=0x%x s2_age_ms=%d call_ms=%d",
          rc, op ? g4media_rd32(op + 0x00u) : 0u, s2_age,
          begin && end >= begin ? (int)(end - begin) : -1);
    return rc;
}

static int g4media_hook_calc_movie_remain(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    int rc = g4media_orig_calc_movie_remain ? g4media_orig_calc_movie_remain(a0, a1, a2, a3) : -1;
    if (g4media_take_movie_diag_slot() || rc != 0) {
        g4media_log_movie_rec_status("CalcMovieRemain", rc);
    }
    return rc;
}

static int g4media_hook_calc_recordable_time(g4media_mov_remain_in_val_t in_val, uint32_t *out_rem)
{
    int rc = g4media_orig_calc_recordable_time ? g4media_orig_calc_recordable_time(in_val, out_rem) : -1;
    if (rc != 0 && out_rem) *out_rem = 0u;
    if (g4media_take_movie_diag_slot() || rc != 0) {
        const uint8_t *ip = (const uint8_t *)in_val.w;
        logf_("G4_MEDIA_MOV[CalcRecordableTime]: rc=%d out_rem=%u vq=0x%x ac=%u ach=%u sim=%u",
              rc, out_rem ? *out_rem : 0u,
              g4media_rd32(ip + 0x14u), g4media_rd32(ip + 0x18u), g4media_rd32(ip + 0x1cu),
              (unsigned)ip[0x20u]);
    }
    return rc;
}

static int g4media_hook_rate_check(uint32_t drv_char, g4media_movie_rec_val_t rec_val,
                                   uint8_t *out_flag, uint32_t *out_inh)
{
    int rc = g4media_orig_rate_check ? g4media_orig_rate_check(drv_char, rec_val, out_flag, out_inh) : -1;
    if (g4media_take_movie_diag_slot() || rc != 0 || (out_inh && (*out_inh & 0x400u) != 0u)) {
        const uint8_t *rp = (const uint8_t *)rec_val.q;
        uint8_t ch = (uint8_t)(drv_char & 0xffu);
        logf_("G4_MEDIA_MOV[RateCheck]: drv='%c'(0x%02x) rc=%d flag=%u out_inh=0x%08x relay=%u iso=%u allow=%u sim=%u sub156=%u",
              (ch >= 0x20u && ch < 0x7fu) ? (int)ch : '.', (unsigned)ch,
              rc, out_flag ? (unsigned)*out_flag : 0u, out_inh ? *out_inh : 0u,
              (unsigned)rp[0x00u], (unsigned)rp[0x38u], (unsigned)rp[0x24u],
              (unsigned)rp[0x0cu], (unsigned)rp[0x156u]);
    }
    return rc;
}

static int g4media_hook_sidb_get_remain(uint32_t slot_id, uint32_t content_type, uint32_t *out_remain)
{
    int rc = g4media_orig_sidb_get_remain ? g4media_orig_sidb_get_remain(slot_id, content_type, out_remain) : -1;
    if (g4media_take_movie_diag_slot() || rc != 0) {
        logf_("G4_MEDIA_SIDB: sidb::GetRemain(slot=%u type=%u) -> rc=0x%x remain=%u",
              slot_id, content_type, (unsigned)rc, out_remain ? *out_remain : 0u);
    }
    return rc;
}

static inline void g4media_apply_got_slot(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    if (!mod_base || !new_fn) {
        return;
    }
    if (g4media_custom_got_hook_cb) {
        g4media_custom_got_hook_cb(mod_base, got_off, new_fn, label);
        return;
    }
    uintptr_t slot = mod_base + got_off;
    uintptr_t page = slot & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4_MEDIA_WARN: mprotect GOT %s (0x%lx) 失败 errno=%d", label, (unsigned long)slot, errno);
        return;
    }
    *(void **)slot = new_fn;
}

typedef struct {
    uintptr_t   got_off;
    void       *hook_fn;
    const char *label;
} g4media_got_entry_t;

static inline void g4media_install_got_table(uintptr_t mod_base, const g4media_got_entry_t *tbl, size_t count)
{
    if (!mod_base || !tbl) {
        return;
    }
    for (size_t i = 0u; i < count; i++) {
        g4media_apply_got_slot(mod_base, tbl[i].got_off, tbl[i].hook_fn, tbl[i].label);
    }
}

static inline uint8_t *g4media_get_dcf_slots_base(void)
{
    if (!g4media_mp5_base) {
        return NULL;
    }
    uintptr_t table_ptr = *(const volatile uintptr_t *)(g4media_mp5_base + 0x002877a0u);
    if (!table_ptr) {
        table_ptr = g4media_mp5_base + 0x00b09280u;
    }
    return (uint8_t *)table_ptr;
}

/* (g4media_hook_dmm_* 已拆分至 g4host_bridge_dmm.h) */

static int g4media_hook_dcf_load(uint32_t slot_idx, uint32_t enable, const void *dir_str, uint32_t r3, uint32_t sp0)
{
    int rc = g4media_orig_dcf_load ? g4media_orig_dcf_load(slot_idx, enable, dir_str, r3, sp0) : -1;
    uint8_t *slots = g4media_get_dcf_slots_base();
    if (slots != NULL && slot_idx < G4MEDIA_DCF_SLOT_COUNT) {
        const uint8_t *s = slots + (size_t)slot_idx * G4MEDIA_DCF_SLOT_STRIDE;
        logf_("G4_MEDIA_DCF: DcfNamer::Load(slot=%u en=%u) -> rc=%d loaded=%u handle=0x%04x virt=0x%08x files=0x%08x folders=%u",
              slot_idx, enable, rc, (unsigned)s[0], (unsigned)g4media_rd16(s + 0x0cu),
              g4media_rd32(s + 0x58u), g4media_rd32(s + 0x6cu), (unsigned)g4media_rd16(s + 0x74u));
    } else {
        logf_("G4_MEDIA_DCF: DcfNamer::Load(slot=%u en=%u) -> rc=%d", slot_idx, enable, rc);
    }
    return rc;
}

/* (AVBBC 队列转发与 Codec::SendMsgToAvbbc 已拆分至 g4host_bridge_avbbc.h) */

/* 仅安全读取首个 4 字节字段，避免短参数结构体（如 4B 句柄/标志位）日志越界读取 */
static inline void g4media_log_in_param_4(const char *tag, const char *fn_name, const void *in_param)
{
    const uint8_t *p = (const uint8_t *)in_param;
    logf_("%s %s ENTER(param=%p p0=0x%x)",
          tag, fn_name, in_param,
          p ? g4media_rd32(p + 0x00u) : 0u);
}

static int g4media_wrap_mpr_prepare_rec_start(const void *in_param, void *out_param)
{
    g4media_log_in_param_4("G4_MEDIA_MOV:", "mpr::PrepareRecStart", in_param);
    int rc = g4media_orig_mpr_prepare_rec_start ? g4media_orig_mpr_prepare_rec_start(in_param, out_param) : -1;
    const uint8_t *op = (const uint8_t *)out_param;
    logf_("G4_MEDIA_MOV: mpr::PrepareRecStart EXIT -> rc=%d out0=0x%x",
          rc, op ? g4media_rd32(op + 0x00u) : 0u);
    return rc;
}

static int g4media_wrap_mpr_rec_start(const void *in_param)
{
    const uint8_t *p = (const uint8_t *)in_param;
    logf_("G4_MEDIA_MOV: mpr::RecStart ENTER(param=%p p0..7=[0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x])",
          in_param,
          p ? g4media_rd32(p + 0x00u) : 0u, p ? g4media_rd32(p + 0x04u) : 0u,
          p ? g4media_rd32(p + 0x08u) : 0u, p ? g4media_rd32(p + 0x0cu) : 0u,
          p ? g4media_rd32(p + 0x10u) : 0u, p ? g4media_rd32(p + 0x14u) : 0u,
          p ? g4media_rd32(p + 0x18u) : 0u, p ? g4media_rd32(p + 0x1cu) : 0u);
    int rc = g4media_orig_mpr_rec_start ? g4media_orig_mpr_rec_start(in_param) : -1;
    logf_("G4_MEDIA_MOV: mpr::RecStart EXIT -> rc=%d", rc);
    return rc;
}

static int g4media_wrap_mpr_rec_stop(const void *in_param)
{
    g4media_log_in_param_4("G4_MEDIA_MOV:", "mpr::RecStop", in_param);
    int rc = g4media_orig_mpr_rec_stop ? g4media_orig_mpr_rec_stop(in_param) : -1;
    logf_("G4_MEDIA_MOV: mpr::RecStop EXIT -> rc=%d", rc);
    return rc;
}

static inline int g4media_valid_user_u32_ptr(uint32_t addr)
{
    return (addr >= 0x01000000u && addr < 0xf0000000u && (addr & 3u) == 0u);
}

static void g4media_dump_info_entries(const char *tag, const char *name, uint32_t virt, uint32_t cnt, uint32_t stride_bytes)
{
    if (!g4media_valid_user_u32_ptr(virt) || cnt < 2u) {
        return;
    }
    for (uint32_t idx = 0u; idx < 2u; idx++) {
        const uint8_t *p = (const uint8_t *)(uintptr_t)(virt + idx * stride_bytes);
        logf_("G4_MEDIA_CODEC_DUMP[%s] %s[%u]: [%08x %08x %08x %08x %08x %08x %08x %08x]",
              tag, name, idx,
              g4media_rd32(p + 0x00u), g4media_rd32(p + 0x04u),
              g4media_rd32(p + 0x08u), g4media_rd32(p + 0x0cu),
              g4media_rd32(p + 0x10u), g4media_rd32(p + 0x14u),
              g4media_rd32(p + 0x18u), g4media_rd32(p + 0x1cu));
    }
}

static void g4media_dump_ptr_table(const char *tag, const char *name, uint32_t virt, uint32_t max_bytes, uint32_t max_pairs)
{
    if (!g4media_valid_user_u32_ptr(virt)) {
        return;
    }
    const uint8_t *p = (const uint8_t *)(uintptr_t)virt;
    char line[320];
    size_t pos = 0u;
    uint32_t emitted = 0u;
    line[0] = '\0';
    for (uint32_t off = 0u; off < max_bytes && emitted < max_pairs; off += 4u) {
        uint32_t val = g4media_rd32(p + off);
        if (val == 0u) {
            continue;
        }
        int w = snprintf(line + pos, sizeof(line) - pos, "%s+0x%03x=0x%x",
                         (pos > 0u) ? " " : "", off, val);
        if (w <= 0 || (size_t)w >= sizeof(line) - pos) {
            logf_("G4_MEDIA_CODEC_DUMP[%s] %s_nz: [%s]", tag, name, line);
            pos = 0u;
            line[0] = '\0';
            w = snprintf(line, sizeof(line), "+0x%03x=0x%x", off, val);
            if (w <= 0 || (size_t)w >= sizeof(line)) {
                break;
            }
        }
        pos += (size_t)w;
        emitted++;
    }
    if (pos > 0u) {
        logf_("G4_MEDIA_CODEC_DUMP[%s] %s_nz(cnt=%u): [%s]", tag, name, emitted, line);
    } else {
        logf_("G4_MEDIA_CODEC_DUMP[%s] %s_nz: <ALL_ZERO>", tag, name);
    }
}

static void g4media_dump_codec_rec_state(const char *tag)
{
    if (g4media_mp5_base == 0u || g4media_custom_got_hook_cb != NULL) {
        return;
    }
    if (__sync_add_and_fetch(&g4media_codec_dump_calls, 1u) > 6u) {
        return;
    }
    const char *t = tag ? tag : "?";
    const uint32_t *wp_info = (const uint32_t *)(g4media_mp5_base + 0x00b2912cu);
    const uint32_t *rp_info = (const uint32_t *)(g4media_mp5_base + 0x00b29258u);
    const uint32_t *vi_info = (const uint32_t *)(g4media_mp5_base + 0x00b2916cu);
    const uint32_t *ai_info = (const uint32_t *)(g4media_mp5_base + 0x00b293e8u);
    const uint32_t *mi_info = (const uint32_t *)(g4media_mp5_base + 0x00b29364u);

    logf_("G4_MEDIA_CODEC_DUMP[%s]: WP=(%08x,%x,%x) RP=(%08x,%x,%x) VI=(%08x,%x,%x) AI=(%08x,%x,%x) MI=(%08x,%x,%x)",
          t,
          wp_info[0], wp_info[1], wp_info[2],
          rp_info[0], rp_info[1], rp_info[2],
          vi_info[0], vi_info[1], vi_info[2],
          ai_info[0], ai_info[1], ai_info[2],
          mi_info[0], mi_info[1], mi_info[2]);

    if (g4media_valid_user_u32_ptr(wp_info[0])) {
        const uint8_t *wp = (const uint8_t *)(uintptr_t)wp_info[0];
        logf_("G4_MEDIA_CODEC_DUMP[%s] WP_key: +00=%x +04=%x +08=%x +29c=%x +2d8=%x",
              t,
              g4media_rd32(wp + 0x000u), g4media_rd32(wp + 0x004u),
              g4media_rd32(wp + 0x008u), g4media_rd32(wp + 0x29cu),
              g4media_rd32(wp + 0x2d8u));
        g4media_dump_ptr_table(t, "WP", wp_info[0], 0x330u, 24u);
    }
    if (g4media_valid_user_u32_ptr(rp_info[0])) {
        const uint8_t *rp = (const uint8_t *)(uintptr_t)rp_info[0];
        logf_("G4_MEDIA_CODEC_DUMP[%s] RP_key: +00=%x +04=%x +290=%x",
              t,
              g4media_rd32(rp + 0x000u), g4media_rd32(rp + 0x004u),
              g4media_rd32(rp + 0x290u));
        g4media_dump_ptr_table(t, "RP", rp_info[0], 0x294u, 12u);
    }
    g4media_dump_info_entries(t, "VI", vi_info[0], vi_info[1], 0x54u);
    g4media_dump_info_entries(t, "AI", ai_info[0], ai_info[1], 0x40u);
    g4media_dump_info_entries(t, "MI", mi_info[0], mi_info[1], 0x500u);
}

static int g4media_hook_xavcs_blog(const void *pkt, uint32_t size)
{
    if (pkt != NULL && size >= 4u) {
        const uint8_t *p = (const uint8_t *)pkt;
        uint16_t mod = g4media_rd16(p + 0x00u);
        uint16_t sub = g4media_rd16(p + 0x02u);
        if (mod == 0x2310u) {
            int should_log = 0;
            if (sub == 0xee0eu) {
                if (__sync_add_and_fetch(&g4media_xavcs_blog_ee_logs, 1u) <= 6u) {
                    should_log = 1;
                }
            } else if (sub >= 0xeb00u && sub <= 0xecffu) {
                if (__sync_add_and_fetch(&g4media_xavcs_blog_misc_logs, 1u) <= 16u) {
                    should_log = 1;
                }
            }
            if (should_log) {
                uint32_t w0 = (size >= 0x0cu) ? g4media_rd32(p + 0x08u) : 0u;
                uint32_t w1 = (size >= 0x10u) ? g4media_rd32(p + 0x0cu) : 0u;
                uint32_t w2 = (size >= 0x14u) ? g4media_rd32(p + 0x10u) : 0u;
                uint32_t w3 = (size >= 0x18u) ? g4media_rd32(p + 0x14u) : 0u;
                logf_("G4_MEDIA_XAVCS_BLOG: sub=0x%04x sz=%u w=[0x%x 0x%x 0x%x 0x%x]",
                      (unsigned)sub, size, w0, w1, w2, w3);
            }
        }
    }
    return g4media_orig_xavcs_blog ? g4media_orig_xavcs_blog(pkt, size) : 0;
}

typedef struct {
    uint8_t *buf;
    uint32_t cap;
    uint32_t last_virt;
    uint32_t last_count;
    uint32_t last_wp;
    uint32_t last_gen;
} g4media_ai_shadow_state_t;

static pthread_mutex_t g4media_ai_shadow_mu = PTHREAD_MUTEX_INITIALIZER;
static g4media_ai_shadow_state_t g4media_ai_shadow[2];

/**
 * @brief 将四代 0x18B 步长的 AudioInfo 环形表展开至五代 0x40B 影子缓冲区（前 0x18B 逐字节同构，后 0x28B 置零）
 */
static inline uint32_t g4media_expand_gen4_audio_info_ring(
    uint8_t *dst_g5, const uint8_t *src_g4, uint32_t count,
    uint32_t wp, uint32_t *io_last_wp, int force_full)
{
    if (!dst_g5 || !src_g4 || count == 0u || !io_last_wp) {
        return 0u;
    }
    if (force_full || *io_last_wp >= count || wp >= count) {
        memset(dst_g5, 0, (size_t)count * G4MEDIA_GEN5_AUDIO_INFO_STRIDE);
        if (wp >= count) {
            *io_last_wp = count;
            return 0u;
        }
        uint32_t valid_cnt = wp + 1u;
        for (uint32_t i = 0u; i < valid_cnt; i++) {
            uint8_t *d = dst_g5 + (size_t)i * G4MEDIA_GEN5_AUDIO_INFO_STRIDE;
            const uint8_t *s = src_g4 + (size_t)i * G4MEDIA_GEN4_AUDIO_INFO_STRIDE;
            memcpy(d, s, G4MEDIA_GEN4_AUDIO_INFO_STRIDE);
        }
        *io_last_wp = wp;
        return valid_cnt;
    }
    if (wp == *io_last_wp) {
        return 0u;
    }
    uint32_t copied = 0u;
    uint32_t idx = *io_last_wp;
    do {
        idx = (idx + 1u) % count;
        uint8_t *d = dst_g5 + (size_t)idx * G4MEDIA_GEN5_AUDIO_INFO_STRIDE;
        const uint8_t *s = src_g4 + (size_t)idx * G4MEDIA_GEN4_AUDIO_INFO_STRIDE;
        memcpy(d, s, G4MEDIA_GEN4_AUDIO_INFO_STRIDE);
        memset(d + G4MEDIA_GEN4_AUDIO_INFO_STRIDE, 0,
               G4MEDIA_GEN5_AUDIO_INFO_STRIDE - G4MEDIA_GEN4_AUDIO_INFO_STRIDE);
        copied++;
    } while (idx != wp && copied < count);
    *io_last_wp = wp;
    return copied;
}

static inline uint8_t *g4media_alloc_ai_shadow_buf(uint32_t count)
{
    size_t bytes = (size_t)count * G4MEDIA_GEN5_AUDIO_INFO_STRIDE + 64u;
#if UINTPTR_MAX > 0xffffffffu && defined(MAP_32BIT)
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    return (p == MAP_FAILED) ? NULL : (uint8_t *)p;
#else
    return (uint8_t *)calloc(1u, bytes);
#endif
}

static inline void g4media_free_ai_shadow_buf(uint8_t *buf, uint32_t cap)
{
    if (!buf) {
        return;
    }
#if UINTPTR_MAX > 0xffffffffu && defined(MAP_32BIT)
    (void)munmap(buf, (size_t)cap * G4MEDIA_GEN5_AUDIO_INFO_STRIDE + 64u);
#else
    (void)cap;
    free(buf);
#endif
}

static uint32_t g4media_wrap_codec_get_audio_info_read_list(uint32_t stream_id, uint32_t user_id,
                                                            void *out_vec, uint32_t add_end_info)
{
    if (!g4media_orig_codec_get_audio_info_read_list) {
        return 1u;
    }
    if (g4media_mp5_base == 0u || stream_id > 1u) {
        return g4media_orig_codec_get_audio_info_read_list(stream_id, user_id, out_vec, add_end_info);
    }

    const uint32_t *ai_area = (const uint32_t *)(g4media_mp5_base +
        ((stream_id == 0u) ? G4MEDIA_MP5_OFF_AI_AREA0 : G4MEDIA_MP5_OFF_AI_AREA1));
    volatile uint32_t *ptr_slot = (volatile uint32_t *)(g4media_mp5_base +
        ((stream_id == 0u) ? G4MEDIA_MP5_OFF_AI_PTR0 : G4MEDIA_MP5_OFF_AI_PTR1));
    volatile uint32_t *wp_wrapper_ptr_slot = (volatile uint32_t *)(g4media_mp5_base +
        ((stream_id == 0u) ? G4MEDIA_MP5_OFF_AI_WP_WRAPPER0 : G4MEDIA_MP5_OFF_AI_WP_WRAPPER1) + 4u);
    uint32_t area_virt  = ai_area[0];
    uint32_t area_count = ai_area[1];
    uint32_t wp_virt    = *(const volatile uint32_t *)(g4media_mp5_base + G4MEDIA_MP5_OFF_WP_AREA);

    if (area_virt < 0x10000u || area_count == 0u || area_count > G4MEDIA_AUDIO_INFO_MAX_COUNT) {
        return g4media_orig_codec_get_audio_info_read_list(stream_id, user_id, out_vec, add_end_info);
    }

    if (wp_virt >= 0x10000u) {
        const uint8_t *wp_p = (const uint8_t *)(uintptr_t)wp_virt;
        uint32_t wp_stride = g4media_rd32(wp_p + 0x2a4u);
        if (wp_stride == G4MEDIA_GEN5_AUDIO_INFO_STRIDE) {
            return g4media_orig_codec_get_audio_info_read_list(stream_id, user_id, out_vec, add_end_info);
        }
    }

    pthread_mutex_lock(&g4media_ai_shadow_mu);
    g4media_ai_shadow_state_t *st = &g4media_ai_shadow[stream_id];
    if (!st->buf || st->cap < area_count) {
        uint8_t *new_buf = g4media_alloc_ai_shadow_buf(area_count);
        if (!new_buf) {
            pthread_mutex_unlock(&g4media_ai_shadow_mu);
            return g4media_orig_codec_get_audio_info_read_list(stream_id, user_id, out_vec, add_end_info);
        }
        g4media_free_ai_shadow_buf(st->buf, st->cap);
        st->buf = new_buf;
        st->cap = area_count;
        st->last_virt = 0u;
    }

    __sync_synchronize();
    uint32_t saved_wp_ptr = *wp_wrapper_ptr_slot;
    uint32_t wp = area_count;
    if (saved_wp_ptr >= 0x10000u) {
        wp = *(const volatile uint32_t *)(uintptr_t)saved_wp_ptr;
    } else if (wp_virt >= 0x10000u && stream_id == 0u) {
        const uint8_t *wp_p = (const uint8_t *)(uintptr_t)wp_virt;
        wp = g4media_rd32(wp_p + 0x08u);
    }

    uint32_t *snap_wp_cell = (uint32_t *)(void *)(st->buf + (size_t)st->cap * G4MEDIA_GEN5_AUDIO_INFO_STRIDE);
    *snap_wp_cell = wp;

    const uint8_t *src_g4 = (const uint8_t *)(uintptr_t)area_virt;
    uint32_t cur_gen = __atomic_load_n(&g4media_ai_shadow_gen, __ATOMIC_ACQUIRE);
    int force_full = (st->last_virt != area_virt || st->last_count != area_count ||
                      st->last_gen != cur_gen || st->last_wp >= area_count) ? 1 : 0;
    uint32_t copied = g4media_expand_gen4_audio_info_ring(st->buf, src_g4, area_count, wp, &st->last_wp, force_full);
    st->last_virt  = area_virt;
    st->last_count = area_count;
    st->last_gen   = cur_gen;

    if (copied > 0u) {
        uint32_t nlog = __atomic_add_fetch(&g4media_ai_adapt_log_cnt, 1u, __ATOMIC_RELAXED);
        if (nlog <= 3u) {
            if (area_count > 1u) {
                const uint8_t *e1 = st->buf + G4MEDIA_GEN5_AUDIO_INFO_STRIDE;
                logf_("G4_MEDIA_AI_ADAPT: stream=%u wp=%u cnt=%u copied=%u AI[1]=[w0=0x%x pts=0x%x addr=0x%x len=0x%x]",
                      stream_id, wp, area_count, copied,
                      g4media_rd32(e1 + 0x00u), g4media_rd32(e1 + 0x08u),
                      g4media_rd32(e1 + 0x10u), g4media_rd32(e1 + 0x14u));
            } else {
                logf_("G4_MEDIA_AI_ADAPT: stream=%u wp=%u cnt=%u copied=%u",
                      stream_id, wp, area_count, copied);
            }
        }
    }

    uint32_t saved_ptr = *ptr_slot;
    int swapped_wp = 0;
    *ptr_slot = (uint32_t)(uintptr_t)st->buf;
    if (saved_wp_ptr >= 0x10000u) {
        *wp_wrapper_ptr_slot = (uint32_t)(uintptr_t)snap_wp_cell;
        swapped_wp = 1;
    }
    __sync_synchronize();
    uint32_t rc = g4media_orig_codec_get_audio_info_read_list(stream_id, user_id, out_vec, add_end_info);
    if (swapped_wp) {
        *wp_wrapper_ptr_slot = saved_wp_ptr;
    }
    *ptr_slot = saved_ptr;
    __sync_synchronize();
    pthread_mutex_unlock(&g4media_ai_shadow_mu);
    return rc;
}

static void g4media_wrap_mpr_notify_movie_rec_err(uint32_t id, uint32_t err)
{
    logf_("G4_MEDIA_REC_ERR: mpr::NotifyMovieRecError(id=0x%x, err=0x%x)", id, err);
    g4media_dump_codec_rec_state("NotifyMovieRecError");
    if (g4media_orig_mpr_notify_movie_rec_err) {
        g4media_orig_mpr_notify_movie_rec_err(id, err);
    }
}

static void g4media_wrap_mpr_movie_writer_cb(uint32_t p0, uint32_t evt, int p2, void *p3, uint32_t p4, void *p5)
{
    logf_("G4_MEDIA_REC_EVT: CallbackPointForMovieWriter(p0=0x%x, evt=0x%x, p2=%d, p4=%u)",
          p0, evt, p2, p4);
    if (g4media_orig_mpr_movie_writer_cb) {
        g4media_orig_mpr_movie_writer_cb(p0, evt, p2, p3, p4, p5);
    }
}

static int g4media_wrap_xdmac_transfer(void *self)
{
    int rc = g4media_orig_xdmac_transfer ? g4media_orig_xdmac_transfer(self) : -1;
    uint32_t calls = __sync_add_and_fetch(&g4media_xdmac_transfer_calls, 1u);
    if (rc != 0) {
        uint32_t errs = __sync_add_and_fetch(&g4media_xdmac_transfer_err_logs, 1u);
        if (errs <= 32u) {
            logf_("G4_MEDIA_DMAC: XdmacLib::Transfer #%u (self=%p) -> rc=%d (ERR)", calls, self, rc);
        }
    } else if (calls <= 3u) {
        logf_("G4_MEDIA_DMAC: XdmacLib::Transfer #%u (self=%p) -> rc=%d", calls, self, rc);
    }
    return rc;
}

static int g4media_wrap_mpr_pb_start(const void *in_param)
{
    const uint8_t *p = (const uint8_t *)in_param;
    logf_("G4_MEDIA_PB: mpr::PbStart ENTER(param=%p p0..7=[0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x])",
          in_param,
          p ? g4media_rd32(p + 0x00u) : 0u, p ? g4media_rd32(p + 0x04u) : 0u,
          p ? g4media_rd32(p + 0x08u) : 0u, p ? g4media_rd32(p + 0x0cu) : 0u,
          p ? g4media_rd32(p + 0x10u) : 0u, p ? g4media_rd32(p + 0x14u) : 0u,
          p ? g4media_rd32(p + 0x18u) : 0u, p ? g4media_rd32(p + 0x1cu) : 0u);
    int rc = g4media_orig_mpr_pb_start ? g4media_orig_mpr_pb_start(in_param) : -1;
    logf_("G4_MEDIA_PB: mpr::PbStart EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_pb_stop(const void *in_param)
{
    g4media_log_in_param_4("G4_MEDIA_PB:", "mpr::PbStop", in_param);
    int rc = g4media_orig_mpr_pb_stop ? g4media_orig_mpr_pb_stop(in_param) : -1;
    logf_("G4_MEDIA_PB: mpr::PbStop EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_pb_pause(const void *in_param)
{
    g4media_log_in_param_4("G4_MEDIA_PB:", "mpr::PbPause", in_param);
    int rc = g4media_orig_mpr_pb_pause ? g4media_orig_mpr_pb_pause(in_param) : -1;
    logf_("G4_MEDIA_PB: mpr::PbPause EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_pb_pause_release(const void *in_param)
{
    g4media_log_in_param_4("G4_MEDIA_PB:", "mpr::PbPauseRelease", in_param);
    int rc = g4media_orig_mpr_pb_pause_release ? g4media_orig_mpr_pb_pause_release(in_param) : -1;
    logf_("G4_MEDIA_PB: mpr::PbPauseRelease EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_audio_dec_start(const void *in_param)
{
    g4media_log_in_param_4("G4_MEDIA_PB:", "mpr::AudioDecStart", in_param);
    int rc = g4media_orig_mpr_audio_dec_start ? g4media_orig_mpr_audio_dec_start(in_param) : -1;
    logf_("G4_MEDIA_PB: mpr::AudioDecStart EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_audio_dec_stop(const void *in_param)
{
    g4media_log_in_param_4("G4_MEDIA_PB:", "mpr::AudioDecStop", in_param);
    int rc = g4media_orig_mpr_audio_dec_stop ? g4media_orig_mpr_audio_dec_stop(in_param) : -1;
    logf_("G4_MEDIA_PB: mpr::AudioDecStop EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_set_essence_mark_in_rec(const void *in_param)
{
    g4media_log_in_param_4("G4_MEDIA_MARK:", "mpr::SetEssenceMarkInRec", in_param);
    int rc = g4media_orig_mpr_set_essence_mark_in_rec ? g4media_orig_mpr_set_essence_mark_in_rec(in_param) : -1;
    logf_("G4_MEDIA_MARK: mpr::SetEssenceMarkInRec EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_set_essence_mark_in_play(const void *in_param)
{
    const uint8_t *p = (const uint8_t *)in_param;
    logf_("G4_MEDIA_MARK: mpr::SetEssenceMarkInPlay ENTER(param=%p p0..5=[0x%x 0x%x 0x%x 0x%x 0x%x 0x%x])",
          in_param,
          p ? g4media_rd32(p + 0x00u) : 0u, p ? g4media_rd32(p + 0x04u) : 0u,
          p ? g4media_rd32(p + 0x08u) : 0u, p ? g4media_rd32(p + 0x0cu) : 0u,
          p ? g4media_rd32(p + 0x10u) : 0u, p ? g4media_rd32(p + 0x14u) : 0u);
    int rc = g4media_orig_mpr_set_essence_mark_in_play ? g4media_orig_mpr_set_essence_mark_in_play(in_param) : -1;
    logf_("G4_MEDIA_MARK: mpr::SetEssenceMarkInPlay EXIT(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_delete(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    g4media_mpr_inflight_enter(7u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_delete ? g4media_orig_mpr_delete(a0, a1, a2, a3, a4) : -1;
    g4media_mpr_inflight_exit(7u);
    logf_("G4_MEDIA_MGMT: mpr::Delete(a0=0x%lx, a1=0x%lx, target=%lu) -> rc=%d",
          (unsigned long)a0, (unsigned long)a1, (unsigned long)a4, rc);
    return rc;
}

static int g4media_wrap_mpr_protect(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    g4media_mpr_inflight_enter(8u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_protect ? g4media_orig_mpr_protect(a0, a1, a2, a3, a4) : -1;
    g4media_mpr_inflight_exit(8u);
    logf_("G4_MEDIA_MGMT: mpr::Protect(slot=%lu, ctrl=%lu, mode=%lu) -> rc=%d",
          (unsigned long)a0, (unsigned long)a1, (unsigned long)a2, rc);
    return rc;
}

static int g4media_wrap_mpr_rotate(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    g4media_mpr_inflight_enter(9u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_rotate ? g4media_orig_mpr_rotate(a0, a1, a2, a3, a4) : -1;
    g4media_mpr_inflight_exit(9u);
    logf_("G4_MEDIA_MGMT: mpr::Rotate(slot=%lu, dir=%ld) -> rc=%d",
          (unsigned long)a0, (long)a1, rc);
    return rc;
}

static int g4media_wrap_mpr_rating(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    g4media_mpr_inflight_enter(10u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_rating ? g4media_orig_mpr_rating(a0, a1, a2, a3, a4) : -1;
    g4media_mpr_inflight_exit(10u);
    logf_("G4_MEDIA_MGMT: mpr::Rating(slot=%lu, stars=%ld) -> rc=%d",
          (unsigned long)a0, (long)a1, rc);
    return rc;
}

static int g4media_wrap_mpr_repair(const void *in_param)
{
    g4media_mpr_inflight_enter(11u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_repair ? g4media_orig_mpr_repair(in_param) : -1;
    g4media_mpr_inflight_exit(11u);
    logf_("G4_MEDIA_MGMT: mpr::Repair(param=%p) -> rc=%d", in_param, rc);
    return rc;
}

static int g4media_wrap_mpr_flush_db(uint32_t slot_mask)
{
    g4media_mpr_inflight_enter(12u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = g4media_orig_mpr_flush_db ? g4media_orig_mpr_flush_db(slot_mask) : -1;
    g4media_mpr_inflight_exit(12u);
    logf_("G4_MEDIA_MGMT: mpr::file::flushDB(mask=0x%x) -> rc=%d", slot_mask, rc);
    return rc;
}

static uint32_t g4media_hook_dcf_remain_folders(const void *slot_mask_arr, uint32_t mode, void *out_arr)
{
    uint8_t *slots = g4media_get_dcf_slots_base();
    if (slots != NULL) {
        for (uint32_t i = 0u; i < G4MEDIA_DCF_SLOT_COUNT; i++) {
            uint8_t *s = slots + (size_t)i * G4MEDIA_DCF_SLOT_STRIDE;
            if (s[0] != 0u && g4media_rd32(s + 0x6cu) == 0u) {
                logf_("G4_MEDIA_DCF_WARN: slot=%u loaded_flag=%u 但 files_ptr=NULL，清除失效标志防崩",
                      i, (unsigned)s[0]);
                s[0] = 0u;
            }
        }
    }
    return g4media_orig_dcf_remain_folders ? g4media_orig_dcf_remain_folders(slot_mask_arr, mode, out_arr) : 0u;
}

static inline int g4media_is_objshim_ptr(const void *ptr)
{
    if (ptr == NULL) {
        return 0;
    }
    Dl_info dli;
    memset(&dli, 0, sizeof(dli));
    return (dladdr(ptr, &dli) != 0 && dli.dli_fname != NULL &&
            strstr(dli.dli_fname, "libObjShim") != NULL) ? 1 : 0;
}

/* 纯判定辅助：严格过滤 libObjShim 空桩与自身 wrapper，防止任何 mpr::* 静默返回 0 或递归 */
static inline void *g4media_select_safe_mpr_sym(
    void *mp5_sym,
    void *def_sym, int def_is_shim,
    void *fallback_sym, int fallback_is_shim,
    const void *wrap_fn)
{
    if (mp5_sym != NULL && mp5_sym != wrap_fn) {
        return mp5_sym;
    }
    if (def_sym != NULL && def_sym != wrap_fn && !def_is_shim) {
        return def_sym;
    }
    if (fallback_sym != NULL && fallback_sym != wrap_fn && !fallback_is_shim) {
        return fallback_sym;
    }
    return NULL;
}

static inline void *g4media_resolve_mp5_sym(
    void *h_mp5, uintptr_t app_base, uintptr_t app_got_off,
    uintptr_t mp5_base, uintptr_t mp5_sym_off,
    const char *sym_name, const void *wrap_fn)
{
    void *mp5_sym = (h_mp5 != NULL && sym_name != NULL) ? dlsym(h_mp5, sym_name) : NULL;
    if (mp5_sym != NULL && mp5_sym != wrap_fn && !g4media_is_objshim_ptr(mp5_sym)) {
        return mp5_sym;
    }
    void *def_sym = (sym_name != NULL) ? dlsym(RTLD_DEFAULT, sym_name) : NULL;
    int def_is_shim = g4media_is_objshim_ptr(def_sym);
    if (def_is_shim) {
        logf_("G4_MEDIA_WARN: %s 在 RTLD_DEFAULT 落入 libObjShim (%p)，拒绝空桩并回退",
              sym_name, def_sym);
    }
    void *fb_sym = NULL;
    if (mp5_base != 0u && mp5_sym_off != 0u) {
        fb_sym = (void *)(mp5_base + mp5_sym_off);
    } else if (app_base != 0u && app_got_off != 0u && g4media_custom_got_hook_cb == NULL) {
        fb_sym = *(void **)(app_base + app_got_off);
    }
    int fb_is_shim = g4media_is_objshim_ptr(fb_sym);
    if (fb_is_shim) {
        logf_("G4_MEDIA_ERR: %s 回退目标仍落入 libObjShim (%p)，拒绝绑定空桩",
              sym_name ? sym_name : "?", fb_sym);
    }
    return g4media_select_safe_mpr_sym(
        (mp5_sym != NULL && !g4media_is_objshim_ptr(mp5_sym)) ? mp5_sym : NULL,
        def_sym, def_is_shim, fb_sym, fb_is_shim, wrap_fn);
}

/**
 * @brief 为 appFw.so / libmp5.so / libOb5.so 统一挂载 C-API Fsys_* GOT 适配、mpr 探针与 DMM/DCF 修复
 */
static inline void g4media_install_c_fsys_got_hooks(uintptr_t app_base, uintptr_t mp5_base, uintptr_t ob5_base)
{
    g4media_mp5_base = mp5_base;
    static const g4media_got_entry_t mp5_missing6_tbl[] = {
        { 0x002830f8u, (void *)g4media_c_fsys_lock,        "libmp5.so GOT[Fsys_Lock]" },
        { 0x00285c40u, (void *)g4media_c_fsys_combine,     "libmp5.so GOT[Fsys_Combine]" },
        { 0x00284c98u, (void *)g4media_c_fsys_pg_enter,    "libmp5.so GOT[Fsys_PGEnter]" },
        { 0x00282d9cu, (void *)g4media_c_fsys_pg_exit,     "libmp5.so GOT[Fsys_PGExit]" },
        { 0x00285c60u, (void *)g4media_c_fsys_pg_start_wt, "libmp5.so GOT[Fsys_PGStartWriteThru]" },
        { 0x002831c0u, (void *)g4media_c_fsys_pg_stop_wt,  "libmp5.so GOT[Fsys_PGStopWriteThru]" },
    };

    static const g4media_got_entry_t mp5_fsys_tbl[] = {
        { 0x00283eb8u, (void *)g4media_c_fsys_get_drive_info,  "libmp5.so GOT[Fsys_GetDriveInfo]" },
        { 0x002847a0u, (void *)g4media_c_fsys_get_free_space,  "libmp5.so GOT[Fsys_GetFreeSpace]" },
        { 0x002850bcu, (void *)g4media_c_fsys_mount,           "libmp5.so GOT[Fsys_Mount]" },
        { 0x00283978u, (void *)g4media_c_fsys_unmount,         "libmp5.so GOT[Fsys_Unmount]" },
        { 0x0028491cu, (void *)g4media_c_fsys_find_first,      "libmp5.so GOT[Fsys_FindFirst]" },
        { 0x00285704u, (void *)g4media_c_fsys_find_next,       "libmp5.so GOT[Fsys_FindNext]" },
        { 0x002830f4u, (void *)g4media_c_fsys_stat,            "libmp5.so GOT[Fsys_Stat]" },
        { 0x00283898u, (void *)g4media_c_fsys_open,            "libmp5.so GOT[Fsys_Open]" },
        { 0x00284210u, (void *)g4media_c_fsys_close,           "libmp5.so GOT[Fsys_Close]" },
        { 0x00286188u, (void *)g4media_c_fsys_mkdir,           "libmp5.so GOT[Fsys_Mkdir]" },
        { 0x002834ccu, (void *)g4media_c_fsys_remove,          "libmp5.so GOT[Fsys_Remove]" },
        { 0x00284e8cu, (void *)g4media_c_fsys_chmod,           "libmp5.so GOT[Fsys_Chmod]" },
        { 0x0028471cu, (void *)g4media_c_fsys_read,            "libmp5.so GOT[Fsys_Read]" },
        { 0x002831acu, (void *)g4media_c_fsys_write,           "libmp5.so GOT[Fsys_Write]" },
        { 0x00283084u, (void *)g4media_c_fsys_write_and_flush, "libmp5.so GOT[Fsys_WriteAndFlush]" },
    };

    static const g4media_got_entry_t ob5_fsys_tbl[] = {
        { 0x003551ccu, (void *)g4media_c_fsys_get_drive_info, "libOb5.so GOT[Fsys_GetDriveInfo]" },
        { 0x003553f8u, (void *)g4media_c_fsys_get_free_space, "libOb5.so GOT[Fsys_GetFreeSpace]" },
        { 0x003555b4u, (void *)g4media_c_fsys_mount,          "libOb5.so GOT[Fsys_Mount]" },
        { 0x00355078u, (void *)g4media_c_fsys_unmount,        "libOb5.so GOT[Fsys_Unmount]" },
        { 0x00355440u, (void *)g4media_c_fsys_find_first,     "libOb5.so GOT[Fsys_FindFirst]" },
        { 0x003556d4u, (void *)g4media_c_fsys_find_next,      "libOb5.so GOT[Fsys_FindNext]" },
        { 0x00354eccu, (void *)g4media_c_fsys_stat,           "libOb5.so GOT[Fsys_Stat]" },
        { 0x00355050u, (void *)g4media_c_fsys_open,           "libOb5.so GOT[Fsys_Open]" },
        { 0x00355298u, (void *)g4media_c_fsys_close,          "libOb5.so GOT[Fsys_Close]" },
        { 0x00355908u, (void *)g4media_c_fsys_mkdir,          "libOb5.so GOT[Fsys_Mkdir]" },
        { 0x00354fa0u, (void *)g4media_c_fsys_remove,         "libOb5.so GOT[Fsys_Remove]" },
    };

    static const g4media_got_entry_t app_fsys_tbl[] = {
        { 0x0377b338u, (void *)g4media_c_fsys_get_drive_info,  "appFw.so GOT[Fsys_GetDriveInfo]" },
        { 0x0377acf0u, (void *)g4media_c_fsys_get_device_info, "appFw.so GOT[Fsys_GetDeviceInfo]" },
        { 0x0377b424u, (void *)g4media_c_fsys_get_free_space,  "appFw.so GOT[Fsys_GetFreeSpace]" },
        { 0x0377b4c0u, (void *)g4media_c_fsys_mount,           "appFw.so GOT[Fsys_Mount]" },
        { 0x0377af88u, (void *)g4media_c_fsys_unmount,         "appFw.so GOT[Fsys_Unmount]" },
        { 0x0377b038u, (void *)g4media_c_fsys_format_v2,       "appFw.so GOT[Fsys_FormatV2]" },
        { 0x0377ac74u, (void *)g4media_c_fsys_find_first,      "appFw.so GOT[Fsys_FindFirst]" },
        { 0x0377b4d4u, (void *)g4media_c_fsys_find_next,       "appFw.so GOT[Fsys_FindNext]" },
        { 0x0377add8u, (void *)g4media_c_fsys_open,            "appFw.so GOT[Fsys_Open]" },
        { 0x0377b548u, (void *)g4media_c_fsys_close,           "appFw.so GOT[Fsys_Close]" },
        { 0x0377b2b0u, (void *)g4media_c_fsys_mkdir,           "appFw.so GOT[Fsys_Mkdir]" },
        { 0x0377ace8u, (void *)g4media_c_fsys_remove,          "appFw.so GOT[Fsys_Remove]" },
    };

    if (mp5_base) {
        g4media_install_got_table(mp5_base, mp5_missing6_tbl,
                                  sizeof(mp5_missing6_tbl) / sizeof(mp5_missing6_tbl[0]));
    }

    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (api->available || g4media_custom_got_hook_cb != NULL) {
        g4media_install_got_table(mp5_base, mp5_fsys_tbl,
                                  sizeof(mp5_fsys_tbl) / sizeof(mp5_fsys_tbl[0]));
        g4media_install_got_table(ob5_base, ob5_fsys_tbl,
                                  sizeof(ob5_fsys_tbl) / sizeof(ob5_fsys_tbl[0]));
        g4media_install_got_table(app_base, app_fsys_tbl,
                                  sizeof(app_fsys_tbl) / sizeof(app_fsys_tbl[0]));
    }

    /* 安装 libmp5.so SetIssueEvent/GetMovieRecParam 与 appFw -> libmp5 mpr::* 包装，严格优先从 libmp5.so 解析防止落入 libObjShim.S 空桩 */
    void *h_mp5 = NULL;
    if (mp5_base) {
        h_mp5 = dlopen("libmp5.so", RTLD_NOLOAD | RTLD_LAZY);
        if (!h_mp5) {
            Dl_info dli;
            memset(&dli, 0, sizeof(dli));
            if (dladdr((const void *)mp5_base, &dli) && dli.dli_fname) {
                h_mp5 = dlopen(dli.dli_fname, RTLD_NOLOAD | RTLD_LAZY);
            }
        }
        if (!g4media_orig_mpr_set_issue_event) {
            g4media_orig_mpr_set_issue_event = (g4media_mpr_set_issue_event_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, 0x000c05e1u,
                "_ZN3mpr13SetIssueEventENS_5EVTIDEPvj", (const void *)g4media_wrap_mpr_set_issue_event);
        }
        if (!g4media_orig_mpr_get_movie_rec_param) {
            g4media_orig_mpr_get_movie_rec_param = (g4media_mpr_get_movie_rec_param_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, 0x000ea501u,
                "_ZN3mpr16GetMovieRecParamEPNS_13movieRecParamE", (const void *)g4media_wrap_mpr_get_movie_rec_param);
        }
        g4media_apply_got_slot(mp5_base, 0x002845dcu, (void *)g4media_wrap_mpr_set_issue_event, "libmp5.so GOT[mpr::SetIssueEvent]");
        g4media_apply_got_slot(mp5_base, 0x00286128u, (void *)g4media_wrap_mpr_get_movie_rec_param, "libmp5.so GOT[mpr::GetMovieRecParam]");
        if (!g4media_orig_send_msg_to_avbbc) {
            g4media_orig_send_msg_to_avbbc = (g4media_send_msg_to_avbbc_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, 0x0021367du,
                "_ZN3mpr5Codec14SendMsgToAvbbcEP10PayloadMprP12PayloadCodec", (const void *)g4media_wrap_codec_send_msg_to_avbbc);
        }
        g4media_apply_got_slot(mp5_base, 0x00285be0u, (void *)g4media_wrap_codec_send_msg_to_avbbc, "libmp5.so GOT[Codec::SendMsgToAvbbc]");
        if (g4media_custom_got_hook_cb == NULL) {
            static const uint8_t sig_sw[8] = { 0xb1u, 0xf1u, 0xffu, 0x3fu, 0xf0u, 0xb5u, 0x83u, 0xb0u };
            uintptr_t g5_sw_va = mp5_base + 0x000c07fcu;
            if (memcmp((const void *)g5_sw_va, sig_sw, 8u) == 0) {
                g4media_orig_avbbc_sig_wait = (g4media_sig_wait_fn_t)(g5_sw_va | 1u);
                g4media_apply_got_slot(mp5_base, 0x00284754u, (void *)g4media_wrap_avbbc_sig_wait,
                                       "libmp5.so GOT[signalLock::wait]");
            }
        }
        if (!g4media_orig_mpr_notify_movie_rec_err) {
            g4media_orig_mpr_notify_movie_rec_err = (g4media_mpr_notify_movie_rec_err_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, 0x000df8f1u,
                "_ZN3mpr19NotifyMovieRecErrorEjj", (const void *)g4media_wrap_mpr_notify_movie_rec_err);
        }
        if (!g4media_orig_mpr_movie_writer_cb) {
            g4media_orig_mpr_movie_writer_cb = (g4media_mpr_movie_writer_cb_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, 0x000dfb75u,
                "_ZN3mpr27CallbackPointForMovieWriterEjjiPvjS0_", (const void *)g4media_wrap_mpr_movie_writer_cb);
        }
        if (!g4media_orig_xdmac_transfer) {
            g4media_orig_xdmac_transfer = (g4media_xdmac_transfer_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, 0x00236efdu,
                "_ZN3mpr8XdmacLib8TransferEv", (const void *)g4media_wrap_xdmac_transfer);
        }
        if (!g4media_orig_codec_get_audio_info_read_list) {
            g4media_orig_codec_get_audio_info_read_list = (g4media_codec_get_audio_info_read_list_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, G4MEDIA_MP5_SYM_GET_AUDIO_INFO_READ_LIST,
                "_ZN3mpr5Codec20GetAudioInfoReadListEjjPSt6vectorINS_16AudioEncodeTable9AudioInfoESaIS3_EEb",
                (const void *)g4media_wrap_codec_get_audio_info_read_list);
        }
        g4media_apply_got_slot(mp5_base, 0x00287894u, (void *)g4media_wrap_mpr_notify_movie_rec_err, "libmp5.so GOT[mpr::NotifyMovieRecError]");
        g4media_apply_got_slot(mp5_base, 0x00287830u, (void *)g4media_wrap_mpr_movie_writer_cb, "libmp5.so GOT[mpr::CallbackPointForMovieWriter]");
        g4media_apply_got_slot(mp5_base, 0x00282888u, (void *)g4media_wrap_xdmac_transfer, "libmp5.so VTBL[XdmacLib::Transfer]");
        g4media_apply_got_slot(mp5_base, G4MEDIA_MP5_GOT_GET_AUDIO_INFO_READ_LIST, (void *)g4media_wrap_codec_get_audio_info_read_list, "libmp5.so GOT[Codec::GetAudioInfoReadList]");
    }
    if (app_base && mp5_base) {
        if (!g4media_orig_mpr_init) {
            g4media_orig_mpr_init = (g4media_mpr_init_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b15cu, mp5_base, 0x000c1dbdu,
                "_ZN3mpr4InitERKNS_11initInParamE", (const void *)g4media_wrap_mpr_init);
        }
        if (!g4media_orig_mpr_load) {
            g4media_orig_mpr_load = (g4media_mpr_load_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b428u, mp5_base, 0x000c71b9u,
                "_ZN3mpr4LoadERKNS_11loadInParamE", (const void *)g4media_wrap_mpr_load);
        }
        if (!g4media_orig_mpr_get_movie_remain) {
            g4media_orig_mpr_get_movie_remain = (g4media_mpr_get_movie_remain_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b63cu, mp5_base, 0x000dcb61u,
                "_ZN3mpr14GetMovieRemainERKNS_21getMovieRemainInParamEPNS_22getMovieRemainOutParamE",
                (const void *)g4media_wrap_mpr_get_movie_remain);
        }
        if (!g4media_orig_mpr_set_movie_rec_param) {
            g4media_orig_mpr_set_movie_rec_param = (g4media_mpr_set_movie_rec_param_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b654u, mp5_base, 0x000eb111u,
                "_ZN3mpr16SetMovieRecParamERKNS_13movieRecParamE", (const void *)g4media_wrap_mpr_set_movie_rec_param);
        }
        if (!g4media_orig_mpr_set_playback_param) {
            g4media_orig_mpr_set_playback_param = (g4media_mpr_set_playback_param_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b0ccu, mp5_base, 0x000eb0a9u,
                "_ZN3mpr16SetPlaybackParamERKNS_13playbackParamE", (const void *)g4media_wrap_mpr_set_playback_param);
        }
        if (!g4media_orig_mpr_read_still_image) {
            g4media_orig_mpr_read_still_image = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b350u, 0u, 0u,
                "_ZN3mpr14ReadStillImageERKNS_21readStillImageInParamE",
                (const void *)g4media_wrap_mpr_read_still_image);
        }
        if (!g4media_orig_mpr_cancel_read_still_image) {
            g4media_orig_mpr_cancel_read_still_image = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b648u, 0u, 0u,
                "_ZN3mpr20CancelReadStillImageERKNS_27cancelReadStillImageInParamE",
                (const void *)g4media_wrap_mpr_cancel_read_still_image);
        }
        if (!g4media_orig_mpr_enter_rec) {
            g4media_orig_mpr_enter_rec = (g4media_mpr_enter_rec_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b34cu, 0u, 0u,
                "_ZN3mpr8EnterRecERKNS_15enterRecInParamE", (const void *)g4media_wrap_mpr_enter_rec);
        }
        if (!g4media_orig_mpr_exit_rec) {
            g4media_orig_mpr_exit_rec = (g4media_mpr_exit_rec_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b394u, 0u, 0u,
                "_ZN3mpr7ExitRecERKNS_14exitRecInParamE", (const void *)g4media_wrap_mpr_exit_rec);
        }
        if (!g4media_orig_mpr_record_still) {
            g4media_orig_mpr_record_still = (g4media_mpr_record_still_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b2ecu, 0u, 0u,
                "_ZN3mpr11RecordStillERKNS_18recordStillInParamEPNS_19recordStillOutParamE",
                (const void *)g4media_wrap_mpr_record_still);
        }
        if (!g4media_orig_mpr_get_movie_rec_status_internal) {
            g4media_orig_mpr_get_movie_rec_status_internal = (g4media_mpr_get_movie_rec_status_internal_fn_t)g4media_resolve_mp5_sym(
                h_mp5, 0u, 0u, mp5_base, 0x000eb791u,
                "_ZN3mpr25GetMovieRecStatusInternalEPNS_25getMovieRecStatusOutParamE", NULL);
        }
        g4media_apply_got_slot(app_base, 0x0377b15cu, (void *)g4media_wrap_mpr_init, "appFw.so GOT[mpr::Init]");
        g4media_apply_got_slot(app_base, 0x0377b428u, (void *)g4media_wrap_mpr_load, "appFw.so GOT[mpr::Load]");
        g4media_apply_got_slot(app_base, 0x0377b63cu, (void *)g4media_wrap_mpr_get_movie_remain, "appFw.so GOT[mpr::GetMovieRemain]");
        g4media_apply_got_slot(app_base, 0x0377b654u, (void *)g4media_wrap_mpr_set_movie_rec_param, "appFw.so GOT[mpr::SetMovieRecParam]");
        g4media_apply_got_slot(app_base, 0x0377b0ccu, (void *)g4media_wrap_mpr_set_playback_param, "appFw.so GOT[mpr::SetPlaybackParam]");
        if (g4media_orig_mpr_read_still_image) {
            g4media_apply_got_slot(app_base, 0x0377b350u, (void *)g4media_wrap_mpr_read_still_image, "appFw.so GOT[mpr::ReadStillImage]");
        }
        if (g4media_orig_mpr_cancel_read_still_image) {
            g4media_apply_got_slot(app_base, 0x0377b648u, (void *)g4media_wrap_mpr_cancel_read_still_image, "appFw.so GOT[mpr::CancelReadStillImage]");
        }
        g4media_apply_got_slot(app_base, 0x0377b34cu, (void *)g4media_wrap_mpr_enter_rec, "appFw.so GOT[mpr::EnterRec]");
        g4media_apply_got_slot(app_base, 0x0377b394u, (void *)g4media_wrap_mpr_exit_rec, "appFw.so GOT[mpr::ExitRec]");
        g4media_apply_got_slot(app_base, 0x0377b2ecu, (void *)g4media_wrap_mpr_record_still, "appFw.so GOT[mpr::RecordStill]");
        if (!g4media_orig_mpr_pb_start) {
            g4media_orig_mpr_pb_start = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b3bcu, mp5_base, 0x000cd701u,
                "_ZN3mpr7PbStartERKNS_14pbStartInParamE", (const void *)g4media_wrap_mpr_pb_start);
        }
        if (!g4media_orig_mpr_pb_stop) {
            g4media_orig_mpr_pb_stop = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377af70u, mp5_base, 0x000cd5bdu,
                "_ZN3mpr6PbStopERKNS_13pbStopInParamE", (const void *)g4media_wrap_mpr_pb_stop);
        }
        if (!g4media_orig_mpr_audio_dec_start) {
            g4media_orig_mpr_audio_dec_start = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b2b8u, mp5_base, 0x000b7879u,
                "_ZN3mpr13AudioDecStartERKNS_20audioDecStartInParamE", (const void *)g4media_wrap_mpr_audio_dec_start);
        }
        if (!g4media_orig_mpr_audio_dec_stop) {
            g4media_orig_mpr_audio_dec_stop = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b160u, mp5_base, 0x000b7809u,
                "_ZN3mpr12AudioDecStopERKNS_19audioDecStopInParamE", (const void *)g4media_wrap_mpr_audio_dec_stop);
        }
        if (!g4media_orig_mpr_prepare_rec_start) {
            g4media_orig_mpr_prepare_rec_start = (g4media_mpr_record_still_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b4f8u, 0u, 0u,
                "_ZN3mpr15PrepareRecStartERKNS_22prepareRecStartInParamEPNS_23prepareRecStartOutParamE",
                (const void *)g4media_wrap_mpr_prepare_rec_start);
        }
        if (!g4media_orig_mpr_rec_start) {
            g4media_orig_mpr_rec_start = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b598u, 0u, 0u,
                "_ZN3mpr8RecStartERKNS_15recStartInParamE", (const void *)g4media_wrap_mpr_rec_start);
        }
        if (!g4media_orig_mpr_rec_stop) {
            g4media_orig_mpr_rec_stop = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b0a0u, 0u, 0u,
                "_ZN3mpr7RecStopERKNS_14recStopInParamE", (const void *)g4media_wrap_mpr_rec_stop);
        }
        if (!g4media_orig_mpr_pb_pause) {
            g4media_orig_mpr_pb_pause = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b3ccu, 0u, 0u,
                "_ZN3mpr7PbPauseERKNS_14pbPauseInParamE", (const void *)g4media_wrap_mpr_pb_pause);
        }
        if (!g4media_orig_mpr_pb_pause_release) {
            g4media_orig_mpr_pb_pause_release = (g4media_mpr_in_only_fn_t)g4media_resolve_mp5_sym(
                h_mp5, app_base, 0x0377b1e8u, 0u, 0u,
                "_ZN3mpr14PbPauseReleaseERKNS_21pbPauseReleaseInParamE", (const void *)g4media_wrap_mpr_pb_pause_release);
        }
        g4media_apply_got_slot(app_base, 0x0377b3bcu, (void *)g4media_wrap_mpr_pb_start, "appFw.so GOT[mpr::PbStart]");
        g4media_apply_got_slot(app_base, 0x0377af70u, (void *)g4media_wrap_mpr_pb_stop, "appFw.so GOT[mpr::PbStop]");
        g4media_apply_got_slot(app_base, 0x0377b2b8u, (void *)g4media_wrap_mpr_audio_dec_start, "appFw.so GOT[mpr::AudioDecStart]");
        g4media_apply_got_slot(app_base, 0x0377b160u, (void *)g4media_wrap_mpr_audio_dec_stop, "appFw.so GOT[mpr::AudioDecStop]");
        g4media_apply_got_slot(app_base, 0x0377b4f8u, (void *)g4media_wrap_mpr_prepare_rec_start, "appFw.so GOT[mpr::PrepareRecStart]");
        g4media_apply_got_slot(app_base, 0x0377b598u, (void *)g4media_wrap_mpr_rec_start, "appFw.so GOT[mpr::RecStart]");
        g4media_apply_got_slot(app_base, 0x0377b0a0u, (void *)g4media_wrap_mpr_rec_stop, "appFw.so GOT[mpr::RecStop]");
        g4media_apply_got_slot(app_base, 0x0377b3ccu, (void *)g4media_wrap_mpr_pb_pause, "appFw.so GOT[mpr::PbPause]");
        g4media_apply_got_slot(app_base, 0x0377b1e8u, (void *)g4media_wrap_mpr_pb_pause_release, "appFw.so GOT[mpr::PbPauseRelease]");

        /* 媒体管理闭环与 ShotMark (F2): 严格从 libmp5.so 解析真实导出，禁止回落至 libObjShim.S 空桩或四代符号 */
        if (h_mp5) {
            if (!g4media_orig_mpr_set_essence_mark_in_rec) {
                g4media_orig_mpr_set_essence_mark_in_rec = (g4media_mpr_in_only_fn_t)dlsym(
                    h_mp5, "_ZN3mpr19SetEssenceMarkInRecERKNS_23essenceMarkInRecInParamE");
            }
            if (!g4media_orig_mpr_set_essence_mark_in_play) {
                g4media_orig_mpr_set_essence_mark_in_play = (g4media_mpr_in_only_fn_t)dlsym(
                    h_mp5, "_ZN3mpr20SetEssenceMarkInPlayERKNS_24essenceMarkInPlayInParamE");
            }
            if (!g4media_orig_mpr_delete) {
                g4media_orig_mpr_delete = (g4media_mpr_mgmt5_fn_t)dlsym(h_mp5, "_ZN3mpr6DeleteEjjRKNS_12ContentsListEPbNS_12DeleteTargetE");
            }
            if (!g4media_orig_mpr_protect) {
                g4media_orig_mpr_protect = (g4media_mpr_mgmt5_fn_t)dlsym(h_mp5, "_ZN3mpr7ProtectEjNS_11ProtectCtrlEjRKNS_12ContentsListEPb");
            }
            if (!g4media_orig_mpr_rotate) {
                g4media_orig_mpr_rotate = (g4media_mpr_mgmt5_fn_t)dlsym(h_mp5, "_ZN3mpr6RotateEjijRKNS_12ContentsListEPb");
            }
            if (!g4media_orig_mpr_rating) {
                g4media_orig_mpr_rating = (g4media_mpr_mgmt5_fn_t)dlsym(h_mp5, "_ZN3mpr6RatingEjijRKNS_12ContentsListEPb");
            }
            if (!g4media_orig_mpr_repair) {
                g4media_orig_mpr_repair = (g4media_mpr_in_only_fn_t)dlsym(h_mp5, "_ZN3mpr6RepairERKNS_13repairInParamE");
            }
            if (!g4media_orig_mpr_flush_db) {
                g4media_orig_mpr_flush_db = (g4media_mpr_flush_db_fn_t)dlsym(h_mp5, "_ZN3mpr4file7flushDBEj");
            }
        }
        if (g4media_orig_mpr_set_essence_mark_in_rec || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377affcu, (void *)g4media_wrap_mpr_set_essence_mark_in_rec, "appFw.so GOT[mpr::SetEssenceMarkInRec]");
        }
        if (g4media_orig_mpr_set_essence_mark_in_play || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377b0f4u, (void *)g4media_wrap_mpr_set_essence_mark_in_play, "appFw.so GOT[mpr::SetEssenceMarkInPlay]");
        }
        if (g4media_orig_mpr_delete || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377ac44u, (void *)g4media_wrap_mpr_delete, "appFw.so GOT[mpr::Delete]");
        }
        if (g4media_orig_mpr_protect || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377b3a0u, (void *)g4media_wrap_mpr_protect, "appFw.so GOT[mpr::Protect]");
        }
        if (g4media_orig_mpr_rotate || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377ad24u, (void *)g4media_wrap_mpr_rotate, "appFw.so GOT[mpr::Rotate]");
        }
        if (g4media_orig_mpr_rating || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377b128u, (void *)g4media_wrap_mpr_rating, "appFw.so GOT[mpr::Rating]");
        }
        if (g4media_orig_mpr_repair || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377b5acu, (void *)g4media_wrap_mpr_repair, "appFw.so GOT[mpr::Repair]");
        }
        if (g4media_orig_mpr_flush_db || g4media_custom_got_hook_cb) {
            g4media_apply_got_slot(app_base, 0x0377ac7cu, (void *)g4media_wrap_mpr_flush_db, "appFw.so GOT[mpr::file::flushDB]");
        }
        if (g4media_custom_got_hook_cb == NULL && g4media_appfw_dmm_remap_enabled) {
            static const uint8_t sig_appfw_dmm_alloc_core[8]    = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0x87u, 0xb0u, 0x02u, 0xafu};
            static const uint8_t sig_appfw_dmm_free_core[8]     = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x86u, 0xb0u, 0x02u, 0xafu};
            static const uint8_t sig_appfw_dmm_get_unit_size[8] = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x86u, 0xb0u, 0x02u, 0xafu};
            g4media_orig_appfw_dmm_alloc_core = (g4media_appfw_dmm_alloc_core_fn_t)g4media_install_tramp8(
                app_base + 0x02b74098u, sig_appfw_dmm_alloc_core,
                (void *)g4media_hook_appfw_dmm_alloc_core, "appFw:dmm_alloc_core");
            g4media_orig_appfw_dmm_free_core = (g4media_appfw_dmm_free_core_fn_t)g4media_install_tramp8(
                app_base + 0x02b73f78u, sig_appfw_dmm_free_core,
                (void *)g4media_hook_appfw_dmm_free_core, "appFw:dmm_free_core");
            g4media_orig_appfw_dmm_get_unit_size = (g4media_appfw_dmm_get_unit_size_fn_t)g4media_install_tramp8(
                app_base + 0x02b747b0u, sig_appfw_dmm_get_unit_size,
                (void *)g4media_hook_appfw_dmm_get_unit_size, "appFw:dmm_get_unit_size");
        }
    }
    if (h_mp5) {
        dlclose(h_mp5);
    }

    if (mp5_base && g4media_custom_got_hook_cb == NULL) {
        static const uint8_t sig_dmm_alloc_core[8]     = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0x9bu, 0xb0u, 0x00u, 0xafu};
        static const uint8_t sig_dmm_close_and_free[8] = {0x80u, 0xb5u, 0x04u, 0x21u, 0x00u, 0xafu, 0x02u, 0x22u};
        static const uint8_t sig_dcf_load[8]           = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0x8bu, 0xb0u, 0x00u, 0xafu};
        static const uint8_t sig_dcf_remain[8]         = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0x99u, 0xb0u, 0x00u, 0xafu};
        static const uint8_t sig_calc_movie_remain[8]  = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0xadu, 0xf5u, 0x9cu, 0x6du};
        static const uint8_t sig_sidb_get_remain[8]     = {0x2du, 0xe9u, 0xf0u, 0x4fu, 0x87u, 0xb0u, 0x00u, 0xafu};
        static const uint8_t sig_calc_record_time[8]    = {0x84u, 0xb0u, 0x2du, 0xe9u, 0xf0u, 0x4fu, 0x9fu, 0xb0u};
        static const uint8_t sig_rate_check[8]          = {0x82u, 0xb0u, 0xf0u, 0xb5u, 0xadu, 0xf5u, 0x09u, 0x7du};
        static const uint8_t sig_xavcs_blog[8]          = {0x2du, 0xe9u, 0xf0u, 0x41u, 0x82u, 0xb0u, 0x0du, 0x46u};

        g4media_orig_dmm_alloc_core = (g4media_dmm_alloc_core_fn_t)g4media_install_tramp8(
            mp5_base + 0x002371b8u, sig_dmm_alloc_core, (void *)g4media_hook_dmm_alloc_core, "libmp5:dmm_alloc_core");
        g4media_orig_dmm_close_and_free = (g4media_dmm_close_and_free_fn_t)g4media_install_tramp8(
            mp5_base + 0x00237770u, sig_dmm_close_and_free, (void *)g4media_hook_dmm_close_and_free, "libmp5:dmm_close_and_free");
        g4media_orig_dcf_load = (g4media_dcf_load_fn_t)g4media_install_tramp8(
            mp5_base + 0x0010c11cu, sig_dcf_load, (void *)g4media_hook_dcf_load, "libmp5:DcfNamer_Load");
        g4media_orig_dcf_remain_folders = (g4media_dcf_remain_folders_fn_t)g4media_install_tramp8(
            mp5_base + 0x0010da50u, sig_dcf_remain, (void *)g4media_hook_dcf_remain_folders, "libmp5:DcfNamer_GetRemainSlotFolders");
        g4media_orig_calc_movie_remain = (g4media_calc_movie_remain_fn_t)g4media_install_tramp8(
            mp5_base + 0x001129b8u, sig_calc_movie_remain, (void *)g4media_hook_calc_movie_remain, "libmp5:CalcMovieRemain");
        g4media_orig_sidb_get_remain = (g4media_sidb_get_remain_fn_t)g4media_install_tramp8(
            mp5_base + 0x002177bcu, sig_sidb_get_remain, (void *)g4media_hook_sidb_get_remain, "libmp5:sidb_GetRemain");
        g4media_orig_calc_recordable_time = (g4media_calc_recordable_time_fn_t)g4media_install_tramp8(
            mp5_base + 0x00111018u, sig_calc_record_time, (void *)g4media_hook_calc_recordable_time, "libmp5:CalcRecordableTime");
        g4media_orig_rate_check = (g4media_rate_check_fn_t)g4media_install_tramp8(
            mp5_base + 0x000f49fcu, sig_rate_check, (void *)g4media_hook_rate_check, "libmp5:RateCheck_GetMediaTransferRateInh");
        g4media_orig_xavcs_blog = (g4media_xavcs_blog_fn_t)g4media_install_tramp8(
            mp5_base + 0x00100f34u, sig_xavcs_blog, (void *)g4media_hook_xavcs_blog, "libmp5:XavcsMovieWriter_blog");
    }

    if (g4media_custom_got_hook_cb == NULL) {
        void *h_uipc = NULL;
        (void)dlerror();
        void *p_reg_cb = dlsym(RTLD_DEFAULT, "osal_reg_msg_queue_cb");
        if (p_reg_cb == NULL) {
            h_uipc = dlopen("libosal_uipc.so", RTLD_NOLOAD | RTLD_LAZY);
            if (h_uipc != NULL) {
                (void)dlerror();
                p_reg_cb = dlsym(h_uipc, "osal_reg_msg_queue_cb");
            }
        }
        if (p_reg_cb != NULL) {
            static const uint8_t sig_osal_reg_cb[8] = {0x10u, 0xf4u, 0x00u, 0x4fu, 0x2du, 0xe9u, 0xf0u, 0x47u};
            g4media_orig_osal_reg_msg_queue_cb = (g4media_osal_reg_msg_queue_cb_fn_t)g4media_install_tramp8(
                ((uintptr_t)p_reg_cb) & ~(uintptr_t)1u, sig_osal_reg_cb,
                (void *)g4media_hook_osal_reg_msg_queue_cb, "libosal_uipc:osal_reg_msg_queue_cb");
        }
        if (h_uipc != NULL) {
            dlclose(h_uipc);
        }
        if (g4media_mpr_base != 0u) {
            static const uint8_t sig_g4mpr_avbbc_cb[8] = {0xb0u, 0xb5u, 0x04u, 0x46u, 0x00u, 0xafu, 0xc0u, 0x69u};
            g4media_orig_g4mpr_avbbc_cb = (g4media_avbbc_cb_fn_t)g4media_install_tramp8(
                g4media_mpr_base + 0x00372d9cu, sig_g4mpr_avbbc_cb,
                (void *)g4media_hook_g4mpr_avbbc_cb, "libmpr:avbbc_00c70047_cb");
        }
        g4fsys_orig_mcmn_log_str = (g4fsys_mcmn_log_str_fn_t)dlsym(RTLD_DEFAULT, "mcmn_log_record_string");
        uintptr_t fsys_base = g4hook_find_module_base("libInfraFsys.so");
        if (fsys_base != 0u && g4fsys_orig_mcmn_log_str != NULL) {
            g4media_apply_got_slot(fsys_base, 0x0006fd64u, (void *)g4fsys_wrap_mcmn_log_str,
                                   "libInfraFsys.so GOT[mcmn_log_record_string]");
        }
    }

    logf_("G4_MEDIA: v34 C-API Fsys_* GOT、DMM 0x660/DcfNamer 与 MovieRecParam 规范化桥接装载完成 (app=%p mp5=%p ob5=%p g4_avail=%d)",
          (void *)app_base, (void *)mp5_base, (void *)ob5_base, api->available);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_MEDIA_H */
