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
 *   2. 阶段 2/3 (可见性解锁)：通过 ZV-1M2 appFw.so 描述项 +0x68 反汇编精确定位 UI 可见性 BSS：
 *      - 静音模式 0x0107 (0x074359d8) / 快门类型 0x010d (0x07435a48) /
 *        EFCS 0x010f (0x07435a68) / 无镜头释放快门 0x0110 (0x07435a78) /
 *        防闪烁拍摄 0x0114 (0x07435a98)，同步点亮项与选项 (+1..+3) 可见性字节。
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
#define G4MENU_APPFW_OFF_CL_ITEM_VIS_BYTE         0x074363ccu /* 创意外观 DESC cb68 (0x074363c4 + 0x08) */
#define G4MENU_APPFW_OFF_CL_ST_VIS_BYTE           0x074363cdu /* 创意外观 opt[0] ST cb5c (0x074363c4 + 0x09) */
#define G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE          0x074363dbu /* 创意外观 opt[14] FL2/Box5 cb5c (0x074363c4 + 0x17) */
#define G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE          0x074363dcu /* 创意外观 opt[15] FL3/Box6 cb5c (0x074363c4 + 0x18) */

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

typedef struct {
    int  (*get_liro)(void);
    void (*set_liro)(int enabled);
    int  (*get_hiplus)(void);
    void (*set_hiplus)(int enabled);
    void (*notify_prop)(uint32_t prop_id);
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
static volatile uint32_t g4menu_title_rewrite_logs  = 0u;
static volatile uint32_t g4menu_emount_vis_logs     = 0u;
static volatile uint32_t g4menu_emount_vis_zero_logs = 0u;
static volatile uint32_t g4menu_flash_vis_logs      = 0u;
static volatile uint32_t g4menu_fl23_vis_logs       = 0u;
static volatile int      g4menu_shutter_modemask_patched = 0;
static volatile int      g4menu_emount_model_masks_patched = 0;
static volatile int      g4menu_slow_shutter_ui_patched = 0;
static volatile uint32_t g4menu_cached_vis_val      = 1u;
static uintptr_t         g4menu_app_base            = 0u;
static g4menu_cokee_ops_t g4menu_cokee_ops          = { NULL, NULL, NULL, NULL, NULL };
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
    switch (str_id) {
    case G4MENU_STRID_COKEE_LIRO_TITLE:     return "LIRO Creative Look";
    case G4MENU_STRID_COKEE_LIRO_HELP:      return "BIONZ X ISP 4-Pipeline Gen5 Look";
    case G4MENU_STRID_COKEE_HIPLUS_TITLE:   return "Hi+ Burst (11fps)";
    case G4MENU_STRID_COKEE_HIPLUS_HELP:    return "ZV-E10 High-Speed Cont. Shooting";
    case G4MENU_STRID_COKEE_LIRO_ON_HELP:   return "Enable LIRO Gen5 Creative Look";
    case G4MENU_STRID_COKEE_LIRO_OFF_HELP:  return "Disable LIRO (Fallback to PP)";
    case G4MENU_STRID_COKEE_HIPLUS_ON_HELP: return "Enable 11fps Hi+ Burst";
    case G4MENU_STRID_COKEE_HIPLUS_OFF_HELP:return "Disable Hi+ (Standard Hi)";
    case G4MENU_STRID_LOOK_FL2:             return "FL2";
    case G4MENU_STRID_LOOK_FL3:             return "FL3";
    default:                                return NULL;
    }
}

static inline void g4menu_reset_state_for_test(void)
{
    __atomic_store_n(&g4menu_cokee_title_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_title_rewrite_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_emount_vis_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_emount_vis_zero_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_flash_vis_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_fl23_vis_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_shutter_modemask_patched, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_emount_model_masks_patched, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_slow_shutter_ui_patched, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_cached_vis_val, 1u, __ATOMIC_RELEASE);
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
        } else if (enabled && str_id == G4MENU_STRID_MYMENU_PAGE_FMT &&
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
    int rewrite_now = 0;

    if (enabled && sprite != NULL) {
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

static uint32_t g4menu_cokee_always_visible(void)
{
    uint32_t v = __atomic_load_n(&g4menu_cached_vis_val, __ATOMIC_ACQUIRE);
    return (v != 0u) ? v : 1u;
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

    out_opts[0][0x00u / 4u] = opt_on_id;
    out_opts[0][0x04u / 4u] = G4MENU_STRID_OPT_ON;
    out_opts[0][0x0cu / 4u] = opt_on_help_strid;
    out_opts[0][0x38u / 4u] = fn_ret_one_u32;
    out_opts[0][0x5cu / 4u] = fn_vis_u32;

    out_opts[1][0x00u / 4u] = opt_off_id;
    out_opts[1][0x04u / 4u] = G4MENU_STRID_OPT_OFF;
    out_opts[1][0x0cu / 4u] = opt_off_help_strid;
    out_opts[1][0x38u / 4u] = fn_ret_one_u32;
    out_opts[1][0x5cu / 4u] = fn_vis_u32;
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

static inline int g4menu_unlock_vis_entry(uintptr_t app_base, uintptr_t vis_off, uint8_t vis_val, int num_opts, uint8_t *out_prev)
{
    volatile uint8_t *p = (volatile uint8_t *)(app_base + vis_off);
    uint8_t prev = p[0];
    int changed = 0;
    if (prev == 0u) {
        p[0] = vis_val;
        changed = 1;
    }
    for (int i = 1; i <= num_opts; i++) {
        if (p[i] == 0u) {
            p[i] = vis_val;
            changed = 1;
        }
    }
    if (out_prev != NULL) {
        *out_prev = prev;
    }
    return changed;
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

    if (desc[G4MENU_DESC_OFF_MODEL_SLOT2] == 0u) {
        uintptr_t pg = ((uintptr_t)(desc + G4MENU_DESC_OFF_MODEL_SLOT2)) & ~(uintptr_t)4095u;
        if (mprotect((void *)pg, 4096u, PROT_READ | PROT_WRITE) == 0) {
            desc[G4MENU_DESC_OFF_MODEL_SLOT2] = 1u;
            if (out_par_patched != NULL) {
                (*out_par_patched)++;
            }
        }
    }

    if (opts_off == 0u || exp_nopt == 0u) {
        return;
    }

    const size_t opt_stride = G4MENU_OPT_WORDS * sizeof(uint32_t);
    uint8_t *opts = (uint8_t *)(app_base + opts_off);
    uint32_t first_id = 0u;
    memcpy(&first_id, opts, sizeof(first_id));
    if (first_id != exp_first_opt_id) {
        return;
    }

    uintptr_t lo = (uintptr_t)opts & ~(uintptr_t)4095u;
    uintptr_t hi = ((uintptr_t)(opts + (exp_nopt * opt_stride) - 1u)) & ~(uintptr_t)4095u;
    if (mprotect((void *)lo, (hi - lo) + 4096u, PROT_READ | PROT_WRITE) != 0) {
        return;
    }
    for (uint32_t i = 0u; i < exp_nopt; i++) {
        uint8_t *opt = opts + (size_t)i * opt_stride;
        if (opt[G4MENU_OPT_OFF_MODEL_SLOT2] == 0u) {
            opt[G4MENU_OPT_OFF_MODEL_SLOT2] = 1u;
            if (out_opt_patched != NULL) {
                (*out_opt_patched)++;
            }
        }
    }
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

static inline void g4menu_sync_emount_shutter_visibility(uintptr_t app_base, int unlock_emount)
{
    if (app_base == 0u) {
        return;
    }
    uint8_t silent_vis  = *(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE);
    uint8_t cl_st_vis   = *(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_ST_VIS_BYTE);
    uint8_t cl_item_vis = *(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_ITEM_VIS_BYTE);
    uint8_t vis_val = (silent_vis != 0u) ? silent_vis
                    : ((cl_st_vis != 0u) ? cl_st_vis
                    : ((cl_item_vis != 0u) ? cl_item_vis : 1u));
    __atomic_store_n(&g4menu_cached_vis_val, (uint32_t)vis_val, __ATOMIC_RELEASE);

    if (unlock_emount == 0) {
        if (silent_vis == 0u) {
            uint32_t zcnt = __atomic_add_fetch(&g4menu_emount_vis_zero_logs, 1u, __ATOMIC_RELAXED);
            if (zcnt <= 8u) {
                logf_("G4_MENU_VIS_WAIT: silent_vis=0 @ app+0x%x (shutter=%u efcs=%u rwl=%u af=%u #%u)",
                      (unsigned)G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE,
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE),
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_EFCS_VIS_BYTE),
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_RWL_VIS_BYTE),
                      (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE),
                      zcnt);
            }
        }
        return;
    }

    uint8_t prev_sm = 0u, prev_sh = 0u, prev_ef = 0u, prev_rw = 0u, prev_af = 0u;
    int changed = 0;
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE, vis_val, 2, &prev_sm);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE, vis_val, 3, &prev_sh);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_EFCS_VIS_BYTE, vis_val, 2, &prev_ef);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_RWL_VIS_BYTE, vis_val, 2, &prev_rw);
    changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE, vis_val, 2, &prev_af);

    if (changed != 0) {
        uint32_t cnt = __atomic_add_fetch(&g4menu_emount_vis_logs, 1u, __ATOMIC_RELAXED);
        if (cnt <= 4u) {
            logf_("G4_MENU: 解锁 Cokee/快门菜单项可见性 (silent=%u cl_st=%u vis=%u shutter:%u->%u efcs:%u->%u rwl:%u->%u af:%u->%u)",
                  (unsigned)silent_vis, (unsigned)cl_st_vis, (unsigned)vis_val,
                  (unsigned)prev_sh, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE),
                  (unsigned)prev_ef, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_EFCS_VIS_BYTE),
                  (unsigned)prev_rw, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_RWL_VIS_BYTE),
                  (unsigned)prev_af, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE));
        }
    }

    (void)g4menu_patch_shutter_type_modemask(app_base);
    (void)g4menu_patch_emount_and_flash_model_masks(app_base);
    (void)g4menu_patch_slow_shutter_ui_mask(app_base);
    (void)g4menu_install_minss_0164(app_base);

    uint8_t prev_fm = 0u, prev_fc = 0u, prev_wl = 0u, prev_re = 0u;
    int flash_changed = 0;
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE, vis_val, 7, &prev_fm);
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE, vis_val, 25, &prev_fc);
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE, vis_val, 2, &prev_wl);
    flash_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE, vis_val, 2, &prev_re);
    if (flash_changed != 0) {
        uint32_t fcnt = __atomic_add_fetch(&g4menu_flash_vis_logs, 1u, __ATOMIC_RELAXED);
        if (fcnt <= 4u) {
            logf_("G4_MENU: 解锁热靴闪光灯菜单项可见性 (vis=%u mode:%u->%u comp:%u->%u wl:%u->%u redeye:%u->%u)",
                  (unsigned)vis_val,
                  (unsigned)prev_fm, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE),
                  (unsigned)prev_fc, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE),
                  (unsigned)prev_wl, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE),
                  (unsigned)prev_re, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE));
        }
    }

    uint8_t cl_val = (cl_st_vis != 0u) ? cl_st_vis : vis_val;
    uint8_t prev_fl2 = 0u, prev_fl3 = 0u;
    int fl23_changed = 0;
    fl23_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE, cl_val, 0, &prev_fl2);
    fl23_changed |= g4menu_unlock_vis_entry(app_base, G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE, cl_val, 0, &prev_fl3);
    if (fl23_changed != 0) {
        uint32_t lcnt = __atomic_add_fetch(&g4menu_fl23_vis_logs, 1u, __ATOMIC_RELAXED);
        if (lcnt <= 4u) {
            logf_("G4_MENU: 解锁创意外观 FL2/FL3 可见性 (cl_st=%u cl_item=%u fl2:%u->%u fl3:%u->%u)",
                  (unsigned)cl_st_vis, (unsigned)cl_item_vis,
                  (unsigned)prev_fl2, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE),
                  (unsigned)prev_fl3, (unsigned)*(volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE));
        }
    }
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_MENU_H */
