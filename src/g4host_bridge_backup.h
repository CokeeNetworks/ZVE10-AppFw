/**
 * @file g4host_bridge_backup.h
 * @brief ZV-E10 四代宿主移植五代 ASTRA 跨代桥接层 —— 模块 6：五代 Backup 设置持久化 KV 覆盖层
 *
 * 根因与架构说明：
 * 1. 五代菜单/系统设置全部使用 BKID 0x02cfxxxx (subsystem=0x02cf)，四代 libbackup.so
 *    的静态路由表无此子系统，导致 Backup_write / Backup_write_setting_attr 返回 -1，
 *    开机 read_backup_multi_save(2886) 与 read_backup_multi_mr(1804) 也恒失败 (-1)。
 * 2. 为严防污染/损坏四代原厂 /setting/BACKUP.BIN (传感器与硬件标定)，本模块为
 *    subsystem=0x02cf / BKID 0x02cfxxxx 提供完全隔离的用户态 KV 存储
 *    (/setting/astra/g5_backup.kv，原子 .tmp + fsync + rename 落盘)，而所有四代
 *    原生 BKID (如 0x003e0005、0x0051xxxx 等) 全部透明透传给真实 libbackup.so。
 * 3. 启动尺寸捕获与部分覆盖保护：
 *    - Backup_write(subsys, id, data) 与 Backup_write_setting_attr(attr, subsys, id, data)
 *      在 GOT 层不携带 byte size；通过拦截开机 Backup_nread_multi / Backup_nread /
 *      Backup_nread_setting_attr，自动记录 4,690 个 BKID 的精确字节宽度。
 *    - appFw.so 在调用 read_backup_multi_save 前先将 0x5bf0 字节设置结构体清零，
 *      若部分按键时误返回 2886 会跳过出厂默认值填充。因此当仅持久化了部分键
 *      (0 < hits < n) 时，save 批先暂存 (ids, bufs, sizes) 并返回 -1 让 appFw.so
 *      填充全部出厂默认值，随即在紧随其后的 read_backup_multi_mr 入口将已持久化键
 *      精确叠写回 save 缓冲区。
 *
 * 规范约束：
 * - 纯头文件封装，所有内部符号均以 g4backup_ 为前缀并加 static / static inline。
 * - 严禁向四代 libbackup.so 写入、同步或重置任何 0x02cfxxxx 键。
 */

#ifndef G4HOST_BRIDGE_BACKUP_H
#define G4HOST_BRIDGE_BACKUP_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/mman.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef RTLD_NOLOAD
#define RTLD_NOLOAD 0x00004
#endif

/* ========================================================================= */
/* 1. 宿主日志与常量定义                                                      */
/* ========================================================================= */

static void logf_(const char *fmt, ...);

typedef void (*g4backup_write_cb_t)(uint32_t id, uint16_t size, const uint8_t *data);
static g4backup_write_cb_t g4backup_write_cb = NULL;
static inline void g4backup_set_write_cb(g4backup_write_cb_t cb) { g4backup_write_cb = cb; }

typedef int (*g4backup_nvram_read_ov_fn_t)(uint32_t id, void *buf, uint32_t size, int *out_rc);
typedef int (*g4backup_nvram_write_ov_fn_t)(uint32_t id, const void *data, uint32_t size, int *out_rc);
static g4backup_nvram_read_ov_fn_t  g4backup_nvram_read_ov_cb  = NULL;
static g4backup_nvram_write_ov_fn_t g4backup_nvram_write_ov_cb = NULL;
static inline void g4backup_set_nvram_overlay_cbs(
    g4backup_nvram_read_ov_fn_t rcb,
    g4backup_nvram_write_ov_fn_t wcb)
{
    g4backup_nvram_read_ov_cb  = rcb;
    g4backup_nvram_write_ov_cb = wcb;
}

#define G4BACKUP_SUBSYS_G5               0x02cfu
#define G4BACKUP_SUBSYS_G5_MPR           0x02f9u
#define G4BACKUP_BKID_RELEASE_WO_LENS         0x02cf02dfu /* BKID_APP_setting_release_wo_lens: 0=ENABLE, 1=DISABLE (1 B) */
#define G4BACKUP_BKID_SETTING_ANTI_FLICKER_SHOOT 0x02cf02e3u /* BKID_APP_setting_anti_flicker_shoot: 0=OFF, 1=ON (1 B) */
#define G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST   0x02cf0004u /* lib::backup_get_ntsc_pal_selector_dst: 0=NTSC_TO_PAL_OFF, 1=NTSC_TO_PAL_ON (1 B) */
#define G4BACKUP_BKID_SETTING_NTSC_PAL_SELECTOR 0x02cf0c40u /* BKID_APP_setting_ntsc_pal_selector */
#define G4BACKUP_BKID_MENU_SILENT_SHUTTER_MODE 0x02cf016au /* BKID_APP_extern_menu_silent_shutter_mode: INVALID=0/OFF=1/ON=2 (1 B) */
#define G4BACKUP_BKID_MENU_SHUTTER_TYPE       0x02cf014du /* BKID_APP_extern_menu_shutter_type */
#define G4BACKUP_BKID_MENU_FRONT_E_SHUTTER_MODE 0x02cf00f8u /* BKID_APP_extern_menu_front_e_shutter_mode */
#define G4BACKUP_BKID_VALID_DISP_HISTOGRAM    0x02cf0cb0u /* BKID_VALID_DISP_FUNC_HISTOGRAM: 0=VALID, 1=INVALID (1 B) */
#define G4BACKUP_BKID_HDMI_INFO_DISPLAY       0x02cf049au /* BKID_APP_setting_hdmi_info_display: 0=OFF(Clean), 1=ON (1 B) */
#define G4BACKUP_BKID_INTERVAL_REC            0x02cf02c3u /* BKID_APP_setting_interval_rec: 0=ON, 1=OFF (1 B) */
#define G4BACKUP_BKID_EMPHASIS_DUR_REC        0x02cf031eu /* BKID_APP_setting_emphasis_dur_rec: 0=ON, 1=OFF (1 B) */
#define G4BACKUP_BKID_DISPLAY_AF_AREA         0x02cf03ccu /* BKID_APP_setting_display_af_area: 0=OFF, 1=ON (1 B) */
#define G4BACKUP_BKID_GAMMA_DISP_ASSIST       0x02cf0480u /* BKID_APP_setting_gamma_disp_assist_display: 0=ON, 1=OFF (1 B) */
#define G4BACKUP_BKID_GAMMA_DISP_ASSIST_TYPE  0x02cf0481u /* BKID_APP_setting_gamma_disp_assist_type: 0..4 (1 B) */
#define G4BACKUP_BKID_BULB_TIMER              0x02cf102du /* BKID_APP_setting_bulb_timer: 0=ON, 1=OFF (1 B) */
#define G4BACKUP_BKID_FULL_TIME_DMF           0x02cf102fu /* BKID_APP_setting_full_time_dmf: 0=ON, 1=OFF (1 B) */
#define G4BACKUP_BKID_IEM_INSTALL_INVALID     0x02cf0b71u /* BKID_APP_is_invalid_display_iem_installation: 1=HIDE_NAG */
#define G4BACKUP_BKID_IEM_INSTALL_PHONE_INVALID 0x02cf0b8au /* BKID_APP_is_invalid_display_iem_installation_for_send_to_smartphone: 1=HIDE_NAG */
#define G4BACKUP_BKID_MYMENU_G1_SLOT0        0x02cf0c85u /* BKID_APP_mymenu_group1_setting_list0 (4B item_id) */
#define G4BACKUP_BKID_MYMENU_G1_SLOT1        0x02cf0c86u /* BKID_APP_mymenu_group1_setting_list1 (4B item_id) */
#define G4BACKUP_BKID_MYMENU_G1_SLOT2        0x02cf0c87u /* BKID_APP_mymenu_group1_setting_list2 (4B item_id) */
#define G4BACKUP_BKID_MYMENU_G1_SLOT3        0x02cf0c88u /* BKID_APP_mymenu_group1_setting_list3 (4B item_id) */
#define G4BACKUP_BKID_MYMENU_G1_SLOT4        0x02cf0c89u /* BKID_APP_mymenu_group1_setting_list4 (4B item_id) */
#define G4BACKUP_BKID_MYMENU_G1_SLOT5        0x02cf0c8au /* BKID_APP_mymenu_group1_setting_list5 (4B item_id) */
#define G4BACKUP_BKID_MYMENU_G1_SLOT6        0x02cf0c8bu /* BKID_APP_mymenu_group1_setting_list6 (4B item_id) */
#define G4BACKUP_BKID_DATE_TIME_SET_STATUS   0x02cf0b92u /* BKID_APP_date_time_set_status: 0=MANUALLY, 1=FORCIBLY, 2=NOT_SET, 3=UNKNOWN */
#define G4BACKUP_MYMENU_ITEM_SILENT_MODE     0x00000107u /* 静音模式 (0x0200a500) */
#define G4BACKUP_MYMENU_ITEM_SHUTTER_TYPE    0x0000010du /* 快门类型 (0x0200a96a: 自动/机械/电子快门) */
#define G4BACKUP_MYMENU_ITEM_EFCS            0x0000010fu /* 电子前帘快门 (0x0200886b) */
#define G4BACKUP_MYMENU_ITEM_RELEASE_WO_LENS 0x00000110u /* 无镜头释放快门 (0x02008398, 原生隐藏项解锁) */
#define G4BACKUP_MYMENU_ITEM_ANTI_FLICKER    0x00000114u /* 防闪烁拍摄 (0x0200a35b, 原生隐藏项解锁) */
#define G4BACKUP_MYMENU_ITEM_COKEE_LIRO      0x00000116u /* Cokee 克隆项: LIRO Creative Look (劫持 0x0116) */
#define G4BACKUP_MYMENU_ITEM_COKEE_HIPLUS    0x00000123u /* Cokee 克隆项: Hi+ Burst 11fps (劫持 0x0123) */
#define G4BACKUP_MYMENU_ITEM_SHUTTER_SPEED   0x0000015cu /* 快门速度 (0x0200a6dd) */
#define G4BACKUP_BKID_CREATIVE_LOOK_OPT_14       0x02cf0cd4u /* BKID_APP_creative_look_option_look14 (1B) */
#define G4BACKUP_BKID_CREATIVE_LOOK_OPT_15       0x02cf0cd6u /* BKID_APP_creative_look_option_look15 (1B) */
#define G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_14 0x02cf0fb1u /* BKID_APP_creative_look_option_look_still14 (1B) */
#define G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_15 0x02cf0fb3u /* BKID_APP_creative_look_option_look_still15 (1B) */
#define G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_14 0x02cf0fd1u /* BKID_APP_creative_look_option_look_movie14 (1B) */
#define G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_15 0x02cf0fd3u /* BKID_APP_creative_look_option_look_movie15 (1B) */
#define G4BACKUP_CREATIVE_LOOK_VAL_FL2           10u         /* FL2 内层枚举值 */
#define G4BACKUP_CREATIVE_LOOK_VAL_FL3           11u         /* FL3 内层枚举值 */
#define G4BACKUP_BKID_FN_MOVIE_SLOT7             0x02cf0456u /* BKID_APP_fn_menu_item_ids_for_movie7 (ZV-1M2 默认麦克风指向性 0x011a) */
#define G4BACKUP_BKID_FN_MOVIE_SLOT8             0x02cf0457u /* BKID_APP_fn_menu_item_ids_for_movie8 (ZV-1M2 默认 ND 0x016e) */
#define G4BACKUP_MENU_RUNTIME_ID_MIC_DIRECTIVITY 0x0000011au /* Microphone Directivity runtime menu_item_id */
#define G4BACKUP_MENU_BACKUP_ID_MIC_DIRECTIVITY  0x0000046du /* Microphone Directivity persistent backup_menu_id (map[0x11a]) */
#define G4BACKUP_MENU_RUNTIME_ID_ND_FILTER       0x0000016eu /* ND Filter runtime menu_item_id */
#define G4BACKUP_MENU_BACKUP_ID_ND_FILTER        0x000000feu /* ND Filter persistent backup_menu_id (map[0x16e]) */
#define G4BACKUP_MENU_RUNTIME_ID_NOT_SET         0x000004bfu /* Not Set runtime menu_item_id */
#define G4BACKUP_MENU_BACKUP_ID_NOT_SET          0x00000373u /* Not Set persistent backup_menu_id (map[0x4bf]) */

static inline int g4backup_is_unsupported_fn_runtime_id(uint32_t rt_id)
{
    return (rt_id == G4BACKUP_MENU_RUNTIME_ID_ND_FILTER ||
            rt_id == G4BACKUP_MENU_RUNTIME_ID_MIC_DIRECTIVITY) ? 1 : 0;
}

static inline int g4backup_is_unsupported_fn_backup_id(uint32_t bk_id)
{
    return (bk_id == G4BACKUP_MENU_BACKUP_ID_ND_FILTER ||
            bk_id == G4BACKUP_MENU_BACKUP_ID_MIC_DIRECTIVITY) ? 1 : 0;
}
#define G4BACKUP_APPFW_OFF_MENU_ID_MAP           0x02f2363cu /* uint32_t[2056]: runtime_menu_id -> backup_menu_id */
#define G4BACKUP_APPFW_MENU_ID_COUNT             2056u
#define G4BACKUP_APPFW_MENU_ID_INVALID           0x00000807u
#define G4BACKUP_APPFW_OFF_MENU_ID_BKIDS         0x02f25784u /* uint32_t[160]: 需 backup_id <-> runtime_id 转换的 BKID 集 */
#define G4BACKUP_APPFW_MENU_ID_BKID_COUNT        160u
#define G4BACKUP_APPFW_OFF_SAVE_TABLE            0x03473e80u /* 2886 x 20B 静态备份描述表 (含 98 个有符号 1/2/3B 条目) */
#define G4BACKUP_APPFW_SAVE_TABLE_COUNT          2886u
#define G4BACKUP_BKID_MPR_EXT_RTM             0x02f90014u /* xavcsMovieMeta::Init: 1B, 0=标准RTM(0x1200/0x1400), 1=扩展(+0x7800) */
#define G4BACKUP_BKID_MPR_RESUME_TBL_A        0x02f90016u /* capidtbl 恢复缓存表，不落盘 */
#define G4BACKUP_BKID_MPR_RESUME_REQ          0x02f90017u /* capidtbl 恢复请求标志，不落盘 */
#define G4BACKUP_BKID_MPR_RESUME_INFO         0x02f90019u /* capidtbl 32KB 恢复缓存，不落盘 */
#define G4BACKUP_BKID_MPR_DCF_FOLDER_NO_A     0x02f9001au /* DcfNamer 文件夹号表 A (2B uint16_t) */
#define G4BACKUP_BKID_MPR_DCF_FOLDER_NO_B     0x02f9001bu /* DcfNamer 录制文件夹号 B (2B uint16_t) */
#define G4BACKUP_BKID_MPR_STILL_REMAIN_RSV    0x02f90025u /* StillRemain 预留块数 (4B uint32_t) */
#define G4BACKUP_FILE_MAGIC           0x354B4247u /* "GBK5" */
#define G4BACKUP_FILE_VERSION       1u
#define G4BACKUP_MAX_VAL_SIZE       4096u
#define G4BACKUP_SCHEMA_INIT_CAP    4096u
#define G4BACKUP_KV_INIT_CAP        256u
#define G4BACKUP_SAVE_OVERLAY_MIN_N 2000u

#ifdef STATE_DIR
#define G4BACKUP_DEFAULT_STORE_PATH STATE_DIR "/g5_backup.kv"
#else
#define G4BACKUP_DEFAULT_STORE_PATH "/setting/astra/g5_backup.kv"
#endif

/* ========================================================================= */
/* 2. 数据结构与原始 libbackup.so 函数指针                                    */
/* ========================================================================= */

typedef int (*g4backup_nread_multi_fn_t)(const uint32_t *ids, void *const *bufs, const uint32_t *sizes);
typedef int (*g4backup_nread_fn_t)(uint32_t id, void *buf, uint32_t size);
typedef int (*g4backup_read_fn_t)(uint32_t id, void *buf);
typedef int (*g4backup_read_4byte_fn_t)(uint32_t id, void *buf);
typedef int (*g4backup_get_datasize_fn_t)(uint32_t id);
typedef int (*g4backup_nread_attr_fn_t)(uint32_t attr, uint32_t id, void *buf, uint32_t size);
typedef int (*g4backup_read_rst_attr_fn_t)(uint32_t id, void *buf);
typedef int (*g4backup_write_fn_t)(uint32_t subsys, uint32_t id, const void *data);
typedef int (*g4backup_write_vsize_fn_t)(uint32_t subsys, uint32_t id, const void *data, uint32_t size);
typedef int (*g4backup_write_attr_fn_t)(uint32_t attr, uint32_t subsys, uint32_t id, const void *data);
typedef int (*g4backup_sync_subsys_fn_t)(uint32_t subsys);
typedef int (*g4backup_sync_all_fn_t)(void);
typedef int (*g4backup_reset_subsys_fn_t)(uint32_t subsys, uint32_t arg1);
typedef int (*g4backup_reset_all_fn_t)(uint32_t arg0);

typedef struct {
    uint32_t attr;
    uint32_t id;
    uint16_t size;
    uint16_t cap;
    uint8_t  inline_val[16];
    uint8_t *heap_val;
} g4backup_kv_entry_t;

typedef struct {
    uint32_t id;
    uint16_t size;
} g4backup_schema_entry_t;

typedef struct {
    uint32_t id;
    void    *buf;
    uint32_t size;
} g4backup_pending_item_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    uint32_t crc32;
} g4backup_file_hdr_t;

typedef struct {
    uint32_t attr;
    uint32_t id;
    uint16_t size;
    uint16_t reserved;
} g4backup_rec_hdr_t;

typedef struct {
    uint32_t btype;
    uint32_t bkid;
    uint16_t mr;
    uint16_t size;
    uint32_t buf1;
    uint32_t buf2;
} g4backup_appfw_save_ent_t;

typedef void (*g4backup_got_hook_cb_t)(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label);

static pthread_mutex_t          g4backup_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t          g4backup_io_lock = PTHREAD_MUTEX_INITIALIZER;
static char                     g4backup_store_path[256] = G4BACKUP_DEFAULT_STORE_PATH;
static int                      g4backup_loaded = 0;
static int                      g4backup_store_present_at_boot = 0;
static int                      g4backup_dirty = 0;
static uint64_t                 g4backup_dirty_gen = 0u;
/* Protected by g4backup_lock. A failed commit still needs a synchronous retry
 * even when the caller repeats the same value already present in RAM. */
static uint64_t                 g4backup_pending_pref_gen = 0u;

static g4backup_kv_entry_t     *g4backup_kv = NULL;
static size_t                   g4backup_kv_count = 0u;
static size_t                   g4backup_kv_cap = 0u;

static g4backup_schema_entry_t *g4backup_schema = NULL;
static size_t                   g4backup_schema_count = 0u;
static size_t                   g4backup_schema_cap = 0u;

static g4backup_pending_item_t *g4backup_pending_save = NULL;
static size_t                   g4backup_pending_save_count = 0u;
static int                      g4backup_pending_save_active = 0;
static uintptr_t                g4backup_pending_range_lo = 0u;
static uintptr_t                g4backup_pending_range_hi = 0u;
static const uint32_t          *g4backup_menu_id_map_ptr = NULL;
static size_t                   g4backup_menu_id_map_cnt = 0u;
static const uint32_t          *g4backup_menu_id_bkids_ptr = NULL;
static size_t                   g4backup_menu_id_bkids_cnt = 0u;
static const g4backup_appfw_save_ent_t *g4backup_save_tbl_ptr = NULL;
static size_t                   g4backup_save_tbl_cnt = 0u;

static pthread_cond_t           g4backup_flush_cv = PTHREAD_COND_INITIALIZER;
static uint32_t                 g4backup_debounce_ms = 500u;
static uint32_t                 g4backup_max_defer_ms = 2000u;
static uint64_t                 g4backup_first_dirty_mono_ms = 0u;
static uint64_t                 g4backup_last_write_mono_ms = 0u;
static int                      g4backup_flush_thread_started = 0;
static int                      g4backup_flush_thread_stop = 0;
static pthread_t                g4backup_flush_thread;
static volatile uint32_t        g4backup_flush_count = 0u;

static g4backup_got_hook_cb_t   g4backup_custom_got_hook_cb = NULL;
static uint32_t                 g4backup_nread_multi_calls = 0u;
static uint32_t                 g4backup_read_log_calls    = 0u;
static uint32_t                 g4backup_write_log_calls   = 0u;
static uint32_t                 g4backup_mpr_02f9_log_calls = 0u;

static g4backup_nread_multi_fn_t  g4backup_orig_nread_multi  = NULL;
static g4backup_nread_fn_t        g4backup_orig_nread        = NULL;
static g4backup_read_fn_t         g4backup_orig_read         = NULL;
static g4backup_read_4byte_fn_t   g4backup_orig_read_4byte   = NULL;
static g4backup_get_datasize_fn_t g4backup_orig_get_datasize = NULL;
static g4backup_nread_attr_fn_t   g4backup_orig_nread_attr   = NULL;
static g4backup_read_rst_attr_fn_t g4backup_orig_read_rst_attr = NULL;
static g4backup_write_fn_t        g4backup_orig_write        = NULL;
static g4backup_write_vsize_fn_t  g4backup_orig_write_vsize  = NULL;
static g4backup_write_attr_fn_t   g4backup_orig_write_attr   = NULL;
static g4backup_sync_subsys_fn_t  g4backup_orig_sync_subsys  = NULL;
static g4backup_sync_all_fn_t     g4backup_orig_sync_all     = NULL;
static g4backup_reset_subsys_fn_t g4backup_orig_reset_subsys = NULL;
static g4backup_reset_all_fn_t    g4backup_orig_reset_all    = NULL;

/* ========================================================================= */
/* 3. 基础辅助函数与 CRC32 / KV 管理                                          */
/* ========================================================================= */

static inline int g4backup_is_g5_id(uint32_t id)
{
    uint32_t subsys = (id >> 16);
    return (subsys == G4BACKUP_SUBSYS_G5 || subsys == G4BACKUP_SUBSYS_G5_MPR);
}

static inline int g4backup_is_g5_subsys(uint32_t subsys)
{
    return (subsys == G4BACKUP_SUBSYS_G5 || subsys == G4BACKUP_SUBSYS_G5_MPR);
}

/* ZV-1M2 still/movie/playback assignments, Fn custom slots (0x0443..0x045a, 0x12e6..0x12f1), MyDial (0x045d..0x0468), MyMenu (0x0c84..0x0cad), dial setup & separate movie dials. */
#define G4BACKUP_BKID_WIFI_BAND 0x02cf03feu /* BKID_APP_setting_wi_fi_frequency_band */
static inline int g4backup_is_fn_slot_bkid(uint32_t id)
{
    return (id >= 0x02cf0443u && id <= 0x02cf045au) ||
           (id >= 0x02cf12e6u && id <= 0x02cf12f1u);
}

static inline int g4backup_is_key_assignment(uint32_t id)
{
    return (id >= 0x02cf0404u && id <= 0x02cf045bu) ||
           (id >= 0x02cf045du && id <= 0x02cf0469u) ||
           (id >= 0x02cf0c84u && id <= 0x02cf0cadu) ||
           (id >= 0x02cf12e6u && id <= 0x02cf12f1u) ||
           id == 0x02cf0e23u || id == 0x02cf0e24u ||
           id == 0x02cf100du || id == 0x02cf100eu || id == 0x02cf1242u;
}

static inline void g4backup_set_menu_id_tables_for_test(
    const uint32_t *map_rt2bk,
    size_t map_cnt,
    const uint32_t *bkids,
    size_t bkid_cnt,
    const g4backup_appfw_save_ent_t *save_tbl,
    size_t save_cnt)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_menu_id_map_ptr   = map_rt2bk;
    g4backup_menu_id_map_cnt   = map_rt2bk ? map_cnt : 0u;
    g4backup_menu_id_bkids_ptr = bkids;
    g4backup_menu_id_bkids_cnt = bkids ? bkid_cnt : 0u;
    g4backup_save_tbl_ptr      = save_tbl;
    g4backup_save_tbl_cnt      = save_tbl ? save_cnt : 0u;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline int g4backup_is_menu_id_bkid_locked(uint32_t id)
{
    if (g4backup_menu_id_bkids_ptr != NULL && g4backup_menu_id_bkids_cnt > 0u) {
        for (size_t i = 0u; i < g4backup_menu_id_bkids_cnt; i++) {
            if (g4backup_menu_id_bkids_ptr[i] == id) {
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

static inline int g4backup_backup_to_runtime_menu_id_locked(uint32_t backup_id, uint32_t *out_runtime_id)
{
    if (g4backup_menu_id_map_ptr == NULL || g4backup_menu_id_map_cnt == 0u || out_runtime_id == NULL) {
        return 0;
    }
    for (size_t rt = 0u; rt < g4backup_menu_id_map_cnt; rt++) {
        if (g4backup_menu_id_map_ptr[rt] == backup_id) {
            if (rt == (size_t)G4BACKUP_APPFW_MENU_ID_INVALID) {
                return 0;
            }
            *out_runtime_id = (uint32_t)rt;
            return 1;
        }
    }
    return 0;
}

static inline uint32_t g4backup_signed_small_size_locked(uint32_t id)
{
    if (g4backup_save_tbl_ptr == NULL || g4backup_save_tbl_cnt == 0u) {
        return 0u;
    }
    for (size_t i = 0u; i < g4backup_save_tbl_cnt; i++) {
        if (g4backup_save_tbl_ptr[i].bkid == id) {
            if (g4backup_save_tbl_ptr[i].btype == 0u &&
                g4backup_save_tbl_ptr[i].size >= 1u &&
                g4backup_save_tbl_ptr[i].size <= 3u) {
                return (uint32_t)g4backup_save_tbl_ptr[i].size;
            }
            return 0u;
        }
    }
    return 0u;
}

static inline uint32_t g4backup_sign_extend_le(const uint8_t *src, uint32_t nbytes)
{
    uint32_t v = 0u;
    if (nbytes >= 1u) v |= (uint32_t)src[0];
    if (nbytes >= 2u) v |= ((uint32_t)src[1] << 8);
    if (nbytes >= 3u) v |= ((uint32_t)src[2] << 16);
    if (nbytes == 1u && (v & 0x80u) != 0u)       v |= 0xffffff00u;
    else if (nbytes == 2u && (v & 0x8000u) != 0u) v |= 0xffff0000u;
    else if (nbytes == 3u && (v & 0x800000u) != 0u) v |= 0xff000000u;
    return v;
}

static inline int g4backup_is_durable_preference(uint32_t id)
{
    return g4backup_is_key_assignment(id) || id == G4BACKUP_BKID_WIFI_BAND;
}

static inline int g4backup_is_mpr_ephemeral_blob_id(uint32_t id)
{
    return (id == G4BACKUP_BKID_MPR_RESUME_TBL_A ||
            id == G4BACKUP_BKID_MPR_RESUME_REQ   ||
            id == G4BACKUP_BKID_MPR_RESUME_INFO);
}

static inline int g4backup_get_mpr_fixed_default(uint32_t id, uint16_t *out_sz, uint8_t out_val[4])
{
    uint16_t sz = 0u;
    switch (id) {
    case G4BACKUP_BKID_MPR_EXT_RTM:
        sz = 1u;
        break;
    case G4BACKUP_BKID_MPR_DCF_FOLDER_NO_A:
    case G4BACKUP_BKID_MPR_DCF_FOLDER_NO_B:
        sz = 2u;
        break;
    case G4BACKUP_BKID_MPR_STILL_REMAIN_RSV:
        sz = 4u;
        break;
    default:
        return 0;
    }
    if (out_sz != NULL) {
        *out_sz = sz;
    }
    if (out_val != NULL) {
        memset(out_val, 0, 4u);
    }
    return 1;
}

static inline uint32_t g4backup_crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static inline const uint8_t *g4backup_entry_data_const(const g4backup_kv_entry_t *e)
{
    return (e->heap_val != NULL) ? e->heap_val : e->inline_val;
}

static inline uint8_t *g4backup_entry_data(g4backup_kv_entry_t *e)
{
    return (e->heap_val != NULL) ? e->heap_val : e->inline_val;
}

static inline int g4backup_native_byte(uint32_t id)
{
    /* General, still and movie ISO max/min. Even IDs are separate MR keys. */
    if (id >= 0x02cf0b61u && id <= 0x02cf0b6bu && (id & 1u)) return 1;
    return id == G4BACKUP_BKID_WIFI_BAND || id == G4BACKUP_BKID_MENU_SHUTTER_TYPE ||
           id == G4BACKUP_BKID_MENU_FRONT_E_SHUTTER_MODE || id == G4BACKUP_BKID_MENU_SILENT_SHUTTER_MODE ||
           id == G4BACKUP_BKID_INTERVAL_REC || id == G4BACKUP_BKID_EMPHASIS_DUR_REC ||
           id == G4BACKUP_BKID_DISPLAY_AF_AREA || id == G4BACKUP_BKID_GAMMA_DISP_ASSIST ||
           id == G4BACKUP_BKID_GAMMA_DISP_ASSIST_TYPE || id == G4BACKUP_BKID_BULB_TIMER ||
           id == G4BACKUP_BKID_FULL_TIME_DMF;
}

static inline void g4backup_schema_record_locked(uint32_t id, uint32_t size)
{
    if (!g4backup_is_g5_id(id) || size == 0u || size > G4BACKUP_MAX_VAL_SIZE) {
        return;
    }
    uint16_t sz16 = g4backup_native_byte(id) ? 1u : (uint16_t)size;
    for (size_t i = 0u; i < g4backup_schema_count; i++) {
        if (g4backup_schema[i].id == id) {
            g4backup_schema[i].size = sz16;
            return;
        }
    }
    if (g4backup_schema_count == g4backup_schema_cap) {
        size_t new_cap = (g4backup_schema_cap == 0u) ? G4BACKUP_SCHEMA_INIT_CAP : (g4backup_schema_cap * 2u);
        g4backup_schema_entry_t *nb = (g4backup_schema_entry_t *)realloc(
            g4backup_schema, new_cap * sizeof(g4backup_schema_entry_t));
        if (!nb) {
            return;
        }
        g4backup_schema = nb;
        g4backup_schema_cap = new_cap;
    }
    g4backup_schema[g4backup_schema_count].id   = id;
    g4backup_schema[g4backup_schema_count].size = sz16;
    g4backup_schema_count++;
}

static inline uint16_t g4backup_schema_lookup_locked(uint32_t id)
{
    /* Native BKID is a byte, including before the first schema scan. */
    if (g4backup_native_byte(id)) return 1u;
    for (size_t i = 0u; i < g4backup_schema_count; i++) {
        if (g4backup_schema[i].id == id) {
            return g4backup_schema[i].size;
        }
    }
    for (size_t i = 0u; i < g4backup_kv_count; i++) {
        if (g4backup_kv[i].id == id && g4backup_kv[i].size > 0u) {
            return g4backup_kv[i].size;
        }
    }
    uint16_t msz = 0u;
    if (g4backup_get_mpr_fixed_default(id, &msz, NULL)) {
        return msz;
    }
    return 4u; /* 未在开机全表出现过的键安全回退 4 字节 */
}

static inline g4backup_kv_entry_t *g4backup_kv_find_locked(uint32_t attr, uint32_t id)
{
    for (size_t i = 0u; i < g4backup_kv_count; i++) {
        if (g4backup_kv[i].attr == attr && g4backup_kv[i].id == id) {
            return &g4backup_kv[i];
        }
    }
    return NULL;
}

static int g4backup_enable_hist_default = 1;
static int g4backup_enable_hdmi_clean_default = 0;
static int g4backup_enable_hide_iem_nag_default = 1;
static int g4backup_enable_cokee_mymenu_default = 1;
static int g4backup_enable_cokee_mymenu_slots_default = 0; /* Tab0 Cokee 融合已接管；旧 group1 虚拟页会多出冗余自定义菜单 */
static int g4backup_enable_oobe_fresh_default = 0;
static int g4backup_enable_emph_rec_default = 1;
static int g4backup_enable_disp_af_area_default = 1;

static inline void g4backup_put_le32(uint8_t out_val[4], uint32_t v)
{
    out_val[0] = (uint8_t)(v & 0xffu);
    out_val[1] = (uint8_t)((v >> 8) & 0xffu);
    out_val[2] = (uint8_t)((v >> 16) & 0xffu);
    out_val[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline int g4backup_get_virtual_default_locked(uint32_t id, uint8_t out_val[4], uint16_t *out_sz)
{
    if (g4backup_kv_find_locked(0u, id) != NULL) {
        return 0;
    }
    if (id == G4BACKUP_BKID_RELEASE_WO_LENS) {
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 0u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (id == G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST) {
        /* 开放设置菜单中的“NTSC/PAL 选择器”开关 (NTSC_TO_PAL_ON=1)；实值键 0x010704fd 透传四代 libbackup */
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 1u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (g4backup_enable_hist_default != 0 && id == G4BACKUP_BKID_VALID_DISP_HISTOGRAM) {
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 0u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (g4backup_enable_hdmi_clean_default != 0 && id == G4BACKUP_BKID_HDMI_INFO_DISPLAY) {
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 0u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (g4backup_enable_emph_rec_default != 0 && id == G4BACKUP_BKID_EMPHASIS_DUR_REC) {
        /* 录像中强调显示 (红框) 默认开启 (0=ON)，用户在菜单设为关 (1) 后落盘优先 */
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 0u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (g4backup_enable_disp_af_area_default != 0 && id == G4BACKUP_BKID_DISPLAY_AF_AREA) {
        /* 回放显示对焦框默认开启 (1=ON)，用户在回放菜单设为关 (0) 后落盘优先 */
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 1u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (g4backup_enable_hide_iem_nag_default != 0 &&
        (id == G4BACKUP_BKID_IEM_INSTALL_INVALID || id == G4BACKUP_BKID_IEM_INSTALL_PHONE_INVALID)) {
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 1u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (g4backup_enable_oobe_fresh_default != 0 &&
        g4backup_store_present_at_boot == 0 &&
        id == G4BACKUP_BKID_DATE_TIME_SET_STATUS) {
        /* 无 g5_backup.kv 时置 DATE_TIME_NOT_SET(2)，触发 scr0039_boot_controller 进入五代 OOBE；
         * OOBE 完成后 appFw 写入 0x02cf0b92 到 KV，本虚拟默认值自动让位。 */
        if (out_val) { memset(out_val, 0, 4u); out_val[0] = 2u; }
        if (out_sz)  *out_sz = 1u;
        return 1;
    }
    if (id == G4BACKUP_BKID_FN_MOVIE_SLOT7 || id == G4BACKUP_BKID_FN_MOVIE_SLOT8) {
        /* ZV-1M2 视频 Fn 第 7/8 槽出厂默认 0x011a (麦克风指向性) / 0x016e (ND 滤镜) 在 ZV-E10 上无硬件，默认覆写为 Not Set (backup=0x0373 / runtime=0x04bf) */
        if (out_val) g4backup_put_le32(out_val, G4BACKUP_MENU_BACKUP_ID_NOT_SET);
        if (out_sz)  *out_sz = 4u;
        return 1;
    }
    if (g4backup_enable_cokee_mymenu_default != 0) {
        if (g4backup_enable_cokee_mymenu_slots_default != 0) {
            uint32_t item_id = 0u;
            if (id == G4BACKUP_BKID_MYMENU_G1_SLOT0)      item_id = G4BACKUP_MYMENU_ITEM_SILENT_MODE;
            else if (id == G4BACKUP_BKID_MYMENU_G1_SLOT1) item_id = G4BACKUP_MYMENU_ITEM_SHUTTER_TYPE;
            else if (id == G4BACKUP_BKID_MYMENU_G1_SLOT2) item_id = G4BACKUP_MYMENU_ITEM_EFCS;
            else if (id == G4BACKUP_BKID_MYMENU_G1_SLOT3) item_id = G4BACKUP_MYMENU_ITEM_RELEASE_WO_LENS;
            else if (id == G4BACKUP_BKID_MYMENU_G1_SLOT4) item_id = G4BACKUP_MYMENU_ITEM_ANTI_FLICKER;
            else if (id == G4BACKUP_BKID_MYMENU_G1_SLOT5) item_id = G4BACKUP_MYMENU_ITEM_COKEE_LIRO;
            else if (id == G4BACKUP_BKID_MYMENU_G1_SLOT6) item_id = G4BACKUP_MYMENU_ITEM_COKEE_HIPLUS;
            if (item_id != 0u) {
                if (out_val) g4backup_put_le32(out_val, item_id);
                if (out_sz)  *out_sz = 4u;
                return 1;
            }
        }
        if (id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_14 ||
            id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_14 ||
            id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_14) {
            if (out_val) { memset(out_val, 0, 4u); out_val[0] = (uint8_t)G4BACKUP_CREATIVE_LOOK_VAL_FL2; }
            if (out_sz)  *out_sz = 1u;
            return 1;
        }
        if (id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_15 ||
            id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_15 ||
            id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_15) {
            if (out_val) { memset(out_val, 0, 4u); out_val[0] = (uint8_t)G4BACKUP_CREATIVE_LOOK_VAL_FL3; }
            if (out_sz)  *out_sz = 1u;
            return 1;
        }
    }
    return 0;
}

static inline int g4backup_upgrade_legacy_fl23_zero_byte(uint32_t id, uint8_t *val)
{
    if (g4backup_enable_cokee_mymenu_default == 0 || val == NULL || *val != 0u) {
        return 0;
    }
    if (id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_14 ||
        id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_14 ||
        id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_14) {
        *val = (uint8_t)G4BACKUP_CREATIVE_LOOK_VAL_FL2;
        return 1;
    }
    if (id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_15 ||
        id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_15 ||
        id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_15) {
        *val = (uint8_t)G4BACKUP_CREATIVE_LOOK_VAL_FL3;
        return 1;
    }
    return 0;
}

static inline int g4backup_get_virtual_default_byte_locked(uint32_t id, uint8_t *out_val)
{
    uint8_t buf[4] = {0, 0, 0, 0};
    uint16_t sz = 0u;
    if (!g4backup_get_virtual_default_locked(id, buf, &sz)) {
        return 0;
    }
    if (out_val) {
        *out_val = buf[0];
    }
    return 1;
}

static inline int g4backup_is_default_zero_bkid_locked(uint32_t id)
{
    return g4backup_get_virtual_default_locked(id, NULL, NULL);
}

static inline void g4backup_set_disp_histogram_default(int enable)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_enable_hist_default = enable ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_hdmi_clean_default(int enable)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_enable_hdmi_clean_default = enable ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_hide_iem_nag_default(int enable)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_enable_hide_iem_nag_default = enable ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_cokee_mymenu_default(int enable)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_enable_cokee_mymenu_default = enable ? 1 : 0;
    g4backup_enable_cokee_mymenu_slots_default = enable ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_oobe_fresh_default(int enable)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_enable_oobe_fresh_default = enable ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_emph_rec_default(int enable)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_enable_emph_rec_default = enable ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_disp_af_area_default(int enable)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_enable_disp_af_area_default = enable ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline int g4backup_load_locked(void);

static inline int g4backup_has_persisted_key(uint32_t id)
{
    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    int found = (g4backup_kv_find_locked(0u, id) != NULL) ? 1 : 0;
    pthread_mutex_unlock(&g4backup_lock);
    return found;
}

/* 非阻塞检查持久化 KV 是否包含指定 BKID (attr=0)；锁忙或未加载时保守返回 1 */
static inline int g4backup_has_persisted_key_trylock(uint32_t id)
{
    if (pthread_mutex_trylock(&g4backup_lock) != 0) {
        return 1;
    }
    int found = 1;
    if (g4backup_loaded) {
        found = (g4backup_kv_find_locked(0u, id) != NULL) ? 1 : 0;
    }
    pthread_mutex_unlock(&g4backup_lock);
    return found;
}

static inline int g4backup_kv_upsert_locked(uint32_t attr, uint32_t id, uint16_t size, const void *data)
{
    if (data == NULL || size == 0u || size > G4BACKUP_MAX_VAL_SIZE) {
        return -1;
    }
    /* Old snapshots stored the little-endian UI word. Consume the whole
     * record in the loader but retain only the native byte for Backup_read. */
    if (g4backup_native_byte(id)) size = 1u;

    g4backup_kv_entry_t *e = g4backup_kv_find_locked(attr, id);
    if (e != NULL) {
        if (e->size == size && memcmp(g4backup_entry_data_const(e), data, size) == 0) {
            return 0; /* 值未变化，避免无效写盘 */
        }
        if (size <= sizeof(e->inline_val)) {
            if (e->heap_val != NULL) {
                free(e->heap_val);
                e->heap_val = NULL;
                e->cap = (uint16_t)sizeof(e->inline_val);
            }
            memcpy(e->inline_val, data, size);
        } else {
            if (e->heap_val == NULL || size > e->cap) {
                uint8_t *nb = (uint8_t *)realloc(e->heap_val, size);
                if (!nb) {
                    return -1;
                }
                e->heap_val = nb;
                e->cap = size;
            }
            memcpy(e->heap_val, data, size);
        }
        e->size = size;
        g4backup_dirty = 1;
        g4backup_dirty_gen++;
        return 0;
    }

    if (g4backup_kv_count == g4backup_kv_cap) {
        size_t new_cap = (g4backup_kv_cap == 0u) ? G4BACKUP_KV_INIT_CAP : (g4backup_kv_cap * 2u);
        g4backup_kv_entry_t *nb = (g4backup_kv_entry_t *)realloc(
            g4backup_kv, new_cap * sizeof(g4backup_kv_entry_t));
        if (!nb) {
            return -1;
        }
        g4backup_kv = nb;
        g4backup_kv_cap = new_cap;
    }

    g4backup_kv_entry_t *ne = &g4backup_kv[g4backup_kv_count];
    memset(ne, 0, sizeof(*ne));
    ne->attr = attr;
    ne->id   = id;
    ne->size = size;
    if (size <= sizeof(ne->inline_val)) {
        ne->cap = (uint16_t)sizeof(ne->inline_val);
        memcpy(ne->inline_val, data, size);
    } else {
        ne->heap_val = (uint8_t *)malloc(size);
        if (!ne->heap_val) {
            return -1;
        }
        ne->cap = size;
        memcpy(ne->heap_val, data, size);
    }
    g4backup_kv_count++;
    g4backup_dirty = 1;
    g4backup_dirty_gen++;
    return 0;
}

static inline void g4backup_kv_clear_locked(void)
{
    for (size_t i = 0u; i < g4backup_kv_count; i++) {
        if (g4backup_kv[i].heap_val != NULL) {
            free(g4backup_kv[i].heap_val);
            g4backup_kv[i].heap_val = NULL;
        }
    }
    g4backup_kv_count = 0u;
    g4backup_dirty = 0;
    g4backup_pending_pref_gen = 0u;
}

static inline void g4backup_clear_pending_save_locked(void)
{
    if (g4backup_pending_save != NULL) {
        free(g4backup_pending_save);
        g4backup_pending_save = NULL;
    }
    g4backup_pending_save_count = 0u;
    g4backup_pending_save_active = 0;
}

static inline int g4backup_write_all_fd(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t w = write(fd, p + done, len - done);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (w == 0) {
            return -1;
        }
        done += (size_t)w;
    }
    return 0;
}

static inline int g4backup_read_all_fd(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t r = read(fd, p + done, len - done);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (r == 0) {
            return -1;
        }
        done += (size_t)r;
    }
    return 0;
}

static inline void g4backup_ensure_parent_dir(const char *path)
{
    char dir[256];
    size_t len = strlen(path);
    if (len >= sizeof(dir)) {
        return;
    }
    memcpy(dir, path, len + 1u);
    char *slash = strrchr(dir, '/');
    if (slash != NULL && slash != dir) {
        *slash = '\0';
#ifdef _WIN32
        (void)mkdir(dir);
#else
        (void)mkdir(dir, 0755);
#endif
    }
}

/* ========================================================================= */
/* 4. 持久化存储加载与原子写回                                                */
/* ========================================================================= */

static inline uint64_t g4backup_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static inline void g4backup_set_debounce_ms(uint32_t ms)
{
    if (ms > 5000u) ms = 5000u;
    pthread_mutex_lock(&g4backup_lock);
    g4backup_debounce_ms = ms;
    g4backup_max_defer_ms = (ms == 0u) ? 0u : ((ms * 4u > 2000u) ? (ms * 4u) : 2000u);
    pthread_cond_signal(&g4backup_flush_cv);
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_pending_save_range(uintptr_t lo, uintptr_t hi)
{
    pthread_mutex_lock(&g4backup_lock);
    g4backup_pending_range_lo = lo;
    g4backup_pending_range_hi = hi;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_set_store_path(const char *path)
{
    pthread_mutex_lock(&g4backup_lock);
    if (path != NULL && path[0] != '\0' && strlen(path) < sizeof(g4backup_store_path)) {
        strcpy(g4backup_store_path, path);
    }
    g4backup_clear_pending_save_locked();
    g4backup_kv_clear_locked();
    g4backup_loaded = 0;
    g4backup_store_present_at_boot = 0;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline void g4backup_reset_all_state_for_test(void)
{
    pthread_mutex_lock(&g4backup_lock);
    if (g4backup_flush_thread_started) {
        pthread_t th = g4backup_flush_thread;
        g4backup_flush_thread_stop = 1;
        pthread_cond_broadcast(&g4backup_flush_cv);
        pthread_mutex_unlock(&g4backup_lock);
        (void)pthread_join(th, NULL);
        pthread_mutex_lock(&g4backup_lock);
        g4backup_flush_thread_started = 0;
        g4backup_flush_thread_stop = 0;
    }
    g4backup_clear_pending_save_locked();
    g4backup_kv_clear_locked();
    if (g4backup_kv != NULL) {
        free(g4backup_kv);
        g4backup_kv = NULL;
        g4backup_kv_cap = 0u;
    }
    if (g4backup_schema != NULL) {
        free(g4backup_schema);
        g4backup_schema = NULL;
        g4backup_schema_cap = 0u;
    }
    g4backup_schema_count = 0u;
    g4backup_loaded = 0;
    g4backup_store_present_at_boot = 0;
    g4backup_dirty = 0;
    g4backup_enable_hist_default = 1;
    g4backup_enable_hdmi_clean_default = 0;
    g4backup_enable_hide_iem_nag_default = 1;
    g4backup_enable_cokee_mymenu_default = 1;
    g4backup_enable_cokee_mymenu_slots_default = 0;
    g4backup_enable_oobe_fresh_default = 0;
    g4backup_enable_emph_rec_default = 1;
    g4backup_enable_disp_af_area_default = 1;
    g4backup_debounce_ms = 500u;
    g4backup_max_defer_ms = 2000u;
    g4backup_first_dirty_mono_ms = 0u;
    g4backup_last_write_mono_ms = 0u;
    g4backup_flush_count = 0u;
    g4backup_pending_range_lo = 0u;
    g4backup_pending_range_hi = 0u;
    g4backup_nread_multi_calls = 0u;
    g4backup_read_log_calls = 0u;
    g4backup_write_log_calls = 0u;
    g4backup_mpr_02f9_log_calls = 0u;
    pthread_mutex_unlock(&g4backup_lock);
}

static inline int g4backup_load_locked(void)
{
    if (g4backup_loaded) {
        return 0;
    }
    g4backup_store_present_at_boot = 0;

    int open_flags = O_RDONLY;
#ifdef O_BINARY
    open_flags |= O_BINARY;
#endif
    int fd;
    do {
        fd = open(g4backup_store_path, open_flags);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int err = errno;
        if (err == ENOENT) {
            g4backup_loaded = 1;
            return 0; /* 首次开机文件不存在属正常状态 */
        }
        logf_("G4_BACKUP_WARN: 打开存储文件 '%s' 失败 (errno=%d)，保留可重试状态",
              g4backup_store_path, err);
        return -1;
    }
    g4backup_loaded = 1;

    g4backup_file_hdr_t hdr;
    if (g4backup_read_all_fd(fd, &hdr, sizeof(hdr)) != 0 ||
        hdr.magic != G4BACKUP_FILE_MAGIC ||
        hdr.version != G4BACKUP_FILE_VERSION ||
        hdr.count > 32768u) {
        logf_("G4_BACKUP_WARN: 存储文件 '%s' 头部无效/截断，安全回退至出厂默认值", g4backup_store_path);
        close(fd);
        return -1;
    }

    /* 计算剩余总载荷大小并整块读入以校验 CRC32 */
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(hdr)) {
        close(fd);
        return -1;
    }
    size_t body_sz = (size_t)st.st_size - sizeof(hdr);
    uint8_t *body = NULL;
    if (body_sz > 0u) {
        if (body_sz > 16u * 1024u * 1024u) {
            close(fd);
            return -1;
        }
        body = (uint8_t *)malloc(body_sz);
        if (!body) {
            close(fd);
            return -1;
        }
        if (g4backup_read_all_fd(fd, body, body_sz) != 0) {
            free(body);
            close(fd);
            return -1;
        }
    }
    close(fd);

    uint32_t calc_crc = g4backup_crc32_update(0u, body ? body : (const uint8_t *)"", body_sz);
    if (calc_crc != hdr.crc32) {
        logf_("G4_BACKUP_WARN: 存储文件 '%s' CRC32 校验失败 (got=0x%08x exp=0x%08x)，安全忽略",
              g4backup_store_path, calc_crc, hdr.crc32);
        free(body);
        return -1;
    }

    size_t off = 0u;
    for (uint32_t i = 0u; i < hdr.count; i++) {
        if (off + sizeof(g4backup_rec_hdr_t) > body_sz) {
            logf_("G4_BACKUP_WARN: 存储文件记录头越界，中止解析");
            g4backup_kv_clear_locked();
            free(body);
            return -1;
        }
        g4backup_rec_hdr_t rec;
        memcpy(&rec, body + off, sizeof(rec));
        off += sizeof(rec);
        if (rec.size == 0u || rec.size > G4BACKUP_MAX_VAL_SIZE || off + rec.size > body_sz) {
            logf_("G4_BACKUP_WARN: 存储文件记录体异常 (id=0x%08x sz=%u)，中止解析", rec.id, (unsigned)rec.size);
            g4backup_kv_clear_locked();
            free(body);
            return -1;
        }
        if (g4backup_kv_upsert_locked(rec.attr, rec.id, rec.size, body + off) != 0) {
            logf_("G4_BACKUP_WARN: 存储文件记录写入 KV 失败 (id=0x%08x sz=%u)，中止解析", rec.id, (unsigned)rec.size);
            g4backup_kv_clear_locked();
            free(body);
            return -1;
        }
        g4backup_schema_record_locked(rec.id, rec.size);
        off += rec.size;
    }
    if (off != body_sz) {
        logf_("G4_BACKUP_WARN: 存储文件尾部存在未解析字节 (off=%u != body_sz=%u)，安全丢弃",
              (unsigned)off, (unsigned)body_sz);
        g4backup_kv_clear_locked();
        free(body);
        return -1;
    }
    free(body);
    g4backup_store_present_at_boot = 1;
    g4backup_dirty = 0; /* 刚从磁盘加载的条目不标记为脏 */
    logf_("G4_BACKUP: 已从 '%s' 加载 %u 条持久化设置", g4backup_store_path, (unsigned)g4backup_kv_count);
    return 0;
}

/* 线程安全只读查询：启动首次加载时 KV 文件 (g5_backup.kv) 是否已存在于磁盘 */
static inline int g4backup_was_store_present_at_boot(void)
{
    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    int present = g4backup_store_present_at_boot;
    pthread_mutex_unlock(&g4backup_lock);
    return present;
}

/* =========================================================================
 * 五代首次无 g5_backup.kv 开机向导 (OOBE) 统一判定策略辅助函数
 * 供 appFwBoot_g4host.c 与宿主机 C 单元测试共享同一决策真值源
 * ========================================================================= */
#define G4OOBE_SCR_INVALID   0x3f6u
#define G4OOBE_SCR_BOOT_CTRL 0x2f0u
#define G4OOBE_SCR_SHOOTING  0x2ecu
#define G4OOBE_SCR_MENU_CTRL 0x2efu
#define G4OOBE_SCR_MENU_UI   0x27fu

typedef enum {
    G4OOBE_SCR0039_PASSTHROUGH = 0,
    G4OOBE_SCR0039_ALLOW_OOBE  = 1,
    G4OOBE_SCR0039_BYPASS      = 2
} g4oobe_scr0039_action_t;

static inline int g4backup_is_oobe_wizard_screen(uint32_t scr_id)
{
    if (scr_id == 0x10du || scr_id == 0x194u || scr_id == 0x1aau || scr_id == 0x1adu) {
        return 1;
    }
    /* 实测 OOBE(初次设定)屏: 0x2bd=语言选择 -> 0x2bc=使用 Creators' App 初始设置
     * (wbi_prev2.log: shutdown_factor=0x0a 时 PCM_OPEN 0x2bb->0x2bd->0x2bc)。
     * 0x2bb 是正常开机也经过的屏，不能算向导屏。 */
    if (scr_id == 0x2bcu || scr_id == 0x2bdu) {
        return 1;
    }
    return (scr_id > 0u && scr_id < 0x2b0u) ? 1 : 0;
}

static inline int g4backup_is_post_oobe_main_screen(uint32_t scr_id)
{
    return (scr_id == G4OOBE_SCR_BOOT_CTRL ||
            scr_id == G4OOBE_SCR_SHOOTING  ||
            scr_id == G4OOBE_SCR_MENU_CTRL ||
            scr_id == G4OOBE_SCR_MENU_UI   ||
            scr_id == 0x280u               ||
            scr_id == 0x281u) ? 1 : 0;
}

static inline g4oobe_scr0039_action_t g4backup_oobe_eval_scr0039(
    uint32_t next_scr,
    int boot_mode_is_normal,
    int boot_bypass_done,
    int allow_oobe)
{
    if (next_scr != G4OOBE_SCR_INVALID &&
        next_scr != G4OOBE_SCR_BOOT_CTRL &&
        g4backup_is_oobe_wizard_screen(next_scr)) {
        if (allow_oobe) {
            return G4OOBE_SCR0039_ALLOW_OOBE;
        }
        if (!boot_mode_is_normal && !boot_bypass_done) {
            return G4OOBE_SCR0039_BYPASS;
        }
    }
    return G4OOBE_SCR0039_PASSTHROUGH;
}

static inline void g4backup_oobe_eval_pcm_open(
    uint32_t cur_scr,
    uint32_t next_scr,
    uint32_t seq,
    int boot_mode_is_normal,
    int boot_mode_is_menu,
    int menu_boot_completed,
    int oobe_boot_phase_done,
    int allow_oobe,
    int *out_ui_ready,
    int *out_queue_menu_fallback,
    int *out_log_oobe)
{
    int is_wiz_next = g4backup_is_oobe_wizard_screen(next_scr);
    int is_wiz_cur  = g4backup_is_oobe_wizard_screen(cur_scr);
    int in_oobe_wiz = (allow_oobe && !oobe_boot_phase_done &&
                       (is_wiz_next || (next_scr == 0u && is_wiz_cur))) ? 1 : 0;

    if (out_log_oobe) {
        *out_log_oobe = (allow_oobe && !oobe_boot_phase_done && is_wiz_next) ? 1 : 0;
    }
    if (out_queue_menu_fallback) {
        int is_menu_target = (next_scr == G4OOBE_SCR_MENU_CTRL || next_scr == G4OOBE_SCR_MENU_UI);
        *out_queue_menu_fallback = (!is_menu_target && !allow_oobe &&
                                    boot_mode_is_menu && !menu_boot_completed &&
                                    is_wiz_next) ? 1 : 0;
    }
    if (out_ui_ready) {
        int ready = (next_scr == G4OOBE_SCR_MENU_UI || next_scr == 0x280u || next_scr == 0x281u ||
                     next_scr == G4OOBE_SCR_SHOOTING || next_scr == 0x1b3u ||
                     (boot_mode_is_normal && seq >= 2u) ||
                     in_oobe_wiz) ? 1 : 0;
        *out_ui_ready = ready;
    }
}

static inline int g4backup_oobe_should_inject_wizard_menu_key(int boot_mode_is_menu, int allow_oobe)
{
    if (allow_oobe) {
        return 0;
    }
    return boot_mode_is_menu ? 1 : 0;
}

/* 读取无镜头释放快门有效设置：KV 有用户值则尊重用户值，否则虚拟默认返回 0 (ENABLE) 且不写盘 */
static inline int g4backup_read_effective_release_wo_lens(uint8_t *out_val, int *out_from_kv)
{
    uint8_t val = 0u;
    int from_kv = 0;

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, G4BACKUP_BKID_RELEASE_WO_LENS);
    if (e != NULL && e->size > 0u) {
        val = g4backup_entry_data_const(e)[0];
        from_kv = 1;
    }
    pthread_mutex_unlock(&g4backup_lock);

    if (out_val != NULL) {
        *out_val = val;
    }
    if (out_from_kv != NULL) {
        *out_from_kv = from_kv;
    }
    return 0;
}

/* 读取 1 字节 BKID 的有效设置：KV 有用户值则返回用户值，否则返回调用者的默认值（不写盘） */
static inline int g4backup_read_effective_bkid_u8(uint32_t id, uint8_t *out_val, int *out_from_kv, uint8_t default_val)
{
    uint8_t val = default_val;
    int from_kv = 0;

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, id);
    if (e != NULL && e->size > 0u) {
        val = g4backup_entry_data_const(e)[0];
        from_kv = 1;
    }
    pthread_mutex_unlock(&g4backup_lock);

    if (out_val != NULL) {
        *out_val = val;
    }
    if (out_from_kv != NULL) {
        *out_from_kv = from_kv;
    }
    return 0;
}

static inline int g4backup_flush_if_dirty(void)
{
    pthread_mutex_lock(&g4backup_io_lock);
    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    if (!g4backup_dirty) {
        pthread_mutex_unlock(&g4backup_lock);
        pthread_mutex_unlock(&g4backup_io_lock);
        return 0;
    }

    size_t body_sz = 0u;
    for (size_t i = 0u; i < g4backup_kv_count; i++) {
        body_sz += sizeof(g4backup_rec_hdr_t) + g4backup_kv[i].size;
    }

    uint8_t *buf = (uint8_t *)malloc(sizeof(g4backup_file_hdr_t) + body_sz);
    if (!buf) {
        pthread_mutex_unlock(&g4backup_lock);
        pthread_mutex_unlock(&g4backup_io_lock);
        return -1;
    }

    size_t off = sizeof(g4backup_file_hdr_t);
    for (size_t i = 0u; i < g4backup_kv_count; i++) {
        g4backup_rec_hdr_t rh;
        rh.attr     = g4backup_kv[i].attr;
        rh.id       = g4backup_kv[i].id;
        rh.size     = g4backup_kv[i].size;
        rh.reserved = 0u;
        memcpy(buf + off, &rh, sizeof(rh));
        off += sizeof(rh);
        memcpy(buf + off, g4backup_entry_data_const(&g4backup_kv[i]), g4backup_kv[i].size);
        off += g4backup_kv[i].size;
    }

    g4backup_file_hdr_t hdr;
    hdr.magic   = G4BACKUP_FILE_MAGIC;
    hdr.version = G4BACKUP_FILE_VERSION;
    hdr.count   = (uint32_t)g4backup_kv_count;
    hdr.crc32   = g4backup_crc32_update(0u, buf + sizeof(hdr), body_sz);
    memcpy(buf, &hdr, sizeof(hdr));

    char store_path_copy[256];
    snprintf(store_path_copy, sizeof(store_path_copy), "%s", g4backup_store_path);
    uint64_t snap_gen = g4backup_dirty_gen;
    uint32_t saved_cnt = hdr.count;
    /* 锁内完成快照序列化后立即释放 g4backup_lock，避免 Flash 写盘/fsync 阻塞 KV 读写线程 */
    pthread_mutex_unlock(&g4backup_lock);

    g4backup_ensure_parent_dir(store_path_copy);

    char tmp_path[272];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", store_path_copy);

    int wflags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_BINARY
    wflags |= O_BINARY;
#endif
    int fd = open(tmp_path, wflags, 0644);
    if (fd < 0) {
        logf_("G4_BACKUP_WARN: 打开临时文件 '%s' 失败 errno=%d", tmp_path, errno);
        free(buf);
        pthread_mutex_unlock(&g4backup_io_lock);
        return -1;
    }
    int wrc = g4backup_write_all_fd(fd, buf, sizeof(hdr) + body_sz);
    free(buf);
    if (wrc != 0) {
        logf_("G4_BACKUP_WARN: 写入临时文件 '%s' 失败 errno=%d", tmp_path, errno);
        close(fd);
        (void)unlink(tmp_path);
        pthread_mutex_unlock(&g4backup_io_lock);
        return -1;
    }
#ifndef _WIN32
    if (fsync(fd) != 0) {
        logf_("G4_BACKUP_WARN: fsync('%s') 失败 errno=%d", tmp_path, errno);
        close(fd);
        (void)unlink(tmp_path);
        pthread_mutex_unlock(&g4backup_io_lock);
        return -1;
    }
#endif
    if (close(fd) != 0) {
        (void)unlink(tmp_path);
        pthread_mutex_unlock(&g4backup_io_lock);
        return -1;
    }

#ifdef _WIN32
    /* Windows MSVCRT rename() 不允许覆盖已存在目标，测试环境先移除旧文件；Linux/ARM 严格保持 POSIX 原子 rename() */
    (void)unlink(store_path_copy);
#endif
    if (rename(tmp_path, store_path_copy) != 0) {
        logf_("G4_BACKUP_WARN: rename('%s' -> '%s') 失败 errno=%d", tmp_path, store_path_copy, errno);
        (void)unlink(tmp_path);
        pthread_mutex_unlock(&g4backup_io_lock);
        return -1;
    }

#ifndef _WIN32
    /* Persist the renamed directory entry before acknowledging the snapshot. */
    char *sep = strrchr(store_path_copy, '/');
    if (sep && sep != store_path_copy) {
        *sep = 0;
        int parent_fd = open(store_path_copy, O_RDONLY | O_DIRECTORY);
        *sep = '/';
        if (parent_fd >= 0) {
            if (fsync(parent_fd) != 0) logf_("G4_BACKUP_WARN: parent fsync errno=%d", errno);
            close(parent_fd);
        } else {
            logf_("G4_BACKUP_WARN: parent open errno=%d", errno);
        }
    }
#endif
    pthread_mutex_lock(&g4backup_lock);
    if (g4backup_pending_pref_gen <= snap_gen) g4backup_pending_pref_gen = 0u;
    if (g4backup_dirty_gen == snap_gen) {
        g4backup_dirty = 0;
        g4backup_first_dirty_mono_ms = 0u;
    }
    pthread_mutex_unlock(&g4backup_lock);
    __sync_add_and_fetch(&g4backup_flush_count, 1u);
    pthread_mutex_unlock(&g4backup_io_lock);
    logf_("G4_BACKUP: 已原子落盘 %u 条设置 -> '%s' (%u B)",
          saved_cnt, store_path_copy, (unsigned)(sizeof(hdr) + body_sz));
    return 0;
}

static void *g4backup_flusher_thread(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&g4backup_lock);
    for (;;) {
        while (!g4backup_dirty && !g4backup_flush_thread_stop) {
            (void)pthread_cond_wait(&g4backup_flush_cv, &g4backup_lock);
        }
        if (g4backup_flush_thread_stop && !g4backup_dirty) {
            break;
        }
        uint64_t now = g4backup_mono_ms();
        uint64_t since_last = (now >= g4backup_last_write_mono_ms) ? (now - g4backup_last_write_mono_ms) : 0ULL;
        uint64_t since_first = (g4backup_first_dirty_mono_ms != 0u && now >= g4backup_first_dirty_mono_ms)
            ? (now - g4backup_first_dirty_mono_ms) : 0ULL;
        uint32_t deb = g4backup_debounce_ms;
        uint32_t max_def = g4backup_max_defer_ms;

        if (!g4backup_flush_thread_stop && deb > 0u && since_last < deb &&
            (max_def == 0u || since_first < max_def)) {
            uint64_t rem = (uint64_t)deb - since_last;
            if (max_def > 0u && ((uint64_t)max_def - since_first) < rem) {
                rem = (uint64_t)max_def - since_first;
            }
            if (rem > 100ULL) rem = 100ULL;
            if (rem < 10ULL)  rem = 10ULL;
            struct timespec rt_ts;
            clock_gettime(CLOCK_REALTIME, &rt_ts);
            uint64_t add_ns = (uint64_t)rt_ts.tv_nsec + rem * 1000000ULL;
            rt_ts.tv_sec += (time_t)(add_ns / 1000000000ULL);
            rt_ts.tv_nsec = (long)(add_ns % 1000000000ULL);
            (void)pthread_cond_timedwait(&g4backup_flush_cv, &g4backup_lock, &rt_ts);
            continue;
        }

        int stop_after = g4backup_flush_thread_stop;
        pthread_mutex_unlock(&g4backup_lock);
        int frc = g4backup_flush_if_dirty();
        pthread_mutex_lock(&g4backup_lock);
        if (stop_after && (!g4backup_dirty || frc != 0)) {
            break;
        }
        if (frc != 0 && !g4backup_flush_thread_stop) {
            /* 落盘失败时保留 dirty 标记并退避 200ms，避免后台线程满载空转 */
            struct timespec rt_ts;
            clock_gettime(CLOCK_REALTIME, &rt_ts);
            uint64_t add_ns = (uint64_t)rt_ts.tv_nsec + 200ULL * 1000000ULL;
            rt_ts.tv_sec += (time_t)(add_ns / 1000000000ULL);
            rt_ts.tv_nsec = (long)(add_ns % 1000000000ULL);
            (void)pthread_cond_timedwait(&g4backup_flush_cv, &g4backup_lock, &rt_ts);
        }
    }
    pthread_mutex_unlock(&g4backup_lock);
    return NULL;
}

static inline int g4backup_schedule_flush_locked(void)
{
    uint64_t now = g4backup_mono_ms();
    if (g4backup_first_dirty_mono_ms == 0u) {
        g4backup_first_dirty_mono_ms = now;
    }
    g4backup_last_write_mono_ms = now;

    if (!g4backup_flush_thread_started) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        (void)pthread_attr_setstacksize(&attr, 64u * 1024u);
        int crc = pthread_create(&g4backup_flush_thread, &attr, g4backup_flusher_thread, NULL);
        pthread_attr_destroy(&attr);
        if (crc != 0) {
            return -1;
        }
        g4backup_flush_thread_stop = 0;
        g4backup_flush_thread_started = 1;
    }
    pthread_cond_signal(&g4backup_flush_cv);
    return 0;
}

/* ========================================================================= */
/* 5. Backup_* 跨代钩子实现 (12 appFw + 5 libmp5)                            */
/* ========================================================================= */

static int g4backup_hook_nread_multi(const uint32_t *ids, void *const *bufs, const uint32_t *sizes)
{
    if (!ids || !bufs || !sizes) {
        return -1;
    }

    size_t n = 0u;
    int has_g5 = 0;
    while (ids[n] != 0u) {
        if (g4backup_is_g5_id(ids[n])) {
            has_g5 = 1;
        }
        n++;
        if (n >= 16384u) {
            break;
        }
    }

    if (!has_g5) {
        return g4backup_orig_nread_multi ? g4backup_orig_nread_multi(ids, bufs, sizes) : -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }

    /* 记录全量 (id -> size) 宽度表，供后续 Backup_write / Backup_write_setting_attr 使用 */
    for (size_t i = 0u; i < n; i++) {
        g4backup_schema_record_locked(ids[i], sizes[i]);
    }

    /* 若上一批 save 返回 -1 让 appFw.so 填完出厂默认，现在在 mr 批入口叠写持久化 save 键与虚拟默认键 */
    if (g4backup_pending_save_active && g4backup_pending_save != NULL) {
        if (n >= G4BACKUP_SAVE_OVERLAY_MIN_N && ids[0] == g4backup_pending_save[0].id) {
            /* 同一 save 批重入/重试：旧表未等到 mr 批，清理防止提前叠写 */
            g4backup_clear_pending_save_locked();
        } else {
            uint32_t applied = 0u;
            uint32_t skipped_oob = 0u;
            uint32_t conv_menu_ids = 0u;
            uint32_t skipped_bad_menu = 0u;
            uint32_t sign_ext_cnt = 0u;
            uint32_t nd_sanitized = 0u;
            for (size_t i = 0u; i < g4backup_pending_save_count; i++) {
                const g4backup_pending_item_t *it = &g4backup_pending_save[i];
                if (it->buf == NULL || it->size == 0u || it->size > G4BACKUP_MAX_VAL_SIZE) {
                    continue;
                }
                if (g4backup_pending_range_lo < g4backup_pending_range_hi) {
                    uintptr_t ptr = (uintptr_t)it->buf;
                    if (ptr < g4backup_pending_range_lo || ptr >= g4backup_pending_range_hi ||
                        it->size > g4backup_pending_range_hi - ptr) {
                        skipped_oob++;
                        continue;
                    }
                }
                const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, it->id);
                if (e != NULL) {
                    uint32_t cpy = (e->size < it->size) ? (uint32_t)e->size : it->size;
                    /* 关键修复 (#8/#12): 延迟覆写发生在 model::read_backup_multi_save 跳过 0x0262c8e0 之后，
                     * 必须对 160 个菜单/自定义键/Fn 槽 BKID 将持久化的 backup_menu_id 逆转换为 runtime_menu_id！ */
                    if (g4backup_is_menu_id_bkid_locked(it->id) && it->size >= 4u && cpy >= 4u) {
                        uint32_t raw_bk = 0u;
                        uint32_t rt_id  = 0u;
                        memcpy(&raw_bk, g4backup_entry_data_const(e), 4u);
                        if (!g4backup_backup_to_runtime_menu_id_locked(raw_bk, &rt_id)) {
                            skipped_bad_menu++;
                            logf_("G4_KEY_RESTORE_SKIP: id=0x%08x invalid backup_id=0x%x -> keep factory default",
                                  it->id, raw_bk);
                            continue;
                        }
                        if (g4backup_is_fn_slot_bkid(it->id) && g4backup_is_unsupported_fn_runtime_id(rt_id)) {
                            rt_id = G4BACKUP_MENU_RUNTIME_ID_NOT_SET;
                            nd_sanitized++;
                        }
                        if (it->size > 4u) {
                            memset(it->buf, 0, it->size);
                        }
                        memcpy(it->buf, &rt_id, 4u);
                        conv_menu_ids++;
                        if (g4backup_is_key_assignment(it->id)) {
                            logf_("G4_KEY_RESTORE: id=0x%08x size=%u bk=0x%x -> rt=0x%x",
                                  it->id, cpy, raw_bk, rt_id);
                        }
                        applied++;
                        continue;
                    }
                    /* 同步补齐 read_backup_multi_save 跳过 Loop 2 (0x0262d032) 的 98 个有符号 1/2/3B 符号扩展 */
                    uint32_t ssz = g4backup_signed_small_size_locked(it->id);
                    if (ssz >= 1u && ssz <= 3u && cpy >= ssz) {
                        int can_write4 = 1;
                        if (g4backup_pending_range_lo < g4backup_pending_range_hi) {
                            uintptr_t ptr = (uintptr_t)it->buf;
                            if (4u > g4backup_pending_range_hi - ptr) {
                                can_write4 = 0;
                            }
                        }
                        if (can_write4) {
                            uint32_t sext = g4backup_sign_extend_le(g4backup_entry_data_const(e), ssz);
                            memcpy(it->buf, &sext, 4u);
                            sign_ext_cnt++;
                            applied++;
                            continue;
                        }
                    }
                    if (g4backup_is_key_assignment(it->id)) {
                        uint32_t value = 0;
                        memcpy(&value, g4backup_entry_data_const(e), cpy < 4u ? cpy : 4u);
                        logf_("G4_KEY_RESTORE: id=0x%08x size=%u value=0x%x", it->id, cpy, value);
                    }
                    /* Match full reads when a short saved key replaces a wider factory value. */
                    if (cpy < it->size)
                        memset(it->buf, 0, it->size);
                    memcpy(it->buf, g4backup_entry_data_const(e), cpy);
                    if (cpy > 0u) {
                        (void)g4backup_upgrade_legacy_fl23_zero_byte(it->id, (uint8_t *)it->buf);
                    }
                    applied++;
                } else {
                    uint8_t def_buf[4] = {0, 0, 0, 0};
                    uint16_t def_sz = 0u;
                    if (g4backup_get_virtual_default_locked(it->id, def_buf, &def_sz)) {
                        if ((it->id == G4BACKUP_BKID_FN_MOVIE_SLOT7 ||
                             it->id == G4BACKUP_BKID_FN_MOVIE_SLOT8) && it->size >= 4u) {
                            /* 延迟覆写路径下直接写入 runtime_menu_id (0x04bf Not Set) */
                            g4backup_put_le32(def_buf, G4BACKUP_MENU_RUNTIME_ID_NOT_SET);
                            def_sz = 4u;
                        }
                        uint32_t cpy = ((uint32_t)def_sz < it->size) ? (uint32_t)def_sz : it->size;
                        memset(it->buf, 0, it->size);
                        memcpy(it->buf, def_buf, cpy);
                        applied++;
                        const char *vname = "release_wo_lens";
                        if (it->id == G4BACKUP_BKID_VALID_DISP_HISTOGRAM) vname = "disp_histogram";
                        else if (it->id == G4BACKUP_BKID_HDMI_INFO_DISPLAY) vname = "hdmi_clean_output";
                        else if (it->id == G4BACKUP_BKID_EMPHASIS_DUR_REC) vname = "emphasis_dur_rec";
                        else if (it->id == G4BACKUP_BKID_DISPLAY_AF_AREA) vname = "display_af_area";
                        else if (it->id == G4BACKUP_BKID_IEM_INSTALL_INVALID ||
                                 it->id == G4BACKUP_BKID_IEM_INSTALL_PHONE_INVALID) vname = "hide_iem_nag";
                        else if (it->id == G4BACKUP_BKID_DATE_TIME_SET_STATUS) vname = "oobe_date_time_not_set";
                        else if (it->id == G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST) vname = "ntsc_pal_selector_dst";
                        else if (it->id == G4BACKUP_BKID_FN_MOVIE_SLOT7) vname = "fn_movie7_drop_mic_dir";
                        else if (it->id == G4BACKUP_BKID_FN_MOVIE_SLOT8) vname = "fn_movie8_drop_nd";
                        else if (it->id >= G4BACKUP_BKID_MYMENU_G1_SLOT0 &&
                                 it->id <= G4BACKUP_BKID_MYMENU_G1_SLOT6) vname = "cokee_mymenu";
                        else if (it->id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_14 ||
                                 it->id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_15 ||
                                 it->id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_14 ||
                                 it->id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_15 ||
                                 it->id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_14 ||
                                 it->id == G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_15) vname = "fl2_fl3_look_default";
                        uint32_t log_v = (def_sz >= 4u)
                            ? ((uint32_t)def_buf[0] | ((uint32_t)def_buf[1] << 8) |
                               ((uint32_t)def_buf[2] << 16) | ((uint32_t)def_buf[3] << 24))
                            : (uint32_t)def_buf[0];
                        logf_("G4_BACKUP: 默认覆写 BKID 0x%08x (%s) -> 0x%x (KV 无用户记录)",
                              it->id, vname, log_v);
                    }
                }
            }
            uint32_t total_save = (uint32_t)g4backup_pending_save_count;
            g4backup_clear_pending_save_locked();
            logf_("G4_BACKUP: applied %u/%u persisted save keys over factory defaults (skipped_oob=%u menu_conv=%u bad_menu=%u sext=%u nd_clean=%u)",
                  applied, total_save, skipped_oob, conv_menu_ids, skipped_bad_menu, sign_ext_cnt, nd_sanitized);
        }
    }

    size_t hits = 0u;
    size_t virtual_hits = 0u;
    for (size_t i = 0u; i < n; i++) {
        if (g4backup_kv_find_locked(0u, ids[i]) != NULL) {
            hits++;
        } else if (g4backup_get_virtual_default_locked(ids[i], NULL, NULL)) {
            virtual_hits++;
        }
    }

    if ((hits + virtual_hits) > 0u && (hits + virtual_hits) == n) {
        for (size_t i = 0u; i < n; i++) {
            const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, ids[i]);
            if (bufs[i] == NULL || sizes[i] == 0u) {
                continue;
            }
            if (e != NULL) {
                uint32_t cpy = (e->size < sizes[i]) ? (uint32_t)e->size : sizes[i];
                if (g4backup_is_key_assignment(ids[i])) {
                    uint32_t value = 0u;
                    memcpy(&value, g4backup_entry_data_const(e), cpy < 4u ? cpy : 4u);
                    logf_("G4_KEY_RESTORE: id=0x%08x attr=0 size=%u value=0x%x (full)", ids[i], cpy, value);
                }
                if (e->size < sizes[i]) {
                    memset(bufs[i], 0, sizes[i]);
                }
                memcpy(bufs[i], g4backup_entry_data_const(e), cpy);
                if (g4backup_is_fn_slot_bkid(ids[i]) && sizes[i] >= 4u && cpy >= 4u) {
                    uint32_t bk_v = 0u;
                    memcpy(&bk_v, bufs[i], 4u);
                    if (g4backup_is_unsupported_fn_backup_id(bk_v)) {
                        uint32_t ns_bk = G4BACKUP_MENU_BACKUP_ID_NOT_SET;
                        memcpy(bufs[i], &ns_bk, 4u);
                    }
                }
                if (cpy > 0u) {
                    (void)g4backup_upgrade_legacy_fl23_zero_byte(ids[i], (uint8_t *)bufs[i]);
                }
            } else {
                uint8_t def_buf[4] = {0, 0, 0, 0};
                uint16_t def_sz = 0u;
                if (g4backup_get_virtual_default_locked(ids[i], def_buf, &def_sz)) {
                    uint32_t cpy = ((uint32_t)def_sz < sizes[i]) ? (uint32_t)def_sz : sizes[i];
                    memset(bufs[i], 0, sizes[i]);
                    memcpy(bufs[i], def_buf, cpy);
                }
            }
        }
        uint32_t call_id = ++g4backup_nread_multi_calls;
        size_t sc_cnt = g4backup_schema_count;
        pthread_mutex_unlock(&g4backup_lock);
        logf_("G4_BACKUP: nread_multi #%u n=%u hits=%u vhits=%u schema=%u -> rc=%d (full snapshot)",
              call_id, (unsigned)n, (unsigned)hits, (unsigned)virtual_hits, (unsigned)sc_cnt, (int)n);
        return (int)n;
    }

    if ((hits + virtual_hits) > 0u && (hits + virtual_hits) < n && n >= G4BACKUP_SAVE_OVERLAY_MIN_N) {
        g4backup_clear_pending_save_locked();
        g4backup_pending_save = (g4backup_pending_item_t *)malloc(n * sizeof(g4backup_pending_item_t));
        if (g4backup_pending_save != NULL) {
            for (size_t i = 0u; i < n; i++) {
                g4backup_pending_save[i].id   = ids[i];
                g4backup_pending_save[i].buf  = bufs[i];
                g4backup_pending_save[i].size = sizes[i];
            }
            g4backup_pending_save_count = n;
            g4backup_pending_save_active = 1;
            logf_("G4_BACKUP: defer partial save overlay (%u+%u/%u persisted+default) until factory defaults finish",
                  (unsigned)hits, (unsigned)virtual_hits, (unsigned)n);
        }
    }

    uint32_t call_id = ++g4backup_nread_multi_calls;
    size_t sc_cnt = g4backup_schema_count;
    pthread_mutex_unlock(&g4backup_lock);
    logf_("G4_BACKUP: nread_multi #%u n=%u hits=%u schema=%u -> rc=-1",
          call_id, (unsigned)n, (unsigned)hits, (unsigned)sc_cnt);
    return -1;
}

static inline void g4backup_log_read_locked(const char *fn, uint32_t id, uint32_t sz, int hit)
{
    if ((id >> 16) == G4BACKUP_SUBSYS_G5_MPR) {
        uint32_t mc = ++g4backup_mpr_02f9_log_calls;
        if (mc <= 12u) {
            logf_("G4_BACKUP: mpr_02f9 %s #%u id=0x%08x sz=%u hit=%d", fn, mc, id, sz, hit);
        }
        return;
    }
    uint32_t c = ++g4backup_read_log_calls;
    if (c <= 20u) {
        logf_("G4_BACKUP: %s #%u id=0x%08x sz=%u hit=%d", fn, c, id, sz, hit);
    }
}

static int g4backup_hook_nread(uint32_t id, void *buf, uint32_t size)
{
    if (g4backup_nvram_read_ov_cb != NULL && buf != NULL && size > 0u) {
        int ov_rc = 0;
        if (g4backup_nvram_read_ov_cb(id, buf, size, &ov_rc) != 0) {
            return ov_rc;
        }
    }
    if (!g4backup_is_g5_id(id)) {
        return g4backup_orig_nread ? g4backup_orig_nread(id, buf, size) : -1;
    }
    if (!buf || size == 0u) {
        return -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    g4backup_schema_record_locked(id, size);
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, id);
    if (e != NULL) {
        uint32_t cpy = (e->size < size) ? (uint32_t)e->size : size;
        if (g4backup_is_key_assignment(id)) {
            uint32_t value = 0u;
            memcpy(&value, g4backup_entry_data_const(e), cpy < 4u ? cpy : 4u);
            logf_("G4_KEY_RESTORE: id=0x%08x attr=0 size=%u value=0x%x (nread)", id, cpy, value);
        }
        if (e->size < size) {
            memset(buf, 0, size);
        }
        memcpy(buf, g4backup_entry_data_const(e), cpy);
        if (g4backup_is_fn_slot_bkid(id) && size >= 4u && cpy >= 4u) {
            uint32_t bk_v = 0u;
            memcpy(&bk_v, buf, 4u);
            if (g4backup_is_unsupported_fn_backup_id(bk_v)) {
                uint32_t ns_bk = G4BACKUP_MENU_BACKUP_ID_NOT_SET;
                memcpy(buf, &ns_bk, 4u);
            }
        }
        if (cpy > 0u) {
            (void)g4backup_upgrade_legacy_fl23_zero_byte(id, (uint8_t *)buf);
        }
        g4backup_log_read_locked("nread", id, size, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return (int)size;
    }
    uint8_t def_buf[4] = {0, 0, 0, 0};
    uint16_t def_sz = 0u;
    if (g4backup_get_virtual_default_locked(id, def_buf, &def_sz)) {
        uint32_t cpy = ((uint32_t)def_sz < size) ? (uint32_t)def_sz : size;
        memset(buf, 0, size);
        memcpy(buf, def_buf, cpy);
        g4backup_log_read_locked("nread", id, size, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return (int)size;
    }
    uint16_t msz = 0u;
    uint8_t mval[4];
    if (g4backup_get_mpr_fixed_default(id, &msz, mval)) {
        uint32_t cpy = ((uint32_t)msz < size) ? (uint32_t)msz : size;
        memset(buf, 0, size);
        memcpy(buf, mval, cpy);
        g4backup_log_read_locked("nread", id, size, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return (int)size;
    }
    g4backup_log_read_locked("nread", id, size, 0);
    pthread_mutex_unlock(&g4backup_lock);
    return -1;
}

static int g4backup_hook_read(uint32_t id, void *buf)
{
    if (g4backup_nvram_read_ov_cb != NULL && buf != NULL) {
        int ov_rc = 0;
        if (g4backup_nvram_read_ov_cb(id, buf, 0u, &ov_rc) != 0) {
            return ov_rc;
        }
    }
    if (!g4backup_is_g5_id(id)) {
        return g4backup_orig_read ? g4backup_orig_read(id, buf) : -1;
    }
    if (!buf) {
        return -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, id);
    if (e != NULL && e->size > 0u) {
        memcpy(buf, g4backup_entry_data_const(e), e->size);
        (void)g4backup_upgrade_legacy_fl23_zero_byte(id, (uint8_t *)buf);
        int sz = (int)e->size;
        g4backup_log_read_locked("read", id, (uint32_t)sz, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return sz;
    }
    uint8_t def_buf[4] = {0, 0, 0, 0};
    uint16_t def_sz = 0u;
    if (g4backup_get_virtual_default_locked(id, def_buf, &def_sz)) {
        memcpy(buf, def_buf, def_sz);
        g4backup_log_read_locked("read", id, (uint32_t)def_sz, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return (int)def_sz;
    }
    uint16_t msz = 0u;
    uint8_t mval[4];
    if (g4backup_get_mpr_fixed_default(id, &msz, mval)) {
        memcpy(buf, mval, msz);
        g4backup_log_read_locked("read", id, (uint32_t)msz, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return (int)msz;
    }
    g4backup_log_read_locked("read", id, 0u, 0);
    pthread_mutex_unlock(&g4backup_lock);
    return -1;
}

static int g4backup_hook_read_4byte(uint32_t id, void *buf)
{
    if (g4backup_nvram_read_ov_cb != NULL && buf != NULL) {
        uint8_t tmp4[4] = {0, 0, 0, 0};
        int ov_rc = 0;
        if (g4backup_nvram_read_ov_cb(id, tmp4, 4u, &ov_rc) != 0 && ov_rc > 0) {
            memcpy(buf, tmp4, 4u);
            return 4;
        }
    }
    if (!g4backup_is_g5_id(id)) {
        return g4backup_orig_read_4byte ? g4backup_orig_read_4byte(id, buf) : -1;
    }
    if (!buf) {
        return -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, id);
    if (e != NULL && e->size > 0u) {
        uint8_t tmp[4] = {0, 0, 0, 0};
        uint32_t cpy = (e->size < 4u) ? (uint32_t)e->size : 4u;
        memcpy(tmp, g4backup_entry_data_const(e), cpy);
        (void)g4backup_upgrade_legacy_fl23_zero_byte(id, tmp);
        memcpy(buf, tmp, 4u);
        g4backup_log_read_locked("read_4Byte", id, 4u, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return 4;
    }
    uint8_t def_buf[4] = {0, 0, 0, 0};
    uint16_t def_sz = 0u;
    if (g4backup_get_virtual_default_locked(id, def_buf, &def_sz)) {
        uint32_t cpy = (def_sz < 4u) ? (uint32_t)def_sz : 4u;
        memset(buf, 0, 4u);
        memcpy(buf, def_buf, cpy);
        g4backup_log_read_locked("read_4Byte", id, 4u, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return 4;
    }
    uint16_t msz = 0u;
    uint8_t mval[4];
    if (g4backup_get_mpr_fixed_default(id, &msz, mval)) {
        uint32_t cpy = (msz < 4u) ? (uint32_t)msz : 4u;
        memset(buf, 0, 4u);
        memcpy(buf, mval, cpy);
        g4backup_log_read_locked("read_4Byte", id, 4u, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return 4;
    }
    g4backup_log_read_locked("read_4Byte", id, 4u, 0);
    pthread_mutex_unlock(&g4backup_lock);
    return -1;
}

static int g4backup_hook_get_datasize(uint32_t id)
{
    if (!g4backup_is_g5_id(id)) {
        return g4backup_orig_get_datasize ? g4backup_orig_get_datasize(id) : -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, id);
    if (e != NULL) {
        int sz = (int)e->size;
        pthread_mutex_unlock(&g4backup_lock);
        return sz;
    }
    for (size_t i = 0u; i < g4backup_schema_count; i++) {
        if (g4backup_schema[i].id == id) {
            int sz = (int)g4backup_schema[i].size;
            pthread_mutex_unlock(&g4backup_lock);
            return sz;
        }
    }
    uint16_t msz = 0u;
    if (g4backup_get_mpr_fixed_default(id, &msz, NULL)) {
        pthread_mutex_unlock(&g4backup_lock);
        return (int)msz;
    }
    pthread_mutex_unlock(&g4backup_lock);
    return -1;
}

static int g4backup_hook_nread_setting_attr(uint32_t attr, uint32_t id, void *buf, uint32_t size)
{
    if (!g4backup_is_g5_id(id)) {
        return g4backup_orig_nread_attr ? g4backup_orig_nread_attr(attr, id, buf, size) : -1;
    }
    if (!buf || size == 0u) {
        return -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    g4backup_schema_record_locked(id, size);
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(attr, id);
    if (e != NULL) {
        uint32_t cpy = (e->size < size) ? (uint32_t)e->size : size;
        if (g4backup_is_key_assignment(id)) {
            uint32_t value = 0u;
            memcpy(&value, g4backup_entry_data_const(e), cpy < 4u ? cpy : 4u);
            logf_("G4_KEY_RESTORE: id=0x%08x attr=%u size=%u value=0x%x (attr)", id, attr, cpy, value);
        }
        if (e->size < size) {
            memset(buf, 0, size);
        }
        memcpy(buf, g4backup_entry_data_const(e), cpy);
        /* Bank 0 与 nread 共用同一条记录。不要迁移或填充独立 MR bank。 */
        if (attr == 0u && cpy > 0u)
            (void)g4backup_upgrade_legacy_fl23_zero_byte(id, (uint8_t *)buf);
        g4backup_log_read_locked("nread_setting_attr", id, size, 1);
        pthread_mutex_unlock(&g4backup_lock);
        return (int)size;
    }
    if (attr == 0u) {
        uint8_t look = 0;
        if (g4backup_upgrade_legacy_fl23_zero_byte(id, &look)) {
            memset(buf, 0, size);
            *(uint8_t *)buf = look;
            pthread_mutex_unlock(&g4backup_lock);
            return (int)size;
        }
    }
    g4backup_log_read_locked("nread_setting_attr", id, size, 0);
    pthread_mutex_unlock(&g4backup_lock);
    return -1;
}

static int g4backup_hook_read_rst_attr(uint32_t id, void *buf)
{
    if (!g4backup_is_g5_id(id)) {
        return g4backup_orig_read_rst_attr ? g4backup_orig_read_rst_attr(id, buf) : -1;
    }
    if (!buf) {
        return -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, id);
    if (e != NULL && e->size > 0u) {
        memcpy(buf, g4backup_entry_data_const(e), e->size);
        (void)g4backup_upgrade_legacy_fl23_zero_byte(id, (uint8_t *)buf);
        int sz = (int)e->size;
        pthread_mutex_unlock(&g4backup_lock);
        return sz;
    }
    pthread_mutex_unlock(&g4backup_lock);
    return -1;
}

static inline void g4backup_snapshot4(const void *data, uint16_t sz, uint8_t snap[4])
{
    memset(snap, 0, 4u);
    if (data != NULL && sz > 0u) {
        uint16_t cpy = (sz < 4u) ? sz : 4u;
        memcpy(snap, data, cpy);
    }
}

/* Do not acknowledge a key change until the atomic snapshot is written.
 * On I/O failure keep the dirty data for the existing retry worker. */
static inline int g4backup_commit_preference(uint32_t id)
{
    int rc = g4backup_flush_if_dirty();
    if (rc != 0) {
        pthread_mutex_lock(&g4backup_lock);
        if (g4backup_dirty) (void)g4backup_schedule_flush_locked();
        pthread_mutex_unlock(&g4backup_lock);
    }
    logf_("G4_PREF_COMMIT: id=0x%08x rc=%d", id, rc);
    return rc;
}

static inline int g4backup_preference_pending_locked(uint32_t id, uint64_t before_gen)
{
    if (!g4backup_is_durable_preference(id)) return 0;
    if (before_gen != g4backup_dirty_gen) g4backup_pending_pref_gen = g4backup_dirty_gen;
    return g4backup_pending_pref_gen != 0u;
}

static int g4backup_hook_write(uint32_t subsys, uint32_t id, const void *data)
{
    if (g4backup_nvram_write_ov_cb != NULL && data != NULL) {
        int ov_rc = 0;
        if (g4backup_nvram_write_ov_cb(id, data, 0u, &ov_rc) != 0) {
            return ov_rc;
        }
    }
    if (!g4backup_is_g5_subsys(subsys) && !g4backup_is_g5_id(id)) {
        return g4backup_orig_write ? g4backup_orig_write(subsys, id, data) : -1;
    }
    if (!data) {
        return -1;
    }
    if (g4backup_is_mpr_ephemeral_blob_id(id)) {
        return 0;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    uint16_t sz = g4backup_schema_lookup_locked(id);
    uint64_t before_gen = g4backup_dirty_gen;
    int rc = g4backup_kv_upsert_locked(0u, id, sz, data);
    int sync_flush = 0;
    int deferred = 0;
    if (rc == 0 && g4backup_dirty != 0) {
        if (g4backup_preference_pending_locked(id, before_gen)) {
            sync_flush = 1;
        } else if (g4backup_debounce_ms > 0u && g4backup_schedule_flush_locked() == 0) {
            deferred = 1;
        } else {
            sync_flush = 1;
        }
    }
    uint32_t wc = ++g4backup_write_log_calls;
    pthread_mutex_unlock(&g4backup_lock);

    if (sync_flush) {
        if (g4backup_is_durable_preference(id)) rc = g4backup_commit_preference(id);
        else (void)g4backup_flush_if_dirty();
    }
    if (wc <= 40u || sync_flush || rc != 0 || g4backup_is_key_assignment(id)) {
        uint8_t snap[4];
        g4backup_snapshot4(data, sz, snap);
        logf_("G4_BACKUP: write #%u subsys=0x%04x id=0x%08x sz=%u ptr=%p val=[%02x %02x %02x %02x] -> rc=%d sync=%d deb=%d",
              wc, subsys, id, (unsigned)sz, data, snap[0], snap[1], snap[2], snap[3], rc, sync_flush, deferred);
    }
    if (rc == 0 && g4backup_write_cb != NULL) {
        g4backup_write_cb(id, sz, (const uint8_t *)data);
    }
    return rc;
}

static int g4backup_hook_write_vsize(uint32_t subsys, uint32_t id, const void *data, uint32_t size)
{
    if (g4backup_native_byte(id) && size > 1u && size <= G4BACKUP_MAX_VAL_SIZE) size = 1u;
    if (g4backup_nvram_write_ov_cb != NULL && data != NULL) {
        int ov_rc = 0;
        if (g4backup_nvram_write_ov_cb(id, data, size, &ov_rc) != 0) {
            return ov_rc;
        }
    }
    if (!g4backup_is_g5_subsys(subsys) && !g4backup_is_g5_id(id)) {
        return g4backup_orig_write_vsize ? g4backup_orig_write_vsize(subsys, id, data, size) : -1;
    }
    if (!data || size == 0u) {
        return -1;
    }
    if (g4backup_is_mpr_ephemeral_blob_id(id)) {
        return 0;
    }
    if (size > G4BACKUP_MAX_VAL_SIZE) {
        return -1;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    g4backup_schema_record_locked(id, size);
    uint64_t before_gen = g4backup_dirty_gen;
    int rc = g4backup_kv_upsert_locked(0u, id, (uint16_t)size, data);
    int sync_flush = 0;
    int deferred = 0;
    if (rc == 0 && g4backup_dirty != 0) {
        if (g4backup_preference_pending_locked(id, before_gen)) {
            sync_flush = 1;
        } else if (g4backup_debounce_ms > 0u && g4backup_schedule_flush_locked() == 0) {
            deferred = 1;
        } else {
            sync_flush = 1;
        }
    }
    uint32_t wc = ++g4backup_write_log_calls;
    pthread_mutex_unlock(&g4backup_lock);

    if (sync_flush) {
        if (g4backup_is_durable_preference(id)) rc = g4backup_commit_preference(id);
        else (void)g4backup_flush_if_dirty();
    }
    if (wc <= 40u || sync_flush || rc != 0 || g4backup_is_key_assignment(id)) {
        uint8_t snap[4];
        g4backup_snapshot4(data, (uint16_t)size, snap);
        logf_("G4_BACKUP: write_vsize #%u subsys=0x%04x id=0x%08x sz=%u ptr=%p val=[%02x %02x %02x %02x] -> rc=%d sync=%d deb=%d",
              wc, subsys, id, size, data, snap[0], snap[1], snap[2], snap[3], rc, sync_flush, deferred);
    }
    if (rc == 0 && g4backup_write_cb != NULL) {
        g4backup_write_cb(id, (uint16_t)size, (const uint8_t *)data);
    }
    return rc;
}

static int g4backup_hook_write_setting_attr(uint32_t attr, uint32_t subsys, uint32_t id, const void *data)
{
    if (g4backup_nvram_write_ov_cb != NULL && data != NULL) {
        int ov_rc = 0;
        if (g4backup_nvram_write_ov_cb(id, data, 0u, &ov_rc) != 0) {
            return ov_rc;
        }
    }
    if (!g4backup_is_g5_subsys(subsys) && !g4backup_is_g5_id(id)) {
        return g4backup_orig_write_attr ? g4backup_orig_write_attr(attr, subsys, id, data) : -1;
    }
    if (!data) {
        return -1;
    }
    if (g4backup_is_mpr_ephemeral_blob_id(id)) {
        return 0;
    }

    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    uint16_t sz = g4backup_schema_lookup_locked(id);
    uint64_t before_gen = g4backup_dirty_gen;
    int rc = g4backup_kv_upsert_locked(attr, id, sz, data);
    int sync_flush = 0;
    int deferred = 0;
    if (rc == 0 && g4backup_dirty != 0) {
        if (g4backup_preference_pending_locked(id, before_gen)) {
            sync_flush = 1;
        } else if (g4backup_debounce_ms > 0u && g4backup_schedule_flush_locked() == 0) {
            deferred = 1;
        } else {
            sync_flush = 1;
        }
    }
    uint32_t wc = ++g4backup_write_log_calls;
    pthread_mutex_unlock(&g4backup_lock);

    if (sync_flush) {
        if (g4backup_is_durable_preference(id)) rc = g4backup_commit_preference(id);
        else (void)g4backup_flush_if_dirty();
    }
    if (wc <= 40u || sync_flush || rc != 0 || g4backup_is_key_assignment(id)) {
        uint8_t snap[4];
        g4backup_snapshot4(data, sz, snap);
        logf_("G4_BACKUP: write_setting_attr #%u attr=%u subsys=0x%04x id=0x%08x sz=%u ptr=%p val=[%02x %02x %02x %02x] -> rc=%d sync=%d deb=%d",
              wc, attr, subsys, id, (unsigned)sz, data, snap[0], snap[1], snap[2], snap[3], rc, sync_flush, deferred);
    }
    /* Attribute zero shares the normal settings bank. Other banks are
     * inactive and must not change live camera controls. */
    if (rc == 0 && attr == 0u && g4backup_write_cb != NULL)
        g4backup_write_cb(id, sz, (const uint8_t *)data);
    return rc;
}

static int g4backup_hook_sync_subsystem(uint32_t subsys)
{
    if (g4backup_is_g5_subsys(subsys)) {
        int rc = g4backup_flush_if_dirty();
        logf_("G4_BACKUP: sync_subsystem(0x%04x) -> rc=%d", subsys, rc);
        return rc;
    }
    return g4backup_orig_sync_subsys ? g4backup_orig_sync_subsys(subsys) : 0;
}

static int g4backup_hook_sync_all(void)
{
    int rc_g5 = g4backup_flush_if_dirty();
    int rc_g4 = g4backup_orig_sync_all ? g4backup_orig_sync_all() : 0;
    int rc = (rc_g5 != 0) ? rc_g5 : rc_g4;
    logf_("G4_BACKUP: sync_all() -> rc_g5=%d rc_g4=%d", rc_g5, rc_g4);
    return rc;
}

static int g4backup_hook_reset_subsystem(uint32_t subsys, uint32_t arg1)
{
    if (subsys == G4BACKUP_SUBSYS_G5_MPR) {
        uint32_t removed = 0u;
        int sync_flush = 0;
        pthread_mutex_lock(&g4backup_lock);
        if (!g4backup_loaded) {
            (void)g4backup_load_locked();
        }
        size_t w = 0u;
        for (size_t i = 0u; i < g4backup_kv_count; i++) {
            if ((g4backup_kv[i].id >> 16) == G4BACKUP_SUBSYS_G5_MPR) {
                if (g4backup_kv[i].heap_val != NULL) {
                    free(g4backup_kv[i].heap_val);
                    g4backup_kv[i].heap_val = NULL;
                }
                removed++;
                continue;
            }
            if (w != i) {
                g4backup_kv[w] = g4backup_kv[i];
            }
            w++;
        }
        g4backup_kv_count = w;
        if (removed > 0u) {
            g4backup_dirty = 1;
            g4backup_dirty_gen++;
            if (g4backup_debounce_ms == 0u || g4backup_schedule_flush_locked() != 0) {
                sync_flush = 1;
            }
        }
        pthread_mutex_unlock(&g4backup_lock);
        if (sync_flush) {
            (void)g4backup_flush_if_dirty();
        }
        logf_("G4_BACKUP: reset_subsystem(0x%04x, %u) 已清理 %u 条 0x02f9 MPR 键值 (保留 0x02cf 用户设置)",
              subsys, arg1, removed);
        return 0;
    }
    if (g4backup_is_g5_subsys(subsys)) {
        pthread_mutex_lock(&g4backup_io_lock);
        pthread_mutex_lock(&g4backup_lock);
        g4backup_clear_pending_save_locked();
        g4backup_kv_clear_locked();
        g4backup_first_dirty_mono_ms = 0u;
        g4backup_last_write_mono_ms = 0u;
        (void)unlink(g4backup_store_path);
        pthread_mutex_unlock(&g4backup_lock);
        pthread_mutex_unlock(&g4backup_io_lock);
        logf_("G4_BACKUP: reset_subsystem(0x%04x, %u) 已清空五代 KV (未触动四代 NVRAM)",
              subsys, arg1);
        return 0;
    }
    return g4backup_orig_reset_subsys ? g4backup_orig_reset_subsys(subsys, arg1) : 0;
}

static int g4backup_hook_reset_all(uint32_t arg0)
{
    (void)arg0;
    pthread_mutex_lock(&g4backup_io_lock);
    pthread_mutex_lock(&g4backup_lock);
    g4backup_clear_pending_save_locked();
    g4backup_kv_clear_locked();
    g4backup_first_dirty_mono_ms = 0u;
    g4backup_last_write_mono_ms = 0u;
    (void)unlink(g4backup_store_path);
    pthread_mutex_unlock(&g4backup_lock);
    pthread_mutex_unlock(&g4backup_io_lock);
    logf_("G4_BACKUP: reset_all 已仅清空五代 KV '%s' (严禁抹除四代原厂 BACKUP.BIN)",
          g4backup_store_path);
    return 0;
}

/* ========================================================================= */
/* 6. GOT 安装入口                                                            */
/* ========================================================================= */

static inline void g4backup_apply_got_slot(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    if (!mod_base || !new_fn) {
        return;
    }
    if (g4backup_custom_got_hook_cb) {
        g4backup_custom_got_hook_cb(mod_base, got_off, new_fn, label);
        return;
    }
    uintptr_t slot = mod_base + got_off;
    uintptr_t page = slot & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4_BACKUP_WARN: mprotect GOT %s (0x%lx) 失败 errno=%d", label, (unsigned long)slot, errno);
        return;
    }
    *(void **)slot = new_fn;
}

static inline void g4backup_install_hooks(uintptr_t app_base, uintptr_t mp5_base)
{
    pthread_mutex_lock(&g4backup_lock);
    (void)g4backup_load_locked();
    unsigned loaded_cnt = (unsigned)g4backup_kv_count;
    int boot_present = g4backup_store_present_at_boot;
    pthread_mutex_unlock(&g4backup_lock);

    if (g4backup_custom_got_hook_cb == NULL) {
        void *h_bk = dlopen("libbackup.so", RTLD_NOLOAD | RTLD_LAZY);
        void *srch = h_bk ? h_bk : RTLD_DEFAULT;

        if (!g4backup_orig_nread_multi)  g4backup_orig_nread_multi  = (g4backup_nread_multi_fn_t)dlsym(srch, "Backup_nread_multi");
        if (!g4backup_orig_nread)        g4backup_orig_nread        = (g4backup_nread_fn_t)dlsym(srch, "Backup_nread");
        if (!g4backup_orig_read)         g4backup_orig_read         = (g4backup_read_fn_t)dlsym(srch, "Backup_read");
        if (!g4backup_orig_read_4byte)   g4backup_orig_read_4byte   = (g4backup_read_4byte_fn_t)dlsym(srch, "Backup_read_4Byte");
        if (!g4backup_orig_get_datasize) g4backup_orig_get_datasize = (g4backup_get_datasize_fn_t)dlsym(srch, "Backup_get_datasize");
        if (!g4backup_orig_nread_attr)   g4backup_orig_nread_attr   = (g4backup_nread_attr_fn_t)dlsym(srch, "Backup_nread_setting_attr");
        if (!g4backup_orig_read_rst_attr)g4backup_orig_read_rst_attr= (g4backup_read_rst_attr_fn_t)dlsym(srch, "Backup_read_rst_attr");
        if (!g4backup_orig_write)        g4backup_orig_write        = (g4backup_write_fn_t)dlsym(srch, "Backup_write");
        if (!g4backup_orig_write_vsize)  g4backup_orig_write_vsize  = (g4backup_write_vsize_fn_t)dlsym(srch, "Backup_write_vsize");
        if (!g4backup_orig_write_attr)   g4backup_orig_write_attr   = (g4backup_write_attr_fn_t)dlsym(srch, "Backup_write_setting_attr");
        if (!g4backup_orig_sync_subsys)  g4backup_orig_sync_subsys  = (g4backup_sync_subsys_fn_t)dlsym(srch, "Backup_sync_subsystem");
        if (!g4backup_orig_sync_all)     g4backup_orig_sync_all     = (g4backup_sync_all_fn_t)dlsym(srch, "Backup_sync_all");
        if (!g4backup_orig_reset_subsys) g4backup_orig_reset_subsys = (g4backup_reset_subsys_fn_t)dlsym(srch, "Backup_reset_subsystem");
        if (!g4backup_orig_reset_all)    g4backup_orig_reset_all    = (g4backup_reset_all_fn_t)dlsym(srch, "Backup_reset_all");
    }

    if (app_base != 0u && g4backup_custom_got_hook_cb == NULL) {
        g4backup_set_pending_save_range(app_base, app_base + 0x0A000000u);
        pthread_mutex_lock(&g4backup_lock);
        g4backup_menu_id_map_ptr   = (const uint32_t *)(app_base + G4BACKUP_APPFW_OFF_MENU_ID_MAP);
        g4backup_menu_id_map_cnt   = G4BACKUP_APPFW_MENU_ID_COUNT;
        g4backup_menu_id_bkids_ptr = (const uint32_t *)(app_base + G4BACKUP_APPFW_OFF_MENU_ID_BKIDS);
        g4backup_menu_id_bkids_cnt = G4BACKUP_APPFW_MENU_ID_BKID_COUNT;
        g4backup_save_tbl_ptr      = (const g4backup_appfw_save_ent_t *)(app_base + G4BACKUP_APPFW_OFF_SAVE_TABLE);
        g4backup_save_tbl_cnt      = G4BACKUP_APPFW_SAVE_TABLE_COUNT;
        pthread_mutex_unlock(&g4backup_lock);
    }
    if (app_base != 0u) {
        g4backup_apply_got_slot(app_base, 0x0377acb8u, (void *)g4backup_hook_nread_multi,        "appFw.so GOT[Backup_nread_multi]");
        g4backup_apply_got_slot(app_base, 0x0377adb8u, (void *)g4backup_hook_nread_setting_attr, "appFw.so GOT[Backup_nread_setting_attr]");
        g4backup_apply_got_slot(app_base, 0x0377adbcu, (void *)g4backup_hook_sync_subsystem,     "appFw.so GOT[Backup_sync_subsystem]");
        g4backup_apply_got_slot(app_base, 0x0377ae84u, (void *)g4backup_hook_reset_subsystem,    "appFw.so GOT[Backup_reset_subsystem]");
        g4backup_apply_got_slot(app_base, 0x0377aea0u, (void *)g4backup_hook_write,              "appFw.so GOT[Backup_write]");
        g4backup_apply_got_slot(app_base, 0x0377af84u, (void *)g4backup_hook_sync_all,           "appFw.so GOT[Backup_sync_all]");
        g4backup_apply_got_slot(app_base, 0x0377b118u, (void *)g4backup_hook_read_rst_attr,      "appFw.so GOT[Backup_read_rst_attr]");
        g4backup_apply_got_slot(app_base, 0x0377b2e8u, (void *)g4backup_hook_nread,              "appFw.so GOT[Backup_nread]");
        g4backup_apply_got_slot(app_base, 0x0377b308u, (void *)g4backup_hook_read,               "appFw.so GOT[Backup_read]");
        g4backup_apply_got_slot(app_base, 0x0377b384u, (void *)g4backup_hook_reset_all,          "appFw.so GOT[Backup_reset_all]");
        g4backup_apply_got_slot(app_base, 0x0377b468u, (void *)g4backup_hook_write_vsize,        "appFw.so GOT[Backup_write_vsize]");
        g4backup_apply_got_slot(app_base, 0x0377b4e8u, (void *)g4backup_hook_write_setting_attr, "appFw.so GOT[Backup_write_setting_attr]");
    }

    if (mp5_base != 0u) {
        g4backup_apply_got_slot(mp5_base, 0x00284524u, (void *)g4backup_hook_get_datasize,       "libmp5.so GOT[Backup_get_datasize]");
        g4backup_apply_got_slot(mp5_base, 0x00284d58u, (void *)g4backup_hook_read,               "libmp5.so GOT[Backup_read]");
        g4backup_apply_got_slot(mp5_base, 0x00285968u, (void *)g4backup_hook_read_4byte,         "libmp5.so GOT[Backup_read_4Byte]");
        g4backup_apply_got_slot(mp5_base, 0x00285ab8u, (void *)g4backup_hook_nread,              "libmp5.so GOT[Backup_nread]");
        g4backup_apply_got_slot(mp5_base, 0x002864e8u, (void *)g4backup_hook_write,              "libmp5.so GOT[Backup_write]");
    }

    logf_("G4_BACKUP: 五代 0x02cf/0x02f9 KV 持久化覆写层挂载完成 (app=%p mp5=%p store='%s' loaded=%u boot_present=%d)",
          (void *)app_base, (void *)mp5_base, g4backup_store_path, loaded_cnt, boot_present);
}

/* ========================================================================= */
/* 7. 无线/蓝牙跨代隔离 KV 存取接口 (最长 4096B，绝不写 /setting/BACKUP.BIN)   */
/* ========================================================================= */

static inline int g4backup_wls_kv_put(uint32_t id, const void *data, uint16_t size)
{
    if (data == NULL || size == 0u || size > G4BACKUP_MAX_VAL_SIZE) {
        return -1;
    }
    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    g4backup_schema_record_locked(id, (uint32_t)size);
    int rc = g4backup_kv_upsert_locked(0u, id, size, data);
    int sync_flush = 0;
    if (rc == 0 && g4backup_dirty != 0) {
        if (g4backup_debounce_ms == 0u || g4backup_schedule_flush_locked() != 0) {
            sync_flush = 1;
        }
    }
    pthread_mutex_unlock(&g4backup_lock);
    if (sync_flush) {
        (void)g4backup_flush_if_dirty();
    }
    return rc;
}

static inline int g4backup_wls_kv_get(uint32_t id, void *out_buf, uint32_t max_len)
{
    if (out_buf == NULL || max_len == 0u) {
        return 0;
    }
    pthread_mutex_lock(&g4backup_lock);
    if (!g4backup_loaded) {
        (void)g4backup_load_locked();
    }
    const g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, id);
    if (e == NULL || e->size == 0u) {
        pthread_mutex_unlock(&g4backup_lock);
        return 0;
    }
    uint32_t n = ((uint32_t)e->size < max_len) ? (uint32_t)e->size : max_len;
    memcpy(out_buf, g4backup_entry_data_const(e), (size_t)n);
    pthread_mutex_unlock(&g4backup_lock);
    return (int)n;
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_BACKUP_H */
