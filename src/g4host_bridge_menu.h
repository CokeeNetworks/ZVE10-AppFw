#ifndef G4HOST_BRIDGE_MENU_H
#define G4HOST_BRIDGE_MENU_H

/* =========================================================================
 * g4host_bridge_menu.h —— Sony ZV-E10 (Gen 4) 宿主移植 Gen 5 ASTRA
 * 模块 8：Cokee 自定义菜单页桥接层 (My Menu 第 1 页 -> "Cokee" + 阶段 2/3 解锁与克隆)
 *
 * 机制说明：
 *   1. 阶段 1：在 appFw.so 中，"我的菜单" 第 1~6 页标题使用 0x0200624e ("我的菜单${v1}")
 *      与 IntFormatter::format / TextSprite::setString(uint) / setDictionary 绘制；
 *      本模块挂钩上述 GOT，将第 1 页标题覆写为 "Cokee"，并拦截 0x0200ffe0..ffe7 哨兵 ID
 *      输出自定义菜单项英文名称与说明（零 .uxc 资源修改）。
 *   2. 阶段 2/3 (解灰解锁)：通过 ZV-1M2 appFw.so 描述项 +0x68 反汇编精确定位 UI 禁能位 BSS
 *      (is_inhibited: 0=正常可点/白字, !=0=禁能/灰字):
 *      - 静音模式 0x0107 (0x074359d8 只读对照) / 快门类型 0x010d (0x07435a48) /
 *        EFCS 0x010f (0x07435a68) / 无镜头释放快门 0x0110 (0x07435a78) /
 *        防闪烁拍摄 0x0114 (0x07435a98)，清零项与选项 (+1..+N) 禁能字节，并联合五表硬件解锁。
 *   3. 阶段 3 (自定义克隆菜单项)：劫持 MenuRoot 中两项在 ZV-E10/ZV-1M2 恒不启用的
 *      两态 ON/OFF 槽位 (0x0116 launch_high_res_ss_set, 0x0123 setting_tc_make)，
 *      克隆其 0x78 B 描述项与 2x0x70 B 选项结构体并替换为宿主 C 回调：
 *      - 0x0116 -> "LIRO Creative Look" (creative_look_liro 开关 + 实时生效 + 持久化)
 *      - 0x0123 -> "Hi+ Burst (11fps)"   (cont_hi_plus 开关 + 持久化)
 *      严格从 libOb5.so 解析五代改名符号，零 __thread/PT_TLS，零 RTLD_DEFAULT。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/mman.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef RTLD_NOLOAD
#define RTLD_NOLOAD 0x00004
#endif

static void logf_(const char *fmt, ...);

/* appFw.so .rel.plt 已核实的 libOb5 TextSprite / IntFormatter GOT 偏移 */
#define G4MENU_APPFW_GOT_TEXT_SPRITE_SET_STR_CSTR 0x0377abdcu /* _ZN2ux6gfxeng10TextSprite9setStringEPKc */
#define G4MENU_APPFW_GOT_INT_FORMATTER_FORMAT     0x0377ad7cu /* _ZN5libra12IntFormatter6formatEiPKNS_6StringERS1_ */
#define G4MENU_APPFW_GOT_TEXT_SPRITE_SET_STR_ID   0x0377af14u /* _ZN2ux6gfxeng10TextSprite9setStringEj */
#define G4MENU_APPFW_GOT_TEXT_SPRITE_SET_DICT     0x0377b354u /* _ZN2ux6gfxeng10TextSprite13setDictionaryEPN5libra10DictionaryE */

/* libOb5.so 已在 manifests/rename_plan.json 中同 Hash 改名的符号优先查找 */
#define G4MENU_SYM_TEXT_SPRITE_SET_STR_CSTR_G5    "_ZN2ux6gfxeng10TextSprite9setStringEPLB"
#define G4MENU_SYM_TEXT_SPRITE_SET_STR_CSTR       "_ZN2ux6gfxeng10TextSprite9setStringEPKc"
#define G4MENU_SYM_TEXT_SPRITE_SET_STR_ID_G5      "_ZN2ux6gfxeng10TextSprite9setStringFI"
#define G4MENU_SYM_TEXT_SPRITE_SET_STR_ID         "_ZN2ux6gfxeng10TextSprite9setStringEj"
#define G4MENU_SYM_INT_FORMATTER_FORMAT           "_ZN5libra12IntFormatter6formatEiPKNS_6StringERS1_"
#define G4MENU_SYM_TEXT_SPRITE_SET_DICT           "_ZN2ux6gfxeng10TextSprite13setDictionaryEPN5libra10DictionaryE"

#define G4MENU_STRID_MYMENU_PAGE_FMT              0x0200624eu /* 我的菜单${v1} */
#define G4MENU_COKEE_PAGE_TITLE                   "Cokee"
#define G4MENU_THREAD_SLOTS                       8u

/* appFw.so UI 菜单可见性 BSS 字节偏移 (desc+0x68 回调返回 struct+8; +9/+10/+11 为选项) */
#define G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE     0x074359d8u /* 0x0107 静音模式 (struct 0x074359d0+8) */
#define G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE    0x07435a48u /* 0x010d 快门类型 (struct 0x07435a40+8, 3 选项) */
#define G4MENU_APPFW_OFF_EFCS_VIS_BYTE            0x07435a68u /* 0x010f 电子前帘快门 (struct 0x07435a60+8, 2 选项) */
#define G4MENU_APPFW_OFF_RWL_VIS_BYTE             0x07435a78u /* 0x0110 无镜头释放快门 (struct 0x07435a70+8, 2 选项) */
#define G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE    0x07435a98u /* 0x0114 防闪烁拍摄 (struct 0x07435a90+8, 2 选项) */
#define G4MENU_APPFW_OFF_SHUTTER_TYPE_DESC       0x038b2f70u /* 0x010d 快门类型 0x78B 描述项 (+0x28..+0x37 为 mode_mask) */
#define G4MENU_APPFW_OFF_SHUTTER_TYPE_OPTS        0x038bd684u /* 0x010d 快门类型 3 选项 (id=0x34f..0x351) */
#define G4MENU_APPFW_OFF_EFCS_DESC                0x038ed89cu /* 0x010f 电子前帘 0x78B 描述项 (nopt=2 nid=0x04c1) */
#define G4MENU_APPFW_OFF_EFCS_OPTS                0x038e1ae0u /* 0x010f 电子前帘 2 选项 (id=0x355..0x356) */
#define G4MENU_APPFW_OFF_ANTI_FLICKER_DESC        0x039264d0u /* 0x0114 防闪烁拍摄 0x78B 描述项 (nopt=2 nid=0x04c4) */
#define G4MENU_APPFW_OFF_ANTI_FLICKER_OPTS        0x038a4c58u /* 0x0114 防闪烁拍摄 2 选项 (id=0x35b..0x35c) */
#define G4MENU_DESC_OFF_MODEL_SLOT2               0x2du       /* 父描述项 0x2b + ZV-1M2 model_slot=2 (0x011f74c2 读取) */
#define G4MENU_OPT_OFF_MODEL_SLOT0                0x1bu       /* 选项描述项 0x1b + E-mount 基准 slot=0 */
#define G4MENU_OPT_OFF_MODEL_SLOT2                0x1du       /* 选项描述项 0x1b + ZV-1M2 model_slot=2 (0x011f765a 读取) */
#define G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE      0x07436268u /* mid 0x051d 闪光模式 (struct 0x07436260+8, 7 选项) */
#define G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE      0x0743627cu /* mid 0x051e 闪光补偿 (struct 0x07436274+8, 25 选项) */
#define G4MENU_APPFW_OFF_WIRELESS_FLASH_DESC      0x038f5e6cu /* mid 0x0520 无线闪光 0x78B 描述项 (nopt=2) */
#define G4MENU_APPFW_OFF_WIRELESS_FLASH_OPTS      0x038cad08u /* mid 0x0520 无线闪光 2 选项 (id=0x66f..0x670) */
#define G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE  0x074362b4u /* mid 0x0520 无线闪光 (struct 0x074362ac+8, 2 选项) */
#define G4MENU_APPFW_OFF_RED_EYE_DESC             0x03922fc8u /* mid 0x0524 防红眼 0x78B 描述项 (nopt=2) */
#define G4MENU_APPFW_OFF_RED_EYE_OPTS             0x0395babcu /* mid 0x0524 防红眼 2 选项 (id=0x67c..0x67d) */
#define G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE         0x074362f8u /* mid 0x0524 防红眼 (struct 0x074362f0+8, 2 选项) */
#define G4MENU_APPFW_OFF_SS_TOUCH_DESC            0x0393fcd8u /* mid 0x0713 LiveView 触摸快门调节列表 (nopt=76) */
#define G4MENU_APPFW_OFF_SS_TOUCH_OPTS            0x038df7c0u /* mid 0x0713 快门 76 选项表 (BULB+30"..1/32000, stride 0x70) */
#define G4MENU_SS_TOUCH_NOPT                      76u
#define G4MENU_APPFW_OFF_ISO_DESC                 0x038dcf34u /* 0x0161 ISO (nopt=71, nid=0x0502) */
#define G4MENU_APPFW_OFF_ISO_OPTS                 0x038bd84cu /* 0x0161 ISO 71 选项表 (id0=0x04d9, stride 0x70) */
#define G4MENU_APPFW_OFF_ISO_LIMIT_DESC           0x039379a8u /* 0x0162 ISO 范围限制 (nopt=71, nid=0x0503) */
#define G4MENU_APPFW_OFF_ISO_LIMIT_OPTS           0x038dd8b0u /* 0x0162 ISO 范围限制 71 选项表 (id0=0x0520, stride 0x70) */
#define G4MENU_ISO_NOPT                           71u
#define G4MENU_ISO_OPT_STRIDE                     0x70u
#define G4MENU_ISO_OPT_VAL_OFF                    0x3cu
#define G4MENU_ISO_MAX_ENUM_UNLOCK                0x1eu       /* ISO 32000 (视频/默认) */
#define G4MENU_ISO_MAX_ENUM_STILL_UNLOCK          0x20u       /* ISO 51200 (拍照扩展上限) */
#define G4MENU_APPFW_OFF_CL_ITEM_VIS_BYTE         0x074363ccu /* 创意外观 DESC cb68 (0x074363c4 + 0x08) */
#define G4MENU_APPFW_OFF_CL_ST_VIS_BYTE           0x074363cdu /* 创意外观 opt[0] ST cb5c (0x074363c4 + 0x09) */
#define G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE          0x074363dbu /* 创意外观 opt[14] FL2/Box5 cb5c (0x074363c4 + 0x17) */
#define G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE          0x074363dcu /* 创意外观 opt[15] FL3/Box6 cb5c (0x074363c4 + 0x18) */
#define G4MENU_APPFW_OFF_EMPHASIS_REC_VIS_BYTE    0x074489ccu /* 0x0147 录像中强调显示 (struct 0x074489c4+8, 2 选项) */
#define G4MENU_APPFW_OFF_DISP_AF_AREA_VIS_BYTE    0x074369e8u /* 0x01fc 回放显示对焦区域 (struct 0x074369e0+8, 2 选项) */
#define G4MENU_APPFW_OFF_PB_CKEY_GAMMA_ASSIST     0x02de7728u /* 0x0386 Gamma显示辅助 回放自定键表项 (+0x0c 为 slot2) */
#define G4MENU_APPFW_OFF_PB_CKEY_DISP_AF_AREA     0x02dea308u /* 0x01fc 显示对焦区域 回放自定键表项 (+0x0c 为 slot2) */

/* appFw.so 阶段 3 菜单克隆原厂表与函数偏移 (来自 ZV-1M2 appFw.so 直接核对) */
#define G4MENU_DESC_WORDS                         30u /* 0x78 bytes */
#define G4MENU_OPT_WORDS                          28u /* 0x70 bytes */
#define G4MENU_APPFW_OFF_FN_RET_ONE               0x011fb769u /* Thumb: movs r0, #1; bx lr */
#define G4MENU_APPFW_OFF_FN_NOTIFY_PROP           0x01c1f70du /* Thumb: notify_prop_changed(uint32_t prop_id) */
#define G4MENU_STRID_OPT_ON                       0x0200a024u /* 原生多语言 "开" / "On" */
#define G4MENU_STRID_OPT_OFF                      0x0200a00fu /* 原生多语言 "关" / "Off" */

/* 槽位 1: 劫持 0x0116 (launch_high_res_ss_set) -> LIRO Creative Look 开关 */
#define G4MENU_ITEM_COKEE_LIRO_ID                 0x00000116u
#define G4MENU_APPFW_OFF_SLOT_LIRO_ID             0x039052d4u
#define G4MENU_APPFW_OFF_SLOT_LIRO_DPTR           0x039052d8u
#define G4MENU_APPFW_OFF_ORIG_DESC_LIRO           0x038fb224u
#define G4MENU_APPFW_OFF_ORIG_OPTS_LIRO           0x038d7a94u
#define G4MENU_OPT_LIRO_ON                        0x0000035du
#define G4MENU_OPT_LIRO_OFF                       0x0000035eu
#define G4MENU_NID_LIRO                           0x000004c6u

/* 槽位 2: 劫持 0x0123 (setting_tc_make) -> Hi+ Burst (11fps) 开关 */
#define G4MENU_ITEM_COKEE_HIPLUS_ID               0x00000123u
#define G4MENU_APPFW_OFF_SLOT_HIPLUS_ID           0x03905430u
#define G4MENU_APPFW_OFF_SLOT_HIPLUS_DPTR         0x03905434u
#define G4MENU_APPFW_OFF_ORIG_DESC_HIPLUS         0x038e54c0u
#define G4MENU_APPFW_OFF_ORIG_OPTS_HIPLUS         0x0391f8c0u
#define G4MENU_OPT_HIPLUS_ON                      0x0000039cu
#define G4MENU_OPT_HIPLUS_OFF                     0x0000039du
#define G4MENU_NID_HIPLUS                         0x000004d0u

/* 槽位 3/4: Cokee 组内 UI 60Hz 与触控 (供体 0x0072) / 全屏触控 (供体 0x0073) */
#define G4MENU_ITEM_COKEE_UI60_ID                 0x00000072u
#define G4MENU_OPT_UI60_OFF                       0x000001c0u
#define G4MENU_OPT_UI60_ON                        0x000001c1u

#define G4MENU_ITEM_COKEE_TOUCH_FS_ID             0x00000073u
#define G4MENU_OPT_TOUCH_FS_OFF                   0x000001c2u
#define G4MENU_OPT_TOUCH_FS_ON                    0x000001c3u

/* 阶段 3 哨兵自定义字符串 ID (由 TextSprite::setString(uint32_t) 钩子直接转译为 setString(const char*)) */
#define G4MENU_STRID_COKEE_LIRO_TITLE             0x0200ffe0u
#define G4MENU_STRID_COKEE_LIRO_HELP              0x0200ffe1u
#define G4MENU_STRID_COKEE_HIPLUS_TITLE           0x0200ffe2u
#define G4MENU_STRID_COKEE_HIPLUS_HELP            0x0200ffe3u
#define G4MENU_STRID_COKEE_LIRO_ON_HELP           0x0200ffe4u
#define G4MENU_STRID_COKEE_LIRO_OFF_HELP          0x0200ffe5u
#define G4MENU_STRID_COKEE_HIPLUS_ON_HELP         0x0200ffe6u
#define G4MENU_STRID_COKEE_HIPLUS_OFF_HELP        0x0200ffe7u
#define G4MENU_STRID_LOOK_FL2                     0x0200ffe8u
#define G4MENU_STRID_LOOK_FL3                     0x0200ffe9u
#define G4MENU_STRID_COKEE_UI60_TITLE             0x0200ffeau
#define G4MENU_STRID_COKEE_UI60_HELP              0x0200ffebu
#define G4MENU_STRID_COKEE_UI60_ON_HELP           0x0200ffecu
#define G4MENU_STRID_COKEE_UI60_OFF_HELP          0x0200ffedu
#define G4MENU_STRID_COKEE_TOUCH_FS_TITLE         0x0200ffeeu
#define G4MENU_STRID_COKEE_TOUCH_FS_HELP          0x0200ffefu
#define G4MENU_STRID_COKEE_TOUCH_FS_ON_HELP       0x0200fff0u
#define G4MENU_STRID_COKEE_TOUCH_FS_OFF_HELP      0x0200fff1u

/* 创意外观 FL2/FL3 扩展位点 (appFw.so ZV-1M2 直接反汇编核实) */
#define G4MENU_APPFW_GOT_LOOK_ORDER               0x037dba70u /* 原指 0x02ebf3fc (10x uint32) */
#define G4MENU_APPFW_GOT_LOOK_UXC_NAMES           0x037bdefcu /* 原指 0x02dda568 (10x UXC ID) */
#define G4MENU_APPFW_GOT_LOOK_OPT_META            0x037ad878u /* 原指 0x02ebf650 (9x 0x30B) */
#define G4MENU_APPFW_OFF_LOOK_OPT_META            0x02ebf650u
#define G4MENU_APPFW_OFF_LOOK_WIDGET_TBL          0x02ebf238u /* 原 10 项 widget ID 表 (0x6a3..0x6ac) */
#define G4MENU_APPFW_OFF_LOOK_WIDGET_ID           0x0197db0cu /* cmp r1, #9 -> uint32_t widget_id */
#define G4MENU_APPFW_OFF_CHANGE_LOOK_CMP10        0x0197e77cu /* cmp r4, #0xa (0x2c0a -> 0x2c0c) */
#define G4MENU_APPFW_OFF_CHANGE_LOOK_CMP9         0x0197e782u /* cmp r4, #9   (0x2c09 -> 0x2c0b) */
#define G4MENU_APPFW_OFF_CHANGE_LOOK_MOV9         0x0197e7f6u /* movs r4, #9  (0x2409 -> 0x240b) */
#define G4MENU_APPFW_OFF_MENU_BOX5_OPT            0x038db998u /* MenuRoot Custom Look 5 opt (id=0x06b1, title @ +4, mask @ +0x1d) */
#define G4MENU_APPFW_OFF_MENU_BOX5_STRID          0x038db99cu /* MenuRoot Custom Look 5 title ID */
#define G4MENU_APPFW_OFF_MENU_BOX6_OPT            0x038dba08u /* MenuRoot Custom Look 6 opt (id=0x06b2, title @ +4, mask @ +0x1d) */
#define G4MENU_APPFW_OFF_MENU_BOX6_STRID          0x038dba0cu /* MenuRoot Custom Look 6 title ID */
#define G4MENU_LOOK_WIDGET_ID_FL                  0x000006a8u /* 复用原生 FL 图标槽位 */

/* 五表 ZV-E10 硬件菜单解锁表与查表偏移 (appFw.so) */
#define G4MENU_TAB0_OFF                           0x03902b44u
#define G4MENU_TAB_STRIDE                         0x00000fccu
#define G4MENU_GET_FUNC_OFF                       0x011e5e59u
#define G4MENU_GET_SUB_OFF                        0x011e58a1u
#define G4MENU_GET_ITEM_OFF                       0x011e603du
#define G4MENU_GET_MAP4_OFF                       0x011e61f9u
#define G4MENU_FUNC_SENT_OFF                      0x0391bd58u
#define G4MENU_ITEM_SENT_OFF                      0x0395485cu
#define G4MENU_MAP4_SENT_OFF                      0x039354e8u
#define G4MENU_DASH_RES_ID                        0x0200a0d7u

/* ISO AUTO 最小快门速度 (0x0164) 原厂菜单表与确认回调偏移 */
#define G4MENU_MINSS_IID                          0x00000164u
#define G4MENU_APPFW_OFF_MINSS_DESC               0x039538e4u /* FuncDesc (nopt=23, nid=0x0505) */
#define G4MENU_APPFW_OFF_MINSS_CHILDREN           0x038d0ec8u /* 23 项子表 (stride 0x70, 0x0569..0x057f) */
#define G4MENU_APPFW_OFF_MINSS_AUTO_SUB           0x038d84d4u /* 5 项自动子表 (stride 0x44, 0x01bb..0x01bf) */
#define G4MENU_APPFW_OFF_MINSS_CFM                0x013db3b4u /* minss_cfm */
#define G4MENU_APPFW_OFF_MINSS_SUB_CFM            0x013db504u /* minss_sub_cfm */
#define G4MENU_APPFW_OFF_MINSS_VAL_BSS            0x07436000u
#define G4MENU_APPFW_OFF_MINSS_INH_BSS            0x07436004u /* +0x0e..+0x1f 为 1/4000..30" 机型禁能 */
#define G4MENU_APPFW_OFF_MINSS_AUTO_VAL_BSS       0x07438a14u

/* Tab[0] Cokee 原生融合 + 像素映射防死机保护偏移 */
#define G4MENU_OB5_RES_LKP_OFF                    0x001a85deu
#define G4MENU_OB5_UTF8_REC_OFF                   0x001a7bc6u
#define G4MENU_CFM_CHILD_OFF                      0x011e5cfcu
#define G4MENU_NOTIFY_DIRTY_OFF                   0x01c1f70du
#define G4MENU_SEQ_PIXEL_MAPPING_RUN_OFF          0x028bc09cu
#define G4MENU_COKEE_DONOR_COUNT                  9u

typedef void *(*g4menu_res_lkp_fn_t)(void *out_rec, void *res_mgr, uint32_t res_id, uint32_t bank_hint);
typedef int   (*g4menu_utf8_rec_fn_t)(void *res_mgr, const char *utf8, void *out_rec);
typedef void  (*g4menu_cfm_child_fn_t)(uint32_t cid);
typedef void  (*g4menu_notify_dirty_fn_t)(uint32_t sid);

typedef struct {
    int  (*get_liro)(void);
    void (*set_liro)(int enabled);
    int  (*get_hiplus)(void);
    void (*set_hiplus)(int enabled);
    void (*notify_prop)(uint32_t prop_id);
    int  (*get_yap_grain)(void);
    void (*set_yap_grain)(int lv);
    int  (*get_lcd_cal_preset)(void);
    void (*set_lcd_cal_preset)(int preset);
    int  (*get_lcd_cal_temp_idx)(void);
    void (*set_lcd_cal_temp_idx)(int idx);
    void (*reset_all_defaults)(void);
    int  (*get_lut_grp_cnt)(void);
    int  (*get_lut_grp)(void);
    void (*set_lut_grp)(int grp);
    const char *(*get_lut_grp_name)(int grp);
    int  (*get_lut_look_cnt)(int grp);
    int  (*get_lut_look)(void);
    void (*set_lut_look)(int look_1based);
    const char *(*get_lut_look_name)(int grp, int idx_0based);
    int  (*get_ui60)(void);
    void (*set_ui60)(int enabled);
    int  (*get_touch_fs)(void);
    void (*set_touch_fs)(int enabled);
    const char *(*get_tp_cal_title)(void);
    int  (*get_tp_cal_armed)(void);
    void (*set_tp_cal_action)(int start);
} g4menu_cokee_ops_t;

typedef uintptr_t (*g4menu_int_formatter_format_fn_t)(uintptr_t r0, uintptr_t r1, uintptr_t r2, uintptr_t r3);
typedef uintptr_t (*g4menu_text_sprite_set_str_id_fn_t)(void *sprite, uint32_t str_id, uintptr_t r2, uintptr_t r3);
typedef uintptr_t (*g4menu_text_sprite_set_str_cstr_fn_t)(void *sprite, const char *cstr);
typedef uintptr_t (*g4menu_text_sprite_set_dict_fn_t)(void *sprite, void *dict, uintptr_t r2, uintptr_t r3);
typedef void (*g4menu_got_hook_cb_t)(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label);

static g4menu_int_formatter_format_fn_t    g4menu_orig_int_formatter_format   = NULL;
static g4menu_text_sprite_set_str_id_fn_t   g4menu_orig_text_sprite_set_str_id = NULL;
static g4menu_text_sprite_set_str_cstr_fn_t g4menu_orig_text_sprite_set_str_cstr = NULL;
static g4menu_text_sprite_set_dict_fn_t     g4menu_orig_text_sprite_set_dict   = NULL;
static g4menu_got_hook_cb_t                 g4menu_custom_got_hook_cb          = NULL;

static int               g4menu_cokee_title_enabled = 1;
static volatile int      g4menu_tab0_fused          = 0;
static volatile int      g4menu_pm_guard_installed  = 0;
static volatile uint32_t g4menu_pm_guard_hits       = 0u;
static g4menu_res_lkp_fn_t   g4menu_orig_res_lkp    = NULL;
static g4menu_utf8_rec_fn_t  g4menu_utf8_rec_fn     = NULL;
static g4menu_cfm_child_fn_t g4menu_orig_cfm_child  = NULL;
static volatile uint32_t     g4menu_cokee_donor_set_cnt = 0u;
static volatile uint32_t g4menu_title_rewrite_logs  = 0u;
static volatile uint32_t g4menu_emount_vis_logs     = 0u;
static volatile uint32_t g4menu_emount_vis_zero_logs = 0u;
static volatile uint32_t g4menu_flash_vis_logs      = 0u;
static volatile uint32_t g4menu_fl23_vis_logs       = 0u;
static volatile int      g4menu_shutter_modemask_patched = 0;
static volatile int      g4menu_emount_model_masks_patched = 0;
static volatile int      g4menu_slow_shutter_ui_patched = 0;
static volatile int      g4menu_hw_tables_inited        = 0;
static volatile int      g4menu_hw_maps_synced         = 0;
static volatile uint32_t g4menu_cached_vis_val      = 0u; /* 0 = not inhibited (可点白字) */
static uintptr_t         g4menu_app_base            = 0u;
static g4menu_cokee_ops_t g4menu_cokee_ops          = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
static int               g4menu_custom_items_installed = 0;
static int               g4menu_fl23_ui_installed      = 0;

static uint32_t g4menu_cloned_desc_liro[G4MENU_DESC_WORDS];
static uint32_t g4menu_cloned_opts_liro[2][G4MENU_OPT_WORDS];
static uint32_t g4menu_cloned_desc_hiplus[G4MENU_DESC_WORDS];
static uint32_t g4menu_cloned_opts_hiplus[2][G4MENU_OPT_WORDS];

static const uint32_t g4menu_fl23_look_order[12] = {
    0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u
};
static const uint32_t g4menu_fl23_look_uxc_names[12] = {
    0x0200a30du, 0x0200a309u, 0x0200a308u, 0x0200a30eu, 0x0200a2ffu, 0x0200a304u,
    0x0200a30au, 0x0200a2feu, 0x0200a300u, 0x0200a30bu,
    G4MENU_STRID_LOOK_FL2, G4MENU_STRID_LOOK_FL3
};
static uint32_t g4menu_fl23_opt_meta[9u * 12u];
static const uint32_t g4menu_fl23_look_widget_ids[12] = {
    0x000006a3u, 0x000006a4u, 0x000006a5u, 0x000006a6u, 0x000006a7u,
    0x000006a8u, 0x000006a9u, 0x000006aau, 0x000006abu, 0x000006acu,
    G4MENU_LOOK_WIDGET_ID_FL, G4MENU_LOOK_WIDGET_ID_FL
};

typedef struct {
    int       used;
    pthread_t tid;
    int       last_fmt_int;
    void     *pending_sprite;
} g4menu_thread_state_t;

static pthread_mutex_t       g4menu_state_mu = PTHREAD_MUTEX_INITIALIZER;
static g4menu_thread_state_t g4menu_thread_states[G4MENU_THREAD_SLOTS];
static size_t                g4menu_state_next_evict = 0u;

static inline g4menu_thread_state_t *g4menu_state_slot_locked(pthread_t tid, int create)
{
    size_t free_idx = G4MENU_THREAD_SLOTS;
    for (size_t i = 0u; i < G4MENU_THREAD_SLOTS; i++) {
        if (g4menu_thread_states[i].used) {
            if (pthread_equal(g4menu_thread_states[i].tid, tid)) {
                return &g4menu_thread_states[i];
            }
        } else if (free_idx == G4MENU_THREAD_SLOTS) {
            free_idx = i;
        }
    }
    if (!create) {
        return NULL;
    }
    size_t idx = (free_idx < G4MENU_THREAD_SLOTS) ? free_idx : g4menu_state_next_evict;
    if (free_idx >= G4MENU_THREAD_SLOTS) {
        g4menu_state_next_evict = (g4menu_state_next_evict + 1u) % G4MENU_THREAD_SLOTS;
    }
    g4menu_thread_states[idx].used = 1;
    g4menu_thread_states[idx].tid = tid;
    g4menu_thread_states[idx].last_fmt_int = -1;
    g4menu_thread_states[idx].pending_sprite = NULL;
    return &g4menu_thread_states[idx];
}

static inline void g4menu_set_cokee_title_enabled(int enable)
{
    __atomic_store_n(&g4menu_cokee_title_enabled, enable ? 1 : 0, __ATOMIC_RELEASE);
}

static inline void g4menu_set_cokee_ops(const g4menu_cokee_ops_t *ops)
{
    if (ops != NULL) {
        g4menu_cokee_ops = *ops;
    } else {
        memset(&g4menu_cokee_ops, 0, sizeof(g4menu_cokee_ops));
    }
}

static inline const char *g4menu_lookup_custom_str(uint32_t str_id)
{
    if (str_id == 0x02ff0001u) {
        return G4MENU_COKEE_PAGE_TITLE;
    }
    static const char *const k_cokee_titles[G4MENU_COKEE_DONOR_COUNT] = {
        "YAP 胶片颗粒", "屏幕实时校色", "屏幕色温微调", "一键恢复默认",
        "SD 滤镜包", "滤镜风格", "UI 60Hz 与触控", "全屏触控", "触摸校准"
    };
    static const char *const k_cokee_helps[G4MENU_COKEE_DONOR_COUNT] = {
        "调节 BIONZ X YAP 硬件胶片颗粒强度 (关/弱/中/强/极强)。",
        "纯内存实时校准机背 LCD 色彩矩阵与曲线，不影响成片与 HDMI。",
        "在当前屏幕校色预设基础上微调机背屏幕冷暖色温。",
        "将 YAP 颗粒、屏幕校色、色温微调、滤镜包、触摸校准与 ISO AUTO 最小快门恢复为默认。",
        "切换 SD 卡 ASTRA/luts、ZVP 等目录下的 Dino/Nolan 滤镜包，自动映射至 10+2 创意外观槽位。",
        "选择「跟随创意外观」使用 10+2 槽位，或直接从当前滤镜包指定单一滤镜风格实时生效。",
        "开启 60fps UI 锁相环与边缘触控旁路（重启生效）。",
        "关闭屏幕边缘触控与对焦防误触死区（即时生效）。",
        "横屏点齐四角，顺序不限"
    };
    if (str_id == 0x02ff0018u && g4menu_cokee_ops.get_tp_cal_title != NULL) {
        const char *dyn = g4menu_cokee_ops.get_tp_cal_title();
        if (dyn != NULL && dyn[0] != '\0') {
            return dyn;
        }
    }
    if (str_id >= 0x02ff0010u && str_id < 0x02ff0010u + G4MENU_COKEE_DONOR_COUNT) {
        return k_cokee_titles[str_id - 0x02ff0010u];
    }
    if (str_id >= 0x02ff0020u && str_id < 0x02ff0020u + G4MENU_COKEE_DONOR_COUNT) {
        return k_cokee_helps[str_id - 0x02ff0020u];
    }
    if (str_id >= 0x02ff1000u && str_id < 0x02ff1400u) {
        uint32_t g = (str_id - 0x02ff1000u) >> 6u;
        uint32_t k = (str_id - 0x02ff1000u) & 0x3fu;
        if (k == 0u) {
            return "跟随创意外观 (10+2槽)";
        }
        if (g4menu_cokee_ops.get_lut_look_name != NULL) {
            const char *ln = g4menu_cokee_ops.get_lut_look_name((int)g, (int)(k - 1u));
            if (ln != NULL && ln[0] != '\0') {
                return ln;
            }
        }
        return "未加载滤镜";
    }
    if (str_id >= 0x02ff0100u && str_id < (0x02ff0100u + (G4MENU_COKEE_DONOR_COUNT << 6u))) {
        uint32_t r = (str_id - 0x02ff0100u) >> 6u;
        uint32_t k = (str_id - 0x02ff0100u) & 0x3fu;
        static const char *const o_grain[5] = { "关闭", "弱 (1档)", "中 (2档)", "强 (3档)", "极强 (4档)" };
        static const char *const o_cal[6]   = { "原厂默认", "D65 标准", "苹果 P3", "冷白监看", "户外高对比", "低饱和" };
        static const char *const o_tmp[7]   = { "冷色 -12", "冷色 -8", "冷色 -4", "标准 0", "暖色 +4", "暖色 +8", "暖色 +12" };
        static const char *const o_rst[2]   = { "保持当前设置", "立即恢复默认" };
        static const char *const o_ui60[2]  = { "关闭 (原厂 30fps)", "开启 (60fps)" };
        static const char *const o_tfs[2]   = { "关闭 (原厂防误触)", "开启 (全屏无死区)" };
        static const char *const o_tpcal[2] = { "取消", "开始校准" };
        if (r == 0u && k < 5u) return o_grain[k];
        if (r == 1u && k < 6u) return o_cal[k];
        if (r == 2u && k < 7u) return o_tmp[k];
        if (r == 3u && k < 2u) return o_rst[k];
        if (r == 6u && k < 2u) return o_ui60[k];
        if (r == 7u && k < 2u) return o_tfs[k];
        if (r == 8u && k < 2u) return o_tpcal[k];
        if (r == 4u) {
            if (g4menu_cokee_ops.get_lut_grp_name != NULL) {
                const char *gn = g4menu_cokee_ops.get_lut_grp_name((int)k);
                if (gn != NULL && gn[0] != '\0') {
                    return gn;
                }
            }
            return (k == 0u) ? "原厂五代创意外观" : "未加载滤镜包";
        }
    }
    static const char *const k_dial_titles[10] = {
        "控制转盘 (M模式)", "控制转盘 (P/A/S)", "控制拨轮 (M模式)", "控制拨轮 (P/A/S)",
        "我的转盘1 (转盘)", "我的转盘2 (转盘)", "我的转盘3 (转盘)",
        "我的转盘1 (拨轮)", "我的转盘2 (拨轮)", "我的转盘3 (拨轮)"
    };
    if (str_id >= 0x02ff2000u && str_id < 0x02ff200au) {
        return k_dial_titles[str_id - 0x02ff2000u];
    }
    switch (str_id) {
    case G4MENU_STRID_COKEE_LIRO_TITLE:     return "LIRO Creative Look";
    case G4MENU_STRID_COKEE_LIRO_HELP:      return "BIONZ X ISP 4-Pipeline Gen5 Look";
    case G4MENU_STRID_COKEE_HIPLUS_TITLE:   return "Hi+ Burst (11fps)";
    case G4MENU_STRID_COKEE_HIPLUS_HELP:    return "ZV-E10 High-Speed Cont. Shooting";
    case G4MENU_STRID_COKEE_LIRO_ON_HELP:   return "Enable LIRO Gen5 Creative Look";
    case G4MENU_STRID_COKEE_LIRO_OFF_HELP:  return "Disable LIRO (Fallback to PP)";
    case G4MENU_STRID_COKEE_HIPLUS_ON_HELP: return "Enable 11fps Hi+ Burst";
    case G4MENU_STRID_COKEE_HIPLUS_OFF_HELP:return "Disable Hi+ (Standard Hi)";
    case G4MENU_STRID_COKEE_UI60_TITLE:     return "UI 60Hz 与触控";
    case G4MENU_STRID_COKEE_UI60_HELP:      return "60fps UI 锁相环与边缘触控旁路（重启生效）";
    case G4MENU_STRID_COKEE_UI60_ON_HELP:   return "开启 60fps UI 与边缘触控";
    case G4MENU_STRID_COKEE_UI60_OFF_HELP:  return "关闭 UI60 优化（重启生效）";
    case G4MENU_STRID_COKEE_TOUCH_FS_TITLE:    return "全屏触控";
    case G4MENU_STRID_COKEE_TOUCH_FS_HELP:     return "关闭屏幕边缘触控与对焦死区（即时生效）";
    case G4MENU_STRID_COKEE_TOUCH_FS_ON_HELP:  return "开启全屏触控（关闭边缘死区）";
    case G4MENU_STRID_COKEE_TOUCH_FS_OFF_HELP: return "恢复原厂边缘防误触死区";
    case G4MENU_STRID_LOOK_FL2:             return "FL2";
    case G4MENU_STRID_LOOK_FL3:             return "FL3";
    default:                                return NULL;
    }
}

static inline void g4menu_reset_state_for_test(void)
{
    __atomic_store_n(&g4menu_cokee_title_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_tab0_fused, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_pm_guard_installed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_pm_guard_hits, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_cokee_donor_set_cnt, 0u, __ATOMIC_RELEASE);
    g4menu_orig_res_lkp = NULL;
    g4menu_utf8_rec_fn = NULL;
    g4menu_orig_cfm_child = NULL;
    __atomic_store_n(&g4menu_title_rewrite_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_emount_vis_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_emount_vis_zero_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_flash_vis_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_fl23_vis_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_shutter_modemask_patched, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_emount_model_masks_patched, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_slow_shutter_ui_patched, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_hw_tables_inited, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_hw_maps_synced, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_cached_vis_val, 0u, __ATOMIC_RELEASE);
    g4menu_app_base = 0u;
    g4menu_custom_items_installed = 0;
    g4menu_fl23_ui_installed = 0;
    memset(&g4menu_cokee_ops, 0, sizeof(g4menu_cokee_ops));
    memset(g4menu_cloned_desc_liro, 0, sizeof(g4menu_cloned_desc_liro));
    memset(g4menu_cloned_opts_liro, 0, sizeof(g4menu_cloned_opts_liro));
    memset(g4menu_cloned_desc_hiplus, 0, sizeof(g4menu_cloned_desc_hiplus));
    memset(g4menu_cloned_opts_hiplus, 0, sizeof(g4menu_cloned_opts_hiplus));
    memset(g4menu_fl23_opt_meta, 0, sizeof(g4menu_fl23_opt_meta));
    pthread_mutex_lock(&g4menu_state_mu);
    memset(g4menu_thread_states, 0, sizeof(g4menu_thread_states));
    g4menu_state_next_evict = 0u;
    pthread_mutex_unlock(&g4menu_state_mu);
    g4menu_orig_int_formatter_format = NULL;
    g4menu_orig_text_sprite_set_str_id = NULL;
    g4menu_orig_text_sprite_set_str_cstr = NULL;
    g4menu_orig_text_sprite_set_dict = NULL;
    g4menu_custom_got_hook_cb = NULL;
}

static inline void g4menu_log_cokee_rewrite_once(const char *order_tag)
{
    uint32_t cnt = __atomic_add_fetch(&g4menu_title_rewrite_logs, 1u, __ATOMIC_RELAXED);
    if (cnt <= 8u) {
        logf_("G4_MENU: MyMenu 第 1 页标题覆写 -> '%s' (%s #%u)",
              G4MENU_COKEE_PAGE_TITLE, order_tag ? order_tag : "direct", cnt);
    }
}

static uintptr_t g4menu_wrap_int_formatter_format(uintptr_t r0, uintptr_t r1, uintptr_t r2, uintptr_t r3)
{
    int page_val = -1;
    if (r0 >= 1u && r0 <= 6u) {
        page_val = (int)r0;
    } else if (r0 > 0x10000u && r1 >= 1u && r1 <= 6u) {
        page_val = (int)r1;
    }

    pthread_t self = pthread_self();
    pthread_mutex_lock(&g4menu_state_mu);
    g4menu_thread_state_t *st = g4menu_state_slot_locked(self, 1);
    if (st != NULL) {
        st->last_fmt_int = page_val;
    }
    pthread_mutex_unlock(&g4menu_state_mu);

    if (g4menu_orig_int_formatter_format != NULL) {
        return g4menu_orig_int_formatter_format(r0, r1, r2, r3);
    }
    return 0u;
}

static uintptr_t g4menu_wrap_text_sprite_set_string_id(void *sprite, uint32_t str_id, uintptr_t r2, uintptr_t r3)
{
    int enabled = __atomic_load_n(&g4menu_cokee_title_enabled, __ATOMIC_ACQUIRE);
    int rename_p1 = (enabled != 0 && __atomic_load_n(&g4menu_tab0_fused, __ATOMIC_ACQUIRE) == 0);
    const char *custom_str = enabled ? g4menu_lookup_custom_str(str_id) : NULL;
    int rewrite_now = 0;

    if (sprite != NULL) {
        pthread_t self = pthread_self();
        pthread_mutex_lock(&g4menu_state_mu);
        if (custom_str != NULL && g4menu_orig_text_sprite_set_str_cstr != NULL) {
            g4menu_thread_state_t *st = g4menu_state_slot_locked(self, 0);
            if (st != NULL) {
                st->last_fmt_int = -1;
                if (st->pending_sprite == sprite) {
                    st->pending_sprite = NULL;
                }
            }
        } else if (rename_p1 && str_id == G4MENU_STRID_MYMENU_PAGE_FMT &&
                   g4menu_orig_text_sprite_set_str_cstr != NULL) {
            g4menu_thread_state_t *st = g4menu_state_slot_locked(self, 1);
            if (st != NULL) {
                int fmt_val = st->last_fmt_int;
                if (fmt_val == 1) {
                    st->last_fmt_int = -1;
                    st->pending_sprite = NULL;
                    rewrite_now = 1;
                } else if (fmt_val >= 2 && fmt_val <= 6) {
                    st->last_fmt_int = -1;
                    st->pending_sprite = NULL;
                } else {
                    /* setString 先于 IntFormatter 调用，暂存 sprite 等待 setDictionary 命中后覆写 */
                    st->pending_sprite = sprite;
                }
            }
        } else {
            g4menu_thread_state_t *st = g4menu_state_slot_locked(self, 0);
            if (st != NULL) {
                /* 任意非 0x0200624e 文本（如右上角 "1/48"）渲染后立即清空 last_fmt_int，避免污染下一页标题 */
                st->last_fmt_int = -1;
                if (st->pending_sprite == sprite) {
                    st->pending_sprite = NULL;
                }
            }
        }
        pthread_mutex_unlock(&g4menu_state_mu);
    }

    if (custom_str != NULL && sprite != NULL && g4menu_orig_text_sprite_set_str_cstr != NULL) {
        return g4menu_orig_text_sprite_set_str_cstr(sprite, custom_str);
    }

    if (rewrite_now) {
        uintptr_t rc = g4menu_orig_text_sprite_set_str_cstr(sprite, G4MENU_COKEE_PAGE_TITLE);
        g4menu_log_cokee_rewrite_once("fmt_first");
        return rc;
    }

    if (g4menu_orig_text_sprite_set_str_id != NULL) {
        return g4menu_orig_text_sprite_set_str_id(sprite, str_id, r2, r3);
    }
    return 0u;
}

static uintptr_t g4menu_wrap_text_sprite_set_dict(void *sprite, void *dict, uintptr_t r2, uintptr_t r3)
{
    uintptr_t rc = 0u;
    if (g4menu_orig_text_sprite_set_dict != NULL) {
        rc = g4menu_orig_text_sprite_set_dict(sprite, dict, r2, r3);
    }
    int enabled = __atomic_load_n(&g4menu_cokee_title_enabled, __ATOMIC_ACQUIRE);
    int rename_p1 = (enabled != 0 && __atomic_load_n(&g4menu_tab0_fused, __ATOMIC_ACQUIRE) == 0);
    int rewrite_now = 0;

    if (rename_p1 && sprite != NULL) {
        pthread_t self = pthread_self();
        pthread_mutex_lock(&g4menu_state_mu);
        g4menu_thread_state_t *st = g4menu_state_slot_locked(self, 0);
        if (st != NULL && st->pending_sprite == sprite) {
            int fmt_val = st->last_fmt_int;
            st->pending_sprite = NULL;
            if (fmt_val == 1 && g4menu_orig_text_sprite_set_str_cstr != NULL) {
                st->last_fmt_int = -1;
                rewrite_now = 1;
            } else if (fmt_val >= 2 && fmt_val <= 6) {
                st->last_fmt_int = -1;
            }
        }
        pthread_mutex_unlock(&g4menu_state_mu);
    }

    if (rewrite_now) {
        (void)g4menu_orig_text_sprite_set_str_cstr(sprite, G4MENU_COKEE_PAGE_TITLE);
        g4menu_log_cokee_rewrite_once("dict_after");
    }
    return rc;
}

static inline void g4menu_apply_got_slot(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    if (!mod_base || !new_fn) {
        return;
    }
    if (g4menu_custom_got_hook_cb != NULL) {
        g4menu_custom_got_hook_cb(mod_base, got_off, new_fn, label);
        return;
    }
    uintptr_t slot = mod_base + got_off;
    uintptr_t page = slot & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4_MENU_WARN: mprotect GOT %s (0x%lx) 失败 errno=%d",
              label ? label : "?", (unsigned long)slot, errno);
        return;
    }
    *(void **)slot = new_fn;
}

static inline void *g4menu_resolve_sym(void *h_ob5, const char *primary_sym, const char *fallback_sym)
{
    void *fn = NULL;
    if (h_ob5 == NULL) {
        return NULL;
    }
    if (primary_sym != NULL) {
        fn = dlsym(h_ob5, primary_sym);
    }
    if (fn == NULL && fallback_sym != NULL && fallback_sym != primary_sym) {
        fn = dlsym(h_ob5, fallback_sym);
    }
    return fn;
}

/* 阶段 3 自定义菜单项原厂 ABI 回调 */
static inline void g4menu_notify_prop_changed(uint32_t prop_id)
{
    if (g4menu_cokee_ops.notify_prop != NULL) {
        g4menu_cokee_ops.notify_prop(prop_id);
        return;
    }
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (g4menu_app_base != 0u) {
        typedef void (*g4menu_notify_fn_t)(uint32_t);
        g4menu_notify_fn_t fn = (g4menu_notify_fn_t)(g4menu_app_base + G4MENU_APPFW_OFF_FN_NOTIFY_PROP);
        fn(prop_id);
    }
#endif
}

/* desc+0x68 / opt+0x5c 为 is_inhibited 回调，恒返回 0 表示未禁能（白色可点） */
static uint32_t g4menu_cokee_always_visible(void)
{
    (void)g4menu_cached_vis_val;
    return 0u;
}

static void g4menu_cokee_noop_seq(void)
{
}

static uint32_t g4menu_cokee_liro_get(void)
{
    int on = (g4menu_cokee_ops.get_liro != NULL) ? g4menu_cokee_ops.get_liro() : 1;
    return on ? G4MENU_OPT_LIRO_ON : G4MENU_OPT_LIRO_OFF;
}

static void g4menu_cokee_liro_set(uint32_t opt_id)
{
#ifdef G4HOST_ASTRA_CONFIG_H
    if (g4astra_is_safe_mode()) return;
#endif
    int en = (opt_id == G4MENU_OPT_LIRO_ON) ? 1 : 0;
    if (g4menu_cokee_ops.set_liro != NULL) {
        g4menu_cokee_ops.set_liro(en);
    }
    logf_("G4_MENU_COKEE_WR: item=0x%04x (liro) opt=0x%x -> enabled=%d",
          G4MENU_ITEM_COKEE_LIRO_ID, (unsigned)opt_id, en);
    g4menu_notify_prop_changed(G4MENU_NID_LIRO);
}

static uint32_t g4menu_cokee_hiplus_get(void)
{
    int on = (g4menu_cokee_ops.get_hiplus != NULL) ? g4menu_cokee_ops.get_hiplus() : 0;
    return on ? G4MENU_OPT_HIPLUS_ON : G4MENU_OPT_HIPLUS_OFF;
}

static void g4menu_cokee_hiplus_set(uint32_t opt_id)
{
#ifdef G4HOST_ASTRA_CONFIG_H
    if (g4astra_is_safe_mode()) return;
#endif
    int en = (opt_id == G4MENU_OPT_HIPLUS_ON) ? 1 : 0;
    if (g4menu_cokee_ops.set_hiplus != NULL) {
        g4menu_cokee_ops.set_hiplus(en);
    }
    logf_("G4_MENU_COKEE_WR: item=0x%04x (hiplus) opt=0x%x -> enabled=%d",
          G4MENU_ITEM_COKEE_HIPLUS_ID, (unsigned)opt_id, en);
    g4menu_notify_prop_changed(G4MENU_NID_HIPLUS);
}

static inline int g4menu_build_cloned_2opt_desc_u32(
    const uint32_t *orig_desc,
    const uint32_t *orig_opts,
    uint32_t orig_nid,
    uint32_t title_strid,
    uint32_t help_strid,
    uint32_t opt_on_id,
    uint32_t opt_on_help_strid,
    uint32_t opt_off_id,
    uint32_t opt_off_help_strid,
    uint32_t fn_ret_one_u32,
    uint32_t fn_vis_u32,
    uint32_t fn_get_u32,
    uint32_t fn_set_u32,
    uint32_t fn_noop_u32,
    uint32_t out_opts_u32_addr,
    uint32_t out_desc[G4MENU_DESC_WORDS],
    uint32_t out_opts[2][G4MENU_OPT_WORDS])
{
    if (!orig_desc || !orig_opts || !out_desc || !out_opts) {
        return -1;
    }
    if (orig_desc[0x38u / 4u] != 2u || orig_desc[0x44u / 4u] != orig_nid) {
        return -1;
    }

    memcpy(out_desc, orig_desc, sizeof(uint32_t) * G4MENU_DESC_WORDS);
    memcpy(out_opts, orig_opts, sizeof(uint32_t) * 2u * G4MENU_OPT_WORDS);

    out_desc[0x00u / 4u] = title_strid;
    out_desc[0x0cu / 4u] = help_strid;
    out_desc[0x38u / 4u] = 2u;
    out_desc[0x3cu / 4u] = out_opts_u32_addr;
    out_desc[0x40u / 4u] = 0xffffffffu;
    out_desc[0x4cu / 4u] = fn_ret_one_u32;
    out_desc[0x50u / 4u] = fn_get_u32;
    out_desc[0x54u / 4u] = fn_set_u32;
    out_desc[0x58u / 4u] = fn_noop_u32;
    out_desc[0x68u / 4u] = fn_vis_u32;
    if (orig_desc[0x6cu / 4u] != 0u) {
        out_desc[0x6cu / 4u] = fn_vis_u32;
    }

    out_opts[0][0x00u / 4u] = opt_on_id;
    out_opts[0][0x04u / 4u] = G4MENU_STRID_OPT_ON;
    out_opts[0][0x0cu / 4u] = opt_on_help_strid;
    out_opts[0][0x38u / 4u] = fn_ret_one_u32;
    out_opts[0][0x5cu / 4u] = fn_vis_u32;
    if (orig_opts[0u * G4MENU_OPT_WORDS + (0x60u / 4u)] != 0u) {
        out_opts[0][0x60u / 4u] = fn_vis_u32;
    }

    out_opts[1][0x00u / 4u] = opt_off_id;
    out_opts[1][0x04u / 4u] = G4MENU_STRID_OPT_OFF;
    out_opts[1][0x0cu / 4u] = opt_off_help_strid;
    out_opts[1][0x38u / 4u] = fn_ret_one_u32;
    out_opts[1][0x5cu / 4u] = fn_vis_u32;
    if (orig_opts[1u * G4MENU_OPT_WORDS + (0x60u / 4u)] != 0u) {
        out_opts[1][0x60u / 4u] = fn_vis_u32;
    }
    return 0;
}

static inline int g4menu_install_custom_items(uintptr_t app_base)
{
    if (app_base == 0u) {
        return -1;
    }
    g4menu_app_base = app_base;
#if UINTPTR_MAX != 0xffffffffu
    (void)g4menu_custom_items_installed;
    return 0;
#else
    if (g4menu_custom_items_installed != 0) {
        return 2;
    }
    uint32_t base32 = (uint32_t)app_base;
    uint32_t fn_ret1 = base32 + G4MENU_APPFW_OFF_FN_RET_ONE;
    uint32_t fn_vis  = (uint32_t)(uintptr_t)g4menu_cokee_always_visible;
    uint32_t fn_noop = (uint32_t)(uintptr_t)g4menu_cokee_noop_seq;
    int installed = 0;

    volatile uint32_t *slot1_id   = (volatile uint32_t *)(uintptr_t)(base32 + G4MENU_APPFW_OFF_SLOT_LIRO_ID);
    volatile uint32_t *slot1_dptr = (volatile uint32_t *)(uintptr_t)(base32 + G4MENU_APPFW_OFF_SLOT_LIRO_DPTR);
    uint32_t exp_desc1 = base32 + G4MENU_APPFW_OFF_ORIG_DESC_LIRO;
    if (*slot1_id == G4MENU_ITEM_COKEE_LIRO_ID && *slot1_dptr == exp_desc1) {
        const uint32_t *od = (const uint32_t *)(uintptr_t)exp_desc1;
        const uint32_t *oo = (const uint32_t *)(uintptr_t)(base32 + G4MENU_APPFW_OFF_ORIG_OPTS_LIRO);
        if (g4menu_build_cloned_2opt_desc_u32(
                od, oo, G4MENU_NID_LIRO,
                G4MENU_STRID_COKEE_LIRO_TITLE, G4MENU_STRID_COKEE_LIRO_HELP,
                G4MENU_OPT_LIRO_ON, G4MENU_STRID_COKEE_LIRO_ON_HELP,
                G4MENU_OPT_LIRO_OFF, G4MENU_STRID_COKEE_LIRO_OFF_HELP,
                fn_ret1, fn_vis,
                (uint32_t)(uintptr_t)g4menu_cokee_liro_get,
                (uint32_t)(uintptr_t)g4menu_cokee_liro_set,
                fn_noop,
                (uint32_t)(uintptr_t)&g4menu_cloned_opts_liro[0][0],
                g4menu_cloned_desc_liro, g4menu_cloned_opts_liro) == 0) {
            uintptr_t pg = ((uintptr_t)slot1_dptr) & ~(uintptr_t)4095u;
            (void)mprotect((void *)pg, 4096u, PROT_READ | PROT_WRITE);
            *slot1_dptr = (uint32_t)(uintptr_t)g4menu_cloned_desc_liro;
            installed++;
        } else {
            logf_("G4_MENU_WARN: 阶段3 0x0116 原描述符签名不匹配 (nopt=%u nid=0x%x)",
                  od[0x38u / 4u], od[0x44u / 4u]);
        }
    } else {
        logf_("G4_MENU_WARN: 阶段3 MenuRoot 槽位 0x0116 不匹配 (id=0x%x dptr=0x%x exp=0x%x)",
              *slot1_id, *slot1_dptr, exp_desc1);
    }

    volatile uint32_t *slot2_id   = (volatile uint32_t *)(uintptr_t)(base32 + G4MENU_APPFW_OFF_SLOT_HIPLUS_ID);
    volatile uint32_t *slot2_dptr = (volatile uint32_t *)(uintptr_t)(base32 + G4MENU_APPFW_OFF_SLOT_HIPLUS_DPTR);
    uint32_t exp_desc2 = base32 + G4MENU_APPFW_OFF_ORIG_DESC_HIPLUS;
    if (*slot2_id == G4MENU_ITEM_COKEE_HIPLUS_ID && *slot2_dptr == exp_desc2) {
        const uint32_t *od = (const uint32_t *)(uintptr_t)exp_desc2;
        const uint32_t *oo = (const uint32_t *)(uintptr_t)(base32 + G4MENU_APPFW_OFF_ORIG_OPTS_HIPLUS);
        if (g4menu_build_cloned_2opt_desc_u32(
                od, oo, G4MENU_NID_HIPLUS,
                G4MENU_STRID_COKEE_HIPLUS_TITLE, G4MENU_STRID_COKEE_HIPLUS_HELP,
                G4MENU_OPT_HIPLUS_ON, G4MENU_STRID_COKEE_HIPLUS_ON_HELP,
                G4MENU_OPT_HIPLUS_OFF, G4MENU_STRID_COKEE_HIPLUS_OFF_HELP,
                fn_ret1, fn_vis,
                (uint32_t)(uintptr_t)g4menu_cokee_hiplus_get,
                (uint32_t)(uintptr_t)g4menu_cokee_hiplus_set,
                fn_noop,
                (uint32_t)(uintptr_t)&g4menu_cloned_opts_hiplus[0][0],
                g4menu_cloned_desc_hiplus, g4menu_cloned_opts_hiplus) == 0) {
            uintptr_t pg = ((uintptr_t)slot2_dptr) & ~(uintptr_t)4095u;
            (void)mprotect((void *)pg, 4096u, PROT_READ | PROT_WRITE);
            *slot2_dptr = (uint32_t)(uintptr_t)g4menu_cloned_desc_hiplus;
            installed++;
        } else {
            logf_("G4_MENU_WARN: 阶段3 0x0123 原描述符签名不匹配 (nopt=%u nid=0x%x)",
                  od[0x38u / 4u], od[0x44u / 4u]);
        }
    } else {
        logf_("G4_MENU_WARN: 阶段3 MenuRoot 槽位 0x0123 不匹配 (id=0x%x dptr=0x%x exp=0x%x)",
              *slot2_id, *slot2_dptr, exp_desc2);
    }

    if (installed > 0) {
        g4menu_custom_items_installed = 1;
        logf_("G4_MENU: Cokee 阶段3 自定义克隆菜单项就绪 (cloned=%d/2 liro=0x0116 hiplus=0x0123)",
              installed);
    }
    return installed;
#endif
}

static uint32_t g4menu_hook_look_widget_id(void *self, uint32_t look_opt)
{
    (void)self;
    return (look_opt < 12u) ? g4menu_fl23_look_widget_ids[look_opt] : 0x000023a7u;
}

static inline int g4menu_patch_fl23_bounds_checked(uint16_t *p_cmp10, uint16_t *p_cmp9, uint16_t *p_mov9, int do_mprotect)
{
    if (!p_cmp10 || !p_cmp9 || !p_mov9) {
        return -1;
    }
    if (*p_cmp10 != 0x2c0au || *p_cmp9 != 0x2c09u || *p_mov9 != 0x2409u) {
        return -2;
    }
    if (do_mprotect) {
        uintptr_t lo = (uintptr_t)p_cmp10 & ~(uintptr_t)4095u;
        uintptr_t hi = ((uintptr_t)p_mov9 + 4096u) & ~(uintptr_t)4095u;
        if (mprotect((void *)lo, hi - lo + 4096u, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
            return -3;
        }
    }
    *p_cmp10 = 0x2c0cu;
    *p_cmp9  = 0x2c0bu;
    *p_mov9  = 0x240bu;
    if (do_mprotect) {
        __builtin___clear_cache((char *)p_cmp10, (char *)(p_mov9 + 1));
    }
    return 0;
}

static inline int g4menu_install_fl23_look_ui(uintptr_t app_base)
{
    if (app_base == 0u) {
        return -1;
    }
    if (g4menu_fl23_ui_installed != 0) {
        return 0;
    }
    if (g4menu_custom_got_hook_cb != NULL) {
        g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_LOOK_ORDER,
                              (void *)g4menu_fl23_look_order, "appFw.so GOT[LookOrder_02ebf3fc]");
        g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_LOOK_UXC_NAMES,
                              (void *)g4menu_fl23_look_uxc_names, "appFw.so GOT[LookUxcNames_02dda568]");
        g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_LOOK_OPT_META,
                              (void *)g4menu_fl23_opt_meta, "appFw.so GOT[LookOptMeta_02ebf650]");
        g4menu_fl23_ui_installed = 1;
        return 3;
    }
#if UINTPTR_MAX != 0xffffffffu
    (void)g4menu_fl23_opt_meta;
    (void)g4menu_fl23_look_order;
    (void)g4menu_fl23_look_uxc_names;
    return 0;
#else
    int got_cnt = 0;
    int bounds_ok = 0;
    int wid_ok = 0;
    int boxes_ok = 0;

    const uint32_t *src_meta = (const uint32_t *)(app_base + G4MENU_APPFW_OFF_LOOK_OPT_META);
    if (src_meta[9] == 9u && src_meta[11] == 0x0200a307u) {
        memcpy(g4menu_fl23_opt_meta, src_meta, sizeof(g4menu_fl23_opt_meta));
        g4menu_fl23_opt_meta[9] = 11u;
        g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_LOOK_OPT_META,
                              (void *)g4menu_fl23_opt_meta, "appFw.so GOT[LookOptMeta_02ebf650]");
        got_cnt++;
    } else {
        logf_("G4_MENU_WARN: LookOptMeta (+0x%x) 签名不匹配 (max=%u str=0x%x)",
              G4MENU_APPFW_OFF_LOOK_OPT_META, src_meta[9], src_meta[11]);
    }
    g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_LOOK_ORDER,
                          (void *)g4menu_fl23_look_order, "appFw.so GOT[LookOrder_02ebf3fc]");
    g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_LOOK_UXC_NAMES,
                          (void *)g4menu_fl23_look_uxc_names, "appFw.so GOT[LookUxcNames_02dda568]");
    got_cnt += 2;

    if (g4menu_patch_fl23_bounds_checked(
            (uint16_t *)(app_base + G4MENU_APPFW_OFF_CHANGE_LOOK_CMP10),
            (uint16_t *)(app_base + G4MENU_APPFW_OFF_CHANGE_LOOK_CMP9),
            (uint16_t *)(app_base + G4MENU_APPFW_OFF_CHANGE_LOOK_MOV9), 1) == 0) {
        bounds_ok = 1;
    } else {
        logf_("G4_MENU_WARN: change_creative_look_option_look 上界指令不匹配，跳过放宽");
    }

#if defined(G4HOST_CORE_HOOK_H) && defined(__arm__)
    {
        uintptr_t wid_va = app_base + G4MENU_APPFW_OFF_LOOK_WIDGET_ID;
        const uint32_t *src_wtbl = (const uint32_t *)(app_base + G4MENU_APPFW_OFF_LOOK_WIDGET_TBL);
        static const uint8_t exp_wid[8] = {
            0x09u, 0x29u, 0x80u, 0xb5u, 0x00u, 0xafu, 0x04u, 0xd8u
        };
        if (memcmp((const void *)wid_va, exp_wid, 8u) == 0 &&
            src_wtbl[0] == 0x000006a3u && src_wtbl[9] == 0x000006acu) {
            g4hook_patch_thumb_jump((void *)wid_va, (void *)g4menu_hook_look_widget_id,
                                    "appFw:look_widget_id_0197db0c");
            if (*(const volatile uint32_t *)wid_va == 0xf000f8dfu) {
                wid_ok = 1;
            }
        } else {
            logf_("G4_MENU_WARN: look_widget_id (+0x%x) 前言或查表签名不匹配，跳过直跳",
                  G4MENU_APPFW_OFF_LOOK_WIDGET_ID);
        }
    }
#endif

    {
        uint8_t *opt5 = (uint8_t *)(app_base + G4MENU_APPFW_OFF_MENU_BOX5_OPT);
        uint8_t *opt6 = (uint8_t *)(app_base + G4MENU_APPFW_OFF_MENU_BOX6_OPT);
        volatile uint32_t *b5 = (volatile uint32_t *)(app_base + G4MENU_APPFW_OFF_MENU_BOX5_STRID);
        volatile uint32_t *b6 = (volatile uint32_t *)(app_base + G4MENU_APPFW_OFF_MENU_BOX6_STRID);
        if (*b5 == 0x0200a302u && *b6 == 0x0200a302u) {
            uintptr_t plo = (uintptr_t)opt5 & ~(uintptr_t)4095u;
            uintptr_t phi = ((uintptr_t)(opt6 + (G4MENU_OPT_WORDS * sizeof(uint32_t)) - 1u)) & ~(uintptr_t)4095u;
            if (mprotect((void *)plo, (phi - plo) + 4096u, PROT_READ | PROT_WRITE) == 0) {
                *b5 = G4MENU_STRID_LOOK_FL2;
                *b6 = G4MENU_STRID_LOOK_FL3;
                opt5[G4MENU_OPT_OFF_MODEL_SLOT2] = 1u;
                opt6[G4MENU_OPT_OFF_MODEL_SLOT2] = 1u;
                boxes_ok = 2;
            }
        }
    }

    g4menu_fl23_ui_installed = 1;
    logf_("G4_MENU: FL2/FL3 创意外观扩展已挂载 (got=%d bounds=%d wid=%d boxes=%d)",
          got_cnt, bounds_ok, wid_ok, boxes_ok);
    return got_cnt;
#endif
}

static inline void g4menu_install_pixel_mapping_guard(uintptr_t app_base);
static inline void g4menu_install_cokee_tab0(uintptr_t app_base, uintptr_t ob5_base);

/* UI 60fps: 5代 libOb5 的 WidgetSystem 帧步进字段在 [ws+0x4b0] (sys_getFrameStep 返回 (v+1)&0xff)；
 * 设 0 = 每帧步进 1 (60fps)。概念参考 A6400-Extra-Menu 的 PerfFix（其 +0x480）。 */
static uint32_t g4menu_ui60fps_logs = 0u;
static inline void g4menu_apply_ui60fps(void *h_ob5)
{
#if UINTPTR_MAX == 0xffffffffu
    typedef void *(*g4menu_ws_get_instance_fn_t)(void);
    if (h_ob5 == NULL) {
        return;
    }
    if (g4menu_cokee_ops.get_ui60 != NULL && !g4menu_cokee_ops.get_ui60()) {
        return;
    }
    g4menu_ws_get_instance_fn_t get_inst = (g4menu_ws_get_instance_fn_t)g4menu_resolve_sym(
        h_ob5, "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceFU", NULL);
    if (get_inst == NULL) {
        logf_("G4_MENU_WARN: UI60FPS WidgetSystem::sys_getInstance 未找到");
        return;
    }
    void *ws = get_inst();
    if (ws == NULL) {
        logf_("G4_MENU: UI60FPS WidgetSystem 尚未构造，延迟至首帧绘制/触控时应用");
        return;
    }
    volatile uint32_t *step = (volatile uint32_t *)((uintptr_t)ws + 0x4b0u);
    uint32_t prev = *step;
    if (prev != 0u) {
        *step = 0u;
        if (__atomic_add_fetch(&g4menu_ui60fps_logs, 1u, __ATOMIC_RELAXED) <= 2u) {
            logf_("G4_MENU: UI60FPS WidgetSystem frame step %u -> 0 (60fps)", (unsigned)prev);
        }
    }
#else
    (void)h_ob5;
#endif
}

static inline void g4menu_install_hooks(uintptr_t app_base, uintptr_t ob5_base)
{
    if (app_base == 0u) {
        return;
    }

    void *h_ob5 = NULL;
    if (g4menu_custom_got_hook_cb == NULL) {
        if (ob5_base != 0u) {
            Dl_info dli;
            memset(&dli, 0, sizeof(dli));
            if (dladdr((const void *)ob5_base, &dli) && dli.dli_fname) {
                h_ob5 = dlopen(dli.dli_fname, RTLD_NOLOAD | RTLD_LAZY);
            }
        }
        if (h_ob5 == NULL) {
            h_ob5 = dlopen("libOb5.so", RTLD_NOLOAD | RTLD_LAZY);
        }
    }

    if (!g4menu_orig_text_sprite_set_str_cstr) {
        g4menu_orig_text_sprite_set_str_cstr = (g4menu_text_sprite_set_str_cstr_fn_t)g4menu_resolve_sym(
            h_ob5, G4MENU_SYM_TEXT_SPRITE_SET_STR_CSTR_G5, G4MENU_SYM_TEXT_SPRITE_SET_STR_CSTR);
    }
    if (!g4menu_orig_int_formatter_format) {
        g4menu_orig_int_formatter_format = (g4menu_int_formatter_format_fn_t)g4menu_resolve_sym(
            h_ob5, G4MENU_SYM_INT_FORMATTER_FORMAT, NULL);
    }
    if (!g4menu_orig_text_sprite_set_str_id) {
        g4menu_orig_text_sprite_set_str_id = (g4menu_text_sprite_set_str_id_fn_t)g4menu_resolve_sym(
            h_ob5, G4MENU_SYM_TEXT_SPRITE_SET_STR_ID_G5, G4MENU_SYM_TEXT_SPRITE_SET_STR_ID);
    }
    if (!g4menu_orig_text_sprite_set_dict) {
        g4menu_orig_text_sprite_set_dict = (g4menu_text_sprite_set_dict_fn_t)g4menu_resolve_sym(
            h_ob5, G4MENU_SYM_TEXT_SPRITE_SET_DICT, NULL);
    }

    g4menu_apply_ui60fps(h_ob5);

    if (h_ob5 != NULL) {
        dlclose(h_ob5);
    }

    if (g4menu_custom_got_hook_cb == NULL &&
        (!g4menu_orig_int_formatter_format || !g4menu_orig_text_sprite_set_str_id ||
         !g4menu_orig_text_sprite_set_str_cstr || !g4menu_orig_text_sprite_set_dict)) {
        logf_("G4_MENU_WARN: libOb5 符号解析不完整，跳过 Cokee 菜单标题挂钩 (app=%p ob5=%p fmt=%p setId=%p setStr=%p setDict=%p)",
              (void *)app_base, (void *)ob5_base,
              (void *)g4menu_orig_int_formatter_format,
              (void *)g4menu_orig_text_sprite_set_str_id,
              (void *)g4menu_orig_text_sprite_set_str_cstr,
              (void *)g4menu_orig_text_sprite_set_dict);
        return;
    }

    g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_INT_FORMATTER_FORMAT,
                          (void *)g4menu_wrap_int_formatter_format,
                          "appFw.so GOT[IntFormatter::format]");
    g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_TEXT_SPRITE_SET_STR_ID,
                          (void *)g4menu_wrap_text_sprite_set_string_id,
                          "appFw.so GOT[TextSprite::setString(uint)]");
    g4menu_apply_got_slot(app_base, G4MENU_APPFW_GOT_TEXT_SPRITE_SET_DICT,
                          (void *)g4menu_wrap_text_sprite_set_dict,
                          "appFw.so GOT[TextSprite::setDictionary]");

    logf_("G4_MENU: Cokee 自定义菜单标题钩子挂载完成 (app=%p ob5=%p fmt=%p setId=%p setStr=%p setDict=%p)",
          (void *)app_base, (void *)ob5_base,
          (void *)g4menu_orig_int_formatter_format,
          (void *)g4menu_orig_text_sprite_set_str_id,
          (void *)g4menu_orig_text_sprite_set_str_cstr,
          (void *)g4menu_orig_text_sprite_set_dict);

    if (g4menu_custom_got_hook_cb == NULL) {
        (void)g4menu_install_custom_items(app_base);
        g4menu_install_pixel_mapping_guard(app_base);
        g4menu_install_cokee_tab0(app_base, ob5_base);
    }
    (void)g4menu_install_fl23_look_ui(app_base);
}

static uintptr_t g4menu_minss_app_base = 0u;
typedef void (*g4menu_minss_cfm_fn_t)(uint32_t);
static g4menu_minss_cfm_fn_t g4menu_orig_minss_cfm     = NULL;
static g4menu_minss_cfm_fn_t g4menu_orig_minss_sub_cfm = NULL;
static volatile uint32_t g4menu_minss_cfm_cnt          = 0u;
static volatile int      g4menu_minss_installed        = 0;

static int g4menu_minss_always_sup(void)    { return 1; }
static int g4menu_minss_never_sup(void)     { return 0; }
static int g4menu_minss_not_inhibited(void) { return 0; }

static inline int g4menu_minss_unprot(uintptr_t addr, size_t len)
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

static inline void g4menu_clear_minss_inh_bss(uintptr_t app_base)
{
    if (app_base == 0u) {
        return;
    }
    /* 清零 1/4000..30" (child[5..22]) 的机型级子项禁能字节，保留 +8/+9 原生曝光模式禁能判据 */
    memset((void *)(app_base + G4MENU_APPFW_OFF_MINSS_INH_BSS + 0x0eu), 0, 18u);
}

static inline int g4menu_get_minss_val(void)
{
    if (g4menu_minss_app_base == 0u) {
        return 0;
    }
    uint32_t v = *(const volatile uint32_t *)(g4menu_minss_app_base + G4MENU_APPFW_OFF_MINSS_VAL_BSS);
    return (v >= 5u && v <= 22u) ? (int)v : 0;
}

static inline int g4menu_get_minss_auto(void)
{
    if (g4menu_minss_app_base == 0u) {
        return 2;
    }
    uint32_t v = *(const volatile uint32_t *)(g4menu_minss_app_base + G4MENU_APPFW_OFF_MINSS_AUTO_VAL_BSS);
    return (v <= 4u) ? (int)v : 2;
}

static void g4menu_hook_minss_cfm(uint32_t cid)
{
    if (g4menu_minss_app_base != 0u) {
        g4menu_clear_minss_inh_bss(g4menu_minss_app_base);
    }
    if (g4menu_orig_minss_cfm != NULL) {
        g4menu_orig_minss_cfm(cid);
    }
    uint32_t n = __sync_add_and_fetch(&g4menu_minss_cfm_cnt, 1u);
    if (n <= 48u) {
        logf_("G4_MENU_MINSS_SET #%u: cid=0x%04x val=%d auto=%d",
              n, (unsigned)cid, g4menu_get_minss_val(), g4menu_get_minss_auto());
    }
}

static void g4menu_hook_minss_sub_cfm(uint32_t sub_id)
{
    if (g4menu_minss_app_base != 0u) {
        g4menu_clear_minss_inh_bss(g4menu_minss_app_base);
    }
    if (g4menu_orig_minss_sub_cfm != NULL) {
        g4menu_orig_minss_sub_cfm(sub_id);
    }
    uint32_t n = __sync_add_and_fetch(&g4menu_minss_cfm_cnt, 1u);
    if (n <= 48u) {
        logf_("G4_MENU_MINSS_AUTO_SET #%u: sub=0x%04x val=%d auto=%d",
              n, (unsigned)sub_id, g4menu_get_minss_val(), g4menu_get_minss_auto());
    }
}

static inline int g4menu_patch_minss_0164_tables(
    uint8_t *func_desc,
    uint8_t *children_23,
    uint8_t *auto_sub_5,
    uintptr_t sup_fn,
    uintptr_t never_sup_fn,
    uintptr_t not_inhib_fn,
    int do_mprotect)
{
    if (!func_desc || !children_23 || !auto_sub_5) {
        return 0;
    }
    uint32_t fn_nopt = 0u, fn_nid = 0u, ch0_id = 0u, sub0_id = 0u;
    memcpy(&fn_nopt, func_desc + 0x38u, sizeof(fn_nopt));
    memcpy(&fn_nid,  func_desc + 0x44u, sizeof(fn_nid));
    memcpy(&ch0_id,  children_23 + 0x00u, sizeof(ch0_id));
    memcpy(&sub0_id, auto_sub_5 + 0x00u, sizeof(sub0_id));
    if (fn_nopt != 23u || fn_nid != 0x0505u || ch0_id != 0x0569u || sub0_id != 0x01bbu) {
        return 0;
    }

    int writes = 0;
    if (do_mprotect == 0 || g4menu_minss_unprot((uintptr_t)func_desc, 0x74u)) {
        memset(func_desc + 0x28u, 1, 13u);
        *(volatile uint32_t *)(func_desc + 0x4cu) = (uint32_t)sup_fn;
        writes++;
    }

    for (uint32_t k = 0u; k < 23u; k++) {
        uint8_t *ip = children_23 + (size_t)k * 0x70u;
        if (do_mprotect != 0 && !g4menu_minss_unprot((uintptr_t)ip, 0x70u)) {
            continue;
        }
        /* 保持 1/64000..1/8000 (k=1..4, 0x056a..0x056d) 隐藏，对齐 ZV-E10 快门上限 1/4000 */
        int en = (k == 0u || (k >= 5u && k <= 22u)) ? 1 : 0;
        memset(ip + 0x18u, en ? 1 : 0, 13u);
        *(volatile uint32_t *)(ip + 0x38u) = (uint32_t)(en ? sup_fn : never_sup_fn);
        if (k >= 5u && k <= 22u) {
            *(volatile uint32_t *)(ip + 0x5cu) = (uint32_t)not_inhib_fn;
            *(volatile uint32_t *)(ip + 0x60u) = 0u;
        }
        writes++;
    }

    for (uint32_t s = 0u; s < 5u; s++) {
        uint8_t *sp = auto_sub_5 + (size_t)s * 0x44u;
        if (do_mprotect != 0 && !g4menu_minss_unprot((uintptr_t)sp, 0x44u)) {
            continue;
        }
        /* +0x18 为 w6 图标资源 ID，严格仅写 12B vis */
        memset(sp + 0x0cu, 1, 12u);
        *(volatile uint32_t *)(sp + 0x28u) = (uint32_t)sup_fn;
        if (*(const volatile uint32_t *)(sp + 0x2cu) != 0u) {
            *(volatile uint32_t *)(sp + 0x2cu) = (uint32_t)not_inhib_fn;
        }
        if (*(const volatile uint32_t *)(sp + 0x30u) != 0u) {
            *(volatile uint32_t *)(sp + 0x30u) = (uint32_t)not_inhib_fn;
        }
        writes++;
    }
    return writes;
}

static inline int g4menu_install_minss_0164(uintptr_t app_base)
{
    if (app_base == 0u) {
        return 0;
    }
    if (__atomic_load_n(&g4menu_minss_installed, __ATOMIC_ACQUIRE) != 0) {
        g4menu_clear_minss_inh_bss(app_base);
        return 1;
    }
    uint8_t *fp  = (uint8_t *)(app_base + G4MENU_APPFW_OFF_MINSS_DESC);
    uint8_t *cp  = (uint8_t *)(app_base + G4MENU_APPFW_OFF_MINSS_CHILDREN);
    uint8_t *sub = (uint8_t *)(app_base + G4MENU_APPFW_OFF_MINSS_AUTO_SUB);
    int writes = g4menu_patch_minss_0164_tables(
        fp, cp, sub,
        (uintptr_t)g4menu_minss_always_sup,
        (uintptr_t)g4menu_minss_never_sup,
        (uintptr_t)g4menu_minss_not_inhibited,
        1);
    if (writes <= 0) {
        return 0;
    }

    g4menu_minss_app_base = app_base;
    g4menu_clear_minss_inh_bss(app_base);

    static const uint8_t sig_cfm8[8] = { 0x2du, 0xe9u, 0xf0u, 0x43u, 0x85u, 0xb0u, 0x00u, 0xafu };
    if (memcmp((const void *)(app_base + G4MENU_APPFW_OFF_MINSS_CFM), sig_cfm8, 8u) == 0 &&
        g4menu_orig_minss_cfm == NULL) {
        g4menu_orig_minss_cfm = (g4menu_minss_cfm_fn_t)make_thumb_trampoline_8(
            app_base + G4MENU_APPFW_OFF_MINSS_CFM, (void *)g4menu_hook_minss_cfm, "appFw:minss_cfm_3b3b4");
    }
    if (memcmp((const void *)(app_base + G4MENU_APPFW_OFF_MINSS_SUB_CFM), sig_cfm8, 8u) == 0 &&
        g4menu_orig_minss_sub_cfm == NULL) {
        g4menu_orig_minss_sub_cfm = (g4menu_minss_cfm_fn_t)make_thumb_trampoline_8(
            app_base + G4MENU_APPFW_OFF_MINSS_SUB_CFM, (void *)g4menu_hook_minss_sub_cfm, "appFw:minss_sub_cfm_3b504");
    }

    __atomic_store_n(&g4menu_minss_installed, 1, __ATOMIC_RELEASE);
    logf_("G4_MENU_MINSS_INIT: writes=%d cfm=%d sub_cfm=%d val=%d auto=%d",
          writes, g4menu_orig_minss_cfm != NULL, g4menu_orig_minss_sub_cfm != NULL,
          g4menu_get_minss_val(), g4menu_get_minss_auto());
    return writes;
}

/* 清除 UI 禁能位 (is_inhibited: 0=可点白字, !=0=灰显禁能)，将非零项清零 */
static inline int g4menu_unlock_vis_entry(uintptr_t app_base, uintptr_t inh_off, int num_opts, uint8_t *out_prev)
{
    volatile uint8_t *p = (volatile uint8_t *)(app_base + inh_off);
    uint8_t prev = p[0];
    int changed = 0;
    if (prev != 0u) {
        p[0] = 0u;
        changed = 1;
    }
    for (int i = 1; i <= num_opts; i++) {
        if (p[i] != 0u) {
            p[i] = 0u;
            changed = 1;
        }
    }
    if (out_prev != NULL) {
        *out_prev = prev;
    }
    return changed;
}

static inline int g4menu_patch_desc_and_opts_inhibit(
    uint8_t *desc,
    uint8_t *opts,
    uint32_t exp_nopt,
    uint32_t sup_fn_u32,
    uint32_t not_inh_fn_u32,
    int set_v10_masks,
    int do_mprotect,
    int *out_par_patched,
    int *out_opt_patched)
{
    if (desc == NULL) {
        return 0;
    }
    int par_hit = 0;
    if (do_mprotect == 0 || g4menu_minss_unprot((uintptr_t)desc, G4MENU_DESC_WORDS * sizeof(uint32_t))) {
        if (set_v10_masks != 0) {
            for (size_t b = 0u; b < 10u; b++) {
                if (desc[0x2bu + b] == 0u) {
                    desc[0x2bu + b] = 1u;
                    par_hit = 1;
                }
            }
        } else if (desc[G4MENU_DESC_OFF_MODEL_SLOT2] == 0u) {
            desc[G4MENU_DESC_OFF_MODEL_SLOT2] = 1u;
            par_hit = 1;
        }
        if (sup_fn_u32 != 0u && *(const volatile uint32_t *)(desc + 0x4cu) != sup_fn_u32) {
            *(volatile uint32_t *)(desc + 0x4cu) = sup_fn_u32;
            par_hit = 1;
        }
        if (not_inh_fn_u32 != 0u) {
            uint32_t c68 = *(const volatile uint32_t *)(desc + 0x68u);
            uint32_t c6c = *(const volatile uint32_t *)(desc + 0x6cu);
            if (c68 != 0u && c68 != not_inh_fn_u32) {
                *(volatile uint32_t *)(desc + 0x68u) = not_inh_fn_u32;
                par_hit = 1;
            }
            if (c6c != 0u && c6c != not_inh_fn_u32) {
                *(volatile uint32_t *)(desc + 0x6cu) = not_inh_fn_u32;
                par_hit = 1;
            }
        }
        if (par_hit != 0 && out_par_patched != NULL) {
            (*out_par_patched)++;
        }
    }

    if (opts == NULL || exp_nopt == 0u) {
        return par_hit;
    }

    const size_t opt_stride = G4MENU_OPT_WORDS * sizeof(uint32_t);
    if (do_mprotect != 0 && !g4menu_minss_unprot((uintptr_t)opts, (size_t)exp_nopt * opt_stride)) {
        return par_hit;
    }

    int opt_hits = 0;
    for (uint32_t i = 0u; i < exp_nopt; i++) {
        uint8_t *opt = opts + (size_t)i * opt_stride;
        uint32_t title_res = 0u;
        memcpy(&title_res, opt + 0x04u, sizeof(title_res));
        int is_dash = (title_res == G4MENU_DASH_RES_ID);
        int touched = 0;
        if (set_v10_masks != 0) {
            for (size_t b = 0u; b < 10u; b++) {
                if (opt[0x1bu + b] == 0u) {
                    opt[0x1bu + b] = 1u;
                    touched = 1;
                }
            }
        } else if (opt[G4MENU_OPT_OFF_MODEL_SLOT2] == 0u) {
            opt[G4MENU_OPT_OFF_MODEL_SLOT2] = 1u;
            touched = 1;
        }
        if (!is_dash) {
            if (sup_fn_u32 != 0u && *(const volatile uint32_t *)(opt + 0x38u) != sup_fn_u32) {
                *(volatile uint32_t *)(opt + 0x38u) = sup_fn_u32;
                touched = 1;
            }
            if (not_inh_fn_u32 != 0u) {
                uint32_t c5c = *(const volatile uint32_t *)(opt + 0x5cu);
                uint32_t c60 = *(const volatile uint32_t *)(opt + 0x60u);
                if (c5c != 0u && c5c != not_inh_fn_u32) {
                    *(volatile uint32_t *)(opt + 0x5cu) = not_inh_fn_u32;
                    touched = 1;
                }
                if (c60 != 0u && c60 != not_inh_fn_u32) {
                    *(volatile uint32_t *)(opt + 0x60u) = not_inh_fn_u32;
                    touched = 1;
                }
            }
        }
        if (touched != 0) {
            opt_hits++;
            if (out_opt_patched != NULL) {
                (*out_opt_patched)++;
            }
        }
    }
    return par_hit + opt_hits;
}

static inline int g4menu_patch_shutter_type_modemask(uintptr_t app_base)
{
    if (app_base == 0u) {
        return 0;
    }
    if (__atomic_load_n(&g4menu_shutter_modemask_patched, __ATOMIC_ACQUIRE) != 0) {
        return 1;
    }
    uint8_t *desc = (uint8_t *)(app_base + G4MENU_APPFW_OFF_SHUTTER_TYPE_DESC);
    uint32_t title = 0u, nopt = 0u, nid = 0u;
    memcpy(&title, desc + 0x00u, sizeof(title));
    memcpy(&nopt,  desc + 0x38u, sizeof(nopt));
    memcpy(&nid,   desc + 0x44u, sizeof(nid));
    if (title != 0x0200a96au || nopt != 3u || nid != 0x04bfu ||
        desc[0x28u] != 1u || desc[0x29u] != 0u || desc[0x2au] != 1u || desc[0x2bu] != 0u) {
        return 0;
    }
    static const uint8_t k_efcs_modemask[16] = {
        1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, 1u, 1u, 1u, 1u, 0u, 0u, 0u
    };
    uintptr_t lo = ((uintptr_t)(desc + 0x28u)) & ~(uintptr_t)4095u;
    uintptr_t hi = ((uintptr_t)(desc + 0x37u)) & ~(uintptr_t)4095u;
    if (mprotect((void *)lo, (hi - lo) + 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4_MENU_WARN: mprotect shutter_type mode_mask (0x%lx) 失败 errno=%d",
              (unsigned long)(desc + 0x28u), errno);
        return 0;
    }
    memcpy(desc + 0x28u, k_efcs_modemask, sizeof(k_efcs_modemask));
    __atomic_store_n(&g4menu_shutter_modemask_patched, 1, __ATOMIC_RELEASE);
    logf_("G4_MENU: 补丁 shutter_type mode_mask (0x038b2f70+0x28 -> efcs+slot2 掩码)");
    return 1;
}

static inline void g4menu_patch_menu_item_slot2(
    uintptr_t app_base,
    uintptr_t desc_off,
    uint32_t exp_title,
    uint32_t exp_nopt,
    uint32_t exp_nid,
    uintptr_t opts_off,
    uint32_t exp_first_opt_id,
    int *out_par_patched,
    int *out_opt_patched)
{
    uint8_t *desc = (uint8_t *)(app_base + desc_off);
    uint32_t title = 0u, nopt = 0u, nid = 0u;
    memcpy(&title, desc + 0x00u, sizeof(title));
    memcpy(&nopt,  desc + 0x38u, sizeof(nopt));
    memcpy(&nid,   desc + 0x44u, sizeof(nid));
    if (title != exp_title || nopt != exp_nopt || nid != exp_nid) {
        return;
    }

    uint8_t *opts = NULL;
    if (opts_off != 0u && exp_nopt > 0u) {
        uint8_t *cand = (uint8_t *)(app_base + opts_off);
        uint32_t first_id = 0u;
        memcpy(&first_id, cand, sizeof(first_id));
        if (first_id == exp_first_opt_id) {
            opts = cand;
        }
    }

#if UINTPTR_MAX == 0xffffffffu
    uint32_t sup_fn = (uint32_t)(uintptr_t)g4menu_minss_always_sup;
    uint32_t nih_fn = (uint32_t)(uintptr_t)g4menu_minss_not_inhibited;
#else
    uint32_t sup_fn = 0u;
    uint32_t nih_fn = 0u;
#endif
    (void)g4menu_patch_desc_and_opts_inhibit(
        desc, opts, exp_nopt, sup_fn, nih_fn, 0, 1, out_par_patched, out_opt_patched);
}

/* The ND options have independent model flags. Recheck after menu rebuilds,
 * even if the other E-mount descriptors were already patched. */
static inline int g4menu_hide_nd(uintptr_t app_base)
{
    if (!app_base) return 0;
    uint8_t *d = (uint8_t *)(app_base + 0x038aeb64u);
    uint8_t *opts = (uint8_t *)(app_base + 0x0393fd50u);
    if (*(const uint32_t *)d != 0x02008cf6u ||
        *(const uint32_t *)(d + 0x38) != 3u ||
        *(const uint32_t *)(d + 0x44) != 0x050fu) return 0;
    int changed = 0;
    if (d[G4MENU_DESC_OFF_MODEL_SLOT2] == 1u &&
        g4menu_minss_unprot((uintptr_t)d + G4MENU_DESC_OFF_MODEL_SLOT2, 1u)) {
        d[G4MENU_DESC_OFF_MODEL_SLOT2] = 0;
        ++changed;
    }
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t *row = opts + 0x70u * i;
        if (*(const uint32_t *)row != 0x05cfu + i ||
            *(const uint32_t *)(row + 0x3c) != i ||
            *(const uint32_t *)(row + 0x40) != 0x050fu) continue;
        uint8_t *flag = row + G4MENU_OPT_OFF_MODEL_SLOT2;
        if (*flag == 1u && g4menu_minss_unprot((uintptr_t)flag, 1u)) {
            *flag = 0u;
            ++changed;
        }
    }
    return changed;
}

/* #15/#19: 彻底清理 Fn 菜单出厂默认/选择器/Model DB 中的 ND 滤镜 (0x016e) 与麦克风指向性 (0x011a) 残留入口 */
static inline int g4menu_hide_nd_fn_entries(uintptr_t app_base)
{
    if (!app_base) return 0;
    int changed = 0;
    /* 1. .rodata Fn 菜单可选列表 ds_menu_fn_menu_setting_function: ND (0x02ddfcf4) 与麦克风指向性 (0x02dde95c) */
    static const struct {
        uint32_t off;
        uint32_t exp_id;
    } k_fn_hide[2] = {
        { 0x02ddfcf4u, 0x0000016eu },
        { 0x02dde95cu, 0x0000011au },
    };
    for (unsigned k = 0u; k < 2u; ++k) {
        uint8_t *fn_ent = (uint8_t *)(app_base + k_fn_hide[k].off);
        if (*(const uint32_t *)fn_ent == k_fn_hide[k].exp_id) {
            if ((fn_ent[0x0au] == 1u || fn_ent[0x0bu] == 1u) &&
                g4menu_minss_unprot((uintptr_t)(fn_ent + 0x0au), 2u)) {
                if (fn_ent[0x0au] == 1u) { fn_ent[0x0au] = 0u; ++changed; }
                if (fn_ent[0x0bu] == 1u) { fn_ent[0x0bu] = 0u; ++changed; }
            }
        }
    }
    /* 2. 出厂默认初始化指令:
     *    - Movie Fn 槽 7 (0x0257b3b2): mov.w r3, #0x11a (4ff48d73) -> movw r3, #0x4bf (40f2bf43)
     *    - Movie Fn 槽 8 (0x0257b408): mov.w r3, #0x16e (4ff4b773) -> movw r3, #0x4bf (40f2bf43) */
    static const struct {
        uint32_t off;
        uint8_t  exp2;
    } k_fn_init[2] = {
        { 0x0257b3b2u, 0x8du },
        { 0x0257b408u, 0xb7u },
    };
    for (unsigned k = 0u; k < 2u; ++k) {
        uint8_t *init_insn = (uint8_t *)(app_base + k_fn_init[k].off);
        if (init_insn[0] == 0x4fu && init_insn[1] == 0xf4u &&
            init_insn[2] == k_fn_init[k].exp2 && init_insn[3] == 0x73u) {
            uintptr_t pg = (uintptr_t)init_insn & ~(uintptr_t)4095u;
            if (mprotect((void *)pg, 4096u, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
                init_insn[0] = 0x40u;
                init_insn[1] = 0xf2u;
                init_insn[2] = 0xbfu;
                init_insn[3] = 0x43u;
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
                __builtin___clear_cache((char *)init_insn, (char *)(init_insn + 4));
#endif
                (void)mprotect((void *)pg, 4096u, PROT_READ | PROT_EXEC);
                ++changed;
            }
        }
    }
    /* 3. 清洗运行态 Model DB Still/Movie Fn 槽位数组 (0x07437438 / 0x074374c8, 各 12 槽) 中残留的 0x016e / 0x011a */
    uint32_t *still_fn = (uint32_t *)(app_base + 0x07437438u);
    uint32_t *movie_fn = (uint32_t *)(app_base + 0x074374c8u);
    for (unsigned i = 0u; i < 12u; ++i) {
        if (still_fn[i] == 0x0000016eu || still_fn[i] == 0x0000011au) { still_fn[i] = 0x000004bfu; ++changed; }
        if (movie_fn[i] == 0x0000016eu || movie_fn[i] == 0x0000011au) { movie_fn[i] = 0x000004bfu; ++changed; }
    }
    return changed;
}

/* 解锁回放模式自定义按键绑定表 (Model 2 ZV-1M2 回放槽位在 +0x0c):
 *   - 0x0386 Gamma显示辅助 (0x02de7728)
 *   - 0x01fc 显示对焦区域  (0x02dea308) */
static inline int g4menu_patch_playback_custom_key_entries(uintptr_t app_base)
{
    if (!app_base) {
        return 0;
    }
    static const struct {
        uint32_t off;
        uint32_t exp_fid;
    } k_pb_ckey[2] = {
        { G4MENU_APPFW_OFF_PB_CKEY_GAMMA_ASSIST, 0x00000386u },
        { G4MENU_APPFW_OFF_PB_CKEY_DISP_AF_AREA, 0x000001fcu },
    };
    int changed = 0;
    for (unsigned i = 0u; i < 2u; ++i) {
        uint8_t *ent = (uint8_t *)(app_base + k_pb_ckey[i].off);
        uint32_t fid = 0u;
        memcpy(&fid, ent, sizeof(fid));
        if (fid != k_pb_ckey[i].exp_fid || ent[0x06u] != 1u) {
            continue;
        }
        if (ent[0x0cu] == 0u && g4menu_minss_unprot((uintptr_t)(ent + 0x0cu), 1u)) {
            ent[0x0cu] = 1u;
            ++changed;
        }
    }
    return changed;
}

static inline int g4menu_patch_emount_and_flash_model_masks(uintptr_t app_base)
{
    if (app_base == 0u) {
        return 0;
    }
    if (__atomic_load_n(&g4menu_emount_model_masks_patched, __ATOMIC_ACQUIRE) != 0) {
        return 1;
    }

    int par_cnt = 0;
    int opt_cnt = 0;
    g4menu_patch_menu_item_slot2(app_base, G4MENU_APPFW_OFF_SHUTTER_TYPE_DESC, 0x0200a96au, 3u, 0x04bfu,
                                 G4MENU_APPFW_OFF_SHUTTER_TYPE_OPTS, 0x0000034fu, &par_cnt, &opt_cnt);
    g4menu_patch_menu_item_slot2(app_base, G4MENU_APPFW_OFF_EFCS_DESC, 0x0200886bu, 2u, 0x04c1u,
                                 G4MENU_APPFW_OFF_EFCS_OPTS, 0x00000355u, &par_cnt, &opt_cnt);
    g4menu_patch_menu_item_slot2(app_base, G4MENU_APPFW_OFF_ANTI_FLICKER_DESC, 0x0200a35bu, 2u, 0x04c4u,
                                 G4MENU_APPFW_OFF_ANTI_FLICKER_OPTS, 0x0000035bu, &par_cnt, &opt_cnt);
    g4menu_patch_menu_item_slot2(app_base, G4MENU_APPFW_OFF_WIRELESS_FLASH_DESC, 0x0200a576u, 2u, 0x0520u,
                                 G4MENU_APPFW_OFF_WIRELESS_FLASH_OPTS, 0x0000066fu, &par_cnt, &opt_cnt);
    g4menu_patch_menu_item_slot2(app_base, G4MENU_APPFW_OFF_RED_EYE_DESC, 0x02008e58u, 2u, 0x0524u,
                                 G4MENU_APPFW_OFF_RED_EYE_OPTS, 0x0000067cu, &par_cnt, &opt_cnt);

    if (par_cnt > 0 || opt_cnt > 0) {
        __atomic_store_n(&g4menu_emount_model_masks_patched, 1, __ATOMIC_RELEASE);
        logf_("G4_MENU: 补丁 E卡口/闪光灯 ZV-1M2 机型掩码 (+0x2d/+0x1d: parents=%d opts=%d)",
              par_cnt, opt_cnt);
        return 1;
    }
    return 0;
}

static inline int g4menu_patch_slow_shutter_ui_mask(uintptr_t app_base)
{
    if (app_base == 0u) {
        return 0;
    }
    if (__atomic_load_n(&g4menu_slow_shutter_ui_patched, __ATOMIC_ACQUIRE) != 0) {
        return 1;
    }

    const uint8_t *desc = (const uint8_t *)(app_base + G4MENU_APPFW_OFF_SS_TOUCH_DESC);
    uint32_t nopt = 0u, nid = 0u;
    memcpy(&nopt, desc + 0x38u, sizeof(nopt));
    memcpy(&nid,  desc + 0x44u, sizeof(nid));
    if (nopt != G4MENU_SS_TOUCH_NOPT || nid != 0x0713u) {
        return 0;
    }

    const size_t opt_stride = G4MENU_OPT_WORDS * sizeof(uint32_t);
    uint8_t *opts = (uint8_t *)(app_base + G4MENU_APPFW_OFF_SS_TOUCH_OPTS);
    uint32_t id0 = 0u, uxc0 = 0u, id18 = 0u, uxc18 = 0u;
    memcpy(&id0,   opts + 0u, sizeof(id0));
    memcpy(&uxc0,  opts + 4u, sizeof(uxc0));
    memcpy(&id18,  opts + 18u * opt_stride + 0u, sizeof(id18));
    memcpy(&uxc18, opts + 18u * opt_stride + 4u, sizeof(uxc18));
    if (id0 != 0x000011f7u || uxc0 != 0x0200a10cu ||
        id18 != 0x00001209u || uxc18 != 0x0200a452u) {
        return 0;
    }

    uintptr_t lo = (uintptr_t)opts & ~(uintptr_t)4095u;
    uintptr_t hi = ((uintptr_t)(opts + (G4MENU_SS_TOUCH_NOPT * opt_stride) - 1u)) & ~(uintptr_t)4095u;
    if (mprotect((void *)lo, (hi - lo) + 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4_MENU_WARN: mprotect 快门调节列表掩码 (0x%lx) 失败 errno=%d",
              (unsigned long)opts, errno);
        return 0;
    }

    int patched = 0;
    for (uint32_t i = 0u; i < G4MENU_SS_TOUCH_NOPT; i++) {
        uint8_t *opt = opts + (size_t)i * opt_stride;
        if (opt[G4MENU_OPT_OFF_MODEL_SLOT0] != 0u && opt[G4MENU_OPT_OFF_MODEL_SLOT2] == 0u) {
            opt[G4MENU_OPT_OFF_MODEL_SLOT2] = 1u;
            patched++;
        }
    }
    __atomic_store_n(&g4menu_slow_shutter_ui_patched, 1, __ATOMIC_RELEASE);
    logf_("G4_MENU: 解锁快门调整 UI 慢门掩码 (0x038df7c0[+0x1d]: patched=%d/76, BULB+30\"..1.3\")",
          patched);
    return 1;
}

static volatile int g4menu_iso_ui_patched = 0;

static inline int g4menu_patch_iso_opt_table_slot2(
    uint8_t *opts, uint32_t nopt, uint32_t max_val, int do_mprotect)
{
    if (opts == NULL || nopt == 0u) {
        return 0;
    }
    const size_t stride = (size_t)G4MENU_ISO_OPT_STRIDE;
    if (do_mprotect != 0) {
        uintptr_t lo = (uintptr_t)opts & ~(uintptr_t)4095u;
        uintptr_t hi = ((uintptr_t)(opts + (nopt * stride) - 1u)) & ~(uintptr_t)4095u;
        if (mprotect((void *)lo, (hi - lo) + 4096u, PROT_READ | PROT_WRITE) != 0) {
            return 0;
        }
    }
    int patched = 0;
    for (uint32_t i = 0u; i < nopt; ++i) {
        uint8_t *opt = opts + (size_t)i * stride;
        uint32_t val = 0u;
        memcpy(&val, opt + G4MENU_ISO_OPT_VAL_OFF, sizeof(val));
        /* Only the mode-aware low ISO pass may enable still-only ISO 50/64/80. */
        if (val == 2u || val == 3u || val == 4u) continue;
        int allow_high = (opt[G4MENU_OPT_OFF_MODEL_SLOT0] != 0u &&
                          val <= max_val &&
                          (val <= G4MENU_ISO_MAX_ENUM_UNLOCK || opt[G4MENU_OPT_OFF_MODEL_SLOT0 + 3u] != 0u));
        int allow_low_native = (val == 5u && opt[G4MENU_OPT_OFF_MODEL_SLOT0 + 3u] != 0u);
        if (opt[G4MENU_OPT_OFF_MODEL_SLOT2] == 0u && (allow_high || allow_low_native)) {
            opt[G4MENU_OPT_OFF_MODEL_SLOT2] = 1u;
            ++patched;
        }
    }
    return patched;
}

/* Only the still P/A/S/M modes may expose extended ISO 50 (rows 2..3, val=2),
 * ISO 64 (rows 4..5, val=3) and ISO 80 (rows 6..7, val=4). Keep each row's native callback intact. */
static inline int g4menu_sync_low_iso_rows(uint8_t *opts, uint32_t nopt, uint32_t first_id,
                                           uint32_t mode, int protect)
{
    if (opts == NULL || nopt < 4u) {
        return 0;
    }
    uint32_t hi = (nopt >= 8u) ? 7u : ((nopt >= 6u) ? 5u : 3u);
    int changed = 0;
    for (uint32_t i = 2u; i <= hi; ++i) {
        uint8_t *row = opts + i * G4MENU_ISO_OPT_STRIDE;
        uint32_t id, val;
        memcpy(&id, row, sizeof(id));
        memcpy(&val, row + G4MENU_ISO_OPT_VAL_OFF, sizeof(val));
        uint32_t exp_val = (i <= 3u) ? 2u : ((i <= 5u) ? 3u : 4u);
        if (id != first_id + i || val != exp_val ||
            !row[G4MENU_OPT_OFF_MODEL_SLOT0 + 3u]) continue;
        uint8_t *flag = row + G4MENU_OPT_OFF_MODEL_SLOT2;
        uint8_t want = (mode >= 1u && mode <= 4u) ? 1u : 0u;
        if (*flag == want || (protect && !g4menu_minss_unprot((uintptr_t)flag, 1u))) continue;
        *flag = want;
        ++changed;
    }
    return changed;
}

static inline int g4menu_sync_iso50_rows(uint8_t *opts, uint32_t first_id,
                                         uint32_t mode, int protect)
{
    return g4menu_sync_low_iso_rows(opts, 4u, first_id, mode, protect);
}

static inline int g4menu_patch_iso_ui_masks(uintptr_t app_base)
{
    if (app_base == 0u) {
        return 0;
    }
    uint32_t mode = *(const volatile uint32_t *)(app_base + 0x0743c498u);
    int ext = g4menu_sync_low_iso_rows((uint8_t *)(app_base + G4MENU_APPFW_OFF_ISO_OPTS), G4MENU_ISO_NOPT, 0x04d9u, mode, 1);
    ext += g4menu_sync_low_iso_rows((uint8_t *)(app_base + G4MENU_APPFW_OFF_ISO_LIMIT_OPTS), G4MENU_ISO_NOPT, 0x0520u, mode, 1);
    if (ext) logf_("G5_ISO50: mode=%u changed=%d", mode, ext);
    if (__atomic_load_n(&g4menu_iso_ui_patched, __ATOMIC_ACQUIRE) != 0) {
        return 1;
    }
    int iso_opts_p = 0, lim_par_p = 0, lim_opts_p = 0;

    const uint8_t *d_iso = (const uint8_t *)(app_base + G4MENU_APPFW_OFF_ISO_DESC);
    uint32_t nopt1 = 0u, nid1 = 0u, id0_1 = 0u;
    memcpy(&nopt1, d_iso + 0x38u, sizeof(nopt1));
    memcpy(&nid1,  d_iso + 0x44u, sizeof(nid1));
    uint8_t *o_iso = (uint8_t *)(app_base + G4MENU_APPFW_OFF_ISO_OPTS);
    memcpy(&id0_1, o_iso, sizeof(id0_1));
    if (nopt1 == G4MENU_ISO_NOPT && nid1 == 0x0502u && id0_1 == 0x04d9u) {
        iso_opts_p = g4menu_patch_iso_opt_table_slot2(o_iso, G4MENU_ISO_NOPT, G4MENU_ISO_MAX_ENUM_STILL_UNLOCK, 1);
    }

    uint8_t *d_lim = (uint8_t *)(app_base + G4MENU_APPFW_OFF_ISO_LIMIT_DESC);
    uint32_t nopt2 = 0u, nid2 = 0u, id0_2 = 0u;
    memcpy(&nopt2, d_lim + 0x38u, sizeof(nopt2));
    memcpy(&nid2,  d_lim + 0x44u, sizeof(nid2));
    uint8_t *o_lim = (uint8_t *)(app_base + G4MENU_APPFW_OFF_ISO_LIMIT_OPTS);
    memcpy(&id0_2, o_lim, sizeof(id0_2));
    if (nopt2 == G4MENU_ISO_NOPT && nid2 == 0x0503u && id0_2 == 0x0520u) {
        if (d_lim[G4MENU_DESC_OFF_MODEL_SLOT2] == 0u && g4menu_minss_unprot((uintptr_t)(d_lim + G4MENU_DESC_OFF_MODEL_SLOT2), 1u)) {
            d_lim[G4MENU_DESC_OFF_MODEL_SLOT2] = 1u;
            lim_par_p = 1;
        }
        lim_opts_p = g4menu_patch_iso_opt_table_slot2(o_lim, G4MENU_ISO_NOPT, G4MENU_ISO_MAX_ENUM_STILL_UNLOCK, 1);
    }

    if (iso_opts_p > 0 || lim_par_p > 0 || lim_opts_p > 0) {
        __atomic_store_n(&g4menu_iso_ui_patched, 1, __ATOMIC_RELEASE);
        logf_("G4_MENU: 解锁 ISO/ISO范围限制 ZV-1M2 机型掩码 (0x0161_opts=%d 0x0162_par=%d 0x0162_opts=%d)",
              iso_opts_p, lim_par_p, lim_opts_p);
        return 1;
    }
    return 0;
}

/* 返回: 1=解锁显示, 0=隐藏卡片机重复项/危险项, -1=保持原厂默认 (跳过 0x0116/0x0123 Cokee 克隆项) */
static inline int g4menu_hw_target_vis(uint32_t parent_sub, uint32_t id)
{
    if (id == 0x0116u || id == 0x0123u) {
        /* 阶段3克隆项已换成自定义描述符；Tab[0] Cokee 融合组里要显示，不能再按原厂默认(隐藏)跳过 */
        return (g4menu_cloned_desc_liro[0] != 0u || g4menu_cloned_desc_hiplus[0] != 0u) ? 1 : -1;
    }
    /* 0x010c 与 0x010d 同标题重复，隐藏旧 2 态 0x010c；0x03b6/0x03b7 像素映射触发四代 UPM 死机，强制隐藏 */
    /* 0x016e -> setting_nd_filter (0x050f); 0x011a/0x011b -> setting_microphone_directivity (0x04ca, ZV-E10 一代无硬件支持). */
    if (id == 0x016eu || id == 0x011au || id == 0x011bu || id == 0x010cu ||
        id == 0x02bcu || id == 0x02ddu || id == 0x0399u || id == 0x03bau ||
        id == 0x03b6u || id == 0x03b7u) {
        return 0;
    }
    if (parent_sub == 0x0236u) {
        return -1;
    }
    switch (id) {
    case 0x008bu: case 0x008fu: case 0x0090u: case 0x0091u: case 0x0092u: case 0x0093u:
    case 0x00a7u: case 0x00a8u: case 0x00a9u: case 0x00aau: case 0x00abu:
    case 0x00d6u: case 0x00d9u: case 0x00dau: case 0x00dbu: case 0x00dcu:
    case 0x00f9u: case 0x00fau: case 0x00fbu: case 0x00fcu: case 0x00fdu: case 0x00feu:
    case 0x0100u: case 0x0102u: case 0x010du: case 0x010eu: case 0x010fu:
    case 0x0110u: case 0x0114u: case 0x0115u:
    case 0x0118u: case 0x011cu: case 0x011du: case 0x0124u: case 0x0125u:
    case 0x0132u: case 0x0133u: case 0x0134u: case 0x0135u: case 0x0137u: case 0x0138u:
    case 0x0139u: case 0x013au: case 0x013cu: case 0x013du:
    case 0x0147u:
    case 0x015du: case 0x015eu: case 0x015fu:
    case 0x0163u: case 0x0171u: case 0x017au: case 0x017bu:
    case 0x017fu: case 0x0183u: case 0x0184u: case 0x0185u: case 0x0186u:
    case 0x019cu: case 0x019du: case 0x019fu: case 0x01a1u: case 0x01a2u: case 0x01a3u: case 0x01b4u: case 0x01c7u:
    case 0x01fcu: case 0x01ffu: case 0x0205u:
    case 0x0246u: case 0x0247u: case 0x0238u: case 0x0249u: case 0x024au:
    case 0x023eu: case 0x023fu: case 0x0240u:
    case 0x0283u: case 0x0284u: case 0x0285u:
    case 0x02adu: case 0x02aeu: case 0x02afu: case 0x02b0u:
    case 0x02bbu:
    case 0x02bdu: case 0x02c7u: case 0x02c8u: case 0x02c9u: case 0x02cau:
    case 0x02cbu: case 0x02ccu: case 0x02d4u: case 0x02d5u: case 0x02d6u: case 0x02d7u:
    case 0x02dau: case 0x02dbu: case 0x02dcu:
    case 0x02deu: case 0x02e8u: case 0x02e9u: case 0x02eau: case 0x02ebu:
    case 0x02ecu: case 0x02edu: case 0x02f5u: case 0x02f6u: case 0x02f7u: case 0x02f8u:
    case 0x02fbu: case 0x02fcu: case 0x02fdu: case 0x0300u:
    case 0x0331u: case 0x0337u:
    case 0x033au: case 0x033eu: case 0x033fu: case 0x0340u: case 0x034au: case 0x034bu: case 0x034cu:
    case 0x034fu: case 0x0352u: case 0x0354u:
    case 0x0382u: case 0x0392u: case 0x039au: case 0x039bu:
    case 0x03b2u: case 0x03b9u:
        return 1;
    default:
        return -1;
    }
}

static inline int g4menu_hw_child_vis(uint32_t func_id, uint32_t cid)
{
    if (func_id == 0x010cu) return (cid == 0x034eu) ? 0 : 1;
    if (func_id == 0x010eu) return (cid == 0x0354u) ? 0 : 1;
    if (func_id == 0x0125u) return (cid == 0x03a2u || cid == 0x03a3u || cid == 0x03a5u || cid == 0x03a6u) ? 1 : 0;
    if (func_id == 0x01ffu) return (cid == 0x0832u || cid == 0x0833u) ? 1 : 0;
    if (func_id == 0x0238u) return (cid == 0x091eu || cid == 0x0921u || cid == 0x0922u) ? 1 : 0;
    if (func_id == 0x0331u) return (cid == 0x09bbu) ? 0 : 1;
    return 1;
}

static inline uint32_t g4menu_hw_custom_title_res(uint32_t id)
{
    if (id == 0x02c7u || id == 0x02e8u) return 0x02ff2000u;
    if (id == 0x02c8u || id == 0x02e9u) return 0x02ff2001u;
    if (id == 0x02c9u || id == 0x02eau) return 0x02ff2002u;
    if (id == 0x02cau || id == 0x02ebu) return 0x02ff2003u;
    if (id >= 0x033eu && id <= 0x0340u) return 0x02ff2004u + (id - 0x033eu);
    if (id >= 0x034au && id <= 0x034cu) return 0x02ff2007u + (id - 0x034au);
    return 0u;
}

#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
typedef const uint8_t *(*g4menu_hw_map_get_fn_t)(void *unused_self, uint32_t id);

static inline int g4menu_hw_write_v10(uintptr_t addr, uint8_t val)
{
    if (!g4menu_minss_unprot(addr, 10u)) {
        return 0;
    }
    memset((void *)addr, (int)val, 10u);
    return 1;
}

static inline int g4menu_hw_write_u32(uintptr_t addr, uint32_t val, int only_nz)
{
    if (addr < 0x10000u || addr >= 0xc0000000u ||
        (only_nz && *(const volatile uint32_t *)addr == 0u) ||
        !g4menu_minss_unprot(addr, 4u)) {
        return 0;
    }
    *(volatile uint32_t *)addr = val;
    return 1;
}

static inline int g4menu_hw_patch_m4(uintptr_t m4p, uint8_t val, int keep_sup)
{
    if (!m4p || m4p < 0x10000u) {
        return 0;
    }
    int cnt = g4menu_hw_write_v10(m4p + 0x0eu, val);
    if (!keep_sup) {
        cnt += g4menu_hw_write_u32(m4p + 0x28u,
            (uint32_t)(uintptr_t)(val ? g4menu_minss_always_sup : g4menu_minss_never_sup), 0);
    }
    if (val == 1u) {
        cnt += g4menu_hw_write_u32(m4p + 0x2cu, (uint32_t)(uintptr_t)g4menu_minss_not_inhibited, 1);
        cnt += g4menu_hw_write_u32(m4p + 0x30u, (uint32_t)(uintptr_t)g4menu_minss_not_inhibited, 1);
    }
    return cnt;
}

static inline int g4menu_hw_patch_item(uintptr_t ip, uint8_t val)
{
    if (!ip || ip < 0x10000u) {
        return 0;
    }
    int is_dash = (*(const volatile uint32_t *)(ip + 0x04u) == G4MENU_DASH_RES_ID);
    int cnt = g4menu_hw_write_v10(ip + 0x1bu, val);
    if (!is_dash) {
        cnt += g4menu_hw_write_u32(ip + 0x38u,
            (uint32_t)(uintptr_t)(val ? g4menu_minss_always_sup : g4menu_minss_never_sup), 0);
    }
    if (val == 1u && !is_dash) {
        cnt += g4menu_hw_write_u32(ip + 0x5cu, (uint32_t)(uintptr_t)g4menu_minss_not_inhibited, 1);
        cnt += g4menu_hw_write_u32(ip + 0x60u, (uint32_t)(uintptr_t)g4menu_minss_not_inhibited, 1);
    }
    return cnt;
}

static inline int g4menu_hw_patch_func(
    uint32_t id, uintptr_t fp, uint8_t val,
    g4menu_hw_map_get_fn_t gi, uintptr_t i_sent,
    g4menu_hw_map_get_fn_t gm, uintptr_t m_sent)
{
    if (!fp || fp < 0x10000u) {
        return 0;
    }
    int cnt = 0;
    if (id == 0x010du && __atomic_load_n(&g4menu_shutter_modemask_patched, __ATOMIC_ACQUIRE) != 0) {
        /* 0x010d 保留 k_efcs_modemask (+0x28..+0x37) 的 0/1 精确边界 */
        if (*(const volatile uint8_t *)(fp + G4MENU_DESC_OFF_MODEL_SLOT2) == 0u &&
            g4menu_minss_unprot(fp + G4MENU_DESC_OFF_MODEL_SLOT2, 1u)) {
            *(volatile uint8_t *)(fp + G4MENU_DESC_OFF_MODEL_SLOT2) = 1u;
            cnt++;
        }
    } else {
        cnt += g4menu_hw_write_v10(fp + 0x2bu, val);
    }
    cnt += g4menu_hw_write_u32(fp + 0x4cu,
        (uint32_t)(uintptr_t)(val ? g4menu_minss_always_sup : g4menu_minss_never_sup), 0);
    if (val != 1u) {
        return cnt;
    }
    uint32_t tres = g4menu_hw_custom_title_res(id);
    if (tres != 0u) {
        cnt += g4menu_hw_write_u32(fp + 0x00u, tres, 0);
    }
    cnt += g4menu_hw_write_u32(fp + 0x68u, (uint32_t)(uintptr_t)g4menu_minss_not_inhibited, 1);
    cnt += g4menu_hw_write_u32(fp + 0x6cu, (uint32_t)(uintptr_t)g4menu_minss_not_inhibited, 1);
    uint32_t ch_cnt = *(const volatile uint32_t *)(fp + 0x38u);
    uintptr_t ch_p  = (uintptr_t)*(const volatile uint32_t *)(fp + 0x3cu);
    if (ch_p >= 0x10000u && ch_cnt > 0u && ch_cnt <= 64u) {
        for (uint32_t k = 0u; k < ch_cnt; k++) {
            uintptr_t ip = ch_p + k * 0x70u;
            uint32_t cid = *(const volatile uint32_t *)ip;
            int is_dash  = (*(const volatile uint32_t *)(ip + 0x04u) == G4MENU_DASH_RES_ID);
            uint8_t cv   = (uint8_t)g4menu_hw_child_vis(id, cid);
            cnt += g4menu_hw_patch_item(ip, cv);
            uintptr_t mip = gi ? (uintptr_t)gi(NULL, cid) : 0u;
            if (mip && mip != i_sent && mip != ip) {
                cnt += g4menu_hw_patch_item(mip, cv);
            }
            uintptr_t m4c = gm ? (uintptr_t)gm(NULL, cid) : 0u;
            if (m4c && m4c != m_sent) {
                cnt += g4menu_hw_patch_m4(m4c, cv, is_dash);
            }
        }
    }
    return cnt;
}

static inline int g4menu_hw_patch_sub(
    uint32_t sub_id, uintptr_t sp, int sub_tv,
    g4menu_hw_map_get_fn_t gf, uintptr_t f_sent,
    g4menu_hw_map_get_fn_t gi, uintptr_t i_sent,
    g4menu_hw_map_get_fn_t gm, uintptr_t m_sent)
{
    if (!sp || sp < 0x10000u) {
        return 0;
    }
    int cnt = 0;
    if (sub_tv >= 0) {
        cnt += g4menu_hw_write_v10(sp + 0x29u, (uint8_t)sub_tv);
        if (sub_tv == 1) {
            cnt += g4menu_hw_write_u32(sp + 0x1cu, (uint32_t)(uintptr_t)g4menu_minss_always_sup, 0);
            cnt += g4menu_hw_write_u32(sp + 0x24u, (uint32_t)(uintptr_t)g4menu_minss_not_inhibited, 1);
        }
    }
    uint32_t scnt = *(const volatile uint32_t *)(sp + 0x34u);
    if (scnt > 0u && scnt <= 40u) {
        for (uint32_t k = 0u; k < scnt; k++) {
            uint32_t  sid = *(const volatile uint32_t *)(sp + 0x40u + k * 8u);
            uintptr_t sfp = (uintptr_t)*(const volatile uint32_t *)(sp + 0x44u + k * 8u);
            int sv = (sub_tv == 0) ? 0 : g4menu_hw_target_vis(sub_id, sid);
            if (sv < 0) {
                continue;
            }
            cnt += g4menu_hw_patch_func(sid, sfp, (uint8_t)sv, gi, i_sent, gm, m_sent);
            uintptr_t mfp = gf ? (uintptr_t)gf(NULL, sid) : 0u;
            if (mfp && mfp != f_sent && mfp != sfp) {
                cnt += g4menu_hw_patch_func(sid, mfp, (uint8_t)sv, gi, i_sent, gm, m_sent);
            }
            uintptr_t m4s = gm ? (uintptr_t)gm(NULL, sid) : 0u;
            if (m4s && m4s != m_sent) {
                cnt += g4menu_hw_patch_m4(m4s, (uint8_t)sv, 0);
            }
        }
    }
    return cnt;
}
#endif

static inline int g4menu_hw_apply_all(uintptr_t app_base, int query_maps)
{
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (app_base == 0u) {
        return 0;
    }
    g4menu_hw_map_get_fn_t gf = query_maps ? (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_FUNC_OFF) : NULL;
    g4menu_hw_map_get_fn_t gs = query_maps ? (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_SUB_OFF)  : NULL;
    g4menu_hw_map_get_fn_t gi = query_maps ? (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_ITEM_OFF) : NULL;
    g4menu_hw_map_get_fn_t gm = query_maps ? (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_MAP4_OFF) : NULL;
    uintptr_t f_sent = app_base + G4MENU_FUNC_SENT_OFF;
    uintptr_t i_sent = app_base + G4MENU_ITEM_SENT_OFF;
    uintptr_t m_sent = app_base + G4MENU_MAP4_SENT_OFF;
    int total = 0;

    for (uint32_t t = 2u; t < 8u; t++) {
        uintptr_t tb   = app_base + G4MENU_TAB0_OFF + t * G4MENU_TAB_STRIDE;
        uint32_t  gcnt = *(const volatile uint32_t *)(tb + 0x08u);
        if (gcnt > 16u) {
            continue;
        }
        for (uint32_t g = 0u; g < gcnt; g++) {
            uintptr_t gb   = tb + 0x0cu + g * 0x120u;
            uint32_t  icnt = *(const volatile uint32_t *)(gb + 0x08u);
            if (icnt > 26u) {
                continue;
            }
            for (uint32_t i = 0u; i < icnt; i++) {
                uintptr_t ent = gb + 0x0cu + i * 12u;
                uint32_t  iid = *(const volatile uint32_t *)(ent + 0u);
                uintptr_t fp  = (uintptr_t)*(const volatile uint32_t *)(ent + 4u);
                uintptr_t sp  = (uintptr_t)*(const volatile uint32_t *)(ent + 8u);
                int tv = g4menu_hw_target_vis(0u, iid);
                if (fp && tv >= 0) {
                    total += g4menu_hw_patch_func(iid, fp, (uint8_t)tv, gi, i_sent, gm, m_sent);
                    uintptr_t mfp = gf ? (uintptr_t)gf(NULL, iid) : 0u;
                    if (mfp && mfp != f_sent && mfp != fp) {
                        total += g4menu_hw_patch_func(iid, mfp, (uint8_t)tv, gi, i_sent, gm, m_sent);
                    }
                    uintptr_t m4p = gm ? (uintptr_t)gm(NULL, iid) : 0u;
                    if (m4p && m4p != m_sent) {
                        total += g4menu_hw_patch_m4(m4p, (uint8_t)tv, 0);
                    }
                }
                if (sp) {
                    total += g4menu_hw_patch_sub(iid, sp, tv, gf, f_sent, gi, i_sent, gm, m_sent);
                    uintptr_t msp = (gs && tv >= 0) ? (uintptr_t)gs(NULL, iid) : 0u;
                    if (msp && msp != sp) {
                        total += g4menu_hw_patch_sub(iid, msp, tv, gf, f_sent, gi, i_sent, gm, m_sent);
                    }
                    uintptr_t m4s = (gm && tv >= 0) ? (uintptr_t)gm(NULL, iid) : 0u;
                    if (m4s && m4s != m_sent) {
                        total += g4menu_hw_patch_m4(m4s, (uint8_t)tv, 0);
                    }
                }
            }
        }
    }

    if (query_maps != 0 && gf != NULL && gm != NULL) {
        static const uint32_t k_extra_shutter_ids[7] = {
            0x010du, 0x010eu, 0x010fu, 0x0110u, 0x0114u, 0x0115u, 0x0118u
        };
        for (size_t k = 0u; k < 7u; k++) {
            uint32_t eid = k_extra_shutter_ids[k];
            uintptr_t mfp = (uintptr_t)gf(NULL, eid);
            if (mfp && mfp != f_sent) {
                total += g4menu_hw_patch_func(eid, mfp, 1u, gi, i_sent, gm, m_sent);
            }
            uintptr_t m4p = (uintptr_t)gm(NULL, eid);
            if (m4p && m4p != m_sent) {
                total += g4menu_hw_patch_m4(m4p, 1u, 0);
            }
        }
        static const uint32_t k_extra_hide_ids[3] = { 0x016eu, 0x011au, 0x011bu };
        for (size_t k = 0u; k < 3u; k++) {
            uint32_t hid = k_extra_hide_ids[k];
            uintptr_t mfp = (uintptr_t)gf(NULL, hid);
            if (mfp && mfp != f_sent) {
                total += g4menu_hw_patch_func(hid, mfp, 0u, gi, i_sent, gm, m_sent);
            }
            uintptr_t m4p = (uintptr_t)gm(NULL, hid);
            if (m4p && m4p != m_sent) {
                total += g4menu_hw_patch_m4(m4p, 0u, 0);
            }
        }
    }
    return total;
#else
    (void)app_base;
    (void)query_maps;
    return 0;
#endif
}

/* ========================================================================= */
/* 像素映射防死机双保险 + Tab[0] Cokee 原生 7 项菜单融合 (参考 r64_mymenu)    */
/* ========================================================================= */

static __attribute__((unused)) void g4menu_hook_pixel_mapping_noop(void *self)
{
    (void)self;
    uint32_t n = __sync_add_and_fetch(&g4menu_pm_guard_hits, 1u);
    if (n <= 8u) {
        logf_("G4_MENU_PM_GUARD: 已拦截像素映射序列防止四代 UPM 死机 (#%u)", n);
    }
}

static inline void g4menu_install_pixel_mapping_guard(uintptr_t app_base)
{
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (app_base == 0u || __atomic_load_n(&g4menu_pm_guard_installed, __ATOMIC_ACQUIRE) != 0) {
        return;
    }
    static const uint8_t sig_pm[8] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x9au, 0xb0u, 0x04u, 0xafu };
    uintptr_t va = app_base + G4MENU_SEQ_PIXEL_MAPPING_RUN_OFF;
    if (memcmp((const void *)va, sig_pm, 8u) == 0) {
        patch_thumb_jump((void *)va, (void *)g4menu_hook_pixel_mapping_noop,
                         "appFw:seq_pixel_mapping_guard");
        __atomic_store_n(&g4menu_pm_guard_installed, 1, __ATOMIC_RELEASE);
    }
#else
    (void)app_base;
#endif
}

static inline void g4menu_minss_reset_default(void)
{
    if (g4menu_minss_app_base != 0u) {
        *(volatile uint32_t *)(g4menu_minss_app_base + G4MENU_APPFW_OFF_MINSS_VAL_BSS) = 0u;
        *(volatile uint32_t *)(g4menu_minss_app_base + G4MENU_APPFW_OFF_MINSS_AUTO_VAL_BSS) = 2u;
        g4menu_clear_minss_inh_bss(g4menu_minss_app_base);
        ((g4menu_notify_dirty_fn_t)(g4menu_minss_app_base + G4MENU_NOTIFY_DIRTY_OFF))(0x0505u);
    }
}

static inline void g4menu_cokee_notify_dirty(uint32_t sid)
{
    if (g4menu_app_base != 0u && sid != 0u) {
        ((g4menu_notify_dirty_fn_t)(g4menu_app_base + G4MENU_NOTIFY_DIRTY_OFF))(sid);
    }
}

static int g4menu_cdonor_get_grain(void)
{
    int v = g4menu_cokee_ops.get_yap_grain ? g4menu_cokee_ops.get_yap_grain() : 0;
    return (v >= 0 && v <= 4) ? v : 0;
}
static int g4menu_cdonor_set_grain(int v)
{
    int lv = (v < 0) ? 0 : (v > 4 ? 4 : v);
    if (g4menu_cokee_ops.set_yap_grain) g4menu_cokee_ops.set_yap_grain(lv);
    g4menu_cokee_notify_dirty(0x0437u);
    return 0;
}
static int g4menu_cdonor_get_cal(void)
{
    int v = g4menu_cokee_ops.get_lcd_cal_preset ? g4menu_cokee_ops.get_lcd_cal_preset() : 0;
    return (v >= 0 && v <= 5) ? v : 0;
}
static int g4menu_cdonor_set_cal(int v)
{
    int p = (v < 0) ? 0 : (v > 5 ? 5 : v);
    if (g4menu_cokee_ops.set_lcd_cal_preset) g4menu_cokee_ops.set_lcd_cal_preset(p);
    g4menu_cokee_notify_dirty(0x046du);
    return 0;
}
static int g4menu_cdonor_get_tmp(void)
{
    int v = g4menu_cokee_ops.get_lcd_cal_temp_idx ? g4menu_cokee_ops.get_lcd_cal_temp_idx() : 3;
    return (v >= 0 && v <= 6) ? v : 3;
}
static int g4menu_cdonor_set_tmp(int v)
{
    int k = (v < 0) ? 0 : (v > 6 ? 6 : v);
    if (g4menu_cokee_ops.set_lcd_cal_temp_idx) g4menu_cokee_ops.set_lcd_cal_temp_idx(k);
    g4menu_cokee_notify_dirty(0x049fu);
    return 0;
}
static inline int g4menu_cokee_sync_donor_maps(uintptr_t app_base, int query_maps);

static inline uint32_t g4menu_cdonor_lgrp_cnt(void)
{
    int n = g4menu_cokee_ops.get_lut_grp_cnt ? g4menu_cokee_ops.get_lut_grp_cnt() : 1;
    if (n < 1) return 1u;
    if (n > 12) return 12u;
    return (uint32_t)n;
}

static inline uint32_t g4menu_cdonor_look_cnt(void)
{
    int grp = g4menu_cokee_ops.get_lut_grp ? g4menu_cokee_ops.get_lut_grp() : 0;
    int lc  = g4menu_cokee_ops.get_lut_look_cnt ? g4menu_cokee_ops.get_lut_look_cnt(grp) : 12;
    if (lc < 0) lc = 0;
    if (lc > 26) lc = 26;
    return 1u + (uint32_t)lc;
}

static int g4menu_cdonor_get_lgrp(void)
{
    uint32_t mx = g4menu_cdonor_lgrp_cnt();
    int v = g4menu_cokee_ops.get_lut_grp ? g4menu_cokee_ops.get_lut_grp() : 0;
    return (v >= 0 && (uint32_t)v < mx) ? v : 0;
}
static int g4menu_cdonor_set_lgrp(int v)
{
    uint32_t mx = g4menu_cdonor_lgrp_cnt();
    int g = (v >= 0 && (uint32_t)v < mx) ? v : 0;
    if (g4menu_cokee_ops.set_lut_grp) g4menu_cokee_ops.set_lut_grp(g);
    if (g4menu_app_base != 0u) {
        (void)g4menu_cokee_sync_donor_maps(g4menu_app_base, 1);
    }
    g4menu_cokee_notify_dirty(0x0455u);
    g4menu_cokee_notify_dirty(0x058bu);
    return 0;
}
static int g4menu_cdonor_get_look(void)
{
    uint32_t mx = g4menu_cdonor_look_cnt();
    int v = g4menu_cokee_ops.get_lut_look ? g4menu_cokee_ops.get_lut_look() : 0;
    return (v >= 0 && (uint32_t)v < mx) ? v : 0;
}
static int g4menu_cdonor_set_look(int v)
{
    uint32_t mx = g4menu_cdonor_look_cnt();
    int lk = (v >= 0 && (uint32_t)v < mx) ? v : 0;
    if (g4menu_cokee_ops.set_lut_look) g4menu_cokee_ops.set_lut_look(lk);
    g4menu_cokee_notify_dirty(0x058bu);
    return 0;
}

static int g4menu_cdonor_get_rst(void) { return 0; }
static int g4menu_cdonor_set_rst(int v)
{
    if (v == 1) {
        if (g4menu_cokee_ops.reset_all_defaults) g4menu_cokee_ops.reset_all_defaults();
        g4menu_minss_reset_default();
        if (g4menu_app_base != 0u) {
            (void)g4menu_cokee_sync_donor_maps(g4menu_app_base, 1);
        }
        g4menu_cokee_notify_dirty(0x0455u);
        g4menu_cokee_notify_dirty(0x058bu);
        g4menu_cokee_notify_dirty(0x0437u);
        g4menu_cokee_notify_dirty(0x046du);
        g4menu_cokee_notify_dirty(0x049fu);
        g4menu_cokee_notify_dirty(0x045eu);
        g4menu_cokee_notify_dirty(0x045fu);
        g4menu_cokee_notify_dirty(0x0566u);
        logf_("G4_MENU_COKEE_RESET: 已一键恢复默认设置");
    }
    g4menu_cokee_notify_dirty(0x046eu);
    return 0;
}

static int g4menu_cdonor_get_ui60(void)
{
    int v = g4menu_cokee_ops.get_ui60 ? g4menu_cokee_ops.get_ui60() : 1;
    return v ? 1 : 0;
}
static int g4menu_cdonor_set_ui60(int v)
{
    int en = v ? 1 : 0;
    if (g4menu_cokee_ops.set_ui60) g4menu_cokee_ops.set_ui60(en);
    g4menu_cokee_notify_dirty(0x045eu);
    return 0;
}
static int g4menu_cdonor_get_touch_fs(void)
{
    int v = g4menu_cokee_ops.get_touch_fs ? g4menu_cokee_ops.get_touch_fs() : 1;
    return v ? 1 : 0;
}
static int g4menu_cdonor_set_touch_fs(int v)
{
    int en = v ? 1 : 0;
    if (g4menu_cokee_ops.set_touch_fs) g4menu_cokee_ops.set_touch_fs(en);
    g4menu_cokee_notify_dirty(0x045fu);
    return 0;
}
static int g4menu_cdonor_get_tpcal(void)
{
    int v = g4menu_cokee_ops.get_tp_cal_armed ? g4menu_cokee_ops.get_tp_cal_armed() : 0;
    return v ? 1 : 0;
}
static int g4menu_cdonor_set_tpcal(int v)
{
    int start = (v == 1) ? 1 : 0;
    if (g4menu_cokee_ops.set_tp_cal_action) g4menu_cokee_ops.set_tp_cal_action(start);
    g4menu_cokee_notify_dirty(0x0566u);
    return 0;
}

typedef struct {
    uint32_t iid;
    uint32_t fp_off;
    uint32_t first_cid;
    uint16_t setting_id;
    uint8_t  orig_cnt;
    uint8_t  act_cnt;
    int (*get_fn)(void);
    int (*set_fn)(int);
} g4menu_cokee_donor_t;

static const g4menu_cokee_donor_t k_g4menu_cokee_donors[G4MENU_COKEE_DONOR_COUNT] = {
    { 0x004au, 0x038f9a24u, 0x0119u, 0x0437u, 17u, 5u, g4menu_cdonor_get_grain,    g4menu_cdonor_set_grain    },
    { 0x0083u, 0x038ad534u, 0x01ebu, 0x046du,  6u, 6u, g4menu_cdonor_get_cal,      g4menu_cdonor_set_cal      },
    { 0x00e4u, 0x039547e4u, 0x02deu, 0x049fu,  7u, 7u, g4menu_cdonor_get_tmp,      g4menu_cdonor_set_tmp      },
    { 0x0084u, 0x0394521cu, 0x01f1u, 0x046eu,  2u, 2u, g4menu_cdonor_get_rst,      g4menu_cdonor_set_rst      },
    { 0x0069u, 0x038fbd5cu, 0x018fu, 0x0455u, 15u, 0u, g4menu_cdonor_get_lgrp,     g4menu_cdonor_set_lgrp     },
    { 0x0201u, 0x038e55b0u, 0x0834u, 0x058bu, 27u, 0u, g4menu_cdonor_get_look,     g4menu_cdonor_set_look     },
    { 0x0072u, 0x038e2b58u, 0x01c0u, 0x045eu,  2u, 2u, g4menu_cdonor_get_ui60,     g4menu_cdonor_set_ui60     },
    { 0x0073u, 0x038f7b9cu, 0x01c2u, 0x045fu,  2u, 2u, g4menu_cdonor_get_touch_fs, g4menu_cdonor_set_touch_fs },
    { 0x01d4u, 0x0389f404u, 0x07afu, 0x0566u,  2u, 2u, g4menu_cdonor_get_tpcal,    g4menu_cdonor_set_tpcal    },
};

static inline uint32_t g4menu_cdonor_row_act_cnt(uint32_t r)
{
    if (r >= G4MENU_COKEE_DONOR_COUNT) return 0u;
    if (k_g4menu_cokee_donors[r].act_cnt != 0u) return (uint32_t)k_g4menu_cokee_donors[r].act_cnt;
    if (r == 4u) return g4menu_cdonor_lgrp_cnt();
    if (r == 5u) return g4menu_cdonor_look_cnt();
    return 0u;
}

static inline int g4menu_cokee_dispatch_cid(uint32_t cid)
{
    for (uint32_t r = 0u; r < G4MENU_COKEE_DONOR_COUNT; ++r) {
        const g4menu_cokee_donor_t *sp = &k_g4menu_cokee_donors[r];
        if (cid >= sp->first_cid && cid < (sp->first_cid + (uint32_t)sp->orig_cnt)) {
#ifdef G4HOST_ASTRA_CONFIG_H
            /* Late SAFE: consume cloned options without running donor actions. */
            if (g4astra_is_safe_mode()) return 1;
#endif
            uint32_t k = cid - sp->first_cid;
            uint32_t act = g4menu_cdonor_row_act_cnt(r);
            if (k < act) {
                (void)sp->set_fn((int)k);
                uint32_t n = __sync_add_and_fetch(&g4menu_cokee_donor_set_cnt, 1u);
                if (n <= 48u) {
                    logf_("G4_MENU_COKEE_SET #%u: row=%u iid=0x%04x cid=0x%04x val=%u",
                          n, r, sp->iid, cid, k);
                }
            }
            return 1;
        }
    }
    return 0;
}

static __attribute__((unused)) void g4menu_cokee_on_cfm(uint32_t cid) { (void)g4menu_cokee_dispatch_cid(cid); }
static __attribute__((unused)) void g4menu_hook_cfm_child(uint32_t cid)
{
    if (g4menu_cokee_dispatch_cid(cid)) return;
    if (g4menu_orig_cfm_child != NULL) {
        g4menu_orig_cfm_child(cid);
    }
}

static __attribute__((unused)) void *g4menu_hook_ob5_res_lkp(void *out_rec, void *res_mgr, uint32_t res_id, uint32_t bank_hint)
{
#ifdef G4HOST_ASTRA_CONFIG_H
    if (!g4astra_is_safe_mode() && (res_id & 0xffff0000u) == 0x02ff0000u && out_rec != NULL && res_mgr != NULL &&
        g4menu_utf8_rec_fn != NULL) {
#else
    if ((res_id & 0xffff0000u) == 0x02ff0000u && out_rec != NULL && res_mgr != NULL &&
        g4menu_utf8_rec_fn != NULL) {
#endif
        const char *s = g4menu_lookup_custom_str(res_id);
        if (s != NULL) {
            ((uint32_t *)out_rec)[0] = 0u;
            ((uint32_t *)out_rec)[1] = 0u;
            (void)g4menu_utf8_rec_fn(res_mgr, s, out_rec);
            return out_rec;
        }
    }
    return g4menu_orig_res_lkp ? g4menu_orig_res_lkp(out_rec, res_mgr, res_id, bank_hint) : out_rec;
}

#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
static inline void g4menu_cdonor_patch_item(uintptr_t ip, uint32_t r, uint32_t k, int active)
{
    if (!g4menu_minss_unprot(ip, 0x70u)) return;
    static const uint8_t vis_on[13] = { 1u,1u,0u, 1u,1u,1u,1u,1u,1u,1u,1u,1u,1u };
    static const uint8_t vis_off[13] = { 0u };
    uint32_t g = (uint32_t)g4menu_cdonor_get_lgrp() % 12u;
    uint32_t *w = (uint32_t *)ip;
    w[1] = (r == 5u) ? (0x02ff1000u + (g << 6u) + k) : (0x02ff0100u + (r << 6u) + k);
    w[2] = 0xffffffffu;
    w[3] = 0x02ff0020u + r;
    w[4] = 0xffffffffu;
    memcpy((void *)(ip + 0x18u), active ? vis_on : vis_off, 13u);
    memset((void *)(ip + 0x28u), 0xff, 16u);
    w[14] = (uint32_t)(uintptr_t)(active ? g4menu_minss_always_sup : g4menu_minss_never_sup);
    w[15] = k;
    w[17] = 0x00002715u;
    w[18] = 0u;
    w[23] = (uint32_t)(uintptr_t)g4menu_minss_not_inhibited;
    w[24] = 0u;
    w[25] = 0x00002715u;
}

static inline void g4menu_cdonor_patch_func(uintptr_t fp, uint32_t r, uint32_t act_cnt)
{
    if (!g4menu_minss_unprot(fp, 0x74u)) return;
    static const uint8_t vis_on[13] = { 1u,1u,0u, 1u,1u,1u,1u,1u,1u,1u,1u,1u,1u };
    uint32_t *w = (uint32_t *)fp;
    w[0] = 0x02ff0010u + r;
    w[1] = 0xffffffffu;
    w[2] = 0xffffffffu;
    w[3] = 0x02ff0020u + r;
    w[4] = 0xffffffffu;
    w[5] = 0x00000807u;
    w[8] = 0x00000297u;
    memcpy((void *)(fp + 0x28u), vis_on, 13u);
    w[14] = act_cnt;
    w[16] = 0xffffffffu;
    w[18] = 0x00002715u;
    w[19] = (uint32_t)(uintptr_t)g4menu_minss_always_sup;
    w[20] = (uint32_t)(uintptr_t)k_g4menu_cokee_donors[r].get_fn;
    w[21] = (uint32_t)(uintptr_t)k_g4menu_cokee_donors[r].set_fn;
    w[22] = (uint32_t)(uintptr_t)g4menu_cokee_on_cfm;
    w[26] = (uint32_t)(uintptr_t)g4menu_minss_not_inhibited;
    w[27] = 0u;
    w[28] = 0x00002715u;
}
#endif

static inline int g4menu_cokee_sync_donor_maps(uintptr_t app_base, int query_maps)
{
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (app_base == 0u) return 0;
    g4menu_hw_map_get_fn_t gf = query_maps ? (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_FUNC_OFF) : NULL;
    g4menu_hw_map_get_fn_t gi = query_maps ? (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_ITEM_OFF) : NULL;
    g4menu_hw_map_get_fn_t gm = query_maps ? (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_MAP4_OFF) : NULL;
    uintptr_t f_sent = app_base + G4MENU_FUNC_SENT_OFF;
    uintptr_t i_sent = app_base + G4MENU_ITEM_SENT_OFF;
    uintptr_t m_sent = app_base + G4MENU_MAP4_SENT_OFF;
    int cnt = 0;
    for (uint32_t r = 0u; r < G4MENU_COKEE_DONOR_COUNT; ++r) {
        const g4menu_cokee_donor_t *sp = &k_g4menu_cokee_donors[r];
        uint32_t act = g4menu_cdonor_row_act_cnt(r);
        uintptr_t fp = app_base + sp->fp_off;
        uintptr_t cp = (uintptr_t)*(const volatile uint32_t *)(fp + 0x3cu);
        g4menu_cdonor_patch_func(fp, r, act);
        cnt++;
        uintptr_t mfp = gf ? (uintptr_t)gf(NULL, sp->iid) : 0u;
        if (mfp && mfp != f_sent && mfp != fp) {
            g4menu_cdonor_patch_func(mfp, r, act);
            cnt++;
        }
        uintptr_t m4f = gm ? (uintptr_t)gm(NULL, sp->iid) : 0u;
        if (m4f && m4f != m_sent) {
            cnt += g4menu_hw_patch_m4(m4f, 1u, 0);
        }
        for (uint32_t k = 0u; cp >= app_base && k < (uint32_t)sp->orig_cnt; ++k) {
            uintptr_t ip = cp + k * 0x70u;
            uint32_t cid = *(const volatile uint32_t *)ip;
            int en = (k < act) ? 1 : 0;
            g4menu_cdonor_patch_item(ip, r, k, en);
            cnt++;
            uintptr_t mip = gi ? (uintptr_t)gi(NULL, cid) : 0u;
            if (mip && mip != i_sent && mip != ip) {
                g4menu_cdonor_patch_item(mip, r, k, en);
                cnt++;
            }
            uintptr_t m4c = gm ? (uintptr_t)gm(NULL, cid) : 0u;
            if (m4c && m4c != m_sent) {
                cnt += g4menu_hw_patch_m4(m4c, (uint8_t)en, 0);
            }
        }
    }
    return cnt;
#else
    (void)app_base;
    (void)query_maps;
    return 0;
#endif
}

static inline void g4menu_install_cokee_tab0(uintptr_t app_base, uintptr_t ob5_base)
{
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (app_base == 0u || ob5_base == 0u || __atomic_load_n(&g4menu_tab0_fused, __ATOMIC_ACQUIRE) != 0) {
        return;
    }
    static const uint8_t sig_lkp[12] = { 0x2du, 0xe9u, 0xf0u, 0x41u, 0x82u, 0xb0u, 0x04u, 0x46u, 0x00u, 0xafu, 0x0eu, 0x46u };
    static const uint8_t sig_rec[8]  = { 0x80u, 0xb5u, 0x00u, 0xafu, 0x00u, 0x69u, 0xfeu, 0xf7u };
    static const uint8_t sig_cfm[8]  = { 0x90u, 0xb5u, 0x83u, 0xb0u, 0x00u, 0xafu, 0x04u, 0x46u };
    int ok_ob5 = 0, ok_cfm = 0, ok_tab0 = 0;
    if (g4menu_orig_res_lkp == NULL &&
        memcmp((const void *)(ob5_base + G4MENU_OB5_UTF8_REC_OFF), sig_rec, 8u) == 0 &&
        memcmp((const void *)(ob5_base + G4MENU_OB5_RES_LKP_OFF), sig_lkp, 12u) == 0) {
        g4menu_utf8_rec_fn = (g4menu_utf8_rec_fn_t)(ob5_base + G4MENU_OB5_UTF8_REC_OFF + 1u);
        g4menu_orig_res_lkp = (g4menu_res_lkp_fn_t)g4hook_make_thumb_trampoline_unaligned12(
            ob5_base + G4MENU_OB5_RES_LKP_OFF, (void *)g4menu_hook_ob5_res_lkp, "libOb5:res_lkp_1a85de");
        ok_ob5 = (g4menu_orig_res_lkp != NULL) ? 1 : 0;
    }
    if (g4menu_orig_cfm_child == NULL &&
        memcmp((const void *)(app_base + G4MENU_CFM_CHILD_OFF), sig_cfm, 8u) == 0) {
        g4menu_orig_cfm_child = (g4menu_cfm_child_fn_t)make_thumb_trampoline_8(
            app_base + G4MENU_CFM_CHILD_OFF, (void *)g4menu_hook_cfm_child, "appFw:cfm_child_5cfc");
        ok_cfm = (g4menu_orig_cfm_child != NULL) ? 1 : 0;
    }
    int d_cnt = g4menu_cokee_sync_donor_maps(app_base, 0);
    uintptr_t tab0 = app_base + G4MENU_TAB0_OFF;
    if ((ok_ob5 || g4menu_orig_res_lkp != NULL) && g4menu_minss_unprot(tab0, 0x250u)) {
        uintptr_t g0 = tab0 + 0x0cu;
        if (*(const volatile uint32_t *)(tab0 + 0x08u) == 1u &&
            *(const volatile uint32_t *)g0 == 0x3du) {
            /* 不再复制原 group 到第 2 页：旧做法会让 My Menu 同时出现原页和 Cokee 页，
             * 叠加旧 group1 虚拟默认页就变成两个冗余自定义菜单 + Cokee。只保留 Cokee 单页。 */
            memset((void *)g0, 0, 0x120u);
            *(volatile uint32_t *)(g0 + 0x00u) = 0x3eu;
            *(volatile uint32_t *)(g0 + 0x04u) = 0x02ff0001u;
            uint32_t *e = (uint32_t *)(g0 + 0x0cu);
            uint32_t fp_liro = (g4menu_cloned_desc_liro[0] != 0u)
                ? (uint32_t)(uintptr_t)g4menu_cloned_desc_liro
                : *(const volatile uint32_t *)(app_base + G4MENU_APPFW_OFF_SLOT_LIRO_DPTR);
            uint32_t fp_hiplus = (g4menu_cloned_desc_hiplus[0] != 0u)
                ? (uint32_t)(uintptr_t)g4menu_cloned_desc_hiplus
                : *(const volatile uint32_t *)(app_base + G4MENU_APPFW_OFF_SLOT_HIPLUS_DPTR);
            uint32_t n_items = 12u;
            /* 第 1 页 (7项): 最小快门 / LIRO / SD滤镜包 / 滤镜风格 / YAP颗粒 / Hi+ / 全屏触控(donor7) */
            e[0]  = G4MENU_MINSS_IID;                e[1]  = (uint32_t)(app_base + G4MENU_APPFW_OFF_MINSS_DESC);        e[2]  = 0u;
            e[3]  = G4MENU_ITEM_COKEE_LIRO_ID;       e[4]  = fp_liro;                                                   e[5]  = 0u;
            e[6]  = k_g4menu_cokee_donors[4].iid;    e[7]  = (uint32_t)(app_base + k_g4menu_cokee_donors[4].fp_off);    e[8]  = 0u;
            e[9]  = k_g4menu_cokee_donors[5].iid;    e[10] = (uint32_t)(app_base + k_g4menu_cokee_donors[5].fp_off);    e[11] = 0u;
            e[12] = k_g4menu_cokee_donors[0].iid;    e[13] = (uint32_t)(app_base + k_g4menu_cokee_donors[0].fp_off);    e[14] = 0u;
            e[15] = G4MENU_ITEM_COKEE_HIPLUS_ID;     e[16] = fp_hiplus;                                                 e[17] = 0u;
            e[18] = k_g4menu_cokee_donors[7].iid;    e[19] = (uint32_t)(app_base + k_g4menu_cokee_donors[7].fp_off);    e[20] = 0u;
            /* 第 2 页 (5项): 触摸校准(donor8) / UI 60Hz 与触控(donor6) / 屏幕实时校色 / 屏幕色温微调 / 一键恢复默认 */
            e[21] = k_g4menu_cokee_donors[8].iid;    e[22] = (uint32_t)(app_base + k_g4menu_cokee_donors[8].fp_off);    e[23] = 0u;
            e[24] = k_g4menu_cokee_donors[6].iid;    e[25] = (uint32_t)(app_base + k_g4menu_cokee_donors[6].fp_off);    e[26] = 0u;
            e[27] = k_g4menu_cokee_donors[1].iid;    e[28] = (uint32_t)(app_base + k_g4menu_cokee_donors[1].fp_off);    e[29] = 0u;
            e[30] = k_g4menu_cokee_donors[2].iid;    e[31] = (uint32_t)(app_base + k_g4menu_cokee_donors[2].fp_off);    e[32] = 0u;
            e[33] = k_g4menu_cokee_donors[3].iid;    e[34] = (uint32_t)(app_base + k_g4menu_cokee_donors[3].fp_off);    e[35] = 0u;
            *(volatile uint32_t *)(g0 + 0x08u) = n_items;
            *(volatile uint32_t *)(tab0 + 0x08u) = 1u;
            __atomic_store_n(&g4menu_tab0_fused, 1, __ATOMIC_RELEASE);
            ok_tab0 = 1;
        }
    }
    logf_("G4_MENU_COKEE_TAB0: ob5_hook=%d cfm_hook=%d tab0_fused=%d items=%u donor_writes=%d",
          ok_ob5, ok_cfm, ok_tab0, 12u, d_cnt);
#else
    (void)app_base;
    (void)ob5_base;
#endif
}

static inline void g4menu_sync_emount_shutter_visibility(uintptr_t app_base, int unlock_emount)
{
    if (app_base == 0u) {
        return;
    }
    /* is_inhibited 只读对照: 0=正常可点/白字, !=0=禁能/灰字；不改写 silent_mode 原厂 BSS */
    uint8_t silent_inh  = *(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE);
    uint8_t cl_st_inh   = *(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_ST_VIS_BYTE);
    uint8_t cl_item_inh = *(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_ITEM_VIS_BYTE);
    __atomic_store_n(&g4menu_cached_vis_val, 0u, __ATOMIC_RELEASE);

    if (unlock_emount == 0) {
        if (silent_inh == 0u) {
            uint32_t zcnt = __atomic_add_fetch(&g4menu_emount_vis_zero_logs, 1u, __ATOMIC_RELAXED);
            if (zcnt <= 8u) {
                logf_("G4_MENU_VIS_WAIT: unlock_emount=0 (silent_inh=%u shutter_inh=%u efcs_inh=%u rwl_inh=%u af_inh=%u #%u)",
                      (unsigned)silent_inh,
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE),
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_EFCS_VIS_BYTE),
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_RWL_VIS_BYTE),
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE),
                      zcnt);
            }
        }
        return;
    }

    uint8_t prev_sh = 0u, prev_ef = 0u, prev_rw = 0u, prev_af = 0u, prev_er = 0u, prev_da = 0u;
    int changed = 0;
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE, 3, &prev_sh);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_EFCS_VIS_BYTE, 2, &prev_ef);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_RWL_VIS_BYTE, 2, &prev_rw);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE, 2, &prev_af);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_EMPHASIS_REC_VIS_BYTE, 2, &prev_er);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_DISP_AF_AREA_VIS_BYTE, 2, &prev_da);

    if (changed != 0) {
        uint32_t cnt = __atomic_add_fetch(&g4menu_emount_vis_logs, 1u, __ATOMIC_RELAXED);
        if (cnt <= 4u) {
            logf_("G4_MENU: 清除 Cokee/快门菜单项禁能位 (silent_inh=%u cl_st_inh=%u shutter:%u->%u efcs:%u->%u rwl:%u->%u af:%u->%u)",
                  (unsigned)silent_inh, (unsigned)cl_st_inh,
                  (unsigned)prev_sh, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE),
                  (unsigned)prev_ef, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_EFCS_VIS_BYTE),
                  (unsigned)prev_rw, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_RWL_VIS_BYTE),
                  (unsigned)prev_af, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE));
        }
    }

    (void)g4menu_patch_shutter_type_modemask(app_base);
    int nd_changes = g4menu_hide_nd(app_base);
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    int nd_fn_changes = g4menu_hide_nd_fn_entries(app_base);
    nd_changes += nd_fn_changes;
#endif
    if (nd_changes) {
        static uint32_t nd_logs;
        if (__sync_add_and_fetch(&nd_logs, 1u) <= 8u)
            logf_("G4_MENU_ND: hidden flags=%d", nd_changes);
    }
    (void)g4menu_patch_emount_and_flash_model_masks(app_base);
    (void)g4menu_patch_playback_custom_key_entries(app_base);
    (void)g4menu_patch_slow_shutter_ui_mask(app_base);
    (void)g4menu_patch_iso_ui_masks(app_base);
    (void)g4menu_install_minss_0164(app_base);

    if (__atomic_exchange_n(&g4menu_hw_tables_inited, 1, __ATOMIC_ACQ_REL) == 0) {
        int wr = g4menu_hw_apply_all(app_base, 0);
        logf_("G4_MENU_HW_INIT: tab_writes=%d", wr);
    }
#if defined(__arm__) && (UINTPTR_MAX == 0xffffffffu)
    if (__atomic_load_n(&g4menu_hw_maps_synced, __ATOMIC_ACQUIRE) == 0) {
        g4menu_hw_map_get_fn_t gf = (g4menu_hw_map_get_fn_t)(app_base + G4MENU_GET_FUNC_OFF);
        uintptr_t probe = (uintptr_t)gf(NULL, 0x0290u);
        if (probe != 0u && probe != (app_base + G4MENU_FUNC_SENT_OFF) &&
            __atomic_exchange_n(&g4menu_hw_maps_synced, 1, __ATOMIC_ACQ_REL) == 0) {
            int hw_wr = g4menu_hw_apply_all(app_base, 1);
            int ck_wr = g4menu_cokee_sync_donor_maps(app_base, 1);
            logf_("G4_MENU_HW_MAPS_SYNC: writes=%d cokee_donor_writes=%d", hw_wr, ck_wr);
        }
    }
#endif

    uint8_t prev_fm = 0u, prev_fc = 0u, prev_wl = 0u, prev_re = 0u;
    int flash_changed = 0;
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE, 7, &prev_fm);
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE, 25, &prev_fc);
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE, 2, &prev_wl);
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE, 2, &prev_re);
    if (flash_changed != 0) {
        uint32_t fcnt = __atomic_add_fetch(&g4menu_flash_vis_logs, 1u, __ATOMIC_RELAXED);
        if (fcnt <= 4u) {
            logf_("G4_MENU: 清除热靴闪光灯菜单项禁能位 (mode:%u->%u comp:%u->%u wl:%u->%u redeye:%u->%u)",
                  (unsigned)prev_fm, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE),
                  (unsigned)prev_fc, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE),
                  (unsigned)prev_wl, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE),
                  (unsigned)prev_re, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE));
        }
    }

    uint8_t prev_fl2 = 0u, prev_fl3 = 0u;
    int fl23_changed = 0;
    fl23_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE, 0, &prev_fl2);
    fl23_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE, 0, &prev_fl3);
    if (fl23_changed != 0) {
        uint32_t lcnt = __atomic_add_fetch(&g4menu_fl23_vis_logs, 1u, __ATOMIC_RELAXED);
        if (lcnt <= 4u) {
            logf_("G4_MENU: 清除创意外观 FL2/FL3 禁能位 (cl_st_inh=%u cl_item_inh=%u fl2:%u->%u fl3:%u->%u)",
                  (unsigned)cl_st_inh, (unsigned)cl_item_inh,
                  (unsigned)prev_fl2, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE),
                  (unsigned)prev_fl3, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE));
        }
    }
}

/* 0x02cf014d: AUTO=0, MECHA=1, ELEC=2. Ignore donor BSS defaults. */
static inline uint8_t g4menu_shutter_type(uint8_t kv_val, int from_kv)
{
    return from_kv && kv_val <= 2u ? kv_val : 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_MENU_H */
