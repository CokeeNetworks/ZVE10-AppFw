/**
 * @file test_bridge_media.c
 * @brief 单元测试：05_build_and_patch/g4host_bridge_media.h & g4host_bridge_usb.h (v34 全链路修复版)
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <sys/mman.h>

#define TEST_ASSERT(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "TEST_ASSERT FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        abort(); \
    } \
} while (0)

/* 模拟宿主工具函数 */
static char s_last_log[512] = {0};
static int  s_log_count     = 0;

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_log, sizeof(s_last_log), fmt, ap);
    va_end(ap);
    s_log_count++;
}

static int s_tramp_count = 0;
static int s_patch_jump_count = 0;

static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name)
{
    (void)va; (void)hook_fn; (void)name;
    s_tramp_count++;
    return (void *)(uintptr_t)(0x10000000u + (unsigned)s_tramp_count * 0x10u);
}

static void patch_thumb_jump(void *target, void *replacement, const char *name)
{
    (void)target; (void)replacement; (void)name;
    s_patch_jump_count++;
}

static int s_got_hook_count = 0;

static void hook_got_slot(uintptr_t fbase, uintptr_t got_off, void *new_fn, const char *label)
{
    (void)fbase; (void)got_off; (void)new_fn; (void)label;
    s_got_hook_count++;
}

#include "g4host_core_hook.h"
#include "g4host_bridge_ipc.h"
#include "g4host_bridge_media.h"
#include "g4host_bridge_usb.h"
#include "g4host_bridge_backup.h"
#include "g4host_astra_config.h"
#include "g4host_bridge_menu.h"
#include "g4host_bridge_net.h"
#include "g4host_bridge_wireless.h"
#define G4HOST_TOOL_DECLS
#include "g4host_bridge_isp.h"
#include "g4host_bridge_pwrsave.h"
#include "g4host_bridge_ui60.h"
#include "g4host_bridge_extras.h"

static uint32_t g_mock_input_last_g5_ev = 0u;
static uint32_t g_mock_input_last_g4_key = 0u;
static int      g_mock_input_last_g4_press = 0;

static int g5_send_internal_event(uint32_t ev_id)
{
    g_mock_input_last_g5_ev = ev_id;
    return 0;
}

static int g5_inject_g4_key(uint32_t g4_code, int is_press)
{
    g_mock_input_last_g4_key = g4_code;
    g_mock_input_last_g4_press = is_press;
    return 0;
}

#include "g4host_bridge_input.h"
#include "g4host_bridge_custom_menu.h"
#include "g4host_bridge_custom_menu_render.h"
#include "g4host_bridge_optics.h"

/* 测试可控硬件状态 */
static int         g_mock_sd_inserted   = 0;
static int         g_mock_sd_mounted    = 0;
static uint8_t g_mock_drive_flags = 0x25u;
static int         g_mock_fsys_err      = 0;
static int         g_mock_use_already_start_rpc = 0;
static uint32_t    g_mock_in_cb_calls   = 0;
static uint32_t    g_mock_in_ev[4]      = {0};
static uint32_t    g_mock_notify_slot1  = 0xffu;
static uint32_t    g_mock_notify_slot2  = 0xffu;
static const char *g_mock_real_dev      = "/dev/mmcaa";
static uint16_t    g_mock_real_dev_id   = 0xd110u; /* /dev/mmcaa */
static uintptr_t   g_mock_fake_app_base = 0u;

static void mock_infra_input_cb(int ch, void *ev_ptr)
{
    (void)ch;
    g_mock_in_cb_calls++;
    if (ev_ptr) {
        memcpy(g_mock_in_ev, ev_ptr, sizeof(g_mock_in_ev));
    }
}

/* 模拟四代 libInfraMediaDetect.so 0x11002 (GetInOutStatus) */
static int mock_query_inout_g4(uint32_t media_id, uint8_t *out_inserted, uint16_t *out_dev_id)
{
    if (out_inserted) *out_inserted = 0u;
    if (out_dev_id) *out_dev_id = 0u;

    /* 重要实证案例：四代 ThreadDefault 对 /nondev/simulate (0x4000) 恒返回 inserted=1！
     * 此桩用于检验 v29 是否彻底拒绝被 simulate 误导！ */
    if (media_id == 0x4000u) {
        if (out_inserted) *out_inserted = 1u;
        return 0;
    }
    if (media_id == 0x1000u) {
        if (g_mock_sd_inserted) {
            if (out_inserted) *out_inserted = 1u;
            if (out_dev_id) *out_dev_id = g_mock_real_dev_id;
        }
        return 0;
    }
    return -1;
}

static uint32_t g_mock_mount_mask = 1u;
static uint8_t g_mock_drive_letter = 'A';
static uint32_t g_mock_mount_calls;
static uint32_t mock_g4_get_mount_drives(void)
{
    return (g_mock_sd_inserted && g_mock_sd_mounted) ? g_mock_mount_mask : 0u;
}

static uint8_t mock_g4_get_drive_letter(const char *dev_name)
{
    TEST_ASSERT(dev_name != NULL && (uintptr_t)dev_name >= 0x10000u); /* 严防传小整数 0x1000/0x4000 SIGSEGV */
    if (g_mock_sd_inserted && g_mock_sd_mounted && strcmp(dev_name, g_mock_real_dev) == 0) {
        return g_mock_drive_letter;
    }
    return 0u;
}

static int mock_g4_fsys_mount(const char *dev_name, uint32_t mode, uint8_t *out_drv)
{
    TEST_ASSERT(dev_name != NULL && (uintptr_t)dev_name >= 0x10000u);
    (void)mode;
    ++g_mock_mount_calls;
    if (g_mock_sd_inserted && strcmp(dev_name, g_mock_real_dev) == 0) {
        if (g_mock_sd_mounted) {
            if (out_drv) *out_drv = 0x20u; /* BOOTPR_1:1604 */
            return (int)G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G4;
        }
        g_mock_sd_mounted = 1;
        if (out_drv) *out_drv = 'A';
        return 0;
    }
    return (int)0x80000030u;
}

static int mock_g4_fsys_get_drive_info(uint8_t drv_letter, void *g4_buf)
{
    if (g_mock_fsys_err != 0 || !g_mock_sd_inserted || !g_mock_sd_mounted || drv_letter != 'A') {
        return g_mock_fsys_err ? g_mock_fsys_err : -1;
    }
    uint8_t *b = (uint8_t *)g4_buf;
    memset(b, 0, 0x38u);
    b[0] = g_mock_drive_flags; b[1] = 0x00u; /* flags=0x25 -> b4=1,b5=0,b6=1,b7=1 */
    b[2] = 0x00u; b[3] = 0x83u; /* exFAT 0x8300 */
    memcpy(b + 0x0au, "SONY_SD_V29", 11u);
    b[0x24] = 0x78u; b[0x25] = 0x56u; b[0x26] = 0x34u; b[0x27] = 0x12u;
    return 0;
}

static int mock_g4_fsys_get_device_info(const char *dev_name, void *g4_buf)
{
    TEST_ASSERT(dev_name != NULL && (uintptr_t)dev_name >= 0x10000u);
    if (g_mock_fsys_err != 0 || !g_mock_sd_inserted || strcmp(dev_name, g_mock_real_dev) != 0) {
        return g_mock_fsys_err ? g_mock_fsys_err : -1;
    }
    uint8_t *b = (uint8_t *)g4_buf;
    memset(b, 0, 0x38u);
    b[0] = 0x25u; b[1] = 0x00u;
    b[2] = 0x00u; b[3] = 0x83u;
    memcpy(b + 0x0au, "SONY_SD_V29", 11u);
    b[0x24] = 0x78u; b[0x25] = 0x56u; b[0x26] = 0x34u; b[0x27] = 0x12u;
    return 0;
}

static int mock_g4_fsys_get_free_space(uint8_t drv_letter, void *g4_buf)
{
    if (g_mock_fsys_err != 0 || !g_mock_sd_inserted || !g_mock_sd_mounted || drv_letter != 'A') {
        return g_mock_fsys_err ? g_mock_fsys_err : -1;
    }
    /* 模拟 64GB SDXC: 512B/sector * 256 sectors/cluster = 128KB/cluster */
    uint32_t *w = (uint32_t *)g4_buf;
    w[0] = 500000u;
    w[1] = 400000u;
    w[2] = 390000u;
    w[3] = 512u;
    w[4] = 256u;
    w[5] = 0x20u;
    return 0;
}

static int mock_g4_fsys_mount4(const char *dev_name, uint32_t mode, uint8_t *out_drv, void *opt)
{
    (void)opt;
    return mock_g4_fsys_mount(dev_name, mode, out_drv);
}

static int mock_g4_fsys_find_first(const char *pattern, uint32_t attr, void *out_find_info)
{
    (void)attr;
    if (!g_mock_sd_inserted || !g_mock_sd_mounted) {
        return (int)0x80010002u;
    }
    if (pattern && strstr(pattern, "DATABASE.BIN") != NULL) {
        return 2; /* 未建库时正常返回 2 (ENOENT) */
    }
    if (out_find_info) {
        uint8_t *p = (uint8_t *)out_find_info;
        memset(p, 0, 0x30u);
        p[0x26u] = 0x10u; /* ATTR_DIRECTORY */
    }
    return 0;
}

static int g_mock_sd_mnt_is_mounted = 0;
static int g_mock_sd_mnt_dev_present = 1;
static int g_mock_sd_mnt_mount_calls = 0;
static int g_mock_sd_mnt_umount_calls = 0;

static int g_mock_mount_id = 17;
static int g_mock_umount_fail;
static int mock_sd_mount_id(void)
{
    return g_mock_sd_mnt_is_mounted ? g_mock_mount_id : 0;
}

static int mock_sd_mnt_is_mounted(void)
{
    return g_mock_sd_mnt_is_mounted;
}

static int mock_sd_mnt_dev_present(void)
{
    return g_mock_sd_mnt_dev_present;
}

static int mock_sd_mnt_mount_ro(void)
{
    g_mock_sd_mnt_mount_calls++;
    g_mock_sd_mnt_is_mounted = 1;
    return 0;
}

static int mock_sd_mnt_umount_detach(void)
{
    g_mock_sd_mnt_umount_calls++;
    if (g_mock_umount_fail) return -1;
    g_mock_sd_mnt_is_mounted = 0;
    return 0;
}

static const g4astra_sd_mnt_ops_t g_mock_sd_mnt_ops = {
    .is_mounted    = mock_sd_mnt_is_mounted,
    .dev_present   = mock_sd_mnt_dev_present,
    .mount_ro      = mock_sd_mnt_mount_ro,
    .mount_id = mock_sd_mount_id,
    .umount_detach = mock_sd_mnt_umount_detach
};

static int mock_g4_fsys_stat(const char *path, void *out_stat)
{
    if (!g_mock_sd_inserted || !g_mock_sd_mounted) {
        return (int)0x80010002u;
    }
    if (out_stat) {
        memset(out_stat, 0, 0x20u);
    }
    return (path && strstr(path, "DCIM") != NULL) ? 0 : 2;
}

static int g_mock_db_dir_created = 0;
static int g_mock_mkdir_calls = 0;
static char g_mock_last_mkdir[128];

static int mock_g4_fsys_mkdir(const char *path)
{
    if (!g_mock_sd_inserted || !g_mock_sd_mounted || !path) {
        return (int)0x80010002u;
    }
    g_mock_mkdir_calls++;
    snprintf(g_mock_last_mkdir, sizeof(g_mock_last_mkdir), "%s", path);
    if (strcmp(path, "A:/PRIVATE/DATABASE") == 0) {
        g_mock_db_dir_created = 1;
    }
    return 0;
}

static int mock_g4_fsys_open(const char *path, uint32_t *out_fd, uint32_t mode)
{
    if (!g_mock_sd_inserted || !g_mock_sd_mounted) {
        return (int)0x80010002u;
    }
    if (!path || !out_fd) {
        return (int)0x80000030u; /* NULL 参数错误（不得伪转为 0x80000051） */
    }
    if ((mode & 0x4u) != 0u && strstr(path, "DATABASE.BIN") != NULL && !g_mock_db_dir_created) {
        *out_fd = 0u;
        return (int)0x80000030u; /* 模拟四代路径缺父目录返回 0x80000030 */
    }
    *out_fd = strstr(path, "DATABASE.BIN") ? 0x202u : 0x101u;
    return 0;
}

static int mock_g4_fsys_chmod(const char *path, uint32_t mode)
{
    (void)mode;
    return (g_mock_sd_inserted && g_mock_sd_mounted && path) ? 0 : (int)0x80010002u;
}

static int mock_g4_fsys_read(uint32_t fd, void *buf, uint32_t len)
{
    (void)fd;
    if (!g_mock_sd_inserted || !g_mock_sd_mounted) {
        return -1;
    }
    if (buf && len > 0u) {
        memset(buf, 0x22, len);
    }
    return (int)len;
}

static int mock_g4_fsys_write(uint32_t fd, const void *buf, uint32_t len)
{
    (void)fd; (void)buf;
    if (!g_mock_sd_inserted || !g_mock_sd_mounted) {
        return -1;
    }
    return (int)len;
}

static int mock_g4_fsys_write_and_flush(uint32_t fd, const void *buf, uint32_t len)
{
    return mock_g4_fsys_write(fd, buf, len);
}

typedef struct {
    uintptr_t   mod_base;
    uintptr_t   got_off;
    void       *hook_fn;
    const char *label;
} mock_got_rec_t;

static mock_got_rec_t g_mock_got_recs[128];
static size_t         g_mock_got_rec_cnt = 0u;

static void mock_record_got_hook(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    if (g_mock_got_rec_cnt < 128u) {
        g_mock_got_recs[g_mock_got_rec_cnt].mod_base = mod_base;
        g_mock_got_recs[g_mock_got_rec_cnt].got_off  = got_off;
        g_mock_got_recs[g_mock_got_rec_cnt].hook_fn  = new_fn;
        g_mock_got_recs[g_mock_got_rec_cnt].label    = label;
    }
    g_mock_got_rec_cnt++;
}

/* Mock 原厂 Gen4 libbackup.so 桩函数与 Codec DMM 分配桩 */
static int      g_mock_g4_bk_read_calls       = 0;
static int      g_mock_g4_bk_write_calls      = 0;
static int      g_mock_g4_bk_sync_all_calls   = 0;
static int      g_mock_g4_bk_sync_sub_calls   = 0;
static int      g_mock_g4_bk_reset_sub_calls  = 0;
static int      g_mock_g4_bk_reset_all_calls  = 0;
static uint32_t g_mock_g4_bk_last_id          = 0u;
static uint32_t g_mock_g4_bk_last_subsys      = 0u;

static int mock_g4_bk_read(uint32_t id, void *buf)
{
    g_mock_g4_bk_read_calls++;
    g_mock_g4_bk_last_id = id;
    if (id == 0x003e0005u && buf != NULL) {
        memcpy(buf, "ZV-E10\0\0\0\0\0\0\0\0\0\0", 16u);
        return 16;
    }
    return -1;
}

static int mock_g4_bk_write(uint32_t subsys, uint32_t id, const void *data)
{
    (void)data;
    g_mock_g4_bk_write_calls++;
    g_mock_g4_bk_last_subsys = subsys;
    g_mock_g4_bk_last_id = id;
    return g4backup_is_g5_subsys(subsys) ? -1 : 0;
}

static int mock_g4_bk_sync_subsys(uint32_t subsys)
{
    g_mock_g4_bk_sync_sub_calls++;
    g_mock_g4_bk_last_subsys = subsys;
    return 0;
}

static int mock_g4_bk_sync_all(void)
{
    g_mock_g4_bk_sync_all_calls++;
    return 0;
}

static int mock_g4_bk_reset_subsys(uint32_t subsys, uint32_t arg1)
{
    (void)arg1;
    g_mock_g4_bk_reset_sub_calls++;
    g_mock_g4_bk_last_subsys = subsys;
    return 0;
}

static int mock_g4_bk_reset_all(uint32_t arg0)
{
    (void)arg0;
    g_mock_g4_bk_reset_all_calls++;
    return 0;
}

static uint32_t g_mock_dmm_fail_unit = 0u;
static uint8_t  g_mock_dmm_phys_buf[256];

static void *mock_codec_dmm_alloc(uint32_t unit_type, uint32_t a1, uint32_t cmd, uint32_t a3,
                                  void *out_unit, uint32_t flag, void *p_munmap)
{
    (void)a1; (void)a3; (void)flag; (void)p_munmap;
    if (cmd == 1u && (unit_type == 0x00000321u || unit_type == 0x000003ceu ||
                      unit_type == 0x000002beu || unit_type == 0x000002bcu ||
                      unit_type == 0x00000311u || unit_type == 0x00050b3fu) &&
        unit_type != g_mock_dmm_fail_unit) {
        if (out_unit) {
            uint8_t *uo = (uint8_t *)out_unit;
            memset(uo, 0, 0x60u);
            g4media_wr16(uo + 0x04u, (uint16_t)(unit_type & 0xfffu));
            g4media_wr32(uo + 0x0cu, unit_type);
        }
        return g_mock_dmm_phys_buf;
    }
    return NULL;
}

static int      g_mock_appfw_dmm_389_used   = 0;
static int      g_mock_appfw_dmm_50b3f_used = 0;
static int      g_mock_appfw_dmm_22d_used   = 0;
static int      g_mock_appfw_dmm_389_calls  = 0;
static int      g_mock_appfw_dmm_free_calls = 0;
static uint32_t g_mock_appfw_dmm_last_ut    = 0u;
static uint32_t g_mock_appfw_dmm_last_flag  = 0u;
static uint32_t g_mock_appfw_dmm_size_ut    = 0u;

static int mock_appfw_dmm_alloc_core(uint32_t unit_type, uint32_t flag, void *out_unit)
{
    g_mock_appfw_dmm_last_ut = unit_type;
    g_mock_appfw_dmm_last_flag = flag;
    if (out_unit) {
        uint8_t *uo = (uint8_t *)out_unit;
        g4media_wr32(uo + 0u, unit_type);
        g4media_wr32(uo + 4u, 0xffffu);
        g4media_wr32(uo + 8u, 0u);
        g4media_wr32(uo + 12u, 0u);
        g4media_wr32(uo + 16u, 0u);
    }
    if (unit_type == 0x00000389u) {
        g_mock_appfw_dmm_389_calls++;
        if (g_mock_appfw_dmm_389_used < 4) {
            int slot = ++g_mock_appfw_dmm_389_used;
            if (out_unit) {
                uint8_t *uo = (uint8_t *)out_unit;
                g4media_wr32(uo + 4u, (uint32_t)(0x3890u + (uint32_t)slot));
                g4media_wr32(uo + 8u, 0x40000000u + (uint32_t)slot * 0x00400000u);
                g4media_wr32(uo + 12u, 0x003fc000u);
            }
            return 0;
        }
        return -1023;
    }
    if (unit_type == 0x00050b3fu && g_mock_appfw_dmm_50b3f_used < 1) {
        ++g_mock_appfw_dmm_50b3f_used;
        if (out_unit) {
            uint8_t *uo = (uint8_t *)out_unit;
            g4media_wr32(uo + 4u, 0x5b3fu);
            g4media_wr32(uo + 8u, 0x41000000u);
            g4media_wr32(uo + 12u, 0x003fc000u);
        }
        return 0;
    }
    if (unit_type == 0x0000022du && g_mock_appfw_dmm_22d_used < 1) {
        ++g_mock_appfw_dmm_22d_used;
        if (out_unit) {
            uint8_t *uo = (uint8_t *)out_unit;
            g4media_wr32(uo + 4u, 0x22d1u);
            g4media_wr32(uo + 8u, 0x41400000u);
            g4media_wr32(uo + 12u, 0x003fc000u);
        }
        return 0;
    }
    if (unit_type == 0x000e0b00u) {
        if (out_unit) {
            uint8_t *uo = (uint8_t *)out_unit;
            g4media_wr32(uo + 4u, 0x0b00u);
            g4media_wr32(uo + 8u, 0x42000000u);
            g4media_wr32(uo + 12u, 0x00001000u);
        }
        return 0;
    }
    return -1023;
}

static int mock_appfw_dmm_free_core(uint32_t unit_handle, uint32_t mode)
{
    (void)mode;
    g_mock_appfw_dmm_free_calls++;
    uint16_t h = (uint16_t)(unit_handle & 0xffffu);
    if (h >= 0x3891u && h <= 0x3894u && g_mock_appfw_dmm_389_used > 0) {
        g_mock_appfw_dmm_389_used--;
    } else if (h == 0x5b3fu && g_mock_appfw_dmm_50b3f_used > 0) {
        g_mock_appfw_dmm_50b3f_used--;
    } else if (h == 0x22d1u && g_mock_appfw_dmm_22d_used > 0) {
        g_mock_appfw_dmm_22d_used--;
    }
    return 0;
}

static void mock_appfw_dmm_get_unit_size(const uint32_t *in_unit_type_ptr, uint32_t *out_pair)
{
    uint32_t ut = in_unit_type_ptr ? *in_unit_type_ptr : 0u;
    g_mock_appfw_dmm_size_ut = ut;
    if (out_pair) {
        if (ut == 0x00000389u || ut == 0x00050b3fu) {
            out_pair[0] = 0x003fc000u;
            out_pair[1] = 0u;
        } else {
            out_pair[0] = 0u;
            out_pair[1] = 1u;
        }
    }
}

static int g_mock_mpr_init_calls = 0;
static int g_mock_mpr_load_calls = 0;
static int g_mock_mpr_evt_calls  = 0;
static int g_mock_mpr_enter_rec_calls = 0;
static int g_mock_mpr_exit_rec_calls = 0;
static int g_mock_mpr_enter_rec_rc = 0;
static int g_mock_mpr_exit_rec_rc = 0;
static int g_mock_mpr_record_still_calls = 0;
static uint32_t g_mock_mpr_last_evt = 0u;
static uint32_t g_mock_mpr_last_evt_size = 0u;
static uint32_t g_mock_mpr_last_evt_words[4] = {0};

static int mock_real_mpr_init(const void *p)
{
    (void)p;
    g_mock_mpr_init_calls++;
    return 0;
}

static int mock_real_mpr_load(const void *p)
{
    (void)p;
    g_mock_mpr_load_calls++;
    return 0;
}

static int mock_real_mpr_set_issue_event(uint32_t evt_id, const void *param, uint32_t size)
{
    g_mock_mpr_evt_calls++;
    g_mock_mpr_last_evt = evt_id;
    g_mock_mpr_last_evt_size = size;
    memset(g_mock_mpr_last_evt_words, 0, sizeof(g_mock_mpr_last_evt_words));
    if (param && size > 0u) {
        size_t copy_n = size <= sizeof(g_mock_mpr_last_evt_words) ? size : sizeof(g_mock_mpr_last_evt_words);
        memcpy(g_mock_mpr_last_evt_words, param, copy_n);
    }
    return 0;
}

static int mock_real_mpr_enter_rec(const void *p)
{
    (void)p;
    g_mock_mpr_enter_rec_calls++;
    return g_mock_mpr_enter_rec_rc;
}

static int mock_real_mpr_exit_rec(const void *p)
{
    (void)p;
    g_mock_mpr_exit_rec_calls++;
    return g_mock_mpr_exit_rec_rc;
}

static int mock_real_mpr_record_still(const void *in_param, void *out_param)
{
    (void)in_param;
    g_mock_mpr_record_still_calls++;
    if (out_param) {
        g4media_wr32((uint8_t *)out_param, 0x12345678u);
    }
    return 7;
}

/* 模拟五代 InitMedia (受 G4MEDIA_OFF_INIT_FLAG_SLOT1_INSN 补丁控制！) */
static void mock_orig_init_media_g4(void)
{
    TEST_ASSERT(g_mock_fake_app_base != 0u);
    *(uint32_t *)(g_mock_fake_app_base + G4MEDIA_OFF_MEDIA_CNT) = 4u;
    g4media_tbl_entry_t *tbl = (g4media_tbl_entry_t *)(g_mock_fake_app_base + G4MEDIA_OFF_MEDIA_TBL);
    memset(tbl, 0, sizeof(*tbl) * 4u);

    uint16_t slot1_imm = *(const uint16_t *)(g_mock_fake_app_base + G4MEDIA_OFF_INIT_FLAG_SLOT1_INSN + 2u);
    int patched_to_48 = (slot1_imm == 0x30a8u);

    /* [0] SIMULATE 0x4000 (flags[0x27]=1 -> 模拟原代码若看0x27会判type=2) */
    tbl[0].media_id   = 0x4000u;
    tbl[0].ev_attr    = 0u;
    tbl[0].media_type = 2u;
    tbl[0].handle     = 0x40000001u;

    /* [1] 真实 Slot1 0x1000: 若 InitMedia 未打 0x48 补丁则误判为 type=3，打补丁后正确判为 type=0 */
    tbl[1].media_id   = 0x1000u;
    tbl[1].ev_attr    = 1u;
    tbl[1].media_type = patched_to_48 ? 0u : 3u;
    tbl[1].handle     = 0x40000002u;

    /* [2] PC_APP 0x3001 */
    tbl[2].media_id   = 0x3001u;
    tbl[2].ev_attr    = 2u;
    tbl[2].media_type = 3u;
    tbl[2].handle     = 0x40000003u;

    /* [3] 无效 Slot2 0x1010 */
    tbl[3].media_id   = 0x1010u;
    tbl[3].ev_attr    = 3u;
    tbl[3].media_type = 3u;
    tbl[3].handle     = 0x40000004u;
}

static int mock_orig_rpc_11000(void *param_in, uint32_t *status_out)
{
    uint32_t slot = param_in ? *(const uint32_t *)param_in : 0u;
    if (status_out) {
        if (g_mock_use_already_start_rpc && slot == 0x1000u) {
            *status_out = G4MEDIA_ERR_ALREADY_STARTED_G5; /* 22 */
        } else {
            *status_out = G4MEDIA_ERR_UNSUPPORTED_G5; /* 27 */
        }
    }
    return 0;
}

/* 模拟真实四代 libObj.so GetMediaInfo (静态属性表永远 valid=1，即使空卡槽!) */
static void mock_orig_get_media_info_g4(g4media_get_info_in_t *in, g4media_get_info_out_t *out)
{
    TEST_ASSERT(in != NULL && in->out_dev_name != NULL);
    memset(out, 0, sizeof(*out));
    if (in->media_id == 0x1000u) {
        out->err = 0u;
        out->valid = 1u;
        out->dev_type = 0u; /* Gen4 未设 Gen5 flags[0x08] */
        out->flags[G4MEDIA_ATTR_USE_FSYS] = 1u;
        out->flags[G4MEDIA_ATTR_USE_MEDIAMOUNT] = 1u;
        out->flags[G4MEDIA_ATTR_MOVIESTILL] = 1u;
        out->flags[G4MEDIA_ATTR_REMOVABLEMEDIA1] = 1u;
        out->flags[G4MEDIA_ATTR_REMOVABLE] = 1u;
        out->flags[G4MEDIA_ATTR_ADJ_SLOT_1_G4] = 1u;
        snprintf(in->out_dev_name, 21u, "%s", "/dev/mmca");
    } else if (in->media_id == 0x4000u) {
        out->err = 0u;
        out->valid = 1u;
        out->dev_type = 3u;
        out->flags[G4MEDIA_ATTR_SIMULATE] = 1u;
        out->flags[G4MEDIA_ATTR_USE_FSYS] = 1u;
        snprintf(in->out_dev_name, 21u, "%s", "/nondev/simulate");
    } else {
        out->err = G4MEDIA_ERR_UNSUPPORTED_G5;
    }
}

static void mock_orig_mount_already(uint32_t *media_id_in, uint32_t *status_out)
{
    (void)media_id_in;
    if (status_out) *status_out = G4MEDIA_ERR_ALREADY_MOUNT_G5; /* 0x24 */
}

static void mock_orig_get_status_zero(uint32_t *media_id_in, g4media_get_status_out_t *out)
{
    (void)media_id_in;
    memset(out, 0, sizeof(*out));
    out->status = 27u;
}

static void mock_orig_cmd11009(uint32_t *media_id_in, g4media_cmd11009_out_t *out)
{
    (void)media_id_in;
    memset(out, 0, sizeof(*out));
    out->status = G4MEDIA_ERR_UNSUPPORTED_G5;
}

static void mock_orig_cmd11008(g4media_cmd11008_in_t *in, uint32_t *status_out)
{
    if (in && in->out_name) in->out_name[0] = '\0';
    if (status_out) *status_out = G4MEDIA_ERR_UNSUPPORTED_G5;
}

static void mock_orig_fsys_mount_g4(g4media_fsys_mount_in_t *in, g4media_fsys_mount_out_t *out)
{
    uint8_t drv = 0u;
    int rc = mock_g4_fsys_mount(in ? in->dev_name : NULL, (in && in->rw_flag) ? 0x300u : 0x100u, &drv);
    out->status = g4media_conv_fsys_err(rc);
    out->drv_letter = drv;
}

static void mock_orig_fsys_get_drv_letter(g4media_fsys_devname_in_t *in, uint8_t *out_drv)
{
    *out_drv = mock_g4_get_drive_letter(in ? in->dev_name : NULL);
}

static void mock_orig_notify(void *self, uint32_t slot1, uint32_t slot2)
{
    (void)self;
    g_mock_notify_slot1 = slot1;
    g_mock_notify_slot2 = slot2;
}

static int      g_mock_dmm_alloc_calls = 0;
static int      g_mock_dmm_close_calls = 0;
static uint32_t g_mock_dmm_last_close_handle = 0u;
static int      g_mock_dcf_remain_calls = 0;
static int      g_mock_get_movie_remain_calls = 0;
static int      g_mock_set_movie_rec_param_calls = 0;
static int      g_mock_get_movie_rec_param_calls = 0;
static int      g_mock_set_playback_param_calls = 0;
static int      g_mock_calc_movie_remain_calls = 0;
static int      g_mock_sidb_get_remain_calls = 0;
static uint8_t  g_mock_last_movie_rec_param[G4MEDIA_MOVIE_REC_PARAM_SIZE] = {0};
static uint8_t  g_mock_last_movie_remain_in[G4MEDIA_MOVIE_REMAIN_IN_SIZE] = {0};
static uint8_t  g_mock_seed_get_movie_rec_param[G4MEDIA_MOVIE_REC_PARAM_SIZE] = {0};

static void *mock_orig_dmm_alloc_null(uint32_t unit_type, uint32_t a1, uint32_t cmd, uint32_t a3,
                                      void *out_unit, uint32_t flag, void *p_munmap)
{
    (void)unit_type; (void)a1; (void)cmd; (void)a3; (void)out_unit; (void)flag; (void)p_munmap;
    g_mock_dmm_alloc_calls++;
    return NULL;
}

static int mock_orig_dmm_close_and_free(uint32_t unit_handle)
{
    g_mock_dmm_close_calls++;
    g_mock_dmm_last_close_handle = unit_handle;
    return 0;
}

static int mock_orig_dcf_load(uint32_t slot_idx, uint32_t enable, const void *dir_str, uint32_t r3, uint32_t sp0)
{
    (void)slot_idx; (void)enable; (void)dir_str; (void)r3; (void)sp0;
    return 0;
}

static uint32_t mock_orig_dcf_remain(const void *slot_mask_arr, uint32_t mode, void *out_arr)
{
    (void)slot_mask_arr; (void)mode; (void)out_arr;
    g_mock_dcf_remain_calls++;
    return 42u;
}

static int mock_orig_get_movie_remain(const void *in_param, void *out_param)
{
    g_mock_get_movie_remain_calls++;
    if (in_param) {
        memcpy(g_mock_last_movie_remain_in, in_param, sizeof(g_mock_last_movie_remain_in));
    }
    if (out_param) {
        g4media_wr32((uint8_t *)out_param + 0x00u, 0u);
        g4media_wr32((uint8_t *)out_param + 0x04u, 75u);
    }
    return 0;
}

static int mock_orig_set_movie_rec_param(const void *param)
{
    g_mock_set_movie_rec_param_calls++;
    if (param) {
        memcpy(g_mock_last_movie_rec_param, param, sizeof(g_mock_last_movie_rec_param));
    }
    return 0;
}

static int mock_orig_get_movie_rec_param(void *out_param)
{
    g_mock_get_movie_rec_param_calls++;
    if (out_param) {
        memcpy(out_param, g_mock_seed_get_movie_rec_param, sizeof(g_mock_seed_get_movie_rec_param));
    }
    return 0;
}

static int mock_orig_set_playback_param(const void *param)
{
    (void)param;
    g_mock_set_playback_param_calls++;
    return 0;
}

static int mock_orig_get_movie_rec_status_internal(void *out_param)
{
    if (out_param) {
        memset(out_param, 0, 0x88u);
        g4media_wr32((uint8_t *)out_param + 0x10u, 88u);
        g4media_wr32((uint8_t *)out_param + 0x50u, 0x1u);
    }
    return 0;
}

static int mock_record_time(g4media_mov_remain_in_val_t in, uint32_t *out)
{
    if (in.w[0]) return 11;
    if (out) *out = 18662u;
    return 0;
}

static int mock_orig_calc_movie_remain(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    (void)a0; (void)a1; (void)a2; (void)a3;
    g_mock_calc_movie_remain_calls++;
    return 0;
}

static int mock_orig_sidb_get_remain(uint32_t slot_id, uint32_t content_type, uint32_t *out_remain)
{
    (void)slot_id; (void)content_type;
    g_mock_sidb_get_remain_calls++;
    if (out_remain) *out_remain = 1234u;
    return 0;
}

static void reset_bridge_state(void)
{
    g4media_bridge_initialized = 0u;
    g4media_injected_mask = 0u;
    g4media_recheck_slot1 = 0u;
    g4media_write_epoch = g4media_verified_epoch = 0u;
    g4media_slot1_media_id = G4MEDIA_G4_MEDIA_ID_SD_DEFAULT;
    g4media_simulate_media_id = 0u;
    memset(&g4media_g4_fsys, 0, sizeof(g4media_g4_fsys));
    memset(g4media_dev_cache, 0, sizeof(g4media_dev_cache));
    g4media_custom_input_cb = NULL;
    g4media_custom_query_inout = NULL;
    g4media_orig_init_media = NULL;
    g4media_orig_get_media_info = NULL;
    g4media_orig_rpc_11000 = NULL;
    g4media_orig_rpc_12001 = NULL;
    g4media_orig_rpc_12002 = NULL;
    g4media_orig_mount = NULL;
    g4media_orig_get_status = NULL;
    g4media_orig_cmd_11009 = NULL;
    g4media_orig_cmd_11008 = NULL;
    g4media_orig_fsys_mount = NULL;
    g4media_orig_fsys_get_drv_letter = NULL;
    g4media_orig_fsys_get_drive_info = NULL;
    g4media_orig_fsys_get_device_info = NULL;
    g4media_orig_fsys_get_free_space = NULL;
    g4media_orig_fsys_get_free_space2 = NULL;
    g4media_orig_notify_media_status = NULL;
    g4media_orig_mpr_init = NULL;
    g4media_orig_mpr_load = NULL;
    g4media_orig_mpr_set_issue_event = NULL;
    g4media_orig_mpr_get_movie_remain = NULL;
    g4media_orig_mpr_set_movie_rec_param = NULL;
    g4media_orig_mpr_get_movie_rec_param = NULL;
    g4media_orig_mpr_set_playback_param = NULL;
    g4media_orig_mpr_enter_rec = NULL;
    g4media_orig_mpr_exit_rec = NULL;
    g4media_orig_mpr_record_still = NULL;
    g4media_orig_mpr_get_movie_rec_status_internal = NULL;
    g4media_orig_calc_movie_remain = NULL;
    g4media_orig_sidb_get_remain = NULL;
    g4media_orig_dmm_alloc_core = NULL;
    g4media_orig_dmm_close_and_free = NULL;
    g4media_orig_dcf_load = NULL;
    g4media_orig_dcf_remain_folders = NULL;
    g4media_mp5_base = 0u;
    g4media_cfys_log_budget = 256u;
    g4media_movie_diag_budget = 96u;
    g4media_drive_raw_logged = 0u;
    memset(g4media_dmm_slots, 0, sizeof(g4media_dmm_slots));
    g_mock_mpr_init_calls = 0;
    g_mock_mpr_load_calls = 0;
    g_mock_mpr_evt_calls = 0;
    g_mock_mpr_enter_rec_calls = 0;
    g_mock_mpr_exit_rec_calls = 0;
    g_mock_mpr_enter_rec_rc = 0;
    g_mock_mpr_exit_rec_rc = 0;
    g_mock_mpr_record_still_calls = 0;
    g_mock_mpr_last_evt = 0u;
    g_mock_mpr_last_evt_size = 0u;
    memset(g_mock_mpr_last_evt_words, 0, sizeof(g_mock_mpr_last_evt_words));
    g_mock_dmm_alloc_calls = 0;
    g_mock_dmm_close_calls = 0;
    g_mock_dmm_last_close_handle = 0u;
    g_mock_dcf_remain_calls = 0;
    g_mock_get_movie_remain_calls = 0;
    g_mock_set_movie_rec_param_calls = 0;
    g_mock_get_movie_rec_param_calls = 0;
    g_mock_set_playback_param_calls = 0;
    g_mock_calc_movie_remain_calls = 0;
    g_mock_sidb_get_remain_calls = 0;
    memset(g_mock_last_movie_rec_param, 0, sizeof(g_mock_last_movie_rec_param));
    memset(g_mock_last_movie_remain_in, 0, sizeof(g_mock_last_movie_remain_in));
    memset(g_mock_seed_get_movie_rec_param, 0, sizeof(g_mock_seed_get_movie_rec_param));
    g_mock_in_cb_calls = 0u;
    memset(g_mock_in_ev, 0, sizeof(g_mock_in_ev));
    g_g4usb_cached_slot1_media_id = 0x1000u;
    g_g4usb_cached_simulate_media_id = 0u;
    g_g4usb_real_media_seen = 0;
    s_tramp_count = 0;
    s_patch_jump_count = 0;
}

static uint32_t g_mock_usb_attr8_id  = 0u;
static uint32_t g_mock_usb_attr48_id = 0x1000u;
static uint32_t g_mock_usb_attr42_id = 0u;
static uint32_t g_mock_usb_attr49_id = 0u;
static uint32_t g_mock_usb_attr27_id = 0x4000u;
static uint32_t g_mock_msc_last_req[4] = {0};
static int      g_mock_msc_calls = 0;
static int      g_mock_msc_rc = 0;
static uint32_t g_mock_msc_out_err = 0u;

static int mock_g4usb_get_media_by_attr(uint32_t *attr_in, uint32_t *resp_0x48)
{
    uint32_t attr = attr_in ? *attr_in : 0u;
    memset(resp_0x48, 0, 0x48u);
    if (attr == 8u && g_mock_usb_attr8_id != 0u) {
        resp_0x48[0] = 1u;
        resp_0x48[1] = g_mock_usb_attr8_id;
    } else if (attr == 0x48u && g_mock_usb_attr48_id != 0u) {
        resp_0x48[0] = 1u;
        resp_0x48[1] = g_mock_usb_attr48_id;
    } else if (attr == 0x42u && g_mock_usb_attr42_id != 0u) {
        /* 模拟 Gen4 REMOVABLEMEDIA1 同时返回 simulate(0x4000) 与 Slot1(g_mock_usb_attr42_id) */
        resp_0x48[0] = 2u;
        resp_0x48[1] = g_mock_usb_attr27_id;
        resp_0x48[2] = g_mock_usb_attr42_id;
    } else if (attr == 0x49u && g_mock_usb_attr49_id != 0u) {
        resp_0x48[0] = 1u;
        resp_0x48[1] = g_mock_usb_attr49_id;
    } else if (attr == 0x27u && g_mock_usb_attr27_id != 0u) {
        resp_0x48[0] = 1u;
        resp_0x48[1] = g_mock_usb_attr27_id;
    } else if (attr == 0x23u) {
        resp_0x48[0] = 1u;
        resp_0x48[1] = 0x3001u;
    } else if (attr == 9u) {
        resp_0x48[0] = 0u;
        resp_0x48[17] = 1u;
    }
    return 0;
}

static int mock_g4usb_msc_configure(void *a0, void *out)
{
    uint32_t *media_req = (uint32_t *)a0;
    g_mock_msc_calls++;
    if (media_req) {
        memcpy(g_mock_msc_last_req, media_req, sizeof(g_mock_msc_last_req));
    }
    if (out) {
        *(uint32_t *)out = g_mock_msc_out_err;
    }
    return g_mock_msc_rc;
}

static void test_backup_release_wo_lens_default_and_user_override(void)
{
    const char *kv_path = "g5_backup_nolens_test.kv";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    /* Case 1: 首次开机无 KV 记录 -> 虚拟默认 0 (ENABLE)，不污染 KV 且仍触发 save overlay */
    uint8_t val = 0xffu;
    int from_kv = -1;
    TEST_ASSERT(g4backup_read_effective_release_wo_lens(&val, &from_kv) == 0);
    TEST_ASSERT(val == 0u && from_kv == 0);
    TEST_ASSERT(g4backup_dirty == 0 && g4backup_kv_count == 0u);

    enum { N_SAVE = 2050 };
    uint32_t *save_ids = (uint32_t *)calloc(N_SAVE + 1u, sizeof(uint32_t));
    uint8_t  *save_vals = (uint8_t *)calloc(N_SAVE, sizeof(uint8_t));
    void    **save_bufs = (void **)calloc(N_SAVE, sizeof(void *));
    uint32_t *save_sizes = (uint32_t *)calloc(N_SAVE, sizeof(uint32_t));
    TEST_ASSERT(save_ids && save_vals && save_bufs && save_sizes);

    save_ids[0] = G4BACKUP_BKID_RELEASE_WO_LENS;
    save_bufs[0] = &save_vals[0];
    save_sizes[0] = 1u;
    for (size_t i = 1u; i < N_SAVE; i++) {
        save_ids[i] = 0x02cf1000u + (uint32_t)i;
        save_bufs[i] = &save_vals[i];
        save_sizes[i] = 1u;
    }
    save_ids[N_SAVE] = 0u;

    TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);
    /* 模拟 appFw 填充出厂默认 DISABLE(1) */
    save_vals[0] = 1u;
    uint32_t mr_ids[2] = { 0x02cf2000u, 0u };
    uint8_t mr_v = 0u;
    void *mr_bufs[1] = { &mr_v };
    uint32_t mr_sz[1] = { 1u };
    (void)g4backup_hook_nread_multi(mr_ids, mr_bufs, mr_sz);
    TEST_ASSERT(save_vals[0] == 0u);

    uint8_t b = 0xffu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_RELEASE_WO_LENS, &b, 1u) == 1 && b == 0u);
    TEST_ASSERT(g4backup_dirty == 0 && g4backup_kv_count == 0u);

    /* Case 2: 用户经菜单改为 DISABLE(1) -> 重启后 KV 胜出 */
    uint8_t one = 1u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_RELEASE_WO_LENS, &one) == 0);
    TEST_ASSERT(g4backup_hook_sync_subsystem(0x02cfu) == 0);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    TEST_ASSERT(g4backup_read_effective_release_wo_lens(&val, &from_kv) == 0);
    TEST_ASSERT(val == 1u && from_kv == 1);
    save_vals[0] = 0u;
    TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);
    save_vals[0] = 0u; /* 故意置 0 验证 KV=1 叠写生效 */
    (void)g4backup_hook_nread_multi(mr_ids, mr_bufs, mr_sz);
    TEST_ASSERT(save_vals[0] == 1u);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_RELEASE_WO_LENS, &b, 1u) == 1 && b == 1u);

    /* Case 3: 用户改回 ENABLE(0) -> 重启后持久化保留为 0 且 from_kv == 1 */
    uint8_t zero = 0u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_RELEASE_WO_LENS, &zero) == 0);
    TEST_ASSERT(g4backup_hook_sync_subsystem(0x02cfu) == 0);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    TEST_ASSERT(g4backup_read_effective_release_wo_lens(&val, &from_kv) == 0);
    TEST_ASSERT(val == 0u && from_kv == 1);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_RELEASE_WO_LENS, &b, 1u) == 1 && b == 0u);

    free(save_ids);
    free(save_vals);
    free(save_bufs);
    free(save_sizes);
    (void)unlink(kv_path);
}

static void test_backup_disp_histogram_default_and_user_override(void)
{
    const char *kv_path = "/tmp/test_g5_backup_hist_f3.kv";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    /* Case 1: 首次开机无 KV 记录 -> 虚拟默认 0 (VALID)，save overlay 与 nread 均返回 0 且不写脏盘 */
    enum { N_SAVE = 2050 };
    uint32_t *save_ids = (uint32_t *)calloc(N_SAVE + 1u, sizeof(uint32_t));
    uint8_t  *save_vals = (uint8_t *)calloc(N_SAVE, sizeof(uint8_t));
    void    **save_bufs = (void **)calloc(N_SAVE, sizeof(void *));
    uint32_t *save_sizes = (uint32_t *)calloc(N_SAVE, sizeof(uint32_t));
    TEST_ASSERT(save_ids && save_vals && save_bufs && save_sizes);

    save_ids[0] = G4BACKUP_BKID_VALID_DISP_HISTOGRAM;
    save_bufs[0] = &save_vals[0];
    save_sizes[0] = 1u;
    for (size_t i = 1u; i < N_SAVE; i++) {
        save_ids[i] = 0x02cf1400u + (uint32_t)i;
        save_bufs[i] = &save_vals[i];
        save_sizes[i] = 1u;
    }
    save_ids[N_SAVE] = 0u;

    TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);
    save_vals[0] = 1u; /* 模拟 appFw 填充出厂 INVALID(1) */
    uint32_t mr_ids[2] = { 0x02cf2400u, 0u };
    uint8_t mr_v = 0u;
    void *mr_bufs[1] = { &mr_v };
    uint32_t mr_sz[1] = { 1u };
    (void)g4backup_hook_nread_multi(mr_ids, mr_bufs, mr_sz);
    TEST_ASSERT(save_vals[0] == 0u);

    uint8_t b = 0xffu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_VALID_DISP_HISTOGRAM, &b, 1u) == 1 && b == 0u);
    TEST_ASSERT(g4backup_dirty == 0 && g4backup_kv_count == 0u);

    /* Case 2: disp_histogram=0 禁用默认覆写后 -> 无 KV 时不再拦截 nread，也不覆写 save_vals[0] */
    g4backup_set_disp_histogram_default(0);
    b = 0xffu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_VALID_DISP_HISTOGRAM, &b, 1u) == -1);
    TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);
    save_vals[0] = 1u;
    (void)g4backup_hook_nread_multi(mr_ids, mr_bufs, mr_sz);
    TEST_ASSERT(save_vals[0] == 1u);

    /* Case 3: 恢复默认使能并由用户写入 INVALID(1) -> 重启后 KV=1 胜过虚拟默认 0 */
    g4backup_set_disp_histogram_default(1);
    uint8_t one = 1u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_VALID_DISP_HISTOGRAM, &one) == 0);
    TEST_ASSERT(g4backup_hook_sync_subsystem(0x02cfu) == 0);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    save_vals[0] = 0u;
    TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);
    save_vals[0] = 0u;
    (void)g4backup_hook_nread_multi(mr_ids, mr_bufs, mr_sz);
    TEST_ASSERT(save_vals[0] == 1u);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_VALID_DISP_HISTOGRAM, &b, 1u) == 1 && b == 1u);

    free(save_ids);
    free(save_vals);
    free(save_bufs);
    free(save_sizes);
    (void)unlink(kv_path);
}

/* =========================================================================
 * 新增测试 25~27：Backup KV 脏标记/边界、AVBBC/DMM 边界、WBI 电源符号与关机状态机
 * ========================================================================= */

static void test_backup_kv_dirty_heap_and_corruption(void)
{
    const char *kv_path = "/tmp/test_g4backup_dirty_edge.bin";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    /* 25a. 干净态 flush 返回 0 且不创建文件 */
    TEST_ASSERT(g4backup_dirty == 0);
    TEST_ASSERT(g4backup_flush_if_dirty() == 0);
    TEST_ASSERT(access(kv_path, F_OK) != 0);

    /* 25b. 非法参数拒绝（NULL、size=0、超 MAX_VAL_SIZE） */
    uint8_t dummy = 1u;
    pthread_mutex_lock(&g4backup_lock);
    TEST_ASSERT(g4backup_kv_upsert_locked(0u, 0x02cf9001u, 1u, NULL) == -1);
    TEST_ASSERT(g4backup_kv_upsert_locked(0u, 0x02cf9001u, 0u, &dummy) == -1);
    TEST_ASSERT(g4backup_kv_upsert_locked(0u, 0x02cf9001u, G4BACKUP_MAX_VAL_SIZE + 1u, &dummy) == -1);
    TEST_ASSERT(g4backup_dirty == 0);

    /* 25c. 大值 (>16B) 走 heap_val，再缩回 inline_val (<=16B) 释放 heap_val */
    uint8_t big_val[64];
    for (size_t i = 0; i < sizeof(big_val); i++) big_val[i] = (uint8_t)(0xA0u + (i & 0x1fu));
    TEST_ASSERT(g4backup_kv_upsert_locked(0u, 0x02cf9002u, sizeof(big_val), big_val) == 0);
    TEST_ASSERT(g4backup_dirty == 1);
    g4backup_kv_entry_t *e = g4backup_kv_find_locked(0u, 0x02cf9002u);
    TEST_ASSERT(e != NULL && e->heap_val != NULL && e->size == 64u);

    /* 同值覆写不重复置脏 */
    g4backup_dirty = 0;
    TEST_ASSERT(g4backup_kv_upsert_locked(0u, 0x02cf9002u, sizeof(big_val), big_val) == 0);
    TEST_ASSERT(g4backup_dirty == 0);

    /* 缩回内联值应释放 heap_val 并置脏 */
    uint8_t small_val[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
    TEST_ASSERT(g4backup_kv_upsert_locked(0u, 0x02cf9002u, sizeof(small_val), small_val) == 0);
    TEST_ASSERT(g4backup_dirty == 1);
    e = g4backup_kv_find_locked(0u, 0x02cf9002u);
    TEST_ASSERT(e != NULL && e->heap_val == NULL && e->size == 4u);

    /* 再写入另一条大值保留于磁盘 */
    TEST_ASSERT(g4backup_kv_upsert_locked(1u, 0x02cf9003u, sizeof(big_val), big_val) == 0);
    pthread_mutex_unlock(&g4backup_lock);

    /* 25d. 脏标记落盘后清零，且重载完整一致 */
    TEST_ASSERT(g4backup_flush_if_dirty() == 0);
    TEST_ASSERT(g4backup_dirty == 0);
    TEST_ASSERT(access(kv_path, F_OK) == 0);

    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    uint8_t rd_small[4] = {0}, rd_big[64] = {0};
    TEST_ASSERT(g4backup_hook_nread(0x02cf9002u, rd_small, 4u) == 4);
    TEST_ASSERT(memcmp(rd_small, small_val, 4u) == 0);
    pthread_mutex_lock(&g4backup_lock);
    const g4backup_kv_entry_t *e2 = g4backup_kv_find_locked(1u, 0x02cf9003u);
    TEST_ASSERT(e2 != NULL && e2->size == 64u && memcmp(g4backup_entry_data_const(e2), big_val, 64u) == 0);
    TEST_ASSERT(g4backup_dirty == 0);
    pthread_mutex_unlock(&g4backup_lock);

    /* 25e. CRC32 单字节翻转篡改保护 */
    FILE *fp = fopen(kv_path, "r+b");
    TEST_ASSERT(fp != NULL);
    TEST_ASSERT(fseek(fp, -1, SEEK_END) == 0);
    int last_b = fgetc(fp);
    TEST_ASSERT(last_b != EOF);
    TEST_ASSERT(fseek(fp, -1, SEEK_END) == 0);
    fputc(last_b ^ 0xFF, fp);
    fclose(fp);

    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    TEST_ASSERT(g4backup_hook_nread(0x02cf9002u, rd_small, 4u) == -1);
    (void)unlink(kv_path);
    (void)rd_big;
}

static void test_avbbc_and_dmm_boundaries(void)
{
    /* 26a. AVBBC 空指针、virt_buf=NULL、幂等二次调用及未知命令边界 */
    TEST_ASSERT(g4media_translate_avbbc_send(NULL, NULL) == 0);

    uint8_t pm[0x24], vbuf[0x40];
    memset(pm, 0, sizeof(pm));
    memset(vbuf, 0, sizeof(vbuf));
    g4media_wr16(pm + 0x02u, 0u);
    g4media_wr32(pm + 0x08u, 0x40u);
    g4media_wr32(pm + 0x1cu, 0x0230u);
    /* virt_buf == NULL 时应安全缩包长而不解引用 NULL */
    TEST_ASSERT(g4media_translate_avbbc_send(pm, NULL) == 1);
    TEST_ASSERT(g4media_rd32(pm + 0x08u) == 0x34u);
    /* 再次调用因 payload_sz 已为 0x34，必须幂等返回 0 */
    TEST_ASSERT(g4media_translate_avbbc_send(pm, vbuf) == 0);
    TEST_ASSERT(g4media_rd32(pm + 0x08u) == 0x34u);

    /* BgmStart 错误包长不触发翻译 */
    g4media_wr16(pm + 0x02u, 1u);
    g4media_wr32(pm + 0x08u, 0x20u);
    TEST_ASSERT(g4media_translate_avbbc_send(pm, vbuf) == 0 && g4media_rd32(pm + 0x08u) == 0x20u);

    /* 26b. DMM 0x660 满槽分配、超限拒绝与重复释放安全保护 */
    reset_bridge_state();
    g4media_orig_dmm_alloc_core = mock_orig_dmm_alloc_null;
    g4media_orig_dmm_close_and_free = NULL;

    /* out_unit == NULL 或 cmd != 1 应直接返回 NULL */
    uint8_t uo[0x60];
    TEST_ASSERT(g4media_hook_dmm_alloc_core(G4MEDIA_DMM_DCF_UNIT_TYPE, 0u, 1u, 0u, NULL, 0u, NULL) == NULL);
    TEST_ASSERT(g4media_hook_dmm_alloc_core(G4MEDIA_DMM_DCF_UNIT_TYPE, 0u, 2u, 0u, uo, 0u, NULL) == NULL);

    uint16_t handles[G4MEDIA_DMM_MAX_SLOTS];
    for (size_t i = 0; i < G4MEDIA_DMM_MAX_SLOTS; i++) {
        memset(uo, 0, sizeof(uo));
        void *p = g4media_hook_dmm_alloc_core(G4MEDIA_DMM_DCF_UNIT_TYPE, 0u, 1u, 0u, uo, 0u, NULL);
        TEST_ASSERT(p != NULL);
        handles[i] = g4media_rd16(uo + 0x04u);
        TEST_ASSERT(handles[i] >= G4MEDIA_DMM_HANDLE_BASE &&
                    handles[i] < G4MEDIA_DMM_HANDLE_BASE + G4MEDIA_DMM_MAX_SLOTS);
    }
    /* 第 MAX+1 次必须返回 NULL */
    memset(uo, 0, sizeof(uo));
    TEST_ASSERT(g4media_hook_dmm_alloc_core(G4MEDIA_DMM_DCF_UNIT_TYPE, 0u, 1u, 0u, uo, 0u, NULL) == NULL);

    /* 释放一个槽位后可立即复用 */
    TEST_ASSERT(g4media_hook_dmm_close_and_free(handles[0]) == 0);
    /* 二次释放同一句柄安全无崩溃 */
    TEST_ASSERT(g4media_hook_dmm_close_and_free(handles[0]) == 0);

    memset(uo, 0, sizeof(uo));
    void *reused = g4media_hook_dmm_alloc_core(G4MEDIA_DMM_DCF_UNIT_TYPE, 0u, 1u, 0u, uo, 0u, NULL);
    TEST_ASSERT(reused != NULL && g4media_rd16(uo + 0x04u) == handles[0]);

    for (size_t i = 0; i < G4MEDIA_DMM_MAX_SLOTS; i++) {
        TEST_ASSERT(g4media_hook_dmm_close_and_free(handles[i]) == 0);
    }
}

/* 与 src/appFwBoot_g4host.c 同源的 WBI 电源符号映射与关机状态机逻辑单元测试 */
static const char *ref_g5_map_ob5_power_sym(const char *sym_name)
{
    static const struct {
        const char *g4_sym;
        const char *ob5_sym;
    } k_map[] = {
        { "uxengine_sus",    "uxengine_svR" },
        { "uxengine_res",    "uxengine_rfR" },
        { "grm_sus",         "grm_svR" },
        { "grm_res",         "grm_rfR" },
        { "infra_tp_sus",    "infra_tp_svR" },
        { "infra_tp_res",    "infra_tp_rfR" },
        { "infra_input_sus", "infra_input_svR" },
        { "infra_input_res", "infra_input_rfR" },
    };
    if (!sym_name) return NULL;
    for (size_t i = 0; i < sizeof(k_map) / sizeof(k_map[0]); i++) {
        if (strcmp(sym_name, k_map[i].g4_sym) == 0) {
            return k_map[i].ob5_sym;
        }
    }
    return NULL;
}

static int ref_g5_is_im_power_sym(const char *sym_name)
{
    if (!sym_name) return 0;
    return (strstr(sym_name, "sus") != NULL ||
            strstr(sym_name, "Sus") != NULL ||
            strstr(sym_name, "inact") != NULL ||
            strstr(sym_name, "Inact") != NULL ||
            strstr(sym_name, "_res") != NULL ||
            strstr(sym_name, "_Res") != NULL ||
            strstr(sym_name, "Resume") != NULL ||
            strstr(sym_name, "_act") != NULL ||
            strstr(sym_name, "_Act") != NULL) ? 1 : 0;
}

static void test_wbi_power_sym_and_poweroff_fsm(void)
{
    /* 27a. 8 条同哈希重命名表映射 */
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("uxengine_sus"), "uxengine_svR") == 0);
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("uxengine_res"), "uxengine_rfR") == 0);
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("grm_sus"), "grm_svR") == 0);
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("grm_res"), "grm_rfR") == 0);
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("infra_tp_sus"), "infra_tp_svR") == 0);
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("infra_tp_res"), "infra_tp_rfR") == 0);
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("infra_input_sus"), "infra_input_svR") == 0);
    TEST_ASSERT(strcmp(ref_g5_map_ob5_power_sym("infra_input_res"), "infra_input_rfR") == 0);
    TEST_ASSERT(ref_g5_map_ob5_power_sym(NULL) == NULL);
    TEST_ASSERT(ref_g5_map_ob5_power_sym("unknown_sus") == NULL);

    /* 27b. im 电源符号分类器 */
    TEST_ASSERT(ref_g5_is_im_power_sym("mpr_sus") == 1);
    TEST_ASSERT(ref_g5_is_im_power_sym("FooSuspend") == 1);
    TEST_ASSERT(ref_g5_is_im_power_sym("mod_inact") == 1);
    TEST_ASSERT(ref_g5_is_im_power_sym("mod_res") == 1);
    TEST_ASSERT(ref_g5_is_im_power_sym("ModResume") == 1);
    TEST_ASSERT(ref_g5_is_im_power_sym("mod_act") == 1);
    TEST_ASSERT(ref_g5_is_im_power_sym("Application_System_Init") == 0);
    TEST_ASSERT(ref_g5_is_im_power_sym(NULL) == 0);

    /* 27c. 关机/唤醒状态机：g_in_poweroff_seq + panel_out_busy 拦截 + KV 落盘 */
    const char *kv_path = "/tmp/test_g4backup_poweroff_fsm.bin";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    uint8_t v = 1u;
    pthread_mutex_lock(&g4backup_lock);
    TEST_ASSERT(g4backup_kv_upsert_locked(0u, 0x02cf02dfu, 1u, &v) == 0);
    pthread_mutex_unlock(&g4backup_lock);
    TEST_ASSERT(g4backup_dirty == 1);

    volatile int in_poweroff_seq = 0;
    /* 正常态：panel_out_busy=1 保持原值 */
    uint32_t busy = 1u;
    if (__atomic_load_n(&in_poweroff_seq, __ATOMIC_ACQUIRE) != 0 && busy != 0u) busy = 0u;
    TEST_ASSERT(busy == 1u);

    /* 进入 mpr::PowerOff：置关机态 + KV 落盘 */
    __atomic_store_n(&in_poweroff_seq, 1, __ATOMIC_RELEASE);
    TEST_ASSERT(g4backup_flush_if_dirty() == 0 && g4backup_dirty == 0);

    /* 关机态：panel_out_busy=1 被清零，解除菜单页 set_panel_out_comp 死等 */
    busy = 1u;
    if (__atomic_load_n(&in_poweroff_seq, __ATOMIC_ACQUIRE) != 0 && busy != 0u) busy = 0u;
    TEST_ASSERT(busy == 0u);

    /* write_power_state 唤醒返回或 sequence_power_on::run 复位关机态 */
    __atomic_store_n(&in_poweroff_seq, 0, __ATOMIC_RELEASE);
    busy = 1u;
    if (__atomic_load_n(&in_poweroff_seq, __ATOMIC_ACQUIRE) != 0 && busy != 0u) busy = 0u;
    TEST_ASSERT(busy == 1u);

    (void)unlink(kv_path);
}

static int s_mock_reg_cb_ret = 0;
static int s_mock_reg_cb_calls = 0;
static uint32_t s_mock_reg_last_qid = 0u;
static int s_mock_g4_avbbc_cb_calls = 0;
static void *s_mock_g4_avbbc_last_msg = NULL;
static void *s_mock_g4_avbbc_last_arg = NULL;
static int s_mock_mp5_avbbc_cb_calls = 0;
static void *s_mock_mp5_avbbc_last_msg = NULL;
static void *s_mock_mp5_avbbc_last_arg = NULL;

static int mock_orig_osal_reg_cb(uint32_t qid, void *a1, void *cb_fn, void *user_arg)
{
    (void)a1;
    (void)cb_fn;
    (void)user_arg;
    s_mock_reg_cb_calls++;
    s_mock_reg_last_qid = qid;
    return s_mock_reg_cb_ret;
}

static void mock_orig_g4_avbbc_cb(void *msg, void *user_arg)
{
    s_mock_g4_avbbc_cb_calls++;
    s_mock_g4_avbbc_last_msg = msg;
    s_mock_g4_avbbc_last_arg = user_arg;
}

static void mock_mp5_avbbc_cb(void *msg, void *user_arg)
{
    s_mock_mp5_avbbc_cb_calls++;
    s_mock_mp5_avbbc_last_msg = msg;
    s_mock_mp5_avbbc_last_arg = user_arg;
}

static void test_avbbc_reply_cb_bridge(void)
{
    g4media_osal_reg_msg_queue_cb_fn_t saved_orig_reg = g4media_orig_osal_reg_msg_queue_cb;
    g4media_avbbc_cb_fn_t saved_orig_g4cb = g4media_orig_g4mpr_avbbc_cb;
    void *saved_mp5_cb = g4media_mp5_avbbc_cb;
    void *saved_mp5_arg = g4media_mp5_avbbc_cb_arg;
    int saved_reg_rc = g4media_mp5_avbbc_reg_rc;
    uintptr_t saved_mpr_base = g4media_mpr_base;

    g4media_orig_osal_reg_msg_queue_cb = mock_orig_osal_reg_cb;
    g4media_orig_g4mpr_avbbc_cb = mock_orig_g4_avbbc_cb;
    g4media_mp5_avbbc_cb = NULL;
    g4media_mp5_avbbc_cb_arg = NULL;
    g4media_mp5_avbbc_reg_rc = -1;
    g4media_mpr_base = 0x10000000u;

    s_mock_reg_cb_calls = 0;
    s_mock_g4_avbbc_cb_calls = 0;
    s_mock_mp5_avbbc_cb_calls = 0;

    uint8_t msg[0x24];
    memset(msg, 0, sizeof(msg));
    g4media_wr16(msg + 0x02u, 0x42u);
    g4media_wr32(msg + 0x1cu, 0x4e0u);
    int dummy_g4_arg = 1;
    int dummy_mp5_arg = 2;
    int dummy_out = 0;

    /* 1. 未捕获五代回调前，透传四代 libmpr 回调 */
    g4media_hook_g4mpr_avbbc_cb(msg, &dummy_g4_arg);
    TEST_ASSERT(s_mock_g4_avbbc_cb_calls == 1 && s_mock_g4_avbbc_last_msg == msg &&
                s_mock_g4_avbbc_last_arg == &dummy_g4_arg);
    TEST_ASSERT(s_mock_mp5_avbbc_cb_calls == 0);

    /* 2. 非 0x00c70047 队列原样透传，不捕获 mp5_cb */
    s_mock_reg_cb_ret = -5;
    TEST_ASSERT(g4media_hook_osal_reg_msg_queue_cb(0x0055001fu, &dummy_out, (void *)mock_mp5_avbbc_cb, &dummy_mp5_arg) == -5);
    TEST_ASSERT(s_mock_reg_cb_calls == 1 && s_mock_reg_last_qid == 0x0055001fu);
    TEST_ASSERT(g4media_mp5_avbbc_cb == NULL);

    /* 3. qid == 0x00c70047 且四代占位失败 (orig_rc == -1)：捕获五代回调、伪装返回 0、转发回执给五代 */
    s_mock_reg_cb_ret = -1;
    TEST_ASSERT(g4media_hook_osal_reg_msg_queue_cb(G4MEDIA_AVBBC_REPLY_QID, &dummy_out,
                                                   (void *)mock_mp5_avbbc_cb, &dummy_mp5_arg) == 0);
    TEST_ASSERT(g4media_mp5_avbbc_cb == (void *)mock_mp5_avbbc_cb);
    TEST_ASSERT(g4media_mp5_avbbc_cb_arg == &dummy_mp5_arg);
    TEST_ASSERT(g4media_mp5_avbbc_reg_rc == -1);

    g4media_hook_g4mpr_avbbc_cb(msg, &dummy_g4_arg);
    TEST_ASSERT(s_mock_mp5_avbbc_cb_calls == 1 && s_mock_mp5_avbbc_last_msg == msg &&
                s_mock_mp5_avbbc_last_arg == &dummy_mp5_arg);
    TEST_ASSERT(s_mock_g4_avbbc_cb_calls == 1); /* 未再调用四代吞包回调 */

    /* 4. qid == 0x00c70047 且原生注册成功 (orig_rc == 0)：依然转发给五代回调，防止静默吞包 */
    s_mock_reg_cb_ret = 0;
    TEST_ASSERT(g4media_hook_osal_reg_msg_queue_cb(G4MEDIA_AVBBC_REPLY_QID, &dummy_out,
                                                   (void *)mock_mp5_avbbc_cb, &dummy_mp5_arg) == 0);
    TEST_ASSERT(g4media_mp5_avbbc_reg_rc == 0);
    g4media_hook_g4mpr_avbbc_cb(msg, &dummy_g4_arg);
    TEST_ASSERT(s_mock_mp5_avbbc_cb_calls == 2 && s_mock_mp5_avbbc_last_msg == msg &&
                s_mock_mp5_avbbc_last_arg == &dummy_mp5_arg);
    TEST_ASSERT(s_mock_g4_avbbc_cb_calls == 1);

    g4media_orig_osal_reg_msg_queue_cb = saved_orig_reg;
    g4media_orig_g4mpr_avbbc_cb = saved_orig_g4cb;
    g4media_mp5_avbbc_cb = saved_mp5_cb;
    g4media_mp5_avbbc_cb_arg = saved_mp5_arg;
    g4media_mp5_avbbc_reg_rc = saved_reg_rc;
    g4media_mpr_base = saved_mpr_base;
}

static int s_mock_isp_send_calls = 0;
static uint32_t s_mock_isp_last_qid = 0u;
static uint8_t s_mock_isp_payload[12];

static int mock_isp_send_and_wait_cmp(uint32_t queue_id, const void *req, uint32_t req_len,
                                      void *resp, uint32_t resp_len)
{
    if (req && req_len == sizeof(s_mock_isp_payload))
        memcpy(s_mock_isp_payload, req, req_len);
    s_mock_isp_send_calls++;
    s_mock_isp_last_qid = queue_id;
    if (resp != NULL && resp_len >= 16u) {
        memset(resp, 0, 16u);
    }
    return 0;
}

static int mock_avbbc_tx_send(void *payload_mpr, void *payload_codec)
{
    (void)payload_mpr;
    if (payload_codec != NULL) {
        g4media_wr32((uint8_t *)payload_codec + 0x00u, 0x10000u);
        g4media_wr32((uint8_t *)payload_codec + 0x04u, 0u);
    }
    return 1;
}

static void test_avbbc_210_dump_and_adf_peak_tbl(void);

static void test_astra_ini_config_and_sd_sync(void)
{
    const char *base_dir = "/tmp/test_astra_cfg_f8a";
    const char *sd_dir   = "/tmp/test_astra_cfg_f8a/sd";
    const char *log_dir  = "/tmp/test_astra_cfg_f8a/log";
    const char *int_ini  = "/tmp/test_astra_cfg_f8a/internal_astra.ini";
    const char *sd_astra = "/tmp/test_astra_cfg_f8a/sd/ASTRA";
    const char *sd_ini   = "/tmp/test_astra_cfg_f8a/sd/ASTRA/astra.ini";
    const char *sd_logs  = "/tmp/test_astra_cfg_f8a/sd/ASTRA/logs";

    (void)unlink(int_ini);
    (void)unlink(sd_ini);
    (void)mkdir(base_dir, 0755);
    (void)mkdir(sd_dir, 0755);
    (void)mkdir(log_dir, 0755);

    /* 1. 默认值与 INI 解析边界 (BOM/CRLF/注释/大小写/范围钳位/未知键) */
    g4astra_cfg_t cfg;
    g4astra_cfg_set_defaults(&cfg);
    TEST_ASSERT(cfg.efcs == 1 && cfg.force_photo == 0 && cfg.kv_debounce_ms == 500 &&
                cfg.usb_conflict_wait_ms == 3000 && cfg.auto_export_logs == 1 &&
                cfg.boot_still_guard == 1 && cfg.disp_histogram == 1 &&
                cfg.vlog_hw_keys == 1 && cfg.mode_key_code == 0x01c0u &&
                cfg.unlock_emount == 1 && cfg.lens_comp_auto == 0 &&
                cfg.model_wait_ms == 6000 && cfg.allow_in_camera_format == 1 &&
                cfg.creative_look_pp == 1 && cfg.creative_look_liro == 1 && cfg.anti_flicker == 0 &&
                cfg.uvc_streaming == 1 && cfg.hdmi_clean_output == 0 &&
                cfg.hide_iem_nag == 1 && cfg.oobe_on_fresh_kv == 1);

    static const char sample_ini[] =
        "\xef\xbb\xbf# comment line\r\n"
        "[astra]\r\n"
        "EFCS = off # inline comment\r\n"
        "force_photo = true\r\n"
        "no_fallback = yes\r\n"
        "auto_export_logs = 1\r\n"
        "kv_debounce_ms = 99999 ; clamped to 5000\r\n"
        "enter_rec_synth_on_err = 1\r\n"
        "usb_conflict_wait_ms = 12 ; clamped to 80\r\n"
        "boot_still_guard = 0\r\n"
        "disp_histogram = 0\r\n"
        "vlog_hw_keys = 0\r\n"
        "mode_key_code = 0x01c5\r\n"
        "selfie_osd_xor = 0\r\n"
        "selfie_tp_xor = 1\r\n"
        "unlock_emount = 0\r\n"
        "lens_comp_auto = 1\r\n"
        "model_wait_ms = 99999 ; clamped to 30000\r\n"
        "allow_in_camera_format = 0\r\n"
        "creative_look_pp = 0\r\n"
        "creative_look_liro = 0\r\n"
        "anti_flicker = 1\r\n"
        "uvc_streaming = 0\r\n"
        "hdmi_clean_output = 1\r\n"
        "hide_iem_nag = 0\r\n"
        "oobe_on_fresh_kv = 0\r\n"
        "verbose_diag = ON\r\n"
        "unknown_key = 42\r\n";
    g4astra_cfg_parse_buf(&cfg, sample_ini, sizeof(sample_ini) - 1u);
    TEST_ASSERT(cfg.efcs == 0);
    TEST_ASSERT(cfg.force_photo == 1);
    TEST_ASSERT(cfg.no_fallback == 1);
    TEST_ASSERT(cfg.auto_export_logs == 1);
    TEST_ASSERT(cfg.kv_debounce_ms == 5000);
    TEST_ASSERT(cfg.enter_rec_synth_on_err == 1);
    TEST_ASSERT(cfg.usb_conflict_wait_ms == 80);
    TEST_ASSERT(cfg.boot_still_guard == 0);
    TEST_ASSERT(cfg.disp_histogram == 0);
    TEST_ASSERT(cfg.vlog_hw_keys == 0);
    TEST_ASSERT(cfg.mode_key_code == 0x01c5u);
    TEST_ASSERT(cfg.selfie_osd_xor == 0);
    TEST_ASSERT(cfg.selfie_tp_xor == 1);
    TEST_ASSERT(cfg.unlock_emount == 0);
    TEST_ASSERT(cfg.lens_comp_auto == 1);
    TEST_ASSERT(cfg.model_wait_ms == 30000);
    TEST_ASSERT(cfg.allow_in_camera_format == 0);
    TEST_ASSERT(cfg.creative_look_pp == 0);
    TEST_ASSERT(cfg.creative_look_liro == 0);
    TEST_ASSERT(cfg.anti_flicker == 1);
    TEST_ASSERT(cfg.uvc_streaming == 0);
    TEST_ASSERT(cfg.hdmi_clean_output == 1);
    TEST_ASSERT(cfg.hide_iem_nag == 0);
    TEST_ASSERT(cfg.oobe_on_fresh_kv == 0);
    TEST_ASSERT(cfg.verbose_diag == 1);

    /* 2. 准备机身日志并验证：无 SD INI 时生成模板 + 自动拷出日志到 <sd>/ASTRA/logs */
    g4astra_cfg_init(int_ini);
    TEST_ASSERT(g4astra_cfg_get_efcs() == 1 && g4astra_cfg_get_force_photo() == 0);

    static const char v_txt[] = "git=testsha\nbuild=20261216\n";
    static const char b_txt[] = "boot log line 1\n";
    static const char c_txt[] = "crash sigsegv pc=0x1234\n";
    TEST_ASSERT(g4astra_write_atomic_buf("/tmp/test_astra_cfg_f8a/log/version.txt", v_txt, sizeof(v_txt) - 1u) == 0);
    TEST_ASSERT(g4astra_write_atomic_buf("/tmp/test_astra_cfg_f8a/log/boot.log", b_txt, sizeof(b_txt) - 1u) == 0);
    TEST_ASSERT(g4astra_write_atomic_buf("/tmp/test_astra_cfg_f8a/log/crash_123.txt", c_txt, sizeof(c_txt) - 1u) == 0);

    TEST_ASSERT(g4astra_cfg_sync_with_sd_root(sd_dir, int_ini, log_dir) == 0);
    struct stat st;
    TEST_ASSERT(stat(sd_astra, &st) == 0 && S_ISDIR(st.st_mode));
    TEST_ASSERT(stat(sd_ini, &st) == 0 && st.st_size > 100);
    TEST_ASSERT(stat(sd_logs, &st) == 0 && S_ISDIR(st.st_mode));
    TEST_ASSERT(access("/tmp/test_astra_cfg_f8a/sd/ASTRA/logs/version.txt", F_OK) == 0);
    TEST_ASSERT(access("/tmp/test_astra_cfg_f8a/sd/ASTRA/logs/boot.log", F_OK) == 0);
    TEST_ASSERT(access("/tmp/test_astra_cfg_f8a/sd/ASTRA/logs/crash_123.txt", F_OK) == 0);

    /* 3. 用户在电脑修改 SD 卡 ASTRA/astra.ini 后同步进机身并即时刷新运行时参数 */
    static const char user_ini[] =
        "[astra]\n"
        "efcs=0\n"
        "force_photo=1\n"
        "kv_debounce_ms=250\n"
        "usb_conflict_wait_ms=1500\n"
        "enter_rec_synth_on_err=1\n"
        "boot_still_guard=0\n";
    TEST_ASSERT(g4astra_write_atomic_buf(sd_ini, user_ini, sizeof(user_ini) - 1u) == 0);
    TEST_ASSERT(g4astra_cfg_sync_with_sd_root(sd_dir, int_ini, log_dir) == 0);
    TEST_ASSERT(access(int_ini, F_OK) == 0);
    TEST_ASSERT(g4astra_cfg_get_efcs() == 0);
    TEST_ASSERT(g4astra_cfg_get_force_photo() == 1);
    TEST_ASSERT(g4astra_cfg_get_kv_debounce_ms() == 250);
    TEST_ASSERT(g4astra_cfg_get_usb_conflict_wait_ms() == 1500);
    TEST_ASSERT(g4astra_cfg_get_enter_rec_synth_on_err() == 1);
    TEST_ASSERT(g4astra_cfg_get_boot_still_guard() == 0);

    static const char user_ini2[] = "[astra]\nboot_still_guard=1\n";
    TEST_ASSERT(g4astra_write_atomic_buf(sd_ini, user_ini2, sizeof(user_ini2) - 1u) == 0);
    TEST_ASSERT(g4astra_cfg_sync_with_sd_root(sd_dir, int_ini, log_dir) == 0);
    TEST_ASSERT(g4astra_cfg_get_boot_still_guard() == 1);

    /* 重置为干净默认值并清理临时文件 */
    g4astra_cfg_reset_sd_sync_flag();
    (void)unlink(int_ini);
    (void)unlink(sd_ini);
    (void)unlink("/tmp/test_astra_cfg_f8a/log/version.txt");
    (void)unlink("/tmp/test_astra_cfg_f8a/log/boot.log");
    (void)unlink("/tmp/test_astra_cfg_f8a/log/crash_123.txt");
    (void)unlink("/tmp/test_astra_cfg_f8a/sd/ASTRA/logs/version.txt");
    (void)unlink("/tmp/test_astra_cfg_f8a/sd/ASTRA/logs/boot.log");
    (void)unlink("/tmp/test_astra_cfg_f8a/sd/ASTRA/logs/crash_123.txt");
    g4astra_cfg_init(NULL);
}

static int s_mock_pre_msc_flush_calls = 0;
static int mock_pre_msc_flush(void)
{
    s_mock_pre_msc_flush_calls++;
    return 0;
}

static int s_mock_orig_wait_conflict_calls = 0;
static int mock_orig_wait_conflict(void *seq_obj)
{
    (void)seq_obj;
    s_mock_orig_wait_conflict_calls++;
    return 123;
}

typedef struct {
    uintptr_t seq_obj_addr;
    uint32_t  empty_end;
} mock_wait_clear_arg_t;

static void *mock_wait_clear_worker(void *arg)
{
    mock_wait_clear_arg_t *a = (mock_wait_clear_arg_t *)arg;
    usleep(30000);
    *(volatile uint32_t *)(a->seq_obj_addr + 0xf0u) = a->empty_end;
    return NULL;
}

static void test_usb_conflict_wait_and_key_cache(void)
{
    g4usb_pre_msc_flush_cb_t saved_flush = g_g4usb_pre_msc_flush_cb;
    int (*saved_orig_wait)(void *) = g4usb_orig_wait_conflict;
    uint32_t saved_max_ms = g_g4usb_conflict_wait_max_ms;
    int saved_host_ready = g_g4usb_real_host_ready;
    int saved_seen = g_g4usb_jack_seen;
    int saved_st1 = g_g4usb_jack_state[1];

    s_mock_pre_msc_flush_calls = 0;
    s_mock_orig_wait_conflict_calls = 0;
    g_g4usb_pre_msc_flush_cb = mock_pre_msc_flush;
    g4usb_orig_wait_conflict = mock_orig_wait_conflict;
    g4usb_set_conflict_wait_ms(200u);

    uint8_t fake_seq[0x100];
#if defined(__linux__) && defined(MAP_32BIT) && (UINTPTR_MAX > 0xffffffffu)
    uint32_t *wait_item = (uint32_t *)mmap(NULL, 4096u, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    TEST_ASSERT(wait_item != MAP_FAILED);
#else
    uint32_t wait_item_arr[3];
    uint32_t *wait_item = wait_item_arr;
#endif
    wait_item[0] = 0u;
    wait_item[1] = 0u;
    wait_item[2] = 0x0044u;
    memset(fake_seq, 0, sizeof(fake_seq));
    *(uint32_t *)(fake_seq + 4u) = 0x297u;
    *(uint32_t *)(fake_seq + 0xecu) = (uint32_t)(uintptr_t)&wait_item[0];
    *(uint32_t *)(fake_seq + 0xf0u) = (uint32_t)(uintptr_t)&wait_item[3];

    /* 1. 冲突序列在 30ms 后自然释放 -> 等待循环退出并调用 orig_wait_conflict 返回 123 */
    mock_wait_clear_arg_t warg = { (uintptr_t)fake_seq, (uint32_t)(uintptr_t)&wait_item[0] };
    pthread_t th;
    TEST_ASSERT(pthread_create(&th, NULL, mock_wait_clear_worker, &warg) == 0);
    int rc1 = g4usb_hook_wait_conflict(fake_seq);
    (void)pthread_join(th, NULL);
    TEST_ASSERT(rc1 == 123);
    TEST_ASSERT(s_mock_pre_msc_flush_calls == 1);
    TEST_ASSERT(s_mock_orig_wait_conflict_calls == 1);

    /* 2. 冲突序列持续卡死超过 max_ms (80ms) -> 兜底返回 0 绕过且不重复调用 orig_wait_conflict */
    g4usb_set_conflict_wait_ms(80u);
    *(uint32_t *)(fake_seq + 0xf0u) = (uint32_t)(uintptr_t)&wait_item[3];
    int rc2 = g4usb_hook_wait_conflict(fake_seq);
    TEST_ASSERT(rc2 == 0);
    TEST_ASSERT(s_mock_pre_msc_flush_calls == 2);
    TEST_ASSERT(s_mock_orig_wait_conflict_calls == 1);
#if defined(__linux__) && defined(MAP_32BIT) && (UINTPTR_MAX > 0xffffffffu)
    munmap(wait_item, 4096u);
#endif

    /* 3. GetPhyKeyStatusCache 在 g_g4usb_jack_seen == 1 时直接命中内存缓存而不跨库查询 */
    g_g4usb_real_host_ready = 1;
    __atomic_store_n(&g_g4usb_jack_state[1], 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_jack_seen, 1, __ATOMIC_RELEASE);
    uint32_t q_before = g_g4usb_jack_query_calls;
    uint32_t h_before = g_g4usb_jack_cache_hits;
    uint32_t out_data[4] = { 0u, 0u, 0u, 0u };
    int kst = g4usb_hook_ob5_GetPhyKeyStatusCache(NULL, G5_PHY_KEYCODE_USB_JACK, out_data);
    TEST_ASSERT(kst == 1 && out_data[2] == 1u);
    TEST_ASSERT(g_g4usb_jack_query_calls == q_before);
    TEST_ASSERT(g_g4usb_jack_cache_hits == h_before + 1u);

    g_g4usb_pre_msc_flush_cb = saved_flush;
    g4usb_orig_wait_conflict = saved_orig_wait;
    g4usb_set_conflict_wait_ms(saved_max_ms);
    g_g4usb_real_host_ready = saved_host_ready;
    __atomic_store_n(&g_g4usb_jack_seen, saved_seen, __ATOMIC_RELEASE);
    __atomic_store_n(&g_g4usb_jack_state[1], saved_st1, __ATOMIC_RELEASE);
}

static int pref_notifications;
static void test_pref_notify(uint32_t id, uint16_t size, const uint8_t *data)
{
    TEST_ASSERT(id == G4BACKUP_BKID_WIFI_BAND && size == 1u && data[0] == 1u);
    ++pref_notifications;
}

static void test_backup_async_debounce_and_pending_range(void)
{
    const char *kv_path = "/tmp/test_g4backup_async_deb.kv";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    g4backup_set_debounce_ms(80u);

    enum { N_SAVE = 2050 };
    uint32_t *ids = (uint32_t *)calloc(N_SAVE + 1u, sizeof(uint32_t));
    uint32_t *vals = (uint32_t *)calloc(N_SAVE, sizeof(uint32_t));
    void    **bufs = (void **)calloc(N_SAVE, sizeof(void *));
    uint32_t *sizes = (uint32_t *)calloc(N_SAVE, sizeof(uint32_t));
    TEST_ASSERT(ids && vals && bufs && sizes);
    for (size_t i = 0u; i < N_SAVE; i++) {
        ids[i] = 0x02cf3000u + (uint32_t)i;
        bufs[i] = &vals[i];
        sizes[i] = 4u;
    }
    ids[N_SAVE] = 0u;
    TEST_ASSERT(g4backup_hook_nread_multi(ids, bufs, sizes) == -1);

    /* 1. 连续快速拨轮写入 10 次 -> 内存立即生效，磁盘仅在防抖窗结束后合并落盘 1 次 */
    for (uint32_t step = 1u; step <= 10u; step++) {
        TEST_ASSERT(g4backup_hook_write(0x02cfu, ids[0], &step) == 0);
        usleep(10000);
    }
    uint32_t mem_v = 0u;
    TEST_ASSERT(g4backup_hook_read_4byte(ids[0], &mem_v) == 4 && mem_v == 10u);
    TEST_ASSERT(g4backup_flush_count == 0u);

    usleep(250000);
    TEST_ASSERT(g4backup_flush_count == 1u);
    TEST_ASSERT(g4backup_dirty == 0);

    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    uint32_t disk_v = 0u;
    TEST_ASSERT(g4backup_hook_nread(ids[0], &disk_v, 4u) == 4 && disk_v == 10u);

    /* 2. 验证 pending_save 目标地址段校验：仅允许落在 range_lo..range_hi 内的缓冲区被叠写 */
    uint32_t kv_oob_v = 777u;
    g4backup_set_debounce_ms(0u);
    TEST_ASSERT(g4backup_hook_write(0x02cfu, ids[1], &kv_oob_v) == 0);

    uint32_t valid_slot = 0xDEADBEEFu;
    uint32_t oob_slot = 0xCAFEBABEu;
    bufs[0] = &valid_slot;
    bufs[1] = &oob_slot;
    uintptr_t lo = (uintptr_t)&valid_slot;
    g4backup_set_pending_save_range(lo, lo + sizeof(valid_slot));

    uint32_t expect_oob = 99u;
    TEST_ASSERT(g4backup_hook_nread_multi(ids, bufs, sizes) == -1);
    valid_slot = 1u;
    oob_slot = expect_oob;

    uint32_t mr_id[2] = { 0x02cf4000u, 0u };
    uint32_t mr_val = 0u;
    void *mr_buf[1] = { &mr_val };
    uint32_t mr_sz[1] = { 4u };
    (void)g4backup_hook_nread_multi(mr_id, mr_buf, mr_sz);
    TEST_ASSERT(valid_slot == 10u);
    TEST_ASSERT(oob_slot == expect_oob);

    /* Discard the RAM cache immediately, without shutdown or an explicit sync. */
    g4backup_set_debounce_ms(5000u);
    const uint32_t key = 0x02cf040du, choice = 0x117u;
    uint16_t short_choice = 0x354u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, key, &choice) == 0);
    TEST_ASSERT(g4backup_hook_write_setting_attr(1u, 0x02cfu, key, &choice) == 0);
    TEST_ASSERT(g4backup_hook_write_vsize(0x02cfu, 0x02cf100du, &short_choice, 2u) == 0);
    TEST_ASSERT(g4backup_dirty == 0);
    uint32_t committed = g4backup_flush_count;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, key, &choice) == 0);
    TEST_ASSERT(g4backup_flush_count == committed);
    g4backup_set_store_path(kv_path);
    uint32_t restored = 0;
    TEST_ASSERT(g4backup_hook_read_4byte(key, &restored) == 4 && restored == choice);
    restored = 0;
    TEST_ASSERT(g4backup_hook_nread_setting_attr(1u, key, &restored, 4u) == 4 && restored == choice);
    ids[0] = 0x02cf100du;
    TEST_ASSERT(g4backup_hook_nread_multi(ids, bufs, sizes) == -1);
    valid_slot = 0xffff0000u;
    (void)g4backup_hook_nread_multi(mr_id, mr_buf, mr_sz);
    TEST_ASSERT(valid_slot == short_choice);

    /* Repeating a failed preference write must not acknowledge RAM-only data. */
    const uint32_t byte_keys[] = {G4BACKUP_BKID_MENU_SHUTTER_TYPE,
        G4BACKUP_BKID_MENU_FRONT_E_SHUTTER_MODE, G4BACKUP_BKID_MENU_SILENT_SHUTTER_MODE,
        0x02cf0b61u, 0x02cf0b63u, 0x02cf0b65u, 0x02cf0b67u, 0x02cf0b69u, 0x02cf0b6bu};
    TEST_ASSERT(!g4backup_native_byte(0x02cf0b62u));
    for (unsigned i = 0; i < sizeof(byte_keys)/sizeof(byte_keys[0]); ++i) {
        uint8_t val = 2u, out[4] = {0, 11, 22, 33};
        TEST_ASSERT(g4backup_hook_write(0x02cfu, byte_keys[i], &val) == 0);
        TEST_ASSERT(g4backup_hook_read(byte_keys[i], out) == 1);
        TEST_ASSERT(out[0] == val && out[1] == 11 && out[2] == 22 && out[3] == 33);
    }
    uint8_t pref = 1u;
    pref_notifications = 0;
    g4backup_set_write_cb(test_pref_notify);
    TEST_ASSERT(g4backup_hook_write_setting_attr(1u, 0x02cfu, G4BACKUP_BKID_WIFI_BAND, &pref) == 0);
    TEST_ASSERT(pref_notifications == 0);
    TEST_ASSERT(g4backup_hook_write_setting_attr(0u, 0x02cfu, G4BACKUP_BKID_WIFI_BAND, &pref) == 0);
    TEST_ASSERT(pref_notifications == 1);
    g4backup_set_store_path("/dev/null/astra_retry.bin");
    TEST_ASSERT(g4backup_hook_write(0x02cfu, key, &choice) != 0);
    TEST_ASSERT(g4backup_hook_write(0x02cfu, key, &choice) != 0);
    TEST_ASSERT(g4backup_hook_write_setting_attr(1u, 0x02cfu, key, &choice) != 0);
    TEST_ASSERT(g4backup_hook_write_setting_attr(1u, 0x02cfu, key, &choice) != 0);
    uint32_t band = 1u;
    for (int attempt = 0; attempt < 2; ++attempt)
        TEST_ASSERT(g4backup_hook_write_vsize(0x02cfu, G4BACKUP_BKID_WIFI_BAND, &band, 4u) != 0);
    TEST_ASSERT(pref_notifications == 1);
    g4backup_set_write_cb(NULL);

    g4backup_reset_all_state_for_test();
    free(ids);
    free(vals);
    free(bufs);
    free(sizes);
    (void)unlink(kv_path);
}

static int s_mock_fsys_unmount_calls = 0;
static uint8_t s_mock_fsys_unmount_last_drv = 0u;
static int mock_g4_fsys_unmount_ok(uint8_t drv_letter, uint32_t opt)
{
    (void)opt;
    s_mock_fsys_unmount_calls++;
    s_mock_fsys_unmount_last_drv = drv_letter;
    g_mock_sd_mounted = 0;
    return 0;
}

static int s_mock_on_unmount_cb_calls = 0;
static void mock_on_unmount_cb(uint8_t drv_letter)
{
    (void)drv_letter;
    s_mock_on_unmount_cb_calls++;
}

static void test_media_cache_unmount_and_eject_clear(void)
{
    g4media_fsys_api_t saved_fsys = g4media_g4_fsys;
    g4media_unmount_cb_t saved_cb = g4media_on_unmount_cb;
    g4media_query_inout_fn_t saved_qio = g4media_custom_query_inout;
    int saved_ins = g_mock_sd_inserted;
    int saved_mnt = g_mock_sd_mounted;
    const char *saved_dev = g_mock_real_dev;
    uint16_t saved_dev_id = g_mock_real_dev_id;

    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_g4_get_mount_drives;
    g4media_g4_fsys.get_drive_letter = mock_g4_get_drive_letter;
    g4media_g4_fsys.fsys_unmount = mock_g4_fsys_unmount_ok;
    g4media_custom_query_inout = mock_query_inout_g4;
    g4media_on_unmount_cb = mock_on_unmount_cb;

    s_mock_fsys_unmount_calls = 0;
    s_mock_on_unmount_cb_calls = 0;
    g_mock_sd_inserted = 1;
    g_mock_sd_mounted = 1;
    g_mock_real_dev = "/dev/mmcaa";
    g_mock_real_dev_id = 0xd110u;

    /* 1. Fsys_Unmount('A', 0) 清空旧 /dev/mmcaa 缓存并触发卸载回调 */
    g4media_cache_store(0x1000u, "/dev/mmcaa", 'A');
    g4media_dev_cache_entry_t ce;
    TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) == 1 && strcmp(ce.dev_name, "/dev/mmcaa") == 0);
    uint32_t before_unmount = g4media_write_epoch;
    TEST_ASSERT(g4media_c_fsys_unmount('A', 0u) == 0);
    TEST_ASSERT(g4media_recheck_slot1 && g4media_write_epoch != before_unmount);
    TEST_ASSERT(s_mock_fsys_unmount_calls == 1 && s_mock_fsys_unmount_last_drv == 'A');
    TEST_ASSERT(s_mock_on_unmount_cb_calls == 1);
    TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) == 0);

    /* 空缓存、无盘符缓存、小写盘符都不能保留旧卡的写许可。 */
    for (int i = 0; i < 3; ++i) {
        if (i) g4media_cache_store(0x1000u, "/dev/mmcaa", i == 1 ? 0u : 'A');
        before_unmount = g4media_write_epoch;
        TEST_ASSERT(g4media_c_fsys_unmount(i == 2 ? 'a' : 'A', 0u) == 0);
        TEST_ASSERT(g4media_write_epoch != before_unmount);
        TEST_ASSERT(!g4media_cache_lookup_copy(0x1000u, &ce));
    }
    g4media_cache_store(0x1000u, "/dev/mmcaa", 'A');
    g4media_cache_store(0x1000u, "/dev/mmca", 0u);
    TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) && !ce.drv_letter);

    /* 2. 换卡插入 /dev/mmca -> 重新缓存为 /dev/mmca */
    g_mock_real_dev = "/dev/mmca";
    g_mock_real_dev_id = 0xd100u;
    char dev_out[32] = {0};
    TEST_ASSERT(g4media_probe_phys_card_present_in_g4(0x1000u, dev_out, sizeof(dev_out), NULL) == 1);
    TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) == 1 && strcmp(ce.dev_name, "/dev/mmca") == 0);

    /* 3. GetInOutStatus 返回 inserted == 0 时立即清理缓存 */
    g_mock_sd_inserted = 0;
    TEST_ASSERT(g4media_probe_phys_card_present_in_g4(0x1000u, NULL, 0u, NULL) == 0);
    TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) == 0);

    g4media_g4_fsys = saved_fsys;
    g4media_on_unmount_cb = saved_cb;
    g4media_custom_query_inout = saved_qio;
    g_mock_sd_inserted = saved_ins;
    g_mock_sd_mounted = saved_mnt;
    g_mock_real_dev = saved_dev;
    g_mock_real_dev_id = saved_dev_id;
}

static void test_core_hook_arena_and_thumb_validator(void)
{
    /* 1. 合法 8B 与 12B 真实序言校验 */
    static const uint8_t sig_inhibit_entry[12] = {
        0xb0u, 0xb5u, 0x8eu, 0xb0u, 0x00u, 0xafu,
        0x07u, 0xf1u, 0x34u, 0x00u, 0x0cu, 0x46u
    };
    static const uint8_t sig_gps_lat[12] = {
        0x2du, 0xe9u, 0xf0u, 0x47u, 0x1du, 0x46u,
        0x93u, 0xf8u, 0x55u, 0x30u, 0x00u, 0xafu
    };
    static const uint8_t sig_im_write_ps[8] = {
        0xb0u, 0xb5u, 0x41u, 0xf2u, 0x01u, 0x01u, 0x00u, 0xafu
    };
    static const uint8_t sig_gps_dir[8] = {
        0x93u, 0xf8u, 0x68u, 0x20u, 0x98u, 0xb5u, 0x0cu, 0x46u
    };
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_inhibit_entry, 12u) == G4HOOK_OK);
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_gps_lat, 12u) == G4HOOK_OK);
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_im_write_ps, 8u) == G4HOOK_OK);
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_gps_dir, 8u) == G4HOOK_OK);

    /* 2. +6 处跨界 32-bit Thumb-2 指令拦截 (SPLIT_INSN) */
    static const uint8_t sig_read_02cf1111[8] = {
        0x90u, 0xb5u, 0x83u, 0xb0u, 0x00u, 0xafu, 0x07u, 0xf1u
    };
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_read_02cf1111, 8u) == G4HOOK_ERR_SPLIT_INSN);
    TEST_ASSERT(g4hook_validate_thumb_prologue(sig_gps_lat, 8u) == G4HOOK_ERR_SPLIT_INSN);

    /* 3. PC 相对寻址拦截：16-bit LDR/CBZ/B 与 32-bit BL/LDR.W/ADR.W */
    static const uint8_t pc16_ldr[8] = { 0x04u, 0x4bu, 0xb0u, 0xb5u, 0x00u, 0xafu, 0x0cu, 0x46u };
    static const uint8_t pc16_cbz[8] = { 0xb0u, 0xb5u, 0x10u, 0xb1u, 0x00u, 0xafu, 0x0cu, 0x46u };
    static const uint8_t pc16_b[8]   = { 0xb0u, 0xb5u, 0x05u, 0xe0u, 0x00u, 0xafu, 0x0cu, 0x46u };
    static const uint8_t pc32_bl[8]  = { 0xfeu, 0xf7u, 0xabu, 0xfeu, 0xb0u, 0xb5u, 0x00u, 0xafu };
    static const uint8_t pc32_ldr[8] = { 0xdfu, 0xf8u, 0x08u, 0x00u, 0xb0u, 0xb5u, 0x00u, 0xafu };
    static const uint8_t pc32_adr[8] = { 0x0fu, 0xf2u, 0x10u, 0x00u, 0xb0u, 0xb5u, 0x00u, 0xafu };
    TEST_ASSERT(g4hook_validate_thumb_prologue(pc16_ldr, 8u) == G4HOOK_ERR_PCREL_INSN);
    TEST_ASSERT(g4hook_validate_thumb_prologue(pc16_cbz, 8u) == G4HOOK_ERR_PCREL_INSN);
    TEST_ASSERT(g4hook_validate_thumb_prologue(pc16_b, 8u)   == G4HOOK_ERR_PCREL_INSN);
    TEST_ASSERT(g4hook_validate_thumb_prologue(pc32_bl, 8u)  == G4HOOK_ERR_PCREL_INSN);
    TEST_ASSERT(g4hook_validate_thumb_prologue(pc32_ldr, 8u) == G4HOOK_ERR_PCREL_INSN);
    TEST_ASSERT(g4hook_validate_thumb_prologue(pc32_adr, 8u) == G4HOOK_ERR_PCREL_INSN);

    /* 4. 单页 W^X 跳板池：多次 emit 严格落在同一 4KB 页内且槽步长精确 32B */
    uint32_t used_before = g4hook_arena_used;
    void *t1 = g4hook_arena_emit_trampoline((uintptr_t)sig_im_write_ps, 8u);
    void *t2 = g4hook_arena_emit_trampoline((uintptr_t)sig_gps_lat, 12u);
    TEST_ASSERT(t1 != NULL && t2 != NULL);
    TEST_ASSERT(((uintptr_t)t1 & 1u) == 1u && ((uintptr_t)t2 & 1u) == 1u);
    TEST_ASSERT((uintptr_t)t2 - (uintptr_t)t1 == G4HOOK_SLOT_SZ);
    TEST_ASSERT((((uintptr_t)t1 - 1u) & ~4095u) == (((uintptr_t)t2 - 1u) & ~4095u));
    TEST_ASSERT(g4hook_arena_used == used_before + 2u);

    /* 5. L8: dl_iterate_phdr 精确文件名匹配与非 im.elf 主程序隔离保护 */
    TEST_ASSERT(g4hook_mod_name_matches("/usr/lib/libOb5.so", "libOb5.so") == 1);
    TEST_ASSERT(g4hook_mod_name_matches("/bin/im.elf", "/im.elf") == 1);
    TEST_ASSERT(g4hook_mod_name_matches("/usr/lib/libOb5_extra.so", "libOb5.so") == 0);
    TEST_ASSERT(g4hook_mod_name_matches("", "libOb5.so") == 0);
    TEST_ASSERT(g4hook_find_module_base("/im.elf") == 0u);
}

static uint32_t s_mock_ev_pkt[6] = {0};
static uint32_t s_mock_ev_size = 0u;
static int s_mock_ev_calls = 0;

static int mock_g5_send_ev(const void *payload, uint32_t size)
{
    s_mock_ev_calls++;
    s_mock_ev_size = size;
    if (payload && size >= sizeof(s_mock_ev_pkt)) {
        memcpy(s_mock_ev_pkt, payload, sizeof(s_mock_ev_pkt));
    }
    return 0;
}

static void test_unified_g5_internal_event_bus(void)
{
    g4hook_g5_send_ev_fn_t saved = g4hook_custom_g5_send_ev_fn;
    g4hook_custom_g5_send_ev_fn = mock_g5_send_ev;
    s_mock_ev_calls = 0;
    s_mock_ev_size = 0u;
    memset(s_mock_ev_pkt, 0, sizeof(s_mock_ev_pkt));

    TEST_ASSERT(g4usb_send_internal_event(G5_EVENT_INPUT_KEY_USB_JACK_ON) == 0);
    TEST_ASSERT(s_mock_ev_calls == 1 && s_mock_ev_size == 24u);
    TEST_ASSERT(s_mock_ev_pkt[0] == G5_EVENT_INPUT_KEY_USB_JACK_ON);
    TEST_ASSERT(s_mock_ev_pkt[1] == 0u && s_mock_ev_pkt[2] == 1u && s_mock_ev_pkt[3] == 0u);
    TEST_ASSERT(s_mock_ev_pkt[4] == 0u && s_mock_ev_pkt[5] == 0u);

    TEST_ASSERT(g4hook_send_g5_internal_event(0u, G5_EV_TACT_POWER_OFF) == 0);
    TEST_ASSERT(s_mock_ev_calls == 2 && s_mock_ev_pkt[0] == 0x020f0004u &&
                s_mock_ev_pkt[2] == 1u && s_mock_ev_pkt[3] == 0u);

    g4hook_custom_g5_send_ev_fn = saved;
}

static void test_avbbc_210_dump_and_adf_peak_tbl(void)
{
    g4media_send_msg_to_avbbc_fn_t saved_tx = g4media_orig_send_msg_to_avbbc;
    uint32_t saved_budget = g4media_avbbc_log_budget;
    g4isp_send_cmp_fn_t saved_isp_orig = g_orig_g4isp_send_and_wait_cmp;
    g4isp_context_t saved_isp_ctx = g_g4isp_ctx;

    g4media_orig_send_msg_to_avbbc = mock_avbbc_tx_send;
    g4media_avbbc_log_budget = 16u;

    /* 1. 验证 msg=0x210 cmd=0 (0x5c=23*u32) 与 cmd=1 (0x80=32*u32) 安全 dump 且不越界 */
    uint8_t pm[0x24];
    uint8_t rep[0x10];
#if defined(__linux__) && defined(MAP_32BIT) && (UINTPTR_MAX > 0xffffffffu)
    uint32_t *buf_map = (uint32_t *)mmap(NULL, 4096u, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    TEST_ASSERT(buf_map != MAP_FAILED);
    uint32_t *buf0 = buf_map;
    uint32_t *buf1 = buf_map + 32u;
#else
    uint32_t buf0[23];
    uint32_t buf1[32];
#endif
    for (uint32_t i = 0u; i < 23u; i++) buf0[i] = 0xA0000000u + i;
    for (uint32_t i = 0u; i < 32u; i++) buf1[i] = 0xB0000000u + i;

    memset(pm, 0, sizeof(pm));
    memset(rep, 0, sizeof(rep));
    g4media_wr16(pm + 0x02u, 0u);
    g4media_wr32(pm + 0x08u, 0x5cu);
    pm[0x10u] = 0x20u;
    pm[0x14u] = 0x05u;
    g4media_wr32(pm + 0x1cu, 0x210u);
    g4media_wr32(pm + 0x20u, (uint32_t)(uintptr_t)buf0);
    s_last_log[0] = '\0';
    TEST_ASSERT(g4media_wrap_codec_send_msg_to_avbbc(pm, rep) == 1);

    memset(pm, 0, sizeof(pm));
    g4media_wr16(pm + 0x02u, 1u);
    g4media_wr32(pm + 0x08u, 0x80u);
    pm[0x10u] = 0x20u;
    pm[0x14u] = 0x05u;
    g4media_wr32(pm + 0x1cu, 0x210u);
    g4media_wr32(pm + 0x20u, (uint32_t)(uintptr_t)buf1);
    TEST_ASSERT(g4media_wrap_codec_send_msg_to_avbbc(pm, rep) == 1);
#if defined(__linux__) && defined(MAP_32BIT) && (UINTPTR_MAX > 0xffffffffu)
    munmap(buf_map, 4096u);
#endif

    /* 2. 验证峰值阈值表检查：真机实测前 15 档为 0 且第 16 档为 0xFFFF (未初始化哨兵)，
     *    此状态下应补全 16 档默认对数阈值；已有有效表时保持原样 */
    TEST_ASSERT(g4isp_check_and_seed_peak_thresh_tbl(NULL) == 0);
    uint16_t tbl[G4ISP_PEAK_THRESH_COUNT];
    memset(tbl, 0, sizeof(tbl));
    tbl[G4ISP_PEAK_THRESH_COUNT - 1u] = 0xFFFFu;
    TEST_ASSERT(g4isp_check_and_seed_peak_thresh_tbl(tbl) == 1);
    TEST_ASSERT(tbl[0] == 130u && tbl[G4ISP_PEAK_THRESH_COUNT - 1u] == 23197u);
    for (uint32_t i = 0u; i + 1u < G4ISP_PEAK_THRESH_COUNT; i++) {
        TEST_ASSERT(tbl[i] < tbl[i + 1u]);
    }
    /* 已非全0时保持原样 */
    tbl[0] = 42u;
    TEST_ASSERT(g4isp_check_and_seed_peak_thresh_tbl(tbl) == 0);
    TEST_ASSERT(tbl[0] == 42u);

    /* 3. 验证 0x0058003f cmd=0x0456 快速伪造回执与 cmd=0x0123 透传+计数 */
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
    g_orig_g4isp_send_and_wait_cmp = mock_isp_send_and_wait_cmp;
    s_mock_isp_send_calls = 0;

    uint8_t req456[8];
    uint8_t resp[16];
    memset(req456, 0, sizeof(req456));
    memset(resp, 0xaa, sizeof(resp));
    ((uint16_t *)req456)[0] = G4ISP_SUBSYS_ADF;
    ((uint16_t *)req456)[1] = G4ISP_CMD_ADF_0456;
    ((uint16_t *)req456)[2] = 8u;
    ((uint16_t *)req456)[3] = 1u;
    TEST_ASSERT(g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, req456, sizeof(req456), resp, sizeof(resp)) == 0);
    TEST_ASSERT(s_mock_isp_send_calls == 0);
    TEST_ASSERT(g_g4isp_ctx.adf_stub_count == 1u);

    uint8_t req123[12];
    memset(req123, 0, sizeof(req123));
    ((uint16_t *)req123)[0] = G4ISP_SUBSYS_ADF;
    ((uint16_t *)req123)[1] = G4ISP_CMD_ADF_SET_PEAK_DETECT;
    ((uint16_t *)req123)[2] = 12u;
    ((uint16_t *)req123)[3] = 1u;
    req123[8] = 1u;
    TEST_ASSERT(g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, req123, sizeof(req123), resp, sizeof(resp)) == 0);
    TEST_ASSERT(s_mock_isp_send_calls == 1);
    TEST_ASSERT(s_mock_isp_last_qid == G4ISP_QUEUE_ADF_DN);
    TEST_ASSERT(g_g4isp_ctx.adf_peak_log_count == 1u);

    /* Case A: 超过 16 次日志预算后，实机 [0..0, 0xFFFF] 哨兵阈值表仍须正常完成播种 */
    g_g4isp_ctx.adf_peak_log_count = 20u;
    memset(tbl, 0, sizeof(tbl));
    tbl[G4ISP_PEAK_THRESH_COUNT - 1u] = 0xFFFFu;
    TEST_ASSERT(g4isp_handle_adf_peak_detect_resp((uintptr_t)tbl, 1u, 0, 0u, 0u, 2ULL) == 1);
    TEST_ASSERT(tbl[0] == 130u && tbl[G4ISP_PEAK_THRESH_COUNT - 1u] == 23197u);
    TEST_ASSERT(g_g4isp_ctx.adf_peak_log_count == 21u);

    /* Case B: 0x005a0048 (STILL_AUX_DN) 队列不再误触发 ADF 0x0123 分支 */
    TEST_ASSERT(g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_STILL_AUX_DN, req123, sizeof(req123), resp, sizeof(resp)) == 0);
    TEST_ASSERT(s_mock_isp_send_calls == 2);
    TEST_ASSERT(s_mock_isp_last_qid == G4ISP_QUEUE_STILL_AUX_DN);
    TEST_ASSERT(g_g4isp_ctx.adf_peak_log_count == 21u);

    /* Test what the actual synchronous sender receives, including adjacent bytes. */
    int prev_safe = g4astra_safe_mode;
    g4astra_safe_mode = 0;
    uint8_t audio_req[12] = {4, 32, 2, 2, 12, 0, 1, 0, 7, 9, 10, 11};
    TEST_ASSERT(g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, audio_req, 12, resp, 16) == 0);
    TEST_ASSERT(s_mock_isp_send_calls == 3 && audio_req[8] == 7 && s_mock_isp_payload[8] == 3);
    s_mock_isp_payload[8] = 7;
    TEST_ASSERT(!memcmp(audio_req, s_mock_isp_payload, 12));
    /* 相邻非 0x0202 命令（如 0x0203）严禁被 bit2 清洗器误改；五代独有 0x020e TTS 则直接走 0ms ADF_STUB */
    audio_req[2] = 3;
    TEST_ASSERT(g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, audio_req, 12, resp, 16) == 0);
    TEST_ASSERT(s_mock_isp_send_calls == 4 && !memcmp(audio_req, s_mock_isp_payload, 12));
    uint8_t audio_020e[16] = {4, 32, 14, 2, 16, 0, 1, 0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    TEST_ASSERT(g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, audio_020e, 16, resp, 16) == 0);
    TEST_ASSERT(s_mock_isp_send_calls == 4 && ((const uint32_t *)resp)[2] == 0u);

    g4astra_safe_mode = 1;
    audio_req[2] = 2;
    TEST_ASSERT(g4isp_hook_send_and_wait_cmp(G4ISP_QUEUE_ADF_DN, audio_req, 12, resp, 16) == 0);
    TEST_ASSERT(s_mock_isp_send_calls == 5 && !memcmp(audio_req, s_mock_isp_payload, 12));
    g4astra_safe_mode = prev_safe;
    g_g4isp_ctx = saved_isp_ctx;
    g_orig_g4isp_send_and_wait_cmp = saved_isp_orig;
    g4media_avbbc_log_budget = saved_budget;
    g4media_orig_send_msg_to_avbbc = saved_tx;
}

static void test_camuserif_ipc_rewriters(void)
{
    /* 1. PID 0x4074 (G5 -> G4): 边界拒收 + 补 0x4085/0x4099 + 剔 0x63c + 幂等 */
    uint8_t p4074[0x710u];
    memset(p4074, 0xeeu, sizeof(p4074));
    g5_4074_fix_info_t info;
    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(NULL, 0x704u, 1u, 0u, 0u, &info) == 0);
    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(p4074, 0x703u, 1u, 0u, 0u, &info) == 0);

    p4074[0] = 5u; p4074[1] = 0u;
    p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[4] = 0x11u; p4074[5] = 0x22u; p4074[6] = 0x33u; p4074[7] = 0x44u;
    memset(&p4074[0x304u], 0, 9u);
    p4074[0x329u + 2u] = 0x99u; p4074[0x329u + 3u] = 0x40u; p4074[0x331u] = 0u;
    p4074[0x4b0u + 2u] = 0xe3u; p4074[0x4b0u + 3u] = 0x40u; p4074[0x4b8u] = 2u;
    p4074[0x567u + 2u] = 0x05u; p4074[0x567u + 3u] = 0x41u; p4074[0x56fu] = 3u;
    p4074[0x63cu] = 0x99u; /* 多余第 2 字节待剔除 */
    p4074[0x63du + 0u] = 5u; p4074[0x63du + 1u] = 0u;
    p4074[0x63du + 2u] = 0x31u; p4074[0x63du + 3u] = 0x41u;
    p4074[0x63du + 0x62u] = 0x5au;

    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(p4074, 0x704u, 1u, 0u, 0u, &info) == 1);
    TEST_ASSERT(info.nolens_filled == 1 && info.pid_4099_before == 0x4099u &&
                info.val_4099_before == 0u && info.val_4099_after == 0u &&
                info.pid_40e3 == 0x40e3u && info.val_40e3_before == 2u && info.val_40e3 == 0u &&
                info.pid_4105 == 0x4105u && info.val_4105 == 0u && p4074[0x4b8u] == 0u);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x304u + 2u]) == 0x4085u && p4074[0x30cu] == 1u);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x329u + 2u]) == 0x4099u && p4074[0x331u] == 0u && p4074[0x56fu] == 0u);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x63cu + 2u]) == 0x4131u && p4074[0x63cu + 0x62u] == 0x5au);
    TEST_ASSERT(p4074[0x69fu] == 0u && p4074[0x703u] == 0u);
    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(p4074, 0x704u, 0u, 0u, 0u, &info) == 0); /* 幂等 */

    /* 2. PID 0x4049 无镜头锁拦截 */
    uint8_t p4049[16];
    memset(p4049, 0, sizeof(p4049));
    p4049[0] = 5u; p4049[2] = 0x49u; p4049[3] = 0x40u;
    p4049[8] = 0x00u; p4049[9] = 0x00u; p4049[10] = 0x20u; p4049[11] = 0x00u;
    p4049[12] = 1u;
    TEST_ASSERT(g5_sanitize_pid_4049_nolens_lock(p4049, 12u, 0u) == 0);
    TEST_ASSERT(g5_sanitize_pid_4049_nolens_lock(p4049, 13u, 1u) == 0 && p4049[12] == 1u);
    TEST_ASSERT(g5_sanitize_pid_4049_nolens_lock(p4049, 13u, 0u) == 1 && p4049[12] == 0u);
    TEST_ASSERT(g5_sanitize_pid_4049_nolens_lock(p4049, 13u, 0u) == 0);

    /* 3. NID 0x204e (G4 -> G5): 0x20a 补 0 + 后段顺移 + 尾部 0x20b5 + 幂等 */
    uint8_t n204e[0x5b9u];
    memset(n204e, 0x11u, sizeof(n204e));
    n204e[0] = 6u; n204e[1] = 0u; n204e[2] = 0x4eu; n204e[3] = 0x20u;
    n204e[0x209u] = 0x3au;
    n204e[0x20au] = 0x77u;
    n204e[0x20au + 0x3a4u] = 0x88u;
    TEST_ASSERT(g5_rewrite_nid_204e_g4_to_g5_inplace(n204e, 0x5b8u) == 0);
    TEST_ASSERT(g5_rewrite_nid_204e_g4_to_g5_inplace(n204e, 0x5b9u) == 1);
    TEST_ASSERT(n204e[0x209u] == 0x3au && n204e[0x20au] == 0u && n204e[0x20bu] == 0x77u);
    TEST_ASSERT(n204e[0x20bu + 0x3a4u] == 0x88u);
    TEST_ASSERT(g5_ipc_u16le(&n204e[0x5b0u + 2u]) == 0x20b5u);
    TEST_ASSERT(g5_rewrite_nid_204e_g4_to_g5_inplace(n204e, 0x5b9u) == 0); /* 幂等 */

    /* 4. NID 0x1006 (G4 -> G5): Gen5 RawInfo 插 2 个 0x10 槽, 尾部三槽精确映射(H20) */
    uint8_t n1006_in[0x2acu], n1006_out[0x2ccu];
    memset(n1006_in, 0x22u, sizeof(n1006_in));
    n1006_in[0] = 4u; n1006_in[1] = 0u; n1006_in[2] = 0x06u; n1006_in[3] = 0x10u;
    n1006_in[0x254u] = 0x31u; /* screenNail */
    n1006_in[0x264u] = 0x32u; /* rawMain */
    n1006_in[0x274u] = 0x33u; /* rawAdditionalInfo */
    n1006_in[0x284u] = 0xaau;
    n1006_in[0x288u] = 3u; n1006_in[0x289u] = 0u; n1006_in[0x28au] = 0u; n1006_in[0x28bu] = 0u;
    for (uint32_t i = 0u; i < 8u; i++) n1006_in[0x2a0u + i] = (uint8_t)(0xb0u + i);
    uint32_t n1006_out_sz = 0u;
    TEST_ASSERT(g5_rewrite_nid_1006_g4_to_g5(n1006_in, 0x2acu, n1006_out, &n1006_out_sz) == 0); /* fmt>2 拒收 */
    n1006_in[0x288u] = 2u; /* RAW+JPEG */
    TEST_ASSERT(g5_rewrite_nid_1006_g4_to_g5(n1006_in, 0x2abu, n1006_out, &n1006_out_sz) == 0);
    TEST_ASSERT(g5_rewrite_nid_1006_g4_to_g5(n1006_in, 0x2acu, n1006_out, &n1006_out_sz) == 1);
    TEST_ASSERT(n1006_out_sz == 0x2ccu);
    TEST_ASSERT(n1006_out[0x253u] == 0x22u);
    TEST_ASSERT(n1006_out[0x254u] == 0u && n1006_out[0x263u] == 0u); /* Gen5 新槽清 0 */
    TEST_ASSERT(n1006_out[0x264u] == 0x31u && n1006_out[0x274u] == 0x32u && n1006_out[0x294u] == 0x33u);
    TEST_ASSERT(n1006_out[0x284u] == 0u && n1006_out[0x293u] == 0u); /* 不再把 rawMain 灌进 screenNail */
    TEST_ASSERT(n1006_out[0x2a4u] == 0xaau && g5_ipc_u32le(&n1006_out[0x2a8u]) == 2u);
    TEST_ASSERT(n1006_out[0x2bcu] == 0xb0u && n1006_out[0x2c3u] == 0xb7u);
    TEST_ASSERT(n1006_out[0x2c4u] == 0u);

    /* 5. NID 0x2040 ISO/Gain 索引范围 [0x07, 0x2f] 钳位 */
    uint8_t n2040[12];
    memset(n2040, 0, sizeof(n2040));
    n2040[0] = 6u; n2040[2] = 0x40u; n2040[3] = 0x20u;
    uint8_t r_idx = 0u, r_flag = 0u, n_idx = 0u;
    n2040[8] = 0x10u; n2040[9] = 0u;
    TEST_ASSERT(g5_normalize_nid_2040_gain_inplace(n2040, 10u, &r_idx, &r_flag, &n_idx) == 0);
    n2040[8] = 0x02u; n2040[9] = 3u;
    TEST_ASSERT(g5_normalize_nid_2040_gain_inplace(n2040, 10u, &r_idx, &r_flag, &n_idx) == 1);
    TEST_ASSERT(r_idx == 0x02u && r_flag == 3u && n_idx == 0x07u && n2040[8] == 0x07u && n2040[9] == 0u);
    n2040[8] = 0x60u; n2040[9] = 0u;
    TEST_ASSERT(g5_normalize_nid_2040_gain_inplace(n2040, 10u, &r_idx, &r_flag, &n_idx) == 1);
    TEST_ASSERT(r_idx == 0x60u && r_flag == 0u && n_idx == 0x2fu && n2040[8] == 0x2fu && n2040[9] == 0u);
}

static void test_vlog_hw_key_mapping_and_defocus_416f(void)
{
    uint32_t fwd = 0u, ev = 0u;

    /* 1. 顶部 Still/Movie/S&Q 模式键：appFw 未订阅时转发 0x01c0 -> 0x02240001 / 0x0216008e */
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x01c0u, 1, 0x01c0u, 0, 1, 1, &fwd, &ev) == 1);
    TEST_ASSERT(fwd == 0x01c0u && ev == G5_EV_TACT_EXPOSURE_MODE_ON);
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x01c0u, 0, 0x01c0u, 0, 1, 1, &fwd, &ev) == 1);
    TEST_ASSERT(fwd == 0x01c0u && ev == G5_EV_TACT_EXPOSURE_MODE_OFF);
    /* appFw 已原生订阅默认 0x01c0 时不重复转发；若 astra.ini 映射非 0x01c0 物理码则转译至 0x01c0 */
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x01c0u, 1, 0x01c0u, 1, 1, 1, &fwd, &ev) == 0);
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x01c5u, 1, 0x01c5u, 1, 1, 1, &fwd, &ev) == 1);
    TEST_ASSERT(fwd == 0x01c0u && ev == G5_EV_TACT_EXPOSURE_MODE_ON);
    /* mode_key_code=0 显式关闭模式键转译 */
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x01c0u, 1, 0u, 0, 1, 1, &fwd, &ev) == 0);

    /* 2. W/T 变焦杆：0x0021 (TELE) / 0x001f (WIDE) 仅在 appFw 未订阅时转发 */
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x0021u, 1, 0x01c0u, 1, 0, 0, &fwd, &ev) == 1);
    TEST_ASSERT(fwd == 0x0021u && ev == G5_EV_TACT_TELE_ON);
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x0021u, 0, 0x01c0u, 1, 0, 0, &fwd, &ev) == 1);
    TEST_ASSERT(fwd == 0x0021u && ev == G5_EV_TACT_TELE_OFF);
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x001fu, 1, 0x01c0u, 1, 0, 0, &fwd, &ev) == 1);
    TEST_ASSERT(fwd == 0x001fu && ev == G5_EV_TACT_WIDE_ON);
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x001fu, 0, 0x01c0u, 1, 0, 0, &fwd, &ev) == 1);
    TEST_ASSERT(fwd == 0x001fu && ev == G5_EV_TACT_WIDE_OFF);
    TEST_ASSERT(g4input_resolve_vlog_raw_key(0x0021u, 1, 0x01c0u, 1, 1, 1, &fwd, &ev) == 0);

    /* 3. g4input_process_key_event 基础动作链路 + 0x4074 中的 0x416f 背景虚化字段对齐 */
    g_mock_input_last_g4_key = 0u;
    g_mock_input_last_g4_press = -1;
    TEST_ASSERT(g4input_process_key_event(0x01c0u, 1) == 0);
    TEST_ASSERT(g_mock_input_last_g4_key == 0x01c0u && g_mock_input_last_g4_press == 1);
    g_mock_input_last_g5_ev = 0u;
    TEST_ASSERT(g4input_process_key_event(0x0002u, 1) == 1);
    TEST_ASSERT(g_mock_input_last_g5_ev == G5_EV_TACT_POWER_ON);

    uint8_t p4074[0x704u];
    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    /* 五代 0x416f 位于 +0x697，左移 1B 后应落回四代 +0x696 并由 info.pid_416f/val_416f 捕获 */
    p4074[0x63du + 0x02u] = 0x31u; p4074[0x63du + 0x03u] = 0x41u;
    p4074[0x697u + 0x00u] = 5u;
    p4074[0x697u + 0x02u] = 0x6fu; p4074[0x697u + 0x03u] = 0x41u;
    p4074[0x697u + 0x08u] = 1u;
    g5_4074_fix_info_t info;
    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(p4074, 0x704u, 1u, 0u, 0u, &info) == 1);
    TEST_ASSERT(info.pid_416f == 0x416fu && info.val_416f == 1u);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x696u + 2u]) == 0x416fu && p4074[0x69eu] == 1u);
}

static void test_selfie_osd_xor_and_posture_sync(void)
{
    g4disp_osd_rot_state_t st;
    g4disp_osd_rot_reset(&st);
    int chg = 0;

    /* 1. 首帧基线捕获 (raw=3 -> out=0, chg=1), 同帧稳定不再报 changed */
    uint32_t d = g4disp_compute_osd_desc5(&st, 0x12340003u, 1, &chg);
    TEST_ASSERT(d == 0x12340000u && st.baseline_valid == 1 && st.baseline_rot == 3u && st.last_out_rot == 0u && chg == 1);
    d = g4disp_compute_osd_desc5(&st, 0x12340003u, 1, &chg);
    TEST_ASSERT(d == 0x12340000u && chg == 0);

    /* 2. 侧翻 180° 自拍 (raw=0 -> 0^3 = 3) 与翻回常态 (raw=3 -> 3^3 = 0) */
    d = g4disp_compute_osd_desc5(&st, 0x12340000u, 1, &chg);
    TEST_ASSERT(d == 0x12340003u && st.last_out_rot == 3u && chg == 1);
    d = g4disp_compute_osd_desc5(&st, 0x12340003u, 1, &chg);
    TEST_ASSERT(d == 0x12340000u && st.last_out_rot == 0u && chg == 1);

    /* 3. selfie_osd_xor=0 旧版兼容模式：强制清零低 2 位 */
    d = g4disp_compute_osd_desc5(&st, 0x12340002u, 0, &chg);
    TEST_ASSERT(d == 0x12340000u && st.last_out_rot == 0u && chg == 1);

    /* 4. 侧翻屏霍尔姿态事件 0x01bb..0x01bf 位标志追踪 */
    TEST_ASSERT(g4disp_update_panel_flip_flags(&st, G4INPUT_RAW_PANEL_POS_SIDEWAY, 1) == 1);
    TEST_ASSERT(g4disp_update_panel_flip_flags(&st, G4INPUT_RAW_PANEL_FLIP_V, 1) == 1);
    TEST_ASSERT(g4disp_update_panel_flip_flags(&st, G4INPUT_RAW_PANEL_FLIP_H, 1) == 1);
    TEST_ASSERT(st.flip_flags == (G4DISP_PANEL_FLAG_SIDEWAY | G4DISP_PANEL_FLAG_FLIP_V | G4DISP_PANEL_FLAG_FLIP_H));
    TEST_ASSERT(g4disp_update_panel_flip_flags(&st, G4INPUT_RAW_PANEL_FLIP_V, 0) == 1);
    TEST_ASSERT(st.flip_flags == (G4DISP_PANEL_FLAG_SIDEWAY | G4DISP_PANEL_FLAG_FLIP_H));
    TEST_ASSERT(g4disp_update_panel_flip_flags(&st, 0x0003u, 1) == 0);

    /* 5. 触控方向同步：tp_xor=0 保原生；tp_xor=1 对 base_dir0/1 按 out_rot 位异或 */
    uint8_t d0 = 0xffu, d1 = 0xffu;
    g4disp_compute_tp_dirs(1u, 0u, 3u, 0, &d0, &d1);
    TEST_ASSERT(d0 == 1u && d1 == 0u);
    g4disp_compute_tp_dirs(1u, 0u, 3u, 1, &d0, &d1);
    TEST_ASSERT(d0 == 0u && d1 == 1u);
}

static void test_emount_unlock_and_lens_comp_4074(void)
{
    /* 1. PRM 0x0bd & PRM 0x235 白名单解锁与回退查表逻辑 */
    const size_t fake_app_sz = 0x03800000u;
    uint8_t *fake_app = (uint8_t *)mmap(NULL, fake_app_sz, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(fake_app != MAP_FAILED);
    g4optics_saved_app_base = (uintptr_t)fake_app;

    static const uint32_t k_tbl[11] = { 0u, 0u, 1u, 0u, 0u, 1u, 0u, 0u, 0u, 0u, 1u };
    memcpy(fake_app + G4OPTICS_APPFW_FM_LENS_MOUNT_TBL_OFF, k_tbl, sizeof(k_tbl));
    *(uint32_t *)(fake_app + G4OPTICS_APPFW_MODEL_INDEX_OFF) = 3u; /* ZV-1M2 idx=3 -> orig=0 */

    g4optics_set_unlock_emount(1);
    TEST_ASSERT(g4optics_hook_prm_still_shutter_type() == 1u);
    TEST_ASSERT(g4optics_hook_fm_lens_mount() == 1u);

    g4optics_set_unlock_emount(0);
    TEST_ASSERT(g4optics_hook_prm_still_shutter_type() == 0u);
    TEST_ASSERT(g4optics_hook_fm_lens_mount() == 0u); /* 读取原表 idx=3 -> 0 */
    *(uint32_t *)(fake_app + G4OPTICS_APPFW_MODEL_INDEX_OFF) = 2u;
    TEST_ASSERT(g4optics_hook_fm_lens_mount() == 1u); /* idx=2 -> 1 */
    g4optics_set_unlock_emount(1);

    /* 2. 序言签名校验：写入精确 8B 序言后应调用 patch_thumb_jump 恰好 2 次 */
    static const uint8_t exp_shutter_type[8] = { 0x80u, 0xb5u, 0x00u, 0x20u, 0x00u, 0xafu, 0x80u, 0xbdu };
    static const uint8_t exp_lens_mount[8]   = { 0x04u, 0x4bu, 0x05u, 0x4au, 0x7bu, 0x44u, 0x7au, 0x44u };
    int before_jumps = s_patch_jump_count;
    memcpy(fake_app + G4OPTICS_APPFW_PRM_STILL_SHUTTER_TYPE_OFF, exp_shutter_type, 8u);
    memcpy(fake_app + G4OPTICS_APPFW_FM_LENS_MOUNT_OFF, exp_lens_mount, 8u);
    g4optics_install_emount_unlock_hooks((uintptr_t)fake_app);
    TEST_ASSERT(s_patch_jump_count == before_jumps + 2);
    munmap(fake_app, fake_app_sz);
    g4optics_saved_app_base = 0u;

    /* 3. PID 0x4074 镜头光学补偿 (0x40a1/0x40a2/0x40a3) AUTO 注入与 seq 继承 */
    uint8_t p4074[0x704u];
    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[4] = 0xaau; p4074[5] = 0xbbu; p4074[6] = 0xccu; p4074[7] = 0xddu;
    TEST_ASSERT(g5_apply_pid_4074_lens_comp_inplace(p4074, 0x704u, 0) == 0);
    TEST_ASSERT(g5_apply_pid_4074_lens_comp_inplace(p4074, 0x704u, 1) == 1);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x361u + 2u]) == 0x40a1u && p4074[0x369u] == 1u);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x36au + 2u]) == 0x40a2u && p4074[0x372u] == 1u);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x373u + 2u]) == 0x40a3u && p4074[0x37bu] == 1u);
    TEST_ASSERT(memcmp(&p4074[0x361u + 4u], &p4074[4], 4u) == 0);
}

static int mock_orig_mpr_set_playback_err(const void *p)
{
    (void)p;
    uint32_t op = 0u;
    long tid = 0L;
    uint64_t since = 0ULL;
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 1u && strcmp(g4media_mpr_op_name(op), "SetPlaybackParam") == 0);
    return -5;
}

static int mock_orig_mpr_enter_rec_real_err(const void *p)
{
    (void)p;
    uint32_t op = 0u;
    long tid = 0L;
    uint64_t since = 0ULL;
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 2u && strcmp(g4media_mpr_op_name(op), "EnterRec") == 0);
    return -22;
}

static void test_mpr_inflight_lock_tracker(void)
{
    g4media_mpr_inflight_reset_for_test();
    uint32_t op = 99u;
    long tid = 99L;
    uint64_t since = 99ULL;
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 0u && tid == 0L && since == 0ULL);

    /* 1. 多并发占用时 snapshot 优先返回最早进入的持有者（最可能是 g_integApiMutex 阻塞源） */
    g4media_mpr_inflight_enter(1u, 401L, 2000ULL);
    g4media_mpr_inflight_enter(2u, 400L, 1000ULL);
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 2u && tid == 400L && since == 1000ULL);
    g4media_mpr_inflight_exit_tid(2u, 999L);
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 2u && tid == 400L);
    g4media_mpr_inflight_exit_tid(2u, 400L);
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 1u && tid == 401L && since == 2000ULL);
    g4media_mpr_inflight_enter(1u, 401L, 2200ULL);
    g4media_mpr_inflight_exit_tid(1u, 401L);
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 1u && since == 2000ULL);
    g4media_mpr_inflight_exit_tid(1u, 401L);
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 0u);

    /* 2. wrapper 在失败与透传路径均必须清空 inflight 槽位，不泄漏状态 */
    int (*saved_pb)(const void *) = g4media_orig_mpr_set_playback_param;
    int (*saved_er)(const void *) = g4media_orig_mpr_enter_rec;
    g4media_orig_mpr_set_playback_param = mock_orig_mpr_set_playback_err;
    g4media_orig_mpr_enter_rec = mock_orig_mpr_enter_rec_real_err;

    uint8_t dummy[16] = {0};
    TEST_ASSERT(g4media_wrap_mpr_set_playback_param(dummy) == -5);
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 0u);

    TEST_ASSERT(g4media_wrap_mpr_enter_rec(dummy) == -22);
    g4media_mpr_inflight_snapshot(&op, &tid, &since);
    TEST_ASSERT(op == 0u);

    g4media_orig_mpr_set_playback_param = saved_pb;
    g4media_orig_mpr_enter_rec = saved_er;
}

static int      g_mock_fsys_format_calls = 0;
static uint8_t  g_mock_fsys_format_drv   = 0u;
static uint32_t g_mock_fsys_format_opt   = 0u;
static int mock_g4_fsys_format_v2(uint8_t drv_letter, uint32_t opt)
{
    g_mock_fsys_format_calls++;
    g_mock_fsys_format_drv = drv_letter;
    g_mock_fsys_format_opt = opt;
    return 0;
}

static uint32_t g_mock_mgmt_mask = 0u;
static int mock_mpr_mgmt5_del(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4;
    uint32_t op = 0u; g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 7u);
    g_mock_mgmt_mask |= (1u << 0);
    return 0;
}
static int mock_mpr_mgmt5_prot(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4;
    uint32_t op = 0u; g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 8u);
    g_mock_mgmt_mask |= (1u << 1);
    return 0;
}
static int mock_mpr_mgmt5_rot(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4;
    uint32_t op = 0u; g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 9u);
    g_mock_mgmt_mask |= (1u << 2);
    return 0;
}
static int mock_mpr_mgmt5_rat(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4;
    uint32_t op = 0u; g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 10u);
    g_mock_mgmt_mask |= (1u << 3);
    return 0;
}
static int mock_mpr_repair(const void *p)
{
    (void)p;
    uint32_t op = 0u; g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 11u);
    g_mock_mgmt_mask |= (1u << 4);
    return 0;
}
static int mock_mpr_flush_db(uint32_t mask)
{
    (void)mask;
    uint32_t op = 0u; g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 12u);
    g_mock_mgmt_mask |= (1u << 5);
    return 0;
}

static void test_fsys_format_v2_and_mpr_media_mgmt(void)
{
    g4media_query_inout_fn_t saved_qio = g4media_custom_query_inout;
    g4media_mpr_inflight_reset_for_test();
    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.fsys_format = mock_g4_fsys_format_v2;
    g4media_custom_query_inout = mock_query_inout_g4;
    g_mock_fsys_format_calls = 0;

    /* 1. 开关关闭时禁止格式化 */
    g4media_set_allow_in_camera_format(0);
    g_mock_sd_inserted = 1;
    TEST_ASSERT((uint32_t)g4media_c_fsys_format_v2('A', 0u) == 0x80010002u);
    TEST_ASSERT(g_mock_fsys_format_calls == 0);
    g4media_set_allow_in_camera_format(1);

    /* 2. 非 'A' 盘符安全拒绝，防止误格其他分区 */
    TEST_ASSERT((uint32_t)g4media_c_fsys_format_v2('B', 0u) == 0x80010002u);
    TEST_ASSERT((uint32_t)g4media_c_fsys_format_v2('C', 0u) == 0x80010002u);
    TEST_ASSERT(g_mock_fsys_format_calls == 0);

    /* 3. 无卡在位拒绝 */
    g_mock_sd_inserted = 0;
    TEST_ASSERT((uint32_t)g4media_c_fsys_format_v2('A', 0u) == 0x80010002u);
    TEST_ASSERT(g_mock_fsys_format_calls == 0);

    /* 4. 合法在位 SD 卡格式化：透传四代 Fsys_FormatV2 并清理设备缓存与 inflight 槽位 */
    g_mock_sd_inserted = 1;
    g4media_cache_store(0x1000u, "/dev/mmcaa", 'A');
    TEST_ASSERT(g4media_c_fsys_format_v2('A', 1u) == 0);
    TEST_ASSERT(g_mock_fsys_format_calls == 1 && g_mock_fsys_format_drv == 'A' && g_mock_fsys_format_opt == 1u);
    g4media_dev_cache_entry_t ce;
    TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) == 0);
    uint32_t op = 99u; g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 0u);

    /* 5. mpr Delete/Protect/Rotate/Rating/Repair/flushDB 透传与 inflight 清理校验 */
    g4media_orig_mpr_delete   = mock_mpr_mgmt5_del;
    g4media_orig_mpr_protect  = mock_mpr_mgmt5_prot;
    g4media_orig_mpr_rotate   = mock_mpr_mgmt5_rot;
    g4media_orig_mpr_rating   = mock_mpr_mgmt5_rat;
    g4media_orig_mpr_repair   = mock_mpr_repair;
    g4media_orig_mpr_flush_db = mock_mpr_flush_db;
    g_mock_mgmt_mask = 0u;

    TEST_ASSERT(g4media_wrap_mpr_delete(0u, 0u, 0u, 0u, 0u) == 0);
    TEST_ASSERT(g4media_wrap_mpr_protect(0u, 1u, 1u, 0u, 0u) == 0);
    TEST_ASSERT(g4media_wrap_mpr_rotate(0u, 90u, 0u, 0u, 0u) == 0);
    TEST_ASSERT(g4media_wrap_mpr_rating(0u, 5u, 0u, 0u, 0u) == 0);
    TEST_ASSERT(g4media_wrap_mpr_repair(NULL) == 0);
    TEST_ASSERT(g4media_wrap_mpr_flush_db(1u) == 0);
    TEST_ASSERT(g_mock_mgmt_mask == 0x3fu);
    g4media_mpr_inflight_snapshot(&op, NULL, NULL);
    TEST_ASSERT(op == 0u);

    g4media_orig_mpr_delete = NULL; g4media_orig_mpr_protect = NULL;
    g4media_orig_mpr_rotate = NULL; g4media_orig_mpr_rating = NULL;
    g4media_orig_mpr_repair = NULL; g4media_orig_mpr_flush_db = NULL;
    g4media_custom_query_inout = saved_qio;
}

static void test_creative_look_pp_synthesis_and_sd_recipes(void)
{
    g4isp_reset_look_recipes();

    /* 1. FL (0x0f) 在 0x4074 中的 COLOR_MODE 线码重映射 + 54B Picture Profile 合成 */
    uint8_t p4074[0x704u];
    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[4] = 0x55u; p4074[5] = 0x66u; p4074[6] = 0x77u; p4074[7] = 0x88u;
    p4074[G4ISP_4074_OFF_COLOR_MODE + 8u] = (uint8_t)G4ISP_G5_WIRE_FL;

    uint8_t raw_look = 0u;
    int pp_applied = 0;
    g4isp_apply_creative_look_in_4074(p4074, sizeof(p4074), 1, &raw_look, &pp_applied);
    TEST_ASSERT(raw_look == (uint8_t)G4ISP_G5_WIRE_FL && pp_applied == 1);
    TEST_ASSERT(p4074[G4ISP_4074_OFF_COLOR_MODE + 8u] == (uint8_t)G4ISP_G4_COLOR_DEEP);
    const uint8_t *pp = &p4074[G4ISP_4074_OFF_PP];
    TEST_ASSERT(pp[0] == 5u && pp[2] == 0x66u && pp[3] == 0x40u);
    TEST_ASSERT(memcmp(&pp[4], &p4074[4], 4u) == 0);
    TEST_ASSERT(pp[0x08u] == (uint8_t)G4ISP_PP_CM_CINEMA && (int8_t)pp[0x15u] == -4 &&
                pp[0x1au] == (uint8_t)G4ISP_PP_GAMMA_CINE1 && pp[0x35u] == 1u);

    /* 2. 用户手动开启原生 PP1..10 (pp[0x35] != 0) 时必须无条件让路，绝不覆盖用户曲线 */
    uint8_t user_pp[G4ISP_PP_MSG_SIZE];
    g4isp_init_pp_54b_defaults(user_pp);
    user_pp[0x1au] = 8u; /* e.g. CINE3 gamma */
    user_pp[0x35u] = 8u; /* PP8 Active */
    g4isp_set_active_g5_look((uint8_t)G4ISP_G5_WIRE_IN);
    TEST_ASSERT(g4isp_on_live_pp_tx(user_pp, sizeof(user_pp), 1) == 0);
    TEST_ASSERT(user_pp[0x1au] == 8u && user_pp[0x35u] == 8u);

    /* 关闭原生 PP 后，恢复活跃 Creative Look (IN: PRO=3, CINE2=7) 合成 */
    user_pp[0x35u] = 0u;
    TEST_ASSERT(g4isp_on_live_pp_tx(user_pp, sizeof(user_pp), 1) == 1);
    TEST_ASSERT(user_pp[0x08u] == (uint8_t)G4ISP_PP_CM_PRO &&
                user_pp[0x1au] == (uint8_t)G4ISP_PP_GAMMA_CINE2 &&
                (int8_t)user_pp[0x17u] == 3 && user_pp[0x35u] == 1u);

    /* 3. SD 卡自定义胶片配方 ASTRA/looks/fl.ini 解析（含数字/字符串枚举/非法值保护） */
    const char *sd_root = "/tmp/test_astra_look_sd_f4";
    (void)mkdir(sd_root, 0755);
    (void)mkdir("/tmp/test_astra_look_sd_f4/ASTRA", 0755);
    (void)mkdir("/tmp/test_astra_look_sd_f4/ASTRA/looks", 0755);
    static const char custom_fl[] =
        "color_mode=22\ngamma=14\nblack_level=-12\nsaturation=99\ndepth_r=-7\ncolor_phase=-99\n";
    TEST_ASSERT(g4astra_write_atomic_buf("/tmp/test_astra_look_sd_f4/ASTRA/looks/fl.ini",
                                         custom_fl, sizeof(custom_fl) - 1u) == 0);
    TEST_ASSERT(g4isp_load_custom_look_recipes_from_sd(sd_root) == 1);
    memset(&p4074[G4ISP_4074_OFF_PP], 0, G4ISP_PP_MSG_SIZE);
    p4074[G4ISP_4074_OFF_COLOR_MODE + 8u] = (uint8_t)G4ISP_G5_WIRE_FL;
    g4isp_apply_creative_look_in_4074(p4074, sizeof(p4074), 1, &raw_look, &pp_applied);
    TEST_ASSERT(pp_applied == 1);
    TEST_ASSERT(pp[0x08u] == (uint8_t)G4ISP_PP_CM_BT2020 && pp[0x1au] == (uint8_t)G4ISP_PP_GAMMA_HLG2);
    TEST_ASSERT((int8_t)pp[0x17u] == -12);
    TEST_ASSERT((int8_t)pp[0x15u] == 32 && (int8_t)pp[0x0fu] == -7 && (int8_t)pp[0x16u] == -7);

    /* 字符串枚举与非法线码(1)消毒校验 */
    static const char named_fl[] = "color_mode=CINEMA\ngamma=CINE4\n";
    g4isp_parse_pp_recipe_buf(&g4isp_look_recipes[0], named_fl, sizeof(named_fl) - 1u);
    TEST_ASSERT(g4isp_look_recipes[0].color_mode == (uint8_t)G4ISP_PP_CM_CINEMA &&
                g4isp_look_recipes[0].gamma == (uint8_t)G4ISP_PP_GAMMA_CINE4);
    static const char bad_cm_fl[] = "color_mode=1\ngamma=2\n";
    g4isp_parse_pp_recipe_buf(&g4isp_look_recipes[0], bad_cm_fl, sizeof(bad_cm_fl) - 1u);
    TEST_ASSERT(g4isp_look_recipes[0].color_mode == (uint8_t)G4ISP_PP_CM_STILL &&
                g4isp_look_recipes[0].gamma == (uint8_t)G4ISP_PP_GAMMA_STILL);

    (void)unlink("/tmp/test_astra_look_sd_f4/ASTRA/looks/fl.ini");
    g4isp_reset_look_recipes();
}

static void test_f7_anti_flicker_burst_and_custom_key_kv(void)
{
    /* 1. 防闪烁 PID 0x4116 @+0x5d8 注入 */
    uint8_t p4074[0x704u];
    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[4] = 0x12u; p4074[5] = 0x34u; p4074[6] = 0x56u; p4074[7] = 0x78u;
    TEST_ASSERT(g5_apply_pid_4074_anti_flicker_inplace(p4074, sizeof(p4074), 0) == 0);
    TEST_ASSERT(g5_apply_pid_4074_anti_flicker_inplace(p4074, sizeof(p4074), 1) == 1);
    TEST_ASSERT(g5_ipc_u16le(&p4074[0x5d8u + 2u]) == 0x4116u && p4074[0x5e0u] == 1u);

    /* 2. NID 0x1006 20 连拍滑动窗口峰值水位统计 */
    g5_nid_1006_burst_stats_t bs;
    memset(&bs, 0, sizeof(bs));
    uint32_t pk = 0u;
    for (uint32_t i = 0u; i < 12u; i++) {
        pk = g5_nid_1006_record_burst(&bs, 1000ULL + i * 50ULL, (i % 2u == 0u) ? 1 : 2);
    }
    TEST_ASSERT(pk == 12u && bs.total == 12u && bs.inplace == 6u && bs.realloc_cnt == 6u);
    /* 跨过 1s 窗口，峰值保留 12/s */
    pk = g5_nid_1006_record_burst(&bs, 2500ULL, 3);
    TEST_ASSERT(pk == 12u && bs.win_cnt == 1u && bs.skip == 1u && bs.total == 13u);

    /* 3. CustomKey/Fn 连续快速写入 24 键防抖合并压测与重加载校验 */
    const char *kv_path = "/tmp/test_g4backup_f7_customkey.bin";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    g4backup_set_debounce_ms(50u);
    TEST_ASSERT(g4backup_hook_write(0x02cfu, 0x02cf2000u, NULL) == -1);
    for (uint32_t i = 0u; i < 24u; i++) {
        uint8_t val[2] = { (uint8_t)(0x20u + i), (uint8_t)(0x80u + i) };
        TEST_ASSERT(g4backup_hook_write_vsize(0x02cfu, 0x02cf2000u + i, val, 2u) == 0);
    }
    /* 已登记 2B schema 后再经无尺寸 hook_write 连续覆写 24 键并防抖合并 */
    for (uint32_t i = 0u; i < 24u; i++) {
        uint8_t val2[2] = { (uint8_t)(0x10u + i), (uint8_t)i };
        TEST_ASSERT(g4backup_hook_write(0x02cfu, 0x02cf2000u + i, val2) == 0);
    }
    TEST_ASSERT(g4backup_hook_sync_subsystem(0x02cfu) == 0);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    for (uint32_t i = 0u; i < 24u; i++) {
        uint8_t r2[2] = {0};
        TEST_ASSERT(g4backup_hook_nread(0x02cf2000u + i, r2, 2u) == 2);
        TEST_ASSERT(r2[0] == (uint8_t)(0x10u + i) && r2[1] == (uint8_t)i);
    }
    (void)unlink(kv_path);
}

static uint32_t s_mock_uvc_calls = 0u;
static int mock_uvc_ok_2arg(void *a0, void *a1)
{
    (void)a0;
    s_mock_uvc_calls++;
    if (a1) {
        *(uint32_t *)a1 = 0u;
    }
    return 0;
}

static void test_f6_uvc_streaming_hdmi_and_iem_suppression(void)
{
    /* 1. F6: USB UVC/UAC Streaming Category 0x21 状态机 0->1->2->3->2->1->0 与 BusPower 让权/旁路 */
    g4usb_orig_UvcOpen        = mock_uvc_ok_2arg;
    g4usb_orig_UvcClose       = mock_uvc_ok_2arg;
    g4usb_orig_UvcStartCfg    = mock_uvc_ok_2arg;
    g4usb_orig_UvcStopCfg     = mock_uvc_ok_2arg;
    g4usb_orig_UvcStartStream = mock_uvc_ok_2arg;
    g4usb_orig_UvcStopStream  = mock_uvc_ok_2arg;
    g_g4usb_real_host_ready = 1;
    g_g4usb_usb_base = 0; /* 测试模式下跳过 real libBusPower dlopen，但仍计数与刷盘 */
    g_g4usb_pre_msc_flush_cb = mock_pre_msc_flush;
    s_mock_pre_msc_flush_calls = 0;
    s_mock_uvc_calls = 0u;
    g_g4usb_uvc_buspower_handoffs = 0u;
    __atomic_store_n(&g_g4usb_uvc_state, 0, __ATOMIC_RELEASE);
    g4usb_set_uvc_streaming_enabled(1);

    uint32_t uvc_req = 1u;
    uint32_t uvc_out = 0xdeadbeefu;
    TEST_ASSERT(g4usb_hook_UvcOpen(&uvc_req, &uvc_out) == 0 && uvc_out == 0u && g4usb_get_uvc_state() == 1);
    TEST_ASSERT(g4usb_hook_UvcStartCfg(&uvc_req, &uvc_out) == 0 && g4usb_get_uvc_state() == 2);
    TEST_ASSERT(g4usb_hook_UvcStartStream(&uvc_req, &uvc_out) == 0 && g4usb_get_uvc_state() == 3);
    TEST_ASSERT(g4usb_hook_UvcStopStream(&uvc_req, &uvc_out) == 0 && g4usb_get_uvc_state() == 2);
    TEST_ASSERT(g4usb_hook_UvcStopCfg(&uvc_req, &uvc_out) == 0 && g4usb_get_uvc_state() == 1);
    TEST_ASSERT(g4usb_hook_UvcClose(&uvc_req, &uvc_out) == 0 && g4usb_get_uvc_state() == 0);
    TEST_ASSERT(s_mock_uvc_calls == 6u && g_g4usb_uvc_buspower_handoffs == 3u && s_mock_pre_msc_flush_calls == 3);

    /* uvc_streaming=0 旁路清零返回 0；QEMU 模式 (real_host_ready=0) 亦安全清零 */
    g4usb_set_uvc_streaming_enabled(0);
    uvc_out = 0x12345678u;
    TEST_ASSERT(g4usb_hook_UvcOpen(&uvc_req, &uvc_out) == 0 && uvc_out == 0u && s_mock_uvc_calls == 6u);
    g4usb_set_uvc_streaming_enabled(1);
    g_g4usb_real_host_ready = 0;
    uvc_out = 0xabcdef01u;
    TEST_ASSERT(g4usb_hook_UvcStartStream(&uvc_req, &uvc_out) == 0 && uvc_out == 0u && s_mock_uvc_calls == 6u);

    /* 2. Micro-HDMI 热插拔状态同步 (0x0273 / 0x08010001 / 0x020f0008 / 0x020f0009) */
    g_g4usb_hdmi_connected = 0;
    g_g4usb_hdmi_seen = 0;
    TEST_ASSERT(g4usb_is_usb_allowed_event(G5_PHY_KEYCODE_HDMI_JACK));
    TEST_ASSERT(g4usb_is_usb_allowed_event(G5_RAW_PHY_KEYCODE_HDMI_JACK));
    TEST_ASSERT(g4usb_is_usb_allowed_event(G5_EVENT_INPUT_HDMI_JACK_ON));
    TEST_ASSERT(g4usb_is_usb_allowed_event(G5_EVENT_INPUT_HDMI_JACK_OFF));
    TEST_ASSERT(g4usb_filter_callback_event(G5_RAW_PHY_KEYCODE_HDMI_JACK, 1) == 0);
    TEST_ASSERT(g4usb_is_hdmi_connected() == 1);
    uint32_t hdmi_out[4] = {0};
    TEST_ASSERT(g4usb_hook_ob5_GetPhyKeyStatusCache(NULL, (int)G5_RAW_PHY_KEYCODE_HDMI_JACK, hdmi_out) == 1);
    TEST_ASSERT(hdmi_out[2] == 1u);
    TEST_ASSERT(g4usb_filter_callback_event(G5_EVENT_INPUT_HDMI_JACK_OFF, 0) == 0);
    TEST_ASSERT(g4usb_is_hdmi_connected() == 0);
    TEST_ASSERT(g4usb_hook_ob5_GetPhyKeyStatusCache(NULL, (int)G5_PHY_KEYCODE_HDMI_JACK, hdmi_out) == 0);

    /* 3. Clean HDMI (0x02cf049a) 与 IEM/Creators' 弹窗抑制 (0x02cf0b71 / 0x02cf0b8a) 虚拟默认值与 KV 覆盖 */
    const char *kv_path = "/tmp/test_g4backup_f6_hdmi_iem.bin";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    uint8_t bv = 0xffu;
    /* 默认 hide_iem_nag=1 -> 1; hdmi_clean_output=0 -> -1 */
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_IEM_INSTALL_INVALID, &bv, 1u) == 1 && bv == 1u);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_IEM_INSTALL_PHONE_INVALID, &bv, 1u) == 1 && bv == 1u);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_HDMI_INFO_DISPLAY, &bv, 1u) == -1);

    g4backup_set_hdmi_clean_default(1);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_HDMI_INFO_DISPLAY, &bv, 1u) == 1 && bv == 0u);
    /* 用户显式写入必须覆盖虚拟默认值 */
    uint8_t user_on = 1u;
    TEST_ASSERT(g4backup_hook_write_vsize(0x02cfu, G4BACKUP_BKID_HDMI_INFO_DISPLAY, &user_on, 1u) == 0);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_HDMI_INFO_DISPLAY, &bv, 1u) == 1 && bv == 1u);
    g4backup_set_hide_iem_nag_default(0);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_IEM_INSTALL_INVALID, &bv, 1u) == -1);
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g_g4usb_pre_msc_flush_cb = NULL;
}

static void test_a4_input_sched_and_touch_wake_lifecycle(void)
{
    g4input_touch_wake_state_t wst = { 0u, 0u, 0ULL };
    /* 首次 UI_READY 唤醒放行，100ms 内重复 UI_READY 去重拦截 */
    TEST_ASSERT(g4input_touch_wake_should_fire(&wst, 1u, 1000ULL, 500ULL) == 1);
    TEST_ASSERT(g4input_touch_wake_should_fire(&wst, 1u, 1100ULL, 500ULL) == 0);
    /* WBI_WAKE (reason=2) 立即切换唤醒放行 */
    TEST_ASSERT(g4input_touch_wake_should_fire(&wst, 2u, 1200ULL, 500ULL) == 1);
    /* 超过最小间隔后再允许同源唤醒 */
    TEST_ASSERT(g4input_touch_wake_should_fire(&wst, 2u, 1800ULL, 500ULL) == 1);
    TEST_ASSERT(wst.wake_count == 3u);

    /* drawFramebuffer 小于 100 帧门限时不得提前清零 FAILCNT */
    g4sched_fail_cleared = 0u;
    g4sched_on_frame_drawn(1u);
    g4sched_on_frame_drawn(99u);
    TEST_ASSERT(g4sched_fail_cleared == 0u);
    init_bridge_sched(0u);
}

static void test_cont_shooting_401b_and_hi_plus_fix(void)
{
    uint8_t orig_cap = 0u, new_cap = 0u, orig_spd = 0u, new_spd = 0u;

    /* 1. PID 0x401b: G5 Hi (cap=0x21, spd=0) with hi_plus=0 -> ZV-E10 Hi (cap=0x01, spd=0) */
    uint8_t m401b[16];
    memset(m401b, 0, sizeof(m401b));
    m401b[0] = 5u; m401b[2] = 0x1bu; m401b[3] = 0x40u;
    m401b[8] = 0x21u; m401b[9] = 0u;
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 0,
                                                      &orig_cap, &new_cap, &orig_spd, &new_spd) == 1);
    TEST_ASSERT(orig_cap == 0x21u && new_cap == 0x01u && orig_spd == 0u && new_spd == 0u);
    TEST_ASSERT(m401b[8] == 0x01u && m401b[9] == 0u);
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 0, NULL, NULL, NULL, NULL) == 0);

    /* 2. PID 0x401b: G5 Hi (cap=0x21, spd=0) with hi_plus=1 -> ZV-E10 Hi+ (cap=0x01, spd=3) */
    m401b[8] = 0x21u; m401b[9] = 0u;
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 1,
                                                      &orig_cap, &new_cap, &orig_spd, &new_spd) == 1);
    TEST_ASSERT(orig_cap == 0x21u && new_cap == 0x01u && orig_spd == 0u && new_spd == 3u);
    TEST_ASSERT(m401b[8] == 0x01u && m401b[9] == 3u);
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 1, NULL, NULL, NULL, NULL) == 0);

    /* 3. PID 0x401b: cap=0x01, spd=0 with hi_plus=1 -> spd=3 */
    m401b[8] = 0x01u; m401b[9] = 0u;
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 1,
                                                      &orig_cap, &new_cap, &orig_spd, &new_spd) == 1);
    TEST_ASSERT(orig_cap == 0x01u && new_cap == 0x01u && orig_spd == 0u && new_spd == 3u);
    TEST_ASSERT(m401b[8] == 0x01u && m401b[9] == 3u);

    /* 4. PID 0x401b: cap=0x21, spd=3 with hi_plus=0 -> cap=0x01, spd=3 */
    m401b[8] = 0x21u; m401b[9] = 3u;
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 0,
                                                      &orig_cap, &new_cap, &orig_spd, &new_spd) == 1);
    TEST_ASSERT(orig_cap == 0x21u && new_cap == 0x01u && orig_spd == 3u && new_spd == 3u);
    TEST_ASSERT(m401b[8] == 0x01u && m401b[9] == 3u);

    /* 5. Mid (0x01/1), Lo (0x1a/2 -> 0x01/2), Single (0x00/0) speeds unchanged for hi_plus=0 and hi_plus=1 */
    m401b[8] = 0x01u; m401b[9] = 1u;
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 0, NULL, NULL, NULL, NULL) == 0);
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 1, NULL, NULL, NULL, NULL) == 0);
    TEST_ASSERT(m401b[8] == 0x01u && m401b[9] == 1u);
    for (int hi = 0; hi <= 1; ++hi) {
        m401b[8] = 0x1au; m401b[9] = 2u;
        TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, hi, NULL, NULL, NULL, NULL) == 1);
        TEST_ASSERT(m401b[8] == 0x01u && m401b[9] == 2u);
        TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, hi, NULL, NULL, NULL, NULL) == 0);
    }
    m401b[8] = 0x00u; m401b[9] = 0u;
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 0, NULL, NULL, NULL, NULL) == 0);
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(m401b, 20u, 1, NULL, NULL, NULL, NULL) == 0);
    TEST_ASSERT(m401b[8] == 0x00u && m401b[9] == 0u);

    /* 6. PID 0x400e: drv=1, spd=0 untouched when hi_plus=0, upgraded 0->3 when hi_plus=1; drv=0 or spd=1/2 untouched */
    uint8_t m400e[16];
    memset(m400e, 0, sizeof(m400e));
    m400e[0] = 5u; m400e[2] = 0x0eu; m400e[3] = 0x40u;
    m400e[8] = 1u; m400e[9] = 0u;
    TEST_ASSERT(g5_apply_pid_400e_cont_hi_plus_inplace(m400e, 20u, 0, &orig_spd, &new_spd) == 0);
    TEST_ASSERT(m400e[9] == 0u);
    TEST_ASSERT(g5_apply_pid_400e_cont_hi_plus_inplace(m400e, 20u, 1, &orig_spd, &new_spd) == 1);
    TEST_ASSERT(orig_spd == 0u && new_spd == 3u && m400e[9] == 3u);
    TEST_ASSERT(g5_apply_pid_400e_cont_hi_plus_inplace(m400e, 20u, 1, NULL, NULL) == 0);
    m400e[8] = 0u; m400e[9] = 0u;
    TEST_ASSERT(g5_apply_pid_400e_cont_hi_plus_inplace(m400e, 20u, 1, NULL, NULL) == 0);
    m400e[8] = 1u; m400e[9] = 1u;
    TEST_ASSERT(g5_apply_pid_400e_cont_hi_plus_inplace(m400e, 20u, 1, NULL, NULL) == 0);
    m400e[8] = 1u; m400e[9] = 2u;
    TEST_ASSERT(g5_apply_pid_400e_cont_hi_plus_inplace(m400e, 20u, 1, NULL, NULL) == 0);

    /* 7. PID 0x4074: embedded PID 0x400e @+0x4a */
    uint8_t p4074[0x710u];
    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[0x4au] = 5u; p4074[0x4au + 2u] = 0x0eu; p4074[0x4au + 3u] = 0x40u;
    p4074[0x4au + 8u] = 1u; p4074[0x4au + 9u] = 0u;
    TEST_ASSERT(g5_apply_pid_4074_cont_hi_plus_inplace(p4074, 0x704u, 0) == 0);
    TEST_ASSERT(p4074[0x53u] == 0u);
    TEST_ASSERT(g5_apply_pid_4074_cont_hi_plus_inplace(p4074, 0x704u, 1) == 1);
    TEST_ASSERT(p4074[0x53u] == 3u);
    TEST_ASSERT(g5_apply_pid_4074_cont_hi_plus_inplace(p4074, 0x704u, 1) == 0);

    /* 8. g4astra_cfg: default cont_hi_plus=0, parse 1/0, template includes cont_hi_plus= */
    g4astra_cfg_t cfg;
    g4astra_cfg_set_defaults(&cfg);
    TEST_ASSERT(cfg.cont_hi_plus == 0);
    static const char ini_on[] = "[astra]\ncont_hi_plus=1\n";
    g4astra_cfg_parse_buf(&cfg, ini_on, sizeof(ini_on) - 1u);
    TEST_ASSERT(cfg.cont_hi_plus == 1);
    static const char ini_off[] = "[astra]\ncont_hi_plus=0\n";
    g4astra_cfg_parse_buf(&cfg, ini_off, sizeof(ini_off) - 1u);
    TEST_ASSERT(cfg.cont_hi_plus == 0);

    const char *tmp_ini = "/tmp/test_astra_cont_hi_plus.ini";
    (void)unlink(tmp_ini);
    cfg.cont_hi_plus = 1;
    TEST_ASSERT(cfg.touch_fullscreen == 1);
    const char native_ini[] = "touch_fullscreen=0\n";
    g4astra_cfg_parse_buf(&cfg, native_ini, sizeof(native_ini)-1u);
    TEST_ASSERT(cfg.touch_fullscreen == 0);
    const char edge_ini[] = "touch_fullscreen=1\n";
    g4astra_cfg_parse_buf(&cfg, edge_ini, sizeof(edge_ini)-1u);
    TEST_ASSERT(cfg.touch_fullscreen == 1);
    int32_t area[4] = {16, 623, 10, 469};
    TEST_ASSERT(!g4input_touch_fullscreen(area, 0u, 0));
    TEST_ASSERT(!g4input_touch_fullscreen(area, 3u, 1) && area[0] == 16);
    TEST_ASSERT(g4input_touch_fullscreen(area, 0u, 1));
    TEST_ASSERT(area[0] == 0 && area[1] == 639 && area[2] == 0 && area[3] == 479);
    TEST_ASSERT(!g4input_touch_fullscreen(area, 0u, 1));
    area[0] = 320;
    TEST_ASSERT(!g4input_touch_fullscreen(area, 0u, 1));
    int32_t wide[4] = {0, 639, 60, 419};
    TEST_ASSERT(!g4input_touch_fullscreen(wide, 1u, 1));
    TEST_ASSERT(g4input_touch_fullscreen(wide, 0u, 1) && wide[2] == 0 && wide[3] == 479);
    int32_t edge[4] = {80, 558, 60, 419};
    TEST_ASSERT(!g4input_touch_fullscreen(edge, 0u, 1));
    edge[1] = 559;
    edge[3] = 418;
    TEST_ASSERT(!g4input_touch_fullscreen(edge, 0u, 1));
    edge[3] = 419;
    TEST_ASSERT(g4input_touch_fullscreen(edge, 0u, 1));
    TEST_ASSERT(g4astra_cfg_write_template(tmp_ini, &cfg) == 0);
    char rbuf[4096];
    size_t rlen = 0u;
    TEST_ASSERT(g4astra_read_file_bounded(tmp_ini, rbuf, sizeof(rbuf) - 1u, &rlen) == 0);
    rbuf[rlen] = '\0';
    TEST_ASSERT(strstr(rbuf, "cont_hi_plus=1") != NULL);
    TEST_ASSERT(strstr(rbuf, "touch_fullscreen=1") != NULL);
    (void)unlink(tmp_ini);
}

static int      g_mock_rec_err_calls  = 0;
static uint32_t g_mock_rec_err_id     = 0u;
static uint32_t g_mock_rec_err_code   = 0u;
static int      g_mock_writer_cb_calls = 0;
static uint32_t g_mock_writer_cb_evt  = 0u;
static int      g_mock_xdmac_calls    = 0;
static int      g_mock_xdmac_rc       = 0;
static int      g_mock_blog_calls     = 0;
static uint32_t g_mock_blog_last_sz   = 0u;
static uint16_t g_mock_blog_last_sub  = 0u;

static void mock_orig_notify_movie_rec_err(uint32_t id, uint32_t err)
{
    g_mock_rec_err_calls++;
    g_mock_rec_err_id   = id;
    g_mock_rec_err_code = err;
}

static void mock_orig_movie_writer_cb(uint32_t p0, uint32_t evt, int p2, void *p3, uint32_t p4, void *p5)
{
    (void)p0; (void)p2; (void)p3; (void)p4; (void)p5;
    g_mock_writer_cb_calls++;
    g_mock_writer_cb_evt = evt;
}

static int mock_orig_xdmac_transfer(void *self)
{
    (void)self;
    g_mock_xdmac_calls++;
    return g_mock_xdmac_rc;
}

static int mock_orig_xavcs_blog(const void *pkt, uint32_t size)
{
    g_mock_blog_calls++;
    g_mock_blog_last_sz = size;
    if (pkt && size >= 4u) {
        g_mock_blog_last_sub = g4media_rd16((const uint8_t *)pkt + 2u);
    }
    return 0;
}

static void test_backup_mpr_subsys_02f9_and_rec_diag_hooks(void)
{
    const char *kv_path = "/tmp/test_g5_backup_02f9.kv";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    g4backup_orig_read         = mock_g4_bk_read;
    g4backup_orig_write        = mock_g4_bk_write;
    g4backup_orig_sync_subsys  = mock_g4_bk_sync_subsys;
    g4backup_orig_reset_subsys = mock_g4_bk_reset_subsys;
    g_mock_g4_bk_read_calls    = 0;
    g_mock_g4_bk_write_calls   = 0;
    g_mock_g4_bk_sync_sub_calls  = 0;
    g_mock_g4_bk_reset_sub_calls = 0;

    /* 1. 0x02f90014 (xavcsMovieMeta::Init): 返回 1 字节 0, 不脏盘、不透传 Gen4 */
    uint8_t meta_sentinel[4] = { 0xaau, 0xbbu, 0xccu, 0xddu };
    TEST_ASSERT(g4backup_hook_read(G4BACKUP_BKID_MPR_EXT_RTM, meta_sentinel) == 1);
    TEST_ASSERT(meta_sentinel[0] == 0u);
    TEST_ASSERT(meta_sentinel[1] == 0xbbu && meta_sentinel[2] == 0xccu && meta_sentinel[3] == 0xddu);
    TEST_ASSERT(g4backup_hook_get_datasize(G4BACKUP_BKID_MPR_EXT_RTM) == 1);
    TEST_ASSERT(g4backup_dirty == 0 && g_mock_g4_bk_read_calls == 0);

    /* 2. 0x02f9001a / 0x02f9001b (DcfNamer 2B): 默认返回 2 字节 0, 写入后以 2B 持久化并重载 */
    uint8_t dcf_buf[4] = { 0x55u, 0x66u, 0x77u, 0x88u };
    TEST_ASSERT(g4backup_hook_read(G4BACKUP_BKID_MPR_DCF_FOLDER_NO_A, dcf_buf) == 2);
    TEST_ASSERT(dcf_buf[0] == 0u && dcf_buf[1] == 0u && dcf_buf[2] == 0x77u && dcf_buf[3] == 0x88u);
    TEST_ASSERT(g4backup_hook_read(G4BACKUP_BKID_MPR_DCF_FOLDER_NO_B, dcf_buf) == 2);
    TEST_ASSERT(dcf_buf[0] == 0u && dcf_buf[1] == 0u);

    uint16_t w16 = 0x0123u;
    uint16_t r16 = 0u;
    TEST_ASSERT(g4backup_hook_write(G4BACKUP_SUBSYS_G5_MPR, G4BACKUP_BKID_MPR_DCF_FOLDER_NO_A, &w16) == 0);
    TEST_ASSERT(g4backup_hook_sync_subsystem(G4BACKUP_SUBSYS_G5_MPR) == 0);
    /* 同时写一条 0x02cf 键以验证后续 0x02f9 reset 不会抹掉 0x02cf 设置 */
    uint8_t cf_val = 0x42u;
    TEST_ASSERT(g4backup_hook_write_vsize(G4BACKUP_SUBSYS_G5, 0x02cf0100u, &cf_val, 1u) == 0);
    TEST_ASSERT(g4backup_hook_sync_subsystem(G4BACKUP_SUBSYS_G5) == 0);

    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    g4backup_orig_read         = mock_g4_bk_read;
    g4backup_orig_write        = mock_g4_bk_write;
    g4backup_orig_sync_subsys  = mock_g4_bk_sync_subsys;
    g4backup_orig_reset_subsys = mock_g4_bk_reset_subsys;
    TEST_ASSERT(g4backup_hook_read(G4BACKUP_BKID_MPR_DCF_FOLDER_NO_A, &r16) == 2);
    TEST_ASSERT(r16 == 0x0123u);
    TEST_ASSERT(g_mock_g4_bk_read_calls == 0 && g_mock_g4_bk_write_calls == 0);

    /* 3. 0x02f90025 (StillRemain 4B): nread 返回 4 字节 0 */
    uint32_t r32 = 0xdeadbeefu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_MPR_STILL_REMAIN_RSV, &r32, 4u) == 4);
    TEST_ASSERT(r32 == 0u);

    /* 4. 恢复大块缓存 0x02f90019 (32KB): nread 返回 -1, write 返回 0 且不入 KV/不调 Gen4 */
    size_t kv_before = g4backup_kv_count;
    uint8_t big_blob[16];
    memset(big_blob, 0x5au, sizeof(big_blob));
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_MPR_RESUME_INFO, big_blob, sizeof(big_blob)) == -1);
    TEST_ASSERT(g4backup_hook_write(G4BACKUP_SUBSYS_G5_MPR, G4BACKUP_BKID_MPR_RESUME_INFO, big_blob) == 0);
    TEST_ASSERT(g4backup_hook_write_vsize(G4BACKUP_SUBSYS_G5_MPR, G4BACKUP_BKID_MPR_RESUME_INFO, big_blob, 0x8000u) == 0);
    TEST_ASSERT(g4backup_kv_count == kv_before && g_mock_g4_bk_write_calls == 0);

    /* 5. reset_subsystem(0x02f9) 仅清理 0x02f9 键值，保留 0x02cf 键 */
    TEST_ASSERT(g4backup_hook_reset_subsystem(G4BACKUP_SUBSYS_G5_MPR, 0u) == 0);
    TEST_ASSERT(g4backup_hook_read(G4BACKUP_BKID_MPR_DCF_FOLDER_NO_A, &r16) == 2 && r16 == 0u);
    uint8_t cf_out = 0u;
    TEST_ASSERT(g4backup_hook_read(0x02cf0100u, &cf_out) == 1 && cf_out == 0x42u);
    TEST_ASSERT(g_mock_g4_bk_reset_sub_calls == 0);

    /* 6. libmp5 录像诊断 GOT/vtable 槽位安装与转发校验 */
    reset_bridge_state();
    g_mock_got_rec_cnt = 0u;
    g4media_custom_got_hook_cb = mock_record_got_hook;
    g4media_orig_mpr_notify_movie_rec_err = mock_orig_notify_movie_rec_err;
    g4media_orig_mpr_movie_writer_cb      = mock_orig_movie_writer_cb;
    g4media_orig_xdmac_transfer           = mock_orig_xdmac_transfer;
    g4media_install_c_fsys_got_hooks(0x10000000u, 0x20000000u, 0x30000000u);
    g4media_custom_got_hook_cb = NULL;

    static const uintptr_t diag_slots[4] = { 0x00287894u, 0x00287830u, 0x00282888u, G4MEDIA_MP5_GOT_GET_AUDIO_INFO_READ_LIST };
    for (size_t k = 0u; k < 4u; k++) {
        int found = 0;
        for (size_t j = 0u; j < g_mock_got_rec_cnt; j++) {
            if (g_mock_got_recs[j].mod_base == 0x20000000u &&
                g_mock_got_recs[j].got_off == diag_slots[k]) {
                found = 1;
                break;
            }
        }
        TEST_ASSERT(found == 1);
    }

    g_mock_rec_err_calls = 0;
    g_mock_writer_cb_calls = 0;
    g_mock_xdmac_calls = 0;
    g_mock_xdmac_rc = -7;
    g4media_mp5_base = 0u;
    g4media_wrap_mpr_notify_movie_rec_err(0x1000u, 2u);
    g4media_wrap_mpr_movie_writer_cb(0u, 0x40000001u, 0, NULL, 0u, NULL);
    TEST_ASSERT(g4media_wrap_xdmac_transfer((void *)0x1234u) == -7);
    TEST_ASSERT(g_mock_rec_err_calls == 1 && g_mock_rec_err_id == 0x1000u && g_mock_rec_err_code == 2u);
    TEST_ASSERT(g_mock_writer_cb_calls == 1 && g_mock_writer_cb_evt == 0x40000001u);
    TEST_ASSERT(g_mock_xdmac_calls == 1);

    /* 7. XavcsMovieWriter::blog 探针透传与边界校验 */
    g4media_orig_xavcs_blog = mock_orig_xavcs_blog;
    g4media_xavcs_blog_ee_logs = 0u;
    g4media_xavcs_blog_misc_logs = 0u;
    g_mock_blog_calls = 0;
    uint8_t blog_eb[16] = {0};
    g4media_wr16(blog_eb + 0x00u, 0x2310u);
    g4media_wr16(blog_eb + 0x02u, 0xeb04u);
    g4media_wr32(blog_eb + 0x08u, 0x1234u);
    g4media_wr32(blog_eb + 0x0cu, 0x5678u);
    TEST_ASSERT(g4media_hook_xavcs_blog(blog_eb, sizeof(blog_eb)) == 0);
    TEST_ASSERT(g_mock_blog_calls == 1 && g_mock_blog_last_sub == 0xeb04u && g_mock_blog_last_sz == 16u);
    uint8_t blog_ee[24] = {0};
    g4media_wr16(blog_ee + 0x00u, 0x2310u);
    g4media_wr16(blog_ee + 0x02u, 0xee0eu);
    g4media_wr32(blog_ee + 0x08u, 0u);
    g4media_wr32(blog_ee + 0x0cu, 1u);
    TEST_ASSERT(g4media_hook_xavcs_blog(blog_ee, sizeof(blog_ee)) == 0);
    TEST_ASSERT(g_mock_blog_calls == 2 && g_mock_blog_last_sub == 0xee0eu && g_mock_blog_last_sz == 24u);
    TEST_ASSERT(g4media_hook_xavcs_blog(NULL, 0u) == 0 && g_mock_blog_calls == 3);
    uint8_t blog_tiny[2] = { 0x10u, 0x23u };
    TEST_ASSERT(g4media_hook_xavcs_blog(blog_tiny, 2u) == 0 && g_mock_blog_calls == 4);

    (void)unlink(kv_path);
}

static uint32_t g_mock_ai_seen_ptr = 0u;
static uint32_t g_mock_ai_seen_entry1[4] = {0};
static int      g_mock_ai_orig_calls = 0;

static uint32_t mock_orig_get_audio_info_read_list(uint32_t stream_id, uint32_t user_id,
                                                   void *out_vec, uint32_t add_end_info)
{
    (void)user_id; (void)out_vec; (void)add_end_info;
    g_mock_ai_orig_calls++;
    if (g4media_mp5_base != 0u && stream_id == 0u) {
        g_mock_ai_seen_ptr = *(const volatile uint32_t *)(g4media_mp5_base + G4MEDIA_MP5_OFF_AI_PTR0);
        if (g_mock_ai_seen_ptr >= 0x10000u) {
            const uint8_t *e1 = (const uint8_t *)(uintptr_t)g_mock_ai_seen_ptr + G4MEDIA_GEN5_AUDIO_INFO_STRIDE;
            g_mock_ai_seen_entry1[0] = g4media_rd32(e1 + 0x00u);
            g_mock_ai_seen_entry1[1] = g4media_rd32(e1 + 0x08u);
            g_mock_ai_seen_entry1[2] = g4media_rd32(e1 + 0x10u);
            g_mock_ai_seen_entry1[3] = g4media_rd32(e1 + 0x14u);
        }
    }
    return 0u;
}

static uint8_t  g_mock_pf2_drv_obj[0x1000];
static void    *g_mock_pf2_expected_ctx = (void *)(uintptr_t)0x12345670u;
static char     g_mock_pf2_seq[16];
static size_t   g_mock_pf2_seq_len = 0u;
static char     g_mock_pf2_last_dst[260];
static char     g_mock_pf2_last_src[260];
static int      g_mock_pf2_ret = 0;
static int      g_mock_pf2_err = 0;

static void mock_pf2_push_step(char ch)
{
    if (g_mock_pf2_seq_len + 1u < sizeof(g_mock_pf2_seq)) {
        g_mock_pf2_seq[g_mock_pf2_seq_len++] = ch;
        g_mock_pf2_seq[g_mock_pf2_seq_len] = '\0';
    }
}

static int mock_pf2_get_drive_info_from_path(const char *path, void **out_drv)
{
    (void)path;
    mock_pf2_push_step('D');
    if (out_drv) {
        *out_drv = g_mock_pf2_drv_obj;
    }
    return 0;
}

static int mock_pf2_get_device_mutex_id(void *mutex_slot)
{
    TEST_ASSERT(mutex_slot == (void *)(g_mock_pf2_drv_obj + 0xe1cu));
    mock_pf2_push_step('M');
    return 7;
}

static void mock_pf2_set_context(void *ctx)
{
    TEST_ASSERT(ctx == g_mock_pf2_expected_ctx);
    mock_pf2_push_step('C');
}

static int mock_pf2_combine(const char *dst_pf2, const char *src_pf2)
{
    mock_pf2_push_step('P');
    snprintf(g_mock_pf2_last_dst, sizeof(g_mock_pf2_last_dst), "%s", dst_pf2);
    snprintf(g_mock_pf2_last_src, sizeof(g_mock_pf2_last_src), "%s", src_pf2);
    return g_mock_pf2_ret;
}

static int mock_pf2_errnum(void)
{
    mock_pf2_push_step('E');
    return g_mock_pf2_err;
}

static void mock_pf2_unlock_device(int mutex_id)
{
    TEST_ASSERT(mutex_id == 7);
    mock_pf2_push_step('U');
}

static uint32_t *g_mock_toctou_live_wp = NULL;
static uint32_t  g_mock_toctou_seen_wp = 0xffffffffu;
static uint32_t  g_mock_toctou_seen_slot2_w0 = 0xffffffffu;

static uint32_t mock_orig_get_audio_info_read_list_toctou(uint32_t stream_id, uint32_t user_id,
                                                          void *out_vec, uint32_t add_end_info)
{
    (void)stream_id; (void)user_id; (void)out_vec; (void)add_end_info;
    if (g_mock_toctou_live_wp) {
        *g_mock_toctou_live_wp = 2u; /* 模拟 av-cam.bin 在调用过程中异步推进 live WP */
    }
    if (g4media_mp5_base != 0u) {
        uint32_t wp_ptr = *(const volatile uint32_t *)(g4media_mp5_base + G4MEDIA_MP5_OFF_AI_WP_WRAPPER0 + 4u);
        g_mock_toctou_seen_wp = *(const volatile uint32_t *)(uintptr_t)wp_ptr;
        uint32_t ai_ptr = *(const volatile uint32_t *)(g4media_mp5_base + G4MEDIA_MP5_OFF_AI_PTR0);
        const uint8_t *slot2 = (const uint8_t *)(uintptr_t)ai_ptr + 2u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE;
        g_mock_toctou_seen_slot2_w0 = g4media_rd32(slot2 + 0x00u);
    }
    return 0u;
}

static int g_mock_mark_in_rec_calls = 0;
static int g_mock_mark_in_play_calls = 0;
static uint32_t g_mock_mark_last_p0 = 0u;
static uint32_t g_mock_mark_last_p2 = 0u;

static int mock_orig_set_essence_mark_in_rec(const void *p)
{
    g_mock_mark_in_rec_calls++;
    g_mock_mark_last_p2 = p ? g4media_rd32((const uint8_t *)p + 0x08u) : 0u;
    return 0;
}

static int mock_orig_set_essence_mark_in_play(const void *p)
{
    g_mock_mark_in_play_calls++;
    g_mock_mark_last_p0 = p ? g4media_rd32((const uint8_t *)p + 0x00u) : 0u;
    return 0;
}

typedef struct {
    uintptr_t mod_base;
    uintptr_t got_off;
    void     *new_fn;
} mock_menu_got_rec_t;

static mock_menu_got_rec_t g_mock_menu_got_recs[8];
static size_t g_mock_menu_got_cnt = 0u;

static void mock_menu_record_got_hook(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    (void)label;
    if (g_mock_menu_got_cnt < 8u) {
        g_mock_menu_got_recs[g_mock_menu_got_cnt].mod_base = mod_base;
        g_mock_menu_got_recs[g_mock_menu_got_cnt].got_off  = got_off;
        g_mock_menu_got_recs[g_mock_menu_got_cnt].new_fn   = new_fn;
        g_mock_menu_got_cnt++;
    }
}

static int      g_mock_fmt_calls = 0;
static int      g_mock_set_id_calls = 0;
static uint32_t g_mock_set_id_last = 0u;
static int      g_mock_set_cstr_calls = 0;
static char     g_mock_set_cstr_last[64];
static int      g_mock_set_dict_calls = 0;

static uintptr_t g_mock_fmt_last_r3   = 0u;
static uintptr_t g_mock_id_last_r3    = 0u;
static uintptr_t g_mock_dict_last_r3  = 0u;

static uintptr_t mock_orig_int_fmt(uintptr_t r0, uintptr_t r1, uintptr_t r2, uintptr_t r3)
{
    (void)r0; (void)r1; (void)r2;
    g_mock_fmt_calls++;
    g_mock_fmt_last_r3 = r3;
    return 0x101u;
}

static uintptr_t mock_orig_set_str_id(void *sprite, uint32_t str_id, uintptr_t r2, uintptr_t r3)
{
    (void)sprite; (void)r2;
    g_mock_set_id_calls++;
    g_mock_set_id_last = str_id;
    g_mock_id_last_r3 = r3;
    return 0x202u;
}

static uintptr_t mock_orig_set_str_cstr(void *sprite, const char *cstr)
{
    (void)sprite;
    g_mock_set_cstr_calls++;
    snprintf(g_mock_set_cstr_last, sizeof(g_mock_set_cstr_last), "%s", cstr ? cstr : "");
    return 0x303u;
}

static uintptr_t mock_orig_set_dict(void *sprite, void *dict, uintptr_t r2, uintptr_t r3)
{
    (void)sprite; (void)dict; (void)r2;
    g_mock_set_dict_calls++;
    g_mock_dict_last_r3 = r3;
    return 0x404u;
}

static void test_audio_info_stride_adapter_and_fsys_combine(void)
{
    /* 1. g4media_expand_gen4_audio_info_ring 全量/增量/回绕/零尾填充校验 */
    uint8_t src_g4[4u * G4MEDIA_GEN4_AUDIO_INFO_STRIDE];
    uint8_t dst_g5[4u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE];
    memset(src_g4, 0, sizeof(src_g4));
    memset(dst_g5, 0xaa, sizeof(dst_g5));
    for (uint32_t i = 0u; i < 4u; i++) {
        uint8_t *s = src_g4 + i * G4MEDIA_GEN4_AUDIO_INFO_STRIDE;
        s[0] = 0x05u;
        s[2] = (uint8_t)(i + 1u);
        g4media_wr32(s + 0x08u, 0x1000u + i * 1920u);
        g4media_wr32(s + 0x10u, 0x1d152000u + i * 0x1680u);
        g4media_wr32(s + 0x14u, 0x1680u);
    }

    uint32_t last_wp = 0xffffffffu;
    TEST_ASSERT(g4media_expand_gen4_audio_info_ring(dst_g5, src_g4, 4u, 1u, &last_wp, 0) == 2u);
    TEST_ASSERT(last_wp == 1u);
    for (uint32_t i = 0u; i < 2u; i++) {
        const uint8_t *d = dst_g5 + i * G4MEDIA_GEN5_AUDIO_INFO_STRIDE;
        TEST_ASSERT(d[0] == 0x05u && d[2] == (uint8_t)(i + 1u));
        TEST_ASSERT(g4media_rd32(d + 0x10u) == 0x1d152000u + i * 0x1680u);
        TEST_ASSERT(g4media_rd32(d + 0x14u) == 0x1680u);
        for (size_t z = G4MEDIA_GEN4_AUDIO_INFO_STRIDE; z < G4MEDIA_GEN5_AUDIO_INFO_STRIDE; z++) {
            TEST_ASSERT(d[z] == 0u);
        }
    }
    for (uint32_t i = 2u; i < 4u; i++) {
        const uint8_t *d = dst_g5 + i * G4MEDIA_GEN5_AUDIO_INFO_STRIDE;
        for (size_t z = 0u; z < G4MEDIA_GEN5_AUDIO_INFO_STRIDE; z++) {
            TEST_ASSERT(d[z] == 0u);
        }
    }

    /* wp == last_wp -> 无需拷贝 */
    TEST_ASSERT(g4media_expand_gen4_audio_info_ring(dst_g5, src_g4, 4u, 1u, &last_wp, 0) == 0u);

    /* 增量写入索引 2、3 */
    g4media_wr32(src_g4 + 2u * G4MEDIA_GEN4_AUDIO_INFO_STRIDE + 0x14u, 0x1700u);
    g4media_wr32(src_g4 + 3u * G4MEDIA_GEN4_AUDIO_INFO_STRIDE + 0x14u, 0x1800u);
    TEST_ASSERT(g4media_expand_gen4_audio_info_ring(dst_g5, src_g4, 4u, 3u, &last_wp, 0) == 2u);
    TEST_ASSERT(last_wp == 3u);
    TEST_ASSERT(g4media_rd32(dst_g5 + 2u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE + 0x14u) == 0x1700u);
    TEST_ASSERT(g4media_rd32(dst_g5 + 3u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE + 0x14u) == 0x1800u);

    /* 环形回绕: last_wp=3 -> wp=1 拷贝 0、1 两项 */
    g4media_wr32(src_g4 + 0u * G4MEDIA_GEN4_AUDIO_INFO_STRIDE + 0x14u, 0x1900u);
    g4media_wr32(src_g4 + 1u * G4MEDIA_GEN4_AUDIO_INFO_STRIDE + 0x14u, 0x1a00u);
    TEST_ASSERT(g4media_expand_gen4_audio_info_ring(dst_g5, src_g4, 4u, 1u, &last_wp, 0) == 2u);
    TEST_ASSERT(last_wp == 1u);
    TEST_ASSERT(g4media_rd32(dst_g5 + 0u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE + 0x14u) == 0x1900u);
    TEST_ASSERT(g4media_rd32(dst_g5 + 1u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE + 0x14u) == 0x1a00u);

    /* 2. g4media_wrap_codec_get_audio_info_read_list 指针临时切换、恢复、失效与 Gen5 直通 */
#ifdef MAP_32BIT
    int mmap_flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT;
#else
    int mmap_flags = MAP_PRIVATE | MAP_ANONYMOUS;
#endif
    size_t mp5_sz = 0x00c00000u;
    uint8_t *fake_mp5 = (uint8_t *)mmap(NULL, mp5_sz, PROT_READ | PROT_WRITE, mmap_flags | MAP_NORESERVE, -1, 0);
    uint8_t *fake_wp  = (uint8_t *)mmap(NULL, 4096u, PROT_READ | PROT_WRITE, mmap_flags, -1, 0);
    uint8_t *fake_ai  = (uint8_t *)mmap(NULL, 4096u, PROT_READ | PROT_WRITE, mmap_flags, -1, 0);
    TEST_ASSERT(fake_mp5 != MAP_FAILED && fake_wp != MAP_FAILED && fake_ai != MAP_FAILED);

    uint32_t wp_u32 = (uint32_t)(uintptr_t)fake_wp;
    uint32_t ai_u32 = (uint32_t)(uintptr_t)fake_ai;
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_WP_AREA + 0x00u, wp_u32);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_AI_AREA0 + 0x00u, ai_u32);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_AI_AREA0 + 0x04u, 4u);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_AI_PTR0, ai_u32);

    g4media_wr32(fake_wp + 0x08u, 2u);
    g4media_wr32(fake_wp + 0x2a4u, G4MEDIA_GEN4_AUDIO_INFO_STRIDE);
    memcpy(fake_ai, src_g4, sizeof(src_g4));

    g4media_mp5_base = (uintptr_t)fake_mp5;
    g4media_orig_codec_get_audio_info_read_list = mock_orig_get_audio_info_read_list;
    g4media_codec_audio_shadow_invalidate();
    g4media_ai_adapt_log_cnt = 0u;
    g_mock_ai_orig_calls = 0;
    g_mock_ai_seen_ptr = 0u;
    memset(g_mock_ai_seen_entry1, 0, sizeof(g_mock_ai_seen_entry1));

    TEST_ASSERT(g4media_wrap_codec_get_audio_info_read_list(0u, 0u, (void *)0x1u, 1u) == 0u);
    TEST_ASSERT(g_mock_ai_orig_calls == 1);
    TEST_ASSERT(g_mock_ai_seen_ptr != 0u && g_mock_ai_seen_ptr != ai_u32);
    TEST_ASSERT(g_mock_ai_seen_entry1[2] == 0x1d153680u && g_mock_ai_seen_entry1[3] == 0x1a00u);
    /* 返回后原 s_encAudioInfoPtr0 必须被恢复为四代物理/虚拟基址 */
    TEST_ASSERT(g4media_rd32(fake_mp5 + G4MEDIA_MP5_OFF_AI_PTR0) == ai_u32);

    /* EncOpen/EncStart 失效计数后再次全量同步，且保留最新数据 */
    g4media_wr32(fake_ai + G4MEDIA_GEN4_AUDIO_INFO_STRIDE + 0x14u, 0x1680u);
    g4media_codec_audio_shadow_invalidate();
    TEST_ASSERT(g4media_wrap_codec_get_audio_info_read_list(0u, 0u, (void *)0x1u, 1u) == 0u);
    TEST_ASSERT(g_mock_ai_seen_entry1[3] == 0x1680u);

    /* 若 WP+0x2a4 已为五代原生 0x40 步长，必须直接透传不替换指针 */
    g4media_wr32(fake_wp + 0x2a4u, G4MEDIA_GEN5_AUDIO_INFO_STRIDE);
    g_mock_ai_seen_ptr = 0u;
    TEST_ASSERT(g4media_wrap_codec_get_audio_info_read_list(0u, 0u, (void *)0x1u, 1u) == 0u);
    TEST_ASSERT(g_mock_ai_seen_ptr == ai_u32);

    g4media_mp5_base = 0u;
    g4media_orig_codec_get_audio_info_read_list = NULL;
    munmap(fake_ai, 4096u);
    munmap(fake_wp, 4096u);
    munmap(fake_mp5, mp5_sz);

    /* 3. g4media_normalize_pf2_path 与 Fsys_Combine -> pf2_combine 跨代桥接校验 */
    char norm[64];
    TEST_ASSERT(g4media_normalize_pf2_path(norm, sizeof(norm), "a:/PRIVATE/M4ROOT/CLIP/C0091.MP4") == 0);
    TEST_ASSERT(strcmp(norm, "A:\\PRIVATE\\M4ROOT\\CLIP\\C0091.MP4") == 0);
    TEST_ASSERT(g4media_normalize_pf2_path(norm, 4u, "A:/TOOLONG") == -1);
    TEST_ASSERT(g4media_normalize_pf2_path(norm, sizeof(norm), "") == -1);
    TEST_ASSERT(g4media_normalize_pf2_path(norm, sizeof(norm), NULL) == -1);

    g4media_fsys_api_t saved_fsys = g4media_g4_fsys;
    int saved_ins = g_mock_sd_inserted;
    int saved_mnt = g_mock_sd_mounted;

    g_mock_sd_inserted = 1;
    g_mock_sd_mounted = 1;
    memset(g_mock_pf2_drv_obj, 0, sizeof(g_mock_pf2_drv_obj));
    *(void **)(g_mock_pf2_drv_obj + 0x250u) = g_mock_pf2_expected_ctx;

    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives         = mock_g4_get_mount_drives;
    g4media_g4_fsys.get_drive_letter         = mock_g4_get_drive_letter;
    g4media_g4_fsys.get_drive_info_from_path = mock_pf2_get_drive_info_from_path;
    g4media_g4_fsys.get_device_mutex_id      = mock_pf2_get_device_mutex_id;
    g4media_g4_fsys.unlock_device            = mock_pf2_unlock_device;
    g4media_g4_fsys.set_context              = mock_pf2_set_context;
    g4media_g4_fsys.pf2_combine              = mock_pf2_combine;
    g4media_g4_fsys.pf2_errnum               = mock_pf2_errnum;

    g_mock_pf2_seq_len = 0u;
    g_mock_pf2_ret = 0;
    g_mock_pf2_err = 0;
    TEST_ASSERT(g4media_c_fsys_combine("A:/PRIVATE/M4ROOT/CLIP/C0091.MP4",
                                       "a:/PRIVATE/M4ROOT/CLIP/C0091.RSV") == 0);
    TEST_ASSERT(strcmp(g_mock_pf2_seq, "DMCPU") == 0);
    TEST_ASSERT(strcmp(g_mock_pf2_last_dst, "A:\\PRIVATE\\M4ROOT\\CLIP\\C0091.MP4") == 0);
    TEST_ASSERT(strcmp(g_mock_pf2_last_src, "A:\\PRIVATE\\M4ROOT\\CLIP\\C0091.RSV") == 0);

    /* pf2_combine 失败时仍必须调用 pf2_errnum 并释放设备锁，返回四代映射错误码 */
    g_mock_pf2_seq_len = 0u;
    g_mock_pf2_ret = -1;
    g_mock_pf2_err = 19;
    TEST_ASSERT((uint32_t)g4media_c_fsys_combine("A:/PRIVATE/M4ROOT/CLIP/C0091.MP4",
                                                 "A:/PRIVATE/M4ROOT/CLIP/C0091.RSV") == 0x80000030u);
    /* 严格顺序：D -> M -> C -> P -> E -> U */
    TEST_ASSERT(strcmp(g_mock_pf2_seq, "DMCPEU") == 0);

    g4media_g4_fsys = saved_fsys;
    g_mock_sd_inserted = saved_ins;
    g_mock_sd_mounted = saved_mnt;
}

static void test_audio_toctou_shotmark_lock_and_cokee_menu(void)
{
    /* 1. AudioInfo 脏槽清零与 WP >= count 安全保护 */
    uint8_t src_g4[4u * G4MEDIA_GEN4_AUDIO_INFO_STRIDE];
    uint8_t dst_g5[4u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE];
    memset(src_g4, 0x7fu, sizeof(src_g4));
    memset(dst_g5, 0xeeu, sizeof(dst_g5));
    src_g4[0] = 0x05u;
    g4media_wr32(src_g4 + 0x10u, 0x1d152000u);
    g4media_wr32(src_g4 + 0x14u, 0x1680u);
    g4media_wr32(src_g4 + 2u * G4MEDIA_GEN4_AUDIO_INFO_STRIDE + 0x14u, 0x7fbeff9eu); /* 未写脏槽 */

    uint32_t last_wp = 0xffffffffu;
    TEST_ASSERT(g4media_expand_gen4_audio_info_ring(dst_g5, src_g4, 4u, 0u, &last_wp, 1) == 1u);
    TEST_ASSERT(last_wp == 0u);
    TEST_ASSERT(g4media_rd32(dst_g5 + 0x14u) == 0x1680u);
    TEST_ASSERT(g4media_rd32(dst_g5 + 2u * G4MEDIA_GEN5_AUDIO_INFO_STRIDE + 0x14u) == 0u);
    TEST_ASSERT(g4media_expand_gen4_audio_info_ring(dst_g5, src_g4, 4u, 4u, &last_wp, 1) == 0u);
    TEST_ASSERT(last_wp == 4u && g4media_rd32(dst_g5 + 0x14u) == 0u);

    /* 2. WP TOCTOU 竞态免疫：回调中异步推进 live WP 时，原函数仍仅读到 snap_wp 且不读取脏槽 */
#ifdef MAP_32BIT
    int mmap_flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT;
#else
    int mmap_flags = MAP_PRIVATE | MAP_ANONYMOUS;
#endif
    size_t mp5_sz = 0x00c00000u;
    uint8_t *fake_mp5 = (uint8_t *)mmap(NULL, mp5_sz, PROT_READ | PROT_WRITE, mmap_flags | MAP_NORESERVE, -1, 0);
    uint8_t *fake_wp  = (uint8_t *)mmap(NULL, 4096u, PROT_READ | PROT_WRITE, mmap_flags, -1, 0);
    uint8_t *fake_ai  = (uint8_t *)mmap(NULL, 4096u, PROT_READ | PROT_WRITE, mmap_flags, -1, 0);
    TEST_ASSERT(fake_mp5 != MAP_FAILED && fake_wp != MAP_FAILED && fake_ai != MAP_FAILED);

    uint32_t wp_u32 = (uint32_t)(uintptr_t)fake_wp;
    uint32_t ai_u32 = (uint32_t)(uintptr_t)fake_ai;
    uint32_t *live_wp_cell = (uint32_t *)(void *)(fake_wp + 0x08u);
    uint32_t live_wp_u32 = (uint32_t)(uintptr_t)live_wp_cell;
    *live_wp_cell = 1u;
    g4media_wr32(fake_wp + 0x2a4u, G4MEDIA_GEN4_AUDIO_INFO_STRIDE);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_WP_AREA + 0x00u, wp_u32);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_AI_AREA0 + 0x00u, ai_u32);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_AI_AREA0 + 0x04u, 4u);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_AI_PTR0, ai_u32);
    g4media_wr32(fake_mp5 + G4MEDIA_MP5_OFF_AI_WP_WRAPPER0 + 0x04u, live_wp_u32);
    memcpy(fake_ai, src_g4, sizeof(src_g4));

    g4media_mp5_base = (uintptr_t)fake_mp5;
    g4media_orig_codec_get_audio_info_read_list = mock_orig_get_audio_info_read_list_toctou;
    g4media_codec_audio_shadow_invalidate();
    g_mock_toctou_live_wp = live_wp_cell;
    g_mock_toctou_seen_wp = 0xffffffffu;
    g_mock_toctou_seen_slot2_w0 = 0xffffffffu;

    TEST_ASSERT(g4media_wrap_codec_get_audio_info_read_list(0u, 0u, (void *)0x1u, 1u) == 0u);
    TEST_ASSERT(g_mock_toctou_seen_wp == 1u);
    TEST_ASSERT(*live_wp_cell == 2u);
    TEST_ASSERT(g_mock_toctou_seen_slot2_w0 == 0u);
    TEST_ASSERT(g4media_rd32(fake_mp5 + G4MEDIA_MP5_OFF_AI_PTR0) == ai_u32);
    TEST_ASSERT(g4media_rd32(fake_mp5 + G4MEDIA_MP5_OFF_AI_WP_WRAPPER0 + 0x04u) == live_wp_u32);

    g_mock_toctou_live_wp = NULL;
    g4media_mp5_base = 0u;
    g4media_orig_codec_get_audio_info_read_list = NULL;
    munmap(fake_ai, 4096u);
    munmap(fake_wp, 4096u);
    munmap(fake_mp5, mp5_sz);

    /* 3. Fsys_Lock(void *fd, mode) ABI 修复与 ShotMark 包装校验 */
    int saved_mnt = g_mock_sd_mounted;
    int saved_lock_inserted = g_mock_sd_inserted;
    g_mock_sd_inserted = 1;
    g4media_fsys_api_t saved_lock_api = g4media_g4_fsys;
    g4media_g4_fsys.resolved = g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_g4_get_mount_drives;
    g_mock_sd_mounted = 0;
    uint8_t binary_pf_file[32] = { 0x01u, 0x00u, 0xfeu, 0xffu, 0x80u, 0x00u, 0x20u, 0x11u };
    TEST_ASSERT(g4media_c_fsys_lock((void *)binary_pf_file, 6u) == 0);
    TEST_ASSERT((uint32_t)g4media_c_fsys_lock(NULL, 6u) == 0x80000030u);
    /* #10 516 张回放崩溃回归：Fsys_Open 句柄跨过 0x10000 (0x10001/0x20001/0x80000001) 绝不解引用 */
    TEST_ASSERT(g4media_c_fsys_lock((void *)(uintptr_t)0x81u, 1u) == 0);
    TEST_ASSERT(g4media_c_fsys_lock((void *)(uintptr_t)0x10001u, 1u) == 0);
    TEST_ASSERT(g4media_c_fsys_lock((void *)(uintptr_t)0x20001u, 1u) == 0);
    TEST_ASSERT(g4media_c_fsys_lock((void *)(uintptr_t)0x80000001u, 1u) == 0);
    g_mock_sd_mounted = saved_mnt;
    g4media_g4_fsys = saved_lock_api;
    g_mock_sd_inserted = saved_lock_inserted;

    g4media_orig_mpr_set_essence_mark_in_rec  = mock_orig_set_essence_mark_in_rec;
    g4media_orig_mpr_set_essence_mark_in_play = mock_orig_set_essence_mark_in_play;
    g_mock_mark_in_rec_calls = 0;
    g_mock_mark_in_play_calls = 0;
    uint32_t rec_mark_in[4]  = { 0x1000u, 0u, 2u, 0u };
    uint32_t play_mark_in[6] = { 0x2cu, 0u, 0x1000u, 0u, 0u, 0x20271u };
    TEST_ASSERT(g4media_wrap_mpr_set_essence_mark_in_rec(rec_mark_in) == 0 && g_mock_mark_in_rec_calls == 1 && g_mock_mark_last_p2 == 2u);
    TEST_ASSERT(g4media_wrap_mpr_set_essence_mark_in_play(play_mark_in) == 0 && g_mock_mark_in_play_calls == 1 && g_mock_mark_last_p0 == 0x2cu);
    g4media_orig_mpr_set_essence_mark_in_rec  = NULL;
    g4media_orig_mpr_set_essence_mark_in_play = NULL;

    /* 4. Backup KV 对 Cokee MyMenu 第 1 页 4 项快门 4B 默认与用户持久化覆盖校验 */
    const char *kv_path = "/tmp/test_g5_backup_cokee_mymenu.kv";
    (void)unlink(kv_path);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    g4backup_set_cokee_mymenu_default(1);

    static const uint32_t mm_ids[7] = {
        G4BACKUP_BKID_MYMENU_G1_SLOT0, G4BACKUP_BKID_MYMENU_G1_SLOT1,
        G4BACKUP_BKID_MYMENU_G1_SLOT2, G4BACKUP_BKID_MYMENU_G1_SLOT3,
        G4BACKUP_BKID_MYMENU_G1_SLOT4, G4BACKUP_BKID_MYMENU_G1_SLOT5,
        G4BACKUP_BKID_MYMENU_G1_SLOT6
    };
    static const uint32_t mm_exp[7] = {
        G4BACKUP_MYMENU_ITEM_SILENT_MODE,     G4BACKUP_MYMENU_ITEM_SHUTTER_TYPE,
        G4BACKUP_MYMENU_ITEM_EFCS,            G4BACKUP_MYMENU_ITEM_RELEASE_WO_LENS,
        G4BACKUP_MYMENU_ITEM_ANTI_FLICKER,    G4BACKUP_MYMENU_ITEM_COKEE_LIRO,
        G4BACKUP_MYMENU_ITEM_COKEE_HIPLUS
    };
    for (size_t i = 0; i < 7u; i++) {
        uint32_t v = 0u;
        TEST_ASSERT(g4backup_hook_nread(mm_ids[i], &v, 4u) == 4 && v == mm_exp[i]);
        v = 0u;
        TEST_ASSERT(g4backup_hook_read(mm_ids[i], &v) == 4 && v == mm_exp[i]);
        v = 0u;
        TEST_ASSERT(g4backup_hook_read_4byte(mm_ids[i], &v) == 4 && v == mm_exp[i]);
    }

    /* deferred save overlay 路径验证 */
    enum { N_SAVE_MM = 2005 };
    uint32_t *save_ids = (uint32_t *)calloc((size_t)(N_SAVE_MM + 1), sizeof(uint32_t));
    uint32_t *save_vals = (uint32_t *)calloc((size_t)N_SAVE_MM, sizeof(uint32_t));
    void    **save_bufs = (void **)calloc((size_t)N_SAVE_MM, sizeof(void *));
    uint32_t *save_sizes = (uint32_t *)calloc((size_t)N_SAVE_MM, sizeof(uint32_t));
    TEST_ASSERT(save_ids && save_vals && save_bufs && save_sizes);
    for (size_t i = 0; i < N_SAVE_MM; i++) {
        save_ids[i] = 0x02cf0c85u + (uint32_t)i;
        save_vals[i] = 0x00000807u; /* 模拟出厂空槽 0x807 */
        save_bufs[i] = &save_vals[i];
        save_sizes[i] = 4u;
    }
    save_ids[N_SAVE_MM] = 0u;
    TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);
    uint32_t mr_ids[2] = { 0x02cf2000u, 0u };
    uint32_t mr_v[1] = { 0u };
    void *mr_bufs[1] = { &mr_v[0] };
    uint32_t mr_sizes[1] = { 4u };
    (void)g4backup_hook_nread_multi(mr_ids, mr_bufs, mr_sizes);
    TEST_ASSERT(save_vals[0] == G4BACKUP_MYMENU_ITEM_SILENT_MODE);
    TEST_ASSERT(save_vals[1] == G4BACKUP_MYMENU_ITEM_SHUTTER_TYPE);
    TEST_ASSERT(save_vals[2] == G4BACKUP_MYMENU_ITEM_EFCS);
    TEST_ASSERT(save_vals[3] == G4BACKUP_MYMENU_ITEM_RELEASE_WO_LENS);
    TEST_ASSERT(save_vals[4] == G4BACKUP_MYMENU_ITEM_ANTI_FLICKER);
    TEST_ASSERT(save_vals[5] == G4BACKUP_MYMENU_ITEM_COKEE_LIRO);
    TEST_ASSERT(save_vals[6] == G4BACKUP_MYMENU_ITEM_COKEE_HIPLUS);
    TEST_ASSERT(save_vals[7] == 0x00000807u);

    /* 用户自定义写入覆盖默认 */
    g4backup_set_debounce_ms(0u);
    uint32_t user_item = 0x00000201u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_MYMENU_G1_SLOT0, &user_item) == 0);
    uint32_t rd_user = 0u;
    TEST_ASSERT(g4backup_hook_read_4byte(G4BACKUP_BKID_MYMENU_G1_SLOT0, &rd_user) == 4 && rd_user == 0x00000201u);
    TEST_ASSERT(g4backup_hook_read_4byte(G4BACKUP_BKID_MYMENU_G1_SLOT1, &rd_user) == 4 && rd_user == G4BACKUP_MYMENU_ITEM_SHUTTER_TYPE);
    free(save_ids); free(save_vals); free(save_bufs); free(save_sizes);
    (void)unlink(kv_path);

    /* 5. g4host_bridge_menu.h GOT 挂载与双调用顺序 MyMenu 页标题覆写校验 */
    g4menu_reset_state_for_test();
    g4menu_custom_got_hook_cb = mock_menu_record_got_hook;
    g4menu_orig_int_formatter_format   = mock_orig_int_fmt;
    g4menu_orig_text_sprite_set_str_id = mock_orig_set_str_id;
    g4menu_orig_text_sprite_set_str_cstr = mock_orig_set_str_cstr;
    g4menu_orig_text_sprite_set_dict   = mock_orig_set_dict;
    g_mock_menu_got_cnt = 0u;
    g4menu_install_hooks(0x10000000u, 0x30000000u);
    TEST_ASSERT(g_mock_menu_got_cnt == 6u);
    TEST_ASSERT(g_mock_menu_got_recs[3].got_off == G4MENU_APPFW_GOT_LOOK_ORDER);
    TEST_ASSERT(g_mock_menu_got_recs[4].got_off == G4MENU_APPFW_GOT_LOOK_UXC_NAMES);
    TEST_ASSERT(g_mock_menu_got_recs[5].got_off == G4MENU_APPFW_GOT_LOOK_OPT_META);
    TEST_ASSERT(g_mock_menu_got_recs[0].got_off == G4MENU_APPFW_GOT_INT_FORMATTER_FORMAT);
    TEST_ASSERT(g_mock_menu_got_recs[1].got_off == G4MENU_APPFW_GOT_TEXT_SPRITE_SET_STR_ID);
    TEST_ASSERT(g_mock_menu_got_recs[2].got_off == G4MENU_APPFW_GOT_TEXT_SPRITE_SET_DICT);

    void *spr1 = (void *)(uintptr_t)0x1111u;
    void *spr2 = (void *)(uintptr_t)0x2222u;
    /* 顺序 A (static 签名 r0=page): IntFormatter::format(1) -> TextSprite::setString(0x0200624e) */
    g_mock_fmt_calls = g_mock_set_id_calls = g_mock_set_cstr_calls = g_mock_set_dict_calls = 0;
    g_mock_fmt_last_r3 = g_mock_id_last_r3 = g_mock_dict_last_r3 = 0u;
    memset(g_mock_set_cstr_last, 0, sizeof(g_mock_set_cstr_last));
    TEST_ASSERT(g4menu_wrap_int_formatter_format(1u, (uintptr_t)1u, (uintptr_t)2u, 0xaaaa1111u) == 0x101u);
    TEST_ASSERT(g_mock_fmt_last_r3 == 0xaaaa1111u);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr1, G4MENU_STRID_MYMENU_PAGE_FMT, 0u, 0xbbbb2222u) == 0x303u);
    TEST_ASSERT(g_mock_fmt_calls == 1 && g_mock_set_id_calls == 0);
    TEST_ASSERT(g_mock_set_cstr_calls == 1 && strcmp(g_mock_set_cstr_last, "Cokee") == 0);

    /* 第 2 页必须保留原样，且 r3 与返回值透传 */
    TEST_ASSERT(g4menu_wrap_int_formatter_format(2u, (uintptr_t)1u, (uintptr_t)2u, 0u) == 0x101u);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr2, G4MENU_STRID_MYMENU_PAGE_FMT, 0u, 0xcccc3333u) == 0x202u);
    TEST_ASSERT(g_mock_id_last_r3 == 0xcccc3333u);
    TEST_ASSERT(g_mock_set_cstr_calls == 1 && g_mock_set_id_calls == 1 && g_mock_set_id_last == G4MENU_STRID_MYMENU_PAGE_FMT);

    /* 顺序 B (非 static 成员签名 r0=this, r1=page=1): setString(0x0200624e) -> IntFormatter::format(this, 1, fmt, out) -> setDictionary */
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr1, G4MENU_STRID_MYMENU_PAGE_FMT, 0u, 0u) == 0x202u);
    TEST_ASSERT(g_mock_set_id_calls == 2 && g_mock_set_cstr_calls == 1);
    TEST_ASSERT(g4menu_wrap_int_formatter_format(0x20000u, 1u, (uintptr_t)0x30000u, 0x40000u) == 0x101u);
    TEST_ASSERT(g_mock_fmt_last_r3 == 0x40000u);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_dict(spr1, (void *)0x3333u, 0u, 0xdddd4444u) == 0x404u);
    TEST_ASSERT(g_mock_dict_last_r3 == 0xdddd4444u);
    TEST_ASSERT(g_mock_set_dict_calls == 1 && g_mock_set_cstr_calls == 2 && strcmp(g_mock_set_cstr_last, "Cokee") == 0);

    /* 顺序 B 第 3 页不改名 */
    g4menu_wrap_text_sprite_set_string_id(spr2, G4MENU_STRID_MYMENU_PAGE_FMT, 0u, 0u);
    g4menu_wrap_int_formatter_format(0x20000u, 3u, (uintptr_t)0x30000u, 0x40000u);
    g4menu_wrap_text_sprite_set_dict(spr2, (void *)0x3333u, 0u, 0u);
    TEST_ASSERT(g_mock_set_cstr_calls == 2);

    /* 无关字符串与关闭开关 */
    g4menu_wrap_int_formatter_format(1u, (uintptr_t)1u, (uintptr_t)2u, 0u);
    g4menu_wrap_text_sprite_set_string_id(spr1, 0x0200a96au, 0u, 0u);
    TEST_ASSERT(g_mock_set_cstr_calls == 2 && g_mock_set_id_last == 0x0200a96au);
    g4menu_set_cokee_title_enabled(0);
    g4menu_wrap_int_formatter_format(1u, (uintptr_t)1u, (uintptr_t)2u, 0u);
    g4menu_wrap_text_sprite_set_string_id(spr1, G4MENU_STRID_MYMENU_PAGE_FMT, 0u, 0u);
    TEST_ASSERT(g_mock_set_cstr_calls == 2 && g_mock_set_id_last == G4MENU_STRID_MYMENU_PAGE_FMT);
    g4menu_reset_state_for_test();
}

/* 51. 首次无 g5_backup.kv 开机放行五代向导 (OOBE) 策略、配置项序列化与启动态锁定校验 */
static void test_oobe_on_fresh_kv_policy_and_boot_store_presence(void)
{
    const char *kv_path  = "/tmp/test_g5_oobe_fresh.kv";
    const char *ini_path = "/tmp/test_g5_oobe_tpl.ini";
    (void)unlink(kv_path);
    (void)unlink(ini_path);

    /* (a) 启动时 g5_backup.kv 不存在：g4backup_was_store_present_at_boot() 必须返回 0 */
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    TEST_ASSERT(g4backup_was_store_present_at_boot() == 0);

    /* 运行期间写入并落盘创建 g5_backup.kv 后，本次启动的 boot-present 状态仍必须保持 0（不可翻转） */
    uint8_t val = 0x5au;
    TEST_ASSERT(g4backup_hook_write_vsize(0x02cfu, 0x02cf0123u, &val, 1u) == 0);
    TEST_ASSERT(g4backup_flush_if_dirty() >= 0);
    TEST_ASSERT(access(kv_path, F_OK) == 0);
    TEST_ASSERT(g4backup_was_store_present_at_boot() == 0);

    /* (b) 模拟下次重启：此时启动前 g5_backup.kv 已存在，查询必须返回 1 */
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    TEST_ASSERT(g4backup_was_store_present_at_boot() == 1);

    /* 即使运行期间 reset_all 删除了磁盘文件，本次启动态快照仍保持 1 */
    TEST_ASSERT(g4backup_hook_reset_all(0u) == 0);
    TEST_ASSERT(access(kv_path, F_OK) != 0);
    TEST_ASSERT(g4backup_was_store_present_at_boot() == 1);

    /* (c) oobe_on_fresh_kv 默认值、getter/setter、astra.ini 解析与模板序列化往返校验 */
    g4astra_cfg_init("/tmp/nonexistent_oobe_astra.ini");
    TEST_ASSERT(g4astra_cfg_get_oobe_on_fresh_kv() == 1);

    g4astra_cfg_set_oobe_on_fresh_kv(0);
    TEST_ASSERT(g4astra_cfg_get_oobe_on_fresh_kv() == 0);
    TEST_ASSERT(g4astra_cfg_write_template(ini_path, NULL) == 0);

    char tpl_buf[4096];
    size_t tpl_len = 0u;
    TEST_ASSERT(g4astra_read_file_bounded(ini_path, tpl_buf, sizeof(tpl_buf) - 1u, &tpl_len) == 0);
    tpl_buf[tpl_len] = '\0';
    TEST_ASSERT(strstr(tpl_buf, "oobe_on_fresh_kv=0") != NULL);

    g4astra_cfg_t parsed;
    g4astra_cfg_set_defaults(&parsed);
    TEST_ASSERT(parsed.oobe_on_fresh_kv == 1);
    g4astra_cfg_parse_buf(&parsed, tpl_buf, tpl_len);
    TEST_ASSERT(parsed.oobe_on_fresh_kv == 0);

    g4astra_cfg_set_oobe_on_fresh_kv(1);
    TEST_ASSERT(g4astra_cfg_get_oobe_on_fresh_kv() == 1);
    TEST_ASSERT(g4astra_cfg_write_template(ini_path, NULL) == 0);
    TEST_ASSERT(g4astra_read_file_bounded(ini_path, tpl_buf, sizeof(tpl_buf) - 1u, &tpl_len) == 0);
    tpl_buf[tpl_len] = '\0';
    TEST_ASSERT(strstr(tpl_buf, "oobe_on_fresh_kv=1") != NULL);

    /* (d) 2x2 组合矩阵验证：覆盖 scr0039_open / pcm_open_screen / wizard_bypass / 看门狗 UI 就绪 */
    g4backup_reset_all_state_for_test();
    (void)unlink(kv_path);
    g4backup_set_store_path(kv_path);
    g4astra_cfg_set_oobe_on_fresh_kv(1);
    int allow_fresh_on = (g4astra_cfg_get_oobe_on_fresh_kv() != 0 && g4backup_was_store_present_at_boot() == 0);
    TEST_ASSERT(allow_fresh_on == 1);

    /* 场景 1：fresh KV + oobe_on_fresh_kv=1 (真机 SHOOTING 与 QEMU MENU 模式均应放行向导并置位 ui_ready) */
    TEST_ASSERT(g4backup_oobe_eval_scr0039(0x10du, 0, 0, allow_fresh_on) == G4OOBE_SCR0039_ALLOW_OOBE);
    TEST_ASSERT(g4backup_oobe_eval_scr0039(0x1aau, 0, 0, allow_fresh_on) == G4OOBE_SCR0039_ALLOW_OOBE);
    TEST_ASSERT(g4backup_oobe_eval_scr0039(G4OOBE_SCR_BOOT_CTRL, 0, 0, allow_fresh_on) == G4OOBE_SCR0039_PASSTHROUGH);
    TEST_ASSERT(g4backup_oobe_should_inject_wizard_menu_key(1, allow_fresh_on) == 0);
    TEST_ASSERT(g4backup_oobe_should_inject_wizard_menu_key(0, allow_fresh_on) == 0);
    {
        int ui_ok = 0, q_fb = 1, log_oobe = 0;
        /* PCM_OPEN #1: 0x3f6 -> 0x2bb (scr0039_boot 容器屏尚未进入具体向导子屏，ui_ok 仍为 0) */
        g4backup_oobe_eval_pcm_open(G4OOBE_SCR_INVALID, 0x2bbu, 1u, 0, 1, 0, 0, allow_fresh_on, &ui_ok, &q_fb, &log_oobe);
        TEST_ASSERT(ui_ok == 0 && q_fb == 0 && log_oobe == 0);

        /* PCM_OPEN #2: 0x2bb -> 0x10d (进入语言/区域/时钟向导屏：不触发 MENU fallback，且立即置位 ui_ok=1 防 15s 看门狗误回退) */
        g4backup_oobe_eval_pcm_open(0x2bbu, 0x10du, 2u, 0, 1, 0, 0, allow_fresh_on, &ui_ok, &q_fb, &log_oobe);
        TEST_ASSERT(ui_ok == 1 && q_fb == 0 && log_oobe == 1);

        /* 向导屏子层刷新 cur=0x10d -> next=0x0 时同样保持 ui_ok=1 */
        g4backup_oobe_eval_pcm_open(0x10du, 0u, 3u, 0, 0, 0, 0, allow_fresh_on, &ui_ok, &q_fb, &log_oobe);
        TEST_ASSERT(ui_ok == 1 && q_fb == 0 && log_oobe == 0);

        /* 进入 rep_boot/rep_shooting (oobe_boot_phase_done=1) 后再打开回放 0x22 或 Fn 0xad：不误打 BOOT_OOBE 日志，也不触发 fallback */
        TEST_ASSERT(g4backup_is_post_oobe_main_screen(G4OOBE_SCR_BOOT_CTRL) == 1);
        TEST_ASSERT(g4backup_is_post_oobe_main_screen(G4OOBE_SCR_SHOOTING) == 1);
        g4backup_oobe_eval_pcm_open(0x2eeu, 0x22u, 17u, 0, 1, 0, 1, allow_fresh_on, &ui_ok, &q_fb, &log_oobe);
        TEST_ASSERT(q_fb == 0 && log_oobe == 0);
    }

    /* 场景 2：fresh KV + oobe_on_fresh_kv=0 (完全保持原跳过逻辑) */
    g4astra_cfg_set_oobe_on_fresh_kv(0);
    int allow_fresh_off = (g4astra_cfg_get_oobe_on_fresh_kv() != 0 && g4backup_was_store_present_at_boot() == 0);
    TEST_ASSERT(allow_fresh_off == 0);
    TEST_ASSERT(g4backup_oobe_eval_scr0039(0x10du, 0, 0, allow_fresh_off) == G4OOBE_SCR0039_BYPASS);
    TEST_ASSERT(g4backup_oobe_eval_scr0039(0x10du, 1, 0, allow_fresh_off) == G4OOBE_SCR0039_PASSTHROUGH);
    TEST_ASSERT(g4backup_oobe_should_inject_wizard_menu_key(1, allow_fresh_off) == 1);
    TEST_ASSERT(g4backup_oobe_should_inject_wizard_menu_key(0, allow_fresh_off) == 0);
    {
        int ui_ok = 1, q_fb = 0, log_oobe = 1;
        g4backup_oobe_eval_pcm_open(0x2bbu, 0x10du, 2u, 0, 1, 0, 0, allow_fresh_off, &ui_ok, &q_fb, &log_oobe);
        TEST_ASSERT(ui_ok == 0 && q_fb == 1 && log_oobe == 0);
    }

    /* 场景 3：写入 KV 并重新加载（模拟已有 KV 启动 + oobe_on_fresh_kv=1，完全保持原跳过逻辑） */
    TEST_ASSERT(g4backup_hook_write_vsize(0x02cfu, 0x02cf0123u, &val, 1u) == 0);
    TEST_ASSERT(g4backup_flush_if_dirty() >= 0);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    g4astra_cfg_set_oobe_on_fresh_kv(1);
    int allow_existing_on = (g4astra_cfg_get_oobe_on_fresh_kv() != 0 && g4backup_was_store_present_at_boot() == 0);
    TEST_ASSERT(allow_existing_on == 0);
    TEST_ASSERT(g4backup_oobe_eval_scr0039(0x10du, 0, 0, allow_existing_on) == G4OOBE_SCR0039_BYPASS);
    TEST_ASSERT(g4backup_oobe_should_inject_wizard_menu_key(1, allow_existing_on) == 1);
    {
        int ui_ok = 1, q_fb = 0, log_oobe = 1;
        g4backup_oobe_eval_pcm_open(0x2bbu, 0x10du, 2u, 0, 1, 0, 0, allow_existing_on, &ui_ok, &q_fb, &log_oobe);
        TEST_ASSERT(ui_ok == 0 && q_fb == 1 && log_oobe == 0);
    }

    g4backup_reset_all_state_for_test();
    (void)unlink(kv_path);
    (void)unlink(ini_path);
}

/* 52. OOBE 0x02cf0b92 新建 KV 虚拟默认值与落盘切换校验 */
static void test_oobe_02cf0b92_date_time_status(void)
{
    const char *kv_path = "/tmp/test_oobe_02cf0b92.kv";
    (void)unlink(kv_path);

    /* (a) 首次无 g5_backup.kv 且启用 oobe_fresh_default：读 0x02cf0b92 返回 2 (DATE_TIME_NOT_SET)，且未落盘 */
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);
    g4backup_set_oobe_fresh_default(1);
    TEST_ASSERT(g4backup_was_store_present_at_boot() == 0);
    TEST_ASSERT(g4backup_has_persisted_key(G4BACKUP_BKID_DATE_TIME_SET_STATUS) == 0);

    uint32_t dt_val = 0xffffffffu;
    TEST_ASSERT(g4backup_hook_read_4byte(G4BACKUP_BKID_DATE_TIME_SET_STATUS, &dt_val) == 4);
    TEST_ASSERT(dt_val == 2u);
    uint8_t dt_byte = 0xffu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_DATE_TIME_SET_STATUS, &dt_byte, 1u) == 1);
    TEST_ASSERT(dt_byte == 2u);

    /* (b) OOBE 向导完成后写入 0 并落盘：优先读取已落盘值 0，不再触发虚拟默认值 */
    uint8_t done_val = 0u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_DATE_TIME_SET_STATUS, &done_val) == 0);
    TEST_ASSERT(g4backup_has_persisted_key(G4BACKUP_BKID_DATE_TIME_SET_STATUS) == 1);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_DATE_TIME_SET_STATUS, &dt_byte, 1u) == 1);
    TEST_ASSERT(dt_byte == 0u);
    TEST_ASSERT(g4backup_flush_if_dirty() >= 0);

    /* (c) 若 KV 文件启动前已存在但缺少该 key：不应返回 2，保持未设置(-1)以避免误弹向导 */
    const char *kv_existing = "/tmp/test_oobe_02cf0b92_existing.kv";
    (void)unlink(kv_existing);
    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_existing);
    uint8_t dummy = 1u;
    TEST_ASSERT(g4backup_hook_write_vsize(0x02cfu, 0x02cf0123u, &dummy, 1u) == 0);
    TEST_ASSERT(g4backup_flush_if_dirty() >= 0);

    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_existing);
    g4backup_set_oobe_fresh_default(1);
    TEST_ASSERT(g4backup_was_store_present_at_boot() == 1);
    TEST_ASSERT(g4backup_hook_read_4byte(G4BACKUP_BKID_DATE_TIME_SET_STATUS, &dt_val) == -1);

    g4backup_reset_all_state_for_test();
    (void)unlink(kv_path);
    (void)unlink(kv_existing);
}

static void test_write_cam_pid_slot9(uint8_t *buf, uint32_t off, uint16_t pid, int8_t val)
{
    buf[off + 0u] = 5u;
    buf[off + 1u] = 0u;
    buf[off + 2u] = (uint8_t)(pid & 0xffu);
    buf[off + 3u] = (uint8_t)(pid >> 8);
    buf[off + 4u] = 0u;
    buf[off + 5u] = 0u;
    buf[off + 6u] = 0u;
    buf[off + 7u] = 0u;
    buf[off + 8u] = (uint8_t)val;
}

/* 53. 五代创意外观全部 8 彩色滤镜、8 滑块捕获与实时 0x4066 Picture Profile 合成校验 */
static void test_creative_look_all_looks_sliders_and_live_pp(void)
{
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
    g4isp_reset_look_recipes();
    g4isp_reset_look_sliders();

    const uint8_t seq[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
    const uint8_t active_looks[8] = {
        (uint8_t)G4ISP_G5_WIRE_FL,
        (uint8_t)G4ISP_G5_WIRE_VV2,
        (uint8_t)G4ISP_G5_WIRE_IN,
        (uint8_t)G4ISP_G5_WIRE_SH,
        (uint8_t)G4ISP_G5_WIRE_ST,
        (uint8_t)G4ISP_G5_WIRE_PT,
        (uint8_t)G4ISP_G5_WIRE_NT,
        (uint8_t)G4ISP_G5_WIRE_VV
    };
    uint8_t pp[G4ISP_PP_MSG_SIZE];
    for (size_t i = 0u; i < 8u; i++) {
        memset(pp, 0, sizeof(pp));
        TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b(active_looks[i], pp, seq) == 1);
        TEST_ASSERT(pp[0x35u] == 1u);
        TEST_ASSERT((pp[0x08u] >= 3u && pp[0x08u] <= 11u) || pp[0x08u] == 21u || pp[0x08u] == 22u);
        TEST_ASSERT(pp[0x1au] >= 3u && pp[0x1au] <= 16u);
        TEST_ASSERT(memcmp(&pp[4], seq, 4u) == 0);
    }

    /* BW/SE/OFF 不覆盖 PP，保持四代原生黑白/棕褐或关闭通路 */
    memset(pp, 0, sizeof(pp));
    TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_BW, pp, seq) == 0);
    TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_SE, pp, seq) == 0);
    TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_OFF, pp, seq) == 0);

    /* VV 与 VV2 必须映射为不同的四代基础 COLOR_MODE 且合成参数鲜明可区分 */
    {
        uint8_t w_vv = (uint8_t)G4ISP_G5_WIRE_VV;
        uint8_t w_vv2 = (uint8_t)G4ISP_G5_WIRE_VV2;
        (void)g4isp_normalize_color_mode_wire(&w_vv);
        (void)g4isp_normalize_color_mode_wire(&w_vv2);
        TEST_ASSERT(w_vv == (uint8_t)G4ISP_G4_COLOR_VIVID && w_vv2 == (uint8_t)G4ISP_G4_COLOR_CLEAR);

        uint8_t pp_vv[G4ISP_PP_MSG_SIZE], pp_vv2[G4ISP_PP_MSG_SIZE];
        memset(pp_vv, 0, sizeof(pp_vv));
        memset(pp_vv2, 0, sizeof(pp_vv2));
        TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_VV, pp_vv, seq) == 1);
        TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_VV2, pp_vv2, seq) == 1);
        TEST_ASSERT(pp_vv[0x08u] != pp_vv2[0x08u]);
        TEST_ASSERT(pp_vv[0x1au] != pp_vv2[0x1au]);
        TEST_ASSERT((int8_t)pp_vv[0x17u] != (int8_t)pp_vv2[0x17u]);
        TEST_ASSERT((int8_t)pp_vv[0x16u] != (int8_t)pp_vv2[0x16u]);
        TEST_ASSERT((int8_t)pp_vv[0x15u] != (int8_t)pp_vv2[0x15u]);
    }

    /* 从未截断 0x4074 (0x704 B) 捕获 8 枚创意外观滑块并验证基线对比差异 */
    uint8_t base_pp[G4ISP_PP_MSG_SIZE];
    memset(base_pp, 0, sizeof(base_pp));
    TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_ST, base_pp, seq) == 1);

    uint8_t p4074[0x704u];
    memset(p4074, 0, sizeof(p4074));
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_COLOR_MODE, (uint16_t)G4ISP_PID_SET_COLOR_MODE, (int8_t)G4ISP_G5_WIRE_FL);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_CONTRAST,   (uint16_t)G4ISP_PID_SET_CONTRAST,   4);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_SATURATION, (uint16_t)G4ISP_PID_SET_SATURATION, 6);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_SHARPNESS,  (uint16_t)G4ISP_PID_SET_SHARPNESS,  8);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_HIGHLIGHT,  (uint16_t)G4ISP_PID_SET_HIGHLIGHT,  -6);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_SHADOW,     (uint16_t)G4ISP_PID_SET_SHADOW,     6);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_FADE,       (uint16_t)G4ISP_PID_SET_FADE,       6);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_FINENESS,   (uint16_t)G4ISP_PID_SET_FINENESS,   5);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_CLARITY,    (uint16_t)G4ISP_PID_SET_CLARITY,    6);

    g4isp_capture_sliders_from_4074(p4074, (uint32_t)sizeof(p4074));
    TEST_ASSERT(g_g4isp_ctx.sliders.contrast == 4);
    TEST_ASSERT(g_g4isp_ctx.sliders.saturation == 6);
    TEST_ASSERT(g_g4isp_ctx.sliders.sharpness == 8 && g_g4isp_ctx.sliders.sharpness_set == 1u);
    TEST_ASSERT(g_g4isp_ctx.sliders.highlight == -6);
    TEST_ASSERT(g_g4isp_ctx.sliders.shadow == 6);
    TEST_ASSERT(g_g4isp_ctx.sliders.fade == 6);
    TEST_ASSERT(g_g4isp_ctx.sliders.fineness == 5);
    TEST_ASSERT(g_g4isp_ctx.sliders.clarity == 6);

    g4isp_set_active_g5_look((uint8_t)G4ISP_G5_WIRE_ST);
    uint8_t live_pp[G4ISP_PP_MSG_SIZE];
    int active = 0;
    TEST_ASSERT(g4isp_build_live_pp_msg(live_pp, seq, 1, &active) == 1);
    TEST_ASSERT(active == 1 && live_pp[0x35u] == 1u);
    TEST_ASSERT((int8_t)live_pp[0x15u] > (int8_t)base_pp[0x15u]); /* saturation */
    TEST_ASSERT((int8_t)live_pp[0x17u] > (int8_t)base_pp[0x17u]); /* fade -> black_level */
    TEST_ASSERT(live_pp[0x1bu] == 1u);                            /* highlight -> knee manual */
    TEST_ASSERT((int8_t)live_pp[0x21u] > (int8_t)base_pp[0x21u]); /* sharpness/clarity -> detail */

    /* 实时单滑块更新 */
    TEST_ASSERT(g4isp_update_live_slider((uint16_t)G4ISP_PID_SET_FADE, 9) == 1);
    TEST_ASSERT(g_g4isp_ctx.sliders.fade == 9);

    /* 切到 BW 后：首包生成关闭合成 PP (pp[0x35]=0)，第二包无需重复注入 */
    g4isp_set_active_g5_look((uint8_t)G4ISP_G5_WIRE_BW);
    TEST_ASSERT(g4isp_build_live_pp_msg(live_pp, seq, 1, &active) == 1);
    TEST_ASSERT(active == 0 && live_pp[0x35u] == 0u);
    TEST_ASSERT(g4isp_build_live_pp_msg(live_pp, seq, 1, &active) == 0);

    /* 若用户启用原生 PP1..10，则 build_live_pp_msg 无条件让路 */
    g_g4isp_ctx.user_pp_active = 1u;
    g4isp_set_active_g5_look((uint8_t)G4ISP_G5_WIRE_FL);
    TEST_ASSERT(g4isp_build_live_pp_msg(live_pp, seq, 1, &active) == 0);

    g4isp_reset_look_sliders();
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
}

static uint32_t g_test_net_got_hits = 0u;
static uintptr_t g_test_net_got_offs[4] = { 0u, 0u, 0u, 0u };
static int g_test_net_mac_ok = 1;
static const char *g_test_net_mac_str = "12:34:56:ab:cd:ef";

static void test_net_got_cb(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    (void)mod_base;
    (void)new_fn;
    (void)label;
    if (g_test_net_got_hits < 4u) {
        g_test_net_got_offs[g_test_net_got_hits] = got_off;
    }
    g_test_net_got_hits++;
}

static int test_net_mac_provider(void *gcm_this, char out_mac[18])
{
    (void)gcm_this;
    if (!g_test_net_mac_ok) return 0;
    snprintf(out_mac, 18u, "%s", g_test_net_mac_str);
    return 1;
}

/* 54. Cokee 菜单阶段 2 E-mount 快门可见性解锁与 Creators App MAC/BSSID 桥接校验 */
static void test_cokee_menu_stage2_and_creators_net(void)
{
    /* (a) 菜单阶段 2/3：不再因 silent_vis=0 空转；按 silent_vis -> cl_st_vis -> cl_item_vis -> 1 同步解锁快门/闪光/FL2/FL3，并补丁 shutter_type mode_mask */
    size_t vis_sz = 0x07450000u; /* exposure mode + 0x0147/0x01fc inhibit bytes */
    uint8_t *fake_app_vis = (uint8_t *)mmap(NULL, vis_sz, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    TEST_ASSERT(fake_app_vis != MAP_FAILED);

    /* 写入 shutter_type desc 签名与原厂受限 mode_mask */
    uint8_t *sh_desc = fake_app_vis + G4MENU_APPFW_OFF_SHUTTER_TYPE_DESC;
    static const uint8_t k_orig_sh_mm[16] = { 1u, 0u, 1u };
    static const uint8_t k_exp_sh_mm[16]  = { 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u, 1u, 1u, 1u, 1u, 0u, 0u, 0u };
    *(uint32_t *)(sh_desc + 0x00u) = 0x0200a96au;
    *(uint32_t *)(sh_desc + 0x38u) = 3u;
    *(uint32_t *)(sh_desc + 0x44u) = 0x04bfu;
    memcpy(sh_desc + 0x28u, k_orig_sh_mm, sizeof(k_orig_sh_mm));
    uint8_t *sh_opts = fake_app_vis + G4MENU_APPFW_OFF_SHUTTER_TYPE_OPTS;
    for (uint32_t i = 0u; i < 3u; i++) {
        *(uint32_t *)(sh_opts + (size_t)i * (G4MENU_OPT_WORDS * 4u)) = 0x0000034fu + i;
    }

    /* 写入其余 4 项 E卡口/闪光灯 (+0x2d=0, 选项 +0x1d=0) 与触摸快门调整表 (0x038df7c0) */
    struct {
        uintptr_t desc_off;
        uint32_t title;
        uint32_t nopt;
        uint32_t nid;
        uintptr_t opts_off;
        uint32_t first_opt_id;
    } mock_slot2_items[4] = {
        { G4MENU_APPFW_OFF_EFCS_DESC,           0x0200886bu, 2u, 0x04c1u, G4MENU_APPFW_OFF_EFCS_OPTS,           0x00000355u },
        { G4MENU_APPFW_OFF_ANTI_FLICKER_DESC,   0x0200a35bu, 2u, 0x04c4u, G4MENU_APPFW_OFF_ANTI_FLICKER_OPTS,   0x0000035bu },
        { G4MENU_APPFW_OFF_WIRELESS_FLASH_DESC, 0x0200a576u, 2u, 0x0520u, G4MENU_APPFW_OFF_WIRELESS_FLASH_OPTS, 0x0000066fu },
        { G4MENU_APPFW_OFF_RED_EYE_DESC,        0x02008e58u, 2u, 0x0524u, G4MENU_APPFW_OFF_RED_EYE_OPTS,        0x0000067cu },
    };
    for (size_t k = 0u; k < 4u; k++) {
        uint8_t *d = fake_app_vis + mock_slot2_items[k].desc_off;
        *(uint32_t *)(d + 0x00u) = mock_slot2_items[k].title;
        *(uint32_t *)(d + 0x38u) = mock_slot2_items[k].nopt;
        *(uint32_t *)(d + 0x44u) = mock_slot2_items[k].nid;
        d[G4MENU_DESC_OFF_MODEL_SLOT2] = 0u;
        uint8_t *o = fake_app_vis + mock_slot2_items[k].opts_off;
        for (uint32_t i = 0u; i < mock_slot2_items[k].nopt; i++) {
            uint8_t *oe = o + (size_t)i * (G4MENU_OPT_WORDS * 4u);
            *(uint32_t *)oe = mock_slot2_items[k].first_opt_id + i;
            oe[G4MENU_OPT_OFF_MODEL_SLOT2] = 0u;
        }
    }

    uint8_t *ss_desc = fake_app_vis + G4MENU_APPFW_OFF_SS_TOUCH_DESC;
    *(uint32_t *)(ss_desc + 0x00u) = 0xffffffffu;
    *(uint32_t *)(ss_desc + 0x38u) = G4MENU_SS_TOUCH_NOPT;
    *(uint32_t *)(ss_desc + 0x44u) = 0x0713u;
    uint8_t *ss_opts = fake_app_vis + G4MENU_APPFW_OFF_SS_TOUCH_OPTS;
    for (uint32_t i = 0u; i < G4MENU_SS_TOUCH_NOPT; i++) {
        uint8_t *oe = ss_opts + (size_t)i * (G4MENU_OPT_WORDS * 4u);
        *(uint32_t *)(oe + 0u) = 0x000011f7u + i;
        *(uint32_t *)(oe + 4u) = (i == 0u) ? 0x0200a10cu : ((i == 18u) ? 0x0200a452u : 0x0200a4f0u);
        oe[G4MENU_OPT_OFF_MODEL_SLOT0] = 1u;
        oe[G4MENU_OPT_OFF_MODEL_SLOT2] = (i >= 18u) ? 1u : 0u;
    }

    g4menu_reset_state_for_test();
    TEST_ASSERT(g4menu_emount_vis_zero_logs == 0u);

    /* 1. unlock_emount=0 时仅记录 WAIT，保持所有禁能字节与机型掩码原样；g4menu_cokee_always_visible 恒返 0 (未禁能) */
    fake_app_vis[G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE] = 1u;
    fake_app_vis[G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE] = 1u;
    g4menu_sync_emount_shutter_visibility((uintptr_t)fake_app_vis, 0);
    TEST_ASSERT(g4menu_emount_vis_zero_logs == 1u);
    TEST_ASSERT(g4menu_cokee_always_visible() == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE] == 1u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE] == 1u);
    TEST_ASSERT(sh_desc[0x29u] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_EFCS_DESC + G4MENU_DESC_OFF_MODEL_SLOT2] == 0u);
    TEST_ASSERT(ss_opts[G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);
    TEST_ASSERT(g4menu_emount_model_masks_patched == 0 && g4menu_slow_shutter_ui_patched == 0);

    /* 2. unlock_emount=1 时不改写 silent_mode 原厂 BSS，清除全部 4快门+4闪光+FL2/FL3 禁能字节 (1/2 -> 0) 并补丁 +0x2d/+0x1d 掩码 */
    fake_app_vis[G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE] = 7u; /* 验证只读对照，严禁被覆写 */
    for (size_t i = 0u; i <= 3u; i++) fake_app_vis[G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE + i] = 1u;
    for (size_t i = 0u; i <= 2u; i++) {
        fake_app_vis[G4MENU_APPFW_OFF_EFCS_VIS_BYTE + i] = 1u;
        fake_app_vis[G4MENU_APPFW_OFF_RWL_VIS_BYTE + i] = 2u;
        fake_app_vis[G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE + i] = 1u;
    }
    for (size_t i = 0u; i <= 7u; i++) fake_app_vis[G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE + i] = 2u;
    for (size_t i = 0u; i <= 25u; i++) fake_app_vis[G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE + i] = 2u;
    for (size_t i = 0u; i <= 2u; i++) {
        fake_app_vis[G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE + i] = 2u;
        fake_app_vis[G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE + i] = 2u;
    }
    fake_app_vis[G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE] = 1u;
    fake_app_vis[G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE] = 2u;

    g4menu_sync_emount_shutter_visibility((uintptr_t)fake_app_vis, 1);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE] == 7u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE + 3u] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_EFCS_VIS_BYTE] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_EFCS_VIS_BYTE + 2u] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_RWL_VIS_BYTE] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_RWL_VIS_BYTE + 2u] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_ANTI_FLICKER_VIS_BYTE + 2u] == 0u);
    for (size_t i = 0u; i <= 7u; i++) {
        TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE + i] == 0u);
    }
    for (size_t i = 0u; i <= 25u; i++) {
        TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE + i] == 0u);
    }
    for (size_t i = 0u; i <= 2u; i++) {
        TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE + i] == 0u);
        TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE + i] == 0u);
    }
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_CL_FL2_VIS_BYTE] == 0u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_CL_FL3_VIS_BYTE] == 0u);
    TEST_ASSERT(memcmp(sh_desc + 0x28u, k_exp_sh_mm, sizeof(k_exp_sh_mm)) == 0);
    for (uint32_t i = 0u; i < 3u; i++) {
        TEST_ASSERT(sh_opts[(size_t)i * (G4MENU_OPT_WORDS * 4u) + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
    }
    for (size_t k = 0u; k < 4u; k++) {
        uint8_t *d = fake_app_vis + mock_slot2_items[k].desc_off;
        TEST_ASSERT(d[G4MENU_DESC_OFF_MODEL_SLOT2] == 1u);
        uint8_t *o = fake_app_vis + mock_slot2_items[k].opts_off;
        for (uint32_t i = 0u; i < mock_slot2_items[k].nopt; i++) {
            TEST_ASSERT(o[(size_t)i * (G4MENU_OPT_WORDS * 4u) + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        }
    }
    for (uint32_t i = 0u; i < G4MENU_SS_TOUCH_NOPT; i++) {
        TEST_ASSERT(ss_opts[(size_t)i * (G4MENU_OPT_WORDS * 4u) + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
    }
    TEST_ASSERT(g4menu_emount_model_masks_patched == 1 && g4menu_slow_shutter_ui_patched == 1);
    /* ND can become available after the one-time E-mount setup. */
    uint8_t *nd = fake_app_vis + 0x038aeb64u;
    uint8_t *opts_nd = fake_app_vis + 0x0393fd50u;
    *(uint32_t *)nd = 0x02008cf6u;
    *(uint32_t *)(nd + 0x38) = 3u;
    *(uint32_t *)(nd + 0x44) = 0x050fu;
    nd[0x2d] = 1u;
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t *row = opts_nd + i * 0x70u;
        *(uint32_t *)row = 0x5cfu + i;
        *(uint32_t *)(row + 0x3c) = i;
        *(uint32_t *)(row + 0x40) = 0x050fu;
        row[0x1d] = 1u;
        row[0x1e] = 7u;
    }
    opts_nd[0] ^= 1u;
    g4menu_sync_emount_shutter_visibility((uintptr_t)fake_app_vis, 1);
    TEST_ASSERT(opts_nd[0x1d] == 1u);
    opts_nd[0] ^= 1u;
    g4menu_sync_emount_shutter_visibility((uintptr_t)fake_app_vis, 1);
    TEST_ASSERT(nd[0x2d] == 0u);
    for (unsigned i = 0; i < 3; ++i)
        TEST_ASSERT(opts_nd[i*0x70 + 0x1d] == 0u && opts_nd[i*0x70 + 0x1e] == 7u);
    opts_nd[0x1d] = 1u;
    TEST_ASSERT(g4menu_cokee_always_visible() == 0u);

    /* 3. g4menu_hw_tables_inited 验证 + 越界哨兵字节不被误清 */
    TEST_ASSERT(g4menu_hw_tables_inited == 1);
    fake_app_vis[G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE + 8u] = 9u;
    fake_app_vis[G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE + 26u] = 9u;
    fake_app_vis[G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE + 3u] = 9u;
    fake_app_vis[G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE + 3u] = 9u;
    g4menu_sync_emount_shutter_visibility((uintptr_t)fake_app_vis, 1);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_FLASH_MODE_VIS_BYTE + 8u] == 9u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_FLASH_COMP_VIS_BYTE + 26u] == 9u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_WIRELESS_FLASH_VIS_BYTE + 3u] == 9u);
    TEST_ASSERT(fake_app_vis[G4MENU_APPFW_OFF_RED_EYE_VIS_BYTE + 3u] == 9u);
    TEST_ASSERT(opts_nd[0x1d] == 0u);
    munmap(fake_app_vis, vis_sz);

    /* 4. 防止 "1/48" 触发 IntFormatter::format(1) 后跨控件污染下一页 ("2 Cokee") */
    g4menu_reset_state_for_test();
    g4menu_orig_int_formatter_format   = mock_orig_int_fmt;
    g4menu_orig_text_sprite_set_str_id = mock_orig_set_str_id;
    g4menu_orig_text_sprite_set_str_cstr = mock_orig_set_str_cstr;
    g4menu_orig_text_sprite_set_dict   = mock_orig_set_dict;
    g_mock_fmt_calls = g_mock_set_id_calls = g_mock_set_cstr_calls = g_mock_set_dict_calls = 0;
    void *spr1 = (void *)(uintptr_t)0x5111u;
    void *spr2 = (void *)(uintptr_t)0x5222u;
    TEST_ASSERT(g4menu_wrap_int_formatter_format(1u, 1u, 2u, 0u) == 0x101u);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr1, 0x02001234u, 0u, 0u) == 0x202u);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr2, G4MENU_STRID_MYMENU_PAGE_FMT, 0u, 0u) == 0x202u);
    TEST_ASSERT(g_mock_set_cstr_calls == 0 && g_mock_set_id_calls == 2);
    g4menu_reset_state_for_test();

    /* (b) Creators' App GOConnectionManager::GetMacAddress / GetBSSID 桥接校验 */
    g4net_reset_state_for_test();
    char fmt_buf[18];
    const uint8_t raw_mac[6] = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
    g4net_format_mac_bytes(raw_mac, fmt_buf);
    TEST_ASSERT(strcmp(fmt_buf, "AA:BB:CC:DD:EE:FF") == 0);

    TEST_ASSERT(g4net_parse_mac_str("aa-bb-cc-dd-ee-ff\n", fmt_buf) == 1);
    TEST_ASSERT(strcmp(fmt_buf, "AA:BB:CC:DD:EE:FF") == 0);
    TEST_ASSERT(g4net_parse_mac_str("00:00:00:00:00:00", fmt_buf) == 0);

    g_test_net_got_hits = 0u;
    g4net_custom_got_hook_cb = test_net_got_cb;
    g4net_install_hooks((uintptr_t)0x10000000u);
    TEST_ASSERT(g_test_net_got_hits == 2u);
    TEST_ASSERT(g_test_net_got_offs[0] == G4NET_APPFW_GOT_GCM_GET_MAC);
    TEST_ASSERT(g_test_net_got_offs[1] == G4NET_APPFW_GOT_GCM_GET_BSSID);

    g_test_net_mac_ok = 1;
    g_test_net_mac_str = "12:34:56:ab:cd:ef";
    g4net_custom_mac_provider = test_net_mac_provider;

    char mac_out[32];
    memset(mac_out, 0, sizeof(mac_out));
    TEST_ASSERT(g4net_hook_gcm_get_mac_address((void *)1, NULL, 0u) == 0);
    TEST_ASSERT(g4net_hook_gcm_get_mac_address((void *)1, mac_out, (uint32_t)sizeof(mac_out)) == 1);
    TEST_ASSERT(strcmp(mac_out, "12:34:56:AB:CD:EF") == 0);
    const char *bssid = g4net_hook_gcm_get_bssid((void *)1);
    TEST_ASSERT(bssid != NULL && strcmp(bssid, "12:34:56:AB:CD:EF") == 0);

    /* 当底层 MAC 查询失败时，GetBSSID 仍返回合法 17 字节非空 MAC，绝不返回 NULL */
    g_test_net_mac_ok = 0;
    const char *fb_bssid = g4net_hook_gcm_get_bssid((void *)1);
    TEST_ASSERT(fb_bssid != NULL && strlen(fb_bssid) == 17u);
    TEST_ASSERT(g4net_parse_mac_str(fb_bssid, fmt_buf) == 1);

    g4net_reset_state_for_test();
}

/* 55. NTSC/PAL 选择器可见性键 0x02cf0004 默认放行与 0x010704fd 四代透传校验 */
static void test_ntsc_pal_selector_dst_virtual_default(void)
{
    const char *kv_path = "/tmp/test_ntsc_pal_dst.kv";
    (void)unlink(kv_path);

    g4backup_reset_all_state_for_test();
    g4backup_set_store_path(kv_path);

    /* (a) 全新 KV 中无 0x02cf0004 记录：虚拟默认值必须返回 1 (NTSC_TO_PAL_ON) */
    uint8_t b = 0xffu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST, &b, 1u) == 1);
    TEST_ASSERT(b == 1u);

    uint32_t v4 = 0u;
    TEST_ASSERT(g4backup_hook_read_4byte(G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST, &v4) == 4);
    TEST_ASSERT(v4 == 1u);

    /* (b) 若 KV 中显式写入 0，则已落盘值优先于虚拟默认值 */
    uint8_t off_val = 0u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST, &off_val) == 0);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST, &b, 1u) == 1 && b == 0u);

    /* (c) 实际制式值 BKID 0x010704fd 不属于五代 0x02cf/0x02f9，直接透传四代 libbackup */
    TEST_ASSERT(g4backup_is_g5_id(0x010704fdu) == 0);
    TEST_ASSERT(g4backup_is_g5_id(G4BACKUP_BKID_NTSC_PAL_SELECTOR_DST) == 1);

    g4backup_reset_all_state_for_test();
    (void)unlink(kv_path);
}

typedef struct {
    uint32_t chroma_prologue;
    uint32_t vt_a[8];
    uint32_t vt_b[24];
    uint32_t ec_dir[ZVP_COLOR_EC_DIR_SLOTS];
    uint8_t  shm_buf[ZVP_COLOR_SHM_SIZE];
    uint8_t  code_buf[ZVP_COLOR_CODE_SIZE];
    uint32_t write_count;
} test_liro_mock_mem_t;

static int test_liro_map_slice(
    test_liro_mock_mem_t *m, uint32_t paddr, size_t len, uint8_t **out_ptr)
{
    uint32_t vma = paddr + ZVP_COLOR_PA_OFFSET;
    uint32_t end = vma + (uint32_t)len;
    uint32_t cc_va = ZVP_COLOR_CHROMA_CORR_FN_VA & ~1u;
    if (vma >= cc_va && end <= cc_va + 4u) {
        *out_ptr = (uint8_t *)&m->chroma_prologue + (vma - cc_va);
        return 1;
    }
    if (vma >= ZVP_COLOR_VTABLE_A_VA && end <= ZVP_COLOR_VTABLE_A_VA + sizeof(m->vt_a)) {
        *out_ptr = (uint8_t *)m->vt_a + (vma - ZVP_COLOR_VTABLE_A_VA);
        return 1;
    }
    if (vma >= ZVP_COLOR_VTABLE_B_VA && end <= ZVP_COLOR_VTABLE_B_VA + sizeof(m->vt_b)) {
        *out_ptr = (uint8_t *)m->vt_b + (vma - ZVP_COLOR_VTABLE_B_VA);
        return 1;
    }
    if (vma >= ZVP_COLOR_EC_DIR_VA && end <= ZVP_COLOR_EC_DIR_VA + sizeof(m->ec_dir)) {
        *out_ptr = (uint8_t *)m->ec_dir + (vma - ZVP_COLOR_EC_DIR_VA);
        return 1;
    }
    if (vma >= ZVP_COLOR_SHM_VMA && end <= ZVP_COLOR_SHM_VMA + sizeof(m->shm_buf)) {
        *out_ptr = m->shm_buf + (vma - ZVP_COLOR_SHM_VMA);
        return 1;
    }
    if (vma >= ZVP_COLOR_CODE_VMA && end <= ZVP_COLOR_CODE_VMA + sizeof(m->code_buf)) {
        *out_ptr = m->code_buf + (vma - ZVP_COLOR_CODE_VMA);
        return 1;
    }
    return 0;
}

static int test_liro_phys_read(void *ud, uint32_t paddr, void *out, size_t len)
{
    test_liro_mock_mem_t *m = (test_liro_mock_mem_t *)ud;
    uint8_t *ptr = NULL;
    if (!m || !out || !test_liro_map_slice(m, paddr, len, &ptr)) return -14;
    memcpy(out, ptr, len);
    return 0;
}

static int test_liro_phys_write_verify(void *ud, uint32_t paddr, const void *data, size_t len)
{
    test_liro_mock_mem_t *m = (test_liro_mock_mem_t *)ud;
    uint8_t *ptr = NULL;
    if (!m || !data || !test_liro_map_slice(m, paddr, len, &ptr)) return -14;
    memcpy(ptr, data, len);
    m->write_count++;
    return 0;
}

static void test_liro_seed_stock_mock(test_liro_mock_mem_t *m)
{
    memset(m, 0, sizeof(*m));
    m->chroma_prologue = ZVP_COLOR_CHROMA_CORR_PROLOGUE;
    for (uint32_t i = 0u; i < ZVP_COLOR_CAP_ACTIVE_SLOTS; i++) {
        uint32_t idx = (g_zvp_stock_cap_slot_vas[i] - ZVP_COLOR_VTABLE_A_VA) / 4u;
        m->vt_a[idx] = g_zvp_stock_cap_orig_fn[i];
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_LIVE_ACTIVE_SLOTS; i++) {
        uint32_t idx = (g_zvp_stock_live_slot_vas[i] - ZVP_COLOR_VTABLE_B_VA) / 4u;
        m->vt_b[idx] = g_zvp_stock_live_slot_orig_fn[i];
    }
    memcpy(m->ec_dir, g_zvp_stock_ec_dir_orig, sizeof(m->ec_dir));
}

static void test_wr_le16(uint8_t *p, int16_t v)
{
    uint16_t u = (uint16_t)v;
    p[0] = (uint8_t)(u & 0xffu);
    p[1] = (uint8_t)((u >> 8) & 0xffu);
}

static void test_wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void test_creative_look_liro_engine(void)
{
    test_liro_mock_mem_t *mem = (test_liro_mock_mem_t *)calloc(1u, sizeof(*mem));
    TEST_ASSERT(mem != NULL);
    g4liro_phys_ops_t ops = { test_liro_phys_read, test_liro_phys_write_verify };

    /* 1. 固件签名不匹配必须拒绝挂载且零写入 */
    test_liro_seed_stock_mock(mem);
    mem->chroma_prologue = 0xdeadbeefu;
    g4liro_reset_presets();
    g4liro_set_phys_ops(&ops, mem);
    g4liro_adjust_t zero_adj = { 0, 0, 0, 0, 0 };
    TEST_ASSERT(g4liro_apply_look((uint8_t)G4ISP_G5_WIRE_FL, zero_adj, 0, 1, "bad_sig") < 0);
    TEST_ASSERT(mem->write_count == 0u);

    /* 2. 合法 FW 2.03 签名下首次激活应挂载 Thumb-2 Blob / SHM / VTable A+B */
    test_liro_seed_stock_mock(mem);
    g4liro_set_phys_ops(&ops, mem);
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
    TEST_ASSERT(g4liro_apply_look((uint8_t)G4ISP_G5_WIRE_FL, zero_adj, 0, 1, "boot_fl") == 1);
    const zvp_color_shm_t *shm = (const zvp_color_shm_t *)mem->shm_buf;
    TEST_ASSERT(shm->magic == ZVP_COLOR_MAGIC);
    TEST_ASSERT(shm->proto_ver == ZVP_COLOR_PROTO_VER);
    TEST_ASSERT(shm->mode == ZVP_COLOR_MODE_ACTIVE);
    TEST_ASSERT(shm->generation == 1u);
    TEST_ASSERT(memcmp(mem->code_buf, g_g4liro_color_hook_blob, G4LIRO_COLOR_BLOB_SIZE) == 0);

    zvp_color_header_t hdr;
    TEST_ASSERT(g4liro_parse_blob_header(&hdr) == 0);
    for (uint32_t i = 0u; i < ZVP_COLOR_CAP_ACTIVE_SLOTS; i++) {
        uint32_t idx = (g_zvp_stock_cap_slot_vas[i] - ZVP_COLOR_VTABLE_A_VA) / 4u;
        TEST_ASSERT(mem->vt_a[idx] == hdr.cap_thunks[i]);
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_LIVE_ACTIVE_SLOTS; i++) {
        uint32_t idx = (g_zvp_stock_live_slot_vas[i] - ZVP_COLOR_VTABLE_B_VA) / 4u;
        TEST_ASSERT(mem->vt_b[idx] == hdr.live_thunks[g_zvp_stock_live_slot_hook_idx[i]]);
    }

    /* 3. 幂等重挂载（模拟进程重启后复用已存在 SHM/Hook） */
    g4liro_set_phys_ops(&ops, mem);
    TEST_ASSERT(g4liro_apply_look((uint8_t)G4ISP_G5_WIRE_VV2, zero_adj, 0, 1, "reattach_vv2") == 1);
    TEST_ASSERT(shm->generation == 2u);

    /* 4. 全部 10 档五代创意外观 (ST/VV/VV2/NT/PT/FL/IN/SH/BW/SE) 乒乓发布与单调性校验 */
    static const uint8_t k_10_wires[10] = {
        (uint8_t)G4ISP_G5_WIRE_ST, (uint8_t)G4ISP_G5_WIRE_VV, (uint8_t)G4ISP_G5_WIRE_VV2,
        (uint8_t)G4ISP_G5_WIRE_NT, (uint8_t)G4ISP_G5_WIRE_PT, (uint8_t)G4ISP_G5_WIRE_FL,
        (uint8_t)G4ISP_G5_WIRE_IN, (uint8_t)G4ISP_G5_WIRE_SH, (uint8_t)G4ISP_G5_WIRE_BW,
        (uint8_t)G4ISP_G5_WIRE_SE
    };
    uint32_t prev_gen = shm->generation;
    for (size_t i = 0u; i < 10u; i++) {
        TEST_ASSERT(g4liro_apply_look(k_10_wires[i], zero_adj, 0, 1, "all10") == 1);
        TEST_ASSERT(shm->generation == prev_gen + 1u);
        prev_gen = shm->generation;
        const zvp_color_bank_t *b = &shm->banks[shm->active_bank & 1u];
        TEST_ASSERT((b->flags & ZVP_COLOR_FLAG_RTOS_PP_PE_GUARD) != 0u);
        TEST_ASSERT(b->ec_rec_sub0.bit_depth == 12u && b->ec_rec_sub1.bit_depth == 12u);
        for (uint32_t k = 1u; k < 96u; k++) {
            TEST_ASSERT(b->ec_rec_sub0.y[k] >= b->ec_rec_sub0.y[k - 1u] && b->ec_rec_sub0.y[k] <= 65500u);
            TEST_ASSERT(b->ec_rec_sub1.y[k] >= b->ec_rec_sub1.y[k - 1u] && b->ec_rec_sub1.y[k] <= 65500u);
        }
    }

    /* 5. 滑块实时运算校验（Contrast / Negative Highlight / Shadow / Fade / Saturation） */
    g4liro_adjust_t heavy_adj = { 4, -7, 6, 5, -3 };
    TEST_ASSERT(g4liro_apply_look((uint8_t)G4ISP_G5_WIRE_FL, heavy_adj, 0, 1, "sliders") == 1);
    uint32_t before_resume = shm->generation;
    TEST_ASSERT(g4liro_resync_if_active("test_resume") == 1);
    TEST_ASSERT(shm->generation == before_resume + 1u);
    const zvp_color_bank_t *hb = &shm->banks[shm->active_bank & 1u];
    TEST_ASSERT(hb->ec_rec_sub0.y[0] >= 3500u); /* fade=5 lifted shadow black level */
    for (uint32_t k = 1u; k < 96u; k++) {
        TEST_ASSERT(hb->ec_rec_sub0.y[k] >= hb->ec_rec_sub0.y[k - 1u] && hb->ec_rec_sub0.y[k] <= 65500u);
    }

    /* 6. 0x4074 & 实时 CamUserIf 消息与原生 PP 让路闭环 */
    uint8_t p4074[0x704u];
    memset(p4074, 0, sizeof(p4074));
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_COLOR_MODE, (uint16_t)G4ISP_PID_SET_COLOR_MODE, (int8_t)G4ISP_G5_WIRE_VV2);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_CONTRAST,   (uint16_t)G4ISP_PID_SET_CONTRAST,   5);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_SATURATION, (uint16_t)G4ISP_PID_SET_SATURATION, -4);
    test_write_cam_pid_slot9(p4074, G4ISP_4074_OFF_SHARPNESS,  (uint16_t)G4ISP_PID_SET_SHARPNESS,  7);
    g4isp_capture_sliders_from_4074(p4074, (uint32_t)sizeof(p4074));
    uint8_t out_look = 0u;
    int pp_app = -1, liro_act = 0;
    g4isp_apply_creative_look_in_4074_ex(p4074, (uint32_t)sizeof(p4074), 1, 1, &out_look, &pp_app, &liro_act);
    TEST_ASSERT(out_look == (uint8_t)G4ISP_G5_WIRE_VV2 && pp_app == 0 && liro_act == 1);
    TEST_ASSERT(p4074[G4ISP_4074_OFF_COLOR_MODE + 8u] == (uint8_t)G4ISP_G4_COLOR_STD);
    TEST_ASSERT(p4074[G4ISP_4074_OFF_CONTRAST + 8u] == 0u);
    TEST_ASSERT(p4074[G4ISP_4074_OFF_SATURATION + 8u] == 0u);
    TEST_ASSERT(p4074[G4ISP_4074_OFF_SHARPNESS + 8u] == 7u); /* 锐度保留给四代原生 Detail */
    TEST_ASSERT(p4074[G4ISP_4074_OFF_PP + 0x35u] == 0u);     /* 绝不侵占原生 PP */

    /* 开启原生 PP (0x4066 active=1) -> LIRO 立即切换至 BYPASS；关闭后恢复 ACTIVE */
    uint8_t live_pp[G4ISP_PP_MSG_SIZE];
    memset(live_pp, 0, sizeof(live_pp));
    live_pp[0] = 5u;
    live_pp[2] = (uint8_t)(G4ISP_PID_SET_PICTURE_PROFILE & 0xffu);
    live_pp[3] = (uint8_t)(G4ISP_PID_SET_PICTURE_PROFILE >> 8);
    live_pp[0x35u] = 1u;
    int drop = 0, sync_after = 0, pp_syn = 0;
    const char *sync_reason = NULL;
    TEST_ASSERT(g4isp_on_live_cam_color_tx(
        live_pp, G4ISP_PP_MSG_SIZE, G4ISP_PID_SET_PICTURE_PROFILE, 1, 1,
        &drop, &sync_after, &sync_reason, &pp_syn, &liro_act) == 2);
    TEST_ASSERT(shm->mode == ZVP_COLOR_MODE_BYPASS && liro_act == 0 && g_g4isp_ctx.user_pp_active == 1u);

    live_pp[0x35u] = 0u;
    TEST_ASSERT(g4isp_on_live_cam_color_tx(
        live_pp, G4ISP_PP_MSG_SIZE, G4ISP_PID_SET_PICTURE_PROFILE, 1, 1,
        &drop, &sync_after, &sync_reason, &pp_syn, &liro_act) == 2);
    TEST_ASSERT(shm->mode == ZVP_COLOR_MODE_ACTIVE && liro_act == 1 && g_g4isp_ctx.user_pp_active == 0u);

    /* OFF (0xff) 应切至 BYPASS */
    uint8_t msg4039[12];
    memset(msg4039, 0, sizeof(msg4039));
    msg4039[0] = 5u;
    msg4039[2] = (uint8_t)(G4ISP_PID_SET_COLOR_MODE & 0xffu);
    msg4039[3] = (uint8_t)(G4ISP_PID_SET_COLOR_MODE >> 8);
    msg4039[8] = (uint8_t)G4ISP_G5_WIRE_OFF;
    TEST_ASSERT(g4isp_on_live_cam_color_tx(
        msg4039, sizeof(msg4039), G4ISP_PID_SET_COLOR_MODE, 1, 1,
        &drop, &sync_after, &sync_reason, &pp_syn, &liro_act) == 1);
    TEST_ASSERT(shm->mode == ZVP_COLOR_MODE_BYPASS && liro_act == 0);

    /* 7. 构造最小合成 ZVLOOK01 v2 包并验证 SD 覆写 + CRC 篡改拦截 */
    {
        const char *sd_root = "/tmp/test_liro_sd_f8";
        (void)mkdir(sd_root, 0755);
        (void)mkdir("/tmp/test_liro_sd_f8/ASTRA", 0755);
        (void)mkdir("/tmp/test_liro_sd_f8/ASTRA/looks", 0755);
        const char *zv_path = "/tmp/test_liro_sd_f8/ASTRA/looks/02-sony-creative-11.bin";
        (void)unlink(zv_path);

        size_t zv_sz = G4LIRO_ZVLOOK_HDR_SIZE + G4LIRO_ZVLOOK_ENTRY_V2 + 4u;
        uint8_t *zv = (uint8_t *)calloc(1u, zv_sz);
        TEST_ASSERT(zv != NULL);
        memcpy(zv, "ZVLOOK01", 8u);
        test_wr_le32(zv + 8u, 2u);
        test_wr_le32(zv + 12u, 1u);
        test_wr_le32(zv + 16u, G4LIRO_ZVLOOK_ENTRY_V2);
        uint8_t *ent = zv + G4LIRO_ZVLOOK_HDR_SIZE;
        memcpy(ent, "sony-fl", 7u);
        memcpy(ent + 32u, "FL-Dino", 7u);
        test_wr_le32(ent + 100u, 1u);
        test_wr_le16(ent + 112u, 1111); /* mat[0] */
        test_wr_le16(ent + 112u + 8u, 1024);
        test_wr_le16(ent + 112u + 16u, 1024);
        for (uint32_t k = 0u; k < 96u; k++) {
            test_wr_le32(ent + 148u + k * 4u, (k * 1023u) / 95u);
        }
        test_wr_le32(ent + 532u, 0x00010203u);
        test_wr_le16(ent + 2152u, 25);   /* coef24 base[0] */
        test_wr_le16(ent + 2152u + 16u, -10); /* d1[0] */
        test_wr_le16(ent + 2152u + 32u, -20); /* d2[0] */
        test_wr_le32(ent + G4LIRO_ZVLOOK_ENTRY_V2 - 4u, g4liro_crc32(ent, G4LIRO_ZVLOOK_ENTRY_V2 - 4u));
        test_wr_le32(zv + zv_sz - 4u, g4liro_crc32(zv, zv_sz - 4u));

        int fd = open(zv_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        TEST_ASSERT(fd >= 0);
        TEST_ASSERT(write(fd, zv, zv_sz) == (ssize_t)zv_sz);
        close(fd);

        TEST_ASSERT(g4liro_load_sd_overrides(sd_root) == 1);
        TEST_ASSERT(g_g4liro_presets[5].photo_mat[0] == 1111);
        TEST_ASSERT(g_g4liro_presets[5].dyn_d1[0] == -10);
        TEST_ASSERT(g_g4liro_presets[5].ec_sub0_y96[95] <= 65500u && g_g4liro_presets[5].ec_sub1_y96[95] <= 65500u);

        /* 损坏外层 CRC32 时拒绝加载且保留有效状态 */
        zv[10] ^= 0xffu;
        fd = open(zv_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        TEST_ASSERT(fd >= 0);
        TEST_ASSERT(write(fd, zv, zv_sz) == (ssize_t)zv_sz);
        close(fd);
        TEST_ASSERT(g4liro_load_sd_overrides(sd_root) == 0);
        TEST_ASSERT(g_g4liro_presets[5].photo_mat[0] == 1111);

        free(zv);
        (void)unlink(zv_path);
    }

    /* 8. 干净卸载恢复原厂 VTable / EC_Dir 与 shm->magic = 0 */
    TEST_ASSERT(g4liro_uninstall() == 0);
    TEST_ASSERT(shm->magic == 0u);
    for (uint32_t i = 0u; i < ZVP_COLOR_CAP_ACTIVE_SLOTS; i++) {
        uint32_t idx = (g_zvp_stock_cap_slot_vas[i] - ZVP_COLOR_VTABLE_A_VA) / 4u;
        TEST_ASSERT(mem->vt_a[idx] == g_zvp_stock_cap_orig_fn[i]);
    }
    for (uint32_t i = 0u; i < ZVP_COLOR_LIVE_ACTIVE_SLOTS; i++) {
        uint32_t idx = (g_zvp_stock_live_slot_vas[i] - ZVP_COLOR_VTABLE_B_VA) / 4u;
        TEST_ASSERT(mem->vt_b[idx] == g_zvp_stock_live_slot_orig_fn[i]);
    }
    TEST_ASSERT(memcmp(mem->ec_dir, g_zvp_stock_ec_dir_orig, sizeof(mem->ec_dir)) == 0);

    g4liro_reset_presets();
    g4liro_set_phys_ops(NULL, NULL);
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
    free(mem);
}

/* 57. Cokee 菜单阶段 3 描述项克隆、哨兵文本拦截、LIRO/Hi+ 回调与 astra.ini 原子持久化校验 */
static int s_mock_cokee_liro_en = 1;
static int s_mock_cokee_hiplus_en = 0;
static uint32_t s_mock_cokee_notify_calls = 0u;
static uint32_t s_mock_cokee_last_nid = 0u;

static int  mock_cokee_get_liro(void) { return s_mock_cokee_liro_en; }
static void mock_cokee_set_liro(int en) { s_mock_cokee_liro_en = en ? 1 : 0; }
static int  mock_cokee_get_hiplus(void) { return s_mock_cokee_hiplus_en; }
static void mock_cokee_set_hiplus(int en) { s_mock_cokee_hiplus_en = en ? 1 : 0; }
static void mock_cokee_notify(uint32_t pid) { s_mock_cokee_notify_calls++; s_mock_cokee_last_nid = pid; }

static void test_cokee_menu_stage3_cloning(void)
{
    g4menu_reset_state_for_test();
    g4menu_orig_text_sprite_set_str_id   = mock_orig_set_str_id;
    g4menu_orig_text_sprite_set_str_cstr = mock_orig_set_str_cstr;
    g_mock_set_id_calls = g_mock_set_cstr_calls = 0;
    void *spr = (void *)(uintptr_t)0x4444u;

    /* (a) 哨兵字符串 ID 0x0200ffe0..ffe7 拦截转译，非哨兵与关闭时透传 */
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, G4MENU_STRID_COKEE_LIRO_TITLE, 0u, 0u) == 0x303u);
    TEST_ASSERT(g_mock_set_cstr_calls == 1 && strcmp(g_mock_set_cstr_last, "LIRO Creative Look") == 0);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, G4MENU_STRID_COKEE_HIPLUS_TITLE, 0u, 0u) == 0x303u);
    TEST_ASSERT(g_mock_set_cstr_calls == 2 && strcmp(g_mock_set_cstr_last, "Hi+ Burst (11fps)") == 0);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, G4MENU_STRID_COKEE_HIPLUS_OFF_HELP, 0u, 0u) == 0x303u);
    TEST_ASSERT(g_mock_set_cstr_calls == 3 && strcmp(g_mock_set_cstr_last, "Disable Hi+ (Standard Hi)") == 0);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, 0x0200a024u, 0u, 0u) == 0x202u);
    TEST_ASSERT(g_mock_set_id_calls == 1 && g_mock_set_cstr_calls == 3);

    g4menu_set_cokee_title_enabled(0);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, G4MENU_STRID_COKEE_LIRO_TITLE, 0u, 0u) == 0x202u);
    TEST_ASSERT(g_mock_set_id_calls == 2 && g_mock_set_cstr_calls == 3);
    g4menu_set_cokee_title_enabled(1);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, G4MENU_STRID_COKEE_UI60_TITLE, 0u, 0u) == 0x303u);
    TEST_ASSERT(g_mock_set_cstr_calls == 4 && strcmp(g_mock_set_cstr_last, "UI 60Hz 与触控") == 0);

    /* (b) 描述项与 2x0x70 B 选项克隆签名校验与字段覆写 */
    uint32_t orig_desc[G4MENU_DESC_WORDS];
    uint32_t orig_opts[2][G4MENU_OPT_WORDS];
    for (uint32_t i = 0u; i < G4MENU_DESC_WORDS; i++) orig_desc[i] = 0x1000u + i;
    for (uint32_t k = 0u; k < 2u; k++) {
        for (uint32_t i = 0u; i < G4MENU_OPT_WORDS; i++) orig_opts[k][i] = 0x2000u + k * 0x100u + i;
    }
    orig_desc[0x38u / 4u] = 3u; /* 错选项数必须被拒绝 */
    orig_desc[0x44u / 4u] = G4MENU_NID_LIRO;
    TEST_ASSERT(g4menu_build_cloned_2opt_desc_u32(
        orig_desc, &orig_opts[0][0], G4MENU_NID_LIRO,
        G4MENU_STRID_COKEE_LIRO_TITLE, G4MENU_STRID_COKEE_LIRO_HELP,
        G4MENU_OPT_LIRO_ON, G4MENU_STRID_COKEE_LIRO_ON_HELP,
        G4MENU_OPT_LIRO_OFF, G4MENU_STRID_COKEE_LIRO_OFF_HELP,
        0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u, 0x55555555u, 0x66666666u,
        g4menu_cloned_desc_liro, g4menu_cloned_opts_liro) == -1);

    orig_desc[0x38u / 4u] = 2u;
    orig_desc[0x44u / 4u] = G4MENU_NID_HIPLUS; /* nid 不匹配必须拒绝 */
    TEST_ASSERT(g4menu_build_cloned_2opt_desc_u32(
        orig_desc, &orig_opts[0][0], G4MENU_NID_LIRO,
        G4MENU_STRID_COKEE_LIRO_TITLE, G4MENU_STRID_COKEE_LIRO_HELP,
        G4MENU_OPT_LIRO_ON, G4MENU_STRID_COKEE_LIRO_ON_HELP,
        G4MENU_OPT_LIRO_OFF, G4MENU_STRID_COKEE_LIRO_OFF_HELP,
        0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u, 0x55555555u, 0x66666666u,
        g4menu_cloned_desc_liro, g4menu_cloned_opts_liro) == -1);

    orig_desc[0x44u / 4u] = G4MENU_NID_LIRO;
    TEST_ASSERT(g4menu_build_cloned_2opt_desc_u32(
        orig_desc, &orig_opts[0][0], G4MENU_NID_LIRO,
        G4MENU_STRID_COKEE_LIRO_TITLE, G4MENU_STRID_COKEE_LIRO_HELP,
        G4MENU_OPT_LIRO_ON, G4MENU_STRID_COKEE_LIRO_ON_HELP,
        G4MENU_OPT_LIRO_OFF, G4MENU_STRID_COKEE_LIRO_OFF_HELP,
        0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u, 0x55555555u, 0x66666666u,
        g4menu_cloned_desc_liro, g4menu_cloned_opts_liro) == 0);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x00u / 4u] == G4MENU_STRID_COKEE_LIRO_TITLE);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x0cu / 4u] == G4MENU_STRID_COKEE_LIRO_HELP);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x3cu / 4u] == 0x66666666u);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x40u / 4u] == 0xffffffffu);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x4cu / 4u] == 0x11111111u);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x50u / 4u] == 0x33333333u);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x54u / 4u] == 0x44444444u);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x58u / 4u] == 0x55555555u);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x68u / 4u] == 0x22222222u);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x6cu / 4u] == 0x22222222u);
    TEST_ASSERT(g4menu_cloned_desc_liro[0x70u / 4u] == orig_desc[0x70u / 4u]);
    TEST_ASSERT(g4menu_cloned_opts_liro[0][0] == G4MENU_OPT_LIRO_ON && g4menu_cloned_opts_liro[0][1] == G4MENU_STRID_OPT_ON);
    TEST_ASSERT(g4menu_cloned_opts_liro[1][0] == G4MENU_OPT_LIRO_OFF && g4menu_cloned_opts_liro[1][1] == G4MENU_STRID_OPT_OFF);
    TEST_ASSERT(g4menu_cloned_opts_liro[0][0x5cu / 4u] == 0x22222222u && g4menu_cloned_opts_liro[1][0x5cu / 4u] == 0x22222222u);
    TEST_ASSERT(g4menu_cloned_opts_liro[0][0x60u / 4u] == 0x22222222u && g4menu_cloned_opts_liro[1][0x60u / 4u] == 0x22222222u);

    /* (c) Cokee ops 回调与 notify_prop 通知验证 */
    s_mock_cokee_liro_en = 1;
    s_mock_cokee_hiplus_en = 0;
    s_mock_cokee_notify_calls = 0u;
    s_mock_cokee_last_nid = 0u;
    const g4menu_cokee_ops_t cops = {
        mock_cokee_get_liro, mock_cokee_set_liro,
        mock_cokee_get_hiplus, mock_cokee_set_hiplus, mock_cokee_notify,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
    g4menu_set_cokee_ops(&cops);
    g4menu_cokee_noop_seq();
    TEST_ASSERT(g4menu_cokee_always_visible() == 0u);
    TEST_ASSERT(g4menu_cokee_liro_get() == G4MENU_OPT_LIRO_ON);
    g4menu_cokee_liro_set(G4MENU_OPT_LIRO_OFF);
    TEST_ASSERT(s_mock_cokee_liro_en == 0 && g4menu_cokee_liro_get() == G4MENU_OPT_LIRO_OFF);
    TEST_ASSERT(s_mock_cokee_notify_calls == 1u && s_mock_cokee_last_nid == G4MENU_NID_LIRO);

    TEST_ASSERT(g4menu_cokee_hiplus_get() == G4MENU_OPT_HIPLUS_OFF);
    g4menu_cokee_hiplus_set(G4MENU_OPT_HIPLUS_ON);
    TEST_ASSERT(s_mock_cokee_hiplus_en == 1 && g4menu_cokee_hiplus_get() == G4MENU_OPT_HIPLUS_ON);
    TEST_ASSERT(s_mock_cokee_notify_calls == 2u && s_mock_cokee_last_nid == G4MENU_NID_HIPLUS);

    /* (d) internal astra.ini 原子持久更新与重载 */
    const char *ini_p = "/tmp/test_cokee_stage3.ini";
    (void)unlink(ini_p);
    g4astra_cfg_set_internal_path(ini_p);
    TEST_ASSERT(g4astra_cfg_persist_key_to_internal("creative_look_liro", 0) == 0);
    TEST_ASSERT(g4astra_cfg_persist_key_to_internal("cont_hi_plus", 1) == 0);
    TEST_ASSERT(g4astra_cfg_persist_key_to_internal("creative_look_liro", 1) == 0);
    g4astra_cfg_t loaded;
    g4astra_cfg_set_defaults(&loaded);
    TEST_ASSERT(g4astra_cfg_load_file(&loaded, ini_p) == 0);
    TEST_ASSERT(loaded.creative_look_liro == 1 && loaded.cont_hi_plus == 1);
    (void)unlink(ini_p);

    /* (e) g4isp_prepare_liro_runtime_toggle 在无 /dev/mem 环境下也能安全退化到 PP 通道 */
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));
    g4isp_set_active_g5_look(G4ISP_G5_WIRE_FL);
    uint8_t out_cm = 0xffu;
    int clr_pp = -1;
    TEST_ASSERT(g4isp_prepare_liro_runtime_toggle(0, &out_cm, &clr_pp) == 1);
    TEST_ASSERT(clr_pp == 0 && out_cm == G4ISP_G4_COLOR_DEEP);
    g4menu_reset_state_for_test();
}

/* 58. Creators' App USB PTP/MTP 机型上报伪装 ("ZV-E10" -> "ZV-1M2") 与 lazy dlopen 挂钩校验 */
static struct {
    uintptr_t mod_base;
    uintptr_t got_off;
    void     *new_fn;
} g_mock_ptp_got_recs[16];
static size_t      g_mock_ptp_got_cnt = 0u;
static int         g_mock_ptp_put_calls = 0;
static char        g_mock_ptp_put_last[32];
static int         g_mock_mrpw_calls = 0;
static int         g_mock_mtp_rb_calls = 0;
static int         g_mock_ptpctrl_br_calls = 0;
static int         g_mock_ptpctrl_ret_zve10 = 1;

static void mock_ptp_record_got_hook(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label)
{
    (void)label;
    if (g_mock_ptp_got_cnt < 16u) {
        g_mock_ptp_got_recs[g_mock_ptp_got_cnt].mod_base = mod_base;
        g_mock_ptp_got_recs[g_mock_ptp_got_cnt].got_off  = got_off;
        g_mock_ptp_got_recs[g_mock_ptp_got_cnt].new_fn   = new_fn;
        g_mock_ptp_got_cnt++;
    }
}

static uint8_t *mock_orig_ptp_put_str(uint8_t *dst, const char *src)
{
    g_mock_ptp_put_calls++;
    snprintf(g_mock_ptp_put_last, sizeof(g_mock_ptp_put_last), "%s", src ? src : "(null)");
    return dst + (src ? (strlen(src) + 1u) * 2u : 0u);
}

static int mock_orig_mrpw_read_backup(unsigned long id, void *buf, int max_len)
{
    g_mock_mrpw_calls++;
    if (id == 0x00112233ul && buf != NULL && max_len >= 5) {
        memcpy(buf, "ORIG", 5u);
        return 0;
    }
    return -1;
}

static int mock_orig_mtp_read_backup(unsigned long id, void *buf, int max_len)
{
    g_mock_mtp_rb_calls++;
    if (id == 0x00445566ul && buf != NULL && max_len >= 4) {
        memcpy(buf, "MTP", 4u);
        return 0;
    }
    return -1;
}

static int mock_orig_ptpctrl_backup_read(unsigned long id, void *buf)
{
    g_mock_ptpctrl_br_calls++;
    if (id == (unsigned long)G4USB_BKID_MODEL_NAME && buf != NULL) {
        memcpy(buf, g_mock_ptpctrl_ret_zve10 ? "ZV-E10" : "ILCE-7M4",
               g_mock_ptpctrl_ret_zve10 ? 7u : 9u);
        return 0;
    }
    if (id == 0x00001234ul && buf != NULL) {
        memcpy(buf, "OTHER", 6u);
        return 0;
    }
    return -1;
}

static int mock_orig_ptpctrl_backup_read_short4(unsigned long id, void *buf)
{
    (void)id;
    if (buf != NULL) {
        memcpy(buf, "ZV-E", 4u);
    }
    return 4;
}

static void test_usb_ptp_model_spoof_zv1m2(void)
{
    /* (a) usb_spoof_zv1m2 配置默认=1 及 INI 解析切换 */
    g4astra_cfg_t cfg;
    g4astra_cfg_set_defaults(&cfg);
    TEST_ASSERT(cfg.usb_spoof_zv1m2 == 1);
    const char *ini_txt = "[astra]\nusb_spoof_zv1m2=0\n";
    g4astra_cfg_parse_buf(&cfg, ini_txt, strlen(ini_txt));
    TEST_ASSERT(cfg.usb_spoof_zv1m2 == 0);
    g4astra_cfg_parse_buf(&cfg, "usb_spoof_zv1m2=1\n", 18u);
    TEST_ASSERT(cfg.usb_spoof_zv1m2 == 1);

    /* (b) 全部 6 个已核实 GOT 偏移挂载及幂等性 */
    g4usb_reset_ptp_spoof_for_test();
    g_mock_ptp_got_cnt = 0u;
    g4usb_ptp_got_hook_cb = mock_ptp_record_got_hook;
    g4usb_orig_ptp_put_str = mock_orig_ptp_put_str;
    g4usb_orig_mrpw_read_backup = mock_orig_mrpw_read_backup;
    g4usb_orig_mtp_read_backup = mock_orig_mtp_read_backup;
    g4usb_orig_ptpctrl_backup_read = mock_orig_ptpctrl_backup_read;

    g4usb_install_ondemand_dlopen_hook((uintptr_t)0x11110000u);
    g4usb_install_ondemand_dlopen_hook((uintptr_t)0x11110000u);
    g4usb_ptp_install_for_bases((uintptr_t)0x22220000u, (uintptr_t)0x33330000u, (uintptr_t)0x44440000u);
    g4usb_ptp_install_for_bases((uintptr_t)0x22220000u, (uintptr_t)0x33330000u, (uintptr_t)0x44440000u);
    TEST_ASSERT(g_mock_ptp_got_cnt == 6u);
    TEST_ASSERT(g_mock_ptp_got_recs[0].got_off == G4USB_ONDEMAND_GOT_DLOPEN);
    TEST_ASSERT(g_mock_ptp_got_recs[1].got_off == G4USB_REMOTE_GOT_PTP_PUT_STR);
    TEST_ASSERT(g_mock_ptp_got_recs[2].got_off == G4USB_REMOTE_GOT_MRPW_READ_BACKUP);
    TEST_ASSERT(g_mock_ptp_got_recs[3].got_off == G4USB_MTP_GOT_PTP_PUT_STR);
    TEST_ASSERT(g_mock_ptp_got_recs[4].got_off == G4USB_MTP_GOT_READ_BACKUP);
    TEST_ASSERT(g_mock_ptp_got_recs[5].got_off == G4USB_PTPCTRL_GOT_BACKUP_READ);

    /* (c) ptp_put_str: 仅当开启且入参为 "ZV-E10" 时替换为 "ZV-1M2" */
    uint8_t dummy_dst[64];
    g_mock_ptp_put_calls = 0;
    memset(g_mock_ptp_put_last, 0, sizeof(g_mock_ptp_put_last));
    g4usb_set_usb_spoof_zv1m2(1);
    uint8_t *endp = g4usb_hook_ptp_put_str(dummy_dst, "ZV-E10");
    TEST_ASSERT(endp == dummy_dst + 14u);
    TEST_ASSERT(g_mock_ptp_put_calls == 1 && strcmp(g_mock_ptp_put_last, "ZV-1M2") == 0);
    (void)g4usb_hook_ptp_put_str(dummy_dst, "Sony Corporation");
    TEST_ASSERT(g_mock_ptp_put_calls == 2 && strcmp(g_mock_ptp_put_last, "Sony Corporation") == 0);
    g4usb_set_usb_spoof_zv1m2(0);
    (void)g4usb_hook_ptp_put_str(dummy_dst, "ZV-E10");
    TEST_ASSERT(g_mock_ptp_put_calls == 3 && strcmp(g_mock_ptp_put_last, "ZV-E10") == 0);

    /* (d) MrpwDeviceManager::ReadBackup 与 mtp::read_backup 精准过滤 0x003e0005 */
    char mbuf[32];
    g_mock_mrpw_calls = g_mock_mtp_rb_calls = 0;
    g4usb_set_usb_spoof_zv1m2(1);
    memset(mbuf, 0, sizeof(mbuf));
    TEST_ASSERT(g4usb_hook_mrpw_read_backup(G4USB_BKID_MODEL_NAME, mbuf, 32) == 0);
    TEST_ASSERT(strcmp(mbuf, "ZV-1M2") == 0 && g_mock_mrpw_calls == 0);
    memset(mbuf, 0, sizeof(mbuf));
    TEST_ASSERT(g4usb_hook_mrpw_read_backup(0x00112233ul, mbuf, 32) == 0);
    TEST_ASSERT(strcmp(mbuf, "ORIG") == 0 && g_mock_mrpw_calls == 1);
    TEST_ASSERT(g4usb_hook_mrpw_read_backup(G4USB_BKID_MODEL_NAME, mbuf, 4) == -1 && g_mock_mrpw_calls == 2);

    memset(mbuf, 0, sizeof(mbuf));
    TEST_ASSERT(g4usb_hook_mtp_read_backup(G4USB_BKID_MODEL_NAME, mbuf, 32) == 0);
    TEST_ASSERT(strcmp(mbuf, "ZV-1M2") == 0 && g_mock_mtp_rb_calls == 0);
    memset(mbuf, 0, sizeof(mbuf));
    TEST_ASSERT(g4usb_hook_mtp_read_backup(0x00445566ul, mbuf, 32) == 0);
    TEST_ASSERT(strcmp(mbuf, "MTP") == 0 && g_mock_mtp_rb_calls == 1);

    /* (e) PtpControl::Backup_read 后置覆写与开关关闭透传 */
    g_mock_ptpctrl_br_calls = 0;
    g_mock_ptpctrl_ret_zve10 = 1;
    memset(mbuf, 0, sizeof(mbuf));
    TEST_ASSERT(g4usb_hook_ptpctrl_backup_read(G4USB_BKID_MODEL_NAME, mbuf) == 0);
    TEST_ASSERT(strcmp(mbuf, "ZV-1M2") == 0 && g_mock_ptpctrl_br_calls == 1);

    g_mock_ptpctrl_ret_zve10 = 0;
    memset(mbuf, 0, sizeof(mbuf));
    TEST_ASSERT(g4usb_hook_ptpctrl_backup_read(G4USB_BKID_MODEL_NAME, mbuf) == 0);
    TEST_ASSERT(strcmp(mbuf, "ILCE-7M4") == 0 && g_mock_ptpctrl_br_calls == 2);

    g4usb_set_usb_spoof_zv1m2(0);
    g_mock_ptpctrl_ret_zve10 = 1;
    memset(mbuf, 0, sizeof(mbuf));
    TEST_ASSERT(g4usb_hook_ptpctrl_backup_read(G4USB_BKID_MODEL_NAME, mbuf) == 0);
    TEST_ASSERT(strcmp(mbuf, "ZV-E10") == 0 && g_mock_ptpctrl_br_calls == 3);
    g4usb_reset_ptp_spoof_for_test();
}

/* 59. Creators' App BLE 0x012D 广播伪装 (mModelCode -> "U0", Tag 2 |= 0xC0, SetPairingEnable) */
static int     g_mock_ble_adv_calls = 0;
static uint8_t g_mock_ble_adv_buf[32];
static uint8_t g_mock_ble_adv_len = 0u;
static bool    g_mock_ble_adv_scan_rsp = false;
static int     g_mock_ble_adv_ret_val = 0;
static int     g_mock_ble_pair_calls = 0;
static bool    g_mock_ble_pair_last = false;

static int mock_orig_ble_set_adv_data(void *this_ptr, uint8_t *data, uint8_t len, bool is_scan_rsp)
{
    (void)this_ptr;
    g_mock_ble_adv_calls++;
    memset(g_mock_ble_adv_buf, 0, sizeof(g_mock_ble_adv_buf));
    if (data != NULL && len > 0u) {
        size_t cp = (len <= 32u) ? (size_t)len : 32u;
        memcpy(g_mock_ble_adv_buf, data, cp);
    }
    g_mock_ble_adv_len = len;
    g_mock_ble_adv_scan_rsp = is_scan_rsp;
    return g_mock_ble_adv_ret_val;
}

static void mock_ble_set_pairing_enable(void *this_ptr, bool enable)
{
    (void)this_ptr;
    g_mock_ble_pair_calls++;
    g_mock_ble_pair_last = enable;
}

static int     g_mock_bsa_cfg_calls = 0;
static uint8_t g_mock_bsa_cfg_last[G4USB_BSA_CFG_STRUCT_SZ];
static int     g_mock_bsa_cfg_ret = 0;

static int mock_orig_bsa_dm_set_config(void *p_config)
{
    g_mock_bsa_cfg_calls++;
    memset(g_mock_bsa_cfg_last, 0, sizeof(g_mock_bsa_cfg_last));
    if (p_config != NULL) {
        memcpy(g_mock_bsa_cfg_last, p_config, G4USB_BSA_CFG_STRUCT_SZ);
    }
    return g_mock_bsa_cfg_ret;
}

static int     g_mock_ble_se_reg_calls = 0;
static g4usb_ble_se_cback_fn_t g_mock_ble_se_reg_seen_cb = NULL;
static int     g_mock_ble_se_evt_calls = 0;
static int     g_mock_ble_se_evt_last = -1;
static int     g_mock_ble_se_rsp_calls = 0;

static void mock_orig_ble_se_cback(int event, void *p_data)
{
    (void)p_data;
    g_mock_ble_se_evt_calls++;
    g_mock_ble_se_evt_last = event;
}

static int mock_orig_ble_se_app_reg(void *p_req)
{
    g_mock_ble_se_reg_calls++;
    if (p_req != NULL) {
        memcpy(&g_mock_ble_se_reg_seen_cb, (const uint8_t *)p_req + G4USB_BSA_SE_REG_OFF_CBACK,
               sizeof(g_mock_ble_se_reg_seen_cb));
    }
    return 0;
}

static int mock_orig_ble_se_send_rsp(void *p_req)
{
    (void)p_req;
    g_mock_ble_se_rsp_calls++;
    return 0;
}

static void test_ble_adv_spoof_u0(void)
{
    /* (a) ble_spoof_u0 默认=1, bt_debug 默认=0 及 INI 解析切换 */
    g4astra_cfg_t cfg;
    g4astra_cfg_set_defaults(&cfg);
    TEST_ASSERT(cfg.ble_spoof_u0 == 1);
    TEST_ASSERT(cfg.bt_debug == 0);
    g4astra_cfg_parse_buf(&cfg, "[astra]\nble_spoof_u0=0\nbt_debug=1\n", 34u);
    TEST_ASSERT(cfg.ble_spoof_u0 == 0);
    TEST_ASSERT(cfg.bt_debug == 1);
    g4astra_cfg_parse_buf(&cfg, "ble_spoof_u0=1\nbt_debug=0\n", 26u);
    TEST_ASSERT(cfg.ble_spoof_u0 == 1);
    TEST_ASSERT(cfg.bt_debug == 0);

    /* (b) GOT[0x00042394] 安装与幂等性 */
    g4usb_reset_ptp_spoof_for_test();
    g_mock_ptp_got_cnt = 0u;
    g4usb_ptp_got_hook_cb = mock_ptp_record_got_hook;
    g4usb_orig_ble_set_adv_data = mock_orig_ble_set_adv_data;
    g4usb_ble_set_pairing_enable = mock_ble_set_pairing_enable;

    g4usb_ble_install_for_base((uintptr_t)0x66000000u);
    g4usb_ble_install_for_base((uintptr_t)0x66000000u);
    TEST_ASSERT(g_mock_ptp_got_cnt == 1u);
    TEST_ASSERT(g_mock_ptp_got_recs[0].mod_base == (uintptr_t)0x66000000u);
    TEST_ASSERT(g_mock_ptp_got_recs[0].got_off == G4USB_BLE_GOT_SET_ADV_DATA);

    /* (c) 22B 含 Tag 2 广播包 -> buf[6..7]="U0", 仅置 PairingSupported(0x80) 保留原生 PairingEnabled(0x40), 不强开 SetPairingEnable */
    uint8_t fake_this[16];
    memset(fake_this, 0, sizeof(fake_this));
    uint8_t pkt22[22] = {
        0x2du, 0x01u, 0x03u, 0x00u, 0x64u, 0x00u, 'T', '2',
        0x21u, 0x10u, 0x00u, 0x22u, 0x00u, 0x00u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    g_mock_ble_adv_calls = 0;
    g_mock_ble_pair_calls = 0;
    g_mock_ble_pair_last = false;
    g4usb_set_ble_spoof_u0(1);
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt22, 22u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_calls == 1);
    TEST_ASSERT(g_mock_ble_adv_len == 22u && g_mock_ble_adv_scan_rsp == false);
    TEST_ASSERT(g_mock_ble_adv_buf[6] == 'U' && g_mock_ble_adv_buf[7] == '0');
    TEST_ASSERT(g_mock_ble_adv_buf[11] == 0x22u && g_mock_ble_adv_buf[12] == 0x80u);
    TEST_ASSERT(pkt22[6] == 'T' && pkt22[7] == '2' && pkt22[12] == 0x00u);
    TEST_ASSERT(g_mock_ble_pair_calls == 0);

    /* (d) 原 Tag 2 各种 PairingEnabled(0x40) 组合均原样保留 */
    uint8_t pkt_paired[22] = {
        0x2du, 0x01u, 0x03u, 0x00u, 0x64u, 0x00u, 'T', '2',
        0x21u, 0x10u, 0x00u, 0x22u, 0x45u, 0x00u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt_paired, 22u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_calls == 2);
    TEST_ASSERT(g_mock_ble_adv_buf[12] == 0xC5u);
    TEST_ASSERT(g_mock_ble_pair_calls == 0);

    pkt_paired[12] = 0xabu;
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt_paired, 22u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_buf[12] == 0xabu);
    pkt_paired[12] = 0xebu;
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt_paired, 22u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_buf[12] == 0xebu);
    TEST_ASSERT(g_mock_ble_pair_calls == 0);

    /* (e) 11B 紧凑 Sony 广播（无 Tag 2）-> 末尾追加 0x22,0x80,0x00 并将 len 扩展至 14 */
    uint8_t pkt11[11] = {
        0x2du, 0x01u, 0x03u, 0x00u, 0x64u, 0x00u, 'K', '1',
        0x21u, 0x01u, 0x00u
    };
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt11, 11u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_calls == 5);
    TEST_ASSERT(g_mock_ble_adv_len == 14u);
    TEST_ASSERT(g_mock_ble_adv_buf[6] == 'U' && g_mock_ble_adv_buf[7] == '0');
    TEST_ASSERT(g_mock_ble_adv_buf[11] == 0x22u && g_mock_ble_adv_buf[12] == 0x80u && g_mock_ble_adv_buf[13] == 0x00u);
    TEST_ASSERT(g_mock_ble_pair_calls == 0);

    /* (f) 22B 零填充无 Tag 2 广播 -> 在 buf[11..13] 补写 0x22,0x80,0x00 并保持 len == 22 */
    uint8_t pkt22_notag2[22] = {
        0x2du, 0x01u, 0x03u, 0x00u, 0x64u, 0x00u, 'K', '1',
        0x21u, 0x01u, 0x00u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt22_notag2, 22u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_len == 22u);
    TEST_ASSERT(g_mock_ble_adv_buf[11] == 0x22u && g_mock_ble_adv_buf[12] == 0x80u);
    TEST_ASSERT(g_mock_ble_pair_calls == 0);

    /* (g) ScanRsp "ZV-E10" -> "ZV-1M2" 伪装；自定义名称/非 Sony/ble_spoof_u0=0 原样透传 */
    uint8_t scan_zve10[31];
    memset(scan_zve10, 0, sizeof(scan_zve10));
    memcpy(scan_zve10, "ZV-E10", 6u);
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, scan_zve10, 31u, true) == 0);
    TEST_ASSERT(g_mock_ble_adv_scan_rsp == true && memcmp(g_mock_ble_adv_buf, "ZV-1M2", 6u) == 0);
    TEST_ASSERT(g_mock_ble_adv_buf[6] == 0u && memcmp(scan_zve10, "ZV-E10", 6u) == 0);

    uint8_t scan_custom[31];
    memset(scan_custom, 0, sizeof(scan_custom));
    memcpy(scan_custom, "MyCam", 5u);
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, scan_custom, 31u, true) == 0);
    TEST_ASSERT(memcmp(g_mock_ble_adv_buf, "MyCam", 5u) == 0);

    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt22, 22u, true) == 0);
    TEST_ASSERT(g_mock_ble_adv_scan_rsp == true && g_mock_ble_adv_buf[6] == 'T' && g_mock_ble_pair_calls == 0);

    uint8_t non_sony[10] = { 0x4cu, 0x00u, 0x02u, 0x15u, 1u, 2u, 3u, 4u, 5u, 6u };
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, non_sony, 10u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_buf[0] == 0x4cu && g_mock_ble_adv_buf[6] == 3u && g_mock_ble_pair_calls == 0);

    g4usb_set_ble_spoof_u0(0);
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt22, 22u, false) == 0);
    TEST_ASSERT(g_mock_ble_adv_buf[6] == 'T' && g_mock_ble_adv_buf[7] == '2' && g_mock_ble_adv_buf[12] == 0x00u);
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, scan_zve10, 31u, true) == 0);
    TEST_ASSERT(memcmp(g_mock_ble_adv_buf, "ZV-E10", 6u) == 0);
    TEST_ASSERT(g_mock_ble_pair_calls == 0);

    /* (h) 非零底层返回码原样透传 (spoof 与 passthrough 两条路径) */
    g4usb_set_ble_spoof_u0(1);
    g_mock_ble_adv_ret_val = -5;
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt22, 22u, false) == -5);
    g4usb_set_ble_spoof_u0(0);
    TEST_ASSERT(g4usb_hook_ble_set_adv_data(fake_this, pkt22, 22u, false) == -5);
    g_mock_ble_adv_ret_val = 0;

    /* (i) 早拦截兜底：libInfraBluetoothCore.so GOT[0x00030898] (BSA_DmSetConfig) 安装与 0x2d0 结构体改写 */
    g_mock_ptp_got_cnt = 0u;
    g4usb_orig_bsa_dm_set_config = mock_orig_bsa_dm_set_config;
    g4usb_ble_btcore_install_for_base((uintptr_t)0x67000000u);
    g4usb_ble_btcore_install_for_base((uintptr_t)0x67000000u);
    TEST_ASSERT(g_mock_ptp_got_cnt == 1u);
    TEST_ASSERT(g_mock_ptp_got_recs[0].mod_base == (uintptr_t)0x67000000u);
    TEST_ASSERT(g_mock_ptp_got_recs[0].got_off == G4USB_BTCORE_GOT_BSA_DM_SET_CONFIG);

    uint8_t bsa_cfg[G4USB_BSA_CFG_STRUCT_SZ];
    memset(bsa_cfg, 0, sizeof(bsa_cfg));
    uint32_t adv_mask = 0x00008000u;
    memcpy(bsa_cfg + G4USB_BSA_CFG_OFF_MASK, &adv_mask, sizeof(adv_mask));
    bsa_cfg[G4USB_BSA_CFG_OFF_ADV_LEN] = 22u;
    bsa_cfg[G4USB_BSA_CFG_OFF_IS_SCAN_RSP] = 0u;
    memcpy(bsa_cfg + G4USB_BSA_CFG_OFF_ADV_VAL, pkt22, 22u);

    g_mock_bsa_cfg_calls = 0;
    g_mock_bsa_cfg_ret = 0;
    g4usb_set_ble_spoof_u0(1);
    TEST_ASSERT(g4usb_hook_ble_bsa_set_config(bsa_cfg) == 0);
    TEST_ASSERT(g_mock_bsa_cfg_calls == 1);
    TEST_ASSERT(g_mock_bsa_cfg_last[G4USB_BSA_CFG_OFF_ADV_LEN] == 22u);
    TEST_ASSERT(g_mock_bsa_cfg_last[G4USB_BSA_CFG_OFF_ADV_VAL + 6u] == 'U');
    TEST_ASSERT(g_mock_bsa_cfg_last[G4USB_BSA_CFG_OFF_ADV_VAL + 7u] == '0');
    TEST_ASSERT(g_mock_bsa_cfg_last[G4USB_BSA_CFG_OFF_ADV_VAL + 12u] == 0x80u);
    TEST_ASSERT(bsa_cfg[G4USB_BSA_CFG_OFF_ADV_VAL + 6u] == 'T');

    /* BSA_DmSetConfig ScanRsp name "ZV-E10" -> "ZV-1M2", 自定义名透传 */
    uint32_t scan_mask = 0x00008004u;
    memcpy(bsa_cfg + G4USB_BSA_CFG_OFF_MASK, &scan_mask, sizeof(scan_mask));
    bsa_cfg[G4USB_BSA_CFG_OFF_IS_SCAN_RSP] = 1u;
    memcpy(bsa_cfg + G4USB_BSA_CFG_OFF_NAME, "ZV-E10", 7u);
    TEST_ASSERT(g4usb_hook_ble_bsa_set_config(bsa_cfg) == 0);
    TEST_ASSERT(memcmp(g_mock_bsa_cfg_last + G4USB_BSA_CFG_OFF_NAME, "ZV-1M2", 7u) == 0);
    TEST_ASSERT(memcmp(bsa_cfg + G4USB_BSA_CFG_OFF_NAME, "ZV-E10", 7u) == 0);
    memcpy(bsa_cfg + G4USB_BSA_CFG_OFF_NAME, "MyCam", 6u);
    TEST_ASSERT(g4usb_hook_ble_bsa_set_config(bsa_cfg) == 0);
    TEST_ASSERT(memcmp(g_mock_bsa_cfg_last + G4USB_BSA_CFG_OFF_NAME, "MyCam", 6u) == 0);

    memcpy(bsa_cfg + G4USB_BSA_CFG_OFF_MASK, &adv_mask, sizeof(adv_mask));
    bsa_cfg[G4USB_BSA_CFG_OFF_IS_SCAN_RSP] = 1u;
    TEST_ASSERT(g4usb_hook_ble_bsa_set_config(bsa_cfg) == 0);
    TEST_ASSERT(g_mock_bsa_cfg_last[G4USB_BSA_CFG_OFF_ADV_VAL + 6u] == 'T');
    bsa_cfg[G4USB_BSA_CFG_OFF_IS_SCAN_RSP] = 0u;
    g4usb_set_ble_spoof_u0(0);
    TEST_ASSERT(g4usb_hook_ble_bsa_set_config(bsa_cfg) == 0);
    TEST_ASSERT(g_mock_bsa_cfg_last[G4USB_BSA_CFG_OFF_ADV_VAL + 6u] == 'T');

    /* (j) GATT Server 注册回调包装、恢复与事件/响应追踪 */
    g4usb_orig_ble_se_app_reg = mock_orig_ble_se_app_reg;
    g4usb_orig_ble_se_send_rsp = mock_orig_ble_se_send_rsp;
    g_mock_ble_se_reg_calls = 0;
    g_mock_ble_se_reg_seen_cb = NULL;
    g_mock_ble_se_evt_calls = 0;
    g_mock_ble_se_evt_last = -1;
    g_mock_ble_se_rsp_calls = 0;

    uint8_t se_reg_req[0x20];
    memset(se_reg_req, 0, sizeof(se_reg_req));
    g4usb_ble_se_cback_fn_t orig_cb = mock_orig_ble_se_cback;
    memcpy(se_reg_req + G4USB_BSA_SE_REG_OFF_CBACK, &orig_cb, sizeof(orig_cb));
    TEST_ASSERT(g4usb_hook_ble_se_app_reg(se_reg_req) == 0);
    TEST_ASSERT(g_mock_ble_se_reg_calls == 1);
    TEST_ASSERT(g_mock_ble_se_reg_seen_cb == g4usb_hook_ble_se_cback);
    g4usb_ble_se_cback_fn_t restored_cb = NULL;
    memcpy(&restored_cb, se_reg_req + G4USB_BSA_SE_REG_OFF_CBACK, sizeof(restored_cb));
    TEST_ASSERT(restored_cb == mock_orig_ble_se_cback);

    uint32_t evt_payload[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
    g4usb_hook_ble_se_cback(7, evt_payload);
    TEST_ASSERT(g_mock_ble_se_evt_calls == 1 && g_mock_ble_se_evt_last == 7);
    TEST_ASSERT(g4usb_hook_ble_se_send_rsp(evt_payload) == 0);
    TEST_ASSERT(g_mock_ble_se_rsp_calls == 1);
    g4usb_reset_ptp_spoof_for_test();
}

/* 60. FL2/FL3 创意外观扩展：set_color_mode_i、0x4039/0x4074 清洗、LIRO 12槽、g4menu 扩表、BKID 默认值 */
static uint32_t g_mock_scm_orig_calls = 0u;
static uint32_t g_mock_scm_last_style = 0u;
static uint32_t g_mock_scm_last_look  = 0u;

static void mock_orig_set_color_mode_i(uint32_t style_plus, uint32_t look_opt, uint8_t *out_msg)
{
    g_mock_scm_orig_calls++;
    g_mock_scm_last_style = style_plus;
    g_mock_scm_last_look  = look_opt;
    if (out_msg != NULL) {
        *out_msg = (style_plus == 0x10u) ? 0xffu : (uint8_t)(look_opt & 0xffu);
    }
}

static int mock_g4_nread_miss(uint32_t id, void *buf, uint32_t size)
{
    (void)id; (void)buf; (void)size;
    return -1;
}

static void test_creative_look_fl2_fl3_expansion(void)
{
    /* (a) set_color_mode_i 仅放行 look=10->0x13 (FL2) 和 look=11->0x14 (FL3) */
    g_orig_g4isp_set_color_mode_i = mock_orig_set_color_mode_i;
    g_mock_scm_orig_calls = 0u;
    uint8_t out_cm = 0u;
    g4isp_hook_set_color_mode_i(14u, 10u, &out_cm);
    TEST_ASSERT(out_cm == (uint8_t)G4ISP_G5_WIRE_FL2 && g_mock_scm_orig_calls == 0u);
    g4isp_hook_set_color_mode_i(15u, 11u, &out_cm);
    TEST_ASSERT(out_cm == (uint8_t)G4ISP_G5_WIRE_FL3 && g_mock_scm_orig_calls == 0u);
    g4isp_hook_set_color_mode_i(0x10u, 10u, &out_cm);
    TEST_ASSERT(out_cm == 0xffu && g_mock_scm_orig_calls == 1u);
    g4isp_hook_set_color_mode_i(5u, 5u, &out_cm);
    TEST_ASSERT(out_cm == 5u && g_mock_scm_orig_calls == 2u);
    g_orig_g4isp_set_color_mode_i = NULL;

    /* (b) Gen4 安全洗码 + PP 兜底配方绝不让 0x13/0x14 原始泄漏 */
    uint8_t w = (uint8_t)G4ISP_G5_WIRE_FL2;
    TEST_ASSERT(g4isp_normalize_color_mode_wire(&w) == 1 && w == (uint8_t)G4ISP_G4_COLOR_DEEP);
    w = (uint8_t)G4ISP_G5_WIRE_FL3;
    TEST_ASSERT(g4isp_normalize_color_mode_wire(&w) == 1 && w == (uint8_t)G4ISP_G4_COLOR_DEEP);
    uint8_t pp[G4ISP_PP_MSG_SIZE];
    memset(pp, 0, sizeof(pp));
    uint8_t seq[4] = { 1u, 2u, 3u, 4u };
    TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_FL2, pp, seq) == 1 && pp[0x35u] == 1u);
    memset(pp, 0, sizeof(pp));
    TEST_ASSERT(g4isp_synthesize_creative_look_pp_54b((uint8_t)G4ISP_G5_WIRE_FL3, pp, seq) == 1 && pp[0x35u] == 1u);

    /* (c) LIRO 12 槽线码/别名映射 + SD ZVLOOK01 覆写 fl2/fl3 + 0x4074 自动归零 STD(0) */
    g4liro_reset_presets();
    TEST_ASSERT(G4LIRO_PRESET_COUNT == 12u);
    TEST_ASSERT(g4liro_slot_from_g5_wire(0x13u) == 10);
    TEST_ASSERT(g4liro_slot_from_g5_wire(0x14u) == 11);
    TEST_ASSERT(strcmp(g4liro_name_from_g5_wire(0x13u), "FL2") == 0);
    TEST_ASSERT(strcmp(g4liro_name_from_g5_wire(0x14u), "FL3") == 0);
    TEST_ASSERT(g4liro_slot_from_look_id("fl2") == 10 && g4liro_slot_from_look_id("zve10m2-fl2") == 10);
    TEST_ASSERT(g4liro_slot_from_look_id("fl3") == 11 && g4liro_slot_from_look_id("fx2-fl3") == 11);
    for (int sl = 10; sl <= 11; sl++) {
        for (size_t k = 1u; k < 96u; k++) {
            TEST_ASSERT(g_g4liro_presets[sl].ec_sub0_y96[k] >= g_g4liro_presets[sl].ec_sub0_y96[k - 1u]);
            TEST_ASSERT(g_g4liro_presets[sl].ec_sub1_y96[k] >= g_g4liro_presets[sl].ec_sub1_y96[k - 1u]);
        }
        TEST_ASSERT(g_g4liro_presets[sl].ec_sub0_y96[95] <= 65500u);
        TEST_ASSERT(g_g4liro_presets[sl].ec_sub1_y96[95] <= 65500u);
    }

    test_liro_mock_mem_t *mem = (test_liro_mock_mem_t *)calloc(1u, sizeof(*mem));
    TEST_ASSERT(mem != NULL);
    test_liro_seed_stock_mock(mem);
    g4liro_phys_ops_t ops = { test_liro_phys_read, test_liro_phys_write_verify };
    g4liro_set_phys_ops(&ops, mem);
    memset(&g_g4isp_ctx, 0, sizeof(g_g4isp_ctx));

    uint8_t msg4074[0x720];
    memset(msg4074, 0, sizeof(msg4074));
    msg4074[G4ISP_4074_OFF_COLOR_MODE + 8u] = (uint8_t)G4ISP_G5_WIRE_FL2;
    uint8_t raw_look = 0u;
    int pp_app = 0, liro_act = 0;
    g4isp_apply_creative_look_in_4074_ex(msg4074, sizeof(msg4074), 1, 1, &raw_look, &pp_app, &liro_act);
    TEST_ASSERT(raw_look == 0x13u && liro_act == 1 && pp_app == 0);
    TEST_ASSERT(msg4074[G4ISP_4074_OFF_COLOR_MODE + 8u] == (uint8_t)G4ISP_G4_COLOR_STD);

    msg4074[G4ISP_4074_OFF_COLOR_MODE + 8u] = (uint8_t)G4ISP_G5_WIRE_FL3;
    g4isp_apply_creative_look_in_4074_ex(msg4074, sizeof(msg4074), 1, 1, &raw_look, &pp_app, &liro_act);
    TEST_ASSERT(raw_look == 0x14u && liro_act == 1 && pp_app == 0);
    TEST_ASSERT(msg4074[G4ISP_4074_OFF_COLOR_MODE + 8u] == (uint8_t)G4ISP_G4_COLOR_STD);
    TEST_ASSERT(g4liro_uninstall() == 0);
    g4liro_set_phys_ops(NULL, NULL);
    free(mem);

    /* (d) g4menu FL2/FL3 扩表 GOT 挂载、哨兵串、图标放行与边界放宽指令检查 */
    g4menu_reset_state_for_test();
    g_mock_menu_got_cnt = 0u;
    g4menu_custom_got_hook_cb = mock_menu_record_got_hook;
    TEST_ASSERT(g4menu_install_fl23_look_ui((uintptr_t)0x55000000u) == 3);
    TEST_ASSERT(g_mock_menu_got_cnt == 3u);
    TEST_ASSERT(g_mock_menu_got_recs[0].got_off == G4MENU_APPFW_GOT_LOOK_ORDER);
    TEST_ASSERT(g_mock_menu_got_recs[1].got_off == G4MENU_APPFW_GOT_LOOK_UXC_NAMES);
    TEST_ASSERT(g_mock_menu_got_recs[2].got_off == G4MENU_APPFW_GOT_LOOK_OPT_META);
    TEST_ASSERT(g4menu_fl23_look_order[10] == 10u && g4menu_fl23_look_order[11] == 11u);
    TEST_ASSERT(g4menu_fl23_look_uxc_names[10] == G4MENU_STRID_LOOK_FL2);
    TEST_ASSERT(g4menu_fl23_look_uxc_names[11] == G4MENU_STRID_LOOK_FL3);

    g4menu_orig_text_sprite_set_str_id = mock_orig_set_str_id;
    g4menu_orig_text_sprite_set_str_cstr = mock_orig_set_str_cstr;
    g_mock_set_cstr_calls = 0;
    void *spr = (void *)(uintptr_t)0x7777u;
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, G4MENU_STRID_LOOK_FL2, 0u, 0u) == 0x303u);
    TEST_ASSERT(g_mock_set_cstr_calls == 1 && strcmp(g_mock_set_cstr_last, "FL2") == 0);
    TEST_ASSERT(g4menu_wrap_text_sprite_set_string_id(spr, G4MENU_STRID_LOOK_FL3, 0u, 0u) == 0x303u);
    TEST_ASSERT(g_mock_set_cstr_calls == 2 && strcmp(g_mock_set_cstr_last, "FL3") == 0);

    TEST_ASSERT(g4menu_hook_look_widget_id(NULL, 0u) == 0x000006a3u);
    TEST_ASSERT(g4menu_hook_look_widget_id(NULL, 9u) == 0x000006acu);
    TEST_ASSERT(g4menu_hook_look_widget_id(NULL, 10u) == G4MENU_LOOK_WIDGET_ID_FL);
    TEST_ASSERT(g4menu_hook_look_widget_id(NULL, 11u) == G4MENU_LOOK_WIDGET_ID_FL);
    TEST_ASSERT(g4menu_hook_look_widget_id(NULL, 12u) == 0x000023a7u);

    uint16_t ins_cmp10 = 0x2c0au, ins_cmp9 = 0x2c09u, ins_mov9 = 0x2409u;
    TEST_ASSERT(g4menu_patch_fl23_bounds_checked(&ins_cmp10, &ins_cmp9, &ins_mov9, 0) == 0);
    TEST_ASSERT(ins_cmp10 == 0x2c0cu && ins_cmp9 == 0x2c0bu && ins_mov9 == 0x240bu);
    TEST_ASSERT(g4menu_patch_fl23_bounds_checked(&ins_cmp10, &ins_cmp9, &ins_mov9, 0) == -2);

    /* (e) Backup 虚拟默认预绑定 Custom Look 5 (14->FL2=10) / 6 (15->FL3=11) 及用户 KV 覆写优先 */
    g4backup_reset_all_state_for_test();
    g4backup_set_cokee_mymenu_default(1);
    g4backup_orig_nread = mock_g4_nread_miss;
    g4backup_orig_read = mock_g4_bk_read;
    uint8_t v_opt14 = 0xffu, v_opt15 = 0xffu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_CREATIVE_LOOK_OPT_14, &v_opt14, 1u) == 1 && v_opt14 == 10u);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_14, &v_opt14, 1u) == 1 && v_opt14 == 10u);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_CREATIVE_LOOK_OPT_MOVIE_15, &v_opt15, 1u) == 1 && v_opt15 == 11u);
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_CREATIVE_LOOK_OPT_15, &v_opt15, 1u) == 1 && v_opt15 == 11u);
    uint8_t u_val = 5u;
    TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_CREATIVE_LOOK_OPT_14, &u_val) == 0);
    v_opt14 = 0xffu;
    TEST_ASSERT(g4backup_hook_nread(G4BACKUP_BKID_CREATIVE_LOOK_OPT_14, &v_opt14, 1u) == 1 && v_opt14 == 5u);
    g4backup_reset_all_state_for_test();
    g4menu_reset_state_for_test();
    g4liro_reset_presets();
}

/* 61. 双拨轮 (FM 0x0054e194=2 + WHEEL1/2 分离)、ISO 32000 (0x01f4b4bc + NID 0x2040 flag=1 保留) 与 2014/2040 探针 */
static void test_dual_dial_iso32000_and_rx_probe(void)
{
    /* (a) FM 0x0054e194: unlock_emount=1 时常规返回 2，EXPOSURE_MODE_ON 两返回点返回 3；关闭时查原表 */
    const size_t fake_app_sz = 0x07500000u;
    uint8_t *fake_app = (uint8_t *)mmap(NULL, fake_app_sz, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    TEST_ASSERT(fake_app != MAP_FAILED);
    uintptr_t fbase = (uintptr_t)fake_app;
    g4optics_saved_app_base = fbase;

    static const uint32_t k_dial_tbl[11] = { 4u, 1u, 1u, 3u, 1u, 2u, 3u, 1u, 4u, 4u, 1u };
    memcpy(fake_app + G4OPTICS_APPFW_FM_DIAL_TYPE_TBL_OFF, k_dial_tbl, sizeof(k_dial_tbl));
    *(uint32_t *)(fake_app + G4OPTICS_APPFW_MODEL_INDEX_OFF) = 10u; /* ZV-1M2 idx=10 -> 1 */

    g4optics_set_unlock_emount(1);
    TEST_ASSERT(g4optics_resolve_fm_dial_type_for_caller(fbase + 0x011232deu) == 2u);
    TEST_ASSERT(g4optics_resolve_fm_dial_type_for_caller(fbase + G4OPTICS_APPFW_FM_DIAL_EXP_MODE_RET1) == 3u);
    TEST_ASSERT(g4optics_resolve_fm_dial_type_for_caller(fbase + G4OPTICS_APPFW_FM_DIAL_EXP_MODE_RET2) == 3u);

    g4optics_set_unlock_emount(0);
    TEST_ASSERT(g4optics_resolve_fm_dial_type_for_caller(fbase + 0x011232deu) == 1u);
    *(uint32_t *)(fake_app + G4OPTICS_APPFW_MODEL_INDEX_OFF) = 5u;
    TEST_ASSERT(g4optics_resolve_fm_dial_type_for_caller(fbase + 0x011232deu) == 2u);
    g4optics_set_unlock_emount(1);

    /* (b) normal_iso_range_max (0x01f4b4bc) 与 iso_limit_max (0x01f51934): 0x1a 读者重定向到 shadow(0x1e=32000)，写者与更低上限透传 */
    {
        uint32_t ceiling = 26u;
        g4optics_promote_iso_ceiling(&ceiling);
        TEST_ASSERT(ceiling == 30u);
        ceiling = 20u;
        g4optics_promote_iso_ceiling(&ceiling);
        TEST_ASSERT(ceiling == 20u);
        uint8_t rows[4 * G4MENU_ISO_OPT_STRIDE] = {0};
        uint32_t id = 0x4dbu, iso50 = 2u;
        uint8_t *row = rows + 2 * G4MENU_ISO_OPT_STRIDE;
        memcpy(row, &id, sizeof(id));
        memcpy(row + G4MENU_ISO_OPT_VAL_OFF, &iso50, sizeof(iso50));
        row[G4MENU_OPT_OFF_MODEL_SLOT0 + 3] = 1;
        TEST_ASSERT(g4menu_sync_iso50_rows(rows, 0x4d9u, 4u, 0) == 1);
        TEST_ASSERT(row[G4MENU_OPT_OFF_MODEL_SLOT2] == 1);
        TEST_ASSERT(g4menu_sync_iso50_rows(rows, 0x4d9u, 16u, 0) == 1);
        TEST_ASSERT(row[G4MENU_OPT_OFF_MODEL_SLOT2] == 0);
    }
    uint32_t real_iso_max = G4OPTICS_ISO_ENUM_12800;
    uint32_t *p_slot = g4optics_resolve_normal_iso_max_slot(&real_iso_max, fbase + 0x01203990u);
    TEST_ASSERT(p_slot == &g4optics_normal_iso_max_shadow && *p_slot == G4OPTICS_ISO_ENUM_32000);
    TEST_ASSERT(g4optics_resolve_normal_iso_max_slot(&real_iso_max, fbase + G4OPTICS_APPFW_NORMAL_ISO_MAX_WRITER_RET) == &real_iso_max);
    real_iso_max = 0x14u;
    TEST_ASSERT(g4optics_resolve_normal_iso_max_slot(&real_iso_max, fbase + 0x01203990u) == &real_iso_max);
    real_iso_max = G4OPTICS_ISO_ENUM_12800;

    uint32_t real_iso_limit = G4OPTICS_ISO_ENUM_12800;
    TEST_ASSERT(g4optics_offer_iso50(4u, 5u) && !g4optics_offer_iso50(16u, 5u));
    TEST_ASSERT(!g4optics_offer_iso50(4u, 7u));
    uint32_t *test_mode = (uint32_t *)(fake_app + 0x0743c498u);
    *test_mode = 16u;
    g4optics_record_limit(0x02cf0b69u, 26u);
    TEST_ASSERT(g4optics_has_user_ceiling(fbase));
    g4optics_record_limit(0x02cf0b69u, 0x29u);
    TEST_ASSERT(!g4optics_has_user_ceiling(fbase));
    g4optics_record_limit(0x02cf0b69u, 26u);
    TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(&real_iso_limit, fbase) == &real_iso_limit);
    *test_mode = 4u;
    TEST_ASSERT(!g4optics_has_user_ceiling(fbase));
    g4optics_record_limit(0x02cf0b61u, 26u);
    TEST_ASSERT(g4optics_has_user_ceiling(fbase));
    g4optics_saved_limit_mask = 0;
    /* Replay the donor getter order, the saved 0x29 ceilings and the eight
     * inhibit flags captured in 5640a93, including an explicit limit. */
    {
        uint32_t *b = (uint32_t *)(fake_app + G4OPTICS_APPFW_STILL_ISO_MAX_BSS_OFF);
        uint8_t *inhibit = fake_app + G4OPTICS_APPFW_ISO_INH_ARR_OFF;
        uint32_t *lim = (uint32_t *)(fake_app + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF);
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_APP_MODE_OFF) = 2u;
        g4optics_record_limit(0x02cf0b61u, 0x29u);
        g4optics_record_limit(0x02cf0b65u, 0x29u);
        g4optics_record_limit(0x02cf0b69u, 0x29u);
        b[0] = b[70] = lim[0] = 30u;
        b[1] = b[71] = 26u;
        b[14] = b[15] = lim[0xa8u / 4u] = 6u;
        b[56] = b[57] = 4u;
        inhibit[2] = inhibit[3] = inhibit[27] = inhibit[30] = inhibit[31] = inhibit[32] = 1u;
        fake_app[0x07435fc5u + 31u] = 1u;
        g4optics_sync_iso_and_qfhd_runtime(fbase, 1);
        TEST_ASSERT(b[70] == 32u && !inhibit[2] && !inhibit[3] && !inhibit[27]);
        TEST_ASSERT(!inhibit[30] && inhibit[31] == 1u && !inhibit[32]);
        TEST_ASSERT(*g4optics_resolve_iso_limit_max_slot(lim, fbase) == 32u && *lim == 30u);
        TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(lim, fbase + G4OPTICS_APPFW_ISO_LIMIT_MAX_WRITER_RET) == lim);
        g4optics_record_limit(0x02cf0b65u, 30u);
        TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(lim, fbase) == lim);
        g4optics_record_limit(0x02cf0b65u, 0x29u);
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_PP_MODE_OFF) = 1u;
        TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(lim, fbase) == lim);
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_PP_MODE_OFF) = 0u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_APP_MODE_OFF) = 3u;
        TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(lim, fbase) == lim);
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_APP_MODE_OFF) = 2u;
        b[14] = b[15] = 6u;
        TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(lim, fbase) == lim);
        TEST_ASSERT(g4optics_sync_iso_bounds_block(b, 0u) && b[14] == 5u && b[15] == 5u);
        b[14] = 6u;
        TEST_ASSERT(!g4optics_sync_iso_bounds_block(b, 0u) && b[14] == 6u);
    }
    uint32_t *p_lslot = g4optics_resolve_iso_limit_max_slot(&real_iso_limit, fbase + 0x0110a1bau);
    TEST_ASSERT(p_lslot == &g4optics_iso_limit_max_shadow && *p_lslot == G4OPTICS_ISO_ENUM_32000);
    TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(&real_iso_limit, fbase + G4OPTICS_APPFW_ISO_LIMIT_MAX_WRITER_RET) == &real_iso_limit);
    g4optics_set_unlock_emount(0);
    TEST_ASSERT(g4optics_resolve_normal_iso_max_slot(&real_iso_max, fbase + 0x01203990u) == &real_iso_max);
    TEST_ASSERT(g4optics_resolve_iso_limit_max_slot(&real_iso_limit, fbase + 0x0110a1bau) == &real_iso_limit);
    g4optics_set_unlock_emount(1);

    /* (c) 安装全部 5 个光学/拨轮/ISO 钩子（序言全匹配时 patch_thumb_jump 恰好 +5） */
    static const uint8_t exp_shutter_type[8] = { 0x80u, 0xb5u, 0x00u, 0x20u, 0x00u, 0xafu, 0x80u, 0xbdu };
    static const uint8_t exp_lens_mount[8]   = { 0x04u, 0x4bu, 0x05u, 0x4au, 0x7bu, 0x44u, 0x7au, 0x44u };
    static const uint8_t exp_iso_max[8]      = { 0x04u, 0x48u, 0x80u, 0xb5u, 0x78u, 0x44u, 0x00u, 0xf5u };
    static const uint8_t exp_iso_limit[8]    = { 0x04u, 0x4bu, 0x03u, 0x48u, 0x7bu, 0x44u, 0x80u, 0xb5u };
    memcpy(fake_app + G4OPTICS_APPFW_PRM_STILL_SHUTTER_TYPE_OFF, exp_shutter_type, 8u);
    memcpy(fake_app + G4OPTICS_APPFW_FM_LENS_MOUNT_OFF, exp_lens_mount, 8u);
    memcpy(fake_app + G4OPTICS_APPFW_FM_DIAL_TYPE_OFF, exp_lens_mount, 8u);
    memcpy(fake_app + G4OPTICS_APPFW_NORMAL_ISO_MAX_THUNK_OFF, exp_iso_max, 8u);
    memcpy(fake_app + G4OPTICS_APPFW_ISO_LIMIT_MAX_THUNK_OFF, exp_iso_limit, 8u);
    int before_jumps = s_patch_jump_count;
    g4optics_install_emount_unlock_hooks(fbase);
    TEST_ASSERT(s_patch_jump_count == before_jumps + 5);
    munmap(fake_app, fake_app_sz);
    g4optics_saved_app_base = 0u;

    /* (d) NID 0x2040: buf[9]=1 合法透传不被归零；buf[8]<7 且 buf[9]=1 钳位后仍保留 buf[9]=1 */
    uint8_t n2040[16];
    memset(n2040, 0, sizeof(n2040));
    n2040[0] = 6u; n2040[2] = 0x40u; n2040[3] = 0x20u;
    n2040[8] = 0x24u; n2040[9] = 1u; /* ISO 32000 + flag=1 */
    uint8_t ri = 0u, rf = 0u, ni = 0u;
    TEST_ASSERT(g5_normalize_nid_2040_gain_inplace(n2040, 10u, &ri, &rf, &ni) == 0);
    TEST_ASSERT(n2040[8] == 0x24u && n2040[9] == 1u);
    n2040[8] = 0x03u; n2040[9] = 1u;
    TEST_ASSERT(g5_normalize_nid_2040_gain_inplace(n2040, 10u, &ri, &rf, &ni) == 1);
    TEST_ASSERT(n2040[8] == 0x07u && n2040[9] == 1u);
    n2040[8] = 0x24u; n2040[9] = 5u;
    TEST_ASSERT(g5_normalize_nid_2040_gain_inplace(n2040, 10u, &ri, &rf, &ni) == 1);
    TEST_ASSERT(n2040[8] == 0x24u && n2040[9] == 0u);

    /* (e) 物理双拨轮键码分离：0x10000016 -> WHEEL2 (0x10000004/3)；0x10000011 -> WHEEL1 (0x21/0x22) */
    g_mock_input_last_g4_key = 0u; g_mock_input_last_g4_press = -1;
    TEST_ASSERT(g4input_process_key_event(0x10000016u, 1) == 1);
    TEST_ASSERT(g_mock_input_last_g4_key == 0x10000004u && g_mock_input_last_g4_press == 1);
    TEST_ASSERT(g4input_process_key_event(0x10000016u, -1) == 1);
    TEST_ASSERT(g_mock_input_last_g4_key == 0x10000003u && g_mock_input_last_g4_press == 1);
    TEST_ASSERT(g4input_process_key_event(0x10000011u, 1) == 1);
    TEST_ASSERT(g_mock_input_last_g4_key == 0x21u && g_mock_input_last_g4_press == 1);
    TEST_ASSERT(g4input_process_key_event(0x10000011u, -1) == 1);
    TEST_ASSERT(g_mock_input_last_g4_key == 0x22u && g_mock_input_last_g4_press == 1);

    /* (f) NID 0x2014 / 0x2040 诊断日志安全边界烟雾测试 */
    uint8_t n2014[36];
    memset(n2014, 0, sizeof(n2014));
    n2014[0] = 6u; n2014[2] = 0x14u; n2014[3] = 0x20u;
    n2014[8] = 2u; n2014[12] = 1u; /* cur=2/1 */
    g4optics_diag_log_nid_2014_2040(6u, 0x2014u, n2014, 32u);
    g4optics_diag_log_nid_2014_2040(6u, 0x2014u, n2014, 36u);
    g4optics_diag_log_nid_2014_2040(6u, 0x2040u, n2040, 10u);
    g4optics_diag_log_nid_2014_2040(6u, 0x2040u, NULL, 10u);
}

static char g_mock_mcmn_captured[64];
static int  g_mock_mcmn_calls = 0;

static void mock_mcmn_record_str(uint32_t cat, uint32_t sub, uint32_t code, const char *str)
{
    (void)cat; (void)sub; (void)code;
    g_mock_mcmn_calls++;
    if (str) {
        memcpy(g_mock_mcmn_captured, str, 64u);
    }
}

typedef struct {
    test_liro_mock_mem_t base;
    uint8_t              yap_buf[G4LIRO_YAP_BLK_SZ];
    int                  fail_next_reads;
} test_p01_liro_yap_mem_t;

static int test_p01_liro_yap_read(void *ud, uint32_t paddr, void *out, size_t len)
{
    test_p01_liro_yap_mem_t *m = (test_p01_liro_yap_mem_t *)ud;
    if (!m || !out) return -14;
    if (m->fail_next_reads > 0) {
        m->fail_next_reads--;
        return -5;
    }
    if (paddr >= G4LIRO_YAP_BASE_PA && paddr + (uint32_t)len <= G4LIRO_YAP_BASE_PA + G4LIRO_YAP_BLK_SZ) {
        memcpy(out, m->yap_buf + (paddr - G4LIRO_YAP_BASE_PA), len);
        return 0;
    }
    return test_liro_phys_read(&m->base, paddr, out, len);
}

static int test_p01_liro_yap_write(void *ud, uint32_t paddr, const void *data, size_t len)
{
    test_p01_liro_yap_mem_t *m = (test_p01_liro_yap_mem_t *)ud;
    if (!m || !data) return -14;
    if (paddr >= G4LIRO_YAP_BASE_PA && paddr + (uint32_t)len <= G4LIRO_YAP_BASE_PA + G4LIRO_YAP_BLK_SZ) {
        memcpy(m->yap_buf + (paddr - G4LIRO_YAP_BASE_PA), data, len);
        m->base.write_count++;
        return 0;
    }
    return test_liro_phys_write_verify(&m->base, paddr, data, len);
}

static int test_dfi_timeout(void *self, uint32_t qid, void *msg, uint32_t timeout)
{
    (void)self; (void)qid; (void)msg;
    return timeout == UINT32_MAX ? -1 : (int)timeout;
}

static int test_sdf_inner(void *buf, uint32_t size, uint32_t qid)
{
    (void)size;
    return g4pwr_wrap_dfi_recv_ex(NULL, qid, buf, UINT32_MAX);
}

static void *test_sdf_peer(void *unused)
{
    TEST_ASSERT(g4pwr_wrap_dfi_recv(NULL, 0, unused, UINT32_MAX) == -1);
    TEST_ASSERT(g4pwr_run_sdf_rx(test_sdf_inner, NULL, 0, 0, 1) == 350);
    TEST_ASSERT(g4pwr_wrap_dfi_recv_ex(NULL, 0, unused, UINT32_MAX) == -1);
    return NULL;
}

static int test_sdf_outer(void *buf, uint32_t size, uint32_t qid)
{
    pthread_t peer;
    TEST_ASSERT(pthread_create(&peer, NULL, test_sdf_peer, NULL) == 0);
    TEST_ASSERT(pthread_join(peer, NULL) == 0);
    TEST_ASSERT(g4pwr_wrap_dfi_recv(NULL, qid, buf, UINT32_MAX) == 350);
    TEST_ASSERT(g4pwr_run_sdf_rx(test_sdf_inner, buf, size, qid, 1) == 350);
    TEST_ASSERT(g4pwr_wrap_dfi_recv_ex(NULL, qid, buf, 800u) == 800);
    return g4pwr_wrap_dfi_recv(NULL, qid, buf, UINT32_MAX);
}

static void test_phase01_port_fixes_and_enhancements(void)
{
    /* 1. 0x4099 极性 + 三元组 (0x4105, 0x4099, 0x40e3) + 0x4074[0x0d4] 防竞态 + 0x401b 0x1a + 0x412e 10B->9B */
    TEST_ASSERT(g5_menu_efcs_enabled(1u) == 1u);
    TEST_ASSERT(g5_menu_efcs_enabled(2u) == 0u);
    TEST_ASSERT(g4menu_shutter_type(2u, 0) == 0u);
    TEST_ASSERT(g4menu_shutter_type(255u, 1) == 0u);
    for (uint8_t efcs = 0; efcs <= 1; ++efcs) {
        for (uint8_t silent = 0; silent <= 1; ++silent) {
            for (uint8_t type = 0; type <= 2; ++type) {
                TEST_ASSERT(g4menu_shutter_type(type, 1) == type);
                uint8_t a, b, c;
                g5_ipc_shutter_hw_triplet(efcs, silent, type, &a, &b, &c);
                if (silent || type == 2u) {
                    TEST_ASSERT(a == 2u && b == 0u && c == 1u);
                } else {
                    TEST_ASSERT(a == type && b == (efcs ? 0u : 1u) && c == 0u);
                }
                TEST_ASSERT(g5_shutter_single_value(0x4105u, 2u, efcs, silent, type) == a);
                TEST_ASSERT(g5_shutter_single_value(0x4099u, 1u, efcs, silent, type) == b);
                TEST_ASSERT(g5_shutter_single_value(0x40e3u, 1u, efcs, silent, type) == c);
                uint8_t packet[0x704] = {
                    [0] = 5, [2] = 0x74, [3] = 0x40, [0x4b2] = 0xe3, [0x4b3] = 0x40,
                    [0x569] = 5, [0x56a] = 0x41, [0x56f] = 2, [0x63f] = 0x31, [0x640] = 0x41
                };
                TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(packet, sizeof(packet),
                            efcs, silent, type, NULL) == 1);
                TEST_ASSERT(packet[0x56f] == a && packet[0x331] == b && packet[0x4b8] == c);
            }
        }
    }
    TEST_ASSERT(g5_ipc_efcs_wire_val(1u) == 0u);
    TEST_ASSERT(g5_ipc_efcs_wire_val(0u) == 1u);
    uint8_t w05 = 0xffu, w99 = 0xffu, we3 = 0xffu;
    g5_ipc_shutter_hw_triplet(1u, 1u, 0u, &w05, &w99, &we3);
    TEST_ASSERT(w05 == 2u && w99 == 0u && we3 == 1u);
    g5_ipc_shutter_hw_triplet(0u, 0u, 2u, &w05, &w99, &we3);
    TEST_ASSERT(w05 == 2u && w99 == 0u && we3 == 1u);
    g5_ipc_shutter_hw_triplet(1u, 0u, 1u, &w05, &w99, &we3);
    TEST_ASSERT(w05 == 1u && w99 == 0u && we3 == 0u);
    g5_ipc_shutter_hw_triplet(0u, 0u, 1u, &w05, &w99, &we3);
    TEST_ASSERT(w05 == 1u && w99 == 1u && we3 == 0u);

    uint8_t p4074[0x710u];
    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[0x0d4u] = 0u; /* 拍照目标态 */
    p4074[0x482u] = 0xdeu; p4074[0x483u] = 0x40u; p4074[0x488u] = 1u;
    p4074[0x4b0u + 2u] = 0xe3u; p4074[0x4b0u + 3u] = 0x40u; p4074[0x4b8u] = 0u;
    p4074[0x567u + 2u] = 0x05u; p4074[0x567u + 3u] = 0x41u; p4074[0x56fu] = 2u; /* ZV-1M2 原生默认 2 严禁误锁静音 */
    p4074[0x63du + 2u] = 0x31u; p4074[0x63du + 3u] = 0x41u;
    g5_4074_fix_info_t info;
    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(p4074, 0x704u, 1u, 0u, 0u, &info) == 1);
    TEST_ASSERT(info.target_is_movie == 0u && info.val_40de_before == 1u && info.val_40de_after == 0u);
    TEST_ASSERT(info.val_4105 == 0u && info.val_40e3 == 0u && info.val_4099_after == 0u);
    TEST_ASSERT(p4074[0x488u] == 0u && p4074[0x331u] == 0u && p4074[0x56fu] == 0u && p4074[0x4b8u] == 0u);

    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[0x0d4u] = 0u;
    p4074[0x4b0u + 2u] = 0xe3u; p4074[0x4b0u + 3u] = 0x40u; p4074[0x4b8u] = 1u;
    p4074[0x567u + 2u] = 0x05u; p4074[0x567u + 3u] = 0x41u; p4074[0x56fu] = 2u;
    p4074[0x63du + 2u] = 0x31u; p4074[0x63du + 3u] = 0x41u;
    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(p4074, 0x704u, 0u, 0u, 0u, &info) == 1);
    TEST_ASSERT(p4074[0x331u] == 1u && p4074[0x56fu] == 0u && p4074[0x4b8u] == 0u);

    memset(p4074, 0, sizeof(p4074));
    p4074[0] = 5u; p4074[2] = 0x74u; p4074[3] = 0x40u;
    p4074[0x0d4u] = 1u; /* 视频目标态 */
    p4074[0x482u] = 0xdeu; p4074[0x483u] = 0x40u; p4074[0x488u] = 1u;
    p4074[0x4b0u + 2u] = 0xe3u; p4074[0x4b0u + 3u] = 0x40u; p4074[0x4b8u] = 0u;
    p4074[0x567u + 2u] = 0x05u; p4074[0x567u + 3u] = 0x41u; p4074[0x56fu] = 1u;
    p4074[0x63du + 2u] = 0x31u; p4074[0x63du + 3u] = 0x41u;
    TEST_ASSERT(g5_rewrite_pid_4074_g5_to_g4_inplace(p4074, 0x704u, 1u, 1u, 0u, &info) == 1);
    TEST_ASSERT(info.target_is_movie == 1u && info.val_40de_after == 1u && p4074[0x488u] == 1u);
    TEST_ASSERT(p4074[0x4b8u] == 1u && p4074[0x331u] == 0u && p4074[0x56fu] == 2u);

    uint8_t p401b[10] = { 5u, 0u, 0x1bu, 0x40u, 1u, 2u, 3u, 4u, 0x1au, 0u };
    uint8_t oc = 0u, nc = 0u, os = 0u, ns = 0u;
    TEST_ASSERT(g5_sanitize_pid_401b_cap_mode_inplace(p401b, 10u, 1, &oc, &nc, &os, &ns) == 1);
    TEST_ASSERT(oc == 0x1au && nc == 0x01u && ns == 3u && p401b[8] == 0x01u && p401b[9] == 3u);

    uint8_t p412e[10] = { 5u, 0u, 0x2eu, 0x41u, 1u, 2u, 3u, 4u, 1u, 0x7fu };
    uint32_t sz412e = 10u;
    TEST_ASSERT(g5_sanitize_pid_412e_inplace(p412e, 10u, &sz412e) == 1);
    TEST_ASSERT(sz412e == 9u && p412e[9] == 0u);

    /* 2. g4net 6B 工厂 MAC 校验与 GetMacAddress bool 返回 */
    char mac18[18];
    const uint8_t zero6[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
    const uint8_t real6[6] = { 0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0xabu };
    TEST_ASSERT(g4net_format_valid_mac6(zero6, mac18) == 0);
    TEST_ASSERT(g4net_format_valid_mac6(real6, mac18) == 1 && strcmp(mac18, "10:20:30:40:50:AB") == 0);

    /* 3. mcmn_log_record_string 页尾保护页 44B 防越界读测试 */
    uint8_t *guard_pages = (uint8_t *)mmap(NULL, 8192u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(guard_pages != MAP_FAILED);
    TEST_ASSERT(mprotect(guard_pages + 4096u, 4096u, PROT_NONE) == 0);
    char *edge_str = (char *)(guard_pages + 4096u - 9u);
    memcpy(edge_str, "B:/AVF_E", 9u);
    memset(g_mock_mcmn_captured, 0xff, sizeof(g_mock_mcmn_captured));
    g_mock_mcmn_calls = 0;
    g4fsys_orig_mcmn_log_str = mock_mcmn_record_str;
    g4fsys_wrap_mcmn_log_str(1u, 2u, 3u, edge_str);
    TEST_ASSERT(g_mock_mcmn_calls == 1 && strcmp(g_mock_mcmn_captured, "B:/AVF_E") == 0);
    g4fsys_orig_mcmn_log_str = NULL;
    munmap(guard_pages, 8192u);

    /* 4. AVBBC DecChangeSpeed 截断 & signalLock::wait 2.5s 封顶 */
    uint8_t pmpr[0x24];
    memset(pmpr, 0, sizeof(pmpr));
    pmpr[2] = 2u; /* cmd=2 */
    pmpr[8] = 0x20u;
    pmpr[0x1cu] = 0x20u; pmpr[0x1du] = 0x02u; /* 0x0220 */
    TEST_ASSERT(g4media_translate_avbbc_send(pmpr, NULL) == 3 && g4media_rd32(pmpr + 0x08u) == 4u);
    pmpr[8] = 0x20u;
    pmpr[0x1cu] = 0x20u; pmpr[0x1du] = 0x16u; /* 0x1620 */
    TEST_ASSERT(g4media_translate_avbbc_send(pmpr, NULL) == 3 && g4media_rd32(pmpr + 0x08u) == 4u);

    uintptr_t fake_mp5 = (uintptr_t)0x20000000u;
    TEST_ASSERT(g4media_clamp_avbbc_sig_wait_us(fake_mp5 + 0x00213680u, fake_mp5, 0xffffffffu) == 2500000u);
    TEST_ASSERT(g4media_clamp_avbbc_sig_wait_us(fake_mp5 + 0x00100000u, fake_mp5, 0xffffffffu) == 0xffffffffu);

    /* 5. pwrsave SDF 绿边清洗、ReceiveASync 350ms 封顶与 GRM 180ms 自愈判定 */
    uint8_t sdf3[0x44], sdf_out[0x60];
    uint16_t sack = 0u, scmp = 0u;
    memset(sdf3, 0, sizeof(sdf3));
    sdf3[0] = 0x00u; sdf3[1] = 0x20u; /* cid=0x2000 */
    sdf3[2] = 0x03u; sdf3[3] = 0x00u; /* mid=3 */
    sdf3[0x15u] = 9u;
    sdf3[0x30u] = 9u; /* invalid rotateDegree */
    sdf3[0x31u] = 5u;
    TEST_ASSERT(g4pwr_sanitize_sdf_tx_pkt(sdf3, 0x44u, sdf_out, &sack, &scmp) == 1);
    TEST_ASSERT(sack == 0x830bu && scmp == 0x830cu && sdf_out[0x15u] == 0u);
    TEST_ASSERT(sdf_out[0x25u] == 1u && sdf_out[0x30u] == 0u && sdf_out[0x31u] == 1u);
    TEST_ASSERT(sdf_out[0x32u] == 0u && sdf_out[0x33u] == 0x80u && sdf_out[0x34u] == 0x80u);

    uint8_t sdf1[0x30];
    memset(sdf1, 0, sizeof(sdf1));
    sdf1[0] = 0x00u; sdf1[1] = 0x20u; sdf1[2] = 0x01u;
    TEST_ASSERT(g4pwr_sanitize_sdf_tx_pkt(sdf1, 0x30u, sdf_out, &sack, &scmp) == 1);
    TEST_ASSERT(sack == 0x8301u && scmp == 0x8302u && sdf_out[0x25u] == 0x80u && sdf_out[0x26u] == 0x80u);

    TEST_ASSERT(g4pwr_effective_dfi_recv_tmo(0xffffffffu, 4242L, 4242L) == 350u);
    TEST_ASSERT(g4pwr_effective_dfi_recv_tmo(0xffffffffu, 4242L, 9999L) == 0xffffffffu);
    g4pwr_orig_dfi_recv = g4pwr_orig_dfi_recv_ex = test_dfi_timeout;
    TEST_ASSERT(g4pwr_run_sdf_rx(test_sdf_outer, NULL, 0, 0, 1) == 350);
    TEST_ASSERT(g4pwr_run_sdf_rx(test_sdf_inner, NULL, 0, 0, 0) == -1);
    g4pwr_orig_dfi_recv = g4pwr_orig_dfi_recv_ex = NULL;

    uint64_t busy_since = 0ULL;
    TEST_ASSERT(g4pwr_grm_chk_should_heal(1, 1000ULL, 990ULL, &busy_since) == 0 && busy_since == 990ULL);
    TEST_ASSERT(g4pwr_grm_chk_should_heal(1, 1169ULL, 990ULL, &busy_since) == 0);
    TEST_ASSERT(g4pwr_grm_chk_should_heal(1, 1170ULL, 990ULL, &busy_since) == 1 && busy_since == 0ULL);

    /* 6. UI60 60Hz PLL & WidgetSystem 单击触控 */
    uint64_t next_ns = 0ULL;
    TEST_ASSERT(g4ui60_compute_pll_tmo_ms(-1, 1000000000ULL, &next_ns, 0ULL, 1000ULL) == 16);
    TEST_ASSERT(g4ui60_compute_pll_tmo_ms(-1, 1000000000ULL, &next_ns, 2000ULL, 1000ULL) == 2);
    int32_t pll_tmo = g4ui60_compute_pll_tmo_ms(20, 1000000000ULL, &next_ns, 0ULL, 1000ULL);
    TEST_ASSERT(pll_tmo >= 1 && pll_tmo <= 12);
    /* 严禁拉长原生短超时 (如 tick_9900 产生的 tmo=9ms) */
    int32_t short_tmo = g4ui60_compute_pll_tmo_ms(9, 1000000000ULL, &next_ns, 0ULL, 1000ULL);
    TEST_ASSERT(short_tmo >= 1 && short_tmo <= 9);

    uint32_t ws_buf_u32[0x600u / 4u];
    uint8_t *ws_buf = (uint8_t *)ws_buf_u32;
    memset(ws_buf, 0, sizeof(ws_buf_u32));
    uint16_t *ga = (uint16_t *)(ws_buf + 0x20u);
    ga[0] = 1000u; ga[1] = 300u; ga[5] = 8u; ga[6] = 100u;
    *(uint32_t *)(ws_buf + 0x4b0u) = 1u;
    *(uint32_t *)(ws_buf + 0x4e0u) = 0x5a5a5a5au;
    g4ui60_reset_ws_frame_step();
    TEST_ASSERT(g4ui60_apply_ws_frame_step(NULL, 1) == 0);
    TEST_ASSERT(g4ui60_apply_ws_frame_step(ws_buf + 1u, 1) == 0);
    TEST_ASSERT(g4ui60_apply_ws_frame_step(ws_buf, 0) == 0 && *(uint32_t *)(ws_buf + 0x4b0u) == 1u);
    TEST_ASSERT(g4ui60_apply_ws_frame_step(ws_buf, 1) == 1 && *(uint32_t *)(ws_buf + 0x4b0u) == 0u);
    TEST_ASSERT(g4ui60_apply_ws_frame_step(ws_buf, 1) == 0);
    *(uint32_t *)(ws_buf + 0x4b0u) = 2u;
    g4ui60_reset_ws_frame_step();
    g4ui60_enabled = 1;
    g4ui60_prep_ws_touch(ws_buf, 0u, 0x10u, 1);
    TEST_ASSERT(*(uint32_t *)(ws_buf + 0x4b0u) == 0u);
    g4ui60_prep_ws_touch(ws_buf, 0u, 0x10u, 0);
    TEST_ASSERT(*(int16_t *)(ws_buf + 0x4dcu) == 0x7fff && *(int16_t *)(ws_buf + 0x4deu) == 0x7fff);
    TEST_ASSERT(*(uint32_t *)(ws_buf + 0x4e0u) == 0x5a5a5a5au);
    TEST_ASSERT(ga[0] == 800u && ga[1] == 35u && ga[5] == 24u && ga[6] == 280u);
    g4ui60_prep_ws_touch(ws_buf, 0u, 0x25u, 0);
    TEST_ASSERT(ga[1] == 240u);
    g4ui60_enabled = 0;

    /* 7. LIRO 黑白取景矩阵同步、128 帧休眠自愈与 YAP 五档硬件颗粒 */
    test_p01_liro_yap_mem_t *ly = (test_p01_liro_yap_mem_t *)calloc(1u, sizeof(*ly));
    TEST_ASSERT(ly != NULL);
    test_liro_seed_stock_mock(&ly->base);
    g4liro_reset_presets();
    g4liro_phys_ops_t yops = { test_p01_liro_yap_read, test_p01_liro_yap_write };
    g4liro_set_phys_ops(&yops, ly);
    g4liro_adjust_t zero_adj = { 0, 0, 0, 0, 0 };
    TEST_ASSERT(g4liro_apply_look((uint8_t)G4ISP_G5_WIRE_BW, zero_adj, 0, 1, "mono_sync") == 1);
    zvp_color_shm_t *shm = (zvp_color_shm_t *)ly->base.shm_buf;
    const zvp_color_bank_t *mb = &shm->banks[shm->active_bank & 1u];
    TEST_ASSERT(memcmp(mb->live_mat3x3, mb->photo_mat3x3, sizeof(mb->live_mat3x3)) == 0);
    TEST_ASSERT(memcmp(mb->live_coef8, mb->photo_coef8, sizeof(mb->live_coef8)) == 0);
    TEST_ASSERT((mb->flags & ZVP_COLOR_FLAG_DYN_CHROMA) == 0u);

    shm->magic = 0u;
    TEST_ASSERT(g4liro_poll_frame_tick(127u, 0u) == 0);
    TEST_ASSERT(g4liro_poll_frame_tick(128u, 0u) == 1);
    uint32_t saved_gen = shm->generation;
    g4liro_request_resume();
    TEST_ASSERT(g4liro_poll_frame_tick(129u, 0u) == 1);
    TEST_ASSERT(shm->generation == saved_gen + 1u);
    TEST_ASSERT(g4liro_poll_frame_tick(130u, 0u) == 0);
    TEST_ASSERT(shm->magic == ZVP_COLOR_MAGIC && shm->mode == ZVP_COLOR_MODE_ACTIVE);

    /* Pitfall #4: 暖启动首帧读 SHM 失败时不得丢弃重放请求，第 2 帧恢复后必须重放一次，第 128 帧不得重复写 */
    uint32_t heals_before = g_g4liro_ctx.wake_heal_count;
    uint32_t gen_before = shm->generation;
    ly->fail_next_reads = 1;
    g4liro_request_resume();
    TEST_ASSERT(g4liro_poll_frame_tick(131u, 0u) == 0);
    TEST_ASSERT(g_g4liro_ctx.wake_heal_count == heals_before);
    TEST_ASSERT(shm->generation == gen_before);
    TEST_ASSERT(g4liro_poll_frame_tick(132u, 0u) == 1);
    TEST_ASSERT(g_g4liro_ctx.wake_heal_count == heals_before + 1u);
    TEST_ASSERT(shm->generation == gen_before + 1u);
    TEST_ASSERT(g4liro_poll_frame_tick(256u, 0u) == 0);
    g4liro_request_resume();
    g4liro_retry_resume(3u);
    TEST_ASSERT(g4liro_resume_pending == 16u);
    TEST_ASSERT(g4liro_poll_frame_tick(257u, 0u) == 1);
    TEST_ASSERT(g4liro_resume_pending == 0u);
    TEST_ASSERT(shm->generation == gen_before + 2u);
    /* RT-OS restores its tables after the first wake replay; SHM survives. */
    uint32_t cap_idx = (g_zvp_stock_cap_slot_vas[0] - ZVP_COLOR_VTABLE_A_VA) / 4u;
    uint32_t live_idx = (g_zvp_stock_live_slot_vas[0] - ZVP_COLOR_VTABLE_B_VA) / 4u;
    uint32_t old_cap = ly->base.vt_a[cap_idx], old_live = ly->base.vt_b[live_idx];
    TEST_ASSERT(g4liro_restore_stock_vtables_locked() == 0);
    TEST_ASSERT(g4liro_poll_frame_tick(384u, 0u) == 1);
    TEST_ASSERT(ly->base.vt_a[cap_idx] == old_cap && ly->base.vt_b[live_idx] == old_live);
    TEST_ASSERT(g4liro_poll_frame_tick(512u, 0u) == 0);
    /* A partial live-table reset must also be detected without a SHM change. */
    uint32_t slot = 5u % ZVP_COLOR_LIVE_ACTIVE_SLOTS;
    uint32_t idx = (g_zvp_stock_live_slot_vas[slot] - ZVP_COLOR_VTABLE_B_VA) / 4u;
    uint32_t live_hook = ly->base.vt_b[idx];
    ly->base.vt_b[idx] = g_zvp_stock_live_slot_orig_fn[slot];
    TEST_ASSERT(g4liro_poll_frame_tick(640u, 0u) == 1);
    TEST_ASSERT(ly->base.vt_b[idx] == live_hook);
    TEST_ASSERT(g4liro_poll_frame_tick(768u, 0u) == 0);
    g_g4liro_ctx.installed = 0;
    ly->fail_next_reads = 1;
    TEST_ASSERT(g4liro_ensure_installed_locked() != 0 && !g_g4liro_ctx.failed);
    TEST_ASSERT(g4liro_ensure_installed_locked() == 0);

    TEST_ASSERT(g4liro_apply_yap_grain(3u) == -2); /* 缺少 8B 硬件特征字节必须安全拒绝 */
    ly->yap_buf[0x26] = 1u; ly->yap_buf[0x27] = 1u; ly->yap_buf[0x2c] = 1u; ly->yap_buf[0x2d] = 1u;
    ly->yap_buf[0xe4] = 8u; ly->yap_buf[0x110] = 0x40u; ly->yap_buf[0x13c] = 0xd5u; ly->yap_buf[0x15c] = 1u;
    TEST_ASSERT(g4liro_apply_yap_grain(3u) == 0);
    TEST_ASSERT(ly->yap_buf[0] == 180u && ly->yap_buf[1] == 0u && ly->yap_buf[0x0b4] == 168u);
    TEST_ASSERT(g4liro_apply_yap_grain(0u) == 0);
    TEST_ASSERT(ly->yap_buf[0] == 0x40u && ly->yap_buf[0x0b4] == 0x80u);
    TEST_ASSERT(g4liro_uninstall() == 0);
    g4liro_set_phys_ops(NULL, NULL);
    g4liro_reset_presets();
    free(ly);

    /* 8. astra.ini ui60_touch_opt & yap_grain 解析与限幅 */
    g4astra_cfg_t cfg;
    g4astra_cfg_set_defaults(&cfg);
    TEST_ASSERT(cfg.ui60_touch_opt == 1 && cfg.yap_grain == 0);
    const char *ini1 = "ui60_touch_opt=0\nyap_grain=3\n";
    g4astra_cfg_parse_buf(&cfg, ini1, strlen(ini1));
    TEST_ASSERT(cfg.ui60_touch_opt == 0 && cfg.yap_grain == 3);
    const char *ini2 = "yap_grain=9\n";
    g4astra_cfg_parse_buf(&cfg, ini2, strlen(ini2));
    TEST_ASSERT(cfg.yap_grain == 5);

    /* 9. A9M10 移植：ISO 100 原生归正 / 50..51200 能力块 / 运行时 inhibit 清零 / 4K QFHD LCD 上限 */
    {
        uint32_t blk[72];
        memset(blk, 0, sizeof(blk));
        blk[0] = blk[1] = G4OPTICS_ISO_ENUM_12800;
        blk[14] = blk[15] = G4OPTICS_ISO_ENUM_125;
        blk[56] = blk[57] = 4u;
        blk[70] = blk[71] = G4OPTICS_ISO_ENUM_12800;
        TEST_ASSERT(g4optics_sync_iso_bounds_block(blk, 0u) == 1);
        TEST_ASSERT(g4optics_iso_bounds_are_promoted(blk, 0u) == 1);
        TEST_ASSERT(blk[0] == G4OPTICS_ISO_ENUM_32000 && blk[14] == G4OPTICS_ISO_ENUM_100);
        TEST_ASSERT(blk[56] == G4OPTICS_ISO_ENUM_50 && blk[70] == G4OPTICS_ISO_ENUM_51200);
        TEST_ASSERT(g4optics_sync_iso_bounds_block(blk, 0u) == 0);
        TEST_ASSERT(g4optics_sync_iso_bounds_block(blk, 1u) == 1);
        TEST_ASSERT(blk[56] == 5u && blk[70] == 30u);
        for (unsigned mask = 0; mask < 4; ++mask) {
            blk[0] = (mask & 1) ? 30u : 26u;
            blk[70] = (mask & 2) ? 30u : 26u;
            blk[1] = blk[71] = 26u;
            blk[14] = blk[15] = 6u;
            blk[56] = blk[57] = 4u;
            TEST_ASSERT(g4optics_sync_iso_bounds_block(blk, 0u) == 1);
        }
        blk[71] = 18u;
        TEST_ASSERT(!g4optics_sync_iso_bounds_block(blk, 0u));
        TEST_ASSERT(!g4optics_iso_bounds_are_promoted(blk, 0u));
        TEST_ASSERT(g4optics_effective_max(30u, 0u, 0) == 32u);
        TEST_ASSERT(g4optics_effective_max(26u, 0u, 1) == 26u);
        TEST_ASSERT(g4optics_effective_max(26u, 1u, 0) == 30u);
        uint8_t limited[33] = {0}, blocked[33] = {0};
        limited[27] = 1;
        blocked[2] = blocked[27] = blocked[32] = 1;
        TEST_ASSERT(g4optics_clear_iso_inhibit_array(blocked, 30u, 5u, 0u, limited) == 0);

        memset(blk, 0, sizeof(blk));
        blk[0] = blk[1] = G4OPTICS_ISO_ENUM_12800;
        blk[14] = blk[15] = G4OPTICS_ISO_ENUM_125;
        blk[56] = blk[57] = G4OPTICS_ISO_ENUM_125;
        blk[70] = blk[71] = G4OPTICS_ISO_ENUM_12800;
        TEST_ASSERT(g4optics_sync_iso_bounds_block(blk, 1u) == 1);
        TEST_ASSERT(g4optics_iso_bounds_are_promoted(blk, 1u) == 1);
        TEST_ASSERT(blk[56] == G4OPTICS_ISO_ENUM_100 && blk[70] == G4OPTICS_ISO_ENUM_32000);

        uint8_t inh[40];
        memset(inh, 0, sizeof(inh));
        inh[2] = 1u; inh[3] = 1u; inh[4] = 2u; inh[5] = 1u; inh[6] = 0u;
        inh[0x1a] = 0u; inh[0x1b] = 1u; inh[0x1e] = 1u; inh[0x1f] = 2u; inh[0x20] = 1u;
        TEST_ASSERT(g4optics_clear_iso_inhibit_array(inh, 32u, 6u, 0u, NULL) == 6);
        TEST_ASSERT(inh[2] == 0u && inh[3] == 0u && inh[4] == 2u && inh[5] == 0u);
        TEST_ASSERT(inh[0x1b] == 0u && inh[0x1e] == 0u && inh[0x1f] == 2u && inh[0x20] == 0u);

        memset(inh, 0, sizeof(inh));
        inh[2] = 1u; inh[5] = 1u; inh[0x1e] = 1u; inh[0x20] = 1u;
        TEST_ASSERT(g4optics_clear_iso_inhibit_array(inh, 30u, 6u, 1u, NULL) == 2);
        TEST_ASSERT(inh[2] == 1u && inh[5] == 0u && inh[0x1e] == 0u && inh[0x20] == 1u);

        uint32_t qfhd[2] = { 2u, 2u };
        TEST_ASSERT(g4optics_apply_qfhd_lcd_cap(qfhd, 2u, 0u, 7u) == 0);
        TEST_ASSERT(g4optics_apply_qfhd_lcd_cap(qfhd, 3u, 1u, 5u) == 1);
        TEST_ASSERT(qfhd[0] == G4OPTICS_QFHD_LCD_NOLIMIT && qfhd[1] == G4OPTICS_QFHD_LCD_NOLIMIT);
        TEST_ASSERT(g4optics_apply_qfhd_lcd_cap(qfhd, 3u, 1u, 7u) == 0);
    }

    /* 10. A9M10 移植：PID 0x4032 ISO 下发线码修正 & AF 合焦提示音判定 & 低感 ISO 50/64 菜单同步 */
    {
        uint8_t pkt[16], ow = 0u, nw = 0u;
        memset(pkt, 0, sizeof(pkt));
        pkt[0] = 5u; pkt[2] = 0x32u; pkt[3] = 0x40u;
        pkt[8] = 0x20u; pkt[11] = 0x0cu; pkt[12] = 0x20u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 0x20u, 0x20u, 0x1au, 6u, 0u, 2u, 0u, &ow, &nw) == 0);
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 32u, 32u, g4optics_effective_max(30u, 0u, 0), 6u, 0u, 2u, 0u, &ow, &nw) == 1);
        TEST_ASSERT(ow == 0x20u && nw == 0x26u && pkt[8] == 0x26u && pkt[11] == 0x0bu && pkt[12] == 0x24u);

        pkt[8] = 0x20u; pkt[11] = 0x0cu; pkt[12] = 0x20u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 0x20u, 0x20u, 0x1au, 6u, 0u, 3u, 1u, &ow, &nw) == 0);
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 0x1eu, 0x1eu, 0x1eu, 6u, 0u, 3u, 1u, &ow, &nw) == 1);
        TEST_ASSERT(nw == 0x24u);

        pkt[8] = 0x0au; pkt[11] = 0x0cu; pkt[12] = 0x20u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 2u, 2u, 0x1au, 6u, 0u, 2u, 0u, &ow, &nw) == 1);
        TEST_ASSERT(nw == 0x08u && pkt[11] == 0x0bu && pkt[12] == 0x24u);
        pkt[8] = 0x0au;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 3u, 3u, 0x1au, 6u, 0u, 2u, 0u, &ow, &nw) == 1);
        TEST_ASSERT(nw == 0x09u);
        pkt[8] = 0x0au;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 2u, 2u, 0x1au, 6u, 0u, 3u, 1u, &ow, &nw) == 0);
        pkt[8] = 0x0cu;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 5u, 5u, 0x1au, 6u, 0u, 3u, 1u, &ow, &nw) == 1);
        TEST_ASSERT(nw == 0x0bu);
        pkt[8] = 0x20u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt, sizeof(pkt), 0x20u, 0x20u, 0x1au, 6u, 1u, 2u, 0u, &ow, &nw) == 0);

        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 2u, 0u, 1u, 0u, 3u, 0, 0) == 1);
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 2u, 0u, 1u, 2u, 5u, 1, 0) == 2);
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 2u, 0u, 1u, 2u, 5u, 0, 0) == 0);
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 1u, 0u, 2u, 0u, 1u, 0u, 3u, 0, 0) == 0);
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 2u, 0u, 1u, 1u, 3u, 0, 0) == 0); /* AF-C 静音 */
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 2u, 0u, 0u, 0u, 3u, 0, 0) == 1); /* AUDIO_SIGNALS_ON */
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 2u, 0u, 3u, 0u, 3u, 0, 0) == 0);
        TEST_ASSERT(g5_audio_af_beep_should_play(3u, 0u, 2u, 2u, 0u, 1u, 0u, 5u, 1, 0) == 0);
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 3u, 1u, 1u, 0u, 3u, 0, 0) == 0); /* 视频模式 */
        TEST_ASSERT(g5_audio_af_beep_should_play(1u, 0u, 0u, 2u, 0u, 1u, 0u, 3u, 0, 1) == 0); /* 原生已播 */

        uint8_t a0202[12];
        memset(a0202, 0, sizeof(a0202));
        a0202[2] = 0x02u; a0202[3] = 0x02u; a0202[8] = 0x07u;
        TEST_ASSERT(g5_sanitize_audio_0202_inplace(a0202, 12u) == 1);
        TEST_ASSERT(a0202[8] == 0x03u);
        TEST_ASSERT(g5_sanitize_audio_0202_inplace(a0202, 12u) == 0);
        a0202[8] = 0x04u;
        TEST_ASSERT(g5_sanitize_audio_0202_inplace(a0202, 16u) == 0);
        TEST_ASSERT(a0202[8] == 0x04u);

        uint8_t low_rows[6 * G4MENU_ISO_OPT_STRIDE];
        memset(low_rows, 0, sizeof(low_rows));
        for (uint32_t i = 2u; i <= 5u; ++i) {
            uint8_t *r = low_rows + i * G4MENU_ISO_OPT_STRIDE;
            uint32_t id = 0x04d9u + i, val = (i <= 3u) ? 2u : 3u;
            r[G4MENU_OPT_OFF_MODEL_SLOT0] = 1u;
            memcpy(r, &id, sizeof(id));
            memcpy(r + G4MENU_ISO_OPT_VAL_OFF, &val, sizeof(val));
            r[G4MENU_OPT_OFF_MODEL_SLOT0 + 3u] = 1u;
        }
        TEST_ASSERT(g4menu_sync_low_iso_rows(low_rows, 6u, 0x04d9u, 4u, 0) == 4);
        TEST_ASSERT(low_rows[2 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(low_rows[4 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(g4menu_sync_low_iso_rows(low_rows, 6u, 0x04d9u, 16u, 0) == 4);
        TEST_ASSERT(g4menu_patch_iso_opt_table_slot2(low_rows, 6u, G4MENU_ISO_MAX_ENUM_STILL_UNLOCK, 0) == 0);
        TEST_ASSERT(low_rows[2 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);
        TEST_ASSERT(low_rows[4 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);
    }
}

static int mock_ns24_ok(uint32_t qid, void *msg)
{
    uint32_t *words = (uint32_t *)msg;
    TEST_ASSERT(qid == 0x013e8402u && words[0] == 0x24u && words[1] == 0u);
    return 0;
}

static int mock_ble_reply(uint32_t qid, void *msg)
{
    TEST_ASSERT(qid == 0x01a00581u);
    uint32_t *words = (uint32_t *)msg;
    words[1] = words[2];
    return words[2] == 0x80000000u ? -1 : 0;
}

static int mock_p2_ns_ble_sync(uint32_t qid, void *msg)
{
    uint32_t *u32 = (uint32_t *)msg;
    uint8_t  *b   = (uint8_t *)msg;
    if (qid == 0x013e8402u) {
        if (u32[0] == 0x21u) {
            /* 四代按 msg+9 读频段 */
            u32[1] = 0u;
            return (b[9] == 1u || b[9] == 2u) ? 0 : -1;
        }
        if (u32[0] == 0x22u) {
            b[9] = 2u;
            u32[1] = 0u;
            return 0;
        }
        if (u32[0] == 0x1bu) {
            u32[1] = 0u;
            memcpy(b + 8, "p2p0", 5u);
            return 0;
        }
    }
    if (qid == 0x01a00581u) {
        u32[1] = 0x80040001u; /* 模拟四代对五代新增 GATT 子属性返回错误 */
        return 0;
    }
    return -1;
}

static int mock_p2_mac_provider(void *gcm_this, char out[18])
{
    (void)gcm_this;
    memcpy(out, "AA:BB:CC:DD:EE:FF", 18u);
    return 1;
}

static void test_phase2_port_fixes_and_enhancements(void)
{
    /* 1. P1-1: 双编码器 MyDial / KeyDial 可分配表 vidx=4 -> vidx=2 同步 */
    uint8_t *mydial_tbl = (uint8_t *)calloc(1u, 0x400u);
    uint8_t *keydial_tbl = (uint8_t *)calloc(1u, 0x400u);
    TEST_ASSERT(mydial_tbl != NULL && keydial_tbl != NULL);

    *(uint32_t *)(mydial_tbl + 0u) = 1u;
    *(uint32_t *)(mydial_tbl + 4u + 8u) = 1u;
    *(uint32_t *)(mydial_tbl + 4u + 0x14u) = 2u;
    uint8_t *md_r0 = mydial_tbl + 0x1cu;
    uint8_t *md_r1 = mydial_tbl + 0x1cu + 0x3cu;
    md_r0[28] = 1u; md_r0[30] = 2u; md_r0[32] = 3u;
    TEST_ASSERT(g4optics_copy_mydial_assign_table(mydial_tbl, 0) == 1);
    TEST_ASSERT(md_r0[18] == 1u && md_r0[20] == 2u && md_r0[22] == 3u);
    TEST_ASSERT((md_r1[18] | md_r1[19] | md_r1[20]) == 0u);

    *(uint32_t *)(keydial_tbl + 0u) = 1u;
    *(uint32_t *)(keydial_tbl + 4u + 8u) = 1u;
    *(uint32_t *)(keydial_tbl + 4u + 0x14u) = 2u;
    uint8_t *kd_r0 = keydial_tbl + 0x1cu;          /* 自定义拨轮行 + want_key=1 */
    uint8_t *kd_r1 = keydial_tbl + 0x1cu + 0x90u; /* 仅拨轮列 [2,4,8,10]，不碰普通键列 */
    *(uint32_t *)kd_r0 = 0x049fu;
    kd_r0[60 + 2] = 1u; kd_r0[60 + 6] = 1u; kd_r0[60 + 12] = 1u;
    *(uint32_t *)kd_r1 = 0x0010u; /* 非 want_key_fid */
    kd_r1[60 + 1] = 7u; kd_r1[60 + 2] = 1u; kd_r1[60 + 8] = 1u;
    int kd_cnt = 0, kk_cnt = 0;
    g4optics_copy_keydial_assign_table(keydial_tbl, g4optics_want_zve1_key_fid, 0, &kd_cnt, &kk_cnt);
    TEST_ASSERT(kd_cnt == 2 && kk_cnt == 1);
    TEST_ASSERT(kd_r0[32 + 2] == 1u && kd_r0[32 + 6] == 1u && kd_r0[32 + 12] == 1u);
    TEST_ASSERT(kd_r1[32 + 1] == 0u && kd_r1[32 + 2] == 1u && kd_r1[32 + 8] == 1u);
    free(mydial_tbl);
    free(keydial_tbl);

    /* 2. P1-1: ISO AUTO 最小快门 0x0164 五表解锁（保持 1/64000..1/8000 k=1..4 隐藏，保护 Auto +0x18 图标 ID） */
    uint8_t fdesc[0x74];
    uint8_t *ch23 = (uint8_t *)calloc(23u, 0x70u);
    uint8_t *sub5 = (uint8_t *)calloc(5u, 0x44u);
    TEST_ASSERT(ch23 != NULL && sub5 != NULL);
    memset(fdesc, 0, sizeof(fdesc));
    *(uint32_t *)(fdesc + 0x38u) = 23u;
    *(uint32_t *)(fdesc + 0x44u) = 0x0505u;
    for (uint32_t k = 0u; k < 23u; k++) {
        *(uint32_t *)(ch23 + (size_t)k * 0x70u) = 0x0569u + k;
    }
    for (uint32_t s = 0u; s < 5u; s++) {
        uint8_t *sp = sub5 + (size_t)s * 0x44u;
        *(uint32_t *)(sp + 0x00u) = 0x01bbu + s;
        *(uint32_t *)(sp + 0x18u) = 0x02009900u + s; /* w6 图标资源 ID 哨兵 */
        *(uint32_t *)(sp + 0x2cu) = 0x12345678u;
    }
    int mw = g4menu_patch_minss_0164_tables(fdesc, ch23, sub5, 0x1111u, 0x2222u, 0x3333u, 0);
    TEST_ASSERT(mw == 29);
    TEST_ASSERT(fdesc[0x28u] == 1u && fdesc[0x2au] == 1u && *(uint32_t *)(fdesc + 0x4cu) == 0x1111u);
    TEST_ASSERT(ch23[0x1au] == 1u && *(uint32_t *)(ch23 + 0x38u) == 0x1111u); /* k=0 Auto */
    for (uint32_t k = 1u; k <= 4u; k++) {
        uint8_t *ip = ch23 + (size_t)k * 0x70u;
        TEST_ASSERT(ip[0x18u] == 0u && ip[0x1au] == 0u && *(uint32_t *)(ip + 0x38u) == 0x2222u);
    }
    for (uint32_t k = 5u; k < 23u; k++) {
        uint8_t *ip = ch23 + (size_t)k * 0x70u;
        TEST_ASSERT(ip[0x1au] == 1u && *(uint32_t *)(ip + 0x38u) == 0x1111u &&
                    *(uint32_t *)(ip + 0x5cu) == 0x3333u && *(uint32_t *)(ip + 0x60u) == 0u);
    }
    for (uint32_t s = 0u; s < 5u; s++) {
        uint8_t *sp = sub5 + (size_t)s * 0x44u;
        TEST_ASSERT(sp[0x0cu] == 1u && sp[0x17u] == 1u);
        TEST_ASSERT(*(uint32_t *)(sp + 0x18u) == (0x02009900u + s)); /* +0x18 严禁被覆盖 */
        TEST_ASSERT(*(uint32_t *)(sp + 0x28u) == 0x1111u && *(uint32_t *)(sp + 0x2cu) == 0x3333u);
    }
    free(ch23);
    free(sub5);

    /* 3. P1-2: 5GHz NVRAM 读覆写层 + 缺失 ODL + NetService 0x013e8402 + BLE 0x01a00581 */
    g4wls_reset_state_for_test();
    g4backup_set_nvram_overlay_cbs(g4wls_backup_read_overlay_cb, g4wls_backup_write_overlay_cb);
    uint8_t nbuf[8];
    memset(nbuf, 0, sizeof(nbuf));
    TEST_ASSERT(g4backup_hook_read(0x00a5000bu, nbuf) == 1 && nbuf[0] == 5u);
    TEST_ASSERT(g4backup_hook_read(0x00a5000cu, nbuf) == 1 && nbuf[0] == 5u);
    TEST_ASSERT(g4backup_hook_read(0x02cf0005u, nbuf) == 1 && nbuf[0] == 1u);
    TEST_ASSERT(g4backup_hook_read(0x013e003au, nbuf) == 1 && nbuf[0] == 1u);
    TEST_ASSERT(g4backup_hook_read(0x013e0022u, nbuf) == 2 && nbuf[0] == 1u && nbuf[1] == 6u);
    TEST_ASSERT(g4backup_hook_read(0x020005d3u, nbuf) == 4 && nbuf[0] == 0u);
    /* 切换至 5GHz 后，0x013e0022 自动返回 ch=149 且 0x020005d3=1 */
    uint8_t band_wr[2] = { 2u, 0xffu };
    TEST_ASSERT(g4backup_hook_write(0x013eu, 0x013e0061u, band_wr) == 0);
    TEST_ASSERT(g4backup_hook_read(0x013e0022u, nbuf) == 2 && nbuf[0] == 2u && nbuf[1] == 149u);
    TEST_ASSERT(g4backup_hook_read(0x020005d3u, nbuf) == 4 && nbuf[0] == 1u);
    TEST_ASSERT(g4wls_lookup_nvram_override(0x02cf9999u, nbuf, sizeof(nbuf)) == 0);
    {
        const char *path = "/tmp/astra_band_restore_test.bin";
        (void)unlink(path);
        g4backup_set_store_path(path);
        uint32_t sel = 1u;
        TEST_ASSERT(g4backup_hook_write(0x0200u, 0x020005d3u, &sel) == 0);
        TEST_ASSERT(!g4backup_dirty);
        uint8_t native_band[4] = {0u, 0xa5u, 0x5au, 0xffu};
        TEST_ASSERT(g4backup_hook_read(G4BACKUP_BKID_WIFI_BAND, native_band) == 1);
        TEST_ASSERT(native_band[0] == 1u && native_band[1] == 0xa5u &&
                    native_band[2] == 0x5au && native_band[3] == 0xffu);
        uint8_t tmp_band[2] = {1u, 6u};
        TEST_ASSERT(g4backup_hook_write_vsize(0x013eu, 0x013e0022u, tmp_band, 1u) == -1);
        TEST_ASSERT(g4backup_hook_write_vsize(0x013eu, 0x013e0022u, tmp_band, 2u) == 0);
        TEST_ASSERT(g4wls_get_wifi_band() == 1u);
        TEST_ASSERT(g4backup_hook_read(0x020005d3u, nbuf) == 4 && nbuf[0] == 1u);
        /* Simulate the previous on-disk 4-byte entry, then reload it. */
        pthread_mutex_lock(&g4backup_lock);
        g4backup_kv_entry_t *legacy = g4backup_kv_find_locked(0u, G4BACKUP_BKID_WIFI_BAND);
        TEST_ASSERT(legacy && legacy->size == 1u && sizeof(legacy->inline_val) >= 4u);
        memcpy(legacy->inline_val, &sel, sizeof(sel));
        legacy->size = 4u;
        g4backup_dirty = 1;
        ++g4backup_dirty_gen;
        pthread_mutex_unlock(&g4backup_lock);
        TEST_ASSERT(g4backup_flush_if_dirty() == 0);
        g4backup_set_store_path(path);
        g4wls_restore_band_preference();
        TEST_ASSERT(g4wls_get_wifi_band() == 2u);
        TEST_ASSERT(g4backup_hook_read(G4BACKUP_BKID_WIFI_BAND, native_band) == 1);
        TEST_ASSERT(native_band[0] == 1u && native_band[1] == 0xa5u);
        sel = 0;
        TEST_ASSERT(g4backup_hook_write(0x02cfu, G4BACKUP_BKID_WIFI_BAND, &sel) == 0);
        g4backup_set_store_path(path);
        g4wls_restore_band_preference();
        TEST_ASSERT(g4wls_get_wifi_band() == 1u);
        (void)unlink(path);
    }
    g4backup_set_nvram_overlay_cbs(NULL, NULL);

    TEST_ASSERT(g4wls_is_missing_odl_prg(0x0171u) == 1 && g4wls_is_missing_odl_prg(0x0300u) == 1);
    TEST_ASSERT(g4wls_is_missing_odl_prg(0x019fu) == 1 && g4wls_is_missing_odl_prg(0x0001u) == 0);
    TEST_ASSERT(g4wls_is_missing_odl_prg(0x0169u) == 0);

    uint32_t odl_msg[4] = { 0x00940021u, 0x019fu, 99u, 88u };
    TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x0094016au, odl_msg, mock_p2_ns_ble_sync) == 0);
    TEST_ASSERT(odl_msg[0] == 0u && odl_msg[1] == 0u);

    g4net_reset_state_for_test();
    g4net_custom_mac_provider = mock_p2_mac_provider;
    uint8_t ns_msg[64];
    memset(ns_msg, 0, sizeof(ns_msg));
    uint32_t *ns_u32 = (uint32_t *)ns_msg;
    ns_u32[0] = 0x26u; ns_u32[1] = 99u;
    TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns_msg, mock_p2_ns_ble_sync) == 0);
    TEST_ASSERT(ns_u32[1] == 0u && strcmp((const char *)(ns_msg + 8), "AA:BB:CC:DD:EE:FF") == 0);
    memset(ns_msg, 0, sizeof(ns_msg));
    ns_u32[0] = 0x21u; ns_u32[3] = 1u;
    TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns_msg, mock_p2_ns_ble_sync) == 0);
    TEST_ASSERT(ns_msg[9] == 1u && g4wls_get_wifi_band() == 1u);
    memset(ns_msg, 0, sizeof(ns_msg));
    ns_u32[0] = 0x22u;
    TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns_msg, mock_p2_ns_ble_sync) == 0);
    TEST_ASSERT(ns_u32[3] == 2u);
    memset(ns_msg, 0, sizeof(ns_msg));
    ns_u32[0] = 0x1fu;
    TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns_msg, mock_p2_ns_ble_sync) == 0);
    TEST_ASSERT(ns_u32[0] == 0x1fu && strcmp((const char *)(ns_msg + 8), "p2p0") == 0);
    g4net_reset_state_for_test();

    TEST_ASSERT(g4wls_should_bypass_ble_01a00581(3u, 8u) == 1);
    TEST_ASSERT(g4wls_should_bypass_ble_01a00581(3u, 7u) == 0);
    TEST_ASSERT(g4wls_should_bypass_ble_01a00581(9u, 0u) == 1);
    TEST_ASSERT(g4wls_should_bypass_ble_01a00581(0x00020000u, 0u) == 1);
    TEST_ASSERT(g4wls_should_bypass_ble_01a00581(0x1000000cu, 0u) == 1);
    uint32_t ble_msg[4] = { 3u, 1u, 0u, 2u };
    TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x01a00581u, ble_msg, mock_p2_ns_ble_sync) == 0);
    TEST_ASSERT(ble_msg[1] == 0u); /* 容忍四代不支持 GATT 属性清零 */

    const uint32_t cases[][4] = {
        {3,2,0x80040001u,0}, {3,6,17,0}, {3,6,4,4}, {3,2,17,17},
        {0x10005,1,4,0}, {0x10005,3,4,0}, {0x10005,8,4,0}, {0x10005,9,4,0},
        {0x10005,2,4,4}, {0x10005,8,17,17}, {0x10005,8,0x99,0x99},
        {0x10000000,1,4,4}, {3,6,0x80000000u,0x80000000u}
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        uint32_t words[4] = {cases[i][0],0,cases[i][2],cases[i][1]};
        int result = g4wls_process_ble_01a00581(words, mock_ble_reply);
        TEST_ASSERT(result == (cases[i][2] == 0x80000000u ? -1 : 0));
        TEST_ASSERT(words[1] == cases[i][3]);
    }

    /* 4. P1-3: 休眠息屏 S1/S2 唤醒防盲拍 + 480ms 守卫 + 重力传感器 0x13000001 双写 */
    g4pwr_reset_wake_orient_for_test();
    __atomic_store_n(&g4pwr_panel_sleeping, 1u, __ATOMIC_RELEASE);
    int32_t st = 1;
    uint32_t prev_st = 0u, ex = 0u, rep = 0u;
    int trig = 0;
    /* 息屏态按下 S2 -> 触发唤醒 + 吞掉防盲拍 + 布防 480ms 守卫 */
    TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev_st, &ex, &rep, 0x0u, 1000ULL, &trig) == 1);
    TEST_ASSERT(trig == 1 && g4pwr_wake_guard_until_ms == 1480ULL);
    __atomic_store_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_RELEASE);
    st = 0;
    TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev_st, &ex, &rep, 0x0u, 1100ULL, &trig) == 1);
    /* 480ms 守卫期内再次 S2 按下仍被吞掉 */
    st = 1;
    TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev_st, &ex, &rep, 0x0u, 1300ULL, &trig) == 1);
    /* 守卫过期且已抬起，S2 正常放行 */
    st = 0;
    (void)g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev_st, &ex, &rep, 0x0u, 1500ULL, &trig);
    st = 1;
    TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev_st, &ex, &rep, 0x0u, 1550ULL, &trig) == 0);

    /* 重力传感器 0x13000001: 辅助归一化函数保留，但 filter 已回退为原厂透传（避免重复旋转） */
    TEST_ASSERT(g4pwr_normalize_roll_status(0x7ffffff1u) == 0u);
    TEST_ASSERT(g4pwr_normalize_roll_status(0x00060001u) == 1u);
    TEST_ASSERT(g4pwr_normalize_roll_status(0x00010006u) == 6u);
    st = (int32_t)0x00060008u; prev_st = 0x10001u; ex = 0x10006u; rep = 3u;
    TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x13000001u, &st, &prev_st, &ex, &rep, 0xbbu, 2000ULL, &trig) == 0);
    TEST_ASSERT(st == (int32_t)0x00060008u && prev_st == 0x10001u && ex == 0x10006u && rep == 3u);

    /* 4b. callback_power_save 索引与合法值回归 + 关机态隔离护栏 */
    {
        int skip = 0, clamped = 0;
        uint32_t pm_m4[5]  = { 2u, 4u, 0u, 0u, 4u };
        uint32_t pm_lv4[5] = { 2u, 2u, 4u, 0u, 0u };
        uint32_t pm_m1[5]  = { 2u, 1u, 0u, 0u, 0u };
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_m4, 0, 0, &skip, &clamped) == 0);
        TEST_ASSERT(skip == 0 && clamped == 0 && pm_m4[1] == 4u && pm_m4[4] == 4u);
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_lv4, 0, 0, &skip, &clamped) == 0);
        TEST_ASSERT(skip == 0 && clamped == 0 && pm_lv4[1] == 2u && pm_lv4[2] == 4u);
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_m1, 0, 0, &skip, &clamped) == 0);
        TEST_ASSERT(skip == 0 && clamped == 0 && pm_m1[1] == 1u);

        uint32_t pm_bad_m0[5]  = { 2u, 0u, 0u, 0u, 0u };
        uint32_t pm_bad_m5[5]  = { 2u, 5u, 0u, 0u, 0u };
        uint32_t pm_bad_lv0[5] = { 2u, 2u, 0u, 0u, 0u };
        uint32_t pm_bad_lv5[5] = { 2u, 4u, 0u, 0u, 5u };
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_bad_m0, 0, 0, &skip, &clamped) == 1 && clamped == 1 && pm_bad_m0[1] == 1u && pm_bad_m0[2] == 1u);
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_bad_m5, 0, 0, &skip, &clamped) == 1 && clamped == 1 && pm_bad_m5[1] == 1u && pm_bad_m5[2] == 1u);
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_bad_lv0, 0, 0, &skip, &clamped) == 1 && clamped == 1 && pm_bad_lv0[1] == 2u && pm_bad_lv0[2] == 1u);
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_bad_lv5, 0, 0, &skip, &clamped) == 1 && clamped == 1 && pm_bad_lv5[1] == 4u && pm_bad_lv5[4] == 1u);

        uint32_t pm_usb[5] = { 2u, 4u, 0u, 0u, 4u };
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_usb, 1, 0, &skip, &clamped) == 1 && skip == 1 && clamped == 0);
        TEST_ASSERT(g4pwr_sanitize_cb_pwrsave_msg(pm_usb, 1, 1, &skip, &clamped) == 0 && skip == 0 && clamped == 0 && pm_usb[1] == 4u);

        __atomic_store_n(&g4pwr_panel_sleeping, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_panel_dimmed, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_menu_ps_active, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_wake_fb_due_ms, 3100ULL, __ATOMIC_RELEASE);
        g4pwr_set_poweroff_active(1, 3000ULL);
        TEST_ASSERT(g4pwr_is_sleeping() == 0);
        TEST_ASSERT(g4pwr_is_poweroff_active_at(3500ULL) == 1);
        st = 1; trig = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev_st, &ex, &rep, 0x0u, 3500ULL, &trig) == 0);
        TEST_ASSERT(trig == 0);
        TEST_ASSERT(g4pwr_is_poweroff_active_at(3000ULL + G4PWR_POWEROFF_GUARD_MS + 1ULL) == 0);
        g4pwr_set_poweroff_active(1, 4000ULL);
        g4pwr_set_poweroff_active(0, 4100ULL);
        TEST_ASSERT(g4pwr_is_poweroff_active_at(4100ULL) == 0);
        __atomic_store_n(&g4pwr_panel_sleeping, 1u, __ATOMIC_RELEASE);
        st = 1; trig = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev_st, &ex, &rep, 0x0u, 4200ULL, &trig) == 1);
        TEST_ASSERT(trig == 1);
        g4pwr_reset_wake_orient_for_test();
    }

    /* 5. 配置项 wifi_5ghz_unlock & wake_orient_fix 解析校验 */
    g4astra_cfg_t p2cfg;
    g4astra_cfg_set_defaults(&p2cfg);
    TEST_ASSERT(p2cfg.wifi_5ghz_unlock == 1 && p2cfg.wake_orient_fix == 1);
    const char *p2ini = "wifi_5ghz_unlock=0\nwake_orient_fix=0\n";
    g4astra_cfg_parse_buf(&p2cfg, p2ini, strlen(p2ini));
    TEST_ASSERT(p2cfg.wifi_5ghz_unlock == 0 && p2cfg.wake_orient_fix == 0);
}

typedef struct {
    g4cal_hw_t slot0;
    g4cal_hw_t src0;
    uint32_t   sel;
    uint32_t   dirty_slot;
    uint8_t    dirty_flag;
    uint32_t   write_cnt;
} test_p3_vph_mem_t;

static void test_p3_seed_identity_hw(g4cal_hw_t *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw->mtx_a[0] = 512u;
    hw->mtx_a[4] = 512u;
    hw->mtx_a[8] = 512u;
    for (uint32_t ch = 0u; ch < 3u; ++ch) {
        for (uint32_t i = 0u; i < 33u; ++i) {
            hw->lut_ch[ch][i] = (uint16_t)((i * 2047u) / 32u);
        }
    }
}

static int test_p3_vph_read(void *ud, uint32_t paddr, void *out, size_t len)
{
    test_p3_vph_mem_t *m = (test_p3_vph_mem_t *)ud;
    if (paddr == G4CAL_PA_SLOT0_LUT + 2u && len == 2u) {
        memcpy(out, &m->slot0.lut_ch[0][1], len);
        return 0;
    }
    if (paddr == (G4CAL_PA_SLOT0_MTX + 0x2Au) && len == 18u) { memcpy(out, m->slot0.mtx_a, 18u); return 0; }
    for (uint32_t ch = 0u; ch < 3u; ++ch) {
        if (paddr == (G4CAL_PA_SLOT0_LUT + ch * 0x50u) && len == 66u) {
            memcpy(out, m->slot0.lut_ch[ch], 66u); return 0;
        }
        if (paddr == (g4cal_vph_srcs[0].lut_pa + ch * 0x50u) && len == 66u) {
            memcpy(out, m->src0.lut_ch[ch], 66u); return 0;
        }
    }
    if (paddr == (g4cal_vph_srcs[0].mtx_pa + 0x2Au) && len == 18u) { memcpy(out, m->src0.mtx_a, 18u); return 0; }
    if (paddr == G4CAL_PA_ACTIVE_SEL && len == 4u) { memcpy(out, &m->sel, 4u); return 0; }
    if (paddr == G4CAL_PA_DIRTY_SLOT && len == 4u) { memcpy(out, &m->dirty_slot, 4u); return 0; }
    if (paddr == G4CAL_PA_DIRTY_FLAG && len == 1u) { memcpy(out, &m->dirty_flag, 1u); return 0; }
    return -1;
}

static int test_p3_vph_write(void *ud, uint32_t paddr, const void *data, size_t len)
{
    test_p3_vph_mem_t *m = (test_p3_vph_mem_t *)ud;
    m->write_cnt++;
    if (paddr == (G4CAL_PA_SLOT0_MTX + 0x2Au) && len == 18u) { memcpy(m->slot0.mtx_a, data, 18u); return 0; }
    for (uint32_t ch = 0u; ch < 3u; ++ch) {
        if (paddr == (G4CAL_PA_SLOT0_LUT + ch * 0x50u) && len == 66u) {
            memcpy(m->slot0.lut_ch[ch], data, 66u); return 0;
        }
        if (paddr == (g4cal_vph_srcs[0].lut_pa + ch * 0x50u) && len == 66u) {
            memcpy(m->src0.lut_ch[ch], data, 66u); return 0;
        }
    }
    if (paddr == (g4cal_vph_srcs[0].mtx_pa + 0x2Au) && len == 18u) { memcpy(m->src0.mtx_a, data, 18u); return 0; }
    if (paddr == G4CAL_PA_DIRTY_SLOT && len == 4u) { memcpy(&m->dirty_slot, data, 4u); return 0; }
    if (paddr == G4CAL_PA_DIRTY_FLAG && len == 1u) { memcpy(&m->dirty_flag, data, 1u); return 0; }
    return -1;
}

static void test_phase3_extras_and_lcd_cal(void)
{
    /* 1. 机背 LCD VPH 校色：纯无 libm 数学、负对比度黑位保护、Slot0+dirty触发与 64 帧自愈 */
    test_p3_vph_mem_t *vm = (test_p3_vph_mem_t *)calloc(1u, sizeof(*vm));
    TEST_ASSERT(vm != NULL);
    test_p3_seed_identity_hw(&vm->slot0);
    test_p3_seed_identity_hw(&vm->src0);
    vm->sel = 0u;
    vm->dirty_slot = 99u;

    g4cal_hw_t built;
    g4cal_prm_t neg_c = { 0, 0, 0, -10, 0 };
    g4cal_build_hw(&vm->slot0, neg_c, &built);
    TEST_ASSERT(built.lut_ch[0][0] == 0u && built.lut_ch[0][32] == 2047u);
    for (uint32_t i = 1u; i < 33u; ++i) {
        TEST_ASSERT(built.lut_ch[0][i] >= built.lut_ch[0][i - 1u]);
    }

    g4cal_reset_for_test();
    g4cal_phys_ops_t cops = { test_p3_vph_read, test_p3_vph_write };
    g4cal_set_phys_ops(&cops, vm);
    g4cal_set_config(G4CAL_PRESET_P3, -5);
    TEST_ASSERT(g4cal_apply_now(1000ULL) == 0);
    TEST_ASSERT(vm->dirty_slot == 0u && vm->dirty_flag == 1u);
    TEST_ASSERT(vm->slot0.mtx_a[0] != 512u && vm->src0.mtx_a[0] == vm->slot0.mtx_a[0]);

    uint32_t wc_before = vm->write_cnt;
    g4cal_poll_frame_tick(16u, 1080ULL); /* 80ms settle 补刷 */
    TEST_ASSERT(vm->write_cnt > wc_before);

    test_p3_seed_identity_hw(&vm->slot0); /* 模拟被固件刷回出厂 Slot0 */
    g4cal_poll_frame_tick(64u, 2000ULL);
    TEST_ASSERT(vm->slot0.mtx_a[0] != 512u); /* 64 帧探活自动恢复校色 */
    g4cal_reset_for_test();
    free(vm);

    /* 2. 34 国语言区域解锁 (仅隐藏拉丁西语 0xb0 与简化英语 0xb1) */
    TEST_ASSERT(g4lang_hook_backup_get_language_dst(0x010d0096u) == 1);
    TEST_ASSERT(g4lang_hook_backup_get_language_dst(0x010d0097u) == 1);
    TEST_ASSERT(g4lang_hook_backup_get_language_dst(G4LANG_BK_LATIN_SPANISH) == 0);
    TEST_ASSERT(g4lang_hook_backup_get_language_dst(G4LANG_BK_SIMPLIFIED_ENGLISH) == 0);

    /* 3. 真实电池百分比强制输出 */
    uint8_t batt_vm[0x50];
    memset(batt_vm, 0, sizeof(batt_vm));
    *(int32_t *)(batt_vm + 0x28u) = 3;
    TEST_ASSERT(g4batt_apply_pct_to_vm(batt_vm, 73, -1, 1) == 1);
    TEST_ASSERT(*(int32_t *)(batt_vm + 0x34u) == 2 && *(int32_t *)(batt_vm + 0x3cu) == 73 && batt_vm[0x42u] == 1u);
    memset(batt_vm, 0, sizeof(batt_vm));
    *(int32_t *)(batt_vm + 0x28u) = 2;
    TEST_ASSERT(g4batt_apply_pct_to_vm(batt_vm, -1, 42, 1) == 1);
    TEST_ASSERT(*(int32_t *)(batt_vm + 0x3cu) == 42 && batt_vm[0x42u] == 1u);
    *(int32_t *)(batt_vm + 0x3cu) = 99;
    TEST_ASSERT(g4batt_apply_pct_to_vm(batt_vm, 50, 50, 0) == 0 && *(int32_t *)(batt_vm + 0x3cu) == 99);
    *(int32_t *)(batt_vm + 0x28u) = 0;
    TEST_ASSERT(g4batt_apply_pct_to_vm(batt_vm, 50, 50, 1) == 0);

    /* 4. 20fps_KaSha.bin 快门音回退映射 */
    char sc1[160], sc2[160];
    TEST_ASSERT(g4media_resolve_beep_sound_path(
        "/usr/share/avsystemsound/20fps_KaSha.bin", sc1, sizeof(sc1), sc2, sizeof(sc2)) == 1);
    TEST_ASSERT(strcmp(sc2, "/usr/share/avsystemsound/Dslr_Emnt_10FPS_Kasha.bin") == 0);

    /* 5. battery_pct / lcd_cal_preset / lcd_cal_temp 有符号解析与 SD 逃生开关 */
    g4astra_cfg_t p3cfg;
    g4astra_cfg_set_defaults(&p3cfg);
    TEST_ASSERT(p3cfg.battery_pct == 1 && p3cfg.lcd_cal_preset == 0 && p3cfg.lcd_cal_temp == 0);
    const char *p3ini = "battery_pct=0\nlcd_cal_preset=2\nlcd_cal_temp=-15\n";
    g4astra_cfg_parse_buf(&p3cfg, p3ini, strlen(p3ini));
    TEST_ASSERT(p3cfg.battery_pct == 0 && p3cfg.lcd_cal_preset == 2 && p3cfg.lcd_cal_temp == -15);
    const char *p3clamp = "lcd_cal_temp=-99\nlcd_cal_preset=9\n";
    g4astra_cfg_parse_buf(&p3cfg, p3clamp, strlen(p3clamp));
    TEST_ASSERT(p3cfg.lcd_cal_temp == -30 && p3cfg.lcd_cal_preset == 5);
    p3ini = "lcd_cal_temp=+99\n";
    g4astra_cfg_parse_buf(&p3cfg, p3ini, strlen(p3ini));
    TEST_ASSERT(p3cfg.lcd_cal_temp == 30);

    char esc_root[128], esc_safe[160], esc_rst[160], esc_ini[160], esc_logs[160], esc_fail[180];
    char esc_state_fail_v2[180], esc_state_fail_cnt[180], esc_astra_dir[160], esc_sd_ini[180];
    snprintf(esc_root, sizeof(esc_root), "/tmp/test_p3_esc_%d", (int)getpid());
    (void)mkdir(esc_root, 0755);
    snprintf(esc_safe, sizeof(esc_safe), "%s/ASTRA_SAFE", esc_root);
    snprintf(esc_rst,  sizeof(esc_rst),  "%s/ASTRA_RESET", esc_root);
    snprintf(esc_ini,  sizeof(esc_ini),  "%s/int.ini", esc_root);
    snprintf(esc_logs, sizeof(esc_logs), "%s/logs", esc_root);
    snprintf(esc_astra_dir, sizeof(esc_astra_dir), "%s/ASTRA", esc_root);
    snprintf(esc_sd_ini, sizeof(esc_sd_ini), "%s/ASTRA/astra.ini", esc_root);
    (void)mkdir(esc_logs, 0755);
    (void)mkdir(esc_astra_dir, 0755);
    snprintf(esc_fail, sizeof(esc_fail), "%s/failcnt", esc_logs);
    snprintf(esc_state_fail_v2, sizeof(esc_state_fail_v2), "%s/fail_v2", esc_root);
    snprintf(esc_state_fail_cnt, sizeof(esc_state_fail_cnt), "%s/fail_count", esc_root);

    FILE *f1 = fopen(esc_safe, "w"); TEST_ASSERT(f1 != NULL); fclose(f1);
    FILE *f2 = fopen(esc_rst,  "w"); TEST_ASSERT(f2 != NULL); fclose(f2);
    FILE *f3 = fopen(esc_fail, "w"); TEST_ASSERT(f3 != NULL); fputs("3\n", f3); fclose(f3);
    FILE *f4 = fopen(esc_state_fail_v2, "w"); TEST_ASSERT(f4 != NULL); fputs("3\n", f4); fclose(f4);
    FILE *f5 = fopen(esc_state_fail_cnt, "w"); TEST_ASSERT(f5 != NULL); fputs("3\n", f5); fclose(f5);
    FILE *f6 = fopen(esc_sd_ini, "w"); TEST_ASSERT(f6 != NULL); fputs("[astra]\nefcs=0\n", f6); fclose(f6);
    g4astra_safe_mode = 0;
    TEST_ASSERT(g4astra_cfg_sync_with_sd_root(esc_root, esc_ini, esc_logs) == 0);
    TEST_ASSERT(g4astra_is_safe_mode() == 1);
    TEST_ASSERT(access(esc_fail, F_OK) != 0);
    TEST_ASSERT(access(esc_state_fail_v2, F_OK) != 0);
    TEST_ASSERT(access(esc_state_fail_cnt, F_OK) != 0);
    TEST_ASSERT(access(esc_ini,  F_OK) == 0);
    /* ASTRA_RESET 当次不得被旧 SD astra.ini 立即覆写 */
    TEST_ASSERT(g4astra_cfg_get_efcs() == 1);
    /* Heartbeat sees the same RESET file after the boot marker was written. */
    FILE *marker = fopen(esc_state_fail_v2, "w");
    TEST_ASSERT(marker != NULL);
    fputs("1\n", marker);
    fclose(marker);
    TEST_ASSERT(g4astra_cfg_sync_with_sd_root(esc_root, esc_ini, esc_logs) == 0);
    TEST_ASSERT(access(esc_state_fail_v2, F_OK) == 0);
    g4sched_fail_cleared = 0u;
    g4sched_mark_boot_fail_accounted();
    TEST_ASSERT(!g4sched_clear_fail_path(100u, "/dev/null/bad-counter"));
    TEST_ASSERT(!g4sched_claim_crash_fail_slot());
    TEST_ASSERT(g4sched_clear_fail_path(100u, esc_state_fail_v2));
    TEST_ASSERT(g4sched_claim_crash_fail_slot());
    TEST_ASSERT(!g4sched_claim_crash_fail_slot());
    (void)unlink(esc_state_fail_v2);
    g4sched_fail_cleared = 0u;
    g4astra_reset_applied = 0;
    g4astra_safe_mode = 0;
    (void)unlink(esc_safe); (void)unlink(esc_rst); (void)unlink(esc_ini); (void)unlink(esc_sd_ini);
    (void)rmdir(esc_astra_dir); (void)rmdir(esc_logs); (void)rmdir(esc_root);

    /* Pitfall #2: 启动已计次后早期崩溃不得重复计次；健康清零后崩溃仅允许计次一次 */
    g4sched_mark_boot_fail_accounted();
    TEST_ASSERT(g4sched_claim_crash_fail_slot() == 0);
    g4sched_boot_fail_accounted = 0;
    TEST_ASSERT(g4sched_claim_crash_fail_slot() == 1);
    TEST_ASSERT(g4sched_claim_crash_fail_slot() == 0);
}

static int s_t66_grain = -1;
static int s_t66_cal   = -1;
static int s_t66_tmp   = -1;
static int s_t66_rst   = 0;
static void t66_set_grain(int v) { s_t66_grain = v; }
static void t66_set_cal(int v)   { s_t66_cal = v; }
static void t66_set_tmp(int v)   { s_t66_tmp = v; }
static void t66_reset_all(void)  { s_t66_rst++; }
static uint8_t s_t66_ap_store[1500];
static uint8_t s_t66_ap_cnt = 0u;
static int s_t66_wr_calls = 0;
static uint32_t s_t66_last_wr_id = 0u;
static uintptr_t s_t66_last_wr_sub = 0u;
static int t66_mock_ds_1500(uint32_t id)
{
    return (id == 0x013e005du || id == 0x013e0002u) ? 1500 : ((id == 0x013e005cu) ? 1 : 0);
}
static int t66_mock_bk_write_store(uintptr_t subsys, uint32_t id, const void *ptr)
{
    s_t66_wr_calls++;
    s_t66_last_wr_sub = subsys;
    s_t66_last_wr_id = id;
    if (ptr == NULL) return -1;
    if (id == 0x013e005du) {
        memcpy(s_t66_ap_store, ptr, 1500u);
        return 1500;
    }
    if (id == 0x013e005cu) {
        s_t66_ap_cnt = *(const uint8_t *)ptr;
        return 1;
    }
    return -1;
}
static int t66_mock_bk_read_store(uint32_t id, void *buf)
{
    if (buf == NULL) return -1;
    if (id == 0x013e005du) {
        memcpy(buf, s_t66_ap_store, 1500u);
        return 1500;
    }
    if (id == 0x013e005cu) {
        *(uint8_t *)buf = s_t66_ap_cnt;
        return 1;
    }
    return -1;
}
static int t66_mock_bk_read_1500(uint32_t id, void *buf)
{
    if (id == 0x013e0002u && buf != NULL) {
        memset(buf, 0xA5, 1500u);
        return 1500;
    }
    return -1;
}

/* ---- Tests 79/81/82 file-scope mocks (ISO C / Clang compatible) ---- */
static int s_t79_probe_calls = 0;
static int s_t79_open_calls  = 0;
static int s_t79_close_calls = 0;
static int s_t79_sleep_calls = 0;
static int s_t79_mode        = 0;

static int t79_mock_mmca_probe(const char *dev, uint64_t *out_bytes, int *out_stage)
{
    (void)dev;
    s_t79_probe_calls++;
    if (s_t79_open_calls == 0) {
        if (out_stage) *out_stage = 1;
        return -ENXIO;
    }
    if (s_t79_mode == 1) {
        if (out_stage) *out_stage = 2;
        if (out_bytes) *out_bytes = 513ULL;
        return -EINVAL;
    }
    if (out_stage) *out_stage = 2;
    if (out_bytes) *out_bytes = 64ULL * 1024ULL * 1024ULL * 1024ULL;
    return 0;
}
static int t79_mock_mmca_open(const char *dev, uint32_t flags, void **out_handle)
{
    (void)dev; (void)flags;
    s_t79_open_calls++;
    if (out_handle) *out_handle = (void *)0xdeadbeefu;
    return 0;
}
static int t79_mock_mmca_close(void *handle)
{
    TEST_ASSERT(handle == (void *)0xdeadbeefu);
    s_t79_close_calls++;
    return 0;
}
static void t79_mock_mmca_sleep(unsigned int usec)
{
    (void)usec;
    s_t79_sleep_calls++;
}

static uint8_t s_t81_pf2_f1[G4LIRO_ZPLOOK_HDR_SIZE + 2u * G4LIRO_ZPLOOK_ENTRY_V1_CRC + 4u];
static uint8_t s_t81_pf2_f2[G4LIRO_ZVLOOK_HDR_SIZE + 1u * G4LIRO_ZVLOOK_ENTRY_V2 + 4u];
static int     s_t81_pf2_mounted  = 1;
static int     s_t81_pf2_find_dir = 0;
static int     s_t81_pf2_find_idx = 0;
static size_t  s_t81_pf2_fd_pos[3] = { 0u, 0u, 0u };

static int t81_mock_pf2_mounted(uint8_t drv) { return (drv == (uint8_t)'A') ? s_t81_pf2_mounted : 0; }
static int t81_mock_pf2_find_first(const char *pat, uint32_t attr, void *dstat)
{
    (void)attr;
    uint8_t *ds = (uint8_t *)dstat;
    if (strcmp(pat, "A:/ZVP/*.ZPL*") == 0) {
        s_t81_pf2_find_dir = 1; s_t81_pf2_find_idx = 0;
        const char *nm = "SUBDIR.ZPL";
        memcpy(ds, &nm, sizeof(nm));
        ds[0x26u] = 0x10u;
        return 0;
    }
    if (strcmp(pat, "A:/PRIVATE/SONY/PRO/LUT/*.*") == 0) {
        s_t81_pf2_find_dir = 2; s_t81_pf2_find_idx = 0;
        const char *nm = "02_pro.zvl";
        memcpy(ds, &nm, sizeof(nm));
        ds[0x26u] = 0x20u;
        return 0;
    }
    return -1;
}
static int t81_mock_pf2_find_next(void *dstat)
{
    uint8_t *ds = (uint8_t *)dstat;
    if (s_t81_pf2_find_dir == 1 && s_t81_pf2_find_idx == 0) {
        s_t81_pf2_find_idx = 1;
        const char *nm = "01_cine.zpl";
        memcpy(ds, &nm, sizeof(nm));
        ds[0x26u] = 0x20u;
        return 0;
    }
    return -1;
}
static int t81_mock_pf2_open(const char *path, uint32_t *out_fd, uint32_t mode)
{
    (void)mode;
    if (strcmp(path, "A:/ZVP/01_cine.zpl") == 0) {
        *out_fd = 1u; s_t81_pf2_fd_pos[1] = 0u; return 0;
    }
    if (strcmp(path, "A:/PRIVATE/SONY/PRO/LUT/02_pro.zvl") == 0) {
        *out_fd = 2u; s_t81_pf2_fd_pos[2] = 0u; return 0;
    }
    return -1;
}
static int t81_mock_pf2_read(uint32_t fd, void *buf, uint32_t len)
{
    const uint8_t *src = (fd == 1u) ? s_t81_pf2_f1 : ((fd == 2u) ? s_t81_pf2_f2 : NULL);
    size_t total = (fd == 1u) ? sizeof(s_t81_pf2_f1) : ((fd == 2u) ? sizeof(s_t81_pf2_f2) : 0u);
    if (!src || s_t81_pf2_fd_pos[fd] >= total) return 0;
    size_t avail = total - s_t81_pf2_fd_pos[fd];
    size_t take = (len < avail) ? (size_t)len : avail;
    memcpy(buf, src + s_t81_pf2_fd_pos[fd], take);
    s_t81_pf2_fd_pos[fd] += take;
    return (int)take;
}
static int t81_mock_pf2_close(uint32_t fd) { (void)fd; return 0; }

static int s_t82_act = -1;
static const char *t82_mock_title(void) { return g4input_tp_cal_get_title(61000ULL); }
static int t82_mock_armed(void) { return g4input_tp_cal_is_armed(); }
static void t82_mock_set(int start)
{
    s_t82_act = start;
    if (start) g4input_tp_cal_arm(61000ULL);
    else g4input_tp_cal_cancel();
}

static int      g_mock_addchar_cnt_87 = 0;
static uint16_t g_mock_addchar_uuid_87[8];
static uint16_t g_mock_addchar_perm_87[8];
static uint8_t  g_mock_addchar_prop_87[8];
static int mock_ble_se_add_char_87(void *p_req)
{
    if (p_req && g_mock_addchar_cnt_87 < 8) {
        const uint8_t *r = (const uint8_t *)p_req;
        int idx = g_mock_addchar_cnt_87++;
        memcpy(&g_mock_addchar_uuid_87[idx], r + 0x08u, 2u);
        memcpy(&g_mock_addchar_perm_87[idx], r + 0x18u, 2u);
        g_mock_addchar_prop_87[idx] = r[0x1au];
    }
    return 0;
}
static int mock_ble_se_start_svc_87(void *p_req) { (void)p_req; return 0; }

static int      g_mock_sendind_cnt_87  = 0;
static uint16_t g_mock_sendind_conn_87 = 0u;
static uint16_t g_mock_sendind_attr_87 = 0u;
static uint16_t g_mock_sendind_len_87  = 0u;
static uint8_t  g_mock_sendind_data_87[8];
static uint8_t  g_mock_sendind_cfm_87  = 0u;
static int mock_ble_se_send_ind_87(void *p_req)
{
    if (p_req) {
        const uint8_t *r = (const uint8_t *)p_req;
        g_mock_sendind_cnt_87++;
        memcpy(&g_mock_sendind_conn_87, r + 0x00u, 2u);
        memcpy(&g_mock_sendind_attr_87, r + 0x02u, 2u);
        memcpy(&g_mock_sendind_len_87,  r + 0x04u, 2u);
        memcpy(g_mock_sendind_data_87,  r + 0x06u, sizeof(g_mock_sendind_data_87));
        g_mock_sendind_cfm_87 = r[0x25eu];
    }
    return 0;
}
static int mock_ble_sync_err4_87(uint32_t qid, void *msg)
{
    (void)qid;
    if (msg) ((uint32_t *)msg)[1] = 4u;
    return 0;
}

static void test_custom_menu_tpcal_wizard(void)
{
    const char *bin_p = "/tmp/test_custom_menu_dg2tp.bin";
    const char *tmp_p = "/tmp/test_custom_menu_dg2tp.tmp";
    unlink(bin_p);
    unlink(tmp_p);
    __atomic_store_n(&g4astra_safe_mode, 0, __ATOMIC_RELEASE);
    g4input_tp_cal_reset_state_for_test(bin_p, tmp_p);
    g_g4input_tp_cal_complete_seq = 0u;
    g_g4custom_menu.open = 0;
    g4custommenu_reset_home();

    /* raw 触控坐标映射（dir=3 不翻转）：0,0 -> 0,0；255,255 -> 639,479 */
    uint32_t ux = 999u, uy = 999u;
    g4custommenu_raw_to_ui(0u, 0u, 1u, 1u, &ux, &uy);
    TEST_ASSERT(ux == 0u && uy == 0u);
    g4custommenu_raw_to_ui(255u, 255u, 1u, 1u, &ux, &uy);
    TEST_ASSERT(ux == G4CUSTOM_MENU_W - 1u && uy == G4CUSTOM_MENU_H - 1u);

    /* 打开 -> HOME -> 关闭按钮 */
    TEST_ASSERT(g4custommenu_open(1000ULL) == 1);
    TEST_ASSERT(g4custommenu_is_open() == 1);
    TEST_ASSERT(g4custommenu_get_screen() == G4CM_SCREEN_HOME);
    TEST_ASSERT(g4custommenu_touch_down(590u, 30u, 1000ULL) == 1);
    TEST_ASSERT(g4custommenu_is_open() == 0);

    /* 重新打开 -> 点第一项 -> TPCAL 运行，初始目标左上 */
    TEST_ASSERT(g4custommenu_open(2000ULL) == 1);
    TEST_ASSERT(g4custommenu_touch_down(100u, 150u, 2000ULL) == 1);
    TEST_ASSERT(g4custommenu_is_open() == 1);
    TEST_ASSERT(g4custommenu_get_screen() == G4CM_SCREEN_TPCAL);
    TEST_ASSERT(g4input_tp_cal_is_armed() == 1);
    TEST_ASSERT(g4custommenu_tpcal_progress() == 0u);
    TEST_ASSERT(g4custommenu_tpcal_target_corner() == 0u);
    TEST_ASSERT(strcmp(g4custommenu_tpcal_missing_text(), "四角") == 0);
    TEST_ASSERT(strcmp(g4custommenu_tpcal_prompt(2100ULL), "左上") == 0);

    /* 采到左上后，目标变右上 */
    g_g4input_tp_cal.corner_mask = 0x01u;
    g4custommenu_tick(2200ULL);
    TEST_ASSERT(g4custommenu_tpcal_progress() == 1u);
    TEST_ASSERT(g4custommenu_tpcal_target_corner() == 1u);
    TEST_ASSERT(strcmp(g4custommenu_tpcal_missing_text(), "右上+右下+左下") == 0);
    TEST_ASSERT(strcmp(g4custommenu_tpcal_prompt(2200ULL), "右上") == 0);
    g_g4input_tp_cal.corner_mask = 0x0au; /* 已有右上+左下，缺左上+右下 */
    TEST_ASSERT(strcmp(g4custommenu_tpcal_missing_text(), "左上+右下") == 0);
    g_g4input_tp_cal.corner_mask = 0x01u;

    /* 模拟 DG7-TP 成功采满四角：armed 清零、status=SAVED、完成序号+1 */
    g_g4input_tp_cal.armed = 0u;
    g_g4input_tp_cal.corner_mask = 0u;
    g_g4input_tp_cal.status = G4INPUT_TPCAL_SAVED;
    g_g4input_tp_cal_complete_seq++;
    g4custommenu_tick(5000ULL);
    TEST_ASSERT(g4custommenu_get_screen() == G4CM_SCREEN_DONE);
    TEST_ASSERT(g4custommenu_get_tpcal_result() == G4CM_TPCAL_OK);
    TEST_ASSERT(g4custommenu_tpcal_saved() == 1);
    TEST_ASSERT(strcmp(g4custommenu_tpcal_prompt(5000ULL), "校准完成，已保存") == 0);
    TEST_ASSERT(g4custommenu_touch_down(100u, 100u, 5100ULL) == 1);
    TEST_ASSERT(g4custommenu_is_open() == 0);

    /* 超时：45s 到期自动失败，点击结果页重试重新进入 TPCAL */
    TEST_ASSERT(g4custommenu_open(10000ULL) == 1);
    TEST_ASSERT(g4custommenu_start_tpcal(10000ULL) == 1);
    g4custommenu_tick(10000ULL + G4CUSTOM_MENU_TPCAL_MS);
    TEST_ASSERT(g4input_tp_cal_is_armed() == 0);
    TEST_ASSERT(g4custommenu_get_screen() == G4CM_SCREEN_DONE);
    TEST_ASSERT(g4custommenu_get_tpcal_result() == G4CM_TPCAL_FAILED);
    TEST_ASSERT(strcmp(g4custommenu_tpcal_prompt(56000ULL), "校准未完成，请重试") == 0);
    TEST_ASSERT(g4custommenu_touch_down(100u, 100u, 56010ULL) == 1);
    TEST_ASSERT(g4custommenu_get_screen() == G4CM_SCREEN_TPCAL);
    TEST_ASSERT(g4input_tp_cal_is_armed() == 1);
    g4custommenu_close();
    TEST_ASSERT(g4input_tp_cal_is_armed() == 0);
    TEST_ASSERT(g4custommenu_is_open() == 0);
    unlink(bin_p);
    unlink(tmp_p);
    printf("[PASS 91] 自定义菜单触控校准向导状态机测试通过\n");
}

static void test_custom_menu_render_preview(void)
{
    const char *bin_p = "/tmp/test_custom_menu_render.bin";
    const char *tmp_p = "/tmp/test_custom_menu_render.tmp";
    unlink(bin_p);
    unlink(tmp_p);
    __atomic_store_n(&g4astra_safe_mode, 0, __ATOMIC_RELEASE);
    g4input_tp_cal_reset_state_for_test(bin_p, tmp_p);
    g_g4input_tp_cal_complete_seq = 0u;
    g_g4custom_menu.open = 0;
    g4custommenu_reset_home();
    g_g4cm_render_has_sig = 0;
    g_g4cm_texture_dirty = 1;

    static const char *paths[4] = {
        "/mnt/e/afwdump/cm_preview_home.ppm",
        "/mnt/e/afwdump/cm_preview_tpcal.ppm",
        "/mnt/e/afwdump/cm_preview_done.ppm",
        "/mnt/e/afwdump/cm_preview_battery.ppm"
    };
    const uint16_t *px = g4custommenu_render_pixels();

    TEST_ASSERT(g4custommenu_open(1000ULL) == 1);
    g4custommenu_render_update(1000ULL);
    for (int k = 0; k < 4; ++k) {
        if (k == 1) {
            TEST_ASSERT(g4custommenu_start_tpcal(2000ULL) == 1);
            g_g4input_tp_cal.corner_mask = 0x05u; /* 左上+右下已采 */
            g4custommenu_render_update(2400ULL);
        } else if (k == 2) {
            g_g4input_tp_cal.armed = 0u;
            g_g4input_tp_cal.corner_mask = 0u;
            g_g4input_tp_cal.status = G4INPUT_TPCAL_SAVED;
            g_g4input_tp_cal_complete_seq++;
            g4custommenu_tick(3000ULL);
            g4custommenu_render_update(3000ULL);
        } else if (k == 3) {
            g4custommenu_close();
            TEST_ASSERT(g4custommenu_open(4000ULL) == 1);
            __atomic_store_n(&g4batt_upm_pct, 72, __ATOMIC_RELEASE);
            __atomic_store_n(&g4batt_upm_btyp, 2, __ATOMIC_RELEASE);
            g4pwr_stats_reset();
            g4pwr_stats_tick(5000000ULL);
            TEST_ASSERT(g4custommenu_touch_down(100u, 300u, 5000ULL) == 1);
            TEST_ASSERT(g4custommenu_get_screen() == G4CM_SCREEN_BATTERY);
            g4custommenu_render_update(5000ULL);
        }
        px = g4custommenu_render_pixels();
        uint32_t nonzero = 0u;
        for (uint32_t i = 0u; i < G4CM_W * G4CM_H; ++i) {
            if (px[i] != 0u) nonzero++;
        }
        TEST_ASSERT(nonzero > 10000u);
        FILE *f = fopen(paths[k], "wb");
        TEST_ASSERT(f != NULL);
        fprintf(f, "P6\n%u %u\n255\n", (unsigned)G4CM_W, (unsigned)G4CM_H);
        for (uint32_t i = 0u; i < G4CM_W * G4CM_H; ++i) {
            uint16_t v = px[i];
            uint8_t rgb[3];
            rgb[0] = (uint8_t)(((v >> 12) & 0xfu) * 17u);
            rgb[1] = (uint8_t)(((v >> 8) & 0xfu) * 17u);
            rgb[2] = (uint8_t)(((v >> 4) & 0xfu) * 17u);
            fwrite(rgb, 1u, 3u, f);
        }
        fclose(f);
    }
    g4custommenu_close();
    unlink(bin_p);
    unlink(tmp_p);
    printf("[PASS 92] 自定义菜单软件渲染 HOME/TPCAL/DONE/BATTERY 预览输出通过\n");
}

static void test_power_stats_estimate(void)
{
    g4pwr_stats_reset();
    __atomic_store_n(&g4batt_upm_pct, 80, __ATOMIC_RELEASE);
    g4pwr_stats_tick(1000000ULL);
    TEST_ASSERT(g4pwr_stats_count() == 1u);
    __atomic_store_n(&g4batt_upm_pct, 79, __ATOMIC_RELEASE);
    g4pwr_stats_tick(2800000ULL); /* +1800s, 1% drop -> 2.0%/h */
    TEST_ASSERT(g4pwr_stats_count() == 2u);
    int32_t cur = -1, rate = 0, remain = -1;
    uint32_t samples = 0u, span = 0u;
    TEST_ASSERT(g4pwr_stats_summary(&cur, &samples, &span, &rate, &remain) == 1);
    TEST_ASSERT(cur == 79 && samples == 2u && span == 1800u);
    TEST_ASSERT(rate == 20 && remain == 2370);
    /* 百分比不变且不足30秒：不追加样本 */
    g4pwr_stats_tick(2805000ULL);
    TEST_ASSERT(g4pwr_stats_count() == 2u);
    /* 恢复为未知，避免影响其他测试 */
    __atomic_store_n(&g4batt_upm_pct, -1, __ATOMIC_RELEASE);
    g4pwr_stats_reset();
    printf("[PASS 93] 电池耗电/续航估算 (1%%/30min -> 2.0%%/h, 剩余39h30m) 通过\n");
}

int main(void)
{
    printf("=== 开始运行 g4host_bridge_media.h & g4host_bridge_usb.h (v31 修复版) 单元测试 ===\n");

    /* 1. 空指针保护测试 */
    reset_bridge_state();
    init_bridge_media(0u, 0u);
    TEST_ASSERT(s_tramp_count == 0);
    printf("[PASS 1] 空指针保护\n");

    /* 分配模拟 appFw 虚拟空间 (0x08400000 字节稀疏匿名页, 可读写可执行) */
    size_t map_sz = 0x08400000u;
    uint8_t *fake_app = (uint8_t *)mmap(NULL, map_sz, PROT_READ | PROT_WRITE | PROT_EXEC,
                                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    TEST_ASSERT(fake_app != MAP_FAILED);
    uintptr_t base = (uintptr_t)fake_app;
    g_mock_fake_app_base = base;

    /* 2. 错误签名跳过测试 */
    reset_bridge_state();
    *(uint32_t *)(base + G4MEDIA_OFF_GET_STATUS_CMD_LIT) = 0xdeadbeefu;
    init_bridge_media(base, 0u);
    TEST_ASSERT(s_tramp_count == 0);
    TEST_ASSERT(s_patch_jump_count == 0);
    TEST_ASSERT(*(uint32_t *)(base + G4MEDIA_OFF_GET_STATUS_CMD_LIT) == 0xdeadbeefu);
    printf("[PASS 2] 全签名不匹配安全跳过\n");

    /* 3. 写入真实 ARM Thumb-2 前言签名与字面量，验证全部 16 个跳板与 Patch */
    reset_bridge_state();
    static const uint8_t sig_in_cb[8]      = {0xb0u, 0xb5u, 0x0cu, 0x46u, 0x0du, 0x68u, 0x00u, 0xafu};
    static const uint8_t sig_init_media[8] = {0x2du, 0xe9u, 0xf0u, 0x43u, 0xdfu, 0xb0u, 0x02u, 0xafu};
    static const uint8_t sig_get_info[8]   = {0xf0u, 0xb5u, 0xbfu, 0xb0u, 0x06u, 0x46u, 0x02u, 0xafu};
    static const uint8_t sig_rpc[8]        = {0x2du, 0xe9u, 0xf0u, 0x43u, 0x8du, 0xb0u, 0x05u, 0x46u};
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
    static const uint8_t sig_chk[8]        = {0x03u, 0x68u, 0x80u, 0xb5u, 0x00u, 0xafu, 0x93u, 0xf8u};
    static const uint8_t sig_bne[4]        = {0x0au, 0xd1u, 0x87u, 0xf8u};
    static const uint8_t insn_slot1[4]     = {0x97u, 0xf8u, 0x68u, 0x30u};
    static const uint8_t insn_slot2[4]     = {0x97u, 0xf8u, 0x69u, 0x30u};

    memcpy(fake_app + G4MEDIA_OFF_INFRA_INPUT_CB, sig_in_cb, 8);
    memcpy(fake_app + G4MEDIA_OFF_INIT_MEDIA, sig_init_media, 8);
    memcpy(fake_app + G4MEDIA_OFF_INIT_FLAG_SLOT1_INSN, insn_slot1, 4);
    memcpy(fake_app + G4MEDIA_OFF_INIT_FLAG_SLOT2_INSN, insn_slot2, 4);
    memcpy(fake_app + G4MEDIA_OFF_GET_MEDIA_INFO, sig_get_info, 8);
    memcpy(fake_app + G4MEDIA_OFF_RPC_11000, sig_rpc, 8);
    memcpy(fake_app + G4MEDIA_OFF_RPC_12001, sig_rpc, 8);
    memcpy(fake_app + G4MEDIA_OFF_RPC_12002, sig_rpc, 8);
    memcpy(fake_app + G4MEDIA_OFF_MOUNT, sig_mount, 8);
    memcpy(fake_app + G4MEDIA_OFF_GET_STATUS, sig_status, 8);
    *(uint32_t *)(fake_app + G4MEDIA_OFF_GET_STATUS_CMD_LIT) = G4MEDIA_CMD_GET_STATUS_G5;
    memcpy(fake_app + G4MEDIA_OFF_CMD_11009, sig_11009, 8);
    memcpy(fake_app + G4MEDIA_OFF_CMD_11008, sig_11008, 8);
    memcpy(fake_app + G4MEDIA_OFF_FSYS_MOUNT, sig_fs_mount, 8);
    memcpy(fake_app + G4MEDIA_OFF_FSYS_GET_DRIVE_LETTER, sig_fs_letter, 8);
    memcpy(fake_app + G4MEDIA_OFF_FSYS_GET_DRIVE_INFO, sig_fs_drv, 8);
    memcpy(fake_app + G4MEDIA_OFF_FSYS_GET_DEVICE_INFO, sig_fs_dev, 8);
    memcpy(fake_app + G4MEDIA_OFF_FSYS_GET_FREE_SPACE, sig_fs_free, 8);
    memcpy(fake_app + G4MEDIA_OFF_FSYS_GET_FREE_SPACE2, sig_fs_free2, 8);
    memcpy(fake_app + G4MEDIA_OFF_NOTIFY_MEDIA_STATUS, sig_notify, 8);
    memcpy(fake_app + G4MEDIA_OFF_CHECK_MEDIA_STATUS, sig_chk, 8);
    memcpy(fake_app + G4MEDIA_OFF_ALLOW_REC_BNE, sig_bne, 4);

    init_bridge_media(base, 0x1000u);
    TEST_ASSERT(s_tramp_count == 16);
    TEST_ASSERT(s_patch_jump_count == 1);
    TEST_ASSERT(*(uint32_t *)(fake_app + G4MEDIA_OFF_GET_STATUS_CMD_LIT) == G4MEDIA_CMD_GET_STATUS_G4);
    /* v36 撤回 0x02b8af5e bne->NOP 补丁，保留原厂指令防止走双卡分支 */
    TEST_ASSERT(*(uint16_t *)(fake_app + G4MEDIA_OFF_ALLOW_REC_BNE) == 0xd10au);
    printf("[PASS 3] 16 个跳板装载 (含 InitMedia)、GetStatus 0x11002->0x11003 及 0x02b8af5e 原指令保留通过\n");

    /* 4. QEMU/无 libInfraFsys.so 模式行为验证 (绝不伪造卡，空槽联锁返回 0) */
    g4media_orig_notify_media_status = mock_orig_notify;
    g4media_orig_cmd_11009 = mock_orig_cmd11009;
    uint8_t fake_seq_self[0x400] = {0};
    void *p_seq_self = fake_seq_self;
    TEST_ASSERT(g4media_hook_check_media_status(&p_seq_self) == 0);
    g4media_hook_notify_media_status(fake_seq_self, 0u, 0u);
    TEST_ASSERT(g_mock_notify_slot1 == 0u && fake_seq_self[0x32d] == 0u && fake_seq_self[0x32f] == 0u);
    TEST_ASSERT(g4media_hook_check_media_status(&p_seq_self) == 0);
    g4media_cmd11009_out_t out9;
    uint32_t mid_sd = 0x1000u;
    g4media_hook_cmd_11009(&mid_sd, &out9);
    TEST_ASSERT(out9.status == G4MEDIA_ERR_UNSUPPORTED_G5);
    printf("[PASS 4] QEMU/无 libInfraFsys.so 模式安全透传且 check_media_status 空槽返回 0\n");

    /* 5. 注入四代 Fsys/MediaDetect 模拟环境，验证 InitMedia 跨代属性修正与 Simulate 隔离 */
    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_g4_get_mount_drives;
    g4media_g4_fsys.get_drive_letter = mock_g4_get_drive_letter;
    g4media_g4_fsys.fsys_mount       = mock_g4_fsys_mount;
    g4media_g4_fsys.get_drive_info   = mock_g4_fsys_get_drive_info;
    g4media_g4_fsys.get_device_info  = mock_g4_fsys_get_device_info;
    g4media_g4_fsys.get_free_space   = mock_g4_fsys_get_free_space;
    g4media_custom_input_cb = mock_infra_input_cb;
    g4media_custom_query_inout = mock_query_inout_g4;

    g4media_orig_init_media = mock_orig_init_media_g4;
    g4media_orig_rpc_11000 = mock_orig_rpc_11000;
    g4media_orig_get_media_info = mock_orig_get_media_info_g4;
    g4media_orig_mount = mock_orig_mount_already;
    g4media_orig_get_status = mock_orig_get_status_zero;
    g4media_orig_cmd_11008 = mock_orig_cmd11008;
    g4media_orig_fsys_mount = mock_orig_fsys_mount_g4;
    g4media_orig_fsys_get_drv_letter = mock_orig_fsys_get_drv_letter;

    g4media_hook_init_media();
    g4media_tbl_entry_t *tbl = (g4media_tbl_entry_t *)(fake_app + G4MEDIA_OFF_MEDIA_TBL);
    TEST_ASSERT(*(uint16_t *)(fake_app + G4MEDIA_OFF_INIT_FLAG_SLOT1_INSN + 2u) == 0x30a8u);
    TEST_ASSERT(*(uint16_t *)(fake_app + G4MEDIA_OFF_INIT_FLAG_SLOT2_INSN + 2u) == 0x30a9u);
    TEST_ASSERT(tbl[0].media_id == 0x4000u && tbl[0].media_type == 2u);
    TEST_ASSERT(tbl[1].media_id == 0x1000u && tbl[1].media_type == 0u);
    TEST_ASSERT(g4media_get_slot1_media_id() == 0x1000u);
    TEST_ASSERT(g4media_get_simulate_media_id() == 0x4000u);
    printf("[PASS 5] InitMedia 修补 flags[0x48]/[0x49]、0x1000 归位 Slot1 且 0x4000 隔离为 Simulate\n");

    /* 6. 真机未插卡场景（即使 0x4000 Simulate 0x11002 返回 1 且 GetMediaInfo 静态返回 valid=1，亦绝不误判） */
    g_mock_sd_inserted = 0;
    g_mock_sd_mounted = 0;
    g_mock_use_already_start_rpc = 1;

    TEST_ASSERT(g4media_probe_phys_card_present_in_g4(0x4000u, NULL, 0u, NULL) == 0);
    TEST_ASSERT(g4media_probe_phys_card_present_in_g4(0x1000u, NULL, 0u, NULL) == 0);

    uint32_t st = 99u;
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(st == 0u && g_mock_in_cb_calls == 0u); /* ER_ALREADY_START(22) 防 FATAL 但绝不投递 MEDIA_IN */

    uint32_t mid_sim = 0x4000u;
    st = 99u;
    g4media_hook_rpc_11000(&mid_sim, &st);
    TEST_ASSERT(st == G4MEDIA_ERR_UNSUPPORTED_G5 && g_mock_in_cb_calls == 0u);

    g4media_hook_notify_media_status(fake_seq_self, 0u, 0u);
    TEST_ASSERT(g_mock_notify_slot1 == 0u && fake_seq_self[0x32f] == 0u);
    TEST_ASSERT(g4media_hook_check_media_status(&p_seq_self) == 0);

    g4media_hook_cmd_11009(&mid_sd, &out9);
    TEST_ASSERT(out9.status == G4MEDIA_ERR_UNSUPPORTED_G5 && out9.ok_flag == 0u);
    g4media_hook_cmd_11009(&mid_sim, &out9);
    TEST_ASSERT(out9.status == G4MEDIA_ERR_UNSUPPORTED_G5 && out9.ok_flag == 0u);

    char name_buf[32];
    memset(name_buf, 'X', sizeof(name_buf));
    g4media_cmd11008_in_t in8 = { 0x1000u, name_buf };
    g4media_hook_cmd_11008(&in8, &st);
    TEST_ASSERT(st == G4MEDIA_ERR_UNSUPPORTED_G5 && name_buf[0] == '\0');
    printf("[PASS 6] 真机未插卡时严守零伪造 (排除 0x4000 Simulate 干扰, 空槽 StartInOut=0 不注 MEDIA_IN, check=0)\n");

    /* 7. 真机插卡但四代 Fsys 尚未挂载：0x11002(0x1000) 返回 inserted=1 + dev_id=0xd110 (/dev/mmcaa) */
    g_mock_sd_inserted = 1;
    g_mock_sd_mounted = 0;
    st = 99u;
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(st == 0u);
    TEST_ASSERT(g_mock_in_cb_calls == 1u);
    /* tbl[1] 对应 Slot1 0x1000，所以 logical slot 应为 1+1 = 2 (绝非 tbl[0] Simulate) */
    TEST_ASSERT(g_mock_in_ev[0] == 2u && g_mock_in_ev[2] == 1u && g_mock_in_ev[3] == 0x7fffffffu);

    /* 重复调用 StartInOut(0x1000) 去重；Simulate 0x4000 与空槽 0x1010 绝不投递 */
    g4media_hook_rpc_11000(&mid_sd, &st);
    g4media_hook_rpc_11000(&mid_sim, &st);
    uint32_t mid_slot2 = 0x1010u;
    g4media_hook_rpc_11000(&mid_slot2, &st);
    TEST_ASSERT(g_mock_in_cb_calls == 1u);

    char dev_out_buf[32] = {0};
    g4media_get_info_in_t gi_in = { 0x1000u, dev_out_buf };
    g4media_get_info_out_t info_out;
    g4media_hook_get_media_info(&gi_in, &info_out);
    TEST_ASSERT(info_out.err == 0u && info_out.valid == 1u && info_out.dev_type == 2u);
    TEST_ASSERT(info_out.flags[G4MEDIA_ATTR_SLOT_1_G5] == 1u && info_out.flags[G4MEDIA_ATTR_USE_MEDIAMOUNT] == 1u);
    TEST_ASSERT(strcmp(dev_out_buf, "/dev/mmcaa") == 0);

    /* Simulate 0x4000 GetMediaInfo 绝不翻译 SLOT_1，亦不改写 g4media_slot1_media_id */
    g4media_get_info_in_t gi_sim = { 0x4000u, dev_out_buf };
    g4media_hook_get_media_info(&gi_sim, &info_out);
    TEST_ASSERT(info_out.flags[G4MEDIA_ATTR_SLOT_1_G5] == 0u && g4media_get_slot1_media_id() == 0x1000u);

    g4media_get_info_in_t gi_slot2 = { 0x1010u, dev_out_buf };
    g4media_hook_get_media_info(&gi_slot2, &info_out);
    TEST_ASSERT(info_out.err == 27u && info_out.valid == 0u);

    g4media_hook_mount(&mid_sd, &st);
    TEST_ASSERT(st == 0u && tbl[1].mounted == 0u);
    memset(fake_seq_self, 0, sizeof(fake_seq_self));
    g4media_hook_notify_media_status(fake_seq_self, 0u, 0u);
    TEST_ASSERT(g_mock_notify_slot1 == 0u && fake_seq_self[0x32d] == 0u);
    TEST_ASSERT(!g4media_hook_check_media_status(&p_seq_self) && !fake_seq_self[0x32f]);

    g4media_get_status_out_t st_out;
    g4media_hook_get_status(&mid_sd, &st_out);
    /* Fsys_Mount 尚未完成分配真实盘符时，GetStatus 不得提前伪报 mounted=1 */
    TEST_ASSERT(st_out.mounted == 0u);

    g4media_hook_cmd_11009(&mid_sd, &out9);
    TEST_ASSERT(out9.status == 0u && out9.ok_flag == 1u);
    g4media_hook_cmd_11009(&mid_slot2, &out9);
    TEST_ASSERT(out9.status == G4MEDIA_ERR_UNSUPPORTED_G5);

    in8.media_id = 0x1000u;
    g4media_hook_cmd_11008(&in8, &st);
    TEST_ASSERT(st == 0u && strcmp(name_buf, "/dev/mmcaa") == 0 && name_buf[20] == '\0');
    in8.media_id = 0x1010u;
    g4media_hook_cmd_11008(&in8, &st);
    TEST_ASSERT(st == G4MEDIA_ERR_UNSUPPORTED_G5 && name_buf[0] == '\0');
    printf("[PASS 7] 真机插卡 0x1000 全链路适配 (MEDIA_IN/GetMediaInfo/Mount/GetStatus/Cmd_11009/Cmd_11008) 通过\n");

    /* 8. Fsys_Mount / GetDriveLetter / DriveInfo / DeviceInfo / GetFreeSpace#1/#2 (>4GB) / 联锁校准 */
    in8.media_id = 0x1000u;
    g4media_hook_cmd_11008(&in8, &st);
    g4media_fsys_mount_in_t fin = { name_buf, 1u, {0} };
    g4media_fsys_mount_out_t fout;
    g4media_hook_fsys_mount(&fin, &fout);
    TEST_ASSERT(fout.status == 0u && fout.drv_letter == 'A' && g_mock_sd_mounted == 1);

    /* 已挂载返回 ER_ALREADY_MOUNT 归一 */
    g4media_hook_fsys_mount(&fin, &fout);
    TEST_ASSERT(fout.status == 0u && fout.drv_letter == 'A');

    /* 不借用不同节点的盘符，也不主动逐个试挂。 */
    g4media_fsys_mount_in_t fin_wrong = { "/dev/mmca", 1u, {0} };
    uint32_t calls_before = g_mock_mount_calls;
    g4media_hook_fsys_mount(&fin_wrong, &fout);
    TEST_ASSERT(fout.status == 0x29u && fout.drv_letter == 0u);
    TEST_ASSERT(g_mock_mount_calls == calls_before + 1u);

    uint8_t mount_drv = 0;
    g_mock_drive_letter = ' ';
    g4media_hook_fsys_mount(&fin, &fout);
    TEST_ASSERT(fout.status == G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G5 && !fout.drv_letter);
    TEST_ASSERT(!g4media_probe_real_sd(mid_sd, NULL, 0u, &mount_drv));
    g_mock_drive_letter = 'A';
    g_mock_mount_mask = 2u; /* B 在线不能使 A 盘有效 */
    g4media_hook_fsys_mount(&fin, &fout);
    TEST_ASSERT(fout.status == G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G5 && !fout.drv_letter);
    TEST_ASSERT(!g4media_probe_real_sd(mid_sd, NULL, 0u, &mount_drv));
    g_mock_mount_mask = 1u;
    g4media_g4_fsys.get_mount_drives = NULL;
    g4media_hook_fsys_mount(&fin, &fout);
    TEST_ASSERT(fout.status == G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G5 && !fout.drv_letter);
    g4media_g4_fsys.get_mount_drives = mock_g4_get_mount_drives;
    g4media_hook_fsys_mount(&fin, &fout);
    TEST_ASSERT(fout.status == 0u && fout.drv_letter == 'A');

    /* Fsys_Mount 完成后，GetStatus 应基于真实盘符 'A' 补全 status=0 && mounted=1 */
    g4media_hook_get_status(&mid_sd, &st_out);
    TEST_ASSERT(st_out.status == 0u && st_out.mounted == 1u);

    uint8_t drv = 0u;
    g4media_fsys_devname_in_t dname_in = { name_buf };
    g4media_hook_fsys_get_drive_letter(&dname_in, &drv);
    TEST_ASSERT(drv == 'A');

    g4media_fsys_info_out_t dinfo;
    g4media_hook_fsys_get_drive_info(&drv, &dinfo);
    TEST_ASSERT(dinfo.status == 0u && dinfo.fs_type_g5 == 0x40u && strcmp(dinfo.volume_label, "SONY_SD_V29") == 0);

    g4media_hook_fsys_get_device_info(&dname_in, &dinfo);
    TEST_ASSERT(dinfo.status == 0u && dinfo.b4 == 1u && dinfo.b5 == 0u && dinfo.b6 == 1u && dinfo.b7 == 1u);
    TEST_ASSERT(dinfo.fs_type_g5 == 0x40u && dinfo.volume_id == 0x12345678u);

    g4media_fsys_freespace_out_t fs1;
    g4media_hook_fsys_get_free_space(&drv, &fs1);
    TEST_ASSERT(fs1.status == 0u);
    TEST_ASSERT(fs1.bytes_08 == 500000ULL * 512ULL * 256ULL);
    TEST_ASSERT(fs1.bytes_10 == 400000ULL * 512ULL * 256ULL);
    TEST_ASSERT(fs1.bytes_18 == 390000ULL * 512ULL * 256ULL);

    g4media_fsys_freespace2_out_t fs2;
    g4media_hook_fsys_get_free_space2(&drv, &fs2);
    uint64_t avail2 = ((uint64_t)fs2.avail_hi << 32) | fs2.avail_lo;
    uint64_t total2 = ((uint64_t)fs2.total_hi << 32) | fs2.total_lo;
    TEST_ASSERT(fs2.status == 0u);
    TEST_ASSERT(total2 == 500000ULL * 512ULL * 256ULL);
    TEST_ASSERT(avail2 == 400000ULL * 512ULL * 256ULL);

    /* 错误码路径 */
    g_mock_fsys_err = -1;
    g4media_hook_fsys_get_drive_info(&drv, &dinfo);
    TEST_ASSERT(dinfo.status == 0x29u && dinfo.fs_type_g5 == 0u && dinfo.volume_label[0] == '\0');
    g4media_hook_fsys_get_device_info(&dname_in, &dinfo);
    TEST_ASSERT(dinfo.status == 0x29u && dinfo.fs_type_g5 == 0u);
    g4media_hook_fsys_get_free_space2(&drv, &fs2);
    TEST_ASSERT(fs2.status == 0x29u && fs2.avail_lo == 0u && fs2.total_hi == 0u);
    g_mock_fsys_err = 0;

    memset(fake_seq_self, 0, sizeof(fake_seq_self));
    TEST_ASSERT(!g4media_hook_check_media_status(&p_seq_self)); /* flags=0x25: ro */
    g_mock_drive_flags = 0x40u;
    g_mock_fsys_err = -1;
    TEST_ASSERT(!g4media_hook_check_media_status(&p_seq_self));
    g_mock_fsys_err = 0;
    g4media_request_slot1_recheck();
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(g_mock_in_cb_calls == 1u); /* mounted wake */
    /* check_media_status 在真卡在位且 valid==0 时补全返回 1；若显式写保护(valid=1,slot1=1,w1=0)保持返回 0 */
    memset(fake_seq_self, 0, sizeof(fake_seq_self));
    TEST_ASSERT(g4media_hook_check_media_status(&p_seq_self) == 1);
    TEST_ASSERT(fake_seq_self[0x32f] == 1u && fake_seq_self[0x32d] == 1u);
    g4media_request_slot1_recheck();
    g_mock_sd_mounted = 0;
    TEST_ASSERT(!g4media_hook_check_media_status(&p_seq_self)); /* stale valid */
    g_mock_sd_mounted = 1;
    TEST_ASSERT(g4media_hook_check_media_status(&p_seq_self));
    fake_seq_self[0x32d] = 0u; /* 只读锁定卡 */
    TEST_ASSERT(g4media_hook_check_media_status(&p_seq_self) == 0);

    g4media_hook_notify_media_status(fake_seq_self, 0u, 0u);
    TEST_ASSERT(!fake_seq_self[0x32d]); /* preserve explicit lock */
    /* notify_initial_media_status 有卡校准 */
    memset(fake_seq_self, 0, sizeof(fake_seq_self));
    g4media_hook_notify_media_status(fake_seq_self, 0u, 0u);
    TEST_ASSERT(g_mock_notify_slot1 == 1u && fake_seq_self[0x32d] == 1u && fake_seq_self[0x32f] == 1u);
    g_mock_drive_flags = 0x25u;
    printf("[PASS 8] Fsys 全套接口 (>4GB)、check_media_status 条件联锁及 notify_initial_media_status 通过\n");

    /* 9. g4host_bridge_usb.h GetMediaIDByAttribute 与 MscConfigureFunc v29 隔离与映射测试 */
    g_g4usb_real_host_ready = 0;
    uint32_t unmount_err = 1u;
    TEST_ASSERT(g4usb_hook_FsysUnmount((void *)(uintptr_t)'A', &unmount_err) == 0);
    TEST_ASSERT(unmount_err == 0u);
    g_g4usb_real_host_ready = 1;
    g_g4usb_real_media_seen = 0;
    g_g4usb_cached_slot1_media_id = 0x1000u;
    g_g4usb_cached_simulate_media_id = 0u;
    g4usb_orig_GetMediaIDByAttribute = mock_g4usb_get_media_by_attr;
    g4usb_orig_MscConfigureFunc = mock_g4usb_msc_configure;
    g_mock_usb_attr8_id = 0u;
    g_mock_usb_attr48_id = 0x1000u;
    g_mock_usb_attr42_id = 0u;
    g_mock_usb_attr49_id = 0u;
    g_mock_usb_attr27_id = 0x4000u;

    /* attr=0x27 (SIMULATE) 必须隔离，绝不能污染 Slot1 缓存 */
    uint32_t usb_attr = 0x27u;
    uint32_t usb_resp[18];
    memset(usb_resp, 0xaa, sizeof(usb_resp));
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    TEST_ASSERT(usb_resp[0] == 1u && usb_resp[1] == 0x4000u);
    TEST_ASSERT(g_g4usb_cached_simulate_media_id == 0x4000u);
    TEST_ASSERT(g_g4usb_real_media_seen == 0);
    TEST_ASSERT(g4media_get_simulate_media_id() == 0x4000u);

    /* attr=8 映射到 Gen4 ADJ_SLOT_1 (0x48) -> 返回 0x1000，绝不返回 0x4000 */
    memset(usb_resp, 0xaa, sizeof(usb_resp));
    usb_attr = 8u;
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    TEST_ASSERT(usb_resp[0] == 1u && usb_resp[1] == 0x1000u && usb_resp[17] == 0u);
    TEST_ASSERT(g_g4usb_cached_slot1_media_id == 0x1000u && g_g4usb_real_media_seen == 1);

    /* 若 0x48 未命中而 0x42 (REMOVABLEMEDIA1) 返回 [0x4000, 0x1008]，应过滤掉 0x4000 仅保留 0x1008 */
    g_mock_usb_attr48_id = 0u;
    g_mock_usb_attr42_id = 0x1008u;
    usb_attr = 8u;
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    TEST_ASSERT(usb_resp[0] == 1u && usb_resp[1] == 0x1008u);
    TEST_ASSERT(g_g4usb_cached_slot1_media_id == 0x1008u);
    g_mock_usb_attr48_id = 0x1000u;
    g_mock_usb_attr42_id = 0u;
    g4media_set_slot1_media_id(0x1000u);
    g_g4usb_cached_slot1_media_id = 0x1000u;

    /* attr=0x23 / attr=9 绝不覆写 Slot1 缓存 */
    usb_attr = 0x23u;
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    TEST_ASSERT(usb_resp[0] == 1u && usb_resp[1] == 0x3001u && g_g4usb_cached_slot1_media_id == 0x1000u);

    usb_attr = 9u;
    g_mock_usb_attr49_id = 0x1010u;
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    TEST_ASSERT(usb_resp[0] == 1u && usb_resp[1] == 0x1010u && usb_resp[17] == 0u);
    TEST_ASSERT(g_g4usb_cached_slot1_media_id == 0x1000u);

    /* 即使 0x48 与 0x42 均无 Slot1，也绝不去查 0x27 */
    g_mock_usb_attr48_id = 0u;
    usb_attr = 8u;
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    TEST_ASSERT(usb_resp[0] == 0u && g_g4usb_real_media_seen == 0);

    /* MscConfigureFunc: 传入 [0x4000, 0x1000] 应滤除 0x4000 仅保留 0x1000；无物理卡时传入 [0x4000] 不补假卡 */
    uint32_t msc_req_with_sim[4] = { 0x4000u, 0x1000u, 0u, 2u };
    uint32_t msc_out = 0u;
    g_mock_sd_inserted = 1;
    g_mock_msc_calls = 0;
    g4usb_hook_MscConfigureFunc(msc_req_with_sim, &msc_out);
    TEST_ASSERT(g_mock_msc_calls == 1 && g_mock_msc_last_req[3] == 1u && g_mock_msc_last_req[0] == 0x1000u);

    g_mock_sd_inserted = 0;
    g_g4usb_real_media_seen = 0;
    uint32_t msc_req_sim_only[4] = { 0x4000u, 0u, 0u, 1u };
    g_mock_msc_calls = 0;
    g_mock_msc_out_err = 1u; /* 即使 n=0 返回错误，无物理卡时绝不强行补入假卡 */
    g4usb_hook_MscConfigureFunc(msc_req_sim_only, &msc_out);
    TEST_ASSERT(g_mock_msc_calls == 1 && g_mock_msc_last_req[3] == 0u);

    /* QEMU 安全路径完整清零 0x48B */
    g_g4usb_real_host_ready = 0;
    memset(usb_resp, 0x5a, sizeof(usb_resp));
    usb_attr = 8u;
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    for (size_t i = 0; i < 18u; i++) {
        TEST_ASSERT(usb_resp[i] == 0u);
    }
    printf("[PASS 9] g4usb GetMediaIDByAttribute(0x8->0x48/0x42, 0x27隔离) 与 MscConfigureFunc 过滤通过\n");

    /* 10. 严防 /nondev/simulate 与 Slot2 (/dev/mmcb) 越权串台到 Slot1，及热插拔循环验证 */
    g_mock_sd_inserted = 1;
    g_mock_sd_mounted = 1;
    g4media_cache_store(0x1000u, "/dev/mmcaa", 'A');
    /* 静态 "/dev/ms" 不得覆盖已缓存的 "/dev/mmcaa" */
    g4media_cache_store(0x1000u, "/dev/ms", 0u);
    {
        g4media_dev_cache_entry_t ce;
        TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) && strcmp(ce.dev_name, "/dev/mmcaa") == 0);
    }

    g4media_fsys_mount_in_t fin_sim = { "/nondev/simulate", 1u, {0} };
    g4media_hook_fsys_mount(&fin_sim, &fout);
    TEST_ASSERT(fout.status != 0u && fout.drv_letter == 0u);

    g4media_fsys_mount_in_t fin_slot2 = { "/dev/mmcb", 1u, {0} };
    g4media_hook_fsys_mount(&fin_slot2, &fout);
    TEST_ASSERT(fout.status != 0u && fout.drv_letter == 0u);

    g4media_fsys_devname_in_t dsim = { "/nondev/simulate" };
    drv = 0xffu;
    g4media_hook_fsys_get_drive_letter(&dsim, &drv);
    TEST_ASSERT(drv == 0u);
    g4media_fsys_devname_in_t dslot2 = { "/dev/mmcb" };
    drv = 0xffu;
    g4media_hook_fsys_get_drive_letter(&dslot2, &drv);
    TEST_ASSERT(drv == 0u);

    g4media_hook_fsys_get_device_info(&dsim, &dinfo);
    TEST_ASSERT(dinfo.status != 0u && dinfo.volume_label[0] == '\0');
    g4media_hook_fsys_get_device_info(&dslot2, &dinfo);
    TEST_ASSERT(dinfo.status != 0u && dinfo.volume_label[0] == '\0');

    tbl[1].mounted = 1u;
    fake_seq_self[0x32d] = fake_seq_self[0x32f] = 1u;
    *(uint32_t *)(fake_seq_self + 0x330) = 1u;
    /* 热拔出 -> StartInOut 清理注入位 -> 再插卡 -> StartInOut 再次投递 MEDIA_IN */
    g_mock_sd_inserted = 0;
    g_mock_sd_mounted = 0;
    st = 99u;
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(!tbl[1].mounted && !g4media_hook_check_media_status(&p_seq_self));
    TEST_ASSERT(st == 0u && g_mock_in_cb_calls == 1u);
    {
        g4media_dev_cache_entry_t ce;
        TEST_ASSERT(g4media_cache_lookup_copy(0x1000u, &ce) == 0);
    }

    g_mock_sd_inserted = 1;
    st = 99u;
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(st == 0u && g_mock_in_cb_calls == 2u);
    g4media_request_slot1_recheck();
    g4media_hook_rpc_11000(&mid_sd, &st);
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(g_mock_in_cb_calls == 3u); /* unmounted wake: once */
    g4media_injected_mask = 0;
    fake_app[G4MEDIA_OFF_INFRA_INPUT_CB] ^= 1u;
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(!g4media_injected_mask && g_mock_in_cb_calls == 3u);
    fake_app[G4MEDIA_OFF_INFRA_INPUT_CB] ^= 1u;
    g4media_hook_rpc_11000(&mid_sd, &st);
    TEST_ASSERT(g_mock_in_cb_calls == 4u);

    /* 冷启动顺序倒置 (simulate_media_id == 0 且 g_media_cnt == 0): attr=8 走 0x42 回退仍能自动预缓存并剔除 0x4000 */
    g_g4usb_real_host_ready = 1;
    g_g4usb_cached_simulate_media_id = 0u;
    g4media_simulate_media_id = 0u;
    *(uint32_t *)(fake_app + G4MEDIA_OFF_MEDIA_CNT) = 0u;
    g_mock_usb_attr48_id = 0u;
    g_mock_usb_attr42_id = 0x1008u;
    usb_attr = 8u;
    memset(usb_resp, 0xaa, sizeof(usb_resp));
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    TEST_ASSERT(usb_resp[0] == 1u && usb_resp[1] == 0x1008u && g_g4usb_cached_simulate_media_id == 0x4000u);

    /* attr=8 未命中时必须清空整个 resp_0x48[0..17] 防止调用者读 resp[1] 泄露脏 ID */
    g_mock_usb_attr42_id = 0u;
    usb_attr = 8u;
    memset(usb_resp, 0x77, sizeof(usb_resp));
    g4usb_hook_GetMediaIDByAttribute(&usb_attr, usb_resp);
    for (size_t i = 0; i < 18u; i++) {
        TEST_ASSERT(usb_resp[i] == 0u);
    }
    printf("[PASS 10] 防串台(/nondev/simulate & Slot2)、热拔插周期及冷启动倒序过滤通过\n");

    /* 11. v30 C-API Fsys_GetDriveInfo (0x38B->0x7cB) 与 Fsys_GetFreeSpace (0x24B->0x34B) 翻译 */
    g_mock_sd_inserted = 1;
    g_mock_sd_mounted  = 1;
    g_mock_fsys_err    = 0;
    g4media_g4_fsys.fsys_mount4       = mock_g4_fsys_mount4;
    g4media_g4_fsys.find_first        = mock_g4_fsys_find_first;
    g4media_g4_fsys.f_stat            = mock_g4_fsys_stat;
    g4media_g4_fsys.f_open            = mock_g4_fsys_open;
    g4media_g4_fsys.f_chmod           = mock_g4_fsys_chmod;
    g4media_g4_fsys.f_read            = mock_g4_fsys_read;
    g4media_g4_fsys.f_write           = mock_g4_fsys_write;
    g4media_g4_fsys.f_write_and_flush = mock_g4_fsys_write_and_flush;

    uint8_t g4_raw[64];
    memset(g4_raw, 0, sizeof(g4_raw));
    g4_raw[0x00] = 0x05u; g4_raw[0x01] = 0x00u; /* flags */
    g4_raw[0x02] = 0x02u; g4_raw[0x03] = 0x84u; /* 0x8402 -> SD */
    g4media_wr32(g4_raw + 0x04u, 0x00400000u);
    g4media_wr16(g4_raw + 0x08u, 0x9000u);
    memcpy(g4_raw + 0x0au, "ZVE10_CARD", 10u);
    g4media_wr32(g4_raw + 0x24u, 0xdeadbeefu);
    g4media_wr16(g4_raw + 0x28u, 0x0010u);      /* exFAT fs_type = 0x10 */

    uint8_t g5_di[G4MEDIA_FSYS_G5_DRIVE_INFO_SIZE];
    memset(g5_di, 0xaau, sizeof(g5_di));
    g4media_translate_drive_info_g4_to_g5('a', g4_raw, g5_di);
    TEST_ASSERT(g4media_rd16(g5_di + 0x00u) == 0x0005u);
    TEST_ASSERT(g4media_rd16(g5_di + 0x02u) == 0x8402u);
    TEST_ASSERT(g4media_rd32(g5_di + 0x04u) == 0x00400000u);
    TEST_ASSERT(g4media_rd16(g5_di + 0x14u) == 0x9000u);
    TEST_ASSERT(memcmp(g5_di + 0x16u, "ZVE10_CARD", 10u) == 0);
    TEST_ASSERT(g5_di[0x16u + 24u] == 0u);
    TEST_ASSERT(g4media_rd32(g5_di + 0x58u) == 0xdeadbeefu);
    TEST_ASSERT(g4media_rd16(g5_di + 0x5cu) == 0x0010u);
    TEST_ASSERT(g5_di[0x6cu] == 1u);
    TEST_ASSERT(g5_di[0x6du] == 'A');

    /* v31 核心修复：真机 G4 内部卷属性 flags=0x00f0 必须剥离高 bit 0x10..0x80，避免触发 mpr::_Load 假只读锁 */
    g4_raw[0x00] = 0xf0u; g4_raw[0x01] = 0x00u;
    memset(g5_di, 0xaau, sizeof(g5_di));
    g4media_translate_drive_info_g4_to_g5('a', g4_raw, g5_di);
    TEST_ASSERT(g4media_rd16(g5_di + 0x00u) == 0x0000u);
    TEST_ASSERT(g5_di[0x6cu] == 0u);

    memset(g5_di, 0xaau, sizeof(g5_di));
    TEST_ASSERT(g4media_c_fsys_get_drive_info('A', g5_di) == 0);
    TEST_ASSERT(g4media_rd16(g5_di + 0x00u) == 0x0005u); /* mock flags=0x25 -> masked 0x05 */
    TEST_ASSERT(g4media_rd16(g5_di + 0x02u) == 0x8300u);
    TEST_ASSERT(memcmp(g5_di + 0x16u, "SONY_SD_V29", 11u) == 0);
    TEST_ASSERT(g4media_rd32(g5_di + 0x58u) == 0x12345678u);
    TEST_ASSERT(g5_di[0x6cu] == 1u);
    TEST_ASSERT(g5_di[0x6du] == 'A');

    uint8_t g5_fs[G4MEDIA_FSYS_G5_FREE_SPACE_SIZE];
    memset(g5_fs, 0x55u, sizeof(g5_fs));
    TEST_ASSERT(g4media_c_fsys_get_free_space('A', g5_fs) == 0);
    TEST_ASSERT(g4media_rd32(g5_fs + 0x00u) == 500000u);
    TEST_ASSERT(g4media_rd32(g5_fs + 0x04u) == 400000u);
    TEST_ASSERT(g4media_rd32(g5_fs + 0x08u) == 390000u);
    TEST_ASSERT(g4media_rd32(g5_fs + 0x0cu) == 400000u);
    TEST_ASSERT(g4media_rd32(g5_fs + 0x10u) == 0u);
    TEST_ASSERT(g4media_rd32(g5_fs + 0x14u) == 0u);
    TEST_ASSERT(g4media_rd32(g5_fs + 0x18u) == 256u); /* spc */
    TEST_ASSERT(g4media_rd32(g5_fs + 0x1cu) == 512u); /* bps */
    TEST_ASSERT(g4media_rd32(g5_fs + 0x20u) == 0x20u);

    /* 未挂载时绝不造假，输出结构清零 */
    g_mock_sd_mounted = 0;
    memset(g5_fs, 0x77u, sizeof(g5_fs));
    TEST_ASSERT(g4media_c_fsys_get_free_space('A', g5_fs) != 0);
    for (size_t i = 0; i < G4MEDIA_FSYS_G5_FREE_SPACE_SIZE; i++) {
        TEST_ASSERT(g5_fs[i] == 0u);
    }
    printf("[PASS 11] v30 C-API Fsys_GetDriveInfo(0x7cB) 与 Fsys_GetFreeSpace(0x34B) 跨代对齐通过\n");

    /* 12. 缺失 6 符号语义检查 + GOT 批量安装清单 + mpr::Init/Load 包装 */
    g_mock_sd_inserted = 1;
    g_mock_sd_mounted  = 1;
    TEST_ASSERT(g4media_c_fsys_pg_enter('A') == 0);
    TEST_ASSERT(g4media_c_fsys_pg_exit('A') == 0);
    TEST_ASSERT(g4media_c_fsys_pg_start_wt('A') == 0);
    TEST_ASSERT(g4media_c_fsys_pg_stop_wt('A') == 0);
    TEST_ASSERT(g4media_c_fsys_lock("A:/DCIM", 1u) == 0);
    TEST_ASSERT(g4media_c_fsys_combine("A:/A.MP4", "A:/B.MP4") == 0);
    TEST_ASSERT(g4media_c_fsys_find_first("A:/PRIVATE/DATABASE/DATABASE.BIN", 0x80u, g5_di) == 2);
    TEST_ASSERT(g4media_c_fsys_stat("A:/DCIM", g5_fs) == 0);

    g_mock_sd_mounted = 0;
    TEST_ASSERT((uint32_t)g4media_c_fsys_pg_enter('A') == 0x80010002u);
    TEST_ASSERT(g4media_c_fsys_lock((void *)(uintptr_t)0x10001u, 1u) == 0);

    g_mock_got_rec_cnt = 0u;
    g4media_custom_got_hook_cb = mock_record_got_hook;
    g4media_orig_mpr_init = mock_real_mpr_init;
    g4media_orig_mpr_load = mock_real_mpr_load;
    g4media_orig_mpr_set_issue_event = mock_real_mpr_set_issue_event;
    g4media_install_c_fsys_got_hooks(0x10000000u, 0x20000000u, 0x30000000u);
    g4media_custom_got_hook_cb = NULL;
    /* libmp5 (6 + 15 + 1 SetIssueEvent + 1 GetMovieRecParam + 1 SendMsgToAvbbc + 3 movie-rec diag + 1 AudioInfo adapt) + libOb5 (11) + appFw (12 + 19 mpr + 6 media mgmt) = 76 GOT/vtable slots */
    TEST_ASSERT(g_mock_got_rec_cnt == 76u);
    {
        static const uintptr_t new_mpr_slots[7] = {
            0x0377b4f8u, 0x0377b598u, 0x0377b0a0u, 0x0377b3ccu, 0x0377b1e8u,
            0x0377affcu, 0x0377b0f4u
        };
        for (size_t k = 0u; k < 7u; k++) {
            int found = 0;
            for (size_t j = 0u; j < g_mock_got_rec_cnt; j++) {
                if (g_mock_got_recs[j].mod_base == 0x10000000u &&
                    g_mock_got_recs[j].got_off == new_mpr_slots[k]) {
                    found = 1;
                    break;
                }
            }
            TEST_ASSERT(found == 1);
        }
    }

    uint8_t fake_load_param[0x30];
    memset(fake_load_param, 0, sizeof(fake_load_param));
    memcpy(fake_load_param + 0x08u, "/dev/mmca", 10u);
    fake_load_param[0x1du] = 'A';
    g4media_wr32(fake_load_param + 0x20u, 0x1000u);
    TEST_ASSERT(g4media_wrap_mpr_init(fake_load_param) == 0 && g_mock_mpr_init_calls == 1);
    TEST_ASSERT(g4media_wrap_mpr_load(fake_load_param) == 0 && g_mock_mpr_load_calls == 1);
    printf("[PASS 12] v31 缺失 6 符号语义、46 项 GOT 挂载清单与 mpr::Init/Load 探针全部通过\n");

    /* 13. v31 Open 错误码对齐 (0x80000030->0x80000051)、Chmod/Read/Write/WriteAndFlush 与 SetIssueEvent 探针 */
    g_mock_sd_inserted = 1;
    g_mock_sd_mounted  = 1;
    uint32_t open_fd = 0xdeadbeefu;
    TEST_ASSERT((uint32_t)g4media_c_fsys_open("A:/PRIVATE/DATABASE/DATABASE.BIN", &open_fd, 0x7u) == 0x80000051u);
    TEST_ASSERT(open_fd == 0u);
    TEST_ASSERT((uint32_t)g4media_c_fsys_open(NULL, &open_fd, 0x7u) == 0x80000030u);
    TEST_ASSERT(g4media_c_fsys_open("A:/DCIM/TEST.JPG", &open_fd, 0x1u) == 0 && open_fd == 0x101u);

    uint8_t io_buf[8] = {0};
    TEST_ASSERT(g4media_c_fsys_chmod("A:/DCIM/TEST.JPG", 0u) == 0);
    TEST_ASSERT(g4media_c_fsys_read(open_fd, io_buf, sizeof(io_buf)) == 8 && io_buf[0] == 0x22u);
    TEST_ASSERT(g4media_c_fsys_write(open_fd, io_buf, sizeof(io_buf)) == 8);
    TEST_ASSERT(g4media_c_fsys_write_and_flush(open_fd, io_buf, sizeof(io_buf)) == 8);

    g_mock_sd_mounted = 0;
    TEST_ASSERT((uint32_t)g4media_c_fsys_chmod("A:/DCIM/TEST.JPG", 0u) == 0x80010002u);
    TEST_ASSERT(g4media_c_fsys_read(open_fd, io_buf, sizeof(io_buf)) < 0);
    TEST_ASSERT(g4media_c_fsys_write(open_fd, io_buf, sizeof(io_buf)) < 0);
    TEST_ASSERT(g4media_c_fsys_write_and_flush(open_fd, io_buf, sizeof(io_buf)) < 0);

    uint8_t fake_evt[0x14];
    memset(fake_evt, 0, sizeof(fake_evt));
    g4media_wr32(fake_evt + 0x04u, 1u);
    g4media_wr32(fake_evt + 0x08u, 0u);
    g4media_wr32(fake_evt + 0x0cu, 0x1000u);
    fake_evt[0x10u] = 0u; fake_evt[0x11u] = 1u; fake_evt[0x12u] = 0u;
    TEST_ASSERT(g4media_wrap_mpr_set_issue_event(0x1002u, fake_evt, sizeof(fake_evt)) == 0);
    TEST_ASSERT(g_mock_mpr_evt_calls == 1 && g_mock_mpr_last_evt == 0x1002u);
    printf("[PASS 13] v31 Open 错误码转换、Chmod/Read/Write/WriteAndFlush 与 SetIssueEvent(0x1002) 通过\n");

    /* 14. v32 DMM unit_type=0x660 回退分配/释放 与 DcfNamer::GetRemainSlotFolders 空指针防崩护栏 */
    reset_bridge_state();
    g4media_orig_dmm_alloc_core     = mock_orig_dmm_alloc_null;
    g4media_orig_dmm_close_and_free = mock_orig_dmm_close_and_free;
    g4media_orig_dcf_load           = mock_orig_dcf_load;
    g4media_orig_dcf_remain_folders = mock_orig_dcf_remain;

    uint8_t out_unit[0x60];
    memset(out_unit, 0xaau, sizeof(out_unit));
    void *dmm_buf = g4media_hook_dmm_alloc_core(0x660u, 0u, 1u, 1u, out_unit, 1u, NULL);
    TEST_ASSERT(dmm_buf != NULL && g_mock_dmm_alloc_calls == 1);
    uint16_t synth_handle = g4media_rd16(out_unit + 0x04u);
    TEST_ASSERT(synth_handle == 0x7f00u);
    TEST_ASSERT(g4media_rd32(out_unit + 0x0cu) == 0x660u);
    TEST_ASSERT(g4media_rd32(out_unit + 0x10u) == 0x00113898u);
    TEST_ASSERT(g4media_rd32(out_unit + 0x50u) == (uint32_t)(uintptr_t)dmm_buf);
    TEST_ASSERT(((volatile uint8_t *)dmm_buf)[0] == 0u && ((volatile uint8_t *)dmm_buf)[0x113897u] == 0u);
    ((volatile uint8_t *)dmm_buf)[0x4e2u] = 0x5au;
    TEST_ASSERT(((volatile uint8_t *)dmm_buf)[0x4e2u] == 0x5au);

    /* 非 0x660 类型或非 cmd=1 失败不伪造分配 */
    TEST_ASSERT(g4media_hook_dmm_alloc_core(0x661u, 0u, 1u, 1u, out_unit, 1u, NULL) == NULL);

    /* 合成句柄走 close_and_free 自动 munmap，不透传给 Gen4 驱动；普通句柄正常透传 */
    TEST_ASSERT(g4media_hook_dmm_close_and_free(synth_handle) == 0);
    TEST_ASSERT(g_mock_dmm_close_calls == 0);
    TEST_ASSERT(g4media_dmm_slots[0].in_use == 0u);
    TEST_ASSERT(g4media_hook_dmm_close_and_free(0x1234u) == 0);
    TEST_ASSERT(g_mock_dmm_close_calls == 1 && g_mock_dmm_last_close_handle == 0x1234u);

    /* DcfNamer::GetRemainSlotFolders 空指针保护 */
    uint8_t *fake_mp5 = (uint8_t *)mmap(NULL, 0x290000u, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *fake_slots = (uint8_t *)mmap(NULL, G4MEDIA_DCF_SLOT_COUNT * G4MEDIA_DCF_SLOT_STRIDE,
                                          PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(fake_mp5 != MAP_FAILED && fake_slots != MAP_FAILED);
    *(uintptr_t *)(fake_mp5 + 0x002877a0u) = (uintptr_t)fake_slots;
    g4media_mp5_base = (uintptr_t)fake_mp5;

    fake_slots[0] = 1u; /* slot 0: loaded=1 但 files_ptr(0x6c)=NULL -> 应被清除 */
    g4media_wr32(fake_slots + 0x6cu, 0u);
    uint8_t *slot1 = fake_slots + G4MEDIA_DCF_SLOT_STRIDE;
    slot1[0] = 1u;      /* slot 1: loaded=1 且 files_ptr 非空 -> 应保持 */
    g4media_wr32(slot1 + 0x6cu, 0x12345678u);
    g4media_wr16(slot1 + 0x74u, 3u);

    TEST_ASSERT(g4media_hook_dcf_load(1u, 1u, NULL, 0u, 0u) == 0);
    TEST_ASSERT(g4media_hook_dcf_remain_folders(NULL, 0u, NULL) == 42u);
    TEST_ASSERT(g_mock_dcf_remain_calls == 1);
    TEST_ASSERT(fake_slots[0] == 0u);
    TEST_ASSERT(slot1[0] == 1u);

    munmap(fake_slots, G4MEDIA_DCF_SLOT_COUNT * G4MEDIA_DCF_SLOT_STRIDE);
    munmap(fake_mp5, 0x290000u);
    printf("[PASS 14] v32 DMM 0x660 回退分配/释放 与 DcfNamer 空指针护栏全部通过\n");

    /* 15. v33 MovieRemain / SetMovieRecParam / SetPlaybackParam / CalcMovieRemain / sidb::GetRemain 探针透传测试 */
    reset_bridge_state();
    g4media_orig_mpr_set_issue_event               = mock_real_mpr_set_issue_event;
    g4media_orig_mpr_get_movie_remain              = mock_orig_get_movie_remain;
    g4media_orig_mpr_set_movie_rec_param           = mock_orig_set_movie_rec_param;
    g4media_orig_mpr_set_playback_param            = mock_orig_set_playback_param;
    g4media_orig_mpr_get_movie_rec_status_internal = mock_orig_get_movie_rec_status_internal;
    g4media_orig_calc_movie_remain                 = mock_orig_calc_movie_remain;
    g4media_orig_sidb_get_remain                   = mock_orig_sidb_get_remain;

    uint8_t mov_in[G4MEDIA_MOVIE_REMAIN_IN_SIZE] = {0}, mov_out[24] = {0}, rec_p[G4MEDIA_MOVIE_REC_PARAM_SIZE] = {0}, pb_p[16] = {0}, evt4[16] = {0};
    g4media_wr32(mov_in, 4096u);
    TEST_ASSERT(g4media_wrap_mpr_get_movie_remain(mov_in, mov_out) == 0);
    TEST_ASSERT(g_mock_get_movie_remain_calls == 1 && g4media_rd32(mov_out + 0x04u) == 75u);
    TEST_ASSERT(g4media_wrap_mpr_set_movie_rec_param(rec_p) == 0 && g_mock_set_movie_rec_param_calls == 1);
    TEST_ASSERT(g4media_wrap_mpr_set_playback_param(pb_p) == 0 && g_mock_set_playback_param_calls == 1);
    TEST_ASSERT(g4media_hook_calc_movie_remain(0u, 0u, 0u, 0u) == 0 && g_mock_calc_movie_remain_calls == 1);
    uint32_t sidb_rem = 0u;
    TEST_ASSERT(g4media_hook_sidb_get_remain(4096u, 4u, &sidb_rem) == 0 && g_mock_sidb_get_remain_calls == 1 && sidb_rem == 1234u);
    TEST_ASSERT(g4media_wrap_mpr_set_issue_event(0x1004u, evt4, sizeof(evt4)) == 0 && g_mock_mpr_last_evt == 0x1004u);
    g4media_mov_remain_in_val_t time_in = {{0}};
    g4media_orig_calc_recordable_time = mock_record_time;
    TEST_ASSERT(g4media_hook_calc_recordable_time(time_in, &sidb_rem) == 0 && sidb_rem == 18662u);
    time_in.w[0] = 1u;
    TEST_ASSERT(g4media_hook_calc_recordable_time(time_in, &sidb_rem) == 11 && sidb_rem == 0u);
    TEST_ASSERT(g4media_hook_calc_recordable_time(time_in, NULL) == 11);
    g4media_orig_calc_recordable_time = NULL;
    g4media_orig_mpr_get_movie_remain = NULL;
    memset(mov_out, 0xab, sizeof(mov_out));
    TEST_ASSERT(g4media_wrap_mpr_get_movie_remain(mov_in, mov_out) == -1);
    TEST_ASSERT(g4media_rd32(mov_out+4) == 0 && mov_out[3] == 0xab && mov_out[8] == 0xab);
    g4media_orig_mpr_get_movie_remain = mock_orig_get_movie_remain;
    printf("[PASS 15] v33 MovieRemain / SetMovieRecParam / SetPlaybackParam / CalcMovieRemain / sidb::GetRemain 探针通过\n");

    /* 16. v34 MovieRecParam / GetMovieRecParam / GetMovieRemain 码率与音频参数规范化测试 */
    reset_bridge_state();
    g4media_orig_mpr_set_movie_rec_param = mock_orig_set_movie_rec_param;
    g4media_orig_mpr_get_movie_rec_param = mock_orig_get_movie_rec_param;
    g4media_orig_mpr_get_movie_remain    = mock_orig_get_movie_remain;

    TEST_ASSERT(g4media_video_bitrate_kbps(0u) == 0u);
    TEST_ASSERT(g4media_video_bitrate_kbps(1u) == 0u);
    TEST_ASSERT(g4media_video_bitrate_kbps(5u) == 0u);
    TEST_ASSERT(g4media_video_bitrate_kbps(9u) == 0u);
    TEST_ASSERT(g4media_video_bitrate_kbps(0x36u) == 0u);
    TEST_ASSERT(g4media_video_bitrate_kbps(0x0eu) == 50000u);
    TEST_ASSERT(g4media_video_bitrate_kbps(0x11u) == 600000u);
    TEST_ASSERT(g4media_video_bitrate_kbps(0x1au) == 9000u);

    /* (a) 合法参数应原样保留，一字节不改 */
    uint8_t valid_rec[G4MEDIA_MOVIE_REC_PARAM_SIZE];
    memset(valid_rec, 0, sizeof(valid_rec));
    g4media_wr32(valid_rec + 0x04u, 0x1000u);
    valid_rec[0x24u] = 1u; /* allowRecord=1, relay/simul/isolate/sub156=0 才是合法单卡参数 */
    g4media_wr32(valid_rec + 0x128u, 3u);
    g4media_wr32(valid_rec + 0x12cu, 0x11u);
    g4media_wr32(valid_rec + 0x130u, 2u);
    g4media_wr32(valid_rec + 0x13cu, 1u);
    g4media_wr32(valid_rec + 0x140u, 2u);
    valid_rec[0x156u] = 0u;
    g4media_wr32(valid_rec + 0x158u, 2u);
    g4media_wr32(valid_rec + 0x15cu, 0x1au);
    g4media_wr32(valid_rec + 0x160u, 6u);
    g4media_wr32(valid_rec + 0x16cu, 3u);
    g4media_wr32(valid_rec + 0x170u, 1u);
    TEST_ASSERT(g4media_wrap_mpr_set_movie_rec_param(valid_rec) == 0);
    TEST_ASSERT(memcmp(g_mock_last_movie_rec_param, valid_rec, sizeof(valid_rec)) == 0);

    /* (b) 全零主视频+开启 simulRec 但 sub_VQuality=0 场景 -> 必须规范化到有效表项 */
    uint8_t bad_rec[G4MEDIA_MOVIE_REC_PARAM_SIZE];
    memset(bad_rec, 0, sizeof(bad_rec));
    g4media_wr32(bad_rec + 0x04u, 0x1000u);
    bad_rec[0x0cu] = 1u;
    bad_rec[0x156u] = 1u;
    TEST_ASSERT(g4media_wrap_mpr_set_movie_rec_param(bad_rec) == 0);
    TEST_ASSERT(g4media_video_bitrate_kbps(g4media_rd32(g_mock_last_movie_rec_param + 0x12cu)) > 0u);
    TEST_ASSERT(g4media_is_valid_audio_param(g4media_rd32(g_mock_last_movie_rec_param + 0x13cu),
                                             g4media_rd32(g_mock_last_movie_rec_param + 0x140u)) == 1);
    TEST_ASSERT(g4media_video_bitrate_kbps(g4media_rd32(g_mock_last_movie_rec_param + 0x15cu)) > 0u);
    TEST_ASSERT(g4media_is_valid_audio_param(g4media_rd32(g_mock_last_movie_rec_param + 0x16cu),
                                             g4media_rd32(g_mock_last_movie_rec_param + 0x170u)) == 1);

    /* (c) GetMovieRecParam 返回 InitMovieRecParam 默认 0xff/5/0xff 时应就地修复 */
    memset(g_mock_seed_get_movie_rec_param, 0, sizeof(g_mock_seed_get_movie_rec_param));
    g4media_wr32(g_mock_seed_get_movie_rec_param + 0x128u, 0xcu);
    g4media_wr32(g_mock_seed_get_movie_rec_param + 0x12cu, 0xffu);
    g4media_wr32(g_mock_seed_get_movie_rec_param + 0x130u, 0xcu);
    g4media_wr32(g_mock_seed_get_movie_rec_param + 0x13cu, 5u);
    g4media_wr32(g_mock_seed_get_movie_rec_param + 0x140u, 0xffu);
    uint8_t got_rec[G4MEDIA_MOVIE_REC_PARAM_SIZE];
    memset(got_rec, 0, sizeof(got_rec));
    TEST_ASSERT(g4media_wrap_mpr_get_movie_rec_param(got_rec) == 0 && g_mock_get_movie_rec_param_calls == 1);
    TEST_ASSERT(g4media_rd32(got_rec + 0x128u) < 0xcu);
    TEST_ASSERT(g4media_video_bitrate_kbps(g4media_rd32(got_rec + 0x12cu)) > 0u);
    TEST_ASSERT(g4media_rd32(got_rec + 0x130u) < 0xcu);
    TEST_ASSERT(g4media_is_valid_audio_param(g4media_rd32(got_rec + 0x13cu), g4media_rd32(got_rec + 0x140u)) == 1);

    /* (d) GetMovieRemain 输入规范化 */
    uint8_t bad_min[G4MEDIA_MOVIE_REMAIN_IN_SIZE];
    memset(bad_min, 0, sizeof(bad_min));
    g4media_wr32(bad_min + 0x04u, 0x1000u);
    bad_min[0x20u] = 1u;
    TEST_ASSERT(g4media_wrap_mpr_get_movie_remain(bad_min, mov_out) == 0);
    TEST_ASSERT(g4media_video_bitrate_kbps(g4media_rd32(g_mock_last_movie_remain_in + 0x14u)) > 0u);
    TEST_ASSERT(g4media_is_valid_audio_param(g4media_rd32(g_mock_last_movie_remain_in + 0x18u),
                                             g4media_rd32(g_mock_last_movie_remain_in + 0x1cu)) == 1);
    TEST_ASSERT(g4media_video_bitrate_kbps(g4media_rd32(g_mock_last_movie_remain_in + 0x30u)) > 0u);
    printf("[PASS 16] v34 MovieRecParam / GetMovieRecParam / GetMovieRemain 规范化全部通过\n");

    /* 17. v35 GetStatus 真实盘符门槛校验：未挂载时绝不伪报 mounted=1，挂载分配 'A' 后正确补全 */
    g4media_app_base = (uintptr_t)fake_app;
    *(uint32_t *)(fake_app + G4MEDIA_OFF_MEDIA_CNT) = 2u;
    g4media_set_slot1_media_id(0x1000u);
    g4media_orig_get_status = NULL;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_g4_get_mount_drives;
    g4media_g4_fsys.get_drive_letter = mock_g4_get_drive_letter;
    g_mock_sd_inserted = 1;
    g_mock_sd_mounted = 0;
    g4media_get_status_out_t st_unmounted;
    memset(&st_unmounted, 0, sizeof(st_unmounted));
    st_unmounted.mounted = 1u;
    g4media_hook_get_status(&mid_sd, &st_unmounted);
    TEST_ASSERT(st_unmounted.mounted == 0u);

    g4media_orig_get_status = mock_orig_get_status_zero;
    g_mock_sd_mounted = 1;
    g4media_get_status_out_t st_mounted;
    g4media_hook_get_status(&mid_sd, &st_mounted);
    TEST_ASSERT(st_mounted.status == 0u && st_mounted.mounted == 1u && st_mounted.badblk == 0u);
    g4media_orig_get_status = NULL;
    for (unsigned flag = 0; flag < 5; ++flag) {
        memset(&st_mounted, 0, sizeof(st_mounted));
        st_mounted.status = flag == 3 ? 41u : 37u;
        st_mounted.badblk = flag == 0;
        st_mounted.wp = flag == 1;
        st_mounted.ro = flag == 2;
        g4media_get_status_out_t before = st_mounted;
        g4media_hook_get_status(&mid_sd, &st_mounted);
        if (flag == 4) {
            TEST_ASSERT(st_mounted.status == 0u && st_mounted.mounted == 1u);
        } else {
            TEST_ASSERT(st_mounted.status == before.status && !st_mounted.mounted);
            TEST_ASSERT(st_mounted.badblk == before.badblk && st_mounted.wp == before.wp && st_mounted.ro == before.ro);
        }
    }
    g4media_orig_get_status = mock_orig_get_status_zero;
    printf("[PASS 17] v35 GetStatus 真实盘符门槛校验通过\n");

    /* 18. v36 单卡槽 MovieRecParam 精确位宽置位(不踩踏相邻字节) 与 libmp5 按值传参结构体尺寸/对齐断言 */
    TEST_ASSERT(sizeof(g4media_mov_remain_in_val_t) == 0x3cu);
    TEST_ASSERT(sizeof(g4media_movie_rec_val_t) == 0x188u);
    TEST_ASSERT(_Alignof(g4media_movie_rec_val_t) == 8u);

    uint8_t v36_rec[G4MEDIA_MOVIE_REC_PARAM_SIZE];
    memset(v36_rec, 0, sizeof(v36_rec));
    v36_rec[0x00u] = 1u; /* relayRec */
    v36_rec[0x01u] = 0xa1u; v36_rec[0x02u] = 0xb2u; v36_rec[0x03u] = 0xc3u;
    g4media_wr32(v36_rec + 0x04u, 0x1000u);
    v36_rec[0x0cu] = 1u; /* simulRec */
    v36_rec[0x0du] = 0xd4u;
    v36_rec[0x24u] = 0u; /* allowRecord */
    v36_rec[0x25u] = 0xe5u;
    g4media_wr32(v36_rec + 0x28u, 2u); /* dual-slot mode */
    v36_rec[0x38u] = 1u; /* isolate */
    v36_rec[0x39u] = 0xf6u;
    v36_rec[0x154u] = 0x5au;
    v36_rec[0x155u] = 0x6bu;
    v36_rec[0x156u] = 1u; /* sub156 */
    v36_rec[0x157u] = 0x7cu;
    g4media_wr32(v36_rec + 0x128u, 1u);
    g4media_wr32(v36_rec + 0x12cu, 0x0eu);
    g4media_wr32(v36_rec + 0x130u, 0u);
    g4media_wr32(v36_rec + 0x13cu, 0u);
    g4media_wr32(v36_rec + 0x140u, 2u);

    memset(g_mock_last_movie_rec_param, 0, sizeof(g_mock_last_movie_rec_param));
    TEST_ASSERT(g4media_wrap_mpr_set_movie_rec_param(v36_rec) == 0);
    TEST_ASSERT(g_mock_last_movie_rec_param[0x00u] == 0u);
    TEST_ASSERT(g_mock_last_movie_rec_param[0x01u] == 0xa1u && g_mock_last_movie_rec_param[0x02u] == 0xb2u && g_mock_last_movie_rec_param[0x03u] == 0xc3u);
    TEST_ASSERT(g_mock_last_movie_rec_param[0x0cu] == 0u && g_mock_last_movie_rec_param[0x0du] == 0xd4u);
    TEST_ASSERT(g_mock_last_movie_rec_param[0x24u] == 1u && g_mock_last_movie_rec_param[0x25u] == 0xe5u);
    TEST_ASSERT(g4media_rd32(g_mock_last_movie_rec_param + 0x28u) == 0u);
    TEST_ASSERT(g_mock_last_movie_rec_param[0x38u] == 0u && g_mock_last_movie_rec_param[0x39u] == 0xf6u);
    TEST_ASSERT(g_mock_last_movie_rec_param[0x154u] == 0x5au && g_mock_last_movie_rec_param[0x155u] == 0x6bu);
    TEST_ASSERT(g_mock_last_movie_rec_param[0x156u] == 0u && g_mock_last_movie_rec_param[0x157u] == 0x7cu);
    TEST_ASSERT(g_mock_last_movie_remain_in[0x20u] == 0u);
    printf("[PASS 18] v36 单卡 MovieRecParam 位宽保护与 AAPCS 结构体布局校验通过\n");

    /* 19. P0+P2+P1 mpr::EnterRec/ExitRec 透传放行、非0/NULL回退合成及 RecordStill 透传校验 */
    reset_bridge_state();
    g4media_orig_mpr_set_issue_event = mock_real_mpr_set_issue_event;
    g4media_orig_mpr_enter_rec = mock_real_mpr_enter_rec;
    g4media_orig_mpr_exit_rec = mock_real_mpr_exit_rec;
    g4media_orig_mpr_record_still = mock_real_mpr_record_still;

    /* 19a. 原函数返回 0：正常透传，不重复伪造 0x1030 / 0x1031 */
    uint32_t enter_in[2] = { 0x1000u, 1u };
    g_mock_mpr_enter_rec_rc = 0;
    TEST_ASSERT(g4media_wrap_mpr_enter_rec(enter_in) == 0);
    TEST_ASSERT(g_mock_mpr_enter_rec_calls == 1);
    TEST_ASSERT(g_mock_mpr_evt_calls == 0);

    uint32_t exit_in[1] = { 0x1000u };
    g_mock_mpr_exit_rec_rc = 0;
    TEST_ASSERT(g4media_wrap_mpr_exit_rec(exit_in) == 0);
    TEST_ASSERT(g_mock_mpr_exit_rec_calls == 1);
    TEST_ASSERT(g_mock_mpr_evt_calls == 0);

    /* 19b. 原函数返回非 0：调用后回退合成 EVTID 0x1030 / 0x1031 */
    g_mock_mpr_enter_rec_rc = -1;
    TEST_ASSERT(g4media_wrap_mpr_enter_rec(enter_in) == 0);
    TEST_ASSERT(g_mock_mpr_enter_rec_calls == 2);
    TEST_ASSERT(g_mock_mpr_evt_calls == 1 && g_mock_mpr_last_evt == 0x1030u);
    TEST_ASSERT(g_mock_mpr_last_evt_size == 0x0cu);
    TEST_ASSERT(g_mock_mpr_last_evt_words[0] == 0x1030u && g_mock_mpr_last_evt_words[1] == 0u);

    g_mock_mpr_exit_rec_rc = -1;
    TEST_ASSERT(g4media_wrap_mpr_exit_rec(exit_in) == 0);
    TEST_ASSERT(g_mock_mpr_exit_rec_calls == 2);
    TEST_ASSERT(g_mock_mpr_evt_calls == 2 && g_mock_mpr_last_evt == 0x1031u);
    TEST_ASSERT(g_mock_mpr_last_evt_size == 0x0cu);
    TEST_ASSERT(g_mock_mpr_last_evt_words[0] == 0x1031u && g_mock_mpr_last_evt_words[1] == 0u);

    /* 19c. 原函数为 NULL：直接回退合成完成事件 */
    g4media_orig_mpr_enter_rec = NULL;
    g4media_orig_mpr_exit_rec = NULL;
    TEST_ASSERT(g4media_wrap_mpr_enter_rec(enter_in) == 0);
    TEST_ASSERT(g_mock_mpr_evt_calls == 3 && g_mock_mpr_last_evt == 0x1030u);
    TEST_ASSERT(g4media_wrap_mpr_exit_rec(exit_in) == 0);
    TEST_ASSERT(g_mock_mpr_evt_calls == 4 && g_mock_mpr_last_evt == 0x1031u);

    /* 19d. I7: 真实媒体/空间故障码 (-28/-5) 与空卡槽下的 -1 绝不伪造 0x1030，原样透传错误码 */
    g4media_orig_mpr_enter_rec = mock_real_mpr_enter_rec;
    g4media_set_enter_rec_synth_on_err(0);
    g_mock_mpr_enter_rec_rc = -28;
    TEST_ASSERT(g4media_wrap_mpr_enter_rec(enter_in) == -28);
    TEST_ASSERT(g_mock_mpr_evt_calls == 4);
    g_mock_mpr_enter_rec_rc = -5;
    TEST_ASSERT(g4media_wrap_mpr_enter_rec(enter_in) == -5);
    TEST_ASSERT(g_mock_mpr_evt_calls == 4);

    g4media_fsys_api_t saved_fsys_19 = g4media_g4_fsys;
    g4media_query_inout_fn_t saved_qio_19 = g4media_custom_query_inout;
    g4media_g4_fsys.resolved = 1;
    g4media_g4_fsys.available = 1;
    g4media_g4_fsys.get_mount_drives = mock_g4_get_mount_drives;
    g4media_g4_fsys.get_drive_letter = mock_g4_get_drive_letter;
    g4media_custom_query_inout = mock_query_inout_g4;
    g_mock_sd_inserted = 0;
    g_mock_sd_mounted = 0;
    g_mock_mpr_enter_rec_rc = -1;
    TEST_ASSERT(g4media_wrap_mpr_enter_rec(enter_in) == -1);
    TEST_ASSERT(g_mock_mpr_evt_calls == 4);
    g4media_g4_fsys = saved_fsys_19;
    g4media_custom_query_inout = saved_qio_19;

    uint32_t still_in[4] = { 1u, 2u, 3u, 4u };
    uint32_t still_out[2] = { 0u, 0u };
    g4media_note_s2(100u);
    g4media_note_s2(102u);
    TEST_ASSERT(g4media_take_s2_age(150u) == 50);
    TEST_ASSERT(g4media_take_s2_age(151u) == -1);
    g4media_note_s2(200u);
    TEST_ASSERT(g4media_take_s2_age(5300u) == -1);
    TEST_ASSERT(g4media_wrap_mpr_record_still(still_in, still_out) == 7);
    TEST_ASSERT(strstr(s_last_log, "s2_age_ms=-1 call_ms=") != NULL);
    TEST_ASSERT(g_mock_mpr_record_still_calls == 1 && still_out[0] == 0x12345678u);
    printf("[PASS 19] P0+P2 mpr::EnterRec/ExitRec 透传与回退事件及 RecordStill 校验通过\n");

    /* 20. Track 1: Gen5 Backup KV Overlay 持久化、尺寸捕获、部分叠写与 Gen4 NVRAM 隔离校验 */
    {
        const char *kv_path = "g5_backup_test.kv";
        (void)unlink(kv_path);
        g4backup_reset_all_state_for_test();
        g4backup_set_store_path(kv_path);
        g4backup_orig_read         = mock_g4_bk_read;
        g4backup_orig_write        = mock_g4_bk_write;
        g4backup_orig_sync_subsys  = mock_g4_bk_sync_subsys;
        g4backup_orig_sync_all     = mock_g4_bk_sync_all;
        g4backup_orig_reset_subsys = mock_g4_bk_reset_subsys;
        g4backup_orig_reset_all    = mock_g4_bk_reset_all;

        g_mock_g4_bk_read_calls = g_mock_g4_bk_write_calls = 0;
        g_mock_g4_bk_sync_sub_calls = g_mock_g4_bk_sync_all_calls = 0;
        g_mock_g4_bk_reset_sub_calls = g_mock_g4_bk_reset_all_calls = 0;

        /* 20a. GOT hook 清单校验 (12 appFw + 5 libmp5 = 17) */
        g_mock_got_rec_cnt = 0u;
        g4backup_custom_got_hook_cb = mock_record_got_hook;
        g4backup_install_hooks(0x10000000u, 0x20000000u);
        g4backup_custom_got_hook_cb = NULL;
        TEST_ASSERT(g_mock_got_rec_cnt == 17u);

        /* 20b. 首次开机 2886 项 save + 1804 项 mr 全表尺寸捕获，无持久化数据时安全返回 -1 */
        enum { N_SAVE = 2100 };
        uint32_t save_ids[N_SAVE + 1];
        void    *save_bufs[N_SAVE];
        uint32_t save_sizes[N_SAVE];
        uint32_t save_vals[N_SAVE];
        for (size_t i = 0; i < N_SAVE; i++) {
            save_ids[i]   = 0x02cf0000u + (uint32_t)i;
            save_vals[i]  = 0u;
            save_bufs[i]  = &save_vals[i];
            save_sizes[i] = (i == 0u) ? 1u : ((i == 1u) ? 2u : 4u);
        }
        save_ids[N_SAVE] = 0u;
        TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);

        /* 写入不同宽度设置与 setting_attr 并验证写透模式 (debounce=0) 立即原子落盘 */
        g4backup_set_debounce_ms(0u);
        uint8_t  v_b1 = 0x5au;
        uint16_t v_h2 = 0x1234u;
        uint32_t v_w4 = 0xdeadbeefu;
        uint32_t v_mr = 0x00000007u;
        TEST_ASSERT(g4backup_hook_write(0x02cfu, save_ids[0], &v_b1) == 0);
        {
            /* 未调 sync_subsystem 前磁盘文件就应已存在且可读 */
            struct stat st_kv;
            TEST_ASSERT(stat(kv_path, &st_kv) == 0 && st_kv.st_size > 16);
        }
        TEST_ASSERT(g4backup_hook_write(0x02cfu, save_ids[1], &v_h2) == 0);
        TEST_ASSERT(g4backup_hook_write(0x02cfu, save_ids[10], &v_w4) == 0);
        TEST_ASSERT(g4backup_hook_write_setting_attr(2u, 0x02cfu, save_ids[10], &v_mr) == 0);
        TEST_ASSERT(g_mock_g4_bk_write_calls == 0);
        TEST_ASSERT(g_mock_g4_bk_sync_sub_calls == 0);

        /* 不调 Backup_sync_subsystem 直接模拟重启：验证写透落盘生效 */
        g4backup_reset_all_state_for_test();
        g4backup_set_store_path(kv_path);

        uint8_t  r_b1 = 0u;
        uint16_t r_h2 = 0u;
        uint32_t r_w4 = 0u, r_mr = 0u;
        TEST_ASSERT(g4backup_hook_get_datasize(save_ids[0]) == 1);
        TEST_ASSERT(g4backup_hook_get_datasize(save_ids[1]) == 2);
        TEST_ASSERT(g4backup_hook_nread(save_ids[0], &r_b1, 1u) == 1 && r_b1 == 0x5au);
        TEST_ASSERT(g4backup_hook_read(save_ids[1], &r_h2) == 2 && r_h2 == 0x1234u);
        TEST_ASSERT(g4backup_hook_read_4byte(save_ids[10], &r_w4) == 4 && r_w4 == 0xdeadbeefu);
        TEST_ASSERT(g4backup_hook_nread_setting_attr(2u, save_ids[10], &r_mr, 4u) == 4 && r_mr == 7u);
        TEST_ASSERT(g4backup_hook_nread_setting_attr(1u, save_ids[10], &r_mr, 4u) == -1);

        /* FL2/FL3 默认与旧版零值只在普通设置区迁移，MR 区互不借用。 */
        {
            uint32_t id = G4BACKUP_BKID_CREATIVE_LOOK_OPT_STILL_14;
            uint8_t val = 0, zero = 0;
            int enabled = g4backup_enable_cokee_mymenu_default;
            g4backup_enable_cokee_mymenu_default = 1;
            TEST_ASSERT(g4backup_hook_nread_setting_attr(0, id, &val, 1) == 1 && val == 10);
            TEST_ASSERT(g4backup_hook_nread_setting_attr(2, id, &val, 1) == -1);
            pthread_mutex_lock(&g4backup_lock);
            TEST_ASSERT(g4backup_kv_upsert_locked(0, id, 1, &zero) == 0);
            TEST_ASSERT(g4backup_kv_upsert_locked(2, id, 1, &zero) == 0);
            pthread_mutex_unlock(&g4backup_lock);
            TEST_ASSERT(g4backup_hook_nread_setting_attr(0, id, &val, 1) == 1 && val == 10);
            TEST_ASSERT(g4backup_hook_nread_setting_attr(2, id, &val, 1) == 1 && val == 0);
            g4backup_enable_cokee_mymenu_default = enabled;
        }

        /* 20d. 部分持久化叠写校验：save 返回 -1，appFw 填充出厂默认值，随即 mr 调用触发精准叠写 */
        memset(save_vals, 0, sizeof(save_vals));
        save_sizes[1] = 4u; /* 旧版 2B 键在新版 4B 槽位恢复 */
        TEST_ASSERT(g4backup_hook_nread_multi(save_ids, save_bufs, save_sizes) == -1);
        save_sizes[1] = 2u;
        for (size_t i = 0; i < N_SAVE; i++) {
            save_vals[i] = 0xA0000000u + (uint32_t)i; /* 模拟 appFw 出厂默认填充 */
        }
        uint32_t mr_ids[3] = { 0x02cf2000u, 0x02cf2001u, 0u };
        uint32_t mr_v[2] = { 0u, 0u };
        void    *mr_bufs[2] = { &mr_v[0], &mr_v[1] };
        uint32_t mr_sizes[2] = { 4u, 4u };
        (void)g4backup_hook_nread_multi(mr_ids, mr_bufs, mr_sizes);
        TEST_ASSERT((save_vals[0] & 0xffu) == 0x5au);
        TEST_ASSERT(save_vals[1] == 0x1234u);
        TEST_ASSERT(save_vals[10] == 0xdeadbeefu);
        TEST_ASSERT(save_vals[5] == 0xA0000005u); /* 未修改键完整保留出厂默认 */

        /* 20e. 全量快照命中路径 */
        uint32_t full_ids[3] = { save_ids[0], save_ids[1], 0u };
        uint32_t fv0 = 0u, fv1 = 0u;
        void    *fbufs[2] = { &fv0, &fv1 };
        uint32_t fsizes[2] = { 1u, 2u };
        TEST_ASSERT(g4backup_hook_nread_multi(full_ids, fbufs, fsizes) == 2);
        TEST_ASSERT(fv0 == 0x5au && fv1 == 0x1234u);

        /* 20f. 原生 Gen4 BKID 透传与 reset_all 严防抹除四代 NVRAM */
        char g4_model[32] = {0};
        TEST_ASSERT(g4backup_hook_read(0x003e0005u, g4_model) == 16 && strcmp(g4_model, "ZV-E10") == 0);
        uint32_t g4_val = 42u;
        TEST_ASSERT(g4backup_hook_write(0x003eu, 0x003e0001u, &g4_val) == 0 && g_mock_g4_bk_write_calls == 1);
        TEST_ASSERT(g4backup_hook_reset_subsystem(0x02cfu, 0u) == 0 && g_mock_g4_bk_reset_sub_calls == 0);
        TEST_ASSERT(g4backup_hook_reset_all(0u) == 0 && g_mock_g4_bk_reset_all_calls == 0);

        /* 20g. 损坏文件抗崩溃校验 */
        FILE *cfp = fopen(kv_path, "wb");
        TEST_ASSERT(cfp != NULL);
        fwrite("CORRUPT_HEADER", 1u, 14u, cfp);
        fclose(cfp);
        g4backup_reset_all_state_for_test();
        g4backup_set_store_path(kv_path);
        TEST_ASSERT(g4backup_hook_nread(save_ids[0], &r_b1, 1u) == -1);

        (void)unlink(kv_path);
        g4backup_orig_read = NULL;
        g4backup_orig_write = NULL;
        g4backup_orig_sync_subsys = NULL;
        g4backup_orig_sync_all = NULL;
        g4backup_orig_reset_subsys = NULL;
        g4backup_orig_reset_all = NULL;
    }
    printf("[PASS 20] Track 1 五代 Backup KV Overlay 持久化、部分叠写与 NVRAM 隔离通过\n");

    /* 21. Track 2: appFw 回放滑屏缓存 DMM unit_type=0x64d 三池防死锁路由 (0x389[4] + 0x50b3f[1] + 0x22d[1])、
     *     dmm_free_core 槽位回收与 NO_WAIT 消息改写校验 (根治第 5 槽 timeout=-1 阻塞锁死回放退出) */
    TEST_ASSERT(g4media_remap_appfw_dmm_unit_type(0x0000064du) == 0x00000389u);
    TEST_ASSERT(g4media_remap_appfw_dmm_fallback_unit_type(0x0000064du) == 0x00050b3fu);
    TEST_ASSERT(g4media_remap_appfw_dmm_fallback2_unit_type(0x0000064du) == 0x0000022du);
    TEST_ASSERT(g4media_remap_appfw_dmm_unit_type(0x000e0b00u) == 0x000e0b00u);
    TEST_ASSERT(g4media_remap_appfw_dmm_fallback_unit_type(0x000e0b00u) == 0u);
    TEST_ASSERT(g4media_remap_appfw_dmm_fallback2_unit_type(0x000e0b00u) == 0u);
    TEST_ASSERT(g4media_remap_appfw_dmm_unit_type(0x00000243u) == 0x00000243u);
    {
        g_mock_appfw_dmm_389_used = 0;
        g_mock_appfw_dmm_50b3f_used = 0;
        g_mock_appfw_dmm_22d_used = 0;
        g_mock_appfw_dmm_389_calls = 0;
        g_mock_appfw_dmm_free_calls = 0;
        g_mock_appfw_dmm_last_ut = 0u;
        g_mock_appfw_dmm_last_flag = 0u;
        g_mock_appfw_dmm_size_ut = 0u;
        g4media_appfw_dmm_reset_tracking_for_test();
        g4media_orig_appfw_dmm_alloc_core = mock_appfw_dmm_alloc_core;
        g4media_orig_appfw_dmm_free_core = mock_appfw_dmm_free_core;
        g4media_orig_appfw_dmm_get_unit_size = mock_appfw_dmm_get_unit_size;
        g4media_set_appfw_dmm_remap_enabled(1);

        uint8_t uo[20];
        uint32_t handles[5] = { 0u };
        /* 前 4 槽走主池 0x00000389，并附带 flag|=0x10 (NO_WAIT 快速失败位) */
        for (int i = 0; i < 4; i++) {
            memset(uo, 0, sizeof(uo));
            TEST_ASSERT(g4media_hook_appfw_dmm_alloc_core(0x0000064du, 1u, uo) == 0);
            TEST_ASSERT(g4media_rd32(uo + 0u) == 0x00000389u);
            TEST_ASSERT(g4media_rd32(uo + 4u) == (uint32_t)(0x3891u + (uint32_t)i));
            TEST_ASSERT(g4media_rd32(uo + 12u) == 0x003fc000u);
            TEST_ASSERT((g_mock_appfw_dmm_last_flag & 0x10u) != 0u);
            handles[i] = g4media_rd32(uo + 4u);
        }
        /* 第 5 槽绝不再次打满 0x00000389 (防止 dmm.ko timeout=-1 永久挂死)，直接路由至 0x00050b3f */
        memset(uo, 0, sizeof(uo));
        TEST_ASSERT(g4media_hook_appfw_dmm_alloc_core(0x0000064du, 1u, uo) == 0);
        TEST_ASSERT(g_mock_appfw_dmm_389_calls == 4);
        TEST_ASSERT(g4media_rd32(uo + 0u) == 0x00050b3fu);
        TEST_ASSERT(g4media_rd32(uo + 4u) == 0x5b3fu);
        TEST_ASSERT(g4media_rd32(uo + 12u) == 0x003fc000u);
        handles[4] = g4media_rd32(uo + 4u);
        /* 第 6 槽达到 5 槽上限，直接快速返回失败与哨兵句柄 0xFFFF 且不再发 IPC */
        memset(uo, 0, sizeof(uo));
        TEST_ASSERT(g4media_hook_appfw_dmm_alloc_core(0x0000064du, 1u, uo) == -1023);
        TEST_ASSERT(g_mock_appfw_dmm_389_calls == 4);
        TEST_ASSERT(g4media_rd32(uo + 4u) == 0xffffu);

        /* 退出回放经 appFw:dmm_free_core 释放 5 槽 + 0xFFFF 哨兵短路，归还全部容量 */
        TEST_ASSERT(g4media_hook_appfw_dmm_free_core(0xffffu, 2u) == 0);
        TEST_ASSERT(g_mock_appfw_dmm_free_calls == 0);
        for (int i = 0; i < 5; i++) {
            TEST_ASSERT(g4media_hook_appfw_dmm_free_core(handles[i], 2u) == 0);
        }
        TEST_ASSERT(g_mock_appfw_dmm_free_calls == 5);
        TEST_ASSERT(g_mock_appfw_dmm_389_used == 0 && g_mock_appfw_dmm_50b3f_used == 0);

        /* 第二轮进回放：若 0x00050b3f 被四代其他子系统临时占用，第 5 槽无缝回退至 0x0000022d */
        g_mock_appfw_dmm_50b3f_used = 1;
        for (int i = 0; i < 4; i++) {
            memset(uo, 0, sizeof(uo));
            TEST_ASSERT(g4media_hook_appfw_dmm_alloc_core(0x0000064du, 1u, uo) == 0);
            TEST_ASSERT(g4media_rd32(uo + 0u) == 0x00000389u);
            handles[i] = g4media_rd32(uo + 4u);
        }
        memset(uo, 0, sizeof(uo));
        TEST_ASSERT(g4media_hook_appfw_dmm_alloc_core(0x0000064du, 1u, uo) == 0);
        TEST_ASSERT(g4media_rd32(uo + 0u) == 0x0000022du);
        TEST_ASSERT(g4media_rd32(uo + 4u) == 0x22d1u);
        handles[4] = g4media_rd32(uo + 4u);
        for (int i = 0; i < 5; i++) {
            TEST_ASSERT(g4media_hook_appfw_dmm_free_core(handles[i], 2u) == 0);
        }
        TEST_ASSERT(g_mock_appfw_dmm_22d_used == 0);
        g_mock_appfw_dmm_50b3f_used = 0;

        /* NO_WAIT 消息改写守卫：仅对作用域内当前线程的 0x0061003c cmd=1 生效 */
        {
            uint8_t dmm_msg[0x18u];
            memset(dmm_msg, 0, sizeof(dmm_msg));
            g4media_wr16(dmm_msg + 0x00u, 1u);          /* DMM_CMD_ALLOC */
            g4media_wr32(dmm_msg + 0x04u, 0x00000389u);
            g4media_wr32(dmm_msg + 0x0cu, 0xffffffffu); /* timeout = -1 */
            g4media_wr16(dmm_msg + 0x16u, 1u);          /* flag = 1 */
            /* 作用域外不得改写 */
            TEST_ASSERT(g4media_patch_appfw_dmm_alloc_msg_nowait(0x0061003cu, dmm_msg, 1234L) == 0);
            TEST_ASSERT(g4media_rd32(dmm_msg + 0x0cu) == 0xffffffffu);
            /* 进入作用域后，其他线程/其他 QID/非 cmd=1 仍不改写 */
            int nw = g4media_appfw_dmm_nowait_enter(1234L);
            TEST_ASSERT(nw >= 0);
            TEST_ASSERT(g4media_patch_appfw_dmm_alloc_msg_nowait(0x0061003cu, dmm_msg, 5678L) == 0);
            TEST_ASSERT(g4media_patch_appfw_dmm_alloc_msg_nowait(0x0059000eu, dmm_msg, 1234L) == 0);
            g4media_wr16(dmm_msg + 0x00u, 4u); /* FREE */
            TEST_ASSERT(g4media_patch_appfw_dmm_alloc_msg_nowait(0x0061003cu, dmm_msg, 1234L) == 0);
            g4media_wr16(dmm_msg + 0x00u, 1u); /* ALLOC */
            TEST_ASSERT(g4media_patch_appfw_dmm_alloc_msg_nowait(0x0061003cu, dmm_msg, 1234L) == 1);
            TEST_ASSERT(g4media_rd32(dmm_msg + 0x0cu) == 0u);
            TEST_ASSERT(g4media_rd16(dmm_msg + 0x16u) == 0x11u);
            g4media_appfw_dmm_nowait_leave(nw);
        }

        /* 非 0x64d 透传不变 */
        memset(uo, 0, sizeof(uo));
        TEST_ASSERT(g4media_hook_appfw_dmm_alloc_core(0x000e0b00u, 1u, uo) == 0);
        TEST_ASSERT(g4media_rd32(uo + 0u) == 0x000e0b00u);
        /* dmm_get_unit_size 指针入参重映射且不篡改调用方入参 */
        uint32_t query_ut = 0x0000064du;
        uint32_t out_pair[2] = { 0u, 99u };
        g4media_hook_appfw_dmm_get_unit_size(&query_ut, out_pair);
        TEST_ASSERT(query_ut == 0x0000064du);
        TEST_ASSERT(g_mock_appfw_dmm_size_ut == 0x00000389u);
        TEST_ASSERT(out_pair[0] == 0x003fc000u && out_pair[1] == 0u);
        /* 安全模式关闭重映射后直接透传 0x64d */
        g4media_set_appfw_dmm_remap_enabled(0);
        memset(uo, 0, sizeof(uo));
        TEST_ASSERT(g4media_hook_appfw_dmm_alloc_core(0x0000064du, 1u, uo) == -1023);
        TEST_ASSERT(g_mock_appfw_dmm_last_ut == 0x0000064du);
        g4media_hook_appfw_dmm_get_unit_size(&query_ut, out_pair);
        TEST_ASSERT(g_mock_appfw_dmm_size_ut == 0x0000064du && out_pair[1] == 1u);

        g4media_set_appfw_dmm_remap_enabled(1);
        g4media_appfw_dmm_reset_tracking_for_test();
        g4media_orig_appfw_dmm_alloc_core = NULL;
        g4media_orig_appfw_dmm_free_core = NULL;
        g4media_orig_appfw_dmm_get_unit_size = NULL;
    }
    printf("[PASS 21] Track 2 appFw DMM 0x64d 三池防死锁路由 (0x389+0x50b3f+0x22d)、free 回收与 NO_WAIT 守卫通过\n");

    /* 22. DMM 透传验证（不再抢先重映射 codec unit_type，避免回放 munmap EINVAL）+ 纯映射表 & AvbbcApi BgmOpen/BgmStart 翻译 */
    {
        static const uint32_t g5_codec_units[18] = {
            0x0008122bu, 0x00081227u, 0x0008120cu, 0x00080f1au, 0x00080f1bu, 0x00080f1cu,
            0x0008101au, 0x0008101cu, 0x0008111eu, 0x00081120u, 0x00081123u, 0x00081159u,
            0x000002c1u, 0x00080f1du, 0x0008105cu, 0x000003c3u, 0x0008101du, 0x0000039bu
        };
        for (size_t i = 0; i < 18u; i++) {
            uint32_t p0 = 0u, p1 = 0u, p2 = 0u;
            TEST_ASSERT(g4media_remap_mp5_dmm_unit_type(g5_codec_units[i], &p0, &p1, &p2) == 1 && p0 != 0u);
        }

        /* dmm_alloc_core 应直接透传原始 unit_type，不抢先改写；失败时返回 NULL（仅 0x660 走 mmap 兜底） */
        reset_bridge_state();
        g4media_orig_dmm_alloc_core = mock_orig_dmm_alloc_null;
        uint8_t codec_unit_out[0x60];
        memset(codec_unit_out, 0, sizeof(codec_unit_out));
        void *crec = g4media_hook_dmm_alloc_core(0x00080f1au, 0u, 1u, 0u, codec_unit_out, 0u, NULL);
        TEST_ASSERT(crec == NULL && g_mock_dmm_alloc_calls == 1);
        g4media_orig_dmm_alloc_core = mock_codec_dmm_alloc;
        g_mock_dmm_fail_unit = 0u;
        crec = g4media_hook_dmm_alloc_core(0x000002bcu, 0u, 1u, 0u, codec_unit_out, 0u, NULL);
        TEST_ASSERT(crec == g_mock_dmm_phys_buf && g4media_rd32(codec_unit_out + 0x0cu) == 0x000002bcu);

        /* AvbbcApi BgmOpen (0x230, cmd=0, sz=0x40 -> 0x34, +0x28/+0x2c -> +0x2c/+0x30) */
        uint8_t pm[0x24], vbuf[0x40];
        memset(pm, 0, sizeof(pm));
        memset(vbuf, 0, sizeof(vbuf));
        g4media_wr16(pm + 0x02u, 0u);
        g4media_wr32(pm + 0x08u, 0x40u);
        g4media_wr32(pm + 0x1cu, 0x230u);
        g4media_wr32(vbuf + 0x00u, 0x11111111u);
        g4media_wr32(vbuf + 0x28u, 0x22223333u);
        g4media_wr32(vbuf + 0x2cu, 0x44445555u);
        TEST_ASSERT(g4media_translate_avbbc_send(pm, vbuf) == 1);
        TEST_ASSERT(g4media_rd32(pm + 0x08u) == 0x34u);
        TEST_ASSERT(g4media_rd32(vbuf + 0x00u) == 0x11111111u);
        TEST_ASSERT(g4media_rd32(vbuf + 0x28u) == 0u);
        TEST_ASSERT(g4media_rd32(vbuf + 0x2cu) == 0x22223333u);
        TEST_ASSERT(g4media_rd32(vbuf + 0x30u) == 0x44445555u);

        /* AvbbcApi BgmStart (0x230, cmd=1, sz=0x1c -> 0x18) */
        memset(pm, 0, sizeof(pm));
        g4media_wr16(pm + 0x02u, 1u);
        g4media_wr32(pm + 0x08u, 0x1cu);
        g4media_wr32(pm + 0x1cu, 0x230u);
        TEST_ASSERT(g4media_translate_avbbc_send(pm, vbuf) == 2);
        TEST_ASSERT(g4media_rd32(pm + 0x08u) == 0x18u);

        /* 视频 DecOpen (0x220, cmd=0, sz=0x60) & DecStart (0x220, cmd=1, sz=0x40) 保持原样 */
        g4media_wr16(pm + 0x02u, 0u);
        g4media_wr32(pm + 0x08u, 0x60u);
        g4media_wr32(pm + 0x1cu, 0x220u);
        TEST_ASSERT(g4media_translate_avbbc_send(pm, vbuf) == 0 && g4media_rd32(pm + 0x08u) == 0x60u);

        g4media_wr16(pm + 0x02u, 1u);
        g4media_wr32(pm + 0x08u, 0x40u);
        TEST_ASSERT(g4media_translate_avbbc_send(pm, vbuf) == 0 && g4media_rd32(pm + 0x08u) == 0x40u);
    }
    printf("[PASS 22] DMM 透传保护、Codec 纯映射表与 AvbbcApi BgmOpen/BgmStart 翻译校验通过\n");

    /* 23. Priority #1: avsystemsound 五代无前缀音效路径 -> 四代 Dslr_Emnt_*.bin 映射与兜底测试 */
    {
        static const struct {
            const char *in_path;
            int         expect_rc;
            const char *expect_c1;
            const char *expect_c2;
        } beep_cases[] = {
            { "/usr/share/avsystemsound/Shutter_Ka.bin",        1, "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Ka.bin",        "" },
            { "/usr/share/avsystemsound/Shutter_Sha.bin",       1, "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Sha.bin",       "" },
            { "/usr/share/avsystemsound/10FPS_Kasha.bin",       1, "/usr/share/avsystemsound/Dslr_Emnt_10FPS_Kasha.bin",       "" },
            { "/usr/share/avsystemsound/20fps_KaSha.bin",       1, "/usr/share/avsystemsound/Dslr_Emnt_20fps_KaSha.bin",       "/usr/share/avsystemsound/Dslr_Emnt_10FPS_Kasha.bin" },
            { "/usr/share/avsystemsound/Shutter_BOF_KaSha.bin", 1, "/usr/share/avsystemsound/Dslr_Emnt_Shutter_BOF_KaSha.bin", "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Ka.bin" },
            { "/usr/share/avsystemsound/FocusLock.bin",         1, "/usr/share/avsystemsound/Dslr_Emnt_FocusLock.bin",         "" },
            { "/usr/share/avsystemsound/Rec_Start.bin",         1, "/usr/share/avsystemsound/Dslr_Emnt_Rec_Start.bin",         "" },
            { "/usr/share/avsystemsound/Rec_Stop.bin",          1, "/usr/share/avsystemsound/Dslr_Emnt_Rec_Stop.bin",          "" },
            { "/usr/share/avsystemsound/SelfTimer.bin",         1, "/usr/share/avsystemsound/Dslr_Emnt_SelfTimer.bin",         "/usr/share/avsystemsound/Dslr_Emnt_SelfTimer_RemoteRelease.bin" },
            { "/usr/share/avsystemsound/SelfTimer_2sec.bin",    1, "/usr/share/avsystemsound/Dslr_Emnt_SelfTimer_2sec.bin",    "" },
            { "/usr/share/avsystemsound/Dsc_Startup.bin",       1, "/usr/share/avsystemsound/Dslr_Emnt_Dsc_Startup.bin",       "/usr/share/avsystemsound/Dslr_Emnt_T_On.bin" },
            { "/usr/share/avsystemsound/Dsc_Shutdown.bin",      1, "/usr/share/avsystemsound/Dslr_Emnt_Dsc_Shutdown.bin",      "/usr/share/avsystemsound/Dslr_Emnt_T_Off.bin" },
            { "/usr/share/avsystemsound/Dslr_Emnt_Shutter_Ka.bin", 0, "", "" },
            { "/usr/share/avsystemsound/",                      0, "", "" },
            { "/etc/passwd",                                    0, "", "" },
            { NULL,                                             0, "", "" },
        };
        for (size_t i = 0; i < sizeof(beep_cases) / sizeof(beep_cases[0]); i++) {
            char c1[160], c2[160];
            int rc = g4media_resolve_beep_sound_path(beep_cases[i].in_path, c1, sizeof(c1), c2, sizeof(c2));
            TEST_ASSERT(rc == beep_cases[i].expect_rc);
            TEST_ASSERT(strcmp(c1, beep_cases[i].expect_c1) == 0);
            TEST_ASSERT(strcmp(c2, beep_cases[i].expect_c2) == 0);
        }
    }
    printf("[PASS 23] Priority #1 avsystemsound 12 条五代音效路径映射与兜底校验通过\n");

    /* 24. 无镜头释放快门 BKID 0x02cf02df 虚拟默认 ENABLE(0) 与用户 KV 持久化覆写校验 */
    test_backup_release_wo_lens_default_and_user_override();
    printf("[PASS 24] BKID 0x02cf02df 虚拟默认 ENABLE(0) 与用户 KV 覆盖校验通过\n");

    /* 25. Backup KV 脏标记落盘、堆/内联切换、参数边界与 CRC32 抗篡改校验 */
    test_backup_kv_dirty_heap_and_corruption();
    printf("[PASS 25] Backup KV 脏标记落盘、堆/内联切换与 CRC32 篡改防护通过\n");

    /* 26. AVBBC 空指针/幂等边界与 DMM 0x660 满槽/复释/复用边界校验 */
    test_avbbc_and_dmm_boundaries();
    printf("[PASS 26] AVBBC 翻译边界与 DMM 0x660 满槽/复释/复用保护通过\n");

    /* 27. WBI 电源符号同哈希映射表与关机/唤醒状态机校验 */
    test_wbi_power_sym_and_poweroff_fsm();
    printf("[PASS 27] WBI g5_map_ob5_power_sym 映射与关机状态机逻辑通过\n");

    /* 28. AVBBC 0x00c70047 回执回调接管与四代->五代转发校验 */
    test_avbbc_reply_cb_bridge();
    printf("[PASS 28] AVBBC 0x00c70047 回调劫持屏蔽与五代转发逻辑通过\n");

    /* 29. AVBBC 0x210 全包 dump 边界与 ADF 0x0123 / 峰值阈值表自动补全校验 */
    test_avbbc_210_dump_and_adf_peak_tbl();
    printf("[PASS 29] AVBBC 0x210 全包 dump 与 ADF 0x0123 峰值阈值表校验通过\n");

    /* 30. F8-A: astra.ini 热配置解析、SD 卡同步与自动日志导出校验 */
    test_astra_ini_config_and_sd_sync();
    printf("[PASS 30] astra.ini 热配置解析、SD 卡双向同步与自动日志导出通过\n");

    /* 31. I5: USB ConflictLock 轮询等待释放/超时兜底 与 GetPhyKeyStatusCache 内存缓存命中 */
    test_usb_conflict_wait_and_key_cache();
    printf("[PASS 31] USB ConflictLock 轮询等待与 GetPhyKeyStatusCache 缓存命中校验通过\n");

    /* 32. I3: Backup KV 500ms 异步合并防抖落盘与 pending_save 目标段范围校验 */
    test_backup_async_debounce_and_pending_range();
    printf("[PASS 32] Backup KV 异步防抖落盘与 pending_save 指针区间保护通过\n");

    /* 33. I6: Fsys_Unmount 与热拔卡清理介质设备缓存及互斥锁按值拷贝 */
    test_media_cache_unmount_and_eject_clear();
    printf("[PASS 33] Fsys_Unmount / 热拔卡设备缓存清理与热换卡校验通过\n");

    /* 34. A1 + L7 + L8: 单页 W^X 跳板池、Thumb-2 边界/PC 相对预检与 dl_iterate_phdr 模块基址解析 */
    test_core_hook_arena_and_thumb_validator();
    printf("[PASS 34] 单页 W^X Arena、Thumb-2 预检与 dl_iterate_phdr 模块解析通过\n");

    /* 35. L4: 五代 0x0054e9d9 内部事件总线 24B 包格式与关机脉冲代码统一 */
    test_unified_g5_internal_event_bus();
    printf("[PASS 35] 五代内部事件总线 {ev,0,1,0} 包格式与 0x020f0004/0005 统一通过\n");

    /* 36. F3: DISP 直方图门禁 BKID 0x02cf0cb0 默认 VALID(0) 与用户 KV 覆写校验 */
    test_backup_disp_histogram_default_and_user_override();
    printf("[PASS 36] DISP 实时直方图 BKID 0x02cf0cb0 默认 VALID(0) 与开关覆写通过\n");

    /* 37. A3: CamUserIf 0x4074/0x4049/0x1006/0x2040/0x204e 跨代改写器与幂等/边界校验 */
    test_camuserif_ipc_rewriters();
    printf("[PASS 37] CamUserIf 五大跨代 IPC 包改写器单元测试全部通过\n");

    /* 38. F5 + I4-C: ZV-E10 顶部 Still/Movie/S&Q 模式键、W/T 变焦杆与 0x416f 虚化对齐 */
    test_vlog_hw_key_mapping_and_defocus_416f();
    printf("[PASS 38] ZV-E10 Vlog 实体模式键/W-T变焦/0x416f 一键虚化校验通过\n");

    /* 39. I1: 侧翻屏 180° 自拍 OSD XOR 自适应旋转、霍尔姿态与触控方向联动 */
    test_selfie_osd_xor_and_posture_sync();
    printf("[PASS 39] 侧翻屏 180° 自拍 OSD XOR 旋转与霍尔姿态联动校验通过\n");

    /* 40. F1: E 卡口物理快门 (PRM 0x0bd) / 镜头卡口 (PRM 0x235) 解锁与镜头补偿 0x40a1..a3 */
    test_emount_unlock_and_lens_comp_4074();
    printf("[PASS 40] E 卡口实体快门/镜头卡口白名单解锁与光学补偿 0x40a1..a3 校验通过\n");

    /* 41. I8: model_future 超时预算可配与 mpr::* 锁持有者关联追踪 */
    test_mpr_inflight_lock_tracker();
    printf("[PASS 41] model_future 超时可配与 mpr::* 在途持锁者追踪校验通过\n");

    /* 42. F2: Fsys_FormatV2 机内格式化护栏与 mpr Delete/Protect/Rotate/Rating/Repair/flushDB 桥接 */
    test_fsys_format_v2_and_mpr_media_mgmt();
    printf("[PASS 42] Fsys_FormatV2 安全护栏与 mpr 媒体管理全闭环校验通过\n");

    /* 43. F4: Creative Look (FL/VV2/IN/SH) -> 0x4066 54B 硬件 PP 合成与 SD 卡自定义胶片配方 */
    test_creative_look_pp_synthesis_and_sd_recipes();
    printf("[PASS 43] Creative Look 0x4066 54B 硬件 PP 合成与原生 PP 让路校验通过\n");

    /* 44. F7: 防闪烁 0x4116 覆写、NID 0x1006 连拍峰值水位与 24 键 CustomKey 防抖压测 */
    test_f7_anti_flicker_burst_and_custom_key_kv();
    printf("[PASS 44] 防闪烁 0x4116、NID 0x1006 连拍水位与 CustomKey KV 合并压测通过\n");

    /* 45. F6: USB UVC/UAC Streaming、Micro-HDMI 状态同步、Clean HDMI 与 IEM 弹窗抑制 */
    test_f6_uvc_streaming_hdmi_and_iem_suppression();
    printf("[PASS 45] F6 UVC Streaming / HDMI 热插拔 / Clean HDMI 与 IEM 抑制校验通过\n");

    /* 46. A4: 触控冷/热唤醒去重门控与合入 bridge_input 的 100 帧健康复位门禁 */
    test_a4_input_sched_and_touch_wake_lifecycle();
    printf("[PASS 46] A4 触控唤醒去重门控与 drawFramebuffer 100 帧健康复位门禁通过\n");

    /* 47. 连拍 Hi 崩溃修复 (PID 0x401b 0x21->0x01) 与可选 Hi+ (11fps, cont_hi_plus) 升级校验 */
    test_cont_shooting_401b_and_hi_plus_fix();
    printf("[PASS 47] 连拍 PID 0x401b 0x21->0x01 修复与可选 Hi+ 11fps 升级校验通过\n");

    /* 48. 五代 MPR Backup 子系统 0x02f9 隔离默认与录像诊断 GOT/vtable 钩子校验 */
    test_backup_mpr_subsys_02f9_and_rec_diag_hooks();
    printf("[PASS 48] 五代 MPR Backup 子系统 0x02f9 隔离与录像诊断钩子校验通过\n");

    /* 49. 音频编码信息环形表 0x18B->0x40B 步长适配与 Fsys_Combine -> pf2_combine 桥接校验 */
    test_audio_info_stride_adapter_and_fsys_combine();
    printf("[PASS 49] AudioInfo 0x18->0x40 步长适配与 Fsys_Combine -> pf2_combine 校验通过\n");

    /* 50. AudioInfo WP TOCTOU 竞态免疫、Fsys_Lock(fd) ABI 修复、ShotMark 钩子与 Cokee MyMenu 第 1 页校验 */
    test_audio_toctou_shotmark_lock_and_cokee_menu();
    printf("[PASS 50] AudioInfo WP 快照免疫、Fsys_Lock(fd) 与 Cokee MyMenu 阶段 1 校验通过\n");

    /* 51. 首次无 g5_backup.kv 开机放行五代向导 (OOBE) 策略与启动态锁定校验 */
    test_oobe_on_fresh_kv_policy_and_boot_store_presence();
    printf("[PASS 51] 无 g5_backup.kv 首次开机放行 OOBE 向导策略与 oobe_on_fresh_kv 配置校验通过\n");

    test_oobe_02cf0b92_date_time_status();
    printf("[PASS 52] OOBE 0x02cf0b92 新建 KV 虚拟默认值与落盘切换校验通过\n");

    test_creative_look_all_looks_sliders_and_live_pp();
    printf("[PASS 53] 五代创意外观 8 滤镜、8 滑块与实时 0x4066 合成校验通过\n");

    test_cokee_menu_stage2_and_creators_net();
    printf("[PASS 54] Cokee 菜单阶段 2 E-mount 快门解锁与 Creators App MAC/BSSID 桥接校验通过\n");

    test_ntsc_pal_selector_dst_virtual_default();
    printf("[PASS 55] NTSC/PAL 选择器 0x02cf0004 默认放行与 0x010704fd 四代透传校验通过\n");

    test_creative_look_liro_engine();
    printf("[PASS 56] BIONZ X 4 管线 LIRO ISP 色彩引擎 / SD ZVLOOK01 v2 覆写与 PP 让路校验通过\n");

    test_cokee_menu_stage3_cloning();
    printf("[PASS 57] Cokee 菜单阶段 3 描述项克隆、哨兵文本拦截、LIRO/Hi+ 回调与 INI 持久化通过\n");

    test_usb_ptp_model_spoof_zv1m2();
    printf("[PASS 58] Creators' App USB PTP/MTP 机型伪装开关 (usb_spoof_zv1m2 -> ZV-1M2) 与 6 处 GOT 校验通过\n");

    test_ble_adv_spoof_u0();
    printf("[PASS 59] Creators' App BLE 0x012D 广播伪装开关 (ble_spoof_u0 -> U0 + 0xC0) 校验通过\n");

    test_creative_look_fl2_fl3_expansion();
    printf("[PASS 60] FL2/FL3 创意外观扩展 (0x02b464c4 + LIRO 12槽 + g4menu + Custom Look 5/6 默认) 校验通过\n");

    test_dual_dial_iso32000_and_rx_probe();
    printf("[PASS 61] 双拨轮 (FM 0x0054e194=2 + WHEEL1/2) / ISO 32000 (0x01f4b4bc + flag=1) / 2014 探针通过\n");

    test_phase01_port_fixes_and_enhancements();
    printf("[PASS 62] Phase 0/1 移植修复 (0x4099/0x4074[0xd4]/0x401b/0x412e/MAC/mcmn/AVBBC/SDF/UI60/LIRO+YAP) 全部通过\n");

    test_phase2_port_fixes_and_enhancements();
    printf("[PASS 63] Phase 2 移植特性 (双编码器/我的转盘/0x0164最小快门/5GHz NVRAM/ODL+BLE/休眠防盲拍+重力双写) 全部通过\n");

    test_phase3_extras_and_lcd_cal();
    printf("[PASS 64] Phase 3 扩展特性 (LCD VPH 校色/34国语言/真实电量%%/20fps音效/SD逃生开关) 全部通过\n");

    /* 65. 菜单解灰极性 (is_inhibited: 1->0) / 描述项回调 / 五表硬件判定 / 转盘标题映射 */
    {
        uint8_t fake_inh[0x7440u];
        memset(fake_inh, 0, sizeof(fake_inh));
        fake_inh[0x7400u + 0u] = 1u;
        fake_inh[0x7400u + 1u] = 0u;
        fake_inh[0x7400u + 2u] = 2u;
        fake_inh[0x7400u + 3u] = 5u; /* 越界槽位 */
        uint8_t prev = 0xffu;
        TEST_ASSERT(g4menu_unlock_vis_entry((uintptr_t)fake_inh, 0x7400u, 2, &prev) == 1);
        TEST_ASSERT(prev == 1u && fake_inh[0x7400u] == 0u && fake_inh[0x7401u] == 0u && fake_inh[0x7402u] == 0u);
        TEST_ASSERT(fake_inh[0x7403u] == 5u);
        TEST_ASSERT(g4menu_unlock_vis_entry((uintptr_t)fake_inh, 0x7400u, 2, &prev) == 0);
        TEST_ASSERT(prev == 0u);

        uint8_t desc[0x78u];
        uint8_t opts[2u * 0x70u];
        memset(desc, 0, sizeof(desc));
        memset(opts, 0, sizeof(opts));
        *(uint32_t *)(desc + 0x4cu) = 0x9999u;
        *(uint32_t *)(desc + 0x68u) = 0x8888u;
        *(uint32_t *)(desc + 0x6cu) = 0u;
        *(uint32_t *)(opts + 0u * 0x70u + 0x04u) = 0x02001111u;
        *(uint32_t *)(opts + 0u * 0x70u + 0x38u) = 0x7777u;
        *(uint32_t *)(opts + 0u * 0x70u + 0x5cu) = 0x6666u;
        *(uint32_t *)(opts + 0u * 0x70u + 0x60u) = 0x5555u;
        *(uint32_t *)(opts + 1u * 0x70u + 0x04u) = G4MENU_DASH_RES_ID; /* 分隔线 */
        *(uint32_t *)(opts + 1u * 0x70u + 0x5cu) = 0x4444u;
        int par_p = 0, opt_p = 0;
        TEST_ASSERT(g4menu_patch_desc_and_opts_inhibit(desc, opts, 2u, 0x1111u, 0x3333u, 1, 0, &par_p, &opt_p) > 0);
        TEST_ASSERT(par_p == 1 && opt_p == 2);
        TEST_ASSERT(desc[0x2bu] == 1u && desc[0x34u] == 1u && desc[0x2du] == 1u);
        TEST_ASSERT(*(uint32_t *)(desc + 0x4cu) == 0x1111u && *(uint32_t *)(desc + 0x68u) == 0x3333u);
        TEST_ASSERT(*(uint32_t *)(desc + 0x6cu) == 0u);
        TEST_ASSERT(opts[0x1bu] == 1u && opts[0x24u] == 1u);
        TEST_ASSERT(*(uint32_t *)(opts + 0x38u) == 0x1111u && *(uint32_t *)(opts + 0x5cu) == 0x3333u && *(uint32_t *)(opts + 0x60u) == 0x3333u);
        TEST_ASSERT(*(uint32_t *)(opts + 1u * 0x70u + 0x5cu) == 0x4444u);

        static const uint32_t k_en_ids[] = { 0x010du, 0x010eu, 0x010fu, 0x0110u, 0x0114u, 0x0115u, 0x0118u };
        for (size_t i = 0u; i < sizeof(k_en_ids) / sizeof(k_en_ids[0]); i++) {
            TEST_ASSERT(g4menu_hw_target_vis(0u, k_en_ids[i]) == 1);
        }
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x010cu) == 0);
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x016eu) == 0);
        TEST_ASSERT(g4menu_hw_target_vis(0x0236u, 0x016eu) == 0);
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x03b6u) == 0 && g4menu_hw_target_vis(0u, 0x03b7u) == 0);
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x03b2u) == 1);
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x02bcu) == 0 && g4menu_hw_target_vis(0u, 0x02ddu) == 0);
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x0399u) == 0 && g4menu_hw_target_vis(0u, 0x03bau) == 0);
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x0116u) == -1 && g4menu_hw_target_vis(0u, 0x0123u) == -1);
        TEST_ASSERT(g4menu_hw_target_vis(0x0236u, 0x010fu) == -1);

        for (uint32_t sid = 0x02ff2000u; sid < 0x02ff200au; sid++) {
            const char *s = g4menu_lookup_custom_str(sid);
            TEST_ASSERT(s != NULL && s[0] != '\0');
        }
    }
    printf("[PASS 65] 菜单解灰极性 (is_inhibited 1->0) / 描述项回调 / 五表硬件解锁 / 转盘标题映射通过\n");

    /* 66. 六项真机问题回归: 1500B AP 持久化无截断 / BLE U0+ZV-1M2 覆写 / 0x016a8471 补齐 / Cokee 供体分发 */
    {
        /* (a) 手动设置接入点 1500B (0x5dc) 经 g4wls_hook_wlib_backup_write -> 直通原厂 libbackup.so 无截断; 5GHz 虚拟键仍留在 RAM */
        g4wls_reset_state_for_test();
        memset(s_t66_ap_store, 0, sizeof(s_t66_ap_store));
        s_t66_ap_cnt = 0u;
        s_t66_wr_calls = 0;
        s_t66_last_wr_id = 0u;
        s_t66_last_wr_sub = 0u;
        g4wls_orig_bk_get_ds = t66_mock_ds_1500;
        g4wls_orig_bk_write  = t66_mock_bk_write_store;
        g4wls_orig_bk_read   = t66_mock_bk_read_store;
        uint8_t ap_wr[1500];
        uint8_t ap_rd[1500];
        for (size_t i = 0u; i < sizeof(ap_wr); i++) {
            ap_wr[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
        }
        memset(ap_rd, 0, sizeof(ap_rd));
        uint8_t ap_cnt_wr = 3u, ap_cnt_rd = 0u;
        TEST_ASSERT(g4wls_hook_wlib_backup_write(0x013eu, 0x013e005du, ap_wr) == 1500);
        TEST_ASSERT(s_t66_wr_calls == 1 && s_t66_last_wr_sub == 0x013eu && s_t66_last_wr_id == 0x013e005du);
        TEST_ASSERT(g4wls_hook_wlib_backup_write(0x013eu, 0x013e005cu, &ap_cnt_wr) == 1);
        TEST_ASSERT(s_t66_wr_calls == 2 && s_t66_last_wr_id == 0x013e005cu);
        int rd_n = g4wls_hook_wlib_backup_read(0x013e005du, ap_rd);
        TEST_ASSERT(rd_n == 1500);
        TEST_ASSERT(memcmp(ap_wr, ap_rd, 1500u) == 0);
        TEST_ASSERT(g4wls_hook_wlib_backup_read(0x013e005cu, &ap_cnt_rd) == 1 && ap_cnt_rd == 3u);
        uint8_t band_wr[2] = { 2u, 149u };
        uint8_t nvram_wr = 5u;
        TEST_ASSERT(g4wls_hook_wlib_backup_write(0x013eu, 0x013e0061u, band_wr) == 2);
        TEST_ASSERT(g4wls_hook_wlib_backup_write(0x00a5u, 0x00a5000bu, &nvram_wr) == 1);
        TEST_ASSERT(s_t66_wr_calls == 2); /* 虚拟频段与保护 NVRAM 绝不穿透写回原厂 Backup */
        g4wls_orig_bk_read   = NULL;
        g4wls_orig_bk_write  = NULL;
        g4wls_orig_bk_get_ds = NULL;

        /* (b) 回归守卫: 严禁覆写 0x013e0012/13 或 0x003e0005 (防破坏 libNetService ABCEHLQXR / 16B 长度校验与 libNetCommon) */
        uint8_t mbuf[16];
        memset(mbuf, 0, sizeof(mbuf));
        g4wls_set_ble_spoof_u0(1);
        g4usb_set_usb_spoof_zv1m2(1);
        TEST_ASSERT(g4wls_lookup_nvram_override_ex(0x013e0012u, mbuf, 1u, 1) == 0);
        TEST_ASSERT(g4wls_lookup_nvram_override_ex(0x013e0013u, mbuf, 1u, 1) == 0);
        TEST_ASSERT(g4wls_lookup_nvram_override_ex(0x003e0005u, mbuf, sizeof(mbuf), 1) == 0);

        /* (c) 0x016a8471 转发补齐 msg[-1] = 0x01690472 */
        uint32_t rem_msg[8];
        memset(rem_msg, 0, sizeof(rem_msg));
        TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x016a8471u, &rem_msg[1], NULL) == -1);
        TEST_ASSERT(rem_msg[0] == 0x01690472u);

        /* (c2) 0x02d9 ODL 虚拟化 + 0x02bb6244 异步等待 5s 超时防死锁 + 截断旧 KV 防护 */
        TEST_ASSERT(g4wls_is_missing_odl_prg(0x02d9u) == 1);
        uintptr_t old_wls_base = g4wls_app_base;
        g4wls_reset_state_for_test();
        g4wls_app_base = 0x10000000u;
        TEST_ASSERT(g4wls_adjust_async_rcv_tmo(0x10000000u + 0x02bb625eu, 0x013e8401u, -1) == 5000);
        TEST_ASSERT(g4wls_adjust_async_rcv_tmo(0x10000000u + 0x02bb625eu, 0x013e8401u, 100) == 100);
        TEST_ASSERT(g4wls_adjust_async_rcv_tmo(0x10000000u + 0x00100000u, 0x013e8401u, -1) == -1);
        g4wls_set_thread_wait_caller(0x10000000u + 0x02b95eb4u);
        TEST_ASSERT(g4wls_adjust_async_rcv_tmo(0x10000000u + 0x02bb625eu, 0x01480453u, -1) == -1);
        g4wls_set_thread_wait_caller(0u);
        TEST_ASSERT(g4wls_adjust_async_rcv_tmo(0x10000000u + 0x02bb625eu, 0x01480453u, -1) == 5000);
        uint32_t mwf_msg[2] = { 0x830002u, 0u };
        g4wls_record_thread_ipc(0x008f013au, mwf_msg);
        TEST_ASSERT(g4wls_adjust_async_rcv_tmo(0x10000000u + 0x02bb625eu, 0x01480453u, -1) == -1);
        uint32_t tmo_msg[2] = { 0x1000u, 0u };
        g4wls_record_thread_ipc(0x013e8401u, tmo_msg);
        g4wls_on_async_rcv_tmo(0x10000000u + 0x0054f49au, 0x005503e0u, 10, -1022);
        TEST_ASSERT(__atomic_load_n(&g4wls_async_tmo_cnt, __ATOMIC_ACQUIRE) == 0u);
        g4wls_on_async_rcv_tmo(0x10000000u + 0x02bb625eu, 0x013e8401u, 5000, -1);
        TEST_ASSERT(__atomic_load_n(&g4wls_async_tmo_cnt, __ATOMIC_ACQUIRE) == 1u);
        uint32_t ns25[4] = { 0x25u, 0x2a3ef948u, 1u, 0u };
        TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns25, NULL) == 0);
        TEST_ASSERT(ns25[1] == 0u);
        uint32_t ns24[4] = { 0x24u, 0xdeadbeefu, 0u, 0u };
        TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns24, mock_p2_ns_ble_sync) == -1);
        TEST_ASSERT(ns24[1] == 0u);
        ns24[1] = 0xdeadbeefu;
        TEST_ASSERT(g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns24, mock_ns24_ok) == 0);
        TEST_ASSERT(ns24[1] == 0u);
        TEST_ASSERT(g4wls_should_bypass_ble_01a00581(0x00010006u, 3u) == 1);
        TEST_ASSERT(g4wls_is_g4_netservice_sync_cmd(0x21u) == 1);
        TEST_ASSERT(g4wls_is_g4_netservice_sync_cmd(0x800u) == 1);
        TEST_ASSERT(g4wls_is_g4_netservice_sync_cmd(0x20u) == 0);
        TEST_ASSERT(g4wls_is_g4_netservice_sync_cmd(0x25u) == 0);
        uint32_t ns20[4] = { 0x20u, 0xdeadbeefu, 0u, 0u };
        (void)g4wls_handle_osal_snd_sync_msg_with_orig(0x013e8402u, ns20, mock_p2_ns_ble_sync);
        TEST_ASSERT(ns20[1] == 0u);
        g4wls_app_base = old_wls_base;

        uint8_t short_ap[128];
        uint8_t full_ap[1500];
        memset(short_ap, 0x33, sizeof(short_ap));
        memset(full_ap, 0, sizeof(full_ap));
        TEST_ASSERT(g4backup_wls_kv_put(0x013e0002u, short_ap, (uint16_t)sizeof(short_ap)) == 0);
        g4wls_orig_bk_get_ds = t66_mock_ds_1500;
        g4wls_orig_bk_read = t66_mock_bk_read_1500;
        TEST_ASSERT(g4wls_hook_wlib_backup_read(0x013e0002u, full_ap) == 1500);
        TEST_ASSERT(full_ap[0] == 0xA5u && full_ap[1499] == 0xA5u);
        g4wls_orig_bk_read = NULL;
        g4wls_orig_bk_get_ds = NULL;
        g4wls_reset_state_for_test();

        /* (d) Cokee Tab[0] 供体文案与 cid 分发 */
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff0001u), "Cokee") == 0);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0010u) != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0102u) != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0143u) != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0184u) != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff01c1u) != NULL);
        g4menu_cokee_ops_t old_ops = g4menu_cokee_ops;
        g4menu_cokee_ops_t ck_ops;
        memset(&ck_ops, 0, sizeof(ck_ops));
        ck_ops.set_yap_grain = t66_set_grain;
        ck_ops.set_lcd_cal_preset = t66_set_cal;
        ck_ops.set_lcd_cal_temp_idx = t66_set_tmp;
        ck_ops.reset_all_defaults = t66_reset_all;
        s_t66_grain = -1; s_t66_cal = -1; s_t66_tmp = -1; s_t66_rst = 0;
        g4menu_set_cokee_ops(&ck_ops);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x0119u + 3u) == 1 && s_t66_grain == 3);
        g4astra_safe_mode = 1;
        g4menu_cokee_on_cfm(0x0119u + 1u);
        g4menu_hook_cfm_child(0x0119u + 2u);
        TEST_ASSERT(s_t66_grain == 3);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x0999u) == 0);
        g4astra_safe_mode = 0;
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x01ebu + 2u) == 1 && s_t66_cal == 2);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x02deu + 5u) == 1 && s_t66_tmp == 5);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x01f1u + 1u) == 1 && s_t66_rst == 1);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x0999u) == 0);
        g4menu_set_cokee_ops(&old_ops);
    }
    printf("[PASS 66] 1500B AP 持久化 / BLE U0+ZV-1M2 / 0x016a8471 补齐 / Cokee 供体分发全部通过\n");

    /* 67. 回归单测: 电量 0% 回退 / panel_out mode=0 不吞 S2 / ISO 32000 thunk+掩码 / FL2/FL3 Box5/6 */
    {
        /* (a) 电量百分比: 拒绝无效 0, 有有效 upm_pct 则显示, 无则回退电量格模式 */
        uint8_t msg[0x24];
        int32_t out_p = -1;
        memset(msg, 0, sizeof(msg));
        *(uint16_t *)(msg + 0x10u) = 0u;
        *(int16_t  *)(msg + 0x12u) = 0;
        *(int8_t   *)(msg + 0x1cu) = 3;
        *(int8_t   *)(msg + 0x1eu) = 1;
        TEST_ASSERT(g4batt_extract_upm_pct(msg, &out_p) == 0);
        *(uint16_t *)(msg + 0x10u) = 65u;
        *(int16_t  *)(msg + 0x12u) = 2;
        TEST_ASSERT(g4batt_extract_upm_pct(msg, &out_p) == 1 && out_p == 65);
        *(uint16_t *)(msg + 0x10u) = 0u;
        *(int8_t   *)(msg + 0x1cu) = 0;
        TEST_ASSERT(g4batt_extract_upm_pct(msg, &out_p) == 1 && out_p == 0);

        uint8_t vm[0x50];
        memset(vm, 0, sizeof(vm));
        *(int32_t *)(vm + 0x28u) = 3;
        TEST_ASSERT(g4batt_apply_pct_to_vm(vm, 0, 78, 1) == 1);
        TEST_ASSERT(*(int32_t *)(vm + 0x34u) == 2 && *(int32_t *)(vm + 0x3cu) == 78 && vm[0x42u] == 1u);
        memset(vm, 0, sizeof(vm));
        *(int32_t *)(vm + 0x28u) = 3;
        *(int32_t *)(vm + 0x34u) = 2;
        *(int32_t *)(vm + 0x3cu) = 0;
        vm[0x42u] = 1u;
        TEST_ASSERT(g4batt_apply_pct_to_vm(vm, 0, -1, 1) == 0);
        TEST_ASSERT(*(int32_t *)(vm + 0x34u) == 0 && vm[0x42u] == 0u);

        /* (b) panel_out mode=0 (HDMI/外接) 不是休眠，绝不吞 S2 (0x00a7); mode=2 才是休眠 */
        g4pwr_reset_wake_orient_for_test();
        TEST_ASSERT(g4pwr_apply_panel_out_mode(0u, 0) == 0);
        TEST_ASSERT(g4pwr_is_sleeping() == 0);
        int32_t st = 1;
        uint32_t prev = 0u, ex = 0u, rep = 0u;
        int need_wake = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev, &ex, &rep, 0xbbu, 1000ULL, &need_wake) == 0);
        TEST_ASSERT(need_wake == 0);

        TEST_ASSERT(g4pwr_apply_panel_out_mode(2u, 0) == -1);
        TEST_ASSERT(g4pwr_is_sleeping() == 1);
        st = 1; prev = 0u; need_wake = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields(0x00a7u, &st, &prev, &ex, &rep, 0xbbu, 1100ULL, &need_wake) == 1);
        TEST_ASSERT(need_wake == 1);
        TEST_ASSERT(g4pwr_apply_panel_out_mode(0u, 0) == 1);
        TEST_ASSERT(g4pwr_is_sleeping() == 0);
        TEST_ASSERT(g4pwr_apply_panel_out_mode(2u, 0) == -1);
        TEST_ASSERT(g4pwr_apply_panel_out_mode(1u, 0) == 1);
        TEST_ASSERT(g4pwr_is_sleeping() == 0);

        /* (c) still_iso_range_max (0x01f4b3cc / 0x07460aa0) + ISO 选项表 slot2 解锁 */
        uintptr_t old_app = g4optics_saved_app_base;
        g4optics_saved_app_base = 0x40000000u;
        g4optics_set_unlock_emount(1);
        uint32_t iso_slot = G4OPTICS_ISO_ENUM_12800;
        uint32_t *res = g4optics_resolve_still_iso_max_slot(&iso_slot, 0x40000000u + 0x01248df8u);
        TEST_ASSERT(res == &g4optics_still_iso_max_shadow && *res == G4OPTICS_ISO_ENUM_32000);
        res = g4optics_resolve_still_iso_max_slot(&iso_slot, 0x40000000u + G4OPTICS_APPFW_STILL_ISO_MAX_WRITER_RET);
        TEST_ASSERT(res == &iso_slot);
        g4optics_saved_app_base = old_app;

        uint8_t iso_opts[4 * G4MENU_ISO_OPT_STRIDE];
        memset(iso_opts, 0, sizeof(iso_opts));
        /* opt[0]: slot0=1, slot2=0, val=0x1b -> unlock */
        iso_opts[0 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT0] = 1u;
        *(uint32_t *)(iso_opts + 0 * G4MENU_ISO_OPT_STRIDE + G4MENU_ISO_OPT_VAL_OFF) = 0x1bu;
        /* opt[1]: slot0=0, slot2=0, val=0x1e -> duplicate, skip */
        *(uint32_t *)(iso_opts + 1 * G4MENU_ISO_OPT_STRIDE + G4MENU_ISO_OPT_VAL_OFF) = 0x1eu;
        /* opt[2]: slot0=1, slot2=0, val=0x1e -> unlock */
        iso_opts[2 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT0] = 1u;
        *(uint32_t *)(iso_opts + 2 * G4MENU_ISO_OPT_STRIDE + G4MENU_ISO_OPT_VAL_OFF) = 0x1eu;
        /* opt[3]: slot0=1, slot2=0, val=0x1f -> > ISO 32000, skip */
        iso_opts[3 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT0] = 1u;
        *(uint32_t *)(iso_opts + 3 * G4MENU_ISO_OPT_STRIDE + G4MENU_ISO_OPT_VAL_OFF) = 0x1fu;
        TEST_ASSERT(g4menu_patch_iso_opt_table_slot2(iso_opts, 4u, G4MENU_ISO_MAX_ENUM_UNLOCK, 0) == 2);
        TEST_ASSERT(iso_opts[0 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(iso_opts[1 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);
        TEST_ASSERT(iso_opts[2 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(iso_opts[3 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);

        /* (d) FL2 / FL3 Box5/Box6 wire 映射与旧 KV=0 自动升级 */
        uint8_t wire = 0xffu;
        TEST_ASSERT(g4isp_resolve_fl23_color_mode_wire(0x0eu, 0u, &wire) == 1 && wire == G4ISP_G5_WIRE_FL2);
        TEST_ASSERT(g4isp_resolve_fl23_color_mode_wire(0x0fu, 0u, &wire) == 1 && wire == G4ISP_G5_WIRE_FL3);
        TEST_ASSERT(g4isp_resolve_fl23_color_mode_wire(0x0eu, 10u, &wire) == 1 && wire == G4ISP_G5_WIRE_FL2);
        TEST_ASSERT(g4isp_resolve_fl23_color_mode_wire(0x0eu, 2u, &wire) == 0);
        TEST_ASSERT(g4isp_resolve_fl23_color_mode_wire(0x10u, 0u, &wire) == 0);

        int old_ck = g4backup_enable_cokee_mymenu_default;
        g4backup_enable_cokee_mymenu_default = 1;
        uint8_t b = 0u;
        TEST_ASSERT(g4backup_upgrade_legacy_fl23_zero_byte(G4BACKUP_BKID_CREATIVE_LOOK_OPT_14, &b) == 1 &&
                    b == G4BACKUP_CREATIVE_LOOK_VAL_FL2);
        b = 0u;
        TEST_ASSERT(g4backup_upgrade_legacy_fl23_zero_byte(G4BACKUP_BKID_CREATIVE_LOOK_OPT_15, &b) == 1 &&
                    b == G4BACKUP_CREATIVE_LOOK_VAL_FL3);
        b = 2u;
        TEST_ASSERT(g4backup_upgrade_legacy_fl23_zero_byte(G4BACKUP_BKID_CREATIVE_LOOK_OPT_14, &b) == 0 && b == 2u);
        g4backup_enable_cokee_mymenu_default = old_ck;
    }
    printf("[PASS 67] 电量 0%% 回退 / panel_out mode=0 / ISO 32000 thunk+掩码 / FL2/FL3 回归通过\n");

    /* 68. 多滤镜包流式扫描 (Dino ZVLOOK01 v2 + Nolan ZPLOOK01 v1 2604B 自动分页) 与 10+2 槽位映射 + Cokee 菜单切换 */
    {
        const char *sd_root  = "/tmp/test_liro_packs_68";
        const char *dir_luts = "/tmp/test_liro_packs_68/ASTRA/luts";
        const char *dir_zvc  = "/tmp/test_liro_packs_68/ZVC";
        (void)mkdir(sd_root, 0755);
        (void)mkdir("/tmp/test_liro_packs_68/ASTRA", 0755);
        (void)mkdir(dir_luts, 0755);
        (void)mkdir(dir_zvc, 0755);

        /* (a) 构造 Dino ZVLOOK01 v2 3 款胶片包 */
        const char *dino_path = "/tmp/test_liro_packs_68/ZVC/05-film-test.bin";
        size_t dino_sz = G4LIRO_ZVLOOK_HDR_SIZE + 3u * G4LIRO_ZVLOOK_ENTRY_V2 + 4u;
        uint8_t *dino_buf = (uint8_t *)calloc(1u, dino_sz);
        TEST_ASSERT(dino_buf != NULL);
        memcpy(dino_buf, "ZVLOOK01", 8u);
        g4media_wr32(dino_buf + 8u, 2u);
        g4media_wr32(dino_buf + 12u, 3u);
        g4media_wr32(dino_buf + 16u, G4LIRO_ZVLOOK_ENTRY_V2);
        const char *dino_ids[3] = { "film-classic-chrome", "film-portra-400", "film-leica-m11" };
        const char *dino_nms[3] = { "Fuji CC", "Kodak Portra 400", "Leica M11" };
        for (uint32_t i = 0u; i < 3u; i++) {
            uint8_t *e = dino_buf + G4LIRO_ZVLOOK_HDR_SIZE + i * G4LIRO_ZVLOOK_ENTRY_V2;
            (void)snprintf((char *)e, 32u, "%s", dino_ids[i]);
            (void)snprintf((char *)(e + 32u), 64u, "%s", dino_nms[i]);
            g4media_wr32(e + 100u, 1u);
            int16_t diag = (int16_t)(1024 + (int)i * 40);
            e[112u] = (uint8_t)(diag & 0xff); e[113u] = (uint8_t)((diag >> 8) & 0xff);
            e[120u] = (uint8_t)(diag & 0xff); e[121u] = (uint8_t)((diag >> 8) & 0xff);
            e[128u] = (uint8_t)(diag & 0xff); e[129u] = (uint8_t)((diag >> 8) & 0xff);
            for (uint32_t g = 0u; g < 96u; g++) {
                uint32_t y = (g * 1023u) / 95u;
                g4media_wr32(e + 148u + g * 4u, y);
            }
            uint32_t ecrc = g4liro_crc32(e, G4LIRO_ZVLOOK_ENTRY_V2 - 4u);
            g4media_wr32(e + G4LIRO_ZVLOOK_ENTRY_V2 - 4u, ecrc);
        }
        g4media_wr32(dino_buf + dino_sz - 4u, g4liro_crc32(dino_buf, dino_sz - 4u));
        TEST_ASSERT(g4astra_write_atomic_buf(dino_path, dino_buf, dino_sz) == 0);
        free(dino_buf);

        /* (b) 构造 Nolan ZPLOOK01 v1 (2604B 含条目 CRC) 28 款 -> 自动分页 26 + 2 */
        const char *zp_path = "/tmp/test_liro_packs_68/ASTRA/luts/01_mega.zplook";
        uint32_t zp_cnt = 28u;
        size_t zp_sz = G4LIRO_ZPLOOK_HDR_SIZE + (size_t)zp_cnt * G4LIRO_ZPLOOK_ENTRY_V1_CRC + 4u;
        uint8_t *zp_buf = (uint8_t *)calloc(1u, zp_sz);
        TEST_ASSERT(zp_buf != NULL);
        memcpy(zp_buf, "ZPLOOK01", 8u);
        g4media_wr32(zp_buf + 8u, 1u);
        g4media_wr32(zp_buf + 12u, zp_cnt);
        g4media_wr32(zp_buf + 16u, G4LIRO_ZPLOOK_ENTRY_V1_CRC);
        static const uint8_t k_exps[9] = { 2u, 2u, 3u, 4u, 4u, 4u, 4u, 3u, 3u };
        for (uint32_t i = 0u; i < zp_cnt; i++) {
            uint8_t *e = zp_buf + G4LIRO_ZPLOOK_HDR_SIZE + (size_t)i * G4LIRO_ZPLOOK_ENTRY_V1_CRC;
            (void)snprintf((char *)e, 32u, "zp-look-%02u", (unsigned)(i + 1u));
            (void)snprintf((char *)(e + 32u), 64u, "Film %02u", (unsigned)(i + 1u));
            g4media_wr32(e + 112u, 0x0fu);
            int16_t diag = (int16_t)(1000 + (int)i);
            e[120u] = (uint8_t)(diag & 0xff); e[121u] = (uint8_t)((diag >> 8) & 0xff);
            e[128u] = (uint8_t)(diag & 0xff); e[129u] = (uint8_t)((diag >> 8) & 0xff);
            e[136u] = (uint8_t)(diag & 0xff); e[137u] = (uint8_t)((diag >> 8) & 0xff);
            memcpy(e + 138u, e + 120u, 18u);
            e[188u] = 32u; e[189u] = 32u; e[190u] = 1u;
            memcpy(e + 2580u, k_exps, 9u);
            memcpy(e + 2589u, k_exps, 9u);
            g4media_wr32(e + 2600u, g4liro_crc32(e, 2600u));
        }
        g4media_wr32(zp_buf + zp_sz - 4u, g4liro_crc32(zp_buf, zp_sz - 4u));
        TEST_ASSERT(g4astra_write_atomic_buf(zp_path, zp_buf, zp_sz) == 0);
        free(zp_buf);

        /* (c) 扫描验证：grp0=原厂(12), grp1=01_mega(1/2)(26), grp2=01_mega(2/2)(2), grp3=05-film-test(3) */
        g4liro_packs_reset_for_test();
        TEST_ASSERT(g4liro_scan_sd_packs(sd_root) == 4);
        TEST_ASSERT(g4liro_pack_get_grp_cnt() == 4);
        TEST_ASSERT(g4liro_pack_get_look_cnt(0) == 12);
        TEST_ASSERT(g4liro_pack_get_look_cnt(1) == 26);
        TEST_ASSERT(g4liro_pack_get_look_cnt(2) == 2);
        TEST_ASSERT(g4liro_pack_get_look_cnt(3) == 3);
        TEST_ASSERT(strstr(g4liro_pack_get_grp_name(1), "(1/2)") != NULL);
        TEST_ASSERT(strstr(g4liro_pack_get_grp_name(2), "(2/2)") != NULL);
        TEST_ASSERT(strcmp(g4liro_pack_get_look_name(2, 1), "Film 28") == 0);
        TEST_ASSERT(strcmp(g4liro_pack_get_look_name(3, 1), "Kodak Portra 400") == 0);

        /* (d) 切到 Dino 包映射进 10+2 槽位、单款覆盖、回原厂恢复 */
        (void)g4liro_pack_set_group(3);
        TEST_ASSERT(g4liro_pack_get_cur_grp() == 3);
        TEST_ASSERT(g_g4liro_presets[0].photo_mat[0] == 1024);
        TEST_ASSERT(g_g4liro_presets[1].photo_mat[0] == 1064);
        TEST_ASSERT(g_g4liro_presets[2].photo_mat[0] == 1104);
        TEST_ASSERT(strcmp(g_g4liro_presets[1].name, "Kodak Portra 400") == 0);

        (void)g4liro_pack_set_look(2);
        TEST_ASSERT(g4liro_pack_get_cur_look() == 2);
        TEST_ASSERT(g_g4liro_custom_active == 1);
        TEST_ASSERT(g_g4liro_custom_preset.photo_mat[0] == 1064);
        (void)g4liro_pack_set_look(0);
        TEST_ASSERT(g_g4liro_custom_active == 0);

        /* (e) Cokee 菜单 0x0069 / 0x0201 字符串与分发验证 */
        g4menu_cokee_ops_t old_ops = g4menu_cokee_ops;
        g4menu_cokee_ops_t p_ops;
        memset(&p_ops, 0, sizeof(p_ops));
        p_ops.get_lut_grp_cnt   = g4extras_get_lut_grp_cnt;
        p_ops.get_lut_grp       = g4extras_get_lut_grp;
        p_ops.set_lut_grp       = g4extras_set_lut_grp;
        p_ops.get_lut_grp_name  = g4extras_get_lut_grp_name;
        p_ops.get_lut_look_cnt  = g4extras_get_lut_look_cnt;
        p_ops.get_lut_look      = g4extras_get_lut_look;
        p_ops.set_lut_look      = g4extras_set_lut_look;
        p_ops.get_lut_look_name = g4extras_get_lut_look_name;
        g4menu_set_cokee_ops(&p_ops);

        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0014u) != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0015u) != NULL);
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff0203u), "05-film-test") == 0);
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff1000u + (3u << 6u) + 0u), "跟随创意外观 (10+2槽)") == 0);
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff1000u + (3u << 6u) + 3u), "Leica M11") == 0);

        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x018fu + 2u) == 1 && g4liro_pack_get_cur_grp() == 2);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x0834u + 2u) == 1 && g4liro_pack_get_cur_look() == 2);
        TEST_ASSERT(g_g4liro_custom_active == 1 && g_g4liro_custom_preset.photo_mat[0] == 1027);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x018fu + 0u) == 1 && g4liro_pack_get_cur_grp() == 0);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x0834u + 0u) == 1 && g4liro_pack_get_cur_look() == 0);
        TEST_ASSERT(g_g4liro_custom_active == 0 && strcmp(g_g4liro_presets[0].name, "ST") == 0);

        g4menu_set_cokee_ops(&old_ops);
        g4liro_packs_reset_for_test();
        (void)unlink(dino_path);
        (void)unlink(zp_path);
        (void)rmdir(dir_luts);
        (void)rmdir("/tmp/test_liro_packs_68/ASTRA");
        (void)rmdir(dir_zvc);
        (void)rmdir(sd_root);
    }
    printf("[PASS 68] 多滤镜包流式扫描 (ZVLOOK01 v2 + ZPLOOK01 v1 自动分页) / 10+2 槽位映射 / Cokee 切换通过\n");

    /* 69. 双拨轮 dial_config=3 对齐 (顶转盘->WHEEL2, 机背拨轮->WHEEL3) / 同轴防抖 / 步进归一化 */
    {
        g4input_dial_debounce_t db;
        memset(&db, 0, sizeof(db));
        uint32_t ev1 = 0x143u, ev2 = 0x02050000u, ev3 = 0x02050004u;
        unsigned axis = 99u;
        int32_t ev1_step = 0;

        /* 顶转盘映射 -> WHEEL2 (0x02050002 CW / 0x02050003 CCW, axis=1) 并清理副槽 */
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x10000000u, -1, 1000ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050003u && ev2 == 0x143u && ev3 == 0x143u && axis == 1u && ev1_step == -1);

        ev1 = 0x143u; ev2 = 0x143u; ev3 = 0x143u; ev1_step = 0;
        /* 同族 <18ms 被抑制 */
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x10000001u, 1, 1010ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == -1);
        TEST_ASSERT(ev1 == 0x143u && ev2 == 0x143u && ev3 == 0x143u);

        /* 同族 >=18ms 放行 */
        ev1 = 0x143u; ev1_step = 0;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02d2u, 1, 1020ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050002u && axis == 1u && ev1_step == 1);

        /* 跨族 <45ms 被抑制 */
        ev1 = 0x143u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02e1u, 1, 1050ULL, &ev1, &ev2, &ev3, &axis, NULL) == -1);
        TEST_ASSERT(ev1 == 0x143u);

        /* 跨族 >=45ms 放行 */
        ev1 = 0x143u; ev1_step = 0;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02e1u, -1, 1065ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050003u && axis == 1u && ev1_step == -1);

        /* 不同轴 (机背拨轮 -> WHEEL3, axis=2) 不受顶转盘防抖阻塞 */
        ev1 = 0x143u; ev1_step = 0;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02e7u, 1, 1066ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050004u && axis == 2u && ev1_step == 1);

        /* 原生已识别码保留多格步进幅值 (-2) */
        ev1 = 0x02050005u; ev1_step = -2;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02e7u, -48, 1090ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050005u && axis == 2u && ev1_step == -2);

        ev1 = 0x143u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02d3u, -1, 1120ULL, &ev1, &ev2, &ev3, &axis, NULL) == -1);
        TEST_ASSERT(ev1 == 0x143u && axis == 2u);
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02d3u, -1, 1135ULL, &ev1, &ev2, &ev3, &axis, NULL) == 1);
        TEST_ASSERT(ev1 == 0x02050005u && axis == 2u);

        ev1 = 0x143u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x10000016u, -1, 1200ULL, &ev1, &ev2, &ev3, &axis, NULL) == 1);
        TEST_ASSERT(ev1 == 0x02050005u && axis == 2u);

        ev1 = 0x143u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02d4u, 1, 1260ULL, &ev1, &ev2, &ev3, &axis, NULL) == 1);
        TEST_ASSERT(ev1 == 0x02050004u && axis == 2u);

        ev1 = 0x143u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x10000003u, -1, 1300ULL, &ev1, &ev2, &ev3, &axis, NULL) == 1);
        TEST_ASSERT(ev1 == 0x02050005u && axis == 2u);

        ev1 = 0x143u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x10000004u, 1, 1340ULL, &ev1, &ev2, &ev3, &axis, NULL) == 1);
        TEST_ASSERT(ev1 == 0x02050004u && axis == 2u);

        /* 其余顶转盘码 0x10000011 / 0x02e9 / 0x10000017，orig==0x143 时自动填充步进方向 */
        ev1 = 0x143u; ev1_step = 0;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x10000011u, 1, 1400ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050002u && axis == 1u && ev1_step == 1);
        ev1 = 0x143u; ev1_step = 0;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02e9u, -30, 1460ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050003u && axis == 1u && ev1_step == -1);
        ev1 = 0x143u; ev1_step = 0;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x10000017u, 30, 1520ULL, &ev1, &ev2, &ev3, &axis, &ev1_step) == 1);
        TEST_ASSERT(ev1 == 0x02050002u && axis == 1u && ev1_step == 1);

        /* st==0 与非拨轮码透传 */
        ev1 = 0x143u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x02e7u, 0, 1600ULL, &ev1, &ev2, &ev3, &axis, NULL) == 0);
        TEST_ASSERT(ev1 == 0x143u);
        ev1 = 0x02010000u;
        TEST_ASSERT(g4input_remap_dual_dial_ev(&db, 0x0003u, 1, 1600ULL, &ev1, &ev2, &ev3, &axis, NULL) == 0);
        TEST_ASSERT(ev1 == 0x02010000u);

        /* g4input_fix_dial_step: 保留 [-64, 64] 有效有符号步进值，仅修复 0 或越界值 */
        uint32_t evt[6] = { 0u, 0u, 0x02050004u, 0u, 0u, (uint32_t)-1 };
        int32_t old_s = 99, new_s = 99;
        /* 回放二次派发偶 ID 逆时针事件 (ev=0x02050004, step=-1) 必须保留 -1 */
        TEST_ASSERT(g4input_fix_dial_step(evt, &old_s, &new_s) == 0);
        TEST_ASSERT((int32_t)evt[5] == -1);
        evt[2] = 0x02050004u; evt[5] = 1u;
        TEST_ASSERT(g4input_fix_dial_step(evt, &old_s, &new_s) == 0);
        TEST_ASSERT((int32_t)evt[5] == 1);
        evt[2] = 0x02050002u; evt[5] = 0u;
        TEST_ASSERT(g4input_fix_dial_step(evt, &old_s, &new_s) == 1);
        TEST_ASSERT(old_s == 0 && new_s == 1 && (int32_t)evt[5] == 1);
        TEST_ASSERT(g4input_fix_dial_step(evt, &old_s, &new_s) == 0);
        evt[2] = 0x02050005u; evt[5] = 0u;
        TEST_ASSERT(g4input_fix_dial_step(evt, &old_s, &new_s) == 1);
        TEST_ASSERT(old_s == 0 && new_s == -1 && (int32_t)evt[5] == -1);
        evt[2] = 0x02050005u; evt[5] = 0x7fffffffu;
        TEST_ASSERT(g4input_fix_dial_step(evt, &old_s, &new_s) == 1);
        TEST_ASSERT(old_s == 0x7fffffff && new_s == -1 && (int32_t)evt[5] == -1);
        evt[2] = 0x0201000cu; evt[5] = 0u;
        TEST_ASSERT(g4input_fix_dial_step(evt, &old_s, &new_s) == 0);
        TEST_ASSERT(evt[5] == 0u);
    }
    printf("[PASS 69] 双拨轮 dial_config=3 对齐 (WHEEL2/WHEEL3 + 同轴防抖 + 步进归一化) 通过\n");

    /* Test 70: Gen5 BLE GATT UUID/Payload 生成 + USB wait_entry_active 完成态判定 */
    {
        static const uint8_t cc00_be[16] = {
            0x80u, 0x00u, 0xccu, 0x00u, 0xffu, 0x00u, 0xffu, 0xffu,
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
        };
        static const uint8_t cc00_le[16] = {
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
            0xffu, 0xffu, 0x00u, 0xffu, 0x00u, 0xccu, 0x00u, 0x80u
        };
        static const uint8_t ee00_be[16] = {
            0x80u, 0x00u, 0xeeu, 0x00u, 0xffu, 0x00u, 0xffu, 0xffu,
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
        };
        static const uint8_t ee00_le[16] = {
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
            0xffu, 0xffu, 0x00u, 0xffu, 0x00u, 0xeeu, 0x00u, 0x80u
        };
        static const uint8_t cc00_real_be[16] = {
            0x80u, 0x00u, 0xccu, 0x00u, 0xccu, 0x00u, 0xffu, 0xffu,
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
        };
        static const uint8_t cc00_real_le[16] = {
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
            0xffu, 0xffu, 0x00u, 0xccu, 0x00u, 0xccu, 0x00u, 0x80u
        };
        static const uint8_t ee00_real_be[16] = {
            0x80u, 0x00u, 0xeeu, 0x00u, 0xeeu, 0x00u, 0xffu, 0xffu,
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu
        };
        static const uint8_t ee00_real_le[16] = {
            0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu, 0xffu,
            0xffu, 0xffu, 0x00u, 0xeeu, 0x00u, 0xeeu, 0x00u, 0x80u
        };
        static const uint8_t other[16] = { 0 };
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(cc00_real_be, 16u) == 0xcc00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(cc00_real_le, 16u) == 0xcc00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(ee00_real_be, 16u) == 0xee00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(ee00_real_le, 16u) == 0xee00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(cc00_be, 16u) == 0xcc00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(cc00_le, 16u) == 0xcc00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(ee00_be, 16u) == 0xee00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(ee00_le, 16u) == 0xee00u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(other, 16u) == 0u);
        TEST_ASSERT(g4usb_ble_g5_match_svc_uuid(cc00_be, 2u) == 0u);

        uint8_t buf[80];
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xcc0au, buf, sizeof(buf)) == 4u);
        TEST_ASSERT(memcmp(buf, "2.00", 4u) == 0);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xcc0bu, buf, sizeof(buf)) == 6u);
        TEST_ASSERT(memcmp(buf, "ZV-1M2", 6u) == 0);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xcc0du, buf, sizeof(buf)) == 3u);
        TEST_ASSERT(buf[0] == 0x01u && buf[1] == 0x00u && buf[2] == 0x10u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xcc09u, buf, sizeof(buf)) == 4u);
        TEST_ASSERT(buf[0] == 0x01u && buf[1] == 0x01u && buf[2] == 0x01u && buf[3] == 0x00u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xcca2u, buf, sizeof(buf)) == 16u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xcca7u, buf, sizeof(buf)) == 66u);
        TEST_ASSERT(buf[0] == 0x00u && buf[1] == 0x00u && buf[2] == '0' && buf[65] == 'f');
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xccabu, buf, sizeof(buf)) == 4u);
        TEST_ASSERT(buf[0] == 0x01u && buf[2] == 0x01u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xcc99u, buf, sizeof(buf)) == 2u);
        TEST_ASSERT(buf[0] == 0x00u && buf[1] == 0x00u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xee39u, buf, sizeof(buf)) == 2u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xee03u, buf, sizeof(buf)) == 2u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xee04u, buf, sizeof(buf)) == 2u);
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0x9999u, buf, sizeof(buf)) == 0u);

        uint32_t fut_active[2] = { 0u, 0u };
        uint32_t fut_done[2]   = { 0u, 1u };
        TEST_ASSERT(g4usb_wait_entry_active(NULL) == 1);
        TEST_ASSERT(g4usb_wait_entry_active(fut_active) == 1);
        TEST_ASSERT(g4usb_wait_entry_active(fut_done) == 0);
    }
    printf("[PASS 70] Gen5 BLE GATT (8000CC00/8000EE00) 与 USB wait_entry_active 判定通过\n");

    /* Test 71: 拍照/视频页 Shoot_controller::execute_dial_function 双拨轮 item_id 映射 */
    {
        static const uint32_t k_ok_modes[] = {
            2u, 3u, 4u,             /* Still A/S/M (gsm=0) */
            14u, 15u, 16u, 27u,     /* Movie A/S/M/Flexible (gsm=1) */
            19u, 20u, 21u, 28u,     /* S&Q A/S/M/Flexible (gsm=1) */
            24u, 25u, 26u, 29u      /* Timelapse A/S/M/Flexible (gsm=1) */
        };
        static const uint32_t k_skip_modes[] = { 0u, 1u, 12u, 13u, 17u, 18u, 22u, 23u };

        for (size_t i = 0; i < sizeof(k_ok_modes) / sizeof(k_ok_modes[0]); i++) {
            uint32_t m = k_ok_modes[i];
            uint32_t good_gsm = (m >= 12u) ? 1u : 0u;
            uint32_t bad_gsm  = good_gsm ^ 1u;
            int is_a_pri = (m == 2u || m == 14u || m == 19u || m == 24u);
            int is_s_pri = (m == 3u || m == 15u || m == 20u || m == 25u);
            uint32_t exp_d1 = is_s_pri ? 0x453u : 0x452u;
            uint32_t exp_d4 = is_a_pri ? 0x452u : 0x453u;
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 1u, m, good_gsm, 0u, 1u) == exp_d1);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, -1, 1u, m, good_gsm, 0u, 1u) == exp_d1);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, -24, 1u, m, good_gsm, 0u, 1u) == exp_d1);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, 24, 1u, m, good_gsm, 0u, 1u) == exp_d1);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 4u, m, good_gsm, 0u, 1u) == exp_d4);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, -1, 4u, m, good_gsm, 0u, 1u) == exp_d4);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, -24, 4u, m, good_gsm, 0u, 1u) == exp_d4);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, 24, 4u, m, good_gsm, 0u, 1u) == exp_d4);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 1u, m, bad_gsm,  0u, 1u) == 0x49cu);
        }
        for (size_t i = 0; i < sizeof(k_skip_modes) / sizeof(k_skip_modes[0]); i++) {
            uint32_t m = k_skip_modes[i];
            uint32_t g = (m >= 12u) ? 1u : 0u;
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, 1, 1u, m, g, 0u, 1u) == 0x49cu);
            TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, 1, 4u, m, g, 0u, 1u) == 0x49cu);
        }
        /* 保护已有自定义分配、非实时取景/family 不匹配/我的转盘、异常步进与其他拨轮 */
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x161u,  1, 1u, 4u, 0u, 0u, 1u) == 0x161u);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x456u,  1, 4u, 4u, 0u, 0u, 1u) == 0x456u);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 1u, 4u, 1u, 0u, 1u) == 0x49cu);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 1u, 16u, 0u, 0u, 1u) == 0x49cu);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 1u, 4u, 0u, 1u, 1u) == 0x49cu);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 1u, 4u, 0u, 0u, 0u) == 0x49cu);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  0, 1u, 4u, 0u, 0u, 1u) == 0x49cu);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu, 65, 1u, 4u, 0u, 0u, 1u) == 0x49cu);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 0u, 4u, 0u, 0u, 1u) == 0x49cu);
        TEST_ASSERT(g4input_remap_shoot_dial_item(0x49cu,  1, 3u, 4u, 0u, 0u, 1u) == 0x49cu);
    }
    printf("[PASS 71] 拍照页 P/A/S/M 双拨轮 item_id 映射 (0x49c -> 0x452/0x453) 通过\n");

    /* Test 72: ISO 下限只读修正(0x01f519c4)、ISO 80 仅拍照同步、ND 独立行隐藏、LIRO WBI P0-1/P0-2、Fn/pwrsave 修复 */
    {
        /* 72.1 ISO limit_min 只读影子 (保留用户自定义下限，绝不写坏 0x07481b00) */
        uintptr_t ab = (uintptr_t)fake_app;
        uintptr_t saved_ab = g4optics_saved_app_base;
        g4optics_saved_app_base = ab;
        __atomic_store_n(&g4optics_saved_floor_mask, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4optics_unlock_emount_enabled, 1, __ATOMIC_RELEASE);

        uint32_t *iso_blk = (uint32_t *)(ab + G4OPTICS_APPFW_STILL_ISO_MAX_BSS_OFF);
        memset(iso_blk, 0, 72u * sizeof(uint32_t));
        iso_blk[0] = iso_blk[1] = G4OPTICS_ISO_ENUM_32000;
        iso_blk[14] = iso_blk[15] = G4OPTICS_ISO_ENUM_100;
        iso_blk[56] = iso_blk[57] = G4OPTICS_ISO_ENUM_50;
        iso_blk[70] = iso_blk[71] = G4OPTICS_ISO_ENUM_51200;

        *(uint32_t *)(ab + G4OPTICS_APPFW_APP_MODE_OFF) = 2u;
        *(uint32_t *)(ab + G4OPTICS_APPFW_SHOOT_FAMILY_OFF) = 0u;
        *(uint32_t *)(ab + G4OPTICS_APPFW_PP_MODE_OFF) = 0u;
        *(uint32_t *)(ab + 0x0743c498u) = 4u; /* Still M */
        uint32_t *real_min = (uint32_t *)(ab + G4OPTICS_APPFW_ISO_LIMIT_MIN_BSS_OFF);
        *real_min = G4OPTICS_ISO_ENUM_125;

        uint32_t *r_still_m = g4optics_resolve_iso_limit_min_slot(real_min, ab + 0x0124b276u);
        TEST_ASSERT(r_still_m != real_min && *r_still_m == G4OPTICS_ISO_ENUM_50 && *real_min == G4OPTICS_ISO_ENUM_125);
        *(uint32_t *)(ab + 0x0743c498u) = 0u; /* Still Auto */
        uint32_t *r_still_auto = g4optics_resolve_iso_limit_min_slot(real_min, ab + 0x0124ba36u);
        TEST_ASSERT(r_still_auto != real_min && *r_still_auto == G4OPTICS_ISO_ENUM_100 && *real_min == G4OPTICS_ISO_ENUM_125);

        /* Movie 模式返回 ISO 100 影子 */
        iso_blk[56] = iso_blk[57] = G4OPTICS_ISO_ENUM_100;
        iso_blk[70] = iso_blk[71] = G4OPTICS_ISO_ENUM_32000;
        *(uint32_t *)(ab + G4OPTICS_APPFW_APP_MODE_OFF) = 3u;
        *(uint32_t *)(ab + G4OPTICS_APPFW_SHOOT_FAMILY_OFF) = 1u;
        *(uint32_t *)(ab + 0x0743c498u) = 16u;
        uint32_t *r_mov = g4optics_resolve_iso_limit_min_slot(real_min, ab + 0x011e79fau);
        TEST_ASSERT(r_mov != real_min && *r_mov == G4OPTICS_ISO_ENUM_100 && *real_min == G4OPTICS_ISO_ENUM_125);

        /* 恢复 Still M 并验证写入方/注册方/范围外调用方永远拿 real_min */
        iso_blk[56] = iso_blk[57] = G4OPTICS_ISO_ENUM_50;
        iso_blk[70] = iso_blk[71] = G4OPTICS_ISO_ENUM_51200;
        *(uint32_t *)(ab + G4OPTICS_APPFW_APP_MODE_OFF) = 2u;
        *(uint32_t *)(ab + G4OPTICS_APPFW_SHOOT_FAMILY_OFF) = 0u;
        *(uint32_t *)(ab + 0x0743c498u) = 4u;
        TEST_ASSERT(g4optics_resolve_iso_limit_min_slot(real_min, ab + G4OPTICS_APPFW_ISO_LIMIT_MIN_WRITER_RET) == real_min);
        TEST_ASSERT(g4optics_resolve_iso_limit_min_slot(real_min, ab + G4OPTICS_APPFW_ISO_LIMIT_MIN_REG1_RET) == real_min);
        TEST_ASSERT(g4optics_resolve_iso_limit_min_slot(real_min, ab + G4OPTICS_APPFW_ISO_LIMIT_MIN_REG2_RET) == real_min);
        TEST_ASSERT(g4optics_resolve_iso_limit_min_slot(real_min, ab + 0x00100000u) == real_min);

        /* 供体默认 ISO 125 (6) 不应锁死用户下限；仅用户主动设置 > ISO 125 (如 ISO 160=7) 时尊重用户下限 */
        g4optics_record_limit(0x02cf0b67u, (uint8_t)G4OPTICS_ISO_ENUM_125);
        TEST_ASSERT(g4optics_has_user_floor(ab) == 0);
        TEST_ASSERT(g4optics_resolve_iso_limit_min_slot(real_min, ab + 0x0124b276u) != real_min);
        g4optics_record_limit(0x02cf0b67u, (uint8_t)(G4OPTICS_ISO_ENUM_125 + 1u));
        TEST_ASSERT(g4optics_has_user_floor(ab) == 1);
        TEST_ASSERT(g4optics_resolve_iso_limit_min_slot(real_min, ab + 0x0124b276u) == real_min);
        uint8_t inh_floor[40];
        memset(inh_floor, 0, sizeof(inh_floor));
        inh_floor[2] = 1u; inh_floor[3] = 1u; inh_floor[4] = 1u; inh_floor[5] = 1u;
        TEST_ASSERT(g4optics_clear_iso_inhibit_array_ex(inh_floor, 32u, 6u, 0u, NULL, 1) == 0);
        TEST_ASSERT(inh_floor[2] == 1u && inh_floor[5] == 1u);
        TEST_ASSERT(g4optics_clear_iso_inhibit_array_ex(inh_floor, 32u, 6u, 0u, NULL, 0) == 4);
        TEST_ASSERT(inh_floor[2] == 0u && inh_floor[5] == 0u);
        g4optics_record_limit(0x02cf0b67u, (uint8_t)G4OPTICS_ISO_ENUM_50);
        TEST_ASSERT(g4optics_has_user_floor(ab) == 0);
        TEST_ASSERT(g4optics_resolve_iso_limit_min_slot(real_min, ab + 0x0124b276u) != real_min);

        /* 验证 0x01f519c4 序言校验与 hook 安装 */
        static const uint8_t iso_lim_min_prolog[16] = {
            0x04u, 0x48u, 0x80u, 0xb5u, 0x78u, 0x44u, 0x00u, 0xf5u,
            0xbcu, 0x20u, 0x00u, 0xafu, 0x00u, 0xf5u, 0x2fu, 0x60u
        };
        memset(fake_app + G4OPTICS_APPFW_ISO_LIMIT_MIN_THUNK_OFF, 0, sizeof(iso_lim_min_prolog));
        int pj0 = s_patch_jump_count;
        g4optics_install_emount_unlock_hooks(ab);
        int base_hits = s_patch_jump_count - pj0;
        memcpy(fake_app + G4OPTICS_APPFW_ISO_LIMIT_MIN_THUNK_OFF, iso_lim_min_prolog, sizeof(iso_lim_min_prolog));
        int pj1 = s_patch_jump_count;
        g4optics_install_emount_unlock_hooks(ab);
        TEST_ASSERT((s_patch_jump_count - pj1) == base_hits + 1);
        memset(fake_app + G4OPTICS_APPFW_ISO_LIMIT_MIN_THUNK_OFF, 0, sizeof(iso_lim_min_prolog));
        g4optics_saved_app_base = saved_ab;

        /* 72.2 ISO 80 (val=4) 仅拍照 P/A/S/M 显示，视频隐藏且不被 slot2 补丁误开 */
        uint8_t iso_rows[10 * G4MENU_ISO_OPT_STRIDE];
        memset(iso_rows, 0, sizeof(iso_rows));
        for (uint32_t i = 2u; i <= 9u; ++i) {
            uint8_t *r = iso_rows + i * G4MENU_ISO_OPT_STRIDE;
            uint32_t id = 0x04d9u + i;
            uint32_t val = (i <= 3u) ? 2u : (i <= 5u) ? 3u : (i <= 7u) ? 4u : 5u;
            r[G4MENU_OPT_OFF_MODEL_SLOT0] = 1u;
            memcpy(r, &id, sizeof(id));
            memcpy(r + G4MENU_ISO_OPT_VAL_OFF, &val, sizeof(val));
            r[G4MENU_OPT_OFF_MODEL_SLOT0 + 3u] = 1u;
        }
        TEST_ASSERT(g4menu_sync_low_iso_rows(iso_rows, 10u, 0x04d9u, 4u, 0) == 6);
        TEST_ASSERT(iso_rows[6 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(iso_rows[7 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(g4menu_sync_low_iso_rows(iso_rows, 10u, 0x04d9u, 16u, 0) == 6);
        TEST_ASSERT(g4menu_patch_iso_opt_table_slot2(iso_rows, 10u, G4MENU_ISO_MAX_ENUM_STILL_UNLOCK, 0) == 2);
        TEST_ASSERT(iso_rows[6 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);
        TEST_ASSERT(iso_rows[7 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);
        TEST_ASSERT(iso_rows[8 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(iso_rows[9 * G4MENU_ISO_OPT_STRIDE + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);

        /* 72.3 ND 菜单三行独立隐藏（中间行不匹配时仍隐藏首尾行） */
        uint8_t *nd_desc = fake_app + 0x038aeb64u;
        uint8_t *nd_opts = fake_app + 0x0393fd50u;
        memset(nd_desc, 0, 0x60u);
        memset(nd_opts, 0, 3u * 0x70u);
        *(uint32_t *)nd_desc = 0x02008cf6u;
        *(uint32_t *)(nd_desc + 0x38u) = 3u;
        *(uint32_t *)(nd_desc + 0x44u) = 0x050fu;
        nd_desc[G4MENU_DESC_OFF_MODEL_SLOT2] = 1u;
        for (unsigned i = 0; i < 3u; ++i) {
            uint8_t *row = nd_opts + 0x70u * i;
            *(uint32_t *)row = (i == 1u) ? 0xdeadbeefu : (0x05cfu + i);
            *(uint32_t *)(row + 0x3cu) = i;
            *(uint32_t *)(row + 0x40u) = 0x050fu;
            row[G4MENU_OPT_OFF_MODEL_SLOT2] = 1u;
        }
        TEST_ASSERT(g4menu_hide_nd(ab) == 3);
        TEST_ASSERT(nd_desc[G4MENU_DESC_OFF_MODEL_SLOT2] == 0u);
        TEST_ASSERT(nd_opts[G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);
        TEST_ASSERT(nd_opts[0x70u + G4MENU_OPT_OFF_MODEL_SLOT2] == 1u);
        TEST_ASSERT(nd_opts[2u * 0x70u + G4MENU_OPT_OFF_MODEL_SLOT2] == 0u);

        /* 72.4 LIRO WBI 唤醒 P0-1 (零序言不锁死 failed) 与 P0-2 (resume 后立即 0x4074 绕过缓存重装 VTable) */
        test_liro_mock_mem_t *lm = (test_liro_mock_mem_t *)calloc(1u, sizeof(*lm));
        TEST_ASSERT(lm != NULL);
        g4liro_phys_ops_t lops = { test_liro_phys_read, test_liro_phys_write_verify };

        /* 冷启动遇非零错序言仍必须安全锁死 failed=1 */
        test_liro_seed_stock_mock(lm);
        lm->chroma_prologue = 0xdeadbeefu;
        g4liro_set_phys_ops(&lops, lm);
        TEST_ASSERT(g4liro_ensure_installed_locked() != 0 && g_g4liro_ctx.failed == 1);

        /* 正常冷启动安装成功后，模拟 WBI 唤醒：首帧 ChromaCorr=0 不得锁死 failed，次帧恢复后自愈 */
        test_liro_seed_stock_mock(lm);
        g4liro_set_phys_ops(&lops, lm);
        g4liro_adjust_t z_adj = { 0, 0, 0, 0, 0 };
        TEST_ASSERT(g4liro_apply_look((uint8_t)G4ISP_G5_WIRE_FL, z_adj, 0, 1, "wbi_cold") == 1);
        TEST_ASSERT(g_g4liro_ctx.install_count == 1u && g_g4liro_ctx.failed == 0);
        zvp_color_shm_t *lshm = (zvp_color_shm_t *)lm->shm_buf;
        uint32_t cap0 = (g_zvp_stock_cap_slot_vas[0] - ZVP_COLOR_VTABLE_A_VA) / 4u;
        uint32_t hook_cap0 = lm->vt_a[cap0];
        uint32_t heals0 = g_g4liro_ctx.wake_heal_count;

        TEST_ASSERT(g4liro_restore_stock_vtables_locked() == 0);
        lm->chroma_prologue = 0u;
        g4liro_request_resume();
        TEST_ASSERT(g4liro_poll_frame_tick(10u, 0u) == 0);
        TEST_ASSERT(g_g4liro_ctx.failed == 0);
        lm->chroma_prologue = ZVP_COLOR_CHROMA_CORR_PROLOGUE;
        TEST_ASSERT(g4liro_poll_frame_tick(11u, 0u) == 1);
        TEST_ASSERT(g_g4liro_ctx.wake_heal_count == heals0 + 1u);
        TEST_ASSERT(lm->vt_a[cap0] == hook_cap0);

        /* P0-2: resume 后在首帧 drawFramebuffer 前立即收到相同参数 0x4074，必须绕过缓存重装 VTable */
        TEST_ASSERT(g4liro_restore_stock_vtables_locked() == 0);
        uint32_t apply_pre = g_g4liro_ctx.apply_count;
        uint32_t inst_pre = g_g4liro_ctx.install_count;
        g4liro_request_resume();
        TEST_ASSERT(g4liro_apply_look((uint8_t)G4ISP_G5_WIRE_FL, z_adj, 0, 1, "wbi_4074_immediate") == 1);
        TEST_ASSERT(lm->vt_a[cap0] == hook_cap0);
        TEST_ASSERT(g_g4liro_ctx.install_count == inst_pre + 1u);
        TEST_ASSERT(g_g4liro_ctx.apply_count == apply_pre + 1u);
        TEST_ASSERT(lshm->magic == ZVP_COLOR_MAGIC && lshm->mode == ZVP_COLOR_MODE_ACTIVE && lshm->generation >= 1u);
        TEST_ASSERT(g4liro_uninstall() == 0);
        g4liro_set_phys_ops(NULL, NULL);
        free(lm);

        /* 72.5 Backup Fn 菜单槽位 (0x02cf0443..0x02cf045b, 0x02cf12e6..0x02cf12f1, 0x02cf0469) 与 pwrsave 退出关机清面板锁 */
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf0443u) == 1 && g4backup_is_durable_preference(0x02cf0443u) == 1);
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf045au) == 1 && g4backup_is_durable_preference(0x02cf045au) == 1);
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf0469u) == 1 && g4backup_is_durable_preference(0x02cf0469u) == 1);
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf0403u) == 0 && g4backup_is_key_assignment(0x02cf045cu) == 0);

        __atomic_store_n(&g4pwr_panel_sleeping, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_panel_dimmed, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g4pwr_menu_ps_active, 1u, __ATOMIC_RELEASE);
        g4pwr_set_poweroff_active(0, 5000ULL);
        TEST_ASSERT(g4pwr_is_sleeping() == 0);
        TEST_ASSERT(__atomic_load_n(&g4pwr_panel_dimmed, __ATOMIC_ACQUIRE) == 0u);
        TEST_ASSERT(__atomic_load_n(&g4pwr_menu_ps_active, __ATOMIC_ACQUIRE) == 0u);
    }
    printf("[PASS 72] ISO 下限只读修正、ISO 80 仅拍照、ND 独立行、LIRO WBI P0-1/P0-2 及 Fn/pwrsave 修复通过\n");

    /* =====================================================================
     * 测试 73: Round 7 — 多槽 S1/S2 防吞键、调暗态半按直通、LCD VPH WBI 源槽
     *          恢复、13 个 Fn 槽持久化及 PTP 模块基址变动重挂
     * ===================================================================== */
    {
        /* 73.1 多槽 S1/S2 吞键位图隔离：slot=0 与 slot=1 抬起均被吞掉，不向 slot=1 泄露孤儿松开事件 */
        g4pwr_reset_wake_orient_for_test();
        __atomic_store_n(&g4pwr_panel_sleeping, 1u, __ATOMIC_RELEASE);
        int32_t st = 1;
        uint32_t prev_st = 0u, ex = 0u, rep = 0u;
        int trig0 = 0, trig1 = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(0u, 0x00a7u, &st, &prev_st, &ex, &rep, 0x2ecu, 1000ULL, &trig0) == 1);
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(1u, 0x00a7u, &st, &prev_st, &ex, &rep, 0x2ecu, 1000ULL, &trig1) == 1);
        TEST_ASSERT(trig0 == 1 && trig1 == 1);
        __atomic_store_n(&g4pwr_panel_sleeping, 0u, __ATOMIC_RELEASE);
        st = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(0u, 0x00a7u, &st, &prev_st, &ex, &rep, 0x2ecu, 1500ULL, &trig0) == 1);
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(1u, 0x00a7u, &st, &prev_st, &ex, &rep, 0x2ecu, 1500ULL, &trig1) == 1);
        TEST_ASSERT(__atomic_load_n(&g4pwr_swallow_s2, __ATOMIC_ACQUIRE) == 0u);
        TEST_ASSERT(__atomic_load_n(&g4pwr_wake_guard_until_ms, __ATOMIC_ACQUIRE) == 0ULL);

        /* 73.2 拍摄页残留 menu_ps_active 自动清除，不再误吞 S1 半按 */
        g4pwr_reset_wake_orient_for_test();
        __atomic_store_n(&g4pwr_menu_ps_active, 1u, __ATOMIC_RELEASE);
        st = 1; trig0 = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(0u, 0x01f1u, &st, &prev_st, &ex, &rep, 0x2ecu, 2000ULL, &trig0) == 0);
        TEST_ASSERT(trig0 == 0 && __atomic_load_n(&g4pwr_menu_ps_active, __ATOMIC_ACQUIRE) == 0u);

        /* 73.3 仅屏幕调暗态 (panel_dimmed=1, panel_sleeping=0) 半按 S1 放行对焦且不布防 480ms S2 盲拍锁 */
        g4pwr_reset_wake_orient_for_test();
        __atomic_store_n(&g4pwr_panel_dimmed, 1u, __ATOMIC_RELEASE);
        st = 1; trig0 = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(0u, 0x01f1u, &st, &prev_st, &ex, &rep, 0x2ecu, 3000ULL, &trig0) == 0);
        TEST_ASSERT(trig0 == 1 && __atomic_load_n(&g4pwr_wake_guard_until_ms, __ATOMIC_ACQUIRE) == 0ULL);
        __atomic_store_n(&g4pwr_panel_dimmed, 0u, __ATOMIC_RELEASE);
        st = 1; trig0 = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(0u, 0x00a7u, &st, &prev_st, &ex, &rep, 0x2ecu, 3080ULL, &trig0) == 0);
        g4pwr_reset_wake_orient_for_test();

        /* 73.4 LCD VPH 校色 WBI 唤醒恢复：g4cal_request_resume 在非 64 帧边界立即全量重写源槽与 Slot0 */
        test_p3_vph_mem_t *vm = (test_p3_vph_mem_t *)calloc(1u, sizeof(*vm));
        TEST_ASSERT(vm != NULL);
        test_p3_seed_identity_hw(&vm->slot0);
        test_p3_seed_identity_hw(&vm->src0);
        vm->sel = 0u;
        vm->dirty_slot = 99u;
        g4cal_reset_for_test();
        g4cal_phys_ops_t cops = { test_p3_vph_read, test_p3_vph_write };
        g4cal_set_phys_ops(&cops, vm);
        g4cal_set_config(G4CAL_PRESET_P3, -5);
        TEST_ASSERT(g4cal_apply_now(1000ULL) == 0);
        uint16_t cal_m0 = vm->src0.mtx_a[0];
        TEST_ASSERT(cal_m0 != 512u && vm->slot0.mtx_a[0] == cal_m0);
        /* 模拟 WBI 唤醒后 RT-OS 把 DRAM 源槽刷回出厂矩阵，且未满 64 帧 */
        test_p3_seed_identity_hw(&vm->slot0);
        test_p3_seed_identity_hw(&vm->src0);
        g4cal_request_resume();
        g4cal_poll_frame_tick(1u, 2000ULL);
        TEST_ASSERT(vm->slot0.mtx_a[0] == cal_m0 && vm->src0.mtx_a[0] == cal_m0);
        TEST_ASSERT(__atomic_load_n(&g4cal_src_patched, __ATOMIC_ACQUIRE) == 1);
        g4cal_reset_for_test();
        free(vm);

        /* 73.5 13 个新增 Fn 槽位 BKID 持久化白名单核验 */
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf045bu) == 1 && g4backup_is_durable_preference(0x02cf045bu) == 1);
        for (uint32_t bkid = 0x02cf12e6u; bkid <= 0x02cf12f1u; ++bkid) {
            TEST_ASSERT(g4backup_is_key_assignment(bkid) == 1 && g4backup_is_durable_preference(bkid) == 1);
        }
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf045cu) == 0);
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf12e5u) == 0 && g4backup_is_key_assignment(0x02cf12f2u) == 0);

        /* 73.6 PTP 型号伪装按基址判重：同基址幂等、基址变化后自动重挂 */
        g4usb_reset_ptp_spoof_for_test();
        g_mock_ptp_got_cnt = 0u;
        g4usb_ptp_got_hook_cb = mock_ptp_record_got_hook;
        g4usb_orig_ptp_put_str = mock_orig_ptp_put_str;
        g4usb_orig_mrpw_read_backup = mock_orig_mrpw_read_backup;
        g4usb_orig_mtp_read_backup = mock_orig_mtp_read_backup;
        g4usb_orig_ptpctrl_backup_read = mock_orig_ptpctrl_backup_read;
        g4usb_ptp_install_for_bases((uintptr_t)0x22220000u, (uintptr_t)0x33330000u, (uintptr_t)0x44440000u);
        TEST_ASSERT(g_mock_ptp_got_cnt == 5u);
        g4usb_ptp_install_for_bases((uintptr_t)0x22220000u, (uintptr_t)0x33330000u, (uintptr_t)0x44440000u);
        TEST_ASSERT(g_mock_ptp_got_cnt == 5u);
        g4usb_ptp_install_for_bases((uintptr_t)0x22230000u, (uintptr_t)0x33330000u, (uintptr_t)0x44450000u);
        TEST_ASSERT(g_mock_ptp_got_cnt == 8u); /* Remote(2) + PtpControl(1) 重挂，MTP 同基址跳过 */
        g4usb_reset_ptp_spoof_for_test();
    }
    printf("[PASS 73] Round 7 多槽 S1/S2、调暗直通、LCD VPH WBI 恢复、13 个 Fn 槽及 PTP 基址重挂测试通过\n");

    /* =====================================================================
     * 测试 74: Round 8 — mpr::* 防 libObjShim 空桩回退、Backup 坏文件/瞬态失败恢复、
     *          无线 0 长度写边界拦截、PTP 短读防越界与电池百分比懒挂载
     * ===================================================================== */
    {
        /* 74.1 g4media_select_safe_mpr_sym 严格过滤 libObjShim 空桩与自身 wrapper */
        void *p_mp5  = (void *)(uintptr_t)0x55001000u;
        void *p_def  = (void *)(uintptr_t)0x55002000u;
        void *p_fb   = (void *)(uintptr_t)0x55003000u;
        void *p_wrap = (void *)(uintptr_t)0x55004000u;
        TEST_ASSERT(g4media_select_safe_mpr_sym(p_mp5, p_def, 1, p_fb, 1, p_wrap) == p_mp5);
        TEST_ASSERT(g4media_select_safe_mpr_sym(NULL, p_def, 1, p_fb, 0, p_wrap) == p_fb);
        TEST_ASSERT(g4media_select_safe_mpr_sym(NULL, p_def, 1, p_fb, 1, p_wrap) == NULL);
        TEST_ASSERT(g4media_select_safe_mpr_sym(p_wrap, p_wrap, 0, p_wrap, 0, p_wrap) == NULL);
        TEST_ASSERT(g4media_select_safe_mpr_sym(NULL, p_def, 0, p_fb, 0, p_wrap) == p_def);

        /* 74.2 Backup 损坏文件不误置 store_present_at_boot，瞬态非 ENOENT 打开失败保留可重试状态 */
        char corrupt_kv[128];
        snprintf(corrupt_kv, sizeof(corrupt_kv), "/tmp/test_g5_r8_corrupt_%d.kv", (int)getpid());
        {
            int cfd = open(corrupt_kv, O_CREAT | O_WRONLY | O_TRUNC, 0600);
            TEST_ASSERT(cfd >= 0);
            const uint8_t junk[16] = { 0xdeu, 0xadu, 0xbeu, 0xefu, 1, 2, 3, 4 };
            TEST_ASSERT(write(cfd, junk, sizeof(junk)) == (ssize_t)sizeof(junk));
            close(cfd);
        }
        g4backup_reset_all_state_for_test();
        g4backup_set_store_path(corrupt_kv);
        TEST_ASSERT(g4backup_was_store_present_at_boot() == 0);
        /* 以普通文件作为父目录制造 ENOTDIR 非 ENOENT 瞬态失败：g4backup_loaded 必须保持 0 以允许后续重试 */
        char notdir_kv[160];
        snprintf(notdir_kv, sizeof(notdir_kv), "%s/nested.kv", corrupt_kv);
        g4backup_reset_all_state_for_test();
        g4backup_set_store_path(notdir_kv);
        TEST_ASSERT(g4backup_was_store_present_at_boot() == 0);
        TEST_ASSERT(g4backup_loaded == 0);
        unlink(corrupt_kv);
        g4backup_reset_all_state_for_test();

        /* 74.3 无线 5GHz 虚拟写拒绝 len_hint==1 截断写，保留 size==0 (无长度 Backup_write) 与 >=2 正常写入 */
        g4wls_set_wifi5g_enabled(1);
        uint8_t b2[2] = { 2u, 36u };
        TEST_ASSERT(g4wls_record_band_or_shadow_write(0x013e0061u, b2, 1u, 0) == -1);
        TEST_ASSERT(g4wls_record_band_or_shadow_write(0x013e0022u, b2, 1u, 0) == -1);
        TEST_ASSERT(g4wls_record_band_or_shadow_write(0x013e0061u, b2, 2u, 0) == 1);
        g4wls_orig_bk_get_ds = NULL;
        TEST_ASSERT(g4wls_hook_wlib_backup_write(0x013eu, 0x013e0061u, b2) == 2);

        /* 74.4 PTP Backup_read 返回短长度 (1..6) 时不越界比较/改写；返回 0/7 时正常伪装 ZV-1M2 */
        g4usb_reset_ptp_spoof_for_test();
        g4usb_set_usb_spoof_zv1m2(1);
        g4usb_orig_ptpctrl_backup_read = mock_orig_ptpctrl_backup_read_short4;
        {
            char short_buf[16];
            memcpy(short_buf, "ZV-E10", 7u);
            TEST_ASSERT(g4usb_hook_ptpctrl_backup_read(G4USB_BKID_MODEL_NAME, short_buf) == 4);
            TEST_ASSERT(memcmp(short_buf, "ZV-E10", 7u) == 0);
        }
        g4usb_orig_ptpctrl_backup_read = mock_orig_ptpctrl_backup_read;
        g_mock_ptpctrl_ret_zve10 = 1;
        {
            char model_buf[16];
            memcpy(model_buf, "ZV-E10", 7u);
            TEST_ASSERT(g4usb_hook_ptpctrl_backup_read(G4USB_BKID_MODEL_NAME, model_buf) >= 0);
            TEST_ASSERT(memcmp(model_buf, "ZV-1M2", 7u) == 0);
        }
        g4usb_reset_ptp_spoof_for_test();

        /* 74.5 电池百分比启动为 0 时仍记录 app_base，后续 SD 热更新 battery_pct=1 可懒加载 */
        g4batt_app_base = 0u;
        g4batt_orig_cb = NULL;
        g4batt_orig_tr = NULL;
        g4batt_install_hooks((uintptr_t)fake_app, 0);
        TEST_ASSERT(g4batt_app_base == (uintptr_t)fake_app);
        TEST_ASSERT(__atomic_load_n(&g4batt_enabled, __ATOMIC_ACQUIRE) == 0);
        g4batt_set_enabled(1);
        TEST_ASSERT(__atomic_load_n(&g4batt_enabled, __ATOMIC_ACQUIRE) == 1);
        g4batt_app_base = 0u;
    }
    printf("[PASS 74] Round 8 mpr 防空桩、Backup 损坏恢复、无线 0 长度写、PTP 短读与电池懒挂载测试通过\n");

    /* =====================================================================
     * 测试 75：Round 9 SD 临时只读挂载引用计数/拔卡释放与高 ISO (0x4032/0x4074) 修正
     * ===================================================================== */
    {
        /* 75.1 临时只读挂载嵌套引用计数：仅首次挂载、归零即 MNT_DETACH 卸载 */
        FILE *mounts = tmpfile();
        TEST_ASSERT(mounts != NULL);
        fputs("17 8 250:11 / /mnt/sd ro,nosuid - vfat /dev/mmca1 ro\n", mounts);
        rewind(mounts);
        TEST_ASSERT(g4astra_sd_parse_mounts(mounts) == 17);
        TEST_ASSERT(fseek(mounts, 0, SEEK_END) == 0);
        fputs("18 8 250:11 / /mnt/sd ro - vfat /dev/mmca1 ro\n", mounts);
        rewind(mounts);
        TEST_ASSERT(g4astra_sd_parse_mounts(mounts) < 0);
        fclose(mounts);
        g_mock_sd_mnt_is_mounted = 0;
        g_mock_sd_mnt_dev_present = 1;
        g_mock_sd_mnt_mount_calls = 0;
        g_mock_sd_mnt_umount_calls = 0;
        g4astra_sd_mnt_ops = &g_mock_sd_mnt_ops;
        g4astra_sd_mnt_refcnt = 0;
        g4astra_sd_we_mounted = 0;

        int tok1 = g4astra_sd_mount_ro_acquire("early_boot");
        TEST_ASSERT(tok1 == 17);
        TEST_ASSERT(g_mock_sd_mnt_mount_calls == 1);
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 0);
        TEST_ASSERT(g_mock_sd_mnt_is_mounted == 1);

        int tok2 = g4astra_sd_mount_ro_acquire("sd_gate");
        TEST_ASSERT(tok2 == 17);
        TEST_ASSERT(g_mock_sd_mnt_mount_calls == 1);
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 0);

        g4astra_sd_mount_ro_release(tok2, "sd_gate");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 0);
        TEST_ASSERT(g_mock_sd_mnt_is_mounted == 1);

        g4astra_sd_mount_ro_release(tok1, "early_boot");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 1);
        TEST_ASSERT(g_mock_sd_mnt_is_mounted == 0);

        /* 75.2 设备不存在时返回 -1 且不挂载 */
        g_mock_sd_mnt_dev_present = 0;
        TEST_ASSERT(g4astra_sd_mount_ro_acquire("no_card") == -1);
        TEST_ASSERT(g_mock_sd_mnt_mount_calls == 1);
        g_mock_sd_mnt_dev_present = 1;

        /* 75.3 外部已挂载时 acquire 返回 0 且 release 不误卸载；Fsys_Unmount 也不得卸载 */
        g_mock_sd_mnt_is_mounted = 1;
        int tok_ext = g4astra_sd_mount_ro_acquire("liro_pack");
        TEST_ASSERT(tok_ext == 0);
        TEST_ASSERT(g_mock_sd_mnt_mount_calls == 1);
        g4astra_sd_mount_ro_release(tok_ext, "liro_pack");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 1);
        TEST_ASSERT(g_mock_sd_mnt_is_mounted == 1);

        g4astra_sd_release_kernel_mount("Fsys_Unmount");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 1 && g_mock_sd_mnt_is_mounted);
        g_mock_sd_mnt_is_mounted = 0;
        g_mock_mount_id = 18;
        int own = g4astra_sd_mount_ro_acquire("reader");
        TEST_ASSERT(own == 18);
        g4astra_sd_release_kernel_mount("active");
        g4astra_sd_mount_ro_release(tok1, "stale");
        TEST_ASSERT(g4astra_sd_mnt_refcnt == 1 && g_mock_sd_mnt_umount_calls == 1);
        g_mock_mount_id = 19;
        TEST_ASSERT(g4astra_sd_mount_ro_acquire("replaced") < 0);
        g4astra_sd_mount_ro_release(own, "replaced");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 1 && g_mock_sd_mnt_is_mounted);
        g_mock_sd_mnt_is_mounted = 0;
        own = g4astra_sd_mount_ro_acquire("retry");
        TEST_ASSERT(own == 19);
        g_mock_mount_id = -1;
        g4astra_sd_mount_ro_release(own, "unknown");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 1 && g4astra_sd_we_mounted);
        g_mock_mount_id = 19;
        g_mock_umount_fail = 1;
        g4astra_sd_release_kernel_mount("failed");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 2 && g4astra_sd_we_mounted);
        g_mock_umount_fail = 0;
        g4astra_sd_release_kernel_mount("retry");
        TEST_ASSERT(g_mock_sd_mnt_umount_calls == 3 && !g4astra_sd_we_mounted);
        g_mock_mount_id = 17;

        g4astra_sd_mnt_ops = NULL;
        g4astra_sd_mnt_refcnt = 0;
        g4astra_sd_we_mounted = 0;

        /* 75.4 PID 0x4032 扩展高感 ISO 40000 (0x1f->0x25) / 51200 (0x20->0x26) 在 wire=0x24 (32000) 时正常修正 */
        uint8_t pkt4032[14];
        memset(pkt4032, 0, sizeof(pkt4032));
        pkt4032[0] = 5u;
        pkt4032[2] = 0x32u;
        pkt4032[3] = 0x40u;
        pkt4032[8] = 0x24u; /* 被五代 normal_max 钳位在 32000 */
        pkt4032[11] = 0x0bu;
        pkt4032[12] = 0x24u;
        uint8_t orig_w = 0u, new_w = 0u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt4032, sizeof(pkt4032),
            0x1fu, 0x1fu, 0x20u, 0x05u, 0u, 2u, 0u, &orig_w, &new_w) == 1);
        TEST_ASSERT(orig_w == 0x24u && new_w == 0x25u && pkt4032[8] == 0x25u);

        pkt4032[8] = 0x24u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt4032, sizeof(pkt4032),
            0x20u, 0x20u, 0x20u, 0x05u, 0u, 2u, 0u, &orig_w, &new_w) == 1);
        TEST_ASSERT(orig_w == 0x24u && new_w == 0x26u && pkt4032[8] == 0x26u);

        /* 视频模式拒绝超过 32000 (0x1e) 的扩展高感 */
        pkt4032[8] = 0x24u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt4032, sizeof(pkt4032),
            0x1fu, 0x1fu, 0x1eu, 0x05u, 0u, 3u, 1u, &orig_w, &new_w) == 0);
        TEST_ASSERT(pkt4032[8] == 0x24u);

        /* 75.5 PID 0x4074 内嵌 +0x15a 处的 14B PID 0x4032 同步修正 */
        uint8_t pkt4074[0x704u];
        memset(pkt4074, 0, sizeof(pkt4074));
        pkt4074[0] = 5u;
        pkt4074[2] = 0x74u;
        pkt4074[3] = 0x40u;
        pkt4074[0x15au + 0u] = 5u;
        pkt4074[0x15au + 2u] = 0x32u;
        pkt4074[0x15au + 3u] = 0x40u;
        pkt4074[0x15au + 8u] = 0x20u; /* 被五代钳位在 12800 */
        pkt4074[0x15au + 11u] = 0x0cu;
        pkt4074[0x15au + 12u] = 0x20u;
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(&pkt4074[0x15au], 14u,
            0x1eu, 0x1eu, 0x20u, 0x05u, 0u, 2u, 0u, &orig_w, &new_w) == 1);
        TEST_ASSERT(orig_w == 0x20u && new_w == 0x24u);
        TEST_ASSERT(pkt4074[0x15au + 8u] == 0x24u);
        TEST_ASSERT(pkt4074[0x15au + 11u] == 0x0bu && pkt4074[0x15au + 12u] == 0x24u);
    }
    {
        uint8_t pkt[14] = {5,0,0x32,0x40,0,0,0,0,0x20};
        uint32_t seen = 0;
        TEST_ASSERT(!g5_claim_boot_iso(&seen,0x4105,1000,1500,0) && !seen);
        TEST_ASSERT(g5_claim_boot_iso(&seen,0x4074,1000,19500,0));
        TEST_ASSERT(!g5_claim_boot_iso(&seen,0x4074,1000,19600,0));
        seen = 0;
        TEST_ASSERT(!g5_claim_boot_iso(&seen,0x4032,1000,1500,0));
        TEST_ASSERT(!g5_claim_boot_iso(&seen,0x4074,1000,2000,0));
        seen = 0;
        TEST_ASSERT(!g5_claim_boot_iso(&seen,0x4074,1000,31001,0));
        seen = 0;
        TEST_ASSERT(!g5_claim_boot_iso(&seen,0x4074,1000,5000,1));
        uint32_t target = g5_boot_iso_target(1,26,32,0x20,2,0,0,41,4,0,0);
        TEST_ASSERT(target == 32);
        TEST_ASSERT(g5_patch_pid_4032_iso_tx_inplace(pkt,14,target,32,41,4,0,2,0,NULL,NULL));
        TEST_ASSERT(pkt[8] == 0x26);
        TEST_ASSERT(g5_boot_iso_target(1,30,31,0x24,2,0,0,32,4,0,0) == 31);
        TEST_ASSERT(g5_boot_iso_target(0,26,32,0x20,2,0,0,41,4,0,0) == 26);
        TEST_ASSERT(g5_boot_iso_target(1,26,32,0x20,2,0,0,30,4,0,0) == 26);
        TEST_ASSERT(g5_boot_iso_target(1,26,32,0x20,3,1,0,41,4,0,0) == 26);
        TEST_ASSERT(g5_boot_iso_target(1,26,32,0x20,2,0,1,41,4,0,0) == 26);
        TEST_ASSERT(g5_boot_iso_target(1,26,32,0x20,2,0,0,41,4,1,0) == 26);
        TEST_ASSERT(g5_boot_iso_target(1,26,32,0x20,2,0,0,41,4,0,1) == 26);
        TEST_ASSERT(g5_boot_iso_target(1,26,32,0,2,0,0,41,4,0,0) == 26);
    }
    printf("[PASS 75] Round 9 SD 临时挂载释放与高 ISO (0x4032/0x4074) 修正测试通过\n");

    /* =====================================================================
     * 测试 76：exclusion_manager -> set_active_val(0x0502) 高/低 ISO 排他钳位解除
     * ===================================================================== */
    {
        uint8_t lims[64];
        memset(lims, 0, sizeof(lims));

        /* 76.1 拍照 M 档 (app=2, fam=0, mode=4, pp=0, lim=41/4): 16000..51200 (27..32) 不再被排他钳位回 12800 (26) */
        for (uint32_t u = 27u; u <= 32u; ++u) {
            TEST_ASSERT(g4optics_resolve_excl_active_iso(
                0x0502u, 26u, u, 2u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == u);
        }
        /* 76.2 拍照 32000 (30) 钳位对扩展高感 40000/51200 (31/32) 同样放行 */
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 30u, 32u, 2u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == 32u);

        /* 76.3 视频模式 (app=3, fam=1): 最高放行至 32000 (30)，超出则钳位到 30 */
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 30u, 3u, 1u, 12u, 0u, 41u, 6u, 0, 0, lims, 1) == 30u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 3u, 1u, 12u, 0u, 41u, 6u, 0, 0, lims, 1) == 30u);

        /* 76.4 冷启动恢复阶段 (app=0/1, fam=0, lim=0 或 41): 阻止启动早期把 0x07435f80 从 32 压回 26 */
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 0u, 0u, 4u, 0u, 0u, 0u, 0, 0, lims, 1) == 32u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 1u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == 32u);

        /* 76.5 合法排他与边界必须严格保留：非 0x502、AUTO(0)、PP!=0、用户上限、limits[cand]!=0、安全模式、回放/失配 */
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0503u, 26u, 32u, 2u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == 26u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 0u, 32u, 2u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == 0u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 2u, 0u, 4u, 1u, 41u, 4u, 0, 0, lims, 1) == 26u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 2u, 0u, 4u, 0u, 26u, 4u, 1, 0, lims, 1) == 26u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 30u, 2u, 0u, 4u, 0u, 29u, 4u, 1, 0, lims, 1) == 29u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 2u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 0) == 26u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 4u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == 26u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 32u, 2u, 1u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == 26u);
        lims[30] = 1u;
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 26u, 30u, 2u, 0u, 4u, 0u, 41u, 4u, 0, 0, lims, 1) == 26u);
        lims[30] = 0u;

        /* 76.6 低感排他解除：视频 ISO 100 (5) 放行，但显式用户下限保留 */
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 6u, 5u, 3u, 1u, 12u, 0u, 41u, 6u, 0, 0, lims, 1) == 5u);
        TEST_ASSERT(g4optics_resolve_excl_active_iso(
            0x0502u, 6u, 5u, 3u, 1u, 12u, 0u, 41u, 6u, 0, 1, lims, 1) == 6u);

        /* 76.7 运行时 BSS 读取验证：复现真机 BOOT.LOG 现场 (user=30, lim=41/4, app=2, fam=0, pp=0) */
        uintptr_t saved_base = g4optics_saved_app_base;
        g4optics_saved_app_base = (uintptr_t)fake_app;
        g4optics_set_unlock_emount(1);
        g4optics_saved_limit_mask = 0u;
        g4optics_saved_floor_mask = 0u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_ISO_SETTING_USER_OFF) = 30u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_APP_MODE_OFF) = 2u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_SHOOT_FAMILY_OFF) = 0u;
        *(uint32_t *)(fake_app + 0x0743c498u) = 4u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_PP_MODE_OFF) = 0u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_ISO_LIMIT_MAX_BSS_OFF) = 41u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_ISO_LIMIT_MIN_BSS_OFF) = 4u;
        fake_app[G4OPTICS_APPFW_ISO_LIMIT_ARR_OFF + 30u] = 0u;
        TEST_ASSERT(g4optics_filter_excl_active_iso_runtime(0x0502u, 26u) == 30u);
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_PP_MODE_OFF) = 1u;
        TEST_ASSERT(g4optics_filter_excl_active_iso_runtime(0x0502u, 26u) == 26u);
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_PP_MODE_OFF) = 0u;
        g4optics_saved_app_base = saved_base;
    }
    printf("[PASS 76] exclusion_manager ISO 排他钳位解除与边界回归测试通过\n");

    /* 77. 4e2b412 真机回归：首次冷启动伪 MEDIA_OUT 拦截、S1 松开对账与 libOb5 MsecTimdf 符号解析 */
    {
        g4pwr_reset_wake_orient_for_test();
        g4pwr_note_appfw_s1_state(1, 500ULL);
        TEST_ASSERT(g4pwr_should_reconcile_stuck_s1(900ULL, 800ULL, 1) == 0);
        TEST_ASSERT(g4pwr_should_reconcile_stuck_s1(1400ULL, 800ULL, 0) == 0);
        TEST_ASSERT(g4pwr_should_reconcile_stuck_s1(1400ULL, 800ULL, 1) == 1);
        TEST_ASSERT(g4pwr_is_s1_marked_down() == 0);

        void *mp = NULL, *mm = NULL, *mr = NULL;
        TEST_ASSERT(g4ui60_resolve_ws_mouse_syms(NULL, NULL, &mp, &mm, &mr) == 0);

        g4media_query_inout_fn_t old_q = g4media_custom_query_inout;
        uint32_t old_s1 = g4media_slot1_media_id;
        int old_ins = g_mock_sd_inserted;
        uint16_t old_dev = g_mock_real_dev_id;
        g4media_slot1_media_id = 0x1000u;
        g_mock_sd_inserted = 1;
        g_mock_real_dev_id = 0xd100u;
        g4media_custom_query_inout = mock_query_inout_g4;
        g4media_mpr_inflight_reset_for_test();
        TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 0, 0) == 1);
        TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 1, 0) == 0);
        TEST_ASSERT(g4media_should_swallow_spurious_media_out(2u, 0, 0) == 0);
        TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 0, 1) == 0);
        g_mock_sd_inserted = 0;
        TEST_ASSERT(g4media_should_swallow_spurious_media_out(1u, 0, 0) == 0);
        g_mock_sd_inserted = old_ins;
        g_mock_real_dev_id = old_dev;
        g4media_slot1_media_id = old_s1;
        g4media_custom_query_inout = old_q;
    }
    printf("[PASS 77] 首次冷启动伪 MEDIA_OUT 拦截与 S1 对账守卫回归测试通过\n");

    /* 78. #7/#8/#9/#10/#11/#12/#14/#15 综合回归测试 */
    {
        /* (a) #8 & #12 & #15: backup_menu_id -> runtime_menu_id 逆转换 + 98 项符号扩展 + FN ND 清洗 */
        uint32_t mock_map[0x500];
        for (uint32_t i = 0u; i < 0x500u; i++) mock_map[i] = 0x1000u + i;
        mock_map[0x18cu] = 0x0117u; /* WB */
        mock_map[0x0fau] = 0x00acu; /* Fn slot 8 */
        mock_map[0x16eu] = 0x00feu; /* ND Filter */
        mock_map[0x4bfu] = 0x0373u; /* Not Set */
        const uint32_t mock_bkids[4] = { 0x02cf040du, 0x02cf044bu, 0x02cf0457u, 0x02cf0443u };
        const g4backup_appfw_save_ent_t mock_stbl[2] = {
            { 0u, 0x02cf11e4u, 0u, 1u, 0u, 0u },
            { 0u, 0x02cf11eeu, 0u, 2u, 0u, 0u },
        };
        g4backup_set_menu_id_tables_for_test(mock_map, 0x500u, mock_bkids, 4u, mock_stbl, 2u);
        TEST_ASSERT(g4backup_is_fn_slot_bkid(0x02cf044bu) == 1);
        TEST_ASSERT(g4backup_is_fn_slot_bkid(0x02cf0457u) == 1);
        TEST_ASSERT(g4backup_is_fn_slot_bkid(0x02cf040du) == 0);
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf045du) == 1);
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf0c84u) == 1);
        TEST_ASSERT(g4backup_is_key_assignment(0x02cf0e23u) == 1);
        uint8_t s1_neg[1] = { 0xfeu }; /* -2 */
        uint8_t s2_neg[2] = { 0xf6u, 0xffu }; /* -10 */
        TEST_ASSERT((int32_t)g4backup_sign_extend_le(s1_neg, 1u) == -2);
        TEST_ASSERT((int32_t)g4backup_sign_extend_le(s2_neg, 2u) == -10);
        uint32_t conv_rt = 0u;
        TEST_ASSERT(g4backup_backup_to_runtime_menu_id_locked(0x0117u, &conv_rt) == 1 && conv_rt == 0x18cu);
        TEST_ASSERT(g4backup_backup_to_runtime_menu_id_locked(0x00acu, &conv_rt) == 1 && conv_rt == 0x0fau);
        TEST_ASSERT(g4backup_backup_to_runtime_menu_id_locked(0xdeadbeefu, &conv_rt) == 0);
        g4backup_set_menu_id_tables_for_test(NULL, 0u, NULL, 0u, NULL, 0u);

        /* (b) #7: NID 0x2037 byte[13] 触屏跟踪状态合成 */
        uint8_t n2037[14];
        memset(n2037, 0, sizeof(n2037));
        int trk_act = 0;
        n2037[9] = 1u; /* obj track ON, S1 not pressed -> touch tracking */
        TEST_ASSERT(g5_synthesize_nid_2037_tail(n2037, 13u, 0, &trk_act) == 3u && trk_act == 1);
        /* S1 half-press while touch tracking active -> stays 3 */
        TEST_ASSERT(g5_synthesize_nid_2037_tail(n2037, 13u, 1, &trk_act) == 3u && trk_act == 1);
        /* Tracking cancelled (obj=0) -> clears to 0 */
        n2037[9] = 0u;
        TEST_ASSERT(g5_synthesize_nid_2037_tail(n2037, 13u, 0, &trk_act) == 0u && trk_act == 0);
        /* Normal S1-initiated tracking (s1=1, trk_act=0) -> 1 (S1_CUSTOM_TRACKING) */
        n2037[9] = 1u;
        TEST_ASSERT(g5_synthesize_nid_2037_tail(n2037, 13u, 1, &trk_act) == 1u && trk_act == 0);

        /* (c) #11: 全屏触控 AF 有效区扩展 + Cokee 文案 */
        int32_t ax0 = 46, ax1 = 594, ay0 = 41, ay1 = 439;
        TEST_ASSERT(g4input_expand_af_enable_area(&ax0, &ax1, &ay0, &ay1, 0) == 0 && ax0 == 46);
        TEST_ASSERT(g4input_expand_af_enable_area(&ax0, &ax1, &ay0, &ay1, 1) == 1 &&
                    ax0 == 0 && ax1 == 640 && ay0 == 0 && ay1 == 480);
        /* 裁切内框不被破坏 */
        int32_t cx0 = 176, cx1 = 464, cy0 = 78, cy1 = 402;
        TEST_ASSERT(g4input_expand_af_enable_area(&cx0, &cx1, &cy0, &cy1, 1) == 0 && cx0 == 176);
        TEST_ASSERT(g4menu_lookup_custom_str(G4MENU_STRID_COKEE_TOUCH_FS_TITLE) != NULL);
        /* Cokee 原生供体 row 6 (0x0072 UI 60Hz) 与 row 7 (0x0073 全屏触控) 文案与回调校验 */
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0016u) != NULL &&
                    strstr(g4menu_lookup_custom_str(0x02ff0016u), "60Hz") != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0017u) != NULL &&
                    strstr(g4menu_lookup_custom_str(0x02ff0017u), "全屏触控") != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff0280u) != NULL &&
                    g4menu_lookup_custom_str(0x02ff0281u) != NULL);
        TEST_ASSERT(g4menu_lookup_custom_str(0x02ff02c0u) != NULL &&
                    g4menu_lookup_custom_str(0x02ff02c1u) != NULL);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x01c0u) == 1);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x01c1u) == 1);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x01c2u) == 1);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x01c3u) == 1);
        /* 第 3 层底层死区表 (0x03d53ad0) 跟随全屏触控实时开/关切换与原厂值还原 */
        int32_t rt_zero[6] = { 0, 0, 0, 0, 0, 0 };
        int32_t rt_saved[6] = { 0 };
        int rt_has_saved = 0;
        TEST_ASSERT(g4ui60_apply_touch_rect_for_buf(rt_zero, 1, &rt_has_saved, rt_saved) == 0 && rt_has_saved == 0);
        int32_t rt_fac[6] = { 16, 623, 12, 467, 8, 8 };
        TEST_ASSERT(g4ui60_apply_touch_rect_for_buf(rt_fac, 1, &rt_has_saved, rt_saved) == 1 && rt_has_saved == 1);
        TEST_ASSERT(rt_fac[0] == 0 && rt_fac[1] == 639 && rt_fac[2] == 0 && rt_fac[3] == 479 && rt_fac[4] == 0 && rt_fac[5] == 0);
        TEST_ASSERT(g4ui60_apply_touch_rect_for_buf(rt_fac, 0, &rt_has_saved, rt_saved) == -1);
        TEST_ASSERT(rt_fac[0] == 16 && rt_fac[1] == 623 && rt_fac[2] == 12 && rt_fac[3] == 467 && rt_fac[4] == 8 && rt_fac[5] == 8);
        TEST_ASSERT(g4ui60_apply_touch_rect_for_buf(rt_fac, 1, &rt_has_saved, rt_saved) == 1);
        TEST_ASSERT(rt_fac[0] == 0 && rt_fac[1] == 639 && rt_fac[2] == 0 && rt_fac[3] == 479 && rt_fac[4] == 0 && rt_fac[5] == 0);
        /* #11 硬件 LIRO 0x01010227 SetResourceTpMode 目标模式: 全屏触控 ON -> 0 (无边缘死区), OFF -> 1..4 */
        TEST_ASSERT(g4input_target_tp_mode(1, 0, 0u) == 0u);
        TEST_ASSERT(g4input_target_tp_mode(1, 1, 1u) == 0u);
        TEST_ASSERT(g4input_target_tp_mode(1, 1, 3u) == 0u);
        TEST_ASSERT(g4input_target_tp_mode(0, 0, 0u) == 1u);
        TEST_ASSERT(g4input_target_tp_mode(0, 1, 0u) == 1u);
        TEST_ASSERT(g4input_target_tp_mode(0, 1, 2u) == 2u);
        TEST_ASSERT(g4input_target_tp_mode(0, 1, 5u) == 1u);

        /* (c2) #13: HDMI 触摸对焦/Spot Focus 协议对齐 (冗余 PID 0x408b 丢弃 + PID 0x4122 13B->12B 缩容) */
        {
            int act408b = 0;
            uint8_t p408b[12] = { 5u, 0u, 0x8bu, 0x40u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
            TEST_ASSERT(g5_should_drop_redundant_pid_408b(p408b, 9u, &act408b) == 1 && act408b == 0);
            TEST_ASSERT(g5_should_drop_redundant_pid_408b(p408b, 20u, &act408b) == 1 && act408b == 0);
            p408b[8] = 1u; /* 真实 AF/MF 切换 ON 放行 */
            TEST_ASSERT(g5_should_drop_redundant_pid_408b(p408b, 9u, &act408b) == 0 && act408b == 1);
            p408b[8] = 0u; /* 真实 AF/MF 切换 OFF 放行一次 */
            TEST_ASSERT(g5_should_drop_redundant_pid_408b(p408b, 9u, &act408b) == 0 && act408b == 0);
            /* 紧接着重复 OFF(0) 再次拦截 */
            TEST_ASSERT(g5_should_drop_redundant_pid_408b(p408b, 9u, &act408b) == 1 && act408b == 0);
            /* 非 0x408b 包不误拦 */
            uint8_t p402a[10] = { 5u, 0u, 0x2au, 0x40u, 0u, 0u, 0u, 0u, 0u, 0u };
            TEST_ASSERT(g5_should_drop_redundant_pid_408b(p402a, 10u, &act408b) == 0 && act408b == 0);

            uint8_t p4122[20] = { 5u, 0u, 0x22u, 0x41u, 0u, 0u, 0u, 0u, 0x17u, 0x01u, 0xe3u, 0x00u, 0x01u };
            uint32_t nsz = 0u;
            TEST_ASSERT(g5_sanitize_pid_4122_refocus_inplace(p4122, 13u, &nsz) == 1 && nsz == 12u &&
                        p4122[12] == 0u && p4122[8] == 0x17u && p4122[9] == 0x01u && p4122[10] == 0xe3u);
            TEST_ASSERT(g5_sanitize_pid_4122_refocus_inplace(p4122, 12u, &nsz) == 0 && nsz == 12u);
            p4122[12] = 0x02u;
            TEST_ASSERT(g5_sanitize_pid_4122_refocus_inplace(p4122, 20u, &nsz) == 1 && nsz == 20u && p4122[12] == 0u);
            TEST_ASSERT(g5_sanitize_pid_4122_refocus_inplace(p4122, 20u, &nsz) == 0 && nsz == 20u);
        }

        /* (d) #9: 冷启动翻转屏霍尔传感器基线校准与物理边沿接管 */
        g4usb_panel_hall_reset_for_test();
        g4usb_panel_hall_init_from_g4_tp_dir(1, 1);
        int32_t hv = -1; int hlive = -1;
        TEST_ASSERT(g4usb_panel_hall_lookup(0x01bcu, &hv, &hlive) == 1 && hv == 1 && hlive == 0);
        TEST_ASSERT(g4usb_panel_hall_lookup(0x70ffu, &hv, &hlive) == 1 && hv == 1 && hlive == 0);
        TEST_ASSERT(g4usb_panel_hall_lookup(0x01bdu, &hv, &hlive) == 1 && hv == 0 && hlive == 0);
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 2) == 1);
        TEST_ASSERT(g4usb_panel_hall_lookup(0x01b4u, &hv, &hlive) == 1 && hv == 2 && hlive == 1);
        g4disp_osd_rot_state_t rot_st;
        g4disp_osd_rot_reset(&rot_st);
        TEST_ASSERT(g4disp_update_panel_flip_flags(&rot_st, 0x70ffu, 2) == 1 &&
                    (rot_st.flip_flags & G4DISP_PANEL_FLAG_FLIP_H) != 0u);
        g4usb_panel_hall_reset_for_test();

        /* (e) #10: 多并发 SDF reply QID 追踪 + dmm_free(0xFFFF) 免疫 */
        g4pwr_sdf_note_reply_qid(0x01cf60b4u);
        g4pwr_sdf_note_reply_qid(0x01cf60b5u);
        g4pwr_sdf_note_reply_qid(0x01cf60b2u);
        TEST_ASSERT(g4pwr_sdf_is_known_reply_qid(0x01cf60b4u) == 1);
        TEST_ASSERT(g4pwr_sdf_is_known_reply_qid(0x01cf60b5u) == 1);
        TEST_ASSERT(g4pwr_sdf_is_known_reply_qid(0x01cf60b2u) == 1);
        TEST_ASSERT(g4media_hook_dmm_close_and_free(0xffffu) == 0);

        /* (f) #14: 屏幕调暗态下半按 S1 立即解除调暗态，紧接全按 S2 不被误吞 */
        g4pwr_reset_wake_orient_for_test();
        __atomic_store_n(&g4pwr_panel_dimmed, 1u, __ATOMIC_RELEASE);
        int32_t st = 1; uint32_t prev_st = 0u, ex = 0u, rep = 0u; int trig = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(0u, 0x01f1u, &st, &prev_st, &ex, &rep, 0x2ecu, 5000ULL, &trig) == 0);
        TEST_ASSERT(__atomic_load_n(&g4pwr_panel_dimmed, __ATOMIC_ACQUIRE) == 0u);
        st = 1; trig = 0;
        TEST_ASSERT(g4pwr_filter_infra_ev_fields_slot(0u, 0x00a7u, &st, &prev_st, &ex, &rep, 0x2ecu, 5040ULL, &trig) == 0);
        g4pwr_reset_wake_orient_for_test();
    }
    printf("[PASS 78] #7-#15 全链路修复回归测试通过\n");

    /* =====================================================================
     * 测试 79: Module A — USB MSC DG5 /dev/mmca 容量探测与驱动接管生命周期
     * ===================================================================== */
    {
        const g4usb_msc_mmca_ops_t mops = {
            t79_mock_mmca_probe, t79_mock_mmca_open, t79_mock_mmca_close, t79_mock_mmca_sleep
        };
        g4usb_msc_set_mmca_ops(&mops);
        g4usb_set_mmca_safe_mode(0);

        /* (a) 初次 -ENXIO 重试 3 次 -> 拉起 mcmn_drv_open -> 二次容量探测成功并保持 OPEN */
        s_t79_probe_calls = s_t79_open_calls = s_t79_close_calls = s_t79_sleep_calls = 0;
        s_t79_mode = 0;
        TEST_ASSERT(g4usb_msc_prepare_mmca() == 0);
        TEST_ASSERT(s_t79_open_calls == 1 && s_t79_close_calls == 0);
        TEST_ASSERT(s_t79_probe_calls == 4 && s_t79_sleep_calls == 2);
        TEST_ASSERT(g4usb_msc_mmca_is_open() == 1);
        g4usb_msc_release_mmca("test_exit");
        TEST_ASSERT(s_t79_close_calls == 1 && g4usb_msc_mmca_is_open() == 0);
        /* 重复释放幂等 */
        g4usb_msc_release_mmca("test_dup");
        TEST_ASSERT(s_t79_close_calls == 1);

        /* (b) 驱动打开后容量仍失败 -> 自动释放句柄不泄漏 */
        s_t79_probe_calls = s_t79_open_calls = s_t79_close_calls = s_t79_sleep_calls = 0;
        s_t79_mode = 1;
        TEST_ASSERT(g4usb_msc_prepare_mmca() == -EINVAL);
        TEST_ASSERT(s_t79_open_calls == 1 && s_t79_close_calls == 1 && g4usb_msc_mmca_is_open() == 0);

        /* (c) 安全模式下完全旁路 */
        s_t79_probe_calls = s_t79_open_calls = 0;
        g4usb_set_mmca_safe_mode(1);
        TEST_ASSERT(g4usb_msc_prepare_mmca() == 0 && s_t79_probe_calls == 0 && s_t79_open_calls == 0);
        g4usb_set_mmca_safe_mode(0);
        g4usb_msc_set_mmca_ops(NULL);
    }
    printf("[PASS 79] Module A: USB MSC DG5 /dev/mmca 容量预检与驱动接管生命周期测试通过\n");

    /* =====================================================================
     * 测试 80: Module B — Movie Rec Start/Stop 提示音 (DG6_REC_VOL / PLAY / GATE)
     * ===================================================================== */
    {
        uint8_t req_vol[12] = { 0x04u, 0x20u, 0x04u, 0x02u, 0x0cu, 0x00u, 0u, 0u, 0u, 5u, 0u, 0u };
        uint8_t slot = 0u, raw_v = 0xffu;
        /* slot=5 raw_vol=0 未静音未落盘 -> 触发回退 */
        TEST_ASSERT(g5_audio_rec_vol_should_fallback(req_vol, 12u, 1u, 1u, 0, &slot, &raw_v) == 1 &&
                    slot == 5u && raw_v == 0u);
        /* slot=6 同样触发 */
        req_vol[9] = 6u;
        TEST_ASSERT(g5_audio_rec_vol_should_fallback(req_vol, 12u, 0u, 0u, 0, &slot, &raw_v) == 1 &&
                    slot == 6u && raw_v == 0u);
        /* 已落盘 0x02cf12c4 或静音或 audio_sig>1 或 raw_vol!=0 -> 不回退 */
        TEST_ASSERT(g5_audio_rec_vol_should_fallback(req_vol, 12u, 1u, 1u, 1, &slot, &raw_v) == 0 && slot == 6u);
        TEST_ASSERT(g5_audio_rec_vol_should_fallback(req_vol, 12u, 2u, 1u, 0, &slot, &raw_v) == 0);
        TEST_ASSERT(g5_audio_rec_vol_should_fallback(req_vol, 12u, 1u, 2u, 0, &slot, &raw_v) == 0);
        req_vol[8] = 2u;
        TEST_ASSERT(g5_audio_rec_vol_should_fallback(req_vol, 12u, 1u, 1u, 0, &slot, &raw_v) == 0 && raw_v == 2u);
        /* 非录像槽位 (slot=4 AF beep) 忽略 */
        req_vol[8] = 0u; req_vol[9] = 4u;
        TEST_ASSERT(g5_audio_rec_vol_should_fallback(req_vol, 12u, 1u, 1u, 0, &slot, &raw_v) == 0 && slot == 0u);

        /* DG6_REC_PLAY (cmd=0x0203, len=16, slot=req[10] in {5,6}, op=req[8]) */
        uint8_t req_play[16] = { 0x04u, 0x20u, 0x03u, 0x02u, 0x10u, 0x00u, 0u, 0u, 1u, 0u, 5u, 0u, 0u, 0u, 0u, 0u };
        uint8_t op = 0u;
        TEST_ASSERT(g5_audio_rec_play_parse(req_play, 16u, &slot, &op) == 1 && slot == 5u && op == 1u);
        req_play[10] = 6u; req_play[8] = 0u;
        TEST_ASSERT(g5_audio_rec_play_parse(req_play, 16u, &slot, &op) == 1 && slot == 6u && op == 0u);
        req_play[10] = 4u;
        TEST_ASSERT(g5_audio_rec_play_parse(req_play, 16u, &slot, &op) == 0);

        /* DG6_REC 兜底门控判定 */
        TEST_ASSERT(g5_audio_rec_beep_gate(2u, 1u, 1u, 3u, 0, 0, 0u) == 1); /* Movie 模式正常 */
        TEST_ASSERT(g5_audio_rec_beep_gate(3u, 0u, 1u, 5u, 0, 1, 1u) == 1); /* S&Q 模式 vol=5 未落盘 */
        TEST_ASSERT(g5_audio_rec_beep_gate(3u, 0u, 1u, 5u, 1, 1, 1u) == 0); /* vol=5 且用户显式静音 */
        TEST_ASSERT(g5_audio_rec_beep_gate(1u, 1u, 1u, 3u, 0, 0, 0u) == 0); /* 非录像模式 (回放/其它) */
        TEST_ASSERT(g5_audio_rec_beep_gate(2u, 2u, 1u, 3u, 0, 0, 0u) == 0); /* audio_sig 关 */
        TEST_ASSERT(g5_audio_rec_beep_gate(2u, 1u, 2u, 3u, 0, 0, 0u) == 0); /* 静音模式开 */
        TEST_ASSERT(g5_audio_rec_beep_gate(2u, 1u, 1u, 3u, 0, 1, 0u) == 0); /* 0x02cf1013 明确关 */
    }
    printf("[PASS 80] Module B: 录像提示音 DG6_REC_VOL / DG6_REC_PLAY / 门控逻辑测试通过\n");

    /* =====================================================================
     * 测试 81: Module C — PrFILE2 A:/ 12目录多扩展名 LUT 扫描与流式读取
     * ===================================================================== */
    {
        /* 构造两份内存包：A:/ZVP/01_cine.zpl (ZPLOOK01 v1 2604B, 2款) 和 A:/PRIVATE/SONY/PRO/LUT/02_pro.zvl (ZVLOOK01 v2, 1款) */
        memset(s_t81_pf2_f1, 0, sizeof(s_t81_pf2_f1));
        memset(s_t81_pf2_f2, 0, sizeof(s_t81_pf2_f2));
        memcpy(s_t81_pf2_f1, "ZPLOOK01", 8u);
        g4media_wr32(s_t81_pf2_f1 + 8u, 1u);
        g4media_wr32(s_t81_pf2_f1 + 12u, 2u);
        g4media_wr32(s_t81_pf2_f1 + 16u, G4LIRO_ZPLOOK_ENTRY_V1_CRC);
        static const uint8_t k_exps81[9] = { 2u, 2u, 3u, 4u, 4u, 4u, 4u, 3u, 3u };
        for (uint32_t i = 0u; i < 2u; i++) {
            uint8_t *e = s_t81_pf2_f1 + G4LIRO_ZPLOOK_HDR_SIZE + (size_t)i * G4LIRO_ZPLOOK_ENTRY_V1_CRC;
            (void)snprintf((char *)e, 32u, "pf2-zp-%u", (unsigned)(i + 1u));
            (void)snprintf((char *)(e + 32u), 64u, "PF2 Cine %u", (unsigned)(i + 1u));
            g4media_wr32(e + 112u, 0x0fu);
            int16_t d = (int16_t)(1080 + (int)i * 20);
            e[120u] = (uint8_t)(d & 0xff); e[121u] = (uint8_t)((d >> 8) & 0xff);
            e[128u] = (uint8_t)(d & 0xff); e[129u] = (uint8_t)((d >> 8) & 0xff);
            e[136u] = (uint8_t)(d & 0xff); e[137u] = (uint8_t)((d >> 8) & 0xff);
            memcpy(e + 138u, e + 120u, 18u);
            e[188u] = 32u; e[189u] = 32u; e[190u] = 1u;
            memcpy(e + 2580u, k_exps81, 9u);
            memcpy(e + 2589u, k_exps81, 9u);
            g4media_wr32(e + 2600u, g4liro_crc32(e, 2600u));
        }
        g4media_wr32(s_t81_pf2_f1 + sizeof(s_t81_pf2_f1) - 4u, g4liro_crc32(s_t81_pf2_f1, sizeof(s_t81_pf2_f1) - 4u));

        memcpy(s_t81_pf2_f2, "ZVLOOK01", 8u);
        g4media_wr32(s_t81_pf2_f2 + 8u, 2u);
        g4media_wr32(s_t81_pf2_f2 + 12u, 1u);
        g4media_wr32(s_t81_pf2_f2 + 16u, G4LIRO_ZVLOOK_ENTRY_V2);
        {
            uint8_t *e = s_t81_pf2_f2 + G4LIRO_ZVLOOK_HDR_SIZE;
            (void)snprintf((char *)e, 32u, "pf2-zv-1");
            (void)snprintf((char *)(e + 32u), 64u, "PF2 Pro LUT");
            g4media_wr32(e + 100u, 1u);
            int16_t d = 1150;
            e[112u] = (uint8_t)(d & 0xff); e[113u] = (uint8_t)((d >> 8) & 0xff);
            e[120u] = (uint8_t)(d & 0xff); e[121u] = (uint8_t)((d >> 8) & 0xff);
            e[128u] = (uint8_t)(d & 0xff); e[129u] = (uint8_t)((d >> 8) & 0xff);
            for (uint32_t g = 0u; g < 96u; g++) {
                g4media_wr32(e + 148u + g * 4u, (g * 1023u) / 95u);
            }
            g4media_wr32(e + G4LIRO_ZVLOOK_ENTRY_V2 - 4u, g4liro_crc32(e, G4LIRO_ZVLOOK_ENTRY_V2 - 4u));
        }
        g4media_wr32(s_t81_pf2_f2 + sizeof(s_t81_pf2_f2) - 4u, g4liro_crc32(s_t81_pf2_f2, sizeof(s_t81_pf2_f2) - 4u));

        const g4liro_pf2_ops_t pf2_ops = {
            t81_mock_pf2_mounted, t81_mock_pf2_find_first, t81_mock_pf2_find_next,
            t81_mock_pf2_open, t81_mock_pf2_read, t81_mock_pf2_close
        };
        g4liro_set_pf2_ops(&pf2_ops);
        g4liro_packs_reset_for_test();

        /* A: 未挂载时返回 -EAGAIN 且不清空内置组 */
        s_t81_pf2_mounted = 0;
        TEST_ASSERT(g4liro_scan_pf2_packs() == -EAGAIN && g4liro_pack_get_grp_cnt() == 1);

        /* A: 已挂载 -> 命中 *.ZPL* 回退与 PRIVATE/SONY/PRO/LUT 并跳过目录项 */
        s_t81_pf2_mounted = 1;
        TEST_ASSERT(g4liro_scan_pf2_packs() == 3);
        TEST_ASSERT(g4liro_pack_get_grp_cnt() == 3);
        TEST_ASSERT(g4liro_pack_get_look_cnt(1) == 2 && strcmp(g4liro_pack_get_look_name(1, 1), "PF2 Cine 2") == 0);
        TEST_ASSERT(g4liro_pack_get_look_cnt(2) == 1 && strcmp(g4liro_pack_get_look_name(2, 0), "PF2 Pro LUT") == 0);

        /* 切换并流式读取 A:/ 滤镜条目（零 /mnt/sd 依赖） */
        (void)g4liro_pack_set_group(1);
        TEST_ASSERT(g_g4liro_presets[0].photo_mat[0] == 1080 && g_g4liro_presets[1].photo_mat[0] == 1100);
        (void)g4liro_pack_set_group(2);
        TEST_ASSERT(g_g4liro_presets[0].photo_mat[0] == 1150);
        TEST_ASSERT(strcmp(g_g4liro_presets[0].name, "PF2 Pro LUT") == 0);
        g4liro_packs_reset_for_test();
        g4liro_set_pf2_ops(NULL);
    }
    printf("[PASS 81] Module C: PrFILE2 A:/ 12目录多扩展名 LUT 扫描与流式读取测试通过\n");

    /* =====================================================================
     * 测试 82: Module D — 四点触摸边缘线性校准 (DG7-TP) 与 Cokee 第 12 项供体
     * ===================================================================== */
    {
        const char *tp_bin = "/tmp/test_dg2tp_82.bin";
        const char *tp_tmp = "/tmp/test_dg2tp_82.tmp";
        (void)unlink(tp_bin);
        (void)unlink(tp_tmp);
        g4input_tp_cal_reset_state_for_test(tp_bin, tp_tmp);

        /* (a) 默认未校准严格为 (0,0,0,0) 恒等映射，绝不覆盖 SetResourceTpMode(0) */
        TEST_ASSERT(g4input_tp_cal_get_packed() == 0u);
        TEST_ASSERT(strcmp(g4input_tp_cal_get_title(1000ULL), "触摸校准·待校准") == 0);

        /* (b) 分段线性边缘拉伸：中心 [64..191] 零漂移，边缘 [0..inset] 夹零，[inset..63] 线性伸展 */
        TEST_ASSERT(g4input_tp_cal_remap_axis(128u, 12u, 16u) == 128u);
        TEST_ASSERT(g4input_tp_cal_remap_axis(64u, 12u, 16u) == 64u);
        TEST_ASSERT(g4input_tp_cal_remap_axis(191u, 12u, 16u) == 191u);
        TEST_ASSERT(g4input_tp_cal_remap_axis(10u, 12u, 16u) == 0u);
        TEST_ASSERT(g4input_tp_cal_remap_axis(12u, 12u, 16u) == 0u);
        TEST_ASSERT(g4input_tp_cal_remap_axis(245u, 12u, 16u) == 255u);
        TEST_ASSERT(g4input_tp_cal_remap_axis(38u, 12u, 16u) == 32u); /* (38-12)*64/52 = 32 */
        TEST_ASSERT(g4input_tp_cal_combine_pair(10u, 14u) == 12u);    /* diff=4 <= 14 -> avg */
        TEST_ASSERT(g4input_tp_cal_combine_pair(10u, 26u) == 26u);    /* diff=16 in 15..18 -> max */
        TEST_ASSERT(g4input_tp_cal_combine_pair(5u, 30u) == 0xffu);   /* diff=25 > 18 -> reject */

        /* (c) 乱序四角采点（先右下、再左上、再左下、再右上）-> 原子落盘并立即生效 */
        g4input_tp_cal_arm(1000ULL);
        TEST_ASSERT(g4input_tp_cal_is_armed() == 1);
        TEST_ASSERT(strcmp(g4input_tp_cal_get_title(1010ULL), "触摸校准·请补点") == 0);
        int dirty = 0;
        /* dir0=1, dir1=1: logical == raw */
        uint32_t corners[4][2] = {
            { 243u, 241u }, /* BR: R=12, B=14 */
            {  10u,  12u }, /* TL: L=10, T=12 */
            {  12u, 245u }, /* BL: L=12, B=10 */
            { 241u,  14u }, /* TR: R=14, T=14 */
        };
        for (int c = 0; c < 4; ++c) {
            uint64_t t_dn = 2000ULL + (uint64_t)c * 500ULL;
            uint32_t p_dn[4] = { 0x01000000u, (corners[c][0] << 16u) | corners[c][1], 1u, 0u };
            uint32_t p_up[4] = { 0x01000000u, (corners[c][0] << 16u) | corners[c][1], 0u, 0u };
            (void)g4input_tp_cal_process_pkt(p_dn, 1u, 1u, 0, t_dn, &dirty);
            (void)g4input_tp_cal_process_pkt(p_up, 1u, 1u, 0, t_dn + 120ULL, &dirty);
            TEST_ASSERT(dirty == 1);
            if (c == 0) TEST_ASSERT(strcmp(g4input_tp_cal_get_title(t_dn + 150ULL), "触摸校准·1/4") == 0);
            if (c == 1) TEST_ASSERT(strcmp(g4input_tp_cal_get_title(t_dn + 150ULL), "触摸校准·2/4") == 0);
            if (c == 2) TEST_ASSERT(strcmp(g4input_tp_cal_get_title(t_dn + 150ULL), "触摸校准·缺右上") == 0);
        }
        /* 四角采满：L=(10+12+1)/2=11, R=(12+14+1)/2=13, T=(12+14+1)/2=13, B=(14+10+1)/2=12 */
        TEST_ASSERT(g4input_tp_cal_is_armed() == 0);
        TEST_ASSERT(g4input_tp_cal_get_packed() == (11u | (13u << 8u) | (13u << 16u) | (12u << 24u)));
        TEST_ASSERT(strcmp(g4input_tp_cal_get_title(5000ULL), "触摸校准·已校准") == 0);

        /* 验证实时重映射与重启重新加载 dg2tp.bin */
        uint32_t pkt_edge[4] = { 0x01000000u, (11u << 16u) | 243u, 1u, 0u };
        TEST_ASSERT(g4input_tp_cal_process_pkt(pkt_edge, 1u, 1u, 0, 5100ULL, &dirty) == 1);
        TEST_ASSERT((pkt_edge[1] >> 16u) == 0u && (pkt_edge[1] & 0xffu) == 255u);
        uint32_t pkt_mid[4] = { 0x01000000u, (128u << 16u) | 128u, 1u, 0u };
        TEST_ASSERT(g4input_tp_cal_process_pkt(pkt_mid, 1u, 1u, 0, 5200ULL, &dirty) == 0 &&
                    pkt_mid[1] == ((128u << 16u) | 128u));

        g4input_tp_cal_reset_state_for_test(tp_bin, tp_tmp);
        TEST_ASSERT(g4input_tp_cal_get_packed() == (11u | (13u << 8u) | (13u << 16u) | (12u << 24u)));
        TEST_ASSERT(strcmp(g4input_tp_cal_get_title(6000ULL), "触摸校准·已校准") == 0);

        /* (d) 45s 超时进入 未完成，Cokee 第 12 项供体 (0x01d4 / 0x07af / 0x07b0) 动态文案与分发 */
        g4input_tp_cal_arm(10000ULL);
        TEST_ASSERT(strcmp(g4input_tp_cal_get_title(60000ULL), "触摸校准·未完成") == 0);
        TEST_ASSERT(g4input_tp_cal_is_armed() == 0);

        s_t82_act = -1;
        g4menu_cokee_ops_t old_ops82 = g4menu_cokee_ops;
        g4menu_cokee_ops_t ops82 = old_ops82;
        ops82.get_tp_cal_title  = t82_mock_title;
        ops82.get_tp_cal_armed  = t82_mock_armed;
        ops82.set_tp_cal_action = t82_mock_set;
        g4menu_set_cokee_ops(&ops82);
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff0018u), "触摸校准·未完成") == 0);
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff0028u), "横屏点齐四角，顺序不限") == 0);
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff0300u), "取消") == 0);
        TEST_ASSERT(strcmp(g4menu_lookup_custom_str(0x02ff0301u), "开始校准") == 0);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x07b0u) == 1 && s_t82_act == 1 && g4input_tp_cal_is_armed() == 1);
        TEST_ASSERT(g4menu_cokee_dispatch_cid(0x07afu) == 1 && s_t82_act == 0 && g4input_tp_cal_is_armed() == 0);
        g4menu_set_cokee_ops(&old_ops82);

        g4input_tp_cal_reset_default();
        TEST_ASSERT(g4input_tp_cal_get_packed() == 0u && access(tp_bin, F_OK) != 0);
        (void)unlink(tp_bin);
        (void)unlink(tp_tmp);
    }
    printf("[PASS 82] Module D: 四点触摸校准 (DG7-TP) 与 Cokee 第 12 项供体测试通过\n");

    /* =====================================================================
     * 测试 83: Batch 1-3 真机 11 项问题综合回归测试
     *   (a) 4K 亮度降暗标志清除 (set_lcd_brightness_ipc +0x10 -> 0)
     *   (b) 4K24 HDMI 帧率归整 (o_frame_qfhd -> 0x1f AUTO) + VDF 0x0117 预黑名单
     *   (c) 视频跟踪取消按钮 (NID 0x20b5 联动 0x2037 b13=3) + HDMI AF 16:9 Y 坐标压缩
     *   (d) 索尼官方 App StartFunctionCmd 模式表 [5]: 4 -> 1
     *   (e) 翻转屏 8 槽物理霍尔初始化 + 自拍开机 OSD 基线反锚 + 扣盖检测
     *   (f) UI60 持续帧步进/实时开关与偶发触摸卡死 button_down_mask 自愈
     * ===================================================================== */
    {
        /* (a) 视频模式亮度降暗限制清除 (+0x0c 与 +0x10 同步清零) */
        uint8_t lcd_req[24], lcd_out[24];
        memset(lcd_req, 0, sizeof(lcd_req));
        memset(lcd_out, 0, sizeof(lcd_out));
        lcd_req[0x00] = 1u; /* MANUAL */
        lcd_req[0x04] = 4u; /* +2 */
        lcd_req[0x0c] = 1u; /* Movie 热功耗降暗标志 */
        lcd_req[0x10] = 1u; /* QFHD/HFR 降暗生效标志 */
        lcd_req[0x14] = 2u; /* 上限 0 */
        TEST_ASSERT(g4optics_sanitize_lcd_brightness_req(lcd_req, lcd_out, 0) == 0);
        TEST_ASSERT(g4optics_sanitize_lcd_brightness_req(lcd_req, lcd_out, 1) == 1 &&
                    lcd_out[0x0c] == 0u && lcd_out[0x10] == 0u);
        TEST_ASSERT(g4optics_sanitize_lcd_brightness_req(lcd_out, lcd_req, 1) == 0);

        /* (b) 4K24 HDMI 帧率修正 (四代合法 0x0b 24p，并清洗残留非法 0x1f -> 0x0f) & VDF 0x0117 预置黑名单 */
        uint32_t hin[13], hin_adj[13], hout[4];
        memset(hin, 0, sizeof(hin));
        memset(hout, 0, sizeof(hout));
        hin[0] = 3u; hin[5] = 2u; hin[6] = 11u; hin[11] = 0x1fu; /* Movie + 4K + 24p + 污染 0x1f */
        TEST_ASSERT(g5_prepare_hdmi_frate_in(hin, hin_adj) == 1 &&
                    hin_adj[11] == 0x0fu && ((const uint8_t *)hin_adj)[0x1cu] == 1u);
        hout[1] = 0x13u; hout[2] = 0x0fu;       /* 原厂 fp==0 残留 30p */
        uint32_t oq = 0u;
        TEST_ASSERT(g5_fix_hdmi_4k24_framerate_out(hin_adj, hout, &oq) == 1 && oq == 0x0fu && hout[2] == 0x0bu);
        TEST_ASSERT(g5_fix_hdmi_4k24_framerate_out(hin_adj, hout, &oq) == 0 && hout[2] == 0x0bu);
        hin_adj[6] = 15u; hout[2] = 0x1fu;      /* 4K30 / HD 清洗残留 0x1f -> 0x0f */
        TEST_ASSERT(g5_fix_hdmi_4k24_framerate_out(hin_adj, hout, &oq) == 1 && oq == 0x1fu && hout[2] == 0x0fu);
        TEST_ASSERT(g5_fix_hdmi_4k24_framerate_out(hin_adj, hout, &oq) == 0 && hout[2] == 0x0fu);
        (void)g4isp_vdf_bl_add(G4ISP_CMD_VDF_SET_HDMI_EX);
        TEST_ASSERT(g4isp_vdf_bl_contains(G4ISP_CMD_VDF_SET_HDMI_EX) == 1);

        /* (c) 视频跟踪取消按钮 + HDMI AF Y 坐标压缩 */
        uint8_t n2037[14];
        memset(n2037, 0, sizeof(n2037));
        n2037[0] = 6u; n2037[2] = 0x37u; n2037[3] = 0x20u;
        int trk_mv = 0;
        TEST_ASSERT(g5_synthesize_nid_2037_tail_ex(n2037, 13u, 0, 1, &trk_mv) == 3u && trk_mv == 1);
        TEST_ASSERT(g5_synthesize_nid_2037_tail_ex(n2037, 13u, 0, 0, &trk_mv) == 0u && trk_mv == 0);

        uint8_t p4065[12] = { 5u, 0u, 0x65u, 0x40u, 0u, 0u, 0u, 0u, 0xbfu, 0x01u, 0x73u, 0x01u }; /* (447, 371) */
        uint16_t oy = 0u, ny = 0u;
        TEST_ASSERT(g5_fix_hdmi_af_coord_inplace(p4065, 12u, 0x4065u, 0, 1, &oy, &ny) == 0);
        TEST_ASSERT(g5_fix_hdmi_af_coord_inplace(p4065, 12u, 0x4065u, 1, 0, &oy, &ny) == 0);
        TEST_ASSERT(g5_fix_hdmi_af_coord_inplace(p4065, 12u, 0x4065u, 1, 1, &oy, &ny) == 1 &&
                    oy == 371u && ny == 340u && g5_ipc_u16le(&p4065[10]) == 340u);
        uint8_t p4122_c[12] = { 5u, 0u, 0x22u, 0x41u, 0u, 0u, 0u, 0u, 0xffu, 0xffu, 0xffu, 0xffu };
        TEST_ASSERT(g5_fix_hdmi_af_coord_inplace(p4122_c, 12u, 0x4122u, 1, 1, &oy, &ny) == 0);

        /* (d) 8 槽物理霍尔初始化（扣合 / 自拍开机）+ 自拍首帧基线反锚 */
        g4usb_panel_hall_reset_for_test();
        int32_t hw_closed[G4USB_PANEL_HALL_SLOTS] = { 4, 1, 0, 1, 0, 0, 0, 0 };
        uint8_t hv_closed[G4USB_PANEL_HALL_SLOTS] = { 1, 1, 1, 1, 0, 0, 0, 0 };
        TEST_ASSERT(g4usb_panel_hall_init_from_hw_levels(hw_closed, hv_closed, 1, 1) == 4);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 1 && g4usb_panel_hall_is_selfie() == 0);

        g4usb_panel_hall_reset_for_test();
        int32_t hw_selfie[G4USB_PANEL_HALL_SLOTS] = { 2, 0, 0, 1, 0, 0, 0, 1 };
        uint8_t hv_selfie[G4USB_PANEL_HALL_SLOTS] = { 1, 1, 1, 1, 0, 0, 0, 1 };
        TEST_ASSERT(g4usb_panel_hall_init_from_hw_levels(hw_selfie, hv_selfie, 1, 1) == 5);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 0 && g4usb_panel_hall_is_selfie() == 1);

        g4disp_osd_rot_state_t rself;
        g4disp_osd_rot_reset(&rself);
        int rchg = 0;
        uint32_t d0 = g4disp_compute_osd_desc5_ex(&rself, 0x12340000u, 1, 1, &rchg);
        /* 自拍开机 raw=0 -> baseline=3 -> out_rot=3 (翻转 180°，不再倒置) */
        TEST_ASSERT((d0 & 3u) == 3u && rself.baseline_rot == 3u && rchg == 1);
        /* 掰回正向 raw=3 -> out_rot=0 */
        uint32_t d1 = g4disp_compute_osd_desc5_ex(&rself, 0x12340003u, 1, 0, &rchg);
        TEST_ASSERT((d1 & 3u) == 0u && rchg == 1);
        g4usb_panel_hall_reset_for_test();

        /* (f) UI60 实时开关恢复 [ws+0x4b0]=1 & 偶发触摸卡死自愈 */
        uint32_t ws83[0x600u / 4u];
        memset(ws83, 0, sizeof(ws83));
        uint8_t *wsp = (uint8_t *)ws83;
        *(uint32_t *)(wsp + 0x4b0u) = 2u;
        TEST_ASSERT(g4ui60_apply_ws_frame_step(wsp, 1) == 1 && *(uint32_t *)(wsp + 0x4b0u) == 0u);
        TEST_ASSERT(g4ui60_apply_ws_frame_step(wsp, 0) == 1 && *(uint32_t *)(wsp + 0x4b0u) == 1u);

        *(uint32_t *)(wsp + 0x4e0u) = 1u; /* 模拟丢抬手导致 slot 0 button_down_mask 卡死 */
        uint64_t last_t = 1000ULL;
        TEST_ASSERT(g4ui60_recover_stuck_ws_slot(wsp, 0u, 2000ULL, &last_t) == 0 && *(uint32_t *)(wsp + 0x4e0u) == 1u);
        TEST_ASSERT(g4ui60_recover_stuck_ws_slot(wsp, 0u, 6000ULL, &last_t) == 1 && *(uint32_t *)(wsp + 0x4e0u) == 0u &&
                    *(int16_t *)(wsp + 0x4dcu) == (int16_t)0x7fff);
    }
    printf("[PASS 83] Batch 1-3 真机 11 项问题综合回归测试通过\n");

    /* =====================================================================
     * 测试 84: eac97a3 真机 7 项回归修复全覆盖验证
     *   (1) 触控四角校准放宽阈值 (inset<56, drift<=24) + 单角 cal_ev=1 / 满四角 cal_ev=2 / 非角点 cal_ev=-1
     *   (2) ZV-E10 真机双霍尔真值表 (7103=正反, 7102=贴机背, 0x7100 模式键排除) + 0x01cff80c 合盖仅息屏不关机
     *   (3) UI 60Hz 全部 6 处触控去节流与 80ms 页签动画双向热切换 (开启 <-> 恢复原厂)
     *   (4) 视频模式 sequence_set_monitor_brightness (+0x104/+0x10c/+0x110) 全部解禁
     *   (5) 视频模式跟踪取消 NID 0x20b5 (9B) 与 PID 0x4122 (0xffff,0xffff) 取消消息构造
     *   (6) Creators' App: RegistBoardInfo StubBoard 补丁 + BLE event=18 need_rsp(+0x26d) 与 EE04->EE01->EE03 桥接
     * ===================================================================== */
    {
        /* (1) 放宽后的四角校准阈值与蜂鸣事件码 */
        const char *tp84_bin = "/tmp/test_dg2tp_84.bin";
        const char *tp84_tmp = "/tmp/test_dg2tp_84.tmp";
        (void)unlink(tp84_bin);
        (void)unlink(tp84_tmp);
        g4input_tp_cal_reset_state_for_test(tp84_bin, tp84_tmp);
        g4input_tp_cal_arm(1000ULL);
        int dirty84 = 0, ev84 = 0;
        /* 中心点击应返回 cal_ev = -1 (rejected: not_in_corner) */
        uint32_t p_mid_dn[4] = { 0x01000000u, (128u << 16u) | 128u, 1u, 0u };
        uint32_t p_mid_up[4] = { 0x01000000u, (128u << 16u) | 128u, 0u, 0u };
        (void)g4input_tp_cal_process_pkt_ex(p_mid_dn, 1u, 1u, 0, 1100ULL, &dirty84, &ev84);
        (void)g4input_tp_cal_process_pkt_ex(p_mid_up, 1u, 1u, 0, 1200ULL, &dirty84, &ev84);
        TEST_ASSERT(ev84 == -1 && g4input_tp_cal_is_armed() == 1);

        /* 放宽区 (inset=48 < 56, drift=18 <= 24) 四角采点: 1..3 返回 ev=1, 第 4 角返回 ev=2 */
        uint32_t c84[4][2] = { { 48u, 46u }, { 208u, 45u }, { 209u, 210u }, { 47u, 209u } };
        for (int ci = 0; ci < 4; ++ci) {
            uint64_t ts = 2000ULL + (uint64_t)ci * 400ULL;
            uint32_t dn[4] = { 0x01000000u, (c84[ci][0] << 16u) | c84[ci][1], 1u, 0u };
            uint32_t mv[4] = { 0x01000000u, ((c84[ci][0] + 16u) << 16u) | (c84[ci][1] + 14u), 2u, 0u };
            uint32_t up[4] = { 0x01000000u, ((c84[ci][0] + 16u) << 16u) | (c84[ci][1] + 14u), 0u, 0u };
            (void)g4input_tp_cal_process_pkt_ex(dn, 1u, 1u, 0, ts, &dirty84, &ev84);
            (void)g4input_tp_cal_process_pkt_ex(mv, 1u, 1u, 0, ts + 40ULL, &dirty84, &ev84);
            (void)g4input_tp_cal_process_pkt_ex(up, 1u, 1u, 0, ts + 90ULL, &dirty84, &ev84);
            TEST_ASSERT(ev84 == ((ci < 3) ? 1 : 2));
        }
        TEST_ASSERT(g4input_tp_cal_is_armed() == 0 && g4input_tp_cal_get_packed() != 0u);
        g4input_tp_cal_reset_default();
        (void)unlink(tp84_bin);
        (void)unlink(tp84_tmp);

        /* (2) ZV-E10 真机四霍尔 3-bit 真值表 (70ff = (7104<<2)|(7102<<1)|7103) & 0x7100 模式键隔离 */
        g4usb_panel_hall_reset_for_test();
        TEST_ASSERT(g4usb_panel_hall_slot_from_code(0x7100u) == -1 &&
                    g4usb_panel_hall_slot_from_code(0x01c0u) == -1);
        /* 贴合机背正向: 7104=0, 7103=1, 7102=0 -> posture=1, selfie=0, closed=0 */
        int32_t hw_rear[G4USB_PANEL_HALL_SLOTS] = { 0, 0, 1, 0, 0, 0, 0, 0 };
        uint8_t hv_pair[G4USB_PANEL_HALL_SLOTS] = { 0, 1, 1, 1, 0, 0, 0, 0 };
        TEST_ASSERT(g4usb_panel_hall_init_from_hw_levels(hw_rear, hv_pair, 1, 1) == 3);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 0 && g4usb_panel_hall_is_closed() == 0);
        /* 侧翻展开正向朝向摄影师: 7103: 1->0 (7102=0, 7104=0) -> posture=0, selfie=0, closed=0 */
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x7103u, 0) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 0 && g4usb_panel_hall_is_closed() == 0);
        /* 侧翻自拍 180°: 7102: 0->1 (7103=0, 7104=0) -> posture=2, selfie=1, closed=0 (绝不误判为 closed!) */
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x7102u, 1) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 1 && g4usb_panel_hall_is_closed() == 0);
        /* 扣合面朝内: 7104: 0->1 -> posture=6/4, closed=1, selfie=0 */
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x7104u, 1) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 1 && g4usb_panel_hall_is_selfie() == 0);
        /* get_input_status 绝不覆盖原厂合法 0 电平，仅校准 0x7fffffff/err!=0 */
        uint32_t gis_ok0[2] = { 0u, 0u };
        (void)g4usb_hook_appfw_get_input_status(gis_ok0, 0x01bdu);
        TEST_ASSERT(gis_ok0[0] == 0u);
        uint32_t gis_uninit[2] = { 0x7fffffffu, 0u };
        (void)g4usb_hook_appfw_get_input_status(gis_uninit, 0x01bdu);
        TEST_ASSERT(gis_uninit[0] == 1u);
        g4usb_panel_hall_reset_for_test();

        static const uint8_t lid_orig[8] = { 0x6fu, 0xf0u, 0x00u, 0x43u, 0x9du, 0x42u, 0x05u, 0xd0u };
        static const uint8_t lid_pat[8]  = { 0x00u, 0x24u, 0x00u, 0xbfu, 0x00u, 0xbfu, 0x05u, 0xe0u };
        memcpy(fake_app + G4PWR_APPFW_OFF_LID_CLOSE_POLICY, lid_orig, 8u);
        TEST_ASSERT(g4pwr_patch_lid_close_no_shutdown(base) == 1);
        TEST_ASSERT(memcmp(fake_app + G4PWR_APPFW_OFF_LID_CLOSE_POLICY, lid_pat, 8u) == 0);
        TEST_ASSERT(g4pwr_patch_lid_close_no_shutdown(base) == 1);
        (void)mprotect((void *)((base + G4PWR_APPFW_OFF_LID_CLOSE_POLICY) & ~(uintptr_t)4095u),
                       8192u, PROT_READ | PROT_WRITE | PROT_EXEC);

        /* (3) UI 60Hz 全部 6 处触控/页签动画双向热切换 */
        static const uint8_t c_enq1[6] = { 0xf9u, 0xf7u, 0x1eu, 0xfdu, 0x1cu, 0xb1u };
        static const uint8_t c_enq2[6] = { 0xf9u, 0xf7u, 0xdeu, 0xfcu, 0x44u, 0xb9u };
        static const uint8_t c_sup[12] = { 0x35u, 0xd1u, 0x00u, 0x28u, 0x33u, 0xd1u, 0x40u, 0x46u, 0xffu, 0xf7u, 0x56u, 0xfau };
        static const uint8_t c_mtab[4] = { 0x4fu, 0xf4u, 0x96u, 0x72u };
        static const uint8_t c_crn[8]  = { 0xb9u, 0xf1u, 0x02u, 0x0fu, 0x00u, 0xf0u, 0xbeu, 0x80u };
        memcpy(fake_app + 0x0054ebdau, c_enq1, 6u);
        memcpy(fake_app + 0x0054ec5au, c_enq2, 6u);
        memcpy(fake_app + 0x0054f848u, c_sup, 12u);
        memcpy(fake_app + 0x00780b38u, c_mtab, 4u);
        memcpy(fake_app + 0x00780d5eu, c_mtab, 4u);
        memcpy(fake_app + G4UI60_TOUCH_CORNER_OFF, c_crn, 8u);
        TEST_ASSERT(g4ui60_patch_touch_and_mtab_mode(base, 1) == 6);
        TEST_ASSERT(fake_app[0x0054ebdeu] == 0x00u && fake_app[0x0054ebdfu] == 0xbfu);
        TEST_ASSERT(fake_app[0x00780b3au] == 0x50u && fake_app[G4UI60_TOUCH_CORNER_OFF] == 0x2au);
        TEST_ASSERT(g4ui60_patch_touch_and_mtab_mode(base, 0) == 6);
        TEST_ASSERT(memcmp(fake_app + 0x0054ebdau, c_enq1, 6u) == 0);
        TEST_ASSERT(memcmp(fake_app + 0x0054f848u, c_sup, 12u) == 0);
        TEST_ASSERT(memcmp(fake_app + 0x00780b38u, c_mtab, 4u) == 0);
        TEST_ASSERT(memcmp(fake_app + G4UI60_TOUCH_CORNER_OFF, c_crn, 8u) == 0);

        /* (4) 视频模式 sequence_set_monitor_brightness::run 结构体解禁 */
        uint8_t seq_br[0x120];
        memset(seq_br, 0, sizeof(seq_br));
        seq_br[0x104] = 1u;
        *(uint32_t *)(seq_br + 0x10c) = 1u;
        seq_br[0x110] = 1u;
        TEST_ASSERT(g4optics_sanitize_seq_monitor_brightness(seq_br, 0) == 0);
        TEST_ASSERT(g4optics_sanitize_seq_monitor_brightness(seq_br, 1) == 1);
        TEST_ASSERT(seq_br[0x104] == 0u && *(uint32_t *)(seq_br + 0x10c) == 0u && seq_br[0x110] == 0u);
        TEST_ASSERT(g4optics_sanitize_seq_monitor_brightness(seq_br, 1) == 0);

        /* (5) 视频模式跟踪取消 NID 0x20b5 与 PID 0x4122 (0xffff,0xffff) */
        uint8_t m20b5[9];
        g5_build_nid_20b5_msg(m20b5, 1);
        TEST_ASSERT(m20b5[0] == 6u && g5_ipc_u16le(&m20b5[2]) == 0x20b5u && m20b5[8] == 1u);
        g5_build_nid_20b5_msg(m20b5, 0);
        TEST_ASSERT(m20b5[8] == 0u);
        uint8_t h4[4] = { 0x11u, 0x22u, 0x33u, 0x44u }, m4122[12];
        g5_build_pid_4122_cancel_msg(m4122, h4);
        TEST_ASSERT(m4122[0] == 5u && g5_ipc_u16le(&m4122[2]) == 0x4122u &&
                    memcmp(&m4122[4], h4, 4u) == 0 &&
                    g5_ipc_u16le(&m4122[8]) == 0xffffu && g5_ipc_u16le(&m4122[10]) == 0xffffu);

        /* (6) Creators' App: RegistBoardInfo StubBoard 补丁 + BLE need_rsp(+0x26d) 与 EE04->EE01->EE03 桥接 */
        uint8_t fake_reg[0x60];
        memset(fake_reg, 0, sizeof(fake_reg));
        static const uint8_t reg_head[12] = {
            0x45u, 0x49u, 0x46u, 0x4au, 0x2du, 0xe9u, 0xf0u, 0x43u, 0x83u, 0xb0u, 0x06u, 0x46u
        };
        static const uint8_t gp1[4] = { 0xb9u, 0xf7u, 0x36u, 0xeeu };
        static const uint8_t gp2[4] = { 0xb9u, 0xf7u, 0x20u, 0xeeu };
        static const uint8_t ret0_4[4] = { 0x00u, 0x20u, 0x00u, 0xbfu };
        memcpy(fake_reg, reg_head, 12u);
        memcpy(fake_reg + 0x20u, gp1, 4u);
        memcpy(fake_reg + 0x4cu, gp2, 4u);
        TEST_ASSERT(g4wls_patch_remote_regist_board_stub(fake_reg, 0) == 2);
        TEST_ASSERT(memcmp(fake_reg + 0x20u, ret0_4, 4u) == 0 &&
                    memcmp(fake_reg + 0x4cu, ret0_4, 4u) == 0);
        TEST_ASSERT(g4wls_patch_remote_regist_board_stub(fake_reg, 0) == 1);

        g4usb_reset_ptp_spoof_for_test();
        g4usb_orig_ble_se_cback    = mock_orig_ble_se_cback;
        g4usb_orig_ble_se_send_rsp = mock_orig_ble_se_send_rsp;
        g4usb_orig_ble_se_send_ind = mock_orig_ble_se_send_rsp;
        g_mock_ble_se_evt_calls = 0;
        g_mock_ble_se_rsp_calls = 0;
        g_g4ble_g5_svcs[1].server_if = 7u;
        g_g4ble_g5_svcs[1].service_id = 106u;
        g_g4ble_g5_svcs[1].kind = 0xee00u;
        /* 模拟原厂 DIPairingService 注册 EE01 (attr=108)，以及注入 EE03 (110) / EE39 (111) / EE04 (113) */
        uint8_t add_ee01[8] = { 7u, 0u, 106u, 0u, 108u, 0u, 0u, 0u };
        g4usb_hook_ble_se_cback(15, add_ee01);
        TEST_ASSERT(g_g4ble_ee01_native_attr == 108u);
        g_g4ble_ee03_attr = 110u;
        g_g4ble_g5_handles[0].valid = 1u; g_g4ble_g5_handles[0].attr_id = 111u; g_g4ble_g5_handles[0].uuid_tag = 0xee39u;
        g_g4ble_g5_handles[1].valid = 1u; g_g4ble_g5_handles[1].attr_id = 113u; g_g4ble_g5_handles[1].uuid_tag = 0xee04u;

        /* 写入 EE39 CCCD=0x0002 (Indicate) + need_rsp(+0x26c)=1, is_prep(+0x26d)=0 (BSA_BLE_SE_WRITE_EVT=17) -> 必须立即触发 SendRsp */
        uint8_t wr_msg[0x270];
        memset(wr_msg, 0, sizeof(wr_msg));
        uint32_t tr1 = 1u; uint16_t cid7 = 7u, a111 = 111u, wl2 = 2u;
        memcpy(wr_msg + 8u, &tr1, 4u);
        memcpy(wr_msg + 12u, &cid7, 2u);
        memcpy(wr_msg + 14u, &a111, 2u);
        memcpy(wr_msg + 18u, &wl2, 2u);
        wr_msg[20u] = 0x02u; wr_msg[21u] = 0x00u;
        wr_msg[0x26cu] = 1u;
        wr_msg[0x26du] = 0u;
        g_mock_ble_se_rsp_calls = 0;
        g4usb_hook_ble_se_cback(G4USB_BLE_SE_WRITE_EVT, wr_msg);
        TEST_ASSERT(g_mock_ble_se_rsp_calls == 1 && g_g4ble_cccd_ee03[0] == 0x02u);

        /* 读取 EE04 (attr=113, 24B tBSA_BLE_SE_READ_MSG, BSA_BLE_SE_READ_EVT=18) -> 立即回执 5B 配对状态 */
        uint8_t rd_msg[0x18];
        memset(rd_msg, 0, sizeof(rd_msg));
        uint32_t tr_rd = 9u; uint16_t a113 = 113u;
        memcpy(rd_msg + 8u, &tr_rd, 4u);
        memcpy(rd_msg + 12u, &cid7, 2u);
        memcpy(rd_msg + 14u, &a113, 2u);
        g_mock_ble_se_rsp_calls = 0;
        g4usb_hook_ble_se_cback(G4USB_BLE_SE_READ_EVT, rd_msg);
        TEST_ASSERT(g_mock_ble_se_rsp_calls == 1);

        /* 写入 EE04 (attr=113, need_rsp(+0x26c)=1, is_prep(+0x26d)=0, BSA_BLE_SE_WRITE_EVT=17) -> 立即回执 SendRsp 且转发给原厂 EE01 */
        uint32_t tr2 = 2u; uint16_t wl6 = 6u;
        memcpy(wr_msg + 8u, &tr2, 4u);
        memcpy(wr_msg + 14u, &a113, 2u);
        memcpy(wr_msg + 18u, &wl6, 2u);
        wr_msg[0x26cu] = 1u;
        wr_msg[0x26du] = 0u;
        g_mock_ble_se_rsp_calls = 0;
        g_mock_ble_se_evt_calls = 0;
        g4usb_hook_ble_se_cback(G4USB_BLE_SE_WRITE_EVT, wr_msg);
        TEST_ASSERT(g_mock_ble_se_rsp_calls == 1 && g_mock_ble_se_evt_calls == 1 &&
                    g_mock_ble_se_evt_last == G4USB_BLE_SE_WRITE_EVT);

        /* 原厂在 EE01 (108) 发送 SendInd 时自动重定向到 EE03 (110) */
        uint8_t ind_req[0x260];
        memset(ind_req, 0, sizeof(ind_req));
        uint16_t a108 = 108u, dl4 = 4u;
        memcpy(ind_req + 0u, &cid7, 2u);
        memcpy(ind_req + 2u, &a108, 2u);
        memcpy(ind_req + 4u, &dl4, 2u);
        g_mock_ble_se_rsp_calls = 0;
        TEST_ASSERT(g4usb_hook_ble_se_send_ind(ind_req) == 0 && g_mock_ble_se_rsp_calls == 1);
        g4usb_reset_ptp_spoof_for_test();
    }
    printf("[PASS 84] eac97a3 真机 7 项回归修复单元测试通过\n");

    /* 85. 20261229 真机 8 项反馈回归单测：
     *     (1) BLE WRITE(17)/READ(18) 区分与 0x2b0 缓冲；
     *     (2) 复合霍尔 0x70ff st=6 位掩码、运行期合盖免关机与 off_factor=0x31/0x15 防关机死锁；
     *     (3) GetPhyKeyStatus 未命中拒绝假 0 电平（修复冷启动倒置）与 WBI 实时霍尔保持；
     *     (4) 视频模式屏幕亮度模式/手动档位/菜单禁能位完全解锁；
     *     (5) 首声对焦音 0x0103 零延迟桩返。 */
    {
        TEST_ASSERT(g4usb_ble_se_classify_evt(17) == G4USB_BLE_SE_OP_WRITE);
        TEST_ASSERT(g4usb_ble_se_classify_evt(18) == G4USB_BLE_SE_OP_READ);
        TEST_ASSERT(g4usb_ble_se_classify_evt(15) == G4USB_BLE_SE_OP_OTHER);
        TEST_ASSERT(G4USB_BLE_SE_FWD_BUF_BYTES == 0x2b0u);

        g4disp_osd_rot_state_t rot85;
        g4disp_osd_rot_reset(&rot85);
        TEST_ASSERT(g4disp_update_panel_flip_flags(&rot85, 0x70ffu, 6) == 1);
        TEST_ASSERT((rot85.flip_flags & G4DISP_PANEL_FLAG_CLOSE) == G4DISP_PANEL_FLAG_CLOSE &&
                    (rot85.flip_flags & G4DISP_PANEL_FLAG_FLIP_H) == 0u);
        TEST_ASSERT(g4disp_update_panel_flip_flags(&rot85, 0x70ffu, 3) == 1);
        TEST_ASSERT((rot85.flip_flags & (G4DISP_PANEL_FLAG_CLOSE | G4DISP_PANEL_FLAG_FLIP_H)) == 0u);

        g4usb_panel_hall_reset_for_test();
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 6) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 1 && g4usb_panel_hall_is_selfie() == 0);
        /* 0x70ff 3-bit 快照同步刷新 7104/7103/7102，且 STR 唤醒铰链打开 0x7105=1 立即解除 closed=1 */
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x7105u, 1) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 0 && g4usb_panel_hall_is_selfie() == 1);
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 0) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 0 && g4usb_panel_hall_is_selfie() == 0);
        g4usb_panel_hall_reset_for_test();

        static const uint8_t lid_orig85[8] = { 0x6fu, 0xf0u, 0x00u, 0x43u, 0x9du, 0x42u, 0x05u, 0xd0u };
        static const uint8_t rt_orig85[8]  = { 0xffu, 0xf7u, 0xbbu, 0xffu, 0x00u, 0x2du, 0x37u, 0xd0u };
        static const uint8_t rt_pat85[8]   = { 0xffu, 0xf7u, 0xbbu, 0xffu, 0x00u, 0xbfu, 0x37u, 0xe0u };
        static const uint8_t bt_orig85[8]  = { 0x45u, 0xf8u, 0x3cu, 0x3cu, 0x7au, 0xf6u, 0x6bu, 0xdcu };
        static const uint8_t bt_pat85[8]   = { 0x45u, 0xf8u, 0x3cu, 0x3cu, 0x00u, 0xbfu, 0x00u, 0xbfu };
        memcpy(fake_app + G4PWR_APPFW_OFF_LID_CLOSE_POLICY, lid_orig85, 8u);
        memcpy(fake_app + G4PWR_APPFW_OFF_LID_CLOSE_RUNTIME, rt_orig85, 8u);
        memcpy(fake_app + G4PWR_APPFW_OFF_BT_ERR_POST_NOTIFY, bt_orig85, 8u);
        TEST_ASSERT(g4pwr_patch_lid_close_no_shutdown(base) == 1);
        TEST_ASSERT(memcmp(fake_app + G4PWR_APPFW_OFF_LID_CLOSE_RUNTIME, rt_pat85, 8u) == 0);
        TEST_ASSERT(memcmp(fake_app + G4PWR_APPFW_OFF_BT_ERR_POST_NOTIFY, bt_pat85, 8u) == 0);
        (void)mprotect((void *)((base + G4PWR_APPFW_OFF_LID_CLOSE_POLICY) & ~(uintptr_t)4095u),
                       8192u, PROT_READ | PROT_WRITE | PROT_EXEC);
        (void)mprotect((void *)((base + G4PWR_APPFW_OFF_LID_CLOSE_RUNTIME) & ~(uintptr_t)4095u),
                       8192u, PROT_READ | PROT_WRITE | PROT_EXEC);
        (void)mprotect((void *)((base + G4PWR_APPFW_OFF_BT_ERR_POST_NOTIFY) & ~(uintptr_t)4095u),
                       8192u, PROT_READ | PROT_WRITE | PROT_EXEC);

        uint32_t f_31[3]  = { 0x31u, 2u, 2u };
        uint32_t f_15[3]  = { 0x15u, 3u, 2u };
        uint32_t f_bis[3] = { 0x21u, 3u, 1u };
        uint32_t f_out[3] = { 0u, 0u, 0u };
        int drop85 = 0;
        TEST_ASSERT(g4pwr_sanitize_off_factor(f_31, 0, 0, f_out, &drop85) == 1 && drop85 == 1);
        TEST_ASSERT(g4pwr_sanitize_off_factor(f_15, 0, 0, f_out, &drop85) == 1 && drop85 == 1);
        TEST_ASSERT(g4pwr_sanitize_off_factor(f_15, 0, 1, f_out, &drop85) == 1 && drop85 == 0 &&
                    f_out[0] == 0x0eu && f_out[1] == 0u && f_out[2] == 2u);
        TEST_ASSERT(g4pwr_sanitize_off_factor(f_bis, 0, 1, f_out, &drop85) == 0 && drop85 == 0);

        /* GetPhyKeyStatus 未命中时 (phy_data[0] != code 且 rc==0) 严禁误判为 0 电平 */
        int32_t phy_lvl = -1;
        uint32_t phy_miss_zero[4] = { 0u, 0u, 0u, 0u };
        uint32_t phy_miss_sent[4] = { 0xffffffffu, 0u, 0xffffffffu, 0u };
        uint32_t phy_hit_7103[4]  = { 0x7103u, 12u, 1u, 0u };
        TEST_ASSERT(g4usb_parse_phy_key_query(0x7103u, 0, phy_miss_zero, &phy_lvl) == 0);
        TEST_ASSERT(g4usb_parse_phy_key_query(0x7103u, 0, phy_miss_sent, &phy_lvl) == 0);
        TEST_ASSERT(g4usb_parse_phy_key_query(0x7103u, 0, phy_hit_7103, &phy_lvl) == 1 && phy_lvl == 1);

        /* 冷启动全未命中回退 tp_dir=(1,1) 必为正向 0°，且 WBI 唤醒不覆盖已知实时自拍态 */
        g4usb_panel_hall_reset_for_test();
        int32_t empty_v[G4USB_PANEL_HALL_SLOTS] = { 0 };
        uint8_t empty_ok[G4USB_PANEL_HALL_SLOTS] = { 0 };
        TEST_ASSERT(g4usb_panel_hall_init_from_hw_levels(empty_v, empty_ok, 1, 1) == 0);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 0 && g4usb_panel_hall_is_closed() == 0);
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 2) == 1 && g4usb_panel_hall_is_selfie() == 1);
        TEST_ASSERT(g4usb_panel_hall_init_from_hw_levels(empty_v, empty_ok, 1, 1) == 0);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 1);
        g4usb_panel_hall_reset_for_test();

        /* 视频模式亮度模式 (0x0680) / 手动档位 (0x0740) / 限幅键 (0x037f/0x02c1) 与禁能位解锁 */
        TEST_ASSERT(g4optics_resolve_excl_active_brightness(0x0680u, 1u, 2u, 3u, 1) == 2u);
        TEST_ASSERT(g4optics_resolve_excl_active_brightness(0x0740u, 0u, 1u, 3u, 1) == 3u);
        TEST_ASSERT(g4optics_resolve_excl_active_brightness(0x0740u, 0u, 1u, 0u, 1) == 0u);
        TEST_ASSERT(g4optics_resolve_excl_active_brightness(0x037fu, 1u, 1u, 3u, 1) == 0u);
        TEST_ASSERT(g4optics_resolve_excl_active_brightness(0x02c1u, 1u, 1u, 3u, 1) == 0u);
        TEST_ASSERT(g4optics_resolve_excl_active_brightness(0x0740u, 0u, 1u, 3u, 0) == 0u);
        TEST_ASSERT(g4optics_should_block_excl_brightness_inhibit(0x0680u, 1) == 1);
        TEST_ASSERT(g4optics_should_block_excl_brightness_inhibit(0x0740u, 1) == 1);
        TEST_ASSERT(g4optics_should_block_excl_brightness_inhibit(0x0502u, 1) == 0);
        TEST_ASSERT(g4optics_should_block_excl_brightness_inhibit(0x0680u, 0) == 0);

        g4optics_saved_app_base = base;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_BRIGHT_MODE_USER_OFF)   = 2u;
        *(uint32_t *)(fake_app + G4OPTICS_APPFW_BRIGHT_MANUAL_USER_OFF) = 4u;
        uint8_t seq_br85[0x120];
        memset(seq_br85, 0, sizeof(seq_br85));
        *(uint32_t *)(seq_br85 + 0xfcu)  = 1u;
        *(uint32_t *)(seq_br85 + 0x100u) = 0u;
        seq_br85[0x104u] = 1u;
        TEST_ASSERT(g4optics_sanitize_seq_monitor_brightness(seq_br85, 1) == 1);
        TEST_ASSERT(*(uint32_t *)(seq_br85 + 0xfcu) == 2u &&
                    *(uint32_t *)(seq_br85 + 0x100u) == 4u &&
                    seq_br85[0x104u] == 0u);
        g4optics_saved_app_base = 0u;

        TEST_ASSERT(g4isp_is_adf_0103_circuit_open() == 1);
        g4isp_reset_adf_wake_state();
        TEST_ASSERT(g4isp_is_adf_0103_circuit_open() == 1);
    }
    printf("[PASS 85] 20261229 真机 8 项反馈回归单元测试通过\n");

    /* 86. 20261229-230809 真机 6 项问题根因修复全覆盖单测：
     *     (1) BLE WRITE_EVT(17) +0x26c=need_rsp / +0x26d=is_prep 偏移校正与 0xEE04 转发去重；
     *     (2) Fsys_Open(mode=0x7) 遇 0x80000030 自动逐级补建 A:/PRIVATE/DATABASE 父目录并重试建库（排除 MR CAMPR）；
     *     (3) 四霍尔 3-bit 真值表 (0x70ff=(7104<<2)|(7102<<1)|7103)，自拍态 70ff=2 绝不误锁触屏 closed=0；
     *     (4) DG7 指腹半径补偿 (raw 20,20,37,29 -> eff 13,13,15,15) + 历史 dg2tp.bin 自动修复 + 未校准全屏触控边缘可达；
     *     (5) 关闭 UI 60Hz 时只要全屏触控开启，依然保持 touch_corner_bypass 与 slot_xy 释放复位生效。 */
    {
        /* (1) BLE WRITE_EVT(17) 实机帧: +0x26c=1(need_rsp), +0x26d=0(is_prep) 必发 SendRsp；+0x26c=0,+0x26d=1 不误发 */
        g4usb_reset_ptp_spoof_for_test();
        g4usb_orig_ble_se_cback    = mock_orig_ble_se_cback;
        g4usb_orig_ble_se_send_rsp = mock_orig_ble_se_send_rsp;
        g_g4ble_ee01_native_attr = 108u;
        g_g4ble_g5_handles[0].valid = 1u; g_g4ble_g5_handles[0].attr_id = 111u; g_g4ble_g5_handles[0].uuid_tag = 0xee39u;
        g_g4ble_g5_handles[1].valid = 1u; g_g4ble_g5_handles[1].attr_id = 113u; g_g4ble_g5_handles[1].uuid_tag = 0xee04u;
        uint8_t wr86[0x270];
        memset(wr86, 0, sizeof(wr86));
        uint32_t tr86 = 1u; uint16_t cid86 = 7u, a111_86 = 111u, wl2_86 = 2u;
        memcpy(wr86 + 8u, &tr86, 4u);
        memcpy(wr86 + 12u, &cid86, 2u);
        memcpy(wr86 + 14u, &a111_86, 2u);
        memcpy(wr86 + 18u, &wl2_86, 2u);
        wr86[20u] = 0x01u; wr86[21u] = 0x00u;
        wr86[0x26cu] = 1u; /* need_rsp = 1 */
        wr86[0x26du] = 0u; /* is_prep  = 0 */
        g_mock_ble_se_rsp_calls = 0;
        g4usb_hook_ble_se_cback(G4USB_BLE_SE_WRITE_EVT, wr86);
        TEST_ASSERT(g_mock_ble_se_rsp_calls == 1 && g_g4ble_cccd_ee03[0] == 0x01u);

        wr86[0x26cu] = 0u; /* Write Command (no rsp) */
        wr86[0x26du] = 0u;
        g_mock_ble_se_rsp_calls = 0;
        g4usb_hook_ble_se_cback(G4USB_BLE_SE_WRITE_EVT, wr86);
        TEST_ASSERT(g_mock_ble_se_rsp_calls == 0);
        g4usb_reset_ptp_spoof_for_test();

        /* (2) SD 卡缺 PRIVATE/DATABASE 父目录时 Fsys_Open(DATABASE.BIN, mode=0x7) 自动补建目录并成功打开 */
        g4media_fsys_api_t saved_fsys86 = g4media_g4_fsys;
        g_mock_sd_inserted = 1;
        g_mock_sd_mounted  = 1;
        g_mock_db_dir_created = 0;
        g_mock_mkdir_calls = 0;
        g4media_g4_fsys.resolved = 1;
        g4media_g4_fsys.f_open   = mock_g4_fsys_open;
        g4media_g4_fsys.f_mkdir  = mock_g4_fsys_mkdir;
        uint32_t db_fd = 0u;
        TEST_ASSERT(g4media_c_fsys_open("A:/PRIVATE/DATABASE/DATABASE.BIN", &db_fd, 0x7u) == 0);
        TEST_ASSERT(db_fd == 0x202u && g_mock_db_dir_created == 1 && g_mock_mkdir_calls == 2 &&
                    strcmp(g_mock_last_mkdir, "A:/PRIVATE/DATABASE") == 0);
        /* MR CAMPR 探测路径严禁自动建目录 */
        g_mock_mkdir_calls = 0;
        g_mock_db_dir_created = 0;
        TEST_ASSERT(g4media_fsys_ensure_parent_dirs(&g4media_g4_fsys, "A:/SONY/SETTING/ZV-1M2/CAMPR1.DAT") == 0 &&
                    g_mock_mkdir_calls == 0);
        g4media_g4_fsys = saved_fsys86;
        g_mock_db_dir_created = 0;

        /* (3) 四霍尔 3-bit 真值表: 贴机背(1) -> 展开正向(0) -> 自拍(2) -> 扣合(4) -> 展开正向(0) */
        g4usb_panel_hall_reset_for_test();
        g4usb_panel_hall_init_from_g4_tp_dir(1, 1);
        TEST_ASSERT(g4usb_panel_hall_any_live() == 0 &&
                    g4usb_panel_hall_is_selfie() == 0 && g4usb_panel_hall_is_closed() == 0);
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 0) == 1 && g4usb_panel_hall_any_live() == 1);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 0 && g4usb_panel_hall_is_closed() == 0);
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 2) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 1 && g4usb_panel_hall_is_closed() == 0);
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 4) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 1 && g4usb_panel_hall_is_selfie() == 0);
        TEST_ASSERT(g4usb_panel_hall_note_edge(0x70ffu, 1) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 0 && g4usb_panel_hall_is_selfie() == 0);
        g4usb_panel_hall_reset_for_test();

        /* (4) DG7 历史过度压扁校准文件 (L=20,R=20,T=37,B=29) 自动治愈 + 顶栏视频取消跟踪按钮不再压扁为 Y=0 + 默认全屏边缘伸展 */
        const char *tp86_bin = "/tmp/test_dg2tp_86.bin";
        const char *tp86_tmp = "/tmp/test_dg2tp_86.tmp";
        (void)unlink(tp86_bin);
        (void)unlink(tp86_tmp);
        g4input_tp_cal_reset_state_for_test(tp86_bin, tp86_tmp);
        /* 先测未校准全屏触控默认边缘伸展: RTOS st=1 边缘单击 raw_x=15 -> 0 (0px), raw_x=240 -> 255 (639px) */
        uint32_t pkt_fs_l[4] = { 0x01000000u, (15u << 16u) | 128u, 1u, 0u };
        uint32_t pkt_fs_r[4] = { 0x01000000u, (240u << 16u) | 128u, 1u, 0u };
        TEST_ASSERT(g4input_tp_cal_process_pkt_fs(pkt_fs_l, 1u, 1u, 0, 1, 1000ULL, NULL, NULL) == 1);
        TEST_ASSERT((pkt_fs_l[1] >> 16u) == 0u && (pkt_fs_l[1] & 0xffu) == 128u);
        TEST_ASSERT(g4input_tp_cal_process_pkt_fs(pkt_fs_r, 1u, 1u, 0, 1, 1000ULL, NULL, NULL) == 1);
        TEST_ASSERT((pkt_fs_r[1] >> 16u) == 255u && (pkt_fs_r[1] & 0xffu) == 128u);

        /* 写入旧版实机大指腹中心记录 (20, 20, 37, 29)，验证加载自动分轴治愈至 (15, 15, 14, 14) */
        uint32_t old_raw_p = 20u | (20u << 8u) | (37u << 16u) | (29u << 24u);
        TEST_ASSERT(g4input_tp_cal_save_atomic(old_raw_p) == 1);
        g4input_tp_cal_reset_state_for_test(tp86_bin, tp86_tmp);
        uint32_t healed_p = g4input_tp_cal_get_packed();
        TEST_ASSERT(healed_p == (15u | (15u << 8u) | (14u << 16u) | (14u << 24u)));
        /* 实机视频取消跟踪按钮点击 raw_y=30 (原 T=37 时被压死为 0)，现应映射至 ~21 (OSD Y≈39px 命中按钮中心!) */
        uint32_t pkt_cancel_trk[4] = { 0x01000000u, (190u << 16u) | 30u, 1u, 0u };
        TEST_ASSERT(g4input_tp_cal_process_pkt_fs(pkt_cancel_trk, 1u, 1u, 0, 1, 2000ULL, NULL, NULL) == 1);
        uint32_t ny_cancel = pkt_cancel_trk[1] & 0xffu;
        TEST_ASSERT(ny_cancel >= 18u && ny_cancel <= 26u);
        g4input_tp_cal_reset_default();
        (void)unlink(tp86_bin);
        (void)unlink(tp86_tmp);

        /* (5) 关闭 UI 60Hz 时，只要全屏触控开启，touch_corner_bypass 与 slot_xy 哨兵依然保持生效 */
        static const uint8_t crn_fac86[8] = { 0xb9u, 0xf1u, 0x02u, 0x0fu, 0x00u, 0xf0u, 0xbeu, 0x80u };
        static const uint8_t crn_pat86[8] = { 0x2au, 0xe0u, 0x00u, 0xbfu, 0x00u, 0xbfu, 0x00u, 0xbfu };
        (void)mprotect((void *)((base + G4UI60_TOUCH_CORNER_OFF) & ~(uintptr_t)4095u),
                       8192u, PROT_READ | PROT_WRITE | PROT_EXEC);
        memcpy(fake_app + G4UI60_TOUCH_CORNER_OFF, crn_fac86, 8u);
        g4ui60_app_base = base;
        g4ui60_set_touch_fullscreen(1);
        (void)g4ui60_set_enabled_live(0, NULL);
        TEST_ASSERT(memcmp(fake_app + G4UI60_TOUCH_CORNER_OFF, crn_pat86, 8u) == 0);
        g4ui60_set_touch_fullscreen(0);
        TEST_ASSERT(memcmp(fake_app + G4UI60_TOUCH_CORNER_OFF, crn_fac86, 8u) == 0);
        g4ui60_set_touch_fullscreen(1);
        g4ui60_app_base = 0u;

        uint32_t ws86[0x600u / 4u];
        memset(ws86, 0, sizeof(ws86));
        g4ui60_clear_ws_slot_xy(ws86, 0u);
        TEST_ASSERT(*(int16_t *)((uint8_t *)ws86 + 0x4dcu) == (int16_t)0x7fff &&
                    *(int16_t *)((uint8_t *)ws86 + 0x4deu) == (int16_t)0x7fff);
    }
    printf("[PASS 86] 20261229-230809 真机 6 项问题根因修复单元测试通过\n");

    /* 87. 二阶段深度审计修复单测：
     *     (1) 0xEE04 以加密权限 perm=0x22 注册（触发 iOS/Android BLE SMP 配对握手）；
     *     (2) OPEN(20)/CLOSE(21) conn_id 与 CCCD 生命周期管理；
     *     (3) ct=3 info=14 (pair_handle_judge_info 8B) 同步写入 0xEE04 读取载荷；
     *     (4) ct=0x00030000 (DIPS PAIRING_STATE/PAIRING_RESULT) 桥接至 0xEE03 SendInd([0x03,0x01,info,val])；
     *     (5) ct=0x10005 info=3..20 与 ct=4 info=5/7 四代兼容回填；
     *     (6) Fsys 父目录补建兼容反斜杠分隔符。 */
    {
        g4usb_reset_ptp_spoof_for_test();
        g4usb_set_ble_spoof_u0(1);
        g4usb_orig_ble_se_add_char  = mock_ble_se_add_char_87;
        g4usb_orig_ble_se_start_svc = mock_ble_se_start_svc_87;
        g4usb_orig_ble_se_send_ind  = mock_ble_se_send_ind_87;
        g_mock_addchar_cnt_87 = 0;
        g_mock_sendind_cnt_87 = 0;

        g_g4ble_g5_svcs[1].server_if  = 7u;
        g_g4ble_g5_svcs[1].service_id = 106u;
        g_g4ble_g5_svcs[1].kind       = 0xee00u;
        g_g4ble_g5_svcs[1].injected   = 0u;
        uint8_t start_req[8] = { 106u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
        TEST_ASSERT(g4usb_hook_ble_se_start_service(start_req) == 0);
        TEST_ASSERT(g_mock_addchar_cnt_87 == 3);
        /* 第 3 项 (0xEE04) 必须为 perm=0x0022 (READ_ENCRYPTED | WRITE_ENCRYPTED), prop=0x0a */
        TEST_ASSERT(g_mock_addchar_uuid_87[2] == 0xee04u &&
                    g_mock_addchar_perm_87[2] == 0x0022u &&
                    g_mock_addchar_prop_87[2] == 0x0au);

        /* 模拟 ADDCHAR 回调建立 EE03(110)/EE39(111)/EE04(113) 句柄 */
        uint8_t ac0[8] = { 7u, 0u, 106u, 0u, 110u, 0u, 0u, 0u };
        uint8_t ac1[8] = { 7u, 0u, 106u, 0u, 111u, 0u, 0u, 0u };
        uint8_t ac2[8] = { 7u, 0u, 106u, 0u, 113u, 0u, 0u, 0u };
        g4usb_hook_ble_se_cback(15, ac0);
        g4usb_hook_ble_se_cback(15, ac1);
        g4usb_hook_ble_se_cback(15, ac2);
        TEST_ASSERT(g_g4ble_ee03_attr == 110u);

        /* 模拟 BSA_BLE_SE_OPEN_EVT(20): server_if=7, conn_id=7, status=0 */
        uint8_t open_ev[16];
        memset(open_ev, 0, sizeof(open_ev));
        open_ev[0] = 7u;
        uint16_t cid7_87 = 7u;
        memcpy(open_ev + 8u, &cid7_87, 2u);
        g4usb_hook_ble_se_cback(20, open_ev);
        TEST_ASSERT(g_g4ble_ee00_conn_id == 7u);
        g_g4ble_cccd_ee03[0] = 0x01u; /* Notify enabled */

        /* ct=3 info=14 (pair_handle_judge_info) 写入 8 字节句柄并从 0xEE04 读回 */
        uint32_t msg_ph[32];
        memset(msg_ph, 0, sizeof(msg_ph));
        msg_ph[0] = 3u;
        msg_ph[1] = 0xffffffffu;
        msg_ph[3] = 14u;
        const uint8_t exp_ph[8] = { 0xa1u, 0xb2u, 0xc3u, 0xd4u, 0x11u, 0x22u, 0x33u, 0x44u };
        memcpy(((uint8_t *)msg_ph) + 0x50u, exp_ph, 8u);
        TEST_ASSERT(g4wls_process_ble_01a00581(msg_ph, mock_ble_sync_err4_87) == 0 && msg_ph[1] == 0u);
        uint8_t rd_ee04[16];
        TEST_ASSERT(g4usb_ble_g5_build_read_payload(0xee04u, rd_ee04, sizeof(rd_ee04)) == 8u &&
                    memcmp(rd_ee04, exp_ph, 8u) == 0);

        /* ct=0x00030000 info=1 (PAIRING_STATE=2) 与 info=2 (PAIRING_RESULT=1) -> 0xEE03 SendInd */
        uint32_t msg_dips[8] = { 0x00030000u, 0xffffffffu, 1u, 1u, 2u, 0u, 0u, 0u };
        TEST_ASSERT(g4wls_process_ble_01a00581(msg_dips, mock_ble_sync_err4_87) == 0 && msg_dips[1] == 0u);
        TEST_ASSERT(g_mock_sendind_cnt_87 == 1 &&
                    g_mock_sendind_conn_87 == 7u &&
                    g_mock_sendind_attr_87 == 110u &&
                    g_mock_sendind_len_87 == 4u &&
                    g_mock_sendind_data_87[0] == 0x03u &&
                    g_mock_sendind_data_87[1] == 0x01u &&
                    g_mock_sendind_data_87[2] == 0x01u &&
                    g_mock_sendind_data_87[3] == 0x02u &&
                    g_mock_sendind_cfm_87 == 0u);

        g_g4ble_cccd_ee03[0] = 0x02u; /* Indicate */
        msg_dips[1] = 0xffffffffu;
        msg_dips[3] = 2u;
        msg_dips[4] = 1u;
        TEST_ASSERT(g4wls_process_ble_01a00581(msg_dips, mock_ble_sync_err4_87) == 0 && msg_dips[1] == 0u);
        TEST_ASSERT(g_mock_sendind_cnt_87 == 2 &&
                    g_mock_sendind_data_87[2] == 0x02u &&
                    g_mock_sendind_data_87[3] == 0x01u &&
                    g_mock_sendind_cfm_87 == 1u);

        /* BSA_BLE_SE_CLOSE_EVT(21): 断连后自动清理 conn_id 与 CCCD */
        g4usb_hook_ble_se_cback(21, open_ev);
        TEST_ASSERT(g_g4ble_ee00_conn_id == 0u && g_g4ble_cccd_ee03[0] == 0u);
        g4usb_reset_ptp_spoof_for_test();

        /* ct=0x10005 info=10..20 及 ct=4 info=5/7 兼容测试 */
        TEST_ASSERT(g4wls_ble_compat_error(0x10005u, 10u, 4u) == 1 &&
                    g4wls_ble_compat_error(0x10005u, 18u, 4u) == 1 &&
                    g4wls_ble_compat_error(0x10005u, 20u, 4u) == 1 &&
                    g4wls_ble_compat_error(0x10005u, 18u, 2u) == 0);
        uint32_t msg_get5[16];
        memset(msg_get5, 0, sizeof(msg_get5));
        msg_get5[0] = 4u; msg_get5[3] = 5u;
        TEST_ASSERT(g4wls_process_ble_01a00581(msg_get5, mock_ble_sync_err4_87) == 0 &&
                    msg_get5[1] == 0u && msg_get5[8] == 1u);
        memset(msg_get5, 0, sizeof(msg_get5));
        msg_get5[0] = 4u; msg_get5[3] = 7u;
        TEST_ASSERT(g4wls_process_ble_01a00581(msg_get5, mock_ble_sync_err4_87) == 0 &&
                    msg_get5[1] == 0u && msg_get5[10] == 1u);

        /* Fsys 反斜杠父目录补建与 CAMPR 保护 */
        g4media_fsys_api_t saved_fsys87 = g4media_g4_fsys;
        g4media_g4_fsys.resolved = 1;
        g4media_g4_fsys.f_mkdir  = mock_g4_fsys_mkdir;
        g_mock_mkdir_calls = 0;
        TEST_ASSERT(g4media_fsys_ensure_parent_dirs(&g4media_g4_fsys, "A:\\PRIVATE\\DATABASE\\DATABASE.BIN") == 2 &&
                    g_mock_mkdir_calls == 2);
        g_mock_mkdir_calls = 0;
        TEST_ASSERT(g4media_fsys_ensure_parent_dirs(&g4media_g4_fsys, "A:\\SONY\\SETTING\\ZV-1M2\\CAMPR1.DAT") == 0 &&
                    g_mock_mkdir_calls == 0);
        g4media_g4_fsys = saved_fsys87;
    }
    printf("[PASS 87] 二阶段深度审计 BLE 配对协议链与边缘补偿单元测试通过\n");

    /* 88. Issues #11/#14/#19/#21/#23 专项回归:
     *   a) normal_iso_range_min (0x01f4b3fc) 拦截: PP=0 下 125(6)->100(5) 消除 ISO 100 扩展标记，PP!=0 与写回点直通；
     *   b) g4optics_sync_iso_bounds_block 拍照<->视频切换混合态 (30/30 5/5 5/6 30/30 与 30/30 5/5 4/4 30/30) 零 SKIP 归正；
     *   c) g4input_alloc_cb_slot 32 槽位扩容与多次暖启动溢出复用保护；
     *   d) ZV-1M2 专属麦克风指向性 (0x011a/0x011b) 与自定义键表 ND 滤镜 (0x016e) 全入口隐藏与备份清洗。 */
    {
        /* a) normal_iso_range_min (0x01f4b3fc) */
        uintptr_t saved_base88 = g4optics_saved_app_base;
        int saved_em88 = g4optics_unlock_emount_enabled;
        uintptr_t app88 = (uintptr_t)fake_app;
        g4optics_saved_app_base = app88;
        g4optics_unlock_emount_enabled = 1;
        uint32_t *pp88 = (uint32_t *)(app88 + G4OPTICS_APPFW_PP_MODE_OFF);
        uint32_t *nmin0 = (uint32_t *)(app88 + G4OPTICS_APPFW_NORMAL_ISO_MIN_BSS_OFF);
        uint32_t *nmin1 = (uint32_t *)(app88 + G4OPTICS_APPFW_NORMAL_ISO_MIN2_BSS_OFF);
        *pp88 = 0u;
        *nmin0 = G4OPTICS_ISO_ENUM_125;
        *nmin1 = G4OPTICS_ISO_ENUM_125;
        /* 写回点直通 */
        TEST_ASSERT(g4optics_resolve_normal_iso_min_slot(nmin0, app88 + G4OPTICS_APPFW_NORMAL_ISO_MIN_WRITER_RET) == nmin0);
        /* PP!=0 直通，绝不干扰 S-Log/PP 原生下限 */
        *pp88 = 1u;
        TEST_ASSERT(g4optics_resolve_normal_iso_min_slot(nmin0, app88 + 0x0124b240u) == nmin0);
        /* PP=0 读取自动返回 ISO 100(5) 影子槽 */
        *pp88 = 0u;
        uint32_t *res_min = g4optics_resolve_normal_iso_min_slot(nmin0, app88 + 0x0124b240u);
        TEST_ASSERT(res_min == &g4optics_normal_iso_min_shadow && *res_min == G4OPTICS_ISO_ENUM_100);
        g4optics_promote_iso_floor(nmin0);
        g4optics_promote_iso_floor(nmin1);
        TEST_ASSERT(*nmin0 == G4OPTICS_ISO_ENUM_100 && *nmin1 == G4OPTICS_ISO_ENUM_100);

        /* b) g4optics_sync_iso_bounds_block 拍照<->视频切换真机日志复现态 */
        uint32_t blk88[72];
        memset(blk88, 0, sizeof(blk88));
        /* 视频切换态: 30/30 5/5 5/6 30/30 -> fam=1 升级为 30/30 5/5 5/5 30/30 */
        blk88[0] = 30u; blk88[1] = 30u;
        blk88[14] = 5u; blk88[15] = 5u;
        blk88[56] = 5u; blk88[57] = 6u;
        blk88[70] = 30u; blk88[71] = 30u;
        TEST_ASSERT(g4optics_sync_iso_bounds_block(blk88, 1u) == 1 &&
                    g4optics_iso_bounds_are_promoted(blk88, 1u) == 1);
        /* 切回拍照态: 30/30 5/5 4/4 30/30 -> fam=0 升级为 30/30 5/5 2/2 32/32 */
        blk88[56] = 4u; blk88[57] = 4u;
        TEST_ASSERT(g4optics_sync_iso_bounds_block(blk88, 0u) == 1 &&
                    g4optics_iso_bounds_are_promoted(blk88, 0u) == 1 &&
                    blk88[56] == G4OPTICS_ISO_ENUM_50 && blk88[70] == G4OPTICS_ISO_ENUM_51200);
        /* S-Log 下限 (13=ISO 640) 必须原样保持不改写 */
        blk88[14] = 13u; blk88[15] = 13u;
        blk88[56] = 11u; blk88[57] = 11u;
        TEST_ASSERT(g4optics_sync_iso_bounds_block(blk88, 1u) == 0 && blk88[14] == 13u);

        /* c) g4input_alloc_cb_slot 32 槽扩容与暖启动溢出复用 */
        uintptr_t cbs88[G4INPUT_APPFW_IN_MAX_SLOTS];
        memset(cbs88, 0, sizeof(cbs88));
        volatile uint32_t scnt88 = 0u;
        int reused88 = 0;
        for (unsigned i = 0u; i < G4INPUT_APPFW_IN_MAX_SLOTS; ++i) {
            uintptr_t fn_va = (i % 2u == 0u) ? 0x18d6d789u : 0x1b391acdu;
            unsigned s = g4input_alloc_cb_slot(cbs88, &scnt88, G4INPUT_APPFW_IN_MAX_SLOTS, fn_va, &reused88);
            TEST_ASSERT(s == i && reused88 == 0 && cbs88[s] == fn_va);
        }
        unsigned rs0 = g4input_alloc_cb_slot(cbs88, &scnt88, G4INPUT_APPFW_IN_MAX_SLOTS, 0x18d6d789u, &reused88);
        TEST_ASSERT(rs0 == 30u && reused88 == 1);
        unsigned rs1 = g4input_alloc_cb_slot(cbs88, &scnt88, G4INPUT_APPFW_IN_MAX_SLOTS, 0x1b391acdu, &reused88);
        TEST_ASSERT(rs1 == 31u && reused88 == 1);

        /* d) Issue #19: 0x011a/0x011b/0x016e 菜单+Fn+自定义键+备份全链路隐藏 */
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x011au) == 0 &&
                    g4menu_hw_target_vis(0u, 0x011bu) == 0 &&
                    g4menu_hw_target_vis(0u, 0x016eu) == 0);
        TEST_ASSERT(g4backup_is_unsupported_fn_runtime_id(0x011au) == 1 &&
                    g4backup_is_unsupported_fn_runtime_id(0x016eu) == 1 &&
                    g4backup_is_unsupported_fn_backup_id(0x046du) == 1 &&
                    g4backup_is_unsupported_fn_backup_id(0x00feu) == 1);
        uint8_t vdef7[4] = {0};
        uint16_t vsz7 = 0u;
        TEST_ASSERT(g4backup_get_virtual_default_locked(G4BACKUP_BKID_FN_MOVIE_SLOT7, vdef7, &vsz7) == 1 &&
                    vsz7 == 4u &&
                    (vdef7[0] | ((uint32_t)vdef7[1] << 8) | ((uint32_t)vdef7[2] << 16) | ((uint32_t)vdef7[3] << 24)) ==
                        G4BACKUP_MENU_BACKUP_ID_NOT_SET);

        /* Fn 选择器 0x02dde95c + 默认指令 0x0257b3b2 + 运行态 movie_fn 0x011a 清洗 */
        uint8_t *fn_mic88 = (uint8_t *)(app88 + 0x02dde95cu);
        memset(fn_mic88, 0, 0x24u);
        uint32_t id_11a = 0x011au;
        memcpy(fn_mic88, &id_11a, 4u);
        fn_mic88[0x0bu] = 1u;
        uint8_t *insn_11a = (uint8_t *)(app88 + 0x0257b3b2u);
        insn_11a[0] = 0x4fu; insn_11a[1] = 0xf4u; insn_11a[2] = 0x8du; insn_11a[3] = 0x73u;
        uint32_t *mv_fn88 = (uint32_t *)(app88 + 0x074374c8u);
        mv_fn88[6] = 0x011au;
        TEST_ASSERT(g4menu_hide_nd_fn_entries(app88) >= 3 &&
                    fn_mic88[0x0bu] == 0u &&
                    insn_11a[0] == 0x40u && insn_11a[1] == 0xf2u && insn_11a[2] == 0xbfu && insn_11a[3] == 0x43u &&
                    mv_fn88[6] == 0x04bfu);
        /* 恢复 fake_app 保护页为读写，避免影响后续 munmap */
        (void)mprotect((void *)((uintptr_t)insn_11a & ~(uintptr_t)4095u), 4096u, PROT_READ | PROT_WRITE);

        /* 自定义键表 0x016e / 0x011a 清洗校验 */
        uint8_t ck_buf88[0x1c + 2 * 0x90];
        memset(ck_buf88, 0, sizeof(ck_buf88));
        uint32_t top1 = 1u, gcnt1 = 1u, icnt2 = 2u;
        memcpy(ck_buf88 + 0u, &top1, 4u);
        memcpy(ck_buf88 + 4u + 8u, &gcnt1, 4u);
        memcpy(ck_buf88 + 4u + 0x14u, &icnt2, 4u);
        uint32_t fid_nd = 0x016eu, fid_mic = 0x011au;
        memcpy(ck_buf88 + 0x1cu, &fid_nd, 4u);
        memset(ck_buf88 + 0x1cu + 32u, 1, 12u);
        memcpy(ck_buf88 + 0x1cu + 0x90u, &fid_mic, 4u);
        memset(ck_buf88 + 0x1cu + 0x90u + 32u, 1, 12u);
        int kd88 = 0, kk88 = 0;
        g4optics_copy_keydial_assign_table(ck_buf88, g4optics_want_zve1_key_fid, 0, &kd88, &kk88);
        for (unsigned c = 0u; c < 14u; ++c) {
            TEST_ASSERT(ck_buf88[0x1cu + 32u + c] == 0u &&
                        ck_buf88[0x1cu + 0x90u + 32u + c] == 0u);
        }

        g4optics_saved_app_base = saved_base88;
        g4optics_unlock_emount_enabled = saved_em88;
    }
    printf("[PASS 88] Issues #11/#14/#19/#21/#23 专项回归单元测试通过\n");

    /* =========================================================================
     * [PASS 89] WBI / STR 冷热启动与蓝牙关机抢占回归测试:
     *   a) bsa_server 已退出时 BLE 幂等关停/清理 (ct=1, ct=3/info=7, ct=0x10005/info=1,3)
     *      返回 err=2 兼容为成功，不弹出 0x2bf "系统出错" 抢占关机页；而 ct=0/err=2 与 info=18/err=2 仍保持原错误码；
     *   b) STR 热启动唤醒 (WBI_WAKE, allow_ev_status_fallback=0 -> hw_valid 全 0)
     *      保留休眠前贴合机背朝外实时霍尔态 (7103=1, 70ff=1, selfie=0)，绝不因 GetEventStatus 清零误翻转为 selfie=1；
     *   c) 扣合休眠后拉开侧翻屏唤醒 (0x7105 st=1) 立即清除残留 closed=1 (7104=0, 70ff bit2=0)，且 WBI_WAKE 重同步后保持 closed=0。
     * ========================================================================= */
    {
        TEST_ASSERT(g4wls_ble_compat_error(1u, 0u, 2u) == 1 &&
                    g4wls_ble_compat_error(0u, 0u, 2u) == 0 &&
                    g4wls_ble_compat_error(3u, 7u, 2u) == 1 &&
                    g4wls_ble_compat_error(0x10005u, 1u, 2u) == 1 &&
                    g4wls_ble_compat_error(0x10005u, 3u, 2u) == 1 &&
                    g4wls_ble_compat_error(0x10005u, 18u, 2u) == 0);

        /* b) 休眠前贴合机背朝外 (0x70ff=1 -> 7104=0, 7103=1, 7102=0, live=1)，WBI_WAKE 无 PhyKey 读数时必须原样保留 */
        g4usb_panel_hall_reset_for_test();
        TEST_ASSERT(g4usb_panel_hall_note_edge(G4INPUT_PHY_PANEL_POSTURE, 1) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 0 && g4usb_panel_hall_is_closed() == 0);
        int32_t empty_vals[G4USB_PANEL_HALL_SLOTS] = { 0 };
        uint8_t empty_valid[G4USB_PANEL_HALL_SLOTS] = { 0 };
        /* 即使 fallback_dir=(0,0) 也不能覆盖已建立的 live 贴合机背态 */
        TEST_ASSERT(g4usb_panel_hall_init_from_hw_levels(empty_vals, empty_valid, 0, 0) == 0);
        int32_t v70ff = -1, v7103 = -1;
        int live70ff = 0, live7103 = 0;
        TEST_ASSERT(g4usb_panel_hall_lookup(G4INPUT_PHY_PANEL_POSTURE, &v70ff, &live70ff) == 1 &&
                    v70ff == 1 && live70ff == 1);
        TEST_ASSERT(g4usb_panel_hall_lookup(G4INPUT_PHY_PANEL_NORMAL_REAR, &v7103, &live7103) == 1 &&
                    v7103 == 1 && live7103 == 1);
        TEST_ASSERT(g4usb_panel_hall_is_selfie() == 0 && g4usb_panel_hall_is_closed() == 0);

        /* c) 扣合朝内休眠 (0x70ff=4 -> closed=1)，唤醒时收到 0x7105=1 拉开屏幕边沿，立即解除 closed=1 且 WBI_WAKE 不回退 */
        TEST_ASSERT(g4usb_panel_hall_note_edge(G4INPUT_PHY_PANEL_POSTURE, 4) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 1);
        TEST_ASSERT(g4usb_panel_hall_note_edge(G4INPUT_PHY_PANEL_HINGE_OPEN, 1) == 1);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 0);
        TEST_ASSERT(g4usb_panel_hall_init_from_hw_levels(empty_vals, empty_valid, 1, 1) == 0);
        TEST_ASSERT(g4usb_panel_hall_is_closed() == 0);
        g4usb_panel_hall_reset_for_test();
    }
    printf("[PASS 89] WBI/STR 冷热启动霍尔保真与蓝牙关机防 0x2bf 抢占单元测试通过\n");

    /* =========================================================================
     * [PASS 90] 五项新功能全链路单元测试:
     *   1) 间隔拍摄/延时摄影 (0x00f9..0x00fe, 0x0100, 0x0102 解锁，0x00ff/0x0101 重复旧项保持隐藏，不支持的五代直出 0x0062/0x00d1 不误开)；
     *   2) 录像红框提示 (0x0147 解锁 + 0x074489cc 解灰 + BKID 0x02cf031e 虚拟默认 0=开、KV 覆写优先)；
     *   3) B 门定时器 (0x015d..0x015f 解锁 + 0x02b198ae/0x02b198d2 钩子与状态机到期投递 0x020f004a、450ms S2 兜底、手动取消防双发)；
     *   4) 全时 DMF (0x01a3) + 回放显示对焦框 (0x01fc 解锁 + 0x074369e8 解灰 + 0x02dea308 回放自定键解锁 + BKID 0x02cf03cc 虚拟默认 1=开)；
     *   5) S-Log/HLG Gamma 监看辅助 (0x02b15332 钩子 -> VPH PanelOut Slot0 + 16 源模板 LUT/3x3 宽色域矩阵实时切换、严格单调、白点中性无偏色、0x02de7728 回放自定键解锁与关闭原厂恢复)。
     * ========================================================================= */
    {
        /* 1) 菜单可见性目标表核验 */
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x00f9u) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x00fau) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x00fbu) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x00fcu) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x00fdu) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x00feu) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x0100u) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x0102u) == 1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x00ffu) == -1 &&
                    g4menu_hw_target_vis(0x00f9u, 0x0101u) == -1 &&
                    g4menu_hw_target_vis(0u, 0x0062u) != 1 &&
                    g4menu_hw_target_vis(0u, 0x00d1u) != 1);
        TEST_ASSERT(g4menu_hw_target_vis(0u, 0x0147u) == 1 &&
                    g4menu_hw_target_vis(0u, 0x015du) == 1 &&
                    g4menu_hw_target_vis(0x015du, 0x015eu) == 1 &&
                    g4menu_hw_target_vis(0x015du, 0x015fu) == 1 &&
                    g4menu_hw_target_vis(0u, 0x01a3u) == 1 &&
                    g4menu_hw_target_vis(0u, 0x01fcu) == 1);

        /* 2) 回放自定键表补丁 (0x0386 Gamma辅助 / 0x01fc 显示对焦框) 与运行态禁能字节清理 */
        uintptr_t app90 = (uintptr_t)fake_app;
        uint8_t *ck_gamma = (uint8_t *)(app90 + G4MENU_APPFW_OFF_PB_CKEY_GAMMA_ASSIST);
        uint8_t *ck_af    = (uint8_t *)(app90 + G4MENU_APPFW_OFF_PB_CKEY_DISP_AF_AREA);
        memset(ck_gamma, 0, 16u);
        memset(ck_af, 0, 16u);
        uint32_t fid_386 = 0x0386u, fid_1fc = 0x01fcu;
        memcpy(ck_gamma, &fid_386, 4u);
        memcpy(ck_af, &fid_1fc, 4u);
        ck_gamma[0x06u] = 1u; ck_gamma[0x09u] = 1u; ck_gamma[0x0cu] = 0u;
        ck_af[0x06u]    = 1u; ck_af[0x09u]    = 1u; ck_af[0x0cu]    = 0u;
        memset((void *)(app90 + G4MENU_APPFW_OFF_EMPHASIS_REC_VIS_BYTE), 1, 3u);
        memset((void *)(app90 + G4MENU_APPFW_OFF_DISP_AF_AREA_VIS_BYTE), 1, 3u);
        g4menu_sync_emount_shutter_visibility(app90, 1);
        TEST_ASSERT(ck_gamma[0x0cu] == 1u && ck_af[0x0cu] == 1u);
        for (unsigned bi = 0u; bi < 3u; ++bi) {
            TEST_ASSERT(*(const uint8_t *)(app90 + G4MENU_APPFW_OFF_EMPHASIS_REC_VIS_BYTE + bi) == 0u &&
                        *(const uint8_t *)(app90 + G4MENU_APPFW_OFF_DISP_AF_AREA_VIS_BYTE + bi) == 0u);
        }

        /* 3) Backup 1 字节宽度与录像红框/回放对焦框虚拟默认值 */
        g4backup_reset_all_state_for_test();
        g4backup_set_store_path("/tmp/test_g5_backup_pass90_nonexistent.kv");
        (void)unlink("/tmp/test_g5_backup_pass90_nonexistent.kv");
        TEST_ASSERT(g4backup_native_byte(G4BACKUP_BKID_INTERVAL_REC) == 1 &&
                    g4backup_native_byte(G4BACKUP_BKID_EMPHASIS_DUR_REC) == 1 &&
                    g4backup_native_byte(G4BACKUP_BKID_DISPLAY_AF_AREA) == 1 &&
                    g4backup_native_byte(G4BACKUP_BKID_GAMMA_DISP_ASSIST) == 1 &&
                    g4backup_native_byte(G4BACKUP_BKID_GAMMA_DISP_ASSIST_TYPE) == 1 &&
                    g4backup_native_byte(G4BACKUP_BKID_BULB_TIMER) == 1 &&
                    g4backup_native_byte(G4BACKUP_BKID_FULL_TIME_DMF) == 1);
        uint8_t vbuf90[4] = { 9u, 9u, 9u, 9u };
        uint16_t vsz90 = 0u;
        pthread_mutex_lock(&g4backup_lock);
        (void)g4backup_load_locked();
        TEST_ASSERT(g4backup_get_virtual_default_locked(G4BACKUP_BKID_EMPHASIS_DUR_REC, vbuf90, &vsz90) == 1 &&
                    vsz90 == 1u && vbuf90[0] == 0u); /* 0 = 开 */
        TEST_ASSERT(g4backup_get_virtual_default_locked(G4BACKUP_BKID_DISPLAY_AF_AREA, vbuf90, &vsz90) == 1 &&
                    vsz90 == 1u && vbuf90[0] == 1u); /* 1 = 开 */
        uint8_t user_off_emph = 1u, user_off_af = 0u;
        TEST_ASSERT(g4backup_kv_upsert_locked(0u, G4BACKUP_BKID_EMPHASIS_DUR_REC, 1u, &user_off_emph) == 0 &&
                    g4backup_kv_upsert_locked(0u, G4BACKUP_BKID_DISPLAY_AF_AREA, 1u, &user_off_af) == 0);
        TEST_ASSERT(g4backup_get_virtual_default_locked(G4BACKUP_BKID_EMPHASIS_DUR_REC, vbuf90, &vsz90) == 0 &&
                    g4backup_get_virtual_default_locked(G4BACKUP_BKID_DISPLAY_AF_AREA, vbuf90, &vsz90) == 0);
        pthread_mutex_unlock(&g4backup_lock);
        uint8_t eff_v = 0xffu;
        int from_kv = 0;
        TEST_ASSERT(g4backup_read_effective_bkid_u8(G4BACKUP_BKID_EMPHASIS_DUR_REC, &eff_v, &from_kv, 0u) == 0 &&
                    from_kv == 1 && eff_v == 1u);
        TEST_ASSERT(g4backup_read_effective_bkid_u8(G4BACKUP_BKID_DISPLAY_AF_AREA, &eff_v, &from_kv, 1u) == 0 &&
                    from_kv == 1 && eff_v == 0u);
        g4backup_reset_all_state_for_test();

        /* 4) B 门定时器状态机与 0x02b198ae / 0x02b198d2 钩子验证 */
        g4bulb_reset_for_test();
        uint32_t bulb_in[3] = { 0u, 0u, 15u }; /* cam=0, setting_bulb_timer=0(开), dur=15s */
        uint32_t bulb_err = 99u;
        g4extras_hook_set_bulb_timer(bulb_in, &bulb_err);
        TEST_ASSERT(bulb_err == 0u && g4bulb_is_exposing() == 0);
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 15u, 1000ULL) == G4BULB_ACT_NONE && g4bulb_is_exposing() == 1);
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 15u, 15999ULL) == G4BULB_ACT_NONE);
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 15u, 16000ULL) == G4BULB_ACT_SEND_STOP_EVT);
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 15u, 16200ULL) == G4BULB_ACT_NONE);
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 15u, 16450ULL) == G4BULB_ACT_FALLBACK_S2);
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 15u, 16900ULL) == G4BULB_ACT_NONE);
        TEST_ASSERT(g4bulb_poll_tick(0u, 0u, 15u, 17000ULL) == G4BULB_ACT_NONE && g4bulb_is_exposing() == 0);

        /* 手动提前按快门取消 (0x02b198d2) 后绝不二次触发停曝；菜单关闭 (val=1) 亦不触发 */
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 10u, 20000ULL) == G4BULB_ACT_NONE);
        bulb_err = 77u;
        g4extras_hook_cancel_bulb_timer(bulb_in, &bulb_err);
        TEST_ASSERT(bulb_err == 0u);
        TEST_ASSERT(g4bulb_poll_tick(2u, 0u, 10u, 30000ULL) == G4BULB_ACT_NONE &&
                    g4bulb_poll_tick(2u, 0u, 10u, 31000ULL) == G4BULB_ACT_NONE);
        TEST_ASSERT(g4bulb_poll_tick(0u, 0u, 10u, 31100ULL) == G4BULB_ACT_NONE);
        TEST_ASSERT(g4bulb_poll_tick(2u, 1u, 10u, 40000ULL) == G4BULB_ACT_NONE &&
                    g4bulb_poll_tick(2u, 1u, 10u, 55000ULL) == G4BULB_ACT_NONE);
        g4bulb_disarm_active();
        TEST_ASSERT(g4bulb_is_exposing() == 0);
        g4bulb_reset_for_test();

        /* 5) S-Log2 / S-Log3 / HLG Gamma 监看辅助 VPH 硬件 LUT + 色域矩阵验证 */
        test_p3_vph_mem_t *vm90 = (test_p3_vph_mem_t *)calloc(1u, sizeof(*vm90));
        TEST_ASSERT(vm90 != NULL);
        test_p3_seed_identity_hw(&vm90->slot0);
        test_p3_seed_identity_hw(&vm90->src0);
        vm90->sel = 0u;
        g4cal_prm_t zero_p = { 0, 0, 0, 0, 0 };
        g4cal_hw_t hw_off;
        g4cal_build_hw_ex(&vm90->slot0, zero_p, G4CAL_GAMMA_ASSIST_OFF, &hw_off);
        TEST_ASSERT(memcmp(&hw_off, &vm90->slot0, sizeof(hw_off)) == 0);

        for (uint32_t m = G4CAL_GAMMA_ASSIST_SLOG2; m <= G4CAL_GAMMA_ASSIST_HLG_709; ++m) {
            g4cal_hw_t hw_m;
            g4cal_build_hw_ex(&vm90->slot0, zero_p, m, &hw_m);
            for (uint32_t ch = 0u; ch < 3u; ++ch) {
                TEST_ASSERT(hw_m.lut_ch[ch][0] == 0u && hw_m.lut_ch[ch][32] == 2047u);
                for (uint32_t i = 1u; i < 33u; ++i) {
                    TEST_ASSERT(hw_m.lut_ch[ch][i] >= hw_m.lut_ch[ch][i - 1u] &&
                                hw_m.lut_ch[ch][i] <= 2047u);
                }
            }
            /* 验证每行中性灰和约为 512 (1.0)，确保白点与中性灰绝不偏色 */
            for (int r = 0; r < 3; ++r) {
                int32_t row_sum = 0;
                for (int c = 0; c < 3; ++c) {
                    uint16_t raw = hw_m.mtx_a[c * 3 + r] & 0x7FFu;
                    int32_t sv = (raw & 0x400u) ? ((int32_t)raw - 2048) : (int32_t)raw;
                    row_sum += sv;
                }
                TEST_ASSERT(row_sum >= 510 && row_sum <= 514);
            }
            if (m == G4CAL_GAMMA_ASSIST_SLOG3) {
                /* S-Log3: 3.125% IRE 压黑去灰雾 (=0)，18% 灰 (i=13, CV~420) 还原至 ~41% IRE (~837)，90% 白 (i=20) ~85% IRE */
                TEST_ASSERT(hw_m.lut_ch[0][1] == 0u &&
                            hw_m.lut_ch[0][13] >= 800u && hw_m.lut_ch[0][13] <= 880u &&
                            hw_m.lut_ch[0][20] >= 1680u && hw_m.lut_ch[0][20] <= 1820u &&
                            hw_m.mtx_a[0] > 650u);
            } else if (m == G4CAL_GAMMA_ASSIST_HLG_709) {
                TEST_ASSERT(hw_m.mtx_a[0] == 512u && hw_m.mtx_a[4] == 512u && hw_m.mtx_a[8] == 512u);
            }
        }

        /* 验证 appFw.so gamma_disp_assist_state (0=SLOG2, 1=SLOG3, 2=HLG2020, 3=HLG709, 4=INVALID/OFF) 精确映射 */
        TEST_ASSERT(g4extras_map_appfw_gamma_assist_state(0u) == G4CAL_GAMMA_ASSIST_SLOG2);
        TEST_ASSERT(g4extras_map_appfw_gamma_assist_state(1u) == G4CAL_GAMMA_ASSIST_SLOG3);
        TEST_ASSERT(g4extras_map_appfw_gamma_assist_state(2u) == G4CAL_GAMMA_ASSIST_HLG_2020);
        TEST_ASSERT(g4extras_map_appfw_gamma_assist_state(3u) == G4CAL_GAMMA_ASSIST_HLG_709);
        TEST_ASSERT(g4extras_map_appfw_gamma_assist_state(4u) == G4CAL_GAMMA_ASSIST_OFF);
        TEST_ASSERT(g4extras_map_appfw_gamma_assist_state(99u) == G4CAL_GAMMA_ASSIST_OFF);

        /* 验证 0x02b15332 钩子实时驱动 VPH Slot0 + 16 源模板并与用户屏幕校色叠加、开机 INVALID(4) 零写入、关闭时无损还原 */
        g4cal_reset_for_test();
        g4cal_phys_ops_t cops90 = { test_p3_vph_read, test_p3_vph_write };
        g4cal_set_phys_ops(&cops90, vm90);
        /* 开机默认关闭态: appFw.so 传入 GAMMA_DISP_ASSIST_STATE_INVALID(4)，严禁误开启 HLG709 或写脏 VPH */
        uint32_t gmode_in = 4u, gerr = 77u;
        vm90->dirty_flag = 0u;
        g4extras_hook_set_gamma_disp_assist(&gmode_in, &gerr);
        TEST_ASSERT(gerr == 0u && g4cal_get_gamma_assist_mode() == G4CAL_GAMMA_ASSIST_OFF &&
                    vm90->dirty_flag == 0u && vm90->slot0.mtx_a[0] == 512u);
        /* 切换到 S-Log3: appFw.so 枚举值 1 -> G4CAL_GAMMA_ASSIST_SLOG3 */
        gmode_in = 1u;
        gerr = 99u;
        g4extras_hook_set_gamma_disp_assist(&gmode_in, &gerr);
        TEST_ASSERT(gerr == 0u && g4cal_get_gamma_assist_mode() == G4CAL_GAMMA_ASSIST_SLOG3);
        TEST_ASSERT(vm90->dirty_slot == 0u && vm90->dirty_flag == 1u &&
                    vm90->slot0.lut_ch[0][1] == 0u && vm90->slot0.mtx_a[0] > 650u &&
                    vm90->src0.mtx_a[0] == vm90->slot0.mtx_a[0]);
        /* 64 帧自愈亦对纯 Gamma Assist 激活态生效 */
        test_p3_seed_identity_hw(&vm90->slot0);
        g4cal_poll_frame_tick(64u, 3000ULL);
        TEST_ASSERT(vm90->slot0.mtx_a[0] > 650u);
        /* 切回 INVALID(4=OFF) 后完整恢复出厂单位矩阵与线性 LUT */
        gmode_in = 4u;
        gerr = 88u;
        g4extras_hook_set_gamma_disp_assist(&gmode_in, &gerr);
        TEST_ASSERT(gerr == 0u && g4cal_get_gamma_assist_mode() == G4CAL_GAMMA_ASSIST_OFF &&
                    vm90->slot0.mtx_a[0] == 512u && vm90->slot0.lut_ch[0][1] > 50u);
        g4cal_reset_for_test();
        free(vm90);
    }
    printf("[PASS 90] 间隔拍摄/录像红框/B门定时器/全时DMF+回放对焦框/S-Log Gamma监看辅助全链路测试通过\n");

    test_custom_menu_tpcal_wizard();
    test_custom_menu_render_preview();
    test_power_stats_estimate();

    munmap(fake_app, map_sz);
    printf("=== 全部 93 项单元测试全部通过！===\n");
    return 0;
}
