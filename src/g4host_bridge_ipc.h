/**
 * @file g4host_bridge_ipc.h
 * @brief CamUserIf 跨代 OSAL IPC 消息包原地改写/规范化模块 (四代 <-> 五代)
 *
 * 从 appFwBoot_g4host.c 抽离的纯协议二进制结构改写函数，供真机注入与主机/ARM
 * 单元测试共同复用与回归验证：
 *   1. g5_rewrite_pid_4074_g5_to_g4_inplace  - PID 0x4074 全量设置同步包 (G5 -> G4)
 *   2. g5_sanitize_pid_4049_nolens_lock     - PID 0x4049 无镜头快门锁放行 (G5 -> G4)
 *   3. g5_rewrite_nid_204e_g4_to_g5_inplace - NID 0x204e 初始化全量同步包 (G4 -> G5)
 *   4. g5_rewrite_nid_1006_g4_to_g5         - NID 0x1006 静态拍摄信息通知 (G4 -> G5, +0x20 B)
 *   5. g5_normalize_nid_2040_gain_inplace   - NID 0x2040 ISO/Gain 索引越界钳位 (G4 -> G5)
 *   6. g5_sanitize_pid_401b_cap_mode_inplace - PID 0x401b 连拍 cap_mode 0x21->0x01 及可选 Hi+ (G5 -> G4)
 *   7. g5_apply_pid_400e_cont_hi_plus_inplace / g5_apply_pid_4074_cont_hi_plus_inplace - 连拍 Hi+ 升级
 */

#ifndef G4HOST_BRIDGE_IPC_H
#define G4HOST_BRIDGE_IPC_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline uint32_t g5_ipc_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint16_t g5_ipc_u16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

typedef struct {
    int      nolens_filled;
    uint16_t pid_4099_before;
    uint8_t  val_4099_before;
    uint8_t  val_4099_after;
    uint16_t pid_40e3;
    uint8_t  val_40e3_before;
    uint8_t  val_40e3;
    uint16_t pid_4105;
    uint8_t  val_4105;
    uint16_t pid_416f;
    uint8_t  val_416f;
    uint8_t  val_40a1;
    uint8_t  val_40a2;
    uint8_t  val_40a3;
    uint8_t  val_4116;
    uint8_t  target_is_movie;
    uint8_t  val_40de_before;
    uint8_t  val_40de_after;
} g5_4074_fix_info_t;

/* #18: ZV-1M2 UI selection, separate from the G4 wire polarity.
 * Recheck 1/2 against G5_MENU_EFCS_WR on the target camera. */
static inline uint8_t g5_menu_efcs_enabled(uint8_t selection)
{
    return selection == 1u;
}

/* 四代 libObj.so (+0x00b15950 SetFrontEShutterModeForLiro) 实证极性：0=ON(0x02b4), 1=OFF(0x02b5) */
static inline uint8_t g5_ipc_efcs_wire_val(uint8_t efcs_on)
{
    return (efcs_on != 0u) ? 0u : 1u;
}

/* 合成四代 AV-CAM 快门硬件三元组 (0x4105, 0x4099, 0x40e3) */
static inline void g5_ipc_shutter_hw_triplet(
    uint8_t efcs_on, uint8_t want_silent, uint8_t shutter_type,
    uint8_t *out_4105, uint8_t *out_4099, uint8_t *out_40e3)
{
    /* Gen4 libObj.so 0xb2888c: AUTO/MECHA/ELEC are independent of EFCS. */
    uint8_t we3 = (want_silent != 0u || shutter_type == 2u);
    uint8_t w05 = we3 ? 2u : (shutter_type == 1u ? 1u : 0u);
    uint8_t w99 = we3 ? 0u : g5_ipc_efcs_wire_val(efcs_on);
    if (out_4105) *out_4105 = w05;
    if (out_4099) *out_4099 = w99;
    if (out_40e3) *out_40e3 = we3;
}

/* Standalone packets and 4074 must agree even when donor defaults are stale. */
static inline uint8_t g5_shutter_single_value(uint16_t pid, uint8_t original,
                                              uint8_t efcs, uint8_t silent, uint8_t shutter_type)
{
    uint8_t w05, w99, we3;
    g5_ipc_shutter_hw_triplet(efcs, silent, shutter_type, &w05, &w99, &we3);
    if (pid == 0x4105u) return w05;
    if (pid == 0x4099u) return w99;
    if (pid == 0x40e3u) return we3;
    return original;
}

/* PID 0x4074 跨代包原地改写 (兼容 osal_msg_size 池桶尺寸 sz >= 0x704):
 *   1) 补齐四代 0x4085 (SET_NO_LENS_RELEASE_MODE)=1 @+0x304，解锁手动镜头快门 (保持 0x40b8 @+0x3f1 为 0);
 *   2) SET_FRONT_ESHUTTER @+0x329: see g5_ipc_shutter_hw_triplet.
 *   3) 剔除 buf[0x63c] (0x412e 五代第 2 字节)，左移 0x4131..0x416f (0x63 B) 到 +0x63c..+0x69e;
 *   4) 清零尾部 0x69f..0x703 (0x65 B，清除残余及 8 条五代独有字段 0x4171..0x417a)。
 */
static inline int g5_rewrite_pid_4074_g5_to_g4_inplace(uint8_t *buf, uint32_t sz, uint8_t want_efcs,
    uint8_t want_silent, uint8_t shutter_type, g5_4074_fix_info_t *info)
{
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    if (buf == NULL || sz < 0x704u) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x4074u) {
        return 0;
    }
    /* 幂等保护：若 +0x63c 处已是 0x4131 说明已完成左移 */
    if (g5_ipc_u16le(&buf[0x63cu + 2u]) == 0x4131u) {
        return 0;
    }
    /* 直接读取 0x4074 载荷内 fixed[0x0d4] (0=拍照, 1=视频) 原子锁定目标态，防止切模式竞态留存 0x40de */
    uint8_t is_movie = (buf[0x0d4u] == 1u) ? 1u : 0u;
    uint16_t pid_4105_tag = g5_ipc_u16le(&buf[0x567u + 2u]);
    if (info != NULL) {
        info->target_is_movie = is_movie;
        info->val_40de_before = buf[0x488u];
        info->pid_4099_before = g5_ipc_u16le(&buf[0x329u + 2u]);
        info->val_4099_before = buf[0x331u];
        info->val_40a1 = buf[0x369u];
        info->val_40a2 = buf[0x372u];
        info->val_40a3 = buf[0x37bu];
        info->val_4116 = buf[0x5e0u];
        info->pid_40e3 = g5_ipc_u16le(&buf[0x4b0u + 2u]);
        info->val_40e3_before = buf[0x4b8u];
        info->val_40e3 = buf[0x4b8u];
        info->pid_4105 = pid_4105_tag;
        info->val_4105 = buf[0x56fu];
    }
    if (!is_movie && g5_ipc_u16le(&buf[0x482u]) == 0x40deu) {
        buf[0x488u] = 0u;
    }
    if (info != NULL) {
        info->val_40de_after = buf[0x488u];
    }
    uint8_t w05 = 1u, w99 = 0u, we3 = 0u;
    /* The donor packet may default to ELEC even with no menu selection. */
    g5_ipc_shutter_hw_triplet(want_efcs, want_silent, shutter_type, &w05, &w99, &we3);
    if (g5_ipc_u16le(&buf[0x4b0u + 2u]) == 0x40e3u) {
        buf[0x4b8u] = we3;
        if (info != NULL) {
            info->val_40e3 = we3;
        }
    }
    if (pid_4105_tag == 0x4105u) {
        buf[0x56fu] = w05;
        if (info != NULL) {
            info->val_4105 = w05;
        }
    }
    if (buf[0x304u] == 0u && buf[0x306u] == 0u && buf[0x307u] == 0u) {
        buf[0x304u] = 5u;
        buf[0x305u] = 0u;
        buf[0x306u] = 0x85u;
        buf[0x307u] = 0x40u;
        memcpy(&buf[0x308u], &buf[4], 4u);
        buf[0x30cu] = 1u;
        if (info != NULL) {
            info->nolens_filled = 1;
        }
    }
    /* 补齐/覆写四代 0x4099 (SET_FRONT_ESHUTTER) @+0x329 (9B): 真值表 w99 (0=EFCS ON/静音, 1=双帘机械) */
    buf[0x329u] = 5u;
    buf[0x32au] = 0u;
    buf[0x32bu] = 0x99u;
    buf[0x32cu] = 0x40u;
    memcpy(&buf[0x32du], &buf[4], 4u);
    buf[0x331u] = w99;
    if (info != NULL) {
        info->val_4099_after = w99;
    }
    memmove(buf + 0x63cu, buf + 0x63du, 0x63u);
    memset(buf + 0x69fu, 0, 0x704u - 0x69fu);
    if (info != NULL) {
        info->pid_416f = g5_ipc_u16le(&buf[0x696u + 2u]);
        info->val_416f = buf[0x69eu];
    }
    return 1;
}

/* 镜头光学补偿全自动注入 (0x40a1 阴影 / 0x40a2 色差 / 0x40a3 畸变 @+0x361/+0x36a/+0x373, 各 9B) */
static inline int g5_apply_pid_4074_lens_comp_inplace(uint8_t *buf, uint32_t sz, int force_auto)
{
    if (!force_auto || buf == NULL || sz < 0x704u) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x4074u) {
        return 0;
    }
    static const uint32_t k_offs[3] = { 0x361u, 0x36au, 0x373u };
    static const uint16_t k_pids[3] = { 0x40a1u, 0x40a2u, 0x40a3u };
    for (int i = 0; i < 3; i++) {
        uint32_t off = k_offs[i];
        buf[off + 0u] = 5u;
        buf[off + 1u] = 0u;
        buf[off + 2u] = (uint8_t)(k_pids[i] & 0xffu);
        buf[off + 3u] = (uint8_t)(k_pids[i] >> 8);
        memcpy(&buf[off + 4u], &buf[4], 4u);
        buf[off + 8u] = 1u; /* AUTO */
    }
    return 1;
}

/* #7: 四代 NID 0x2037 (13B) -> 五代 (14B) byte[13] (track_execute_status) 合成:
 * 四代 msg[8]=uc_FaceTrackStatus, msg[9]=uc_ObjTrackStatus, msg[12]=mode (0/1/2), 缺失 byte[13]。
 * 五代 convert_tracking_status_notify (0x02b437e0):
 *   byte[13]==0 -> NOT_TRACKING (隐藏取消按钮)
 *   byte[13]==1 -> S1_CUSTOM_TRACKING (半按跟踪, 不弹触屏取消按钮)
 *   byte[13]==3 -> CENTER_TOUCH_TRACKING (置 PRM_is_on_touch_tracking_for_display=1, 显示原生取消跟踪按钮)
 * movie_refocus_active!=0 时（来自视频模式 NID 0x20b5 或 PID 0x4122 激活态）同样保持 b13=3 以显示取消跟踪按钮。
 */
static inline uint8_t g5_synthesize_nid_2037_tail_ex(
    const uint8_t *msg,
    uint32_t msz,
    int s1_pressed,
    int movie_refocus_active,
    int *io_touch_tracking_active)
{
    if (msg == NULL || msz < 13u) {
        if (movie_refocus_active != 0) {
            if (io_touch_tracking_active != NULL) {
                *io_touch_tracking_active = 1;
            }
            return 3u;
        }
        if (io_touch_tracking_active != NULL) {
            *io_touch_tracking_active = 0;
        }
        return 0u;
    }
    uint8_t obj_trk = msg[9];
    if (obj_trk != 0u || movie_refocus_active != 0) {
        int was_touch = (io_touch_tracking_active != NULL && *io_touch_tracking_active != 0) ? 1 : 0;
        if (movie_refocus_active != 0 || was_touch || !s1_pressed) {
            if (io_touch_tracking_active != NULL) {
                *io_touch_tracking_active = 1;
            }
            return 3u; /* TRACK_EXECUTE_STATUS_CENTER_TOUCH_TRACKING */
        }
        return 1u; /* TRACK_EXECUTE_STATUS_S1_CUSTOM_TRACKING */
    }
    if (io_touch_tracking_active != NULL) {
        *io_touch_tracking_active = 0;
    }
    return 0u;
}

static inline uint8_t g5_synthesize_nid_2037_tail(
    const uint8_t *msg,
    uint32_t msz,
    int s1_pressed,
    int *io_touch_tracking_active)
{
    return g5_synthesize_nid_2037_tail_ex(msg, msz, s1_pressed, 0, io_touch_tracking_active);
}

/* NID 0x204e 跨代包原地重排 (兼容池桶尺寸 sz >= 0x5b9):
 * 补齐 0x2037 缺失第 6 字节 (buf[0x20a] 补 0)，顺移 0x2038..0x20b3 并用 0x20b5 空项替换五代移除的 0x20b4
 */
static inline int g5_rewrite_nid_204e_g4_to_g5_inplace(uint8_t *buf, uint32_t sz)
{
    if (buf == NULL || sz < 0x5b9u) {
        return 0;
    }
    if (buf[0] != 6u || g5_ipc_u16le(&buf[2]) != 0x204eu) {
        return 0;
    }
    /* 幂等保护：若 +0x5b0 处已是 0x20b5 说明已完成重排 */
    if (g5_ipc_u16le(&buf[0x5b0u + 2u]) == 0x20b5u) {
        return 0;
    }
    static const uint8_t k_nid_20b5[9] = { 0x06u, 0x00u, 0xb5u, 0x20u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    uint8_t tmp[0x5b9u];
    memcpy(tmp, buf, 0x20au);
    tmp[0x20au] = 0u;
    memcpy(tmp + 0x20bu, buf + 0x20au, 0x3a5u);
    memcpy(tmp + 0x5b0u, k_nid_20b5, 9u);
    memcpy(buf, tmp, 0x5b9u);
    return 1;
}

/* NID 0x1006 (NID_STILL_INFO_NOTIFY) 四代->五代结构对齐:
 * Gen4 RawInfo (0x120 B) -> Gen5 RawInfo (0x140 B) 不是简单在尾部插 0x20 零:
 *   共同前缀 [0x000..0x253] = hdr+common_info+JpgInfo+RawInfo.exifSrcInfo+thumJpg+developSrcInfo[0..5]
 *   Gen5 在 RawInfo 内新增两个 0x10 B 槽位 (+0x0f0 IFD0 preview dims 与 +0x120 mainJpg):
 *     Gen4 +0x254 screenNail -> Gen5 +0x264
 *     Gen4 +0x264 rawMain    -> Gen5 +0x274
 *     Gen4 +0x274 rawAddInfo -> Gen5 +0x294
 *   随后 prop 0x100e/0x100f (+0x284..0x29b) -> +0x2a4..0x2bb (fmt@0x2a8),
 *        prop 0x1012 (+0x2a0..0x2a7)        -> +0x2bc..0x2c3；+0x254..0x263 与 +0x284..0x293 保持 0。
 * 旧版“整段后移 0x20”会把 24MB Bayer 写进 screenNail 槽，导致 .ARW 只剩 EXIF、图像解码失败。
 */
static inline int g5_rewrite_nid_1006_g4_to_g5(const uint8_t *in, uint32_t in_sz, uint8_t *out, uint32_t *out_sz)
{
    if (in == NULL || out == NULL || in_sz < 0x2acu) {
        return 0;
    }
    if (in[0] != 4u || g5_ipc_u16le(&in[2]) != 0x1006u) {
        return 0;
    }
    uint32_t g4_fmt = g5_ipc_u32le(&in[0x288u]);
    if (g4_fmt > 2u) {
        return 0;
    }
    memset(out, 0, 0x2ccu);
    memcpy(out, in, 0x254u);
    memcpy(out + 0x264u, in + 0x254u, 0x10u); /* screenNail: Gen4 +0x0f0 -> Gen5 +0x100 */
    memcpy(out + 0x274u, in + 0x264u, 0x10u); /* rawMain:    Gen4 +0x100 -> Gen5 +0x110 */
    memcpy(out + 0x294u, in + 0x274u, 0x10u); /* rawAddInfo: Gen4 +0x110 -> Gen5 +0x130 */
    memcpy(out + 0x2a4u, in + 0x284u, 0x18u); /* prop 0x100e + 0x100f, fmt@+0x2a8 */
    memcpy(out + 0x2bcu, in + 0x2a0u, 0x08u); /* prop 0x1012: jpg/raw id */
    if (out_sz != NULL) {
        *out_sz = 0x2ccu;
    }
    return 1;
}

/* 拦截 CamUserIf PID 0x4049 (PID_SET_RELEASE_LOCK, mask=0x200000 缺省无镜头锁):
 * 当有效 setting_release_wo_lens == 0 (ENABLE) 且 UI 仍尝试下发无镜头锁 (enable=1) 时改写为 0。 */
static inline int g5_sanitize_pid_4049_nolens_lock(uint8_t *buf, uint32_t sz, uint8_t effective_release_wo_lens)
{
    if (buf == NULL || sz < 13u || effective_release_wo_lens != 0u) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x4049u) {
        return 0;
    }
    if (g5_ipc_u32le(&buf[8]) != 0x200000u || buf[12] != 1u) {
        return 0;
    }
    buf[12] = 0u;
    return 1;
}

/* 规范化 NID 0x2040 (NID_GAIN): 越界 gain_idx 钳位至 [0x07, 0x2f]；仅非法 mode_flag (>1) 时归零 */
static inline int g5_normalize_nid_2040_gain_inplace(
    uint8_t *buf, uint32_t sz,
    uint8_t *out_raw_idx, uint8_t *out_raw_flag, uint8_t *out_norm_idx)
{
    if (buf == NULL || (sz != 0u && sz < 10u)) {
        return 0;
    }
    if (buf[0] != 6u || g5_ipc_u16le(&buf[2]) != 0x2040u) {
        return 0;
    }
    uint8_t raw_idx = buf[8];
    uint8_t raw_flag = buf[9];
    if (raw_idx >= 0x07u && raw_idx <= 0x2fu && raw_flag <= 1u) {
        return 0;
    }
    uint8_t norm_idx = (raw_idx < 0x07u) ? 0x07u : ((raw_idx > 0x2fu) ? 0x2fu : raw_idx);
    buf[8] = norm_idx;
    buf[9] = (raw_flag <= 1u) ? raw_flag : 0u;
    if (out_raw_idx != NULL)  *out_raw_idx  = raw_idx;
    if (out_raw_flag != NULL) *out_raw_flag = raw_flag;
    if (out_norm_idx != NULL) *out_norm_idx = norm_idx;
    return 1;
}

/* 防闪烁模式覆写 (PID 0x4116 @+0x5d8, 9B): force_on!=0 时强制 开启(1) */
static inline int g5_apply_pid_4074_anti_flicker_inplace(uint8_t *buf, uint32_t sz, int force_on)
{
    if (!force_on || buf == NULL || sz < 0x704u) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x4074u) {
        return 0;
    }
    buf[0x5d8u + 0u] = 5u;
    buf[0x5d8u + 1u] = 0u;
    buf[0x5d8u + 2u] = 0x16u;
    buf[0x5d8u + 3u] = 0x41u;
    memcpy(&buf[0x5d8u + 4u], &buf[4], 4u);
    buf[0x5e0u] = 1u;
    return 1;
}

/* 规范化 PID 0x401b (PID_SET_CAP_MODE, G5 -> G4):
 *   1) 五代 ZV-1M2 连拍 Hi 下发 cap_mode=0x21 (堆栈高速管线)，四代 ZV-E10 ExcConf[0x40]=0 不支持 0x21，
 *      直接下发会导致实拍 2 张后底层硬复位；必须改写为四代合法的 0x01。
 *   2) 当 map_hi_to_hi_plus!=0 且 cap_mode==0x01、cont_speed==0 (Hi) 时，升级为 3 (ZV-E10 Hi+ 11fps)。
 */
static inline int g5_sanitize_pid_401b_cap_mode_inplace(
    uint8_t *buf, uint32_t sz, int map_hi_to_hi_plus,
    uint8_t *out_orig_cap, uint8_t *out_new_cap,
    uint8_t *out_orig_spd, uint8_t *out_new_spd)
{
    if (buf == NULL || (sz != 0u && sz < 10u)) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x401bu) {
        return 0;
    }
    uint8_t orig_cap = buf[8];
    uint8_t orig_spd = buf[9];
    uint8_t new_cap  = orig_cap;
    uint8_t new_spd  = orig_spd;
    if (new_cap == 0x21u || new_cap == 0x1au) {
        new_cap = 0x01u;
    }
    if (map_hi_to_hi_plus != 0 && new_cap == 0x01u && new_spd == 0u) {
        new_spd = 3u;
    }
    if (new_cap == orig_cap && new_spd == orig_spd) {
        return 0;
    }
    buf[8] = new_cap;
    buf[9] = new_spd;
    if (out_orig_cap != NULL) *out_orig_cap = orig_cap;
    if (out_new_cap != NULL)  *out_new_cap  = new_cap;
    if (out_orig_spd != NULL) *out_orig_spd = orig_spd;
    if (out_new_spd != NULL)  *out_new_spd  = new_spd;
    return 1;
}

/* 可选：将独立 PID 0x400e (PID_SET_DRIVE_MODE) 中连拍 Hi (drive=1, spd=0) 升级为 ZV-E10 Hi+ (spd=3) */
static inline int g5_apply_pid_400e_cont_hi_plus_inplace(
    uint8_t *buf, uint32_t sz, int map_hi_to_hi_plus,
    uint8_t *out_orig_spd, uint8_t *out_new_spd)
{
    if (!map_hi_to_hi_plus || buf == NULL || (sz != 0u && sz < 10u)) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x400eu) {
        return 0;
    }
    if (buf[8] != 1u || buf[9] != 0u) {
        return 0;
    }
    buf[9] = 3u;
    if (out_orig_spd != NULL) *out_orig_spd = 0u;
    if (out_new_spd != NULL)  *out_new_spd  = 3u;
    return 1;
}

/* 可选：将全量同步包 PID 0x4074 @+0x4a 内嵌 PID 0x400e 中连拍 Hi (drive=1, spd=0) 升级为 Hi+ (spd=3) */
static inline int g5_apply_pid_4074_cont_hi_plus_inplace(uint8_t *buf, uint32_t sz, int map_hi_to_hi_plus)
{
    if (!map_hi_to_hi_plus || buf == NULL || sz < 0x704u) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x4074u) {
        return 0;
    }
    if (buf[0x4au] == 5u && g5_ipc_u16le(&buf[0x4au + 2u]) == 0x400eu &&
        buf[0x4au + 8u] == 1u && buf[0x4au + 9u] == 0u) {
        buf[0x4au + 9u] = 3u;
        return 1;
    }
    return 0;
}

/* NID 0x1006 1s 滑动窗口高频连拍水位统计 */
typedef struct {
    uint32_t total;
    uint32_t inplace;
    uint32_t realloc_cnt;
    uint32_t skip;
    uint32_t short_pkt;
    uint64_t win_start_ms;
    uint32_t win_cnt;
    uint32_t peak_per_sec;
} g5_nid_1006_burst_stats_t;

static inline uint32_t g5_nid_1006_record_burst(
    g5_nid_1006_burst_stats_t *st, uint64_t now_ms, int outcome)
{
    if (!st) return 0u;
    st->total++;
    switch (outcome) {
        case 1: st->inplace++;     break;
        case 2: st->realloc_cnt++; break;
        case 3: st->skip++;        break;
        case 4: st->short_pkt++;   break;
        default: break;
    }
    if (st->win_start_ms == 0ULL || now_ms < st->win_start_ms ||
        (now_ms - st->win_start_ms) >= 1000ULL) {
        st->win_start_ms = now_ms;
        st->win_cnt = 1u;
    } else {
        st->win_cnt++;
    }
    if (st->win_cnt > st->peak_per_sec) {
        st->peak_per_sec = st->win_cnt;
    }
    return st->peak_per_sec;
}

/* 独立 PID 0x412e 跨代清洗：五代发 10B（末尾多 1B），四代仅收 9B */
static inline int g5_sanitize_pid_412e_inplace(uint8_t *buf, uint32_t sz, uint32_t *out_new_sz)
{
    if (buf == NULL || sz < 10u) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x412eu) {
        return 0;
    }
    buf[9] = 0u;
    if (out_new_sz != NULL) {
        *out_new_sz = 9u;
    }
    return 1;
}

/* 首次 4074 必须落在启动阶段。先出现独立 ISO 调节时以当前曝光为准。 */
static inline int g5_claim_boot_iso(volatile uint32_t *seen, uint16_t pid,
                                    uint64_t start_ms, uint64_t now_ms, uint32_t suspend_epoch)
{
    if (pid != 0x4074u && pid != 0x4032u) return 0;
    if (__atomic_exchange_n(seen, 1u, __ATOMIC_ACQ_REL)) return 0;
    return pid == 0x4074u && !suspend_epoch && start_ms && now_ms >= start_ms &&
           now_ms - start_ms <= 30000u;
}

/* 仅首次静态照片配置允许恢复保存的高感。单独调节 ISO 或唤醒不能重放旧值。 */
static inline uint32_t g5_boot_iso_target(int first_config, uint32_t setting, uint8_t saved,
                                          uint8_t wire, uint32_t app, uint32_t family,
                                          uint32_t pp, uint32_t ceiling, uint32_t floor,
                                          uint8_t limit, uint8_t inhibit)
{
    if (!first_config || app != 2u || family != 0u || pp || limit || inhibit ||
        saved <= setting || saved > 32u || saved > ceiling || saved < floor)
        return setting;
    if ((setting == 26u && wire == 0x20u) || (setting == 30u && wire == 0x24u))
        return saved;
    return setting;
}

/* PID 0x4032 (PID_SET_ISO) 下行线码修正 (G5 -> G4):
 * 五代 ZV-1M2 会把高感钳位在 wire=0x20 (ISO 12800)，把低感钳位在 wire=0x0a..0x0c (ISO 80..125)。
 * 当图片配置关闭且处于有效拍照(app_mode=2,fam=0)/视频(app_mode=3,fam=1)模式时，
 * 按四代 ZV-E10 线码 (wire = setting + 6) 还原拍照 ISO 50..51200、视频 ISO 100..32000。
 */
static inline int g5_patch_pid_4032_iso_tx_inplace(
    uint8_t *buf, uint32_t sz,
    uint32_t iso_setting, uint8_t iso_save,
    uint32_t iso_lim_max, uint32_t iso_lim_min,
    uint32_t pp_mode, uint32_t app_mode, uint32_t shoot_family,
    uint8_t *out_orig_wire, uint8_t *out_new_wire)
{
    if (buf == NULL || sz < 14u || buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x4032u) {
        return 0;
    }
    uint8_t wire = buf[8];
    if (out_orig_wire != NULL) *out_orig_wire = wire;
    if (out_new_wire != NULL)  *out_new_wire = wire;

    if (iso_setting < 0x1bu && iso_setting != (uint32_t)iso_save) {
        return 0;
    }
    if (iso_setting > iso_lim_max) {
        return 0;
    }
    if (iso_lim_min != 6u && iso_setting < iso_lim_min) {
        return 0;
    }
    if (wire == 0u || pp_mode != 0u) {
        return 0;
    }
    uint32_t fam = app_mode - 2u;
    if (fam > 1u || fam != shoot_family) {
        return 0;
    }

    int changed = 0;
    if (iso_setting >= 0x1bu) {
        uint32_t max_iso = (fam == 0u) ? 0x20u : 0x1eu;
        if (iso_setting > max_iso) {
            return 0;
        }
        uint8_t want_wire = (uint8_t)(iso_setting + 6u);
        if (wire != want_wire) {
            if (wire != 0x20u && !(wire == 0x24u && want_wire > 0x24u)) {
                return 0;
            }
            buf[8] = want_wire;
            changed = 1;
        }
        if (buf[12] == 0x20u && (buf[11] == 0x0bu || buf[11] == 0x0cu)) {
            buf[11] = 0x0bu;
            buf[12] = 0x24u;
            changed = 1;
        }
    } else if (iso_setting >= 2u && iso_setting <= 5u) {
        if (fam != 0u && iso_setting != 5u) {
            return 0;
        }
        if (wire < 0x0au || wire > 0x0cu) {
            return 0;
        }
        uint8_t want_wire = (uint8_t)(iso_setting + 6u);
        if (want_wire < wire) {
            buf[8] = want_wire;
            changed = 1;
        }
        if (buf[12] == 0x20u && (buf[11] == 0x0bu || buf[11] == 0x0cu)) {
            buf[11] = 0x0bu;
            buf[12] = 0x24u;
            changed = 1;
        }
    }

    if (out_new_wire != NULL) {
        *out_new_wire = buf[8];
    }
    return changed;
}

/* AF 合焦提示音 (BEEP_ID_FORCUSLOCK=4) 兜底触发判定:
 * 返回 0=不播, 1=直接播放, 2=先初始化默认音量(slot=4,lvl=3)再播放
 */
static inline int g5_audio_af_beep_should_play(
    uint8_t af_state, uint8_t prev_af_state,
    uint32_t hold_state, uint32_t app_mode, uint32_t shoot_family,
    uint32_t audio_signal, uint32_t focus_mode, uint32_t volume,
    int vol_need_init, int native_seen)
{
    if (af_state != 1u || prev_af_state == 1u) {
        return 0;
    }
    if (hold_state > 1u || app_mode != 2u || shoot_family != 0u || audio_signal > 1u) {
        return 0;
    }
    if (focus_mode != 0u && focus_mode != 2u) {
        return 0;
    }
    if (volume > 5u || native_seen != 0) {
        return 0;
    }
    if (volume == 5u) {
        return vol_need_init ? 2 : 0;
    }
    return 1;
}

/* 系统音频队列 0x0058003f cmd=0x0202 (12B) 跨代清洗：清除五代不兼容的 bit 2 (0x04) */
static inline int g5_sanitize_audio_0202_inplace(uint8_t *buf, uint32_t sz)
{
    if (buf == NULL || sz != 12u || g5_ipc_u16le(&buf[2]) != 0x0202u) {
        return 0;
    }
    if ((buf[8] & 0x04u) == 0u) {
        return 0;
    }
    buf[8] &= (uint8_t)~0x04u;
    return 1;
}

/* #13: 过滤五代 0x02b54184 随每次 PID 0x402a / sequence_spot_focus 附加下发的冗余 PID 0x408b (b8=0)。
 * 四代 libObj.so ActionExeSpotFocusStart (0x00b5e678) 仅发送 0x402a -> 0x4065，绝不下发 0x408b；
 * 四代仅在用户显式触发 AF/MF Control 切换 (0x6524 ON / 0x6522 OFF) 时下发 0x408b。
 * 跟踪 *in_out_active（初始 0）：仅在状态真实变化或 ON(1) 时放行，丢弃无意义重复 OFF(0)。 */
static inline int g5_should_drop_redundant_pid_408b(const uint8_t *buf, uint32_t sz, int *in_out_active)
{
    if (buf == NULL || in_out_active == NULL || (sz != 0u && sz < 9u)) {
        return 0;
    }
    if (buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x408bu) {
        return 0;
    }
    uint8_t val = buf[8];
    if (val == 0u && *in_out_active == 0) {
        return 1;
    }
    *in_out_active = (val != 0u) ? 1 : 0;
    return 0;
}

/* #13: 五代 PID 0x4122 (PID_SET_MOVIE_AF_REFOCUS_POINT, appFw+0x02b58b08/0x02b58b78) 为 13B，
 * 四代 libObj.so (0x00b5b05c / 0x00b1a9a4) 严格为 12B (8B hdr + u16 x + u16 y)。
 * 清零五代尾部多出的 byte[12]，若精确长度为 13B 则缩容至 12B。 */
static inline int g5_sanitize_pid_4122_refocus_inplace(uint8_t *buf, uint32_t sz, uint32_t *out_new_sz)
{
    if (out_new_sz != NULL) {
        *out_new_sz = sz;
    }
    if (buf == NULL || buf[0] != 5u || g5_ipc_u16le(&buf[2]) != 0x4122u) {
        return 0;
    }
    if (sz < 13u) {
        return 0;
    }
    int changed = (buf[12] != 0u) ? 1 : 0;
    buf[12] = 0u;
    if (sz == 13u) {
        if (out_new_sz != NULL) {
            *out_new_sz = 12u;
        }
        return 1;
    }
    return changed;
}

/* 补齐外接 HDMI 监视器时的 16:9 垂直坐标压缩 (等价于 appFw+0x01dbf980: y_out = 58.939716 + 0.756501 * y_in)
 * appFw:0x02b5c004 (PID 0x4065) 与 0x02b58b78 (PID 0x4122) 仅在 hdmi==0 && is_movie==1 时调用 0x01dbf980，
 * 而 touch_osd2yuv 在 hdmi==1 时仍将 OSD Y [59..421] 扩展为 [0..480]，导致外接 HDMI 时定点/跟踪 Y 偏移甚至失效。 */
static inline uint16_t g5_apply_hdmi_movie_af_y_scale(uint16_t raw_y)
{
    if (raw_y == 0xffffu) {
        return 0xffffu;
    }
    uint32_t scaled = (58939716u + (uint32_t)raw_y * 756501u + 500000u) / 1000000u;
    if (scaled < 59u) scaled = 59u;
    else if (scaled > 421u) scaled = 421u;
    return (uint16_t)scaled;
}

static inline int g5_fix_hdmi_af_coord_inplace(
    uint8_t *buf, uint32_t sz, uint16_t pid, int hdmi_connected, int is_movie,
    uint16_t *out_orig_y, uint16_t *out_new_y)
{
    if (out_orig_y) *out_orig_y = 0u;
    if (out_new_y)  *out_new_y  = 0u;
    if (!hdmi_connected || !is_movie || buf == NULL || sz < 12u || buf[0] != 5u) {
        return 0;
    }
    if (pid != 0x4065u && pid != 0x4122u) {
        return 0;
    }
    uint16_t x = g5_ipc_u16le(&buf[8]);
    uint16_t y = g5_ipc_u16le(&buf[10]);
    if (x == 0xffffu || y == 0xffffu) {
        return 0;
    }
    uint16_t ny = g5_apply_hdmi_movie_af_y_scale(y);
    if (out_orig_y) *out_orig_y = y;
    if (out_new_y)  *out_new_y  = ny;
    if (ny == y) {
        return 0;
    }
    buf[10] = (uint8_t)(ny & 0xffu);
    buf[11] = (uint8_t)(ny >> 8);
    return 1;
}

/* 4K 24p HDMI 输出与全视频模式黑屏修复 (appFw+0x02b289f0 hdmi_get_output_frame_rate_set):
 * 1) 四代 libInfraHdmi 在 QFHD (def=2) 下不支持 0x1f (AUTO -> rate=0x10)，若 i_frame_qfhd (in_s[11])
 *    或 o_frame_qfhd (out_s[2]) 残留 0x1f，会导致 seq 0x75 失败并使 4K/HD 全视频模式仅有信号无画面；
 *    前置/后置统一将非法 0x1f 清洗回四代合法默认帧率 (NTSC=0x0f 30p, PAL=0x10 25p)。
 * 2) 当 sys_md==3 (Movie) && mv_fmt==2 (4K QFHD) && mv_frate 属于 24p (9/10/11) 时，
 *    前置将 in_adj 的 +0x1c (PRM_qfhd_24hz_tv_connect_state) 置 1，使原厂 0x02b28b50 分支原生输出
 *    四代合法的 0x0b (24p -> libInfraHdmi rate=4)，后置同步兜底校准为 0x0b。 */
static inline int g5_prepare_hdmi_frate_in(const uint32_t in_s[13], uint32_t out_in[13])
{
    if (in_s == NULL || out_in == NULL) {
        return 0;
    }
    memcpy(out_in, in_s, 13u * sizeof(uint32_t));
    int changed = 0;
    if (out_in[11] == 0x1fu) {
        out_in[11] = (out_in[2] == 1u) ? 0x10u : 0x0fu;
        changed = 1;
    }
    if (out_in[0] == 3u && out_in[5] == 2u &&
        (out_in[6] == 9u || out_in[6] == 10u || out_in[6] == 11u)) {
        uint8_t *b = (uint8_t *)out_in;
        if (b[0x1cu] == 0u) {
            b[0x1cu] = 1u;
            changed = 1;
        }
    }
    return changed;
}

static inline int g5_fix_hdmi_4k24_framerate_out(
    const uint32_t *in_s, uint32_t *out_s, uint32_t *out_orig_qfhd)
{
    if (out_orig_qfhd) *out_orig_qfhd = 0u;
    if (in_s == NULL || out_s == NULL) {
        return 0;
    }
    uint32_t orig_qfhd = out_s[2];
    if (out_orig_qfhd) *out_orig_qfhd = orig_qfhd;

    uint32_t sys_md   = in_s[0];
    uint32_t ntsc_pal = in_s[2];
    uint32_t mv_fmt   = in_s[5];
    uint32_t mv_frate = in_s[6];
    int is_movie_4k24 = (sys_md == 3u && mv_fmt == 2u &&
                         (mv_frate == 9u || mv_frate == 10u || mv_frate == 11u)) ? 1 : 0;
    if (is_movie_4k24) {
        if (orig_qfhd == 0x0bu) {
            return 0;
        }
        out_s[2] = 0x0bu;
        return 1;
    }
    if (orig_qfhd == 0x1fu) {
        out_s[2] = (ntsc_pal == 1u) ? 0x10u : 0x0fu;
        return 1;
    }
    return 0;
}

/* DG6_REC_VOL: 录像开始/结束提示音 (ADF 0x0058003f subsys=0x2004 cmd=0x0204, 12B, slot=5/6)
 * 当原生下发 raw_vol==0 且未静音/未落盘用户静音音量 (BKID 0x02cf12c4) 时，回退音量至 3。 */
static inline int g5_audio_rec_vol_should_fallback(
    const uint8_t *req, uint32_t req_len,
    uint32_t audio_sig, uint32_t silent_mode, int vol_key_persisted,
    uint8_t *out_slot, uint8_t *out_raw_vol)
{
    if (out_slot) *out_slot = 0u;
    if (out_raw_vol) *out_raw_vol = 0u;
    if (req == NULL || req_len < 12u) {
        return 0;
    }
    if (g5_ipc_u16le(&req[0]) != 0x2004u || g5_ipc_u16le(&req[2]) != 0x0204u) {
        return 0;
    }
    if (req[4] != 0x0cu || req[5] != 0x00u) {
        return 0;
    }
    uint8_t slot = req[9];
    if (slot != 5u && slot != 6u) {
        return 0;
    }
    uint8_t raw_vol = req[8];
    if (out_slot) *out_slot = slot;
    if (out_raw_vol) *out_raw_vol = raw_vol;
    if (raw_vol != 0u) {
        return 0;
    }
    if (audio_sig > 1u || silent_mode > 1u || vol_key_persisted != 0) {
        return 0;
    }
    return 1;
}

/* DG6_REC_PLAY: 解析原生录像提示音播放请求 (subsys=0x2004 cmd=0x0203, 16B, slot=5/6) */
static inline int g5_audio_rec_play_parse(
    const uint8_t *req, uint32_t req_len, uint8_t *out_slot, uint8_t *out_op)
{
    if (out_slot) *out_slot = 0u;
    if (out_op) *out_op = 0u;
    if (req == NULL || req_len < 16u) {
        return 0;
    }
    if (g5_ipc_u16le(&req[0]) != 0x2004u || g5_ipc_u16le(&req[2]) != 0x0203u) {
        return 0;
    }
    if (req[4] != 0x10u || req[5] != 0x00u) {
        return 0;
    }
    uint8_t slot = req[10];
    if (slot != 5u && slot != 6u) {
        return 0;
    }
    if (out_slot) *out_slot = slot;
    if (out_op) *out_op = req[8];
    return 1;
}

/* DG6_REC: 录像开始(slot=5)/结束(slot=6) 提示音兜底门控判定 (返回 1 允许补发, 0 跳过) */
static inline int g5_audio_rec_beep_gate(
    uint32_t app_mode, uint32_t audio_sig, uint32_t silent_mode, uint32_t volume,
    int vol_key_persisted, int sig_key_persisted, uint8_t sig_key_val)
{
    if ((app_mode & ~1u) != 2u) {
        return 0;
    }
    if (audio_sig > 1u || silent_mode != 1u || volume > 5u) {
        return 0;
    }
    if (volume == 5u && vol_key_persisted != 0) {
        return 0;
    }
    if (sig_key_persisted != 0 && (sig_key_val == 0u || sig_key_val > 4u)) {
        return 0;
    }
    return 1;
}

/* 视频模式触摸跟踪取消按钮合成辅助:
 *   - 五代 appFw (0x0110fcd8 / 0x011323fa) 仅依赖 9B NID 0x20b5 更新 [appFw+0x07432a4e] 以渲染视频跟踪取消图标；
 *   - 点击取消按钮触发 0x01c89b90 (action 0x20b5) 时，需向四代 DSP 补发 12B PID 0x4122 (0xffff, 0xffff) 取消跟踪。 */
static inline void g5_build_nid_20b5_msg(uint8_t out_msg[9], int active)
{
    if (!out_msg) {
        return;
    }
    memset(out_msg, 0, 9u);
    out_msg[0] = 6u;
    out_msg[2] = 0xb5u;
    out_msg[3] = 0x20u;
    out_msg[8] = (active != 0) ? 1u : 0u;
}

static inline void g5_build_pid_4122_cancel_msg(uint8_t out_msg[12], const uint8_t hdr4[4])
{
    if (!out_msg) {
        return;
    }
    out_msg[0] = 5u;
    out_msg[1] = 0u;
    out_msg[2] = 0x22u;
    out_msg[3] = 0x41u;
    if (hdr4 != NULL) {
        memcpy(&out_msg[4], hdr4, 4u);
    } else {
        memset(&out_msg[4], 0, 4u);
    }
    out_msg[8]  = 0xffu;
    out_msg[9]  = 0xffu;
    out_msg[10] = 0xffu;
    out_msg[11] = 0xffu;
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_IPC_H */
