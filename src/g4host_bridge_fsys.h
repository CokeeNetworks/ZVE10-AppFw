#ifndef G4HOST_BRIDGE_MEDIA_H
#error "Include g4host_bridge_media.h instead of g4host_bridge_fsys.h directly."
#endif

#ifndef G4HOST_BRIDGE_FSYS_H
#define G4HOST_BRIDGE_FSYS_H

/*
 * ============================================================================
 * 模块 1b：PrFILE2 / Fsys_* 跨代结构体与 C-API 桥接子模块 (A5 拆分)
 *   - appFw.so Fsys_Mount / GetDriveLetter / GetDriveInfo / GetDeviceInfo / GetFreeSpace 翻译钩子
 *   - libmp5.so / libOb5.so / appFw.so GOT 级别的 Fsys_* C-API 适配与 Fsys_FormatV2 安全护栏
 *   - 五代 /usr/share/avsystemsound/<name>.bin 到四代 Dslr_Emnt_<name>.bin 音效路径映射
 * ============================================================================
 */

#ifdef __cplusplus
extern "C" {
#endif

#define G4MEDIA_FSYS_G5_DRIVE_INFO_SIZE   0x7cu
#define G4MEDIA_FSYS_G5_FREE_SPACE_SIZE   0x34u

/** 9. Fsys_Mount (0x02b7392c) — 输入 { const char *dev_name, uint8_t rw_flag } */
static void g4media_hook_fsys_mount(g4media_fsys_mount_in_t *in, g4media_fsys_mount_out_t *out)
{
    const char *dev_name = (in && g4media_is_plausible_cstr(in->dev_name)) ? in->dev_name : "";
    uint8_t rw_flag = in ? in->rw_flag : 0u;

    if (strncmp(dev_name, "/dev/mmca", 9u) == 0 && g4media_pre_mount_mmca_cb != NULL) {
        g4media_pre_mount_mmca_cb("fsys_mount");
    }

    if (g4media_orig_fsys_mount) {
        g4media_orig_fsys_mount(in, out);
    } else if (out) {
        memset(out, 0, sizeof(*out));
        out->status = g4media_conv_fsys_err(-1);
    }
    if (!out) {
        return;
    }
    logf_("G4_MEDIA: Fsys_Mount(dev='%s', rw=%u) 原返回: status=%u drv_letter=0x%02x('%c')",
          dev_name, (unsigned)rw_flag, out->status, (unsigned)out->drv_letter,
          (out->drv_letter >= 0x20u && out->drv_letter < 0x7fu) ? (int)out->drv_letter : '.');

    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    /* 只确认原设备的挂载结果，不对其它节点再次发起挂载。 */
    if (!dev_name[0] || !g4media_is_slot1_dev_name_eligible(dev_name)) return;
    if (out->status != 0u && out->status != G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G5) {
        out->drv_letter = 0u;
        return;
    }
    uint8_t drv = g4media_verified_drive(api, dev_name);
    if (!drv) {
        out->drv_letter = 0u;
        if (out->status == 0u) out->status = g4media_conv_fsys_err(-1);
        logf_("G4_MEDIA: Fsys_Mount('%s') 未确认盘符，等待系统重试 status=%u", dev_name, out->status);
        return;
    }
    out->status = 0u;
    out->drv_letter = drv;
    g4media_cache_store(g4media_get_slot1_media_id(), dev_name, drv);
}

/** 9b. 只返回当前设备仍在线的盘符。 */
static void g4media_hook_fsys_get_drive_letter(g4media_fsys_devname_in_t *in, uint8_t *out_drv)
{
    if (g4media_orig_fsys_get_drv_letter) {
        g4media_orig_fsys_get_drv_letter(in, out_drv);
    } else if (out_drv) {
        *out_drv = 0u;
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!out_drv || !in || !g4media_is_plausible_cstr(in->dev_name)) return;
    if (g4media_is_slot1_dev_name_eligible(in->dev_name))
        *out_drv = g4media_verified_drive(api, in->dev_name);
}

/** 10 & 11. 公共四代->五代 Fsys_GetDriveInfo / Fsys_GetDeviceInfo 结构体翻译器 */
static inline void g4media_translate_g4_fsys_buf(int is_device_info,
                                                 const char *label_tag,
                                                 int g4_rc,
                                                 const uint8_t *g4_buf,
                                                 g4media_fsys_info_out_t *out)
{
    out->status = g4media_conv_fsys_err(g4_rc);
    if (g4_rc == 0) {
        uint16_t raw_flags  = (uint16_t)g4_buf[0] | ((uint16_t)g4_buf[1] << 8);
        uint16_t raw_fstype = (uint16_t)g4_buf[2] | ((uint16_t)g4_buf[3] << 8);
        uint32_t raw_vol_id = (uint32_t)g4_buf[0x24] |
                              ((uint32_t)g4_buf[0x25] << 8) |
                              ((uint32_t)g4_buf[0x26] << 16) |
                              ((uint32_t)g4_buf[0x27] << 24);

        /* 依据 appFw.so @ 0x02b73a58..0x02b73a74 及 0x02b73b1c..0x02b73b38 */
        out->b4 = (uint8_t)(raw_flags & 1u);
        out->b5 = (uint8_t)((raw_flags >> 1) & 1u);
        out->b6 = (uint8_t)((raw_flags >> 2) & 1u);
        out->b7 = (uint8_t)((raw_flags >> 5) & 1u);
        out->media_type = 1u; /* SD */
        out->volume_id  = raw_vol_id;
        memcpy(out->volume_label, g4_buf + 0x0au, 0x18u);
        out->volume_label[0x18] = '\0';
        out->fs_type_g5 = g4media_translate_fs_type(raw_fstype);
        logf_("G4_MEDIA: %s(%s) -> g4_rc=0 flags=0x%04x g4_fs=0x%04x->0x%02x label='%s' vol=0x%x",
              is_device_info ? "Fsys_GetDeviceInfo" : "Fsys_GetDriveInfo",
              label_tag, (unsigned)raw_flags, (unsigned)raw_fstype,
              (unsigned)out->fs_type_g5, out->volume_label, out->volume_id);
    } else {
        logf_("G4_MEDIA: %s(%s) -> g4_rc=0x%x (status=%u)",
              is_device_info ? "Fsys_GetDeviceInfo" : "Fsys_GetDriveInfo",
              label_tag, (unsigned)g4_rc, out->status);
    }
}

static void g4media_hook_fsys_get_drive_info(uint8_t *drv_letter_ptr, g4media_fsys_info_out_t *out)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available || !api->get_drive_info) {
        if (g4media_orig_fsys_get_drive_info) {
            g4media_orig_fsys_get_drive_info(drv_letter_ptr, out);
        } else if (out) {
            memset(out, 0, sizeof(*out));
        }
        return;
    }
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    uint8_t drv = drv_letter_ptr ? *drv_letter_ptr : 0u;
    uint8_t g4_buf[256];
    memset(g4_buf, 0, sizeof(g4_buf));
    int g4_rc = api->get_drive_info(drv, g4_buf);

    char tag[16];
    snprintf(tag, sizeof(tag), "drv=0x%02x", (unsigned)drv);
    g4media_translate_g4_fsys_buf(0, tag, g4_rc, g4_buf, out);
}

static void g4media_hook_fsys_get_device_info(g4media_fsys_devname_in_t *in, g4media_fsys_info_out_t *out)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available || !api->get_device_info) {
        if (g4media_orig_fsys_get_device_info) {
            g4media_orig_fsys_get_device_info(in, out);
        } else if (out) {
            memset(out, 0, sizeof(*out));
        }
        return;
    }
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    const char *dev_name = (in && g4media_is_plausible_cstr(in->dev_name)) ? in->dev_name : NULL;
    uint8_t g4_buf[256];
    memset(g4_buf, 0, sizeof(g4_buf));
    int g4_rc = -1;

    if (dev_name) {
        g4_rc = api->get_device_info(dev_name, g4_buf);
    }
    if (g4_rc != 0 && g4media_is_slot1_dev_name_eligible(dev_name)) {
        g4media_dev_cache_entry_t c;
        if (g4media_cache_lookup_copy(g4media_get_slot1_media_id(), &c) &&
            c.dev_name[0] != '\0' && (!dev_name || strcmp(c.dev_name, dev_name) != 0)) {
            memset(g4_buf, 0, sizeof(g4_buf));
            int rc2 = api->get_device_info(c.dev_name, g4_buf);
            if (rc2 == 0) {
                g4_rc = 0;
                g4media_translate_g4_fsys_buf(1, c.dev_name, g4_rc, g4_buf, out);
                return;
            }
        }
    }

    g4media_translate_g4_fsys_buf(1, dev_name ? dev_name : "<null>", g4_rc, g4_buf, out);
}

/** 12. Fsys_GetFreeSpace 公共四代->五代字节数查询翻译器 */
static inline void g4media_query_g4_free_space(uint8_t drv_letter,
                                               uint32_t *out_status,
                                               uint64_t *out_total_bytes,
                                               uint64_t *out_avail_bytes,
                                               uint64_t *out_free_blk_bytes)
{
    *out_status = 0x29u;
    *out_total_bytes = 0u;
    *out_avail_bytes = 0u;
    *out_free_blk_bytes = 0u;

    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->get_free_space) {
        return;
    }

    uint8_t g4_buf[64];
    memset(g4_buf, 0, sizeof(g4_buf));
    int g4_rc = api->get_free_space(drv_letter, g4_buf);
    *out_status = g4media_conv_fsys_err(g4_rc);

    if (g4_rc == 0) {
        uint32_t total_clst    = (uint32_t)g4_buf[0x00] | ((uint32_t)g4_buf[0x01] << 8) | ((uint32_t)g4_buf[0x02] << 16) | ((uint32_t)g4_buf[0x03] << 24);
        uint32_t free_clst     = (uint32_t)g4_buf[0x04] | ((uint32_t)g4_buf[0x05] << 8) | ((uint32_t)g4_buf[0x06] << 16) | ((uint32_t)g4_buf[0x07] << 24);
        uint32_t free_blk_clst = (uint32_t)g4_buf[0x08] | ((uint32_t)g4_buf[0x09] << 8) | ((uint32_t)g4_buf[0x0a] << 16) | ((uint32_t)g4_buf[0x0b] << 24);
        uint32_t bytes_per_sec = (uint32_t)g4_buf[0x0c] | ((uint32_t)g4_buf[0x0d] << 8) | ((uint32_t)g4_buf[0x0e] << 16) | ((uint32_t)g4_buf[0x0f] << 24);
        uint32_t sec_per_clst  = (uint32_t)g4_buf[0x10] | ((uint32_t)g4_buf[0x11] << 8) | ((uint32_t)g4_buf[0x12] << 16) | ((uint32_t)g4_buf[0x13] << 24);
        uint64_t bytes_per_clst = (uint64_t)bytes_per_sec * (uint64_t)sec_per_clst;

        *out_total_bytes    = (uint64_t)total_clst * bytes_per_clst;
        *out_avail_bytes    = (uint64_t)free_clst * bytes_per_clst;
        *out_free_blk_bytes = (uint64_t)free_blk_clst * bytes_per_clst;
    }
}

/** 12a. Fsys_GetFreeSpace #1 (0x02b73ce8, 0x38B 输出) */
static void g4media_hook_fsys_get_free_space(uint8_t *drv_letter_ptr, g4media_fsys_freespace_out_t *out)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available || !api->get_free_space) {
        if (g4media_orig_fsys_get_free_space) {
            g4media_orig_fsys_get_free_space(drv_letter_ptr, out);
        } else if (out) {
            memset(out, 0, sizeof(*out));
        }
        return;
    }

    uint8_t drv = drv_letter_ptr ? *drv_letter_ptr : 0u;
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    g4media_query_g4_free_space(drv, &out->status, &out->bytes_08, &out->bytes_10, &out->bytes_18);

    static uint32_t log_cnt = 0u;
    if (log_cnt < 12u || out->status != 0u) {
        log_cnt++;
        logf_("G4_MEDIA: Fsys_GetFreeSpace#1(drv=0x%02x) -> status=%u total=%llu avail=%llu blk=%llu",
              (unsigned)drv, out->status,
              (unsigned long long)out->bytes_08,
              (unsigned long long)out->bytes_10,
              (unsigned long long)out->bytes_18);
    }
}

/** 12b. Fsys_GetFreeSpace #2 (0x02b73e80, 0x14B avail/total/status 输出) */
static void g4media_hook_fsys_get_free_space2(uint8_t *drv_letter_ptr, g4media_fsys_freespace2_out_t *out)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available || !api->get_free_space) {
        if (g4media_orig_fsys_get_free_space2) {
            g4media_orig_fsys_get_free_space2(drv_letter_ptr, out);
        } else if (out) {
            memset(out, 0, sizeof(*out));
        }
        return;
    }

    uint8_t drv = drv_letter_ptr ? *drv_letter_ptr : 0u;
    if (!out) {
        return;
    }
    uint64_t total_bytes = 0u;
    uint64_t avail_bytes = 0u;
    uint64_t dummy_blk = 0u;
    uint32_t st = 0x29u;
    memset(out, 0, sizeof(*out));
    g4media_query_g4_free_space(drv, &st, &total_bytes, &avail_bytes, &dummy_blk);

    out->avail_lo = (uint32_t)(avail_bytes & 0xffffffffu);
    out->avail_hi = (uint32_t)((avail_bytes >> 32) & 0xffffffffu);
    out->total_lo = (uint32_t)(total_bytes & 0xffffffffu);
    out->total_hi = (uint32_t)((total_bytes >> 32) & 0xffffffffu);
    out->status   = st;

    static uint32_t log_cnt2 = 0u;
    if (log_cnt2 < 12u || st != 0u) {
        log_cnt2++;
        logf_("G4_MEDIA: Fsys_GetFreeSpace#2(drv=0x%02x) -> status=%u total=%llu avail=%llu",
              (unsigned)drv, st,
              (unsigned long long)total_bytes,
              (unsigned long long)avail_bytes);
    }
}

/**
 * @brief 将五代 appFw.so 请求的 /usr/share/avsystemsound/<name>.bin 映射为四代 Dslr_Emnt_<name>.bin 候选路径
 */
static inline int g4media_resolve_beep_sound_path(const char *orig_path,
                                                  char *cand1, size_t cand1_cap,
                                                  char *cand2, size_t cand2_cap)
{
    static const char prefix[] = "/usr/share/avsystemsound/";
    static const size_t prefix_len = sizeof(prefix) - 1u;

    if (cand1 != NULL && cand1_cap > 0u) cand1[0] = '\0';
    if (cand2 != NULL && cand2_cap > 0u) cand2[0] = '\0';
    if (orig_path == NULL || cand1 == NULL || cand1_cap == 0u) {
        return 0;
    }
    if (strncmp(orig_path, prefix, prefix_len) != 0) {
        return 0;
    }
    const char *base = orig_path + prefix_len;
    if (base[0] == '\0' || strchr(base, '/') != NULL || strncmp(base, "Dslr_Emnt_", 10u) == 0) {
        return 0;
    }

    int n1 = snprintf(cand1, cand1_cap, "%sDslr_Emnt_%s", prefix, base);
    if (n1 < 0 || (size_t)n1 >= cand1_cap) {
        cand1[0] = '\0';
        return 0;
    }

    if (cand2 != NULL && cand2_cap > 0u) {
        const char *fb_name = NULL;
        if (strcmp(base, "Shutter_BOF_KaSha.bin") == 0) {
            fb_name = "Dslr_Emnt_Shutter_Ka.bin";
        } else if (strcmp(base, "SelfTimer.bin") == 0) {
            fb_name = "Dslr_Emnt_SelfTimer_RemoteRelease.bin";
        } else if (strcmp(base, "Dsc_Startup.bin") == 0) {
            fb_name = "Dslr_Emnt_T_On.bin";
        } else if (strcmp(base, "Dsc_Shutdown.bin") == 0) {
            fb_name = "Dslr_Emnt_T_Off.bin";
        } else if (strcmp(base, "20fps_KaSha.bin") == 0) {
            fb_name = "Dslr_Emnt_10FPS_Kasha.bin";
        }
        if (fb_name != NULL) {
            int n2 = snprintf(cand2, cand2_cap, "%s%s", prefix, fb_name);
            if (n2 < 0 || (size_t)n2 >= cand2_cap) {
                cand2[0] = '\0';
            }
        }
    }
    return 1;
}

static inline uint8_t g4media_upper_drv(uint8_t drv)
{
    if (drv >= 'a' && drv <= 'z') {
        return (uint8_t)(drv - ('a' - 'A'));
    }
    return drv;
}

static inline int g4media_is_drive_mounted_in_g4(uint8_t drv_letter)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->available || !api->get_mount_drives) {
        return 0;
    }
    uint8_t up = g4media_upper_drv(drv_letter);
    if (up < 'A' || up > 'Z') {
        return 0;
    }
    uint32_t mask = api->get_mount_drives();
    return ((mask & (1u << (unsigned)(up - 'A'))) != 0u) ? 1 : 0;
}

/**
 * @brief 将四代 Fsys_GetDriveInfo / Fsys_GetDeviceInfo (0x38 B) 精准翻译为五代 ABI (0x7c B)
 */
static inline void g4media_translate_drive_info_g4_to_g5(uint8_t drv_letter, const uint8_t *g4_buf, void *g5_out_void)
{
    if (!g5_out_void) {
        return;
    }
    uint8_t *g5 = (uint8_t *)g5_out_void;
    memset(g5, 0, G4MEDIA_FSYS_G5_DRIVE_INFO_SIZE);
    if (!g4_buf) {
        return;
    }

    uint16_t flags    = g4media_rd16(g4_buf + 0x00u);
    uint16_t g5_flags = (uint16_t)(flags & 0x07u);
    uint16_t dev_type = g4media_rd16(g4_buf + 0x02u);
    uint32_t unit_sz  = g4media_rd32(g4_buf + 0x04u);
    uint16_t mclass   = g4media_rd16(g4_buf + 0x08u);
    uint32_t vol_id   = g4media_rd32(g4_buf + 0x24u);
    uint16_t fs_type  = g4media_rd16(g4_buf + 0x28u);

    g4media_wr16(g5 + 0x00u, g5_flags);
    g4media_wr16(g5 + 0x02u, dev_type);
    g4media_wr32(g5 + 0x04u, unit_sz);
    g4media_wr16(g5 + 0x14u, mclass);
    memcpy(g5 + 0x16u, g4_buf + 0x0au, 24u);
    g4media_wr32(g5 + 0x58u, vol_id);
    g4media_wr16(g5 + 0x5cu, fs_type);
    g5[0x6cu] = (g5_flags != 0u) ? 1u : 0u;
    g5[0x6du] = g4media_upper_drv(drv_letter);
}

/**
 * @brief 将四代 Fsys_GetFreeSpace (0x24 B) 精准翻译为五代 ABI (0x34 B)
 */
static inline void g4media_translate_free_space_g4_to_g5(const uint8_t *g4_buf, void *g5_out_void)
{
    if (!g5_out_void) {
        return;
    }
    uint8_t *g5 = (uint8_t *)g5_out_void;
    memset(g5, 0, G4MEDIA_FSYS_G5_FREE_SPACE_SIZE);
    if (!g4_buf) {
        return;
    }

    uint32_t total_clst = g4media_rd32(g4_buf + 0x00u);
    uint32_t free_clst  = g4media_rd32(g4_buf + 0x04u);
    uint32_t blk_clst   = g4media_rd32(g4_buf + 0x08u);
    uint32_t bps        = g4media_rd32(g4_buf + 0x0cu);
    uint32_t spc        = g4media_rd32(g4_buf + 0x10u);
    uint32_t flags      = g4media_rd32(g4_buf + 0x14u);

    g4media_wr32(g5 + 0x00u, total_clst);
    g4media_wr32(g5 + 0x04u, free_clst);
    g4media_wr32(g5 + 0x08u, blk_clst);
    g4media_wr32(g5 + 0x0cu, free_clst);
    g4media_wr32(g5 + 0x18u, spc);
    g4media_wr32(g5 + 0x1cu, bps);
    g4media_wr32(g5 + 0x20u, flags);
}

static int g4media_c_fsys_get_drive_info(uint8_t drv_letter, void *out_g5)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->get_drive_info) {
        if (out_g5) memset(out_g5, 0, G4MEDIA_FSYS_G5_DRIVE_INFO_SIZE);
        return (int)0x80010002u;
    }

    uint8_t g4_buf[64];
    memset(g4_buf, 0, sizeof(g4_buf));
    int rc = api->get_drive_info(drv_letter, g4_buf);
    if (rc == 0) {
        g4media_translate_drive_info_g4_to_g5(drv_letter, g4_buf, out_g5);
    } else if (out_g5) {
        memset(out_g5, 0, G4MEDIA_FSYS_G5_DRIVE_INFO_SIZE);
    }

    if (g4media_cfys_take_log_slot(rc != 0)) {
        const uint8_t *g5 = (const uint8_t *)out_g5;
        uint16_t raw_flags = (rc == 0) ? g4media_rd16(g4_buf + 0x00u) : 0u;
        uint32_t unit_sz   = (rc == 0) ? g4media_rd32(g4_buf + 0x04u) : 0u;
        uint16_t mclass    = (rc == 0) ? g4media_rd16(g4_buf + 0x08u) : 0u;
        logf_("G4_MEDIA_CFYS: GetDriveInfo(drv='%c'/0x%02x) -> rc=0x%x raw_flags=0x%04x g5_flags=0x%04x dev=0x%04x fs=0x%04x unit=0x%x mclass=0x%04x vol=0x%08x ro=%u",
              (drv_letter >= 0x20u && drv_letter < 0x7fu) ? (int)drv_letter : '.',
              (unsigned)drv_letter, (unsigned)rc,
              (unsigned)raw_flags,
              g5 ? (unsigned)g4media_rd16(g5 + 0x00u) : 0u,
              g5 ? (unsigned)g4media_rd16(g5 + 0x02u) : 0u,
              g5 ? (unsigned)g4media_rd16(g5 + 0x5cu) : 0u,
              (unsigned)unit_sz, (unsigned)mclass,
              g5 ? (unsigned)g4media_rd32(g5 + 0x58u) : 0u,
              g5 ? (unsigned)g5[0x6cu] : 0u);
    }
    if (rc == 0 && g4media_upper_drv(drv_letter) == 'A' &&
        !__sync_lock_test_and_set(&g4media_drive_raw_logged, 1u)) {
        logf_("G4_MEDIA_DRV_RAW: w0..7=[%08x %08x %08x %08x %08x %08x %08x %08x] w8..13=[%08x %08x %08x %08x %08x %08x]",
              g4media_rd32(g4_buf + 0x00u), g4media_rd32(g4_buf + 0x04u), g4media_rd32(g4_buf + 0x08u), g4media_rd32(g4_buf + 0x0cu),
              g4media_rd32(g4_buf + 0x10u), g4media_rd32(g4_buf + 0x14u), g4media_rd32(g4_buf + 0x18u), g4media_rd32(g4_buf + 0x1cu),
              g4media_rd32(g4_buf + 0x20u), g4media_rd32(g4_buf + 0x24u), g4media_rd32(g4_buf + 0x28u), g4media_rd32(g4_buf + 0x2cu),
              g4media_rd32(g4_buf + 0x30u), g4media_rd32(g4_buf + 0x34u));
    }
    return rc;
}

static int g4media_c_fsys_get_device_info(const char *dev_name, void *out_g5)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->get_device_info) {
        if (out_g5) memset(out_g5, 0, G4MEDIA_FSYS_G5_DRIVE_INFO_SIZE);
        return (int)0x80010002u;
    }

    uint8_t g4_buf[64];
    memset(g4_buf, 0, sizeof(g4_buf));
    int rc = api->get_device_info(dev_name, g4_buf);
    if (rc == 0) {
        uint8_t drv = (g4media_is_plausible_cstr(dev_name) && api->get_drive_letter)
                          ? api->get_drive_letter(dev_name) : 0u;
        g4media_translate_drive_info_g4_to_g5(drv, g4_buf, out_g5);
    } else if (out_g5) {
        memset(out_g5, 0, G4MEDIA_FSYS_G5_DRIVE_INFO_SIZE);
    }

    if (g4media_cfys_take_log_slot(rc != 0)) {
        logf_("G4_MEDIA_CFYS: GetDeviceInfo('%s') -> rc=0x%x",
              g4media_is_plausible_cstr(dev_name) ? dev_name : "", (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_get_free_space(uint8_t drv_letter, void *out_g5)
{
    uint8_t req_drv = drv_letter;
    if (drv_letter == (uint8_t)'_' || drv_letter == 0u) {
        (void)g4media_try_recover_unmounted_slot1(g4media_mpr_mono_ms());
        uint8_t real_drv = 0u;
        if (g4media_probe_real_sd(g4media_get_slot1_media_id(), NULL, 0u, &real_drv) &&
            real_drv >= (uint8_t)'A' && real_drv <= (uint8_t)'Z') {
            drv_letter = real_drv;
        }
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->get_free_space) {
        if (out_g5) memset(out_g5, 0, G4MEDIA_FSYS_G5_FREE_SPACE_SIZE);
        return (int)0x80010002u;
    }

    uint8_t g4_buf[64];
    memset(g4_buf, 0, sizeof(g4_buf));
    int rc = api->get_free_space(drv_letter, g4_buf);
    if (rc == 0) {
        g4media_translate_free_space_g4_to_g5(g4_buf, out_g5);
    } else if (out_g5) {
        memset(out_g5, 0, G4MEDIA_FSYS_G5_FREE_SPACE_SIZE);
    }

    if (g4media_cfys_take_log_slot(rc != 0 || req_drv != drv_letter)) {
        const uint8_t *g5 = (const uint8_t *)out_g5;
        logf_("G4_MEDIA_CFYS: GetFreeSpace(drv='%c'/0x%02x eff='%c'/0x%02x) -> rc=0x%x total=%u free=%u spc=%u bps=%u",
              (req_drv >= 0x20u && req_drv < 0x7fu) ? (int)req_drv : '.',
              (unsigned)req_drv,
              (drv_letter >= 0x20u && drv_letter < 0x7fu) ? (int)drv_letter : '.',
              (unsigned)drv_letter, (unsigned)rc,
              g5 ? g4media_rd32(g5 + 0x00u) : 0u,
              g5 ? g4media_rd32(g5 + 0x04u) : 0u,
              g5 ? g4media_rd32(g5 + 0x18u) : 0u,
              g5 ? g4media_rd32(g5 + 0x1cu) : 0u);
    }
    return rc;
}

static int g4media_c_fsys_mount(const char *dev_name, uint32_t mode, uint8_t *out_drv, void *opt)
{
    if (g4media_is_plausible_cstr(dev_name) && strncmp(dev_name, "/dev/mmca", 9u) == 0 &&
        g4media_pre_mount_mmca_cb != NULL) {
        g4media_pre_mount_mmca_cb("c_fsys_mount");
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = (int)0x80010002u;
    if (api->fsys_mount4) {
        rc = api->fsys_mount4(dev_name, mode, out_drv, opt);
    } else if (api->fsys_mount) {
        rc = api->fsys_mount(dev_name, mode, out_drv);
    }
    if (out_drv && g4media_is_plausible_cstr(dev_name) && g4media_is_slot1_dev_name_eligible(dev_name)) {
        uint8_t drv = 0u;
        if (rc == 0 || (uint32_t)rc == G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G4) {
            drv = g4media_verified_drive(api, dev_name);
            if (drv) {
                g4media_cancel_unmount_recovery();
                g4media_cache_store(g4media_get_slot1_media_id(), dev_name, drv);
            }
            else if (rc == 0) rc = (int)0x80010002u;
        }
        *out_drv = drv;
    }
    if (g4media_cfys_take_log_slot(rc != 0 && (uint32_t)rc != G4MEDIA_FSYS_ERR_ALREADY_MOUNT_G4)) {
        logf_("G4_MEDIA_CFYS: Mount('%s', mode=0x%x) -> rc=0x%x drv=0x%02x",
              g4media_is_plausible_cstr(dev_name) ? dev_name : "", mode, (unsigned)rc,
              out_drv ? (unsigned)*out_drv : 0u);
    }
    return rc;
}

static int g4media_c_fsys_unmount(uint8_t drv_letter, uint32_t opt)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->fsys_unmount ? api->fsys_unmount(drv_letter, opt) : (int)0x80010002u;
    if (rc == 0) {
        uint32_t s1_id = g4media_get_slot1_media_id();
        g4media_dev_cache_entry_t slot1_c;
        int known = g4media_cache_lookup_copy(s1_id, &slot1_c);
        uint8_t up = g4media_upper_drv(drv_letter);
        /* 缓存可能尚无盘符，不能让上次的 writable=1 跨过卸载。 */
        if (!known || !up || !slot1_c.drv_letter || g4media_upper_drv(slot1_c.drv_letter) == up) {
            g4media_slot1_offline(s1_id);
            if (up == 'A') {
                g4media_arm_post_wake_unmount_recovery(opt, g4media_mpr_mono_ms());
            }
        }
        if (up) g4media_cache_clear_by_drv(up);
        if (g4media_on_unmount_cb != NULL) {
            g4media_on_unmount_cb(drv_letter);
        }
    }
    logf_("G4_MEDIA_CFYS: Unmount(drv='%c'/0x%02x, opt=0x%x) -> rc=0x%x caller=%p",
          (drv_letter >= 0x20u && drv_letter < 0x7fu) ? (int)drv_letter : '.',
          (unsigned)drv_letter, opt, (unsigned)rc, __builtin_return_address(0));
    return rc;
}

static int g4media_c_fsys_find_first(const char *pattern, uint32_t attr, void *out_find_info)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->find_first ? api->find_first(pattern, attr, out_find_info) : (int)0x80010002u;
    if (g4media_cfys_take_log_slot(rc != 0 && rc != 2)) {
        logf_("G4_MEDIA_CFYS: FindFirst('%s', attr=0x%x) -> rc=0x%x",
              g4media_is_plausible_cstr(pattern) ? pattern : "", attr, (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_find_next(void *find_info)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->find_next ? api->find_next(find_info) : (int)0x80010002u;
    if (rc != 0 && rc != 2 && g4media_cfys_take_log_slot(1)) {
        logf_("G4_MEDIA_CFYS: FindNext(%p) -> rc=0x%x", find_info, (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_stat(const char *path, void *out_stat)
{
    if (g4media_is_plausible_cstr(path) && path[0] == '_' && path[1] == ':') {
        (void)g4media_try_recover_unmounted_slot1(g4media_mpr_mono_ms());
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_stat ? api->f_stat(path, out_stat) : (int)0x80010002u;
    if (g4media_cfys_take_log_slot(rc != 0 && rc != 2)) {
        logf_("G4_MEDIA_CFYS: Stat('%s') -> rc=0x%x caller=%p",
              g4media_is_plausible_cstr(path) ? path : "", (unsigned)rc, __builtin_return_address(0));
    }
    return rc;
}

/* 五代 libmp5::sidb 打开 A:/PRIVATE/DATABASE/DATABASE.BIN (mode=0x7) 时，
 * 若 SD 卡仅有四代目录 (DCIM / PRIVATE/M4ROOT) 而缺 PRIVATE/DATABASE 父目录，
 * 四代 libInfraFsys::Fsys_Open 返回 0x80000030 导致 sidb_err[0x409]、剩余张数/时长恒为 0。
 * 对带创建标志 (mode & 0x04) 的合法盘符路径逐级补建缺失父目录后重试一次（排除原厂 MR CAMPR 探测路径）。 */
static int g4media_fsys_ensure_parent_dirs(const g4media_fsys_api_t *api, const char *path)
{
    if (!api || !api->f_mkdir || !g4media_is_plausible_cstr(path)) {
        return 0;
    }
    char d0 = path[0];
    if (!((d0 >= 'A' && d0 <= 'Z') || (d0 >= 'a' && d0 <= 'z')) ||
        path[1] != ':' || (path[2] != '/' && path[2] != '\\')) {
        return 0;
    }
    if ((strncmp(path + 2, "/SONY/SETTING/", 14u) == 0 ||
         strncmp(path + 2, "\\SONY\\SETTING\\", 14u) == 0) &&
        (strstr(path + 16, "/CAMPR") != NULL || strstr(path + 16, "\\CAMPR") != NULL)) {
        return 0;
    }
    int attempted = 0;
    char dir_buf[128];
    for (size_t i = 3u; i < sizeof(dir_buf) - 1u && path[i] != '\0'; i++) {
        if ((path[i] == '/' || path[i] == '\\') &&
            path[i - 1u] != '/' && path[i - 1u] != '\\') {
            memcpy(dir_buf, path, i);
            dir_buf[i] = '\0';
            (void)api->f_mkdir(dir_buf);
            attempted++;
        }
    }
    return attempted;
}

static int g4media_c_fsys_open(const char *path, uint32_t *out_fd, uint32_t mode)
{
    if (g4media_is_plausible_cstr(path) && path[0] == '_' && path[1] == ':') {
        (void)g4media_try_recover_unmounted_slot1(g4media_mpr_mono_ms());
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_open ? api->f_open(path, out_fd, mode) : (int)0x80010002u;
    if ((uint32_t)rc == 0x80000030u && path != NULL && out_fd != NULL &&
        (mode & 0x04u) != 0u && api->f_mkdir != NULL && api->f_open != NULL) {
        if (g4media_fsys_ensure_parent_dirs(api, path) > 0) {
            int retry_rc = api->f_open(path, out_fd, mode);
            logf_("G4_MEDIA_CFYS: Open auto-mkdir retry('%s', mode=0x%x) -> rc=0x%x fd=0x%x",
                  g4media_is_plausible_cstr(path) ? path : "", mode, (unsigned)retry_rc,
                  (retry_rc == 0) ? *out_fd : 0u);
            rc = retry_rc;
        }
    }
    int mapped_rc = rc;
    /* 四代缺父目录创建/打开失败返回 0x80000030，而五代 sidb/mpr 判定对应五代错误码 0x80000051 */
    if ((uint32_t)rc == 0x80000030u && path != NULL && out_fd != NULL) {
        mapped_rc = (int)0x80000051u;
    }
    /* 只记录原厂 MR 文件访问，不创建目录或伪造档位。 */
    if (g4media_is_plausible_cstr(path) && path[1] == ':' &&
        strncmp(path + 2, "/SONY/SETTING/", 14u) == 0 && strstr(path + 16, "/CAMPR")) {
        static volatile uint32_t mr_opens;
        uint32_t n = __sync_add_and_fetch(&mr_opens, 1u);
        if (n <= 16u || n % 64u == 0u)
            logf_("G4_MR_OPEN #%u: path=%.64s mode=0x%x raw=0x%x mapped=0x%x",
                  n, path, (unsigned)mode, (unsigned)rc, (unsigned)mapped_rc);
    }
    if (g4media_cfys_take_log_slot((mapped_rc != 0 && mapped_rc != 2) ||
                                   (g4media_is_plausible_cstr(path) && strstr(path, "DATABASE") != NULL))) {
        logf_("G4_MEDIA_CFYS: Open('%s', mode=0x%x) -> rc=0x%x%s fd=0x%x",
              g4media_is_plausible_cstr(path) ? path : "", mode, (unsigned)mapped_rc,
              (mapped_rc != rc) ? " (mapped from 0x80000030)" : "",
              rc == 0 && out_fd ? *out_fd : 0u);
    }
    return mapped_rc;
}

static int g4media_c_fsys_close(uint32_t fd)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    return api->f_close ? api->f_close(fd) : (int)0x80010002u;
}

static int g4media_c_fsys_mkdir(const char *path)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_mkdir ? api->f_mkdir(path) : (int)0x80010002u;
    if (g4media_cfys_take_log_slot(rc != 0)) {
        logf_("G4_MEDIA_CFYS: Mkdir('%s') -> rc=0x%x",
              g4media_is_plausible_cstr(path) ? path : "", (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_remove(const char *path)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_remove ? api->f_remove(path) : (int)0x80010002u;
    if (g4media_cfys_take_log_slot(rc != 0)) {
        logf_("G4_MEDIA_CFYS: Remove('%s') -> rc=0x%x",
              g4media_is_plausible_cstr(path) ? path : "", (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_chmod(const char *path, uint32_t mode)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_chmod ? api->f_chmod(path, mode) : (int)0x80010002u;
    if (g4media_cfys_take_log_slot(rc != 0)) {
        logf_("G4_MEDIA_CFYS: Chmod('%s', mode=0x%x) -> rc=0x%x",
              g4media_is_plausible_cstr(path) ? path : "", mode, (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_read(uint32_t fd, void *buf, uint32_t len)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_read ? api->f_read(fd, buf, len) : (int)0x80010002u;
    if (rc < 0 && g4media_cfys_take_log_slot(1)) {
        logf_("G4_MEDIA_CFYS: Read(fd=0x%x, len=%u) -> rc=0x%x", fd, len, (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_write(uint32_t fd, const void *buf, uint32_t len)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_write ? api->f_write(fd, buf, len) : (int)0x80010002u;
    if (rc < 0 && g4media_cfys_take_log_slot(1)) {
        logf_("G4_MEDIA_CFYS: Write(fd=0x%x, len=%u) -> rc=0x%x", fd, len, (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_write_and_flush(uint32_t fd, const void *buf, uint32_t len)
{
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    int rc = api->f_write_and_flush ? api->f_write_and_flush(fd, buf, len) : (int)0x80010002u;
    if (rc < 0 && g4media_cfys_take_log_slot(1)) {
        logf_("G4_MEDIA_CFYS: WriteAndFlush(fd=0x%x, len=%u) -> rc=0x%x", fd, len, (unsigned)rc);
    }
    return rc;
}

/* 四代 libInfraFsys.so 缺失的 6 个五代 Fsys_* 符号适配器 */
static int g4media_c_fsys_lock(void *fd, uint32_t mode)
{
    if (fd == NULL) {
        return (int)0x80000030u;
    }
    /* 五代 libmp5.so 调用 Fsys_Lock(uint32_t fd, uint32_t mode) 始终传入 Fsys_Open 返回的
     * 32 位句柄 (每次打开以 +0x20 递增，回放约 512 张后跨过 0x10000 -> 0x10001)。
     * 严禁按地址阈值解引用 fd 为字符串，否则 fd=0x10001 时会在 libmp5 读图线程立即 SIGSEGV！ */
    if (g4media_cfys_take_log_slot(0)) {
        logf_("G4_MEDIA_CFYS: Fsys_Lock(fd=%p, mode=0x%x) -> 0", fd, mode);
    }
    return 0;
}

static inline int g4media_normalize_pf2_path(char *out, size_t cap, const char *in)
{
    if (!out || cap < 2u || !in || in[0] == '\0') {
        return -1;
    }
    size_t i = 0u;
    while (in[i] != '\0') {
        if (i + 1u >= cap) {
            out[0] = '\0';
            return -1;
        }
        char ch = in[i];
        out[i] = (ch == '/') ? '\\' : ch;
        i++;
    }
    out[i] = '\0';
    if (out[0] >= 'a' && out[0] <= 'z' && out[1] == ':') {
        out[0] = (char)(out[0] - ('a' - 'A'));
    }
    return 0;
}

static int g4media_c_fsys_combine(const char *dst_path, const char *src_path)
{
    if (!g4media_is_plausible_cstr(dst_path) || !g4media_is_plausible_cstr(src_path)) {
        return (int)0x80000030u;
    }
    if (dst_path[1] == ':' && !g4media_is_drive_mounted_in_g4((uint8_t)dst_path[0])) {
        return (int)0x80010002u;
    }
    char dst_pf2[260];
    char src_pf2[260];
    if (g4media_normalize_pf2_path(dst_pf2, sizeof(dst_pf2), dst_path) != 0 ||
        g4media_normalize_pf2_path(src_pf2, sizeof(src_pf2), src_path) != 0) {
        return (int)0x80000030u;
    }

    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (api->get_drive_info_from_path && api->get_device_mutex_id &&
        api->unlock_device && api->set_context && api->pf2_combine) {
        void *drv_obj = NULL;
        int rc = api->get_drive_info_from_path(dst_path, &drv_obj);
        if (rc < 0 || !drv_obj) {
            logf_("G4_MEDIA_CFYS: Fsys_Combine('%s', '%s') get_drive_info_from_path failed rc=0x%x",
                  dst_path, src_path, (unsigned)rc);
            return (rc < 0) ? rc : (int)0x80000030u;
        }
        int mutex_id = api->get_device_mutex_id((uint8_t *)drv_obj + 0xe1cu);
        if (mutex_id < 0) {
            logf_("G4_MEDIA_CFYS: Fsys_Combine('%s', '%s') get_device_mutex_id failed rc=0x%x",
                  dst_path, src_path, (unsigned)mutex_id);
            return mutex_id;
        }
        void *ctx = *(void *const *)((const uint8_t *)drv_obj + 0x250u);
        api->set_context(ctx);
        int pf_rc = api->pf2_combine(dst_pf2, src_pf2);
        int errnum = (pf_rc != 0 && api->pf2_errnum) ? api->pf2_errnum() : 0;
        api->unlock_device(mutex_id);
        logf_("G4_MEDIA_CFYS: Fsys_Combine('%s', '%s') -> pf_rc=%d errnum=%d",
              dst_path, src_path, pf_rc, errnum);
        return (pf_rc == 0) ? 0 : (int)0x80000030u;
    }

    logf_("G4_MEDIA_CFYS: Fsys_Combine('%s', '%s') -> 0 (compat)", dst_path, src_path);
    return 0;
}

static int g4media_c_fsys_pg_op(uint8_t drv_letter, const char *op_name)
{
    int mounted = g4media_is_drive_mounted_in_g4(drv_letter);
    int rc = mounted ? 0 : (int)0x80010002u;
    if (g4media_cfys_take_log_slot(rc != 0)) {
        logf_("G4_MEDIA_CFYS: %s(drv='%c'/0x%02x) -> rc=0x%x",
              op_name, (drv_letter >= 0x20u && drv_letter < 0x7fu) ? (int)drv_letter : '.',
              (unsigned)drv_letter, (unsigned)rc);
    }
    return rc;
}

static int g4media_c_fsys_pg_enter(uint8_t drv_letter)          { return g4media_c_fsys_pg_op(drv_letter, "Fsys_PGEnter"); }
static int g4media_c_fsys_pg_exit(uint8_t drv_letter)           { return g4media_c_fsys_pg_op(drv_letter, "Fsys_PGExit"); }
static int g4media_c_fsys_pg_start_wt(uint8_t drv_letter)       { return g4media_c_fsys_pg_op(drv_letter, "Fsys_PGStartWriteThru"); }
static int g4media_c_fsys_pg_stop_wt(uint8_t drv_letter)        { return g4media_c_fsys_pg_op(drv_letter, "Fsys_PGStopWriteThru"); }

static int g4media_c_fsys_format_v2(uint8_t drv_letter, uint32_t opt)
{
    if (!__atomic_load_n(&g4media_allow_in_camera_format, __ATOMIC_ACQUIRE)) {
        logf_("G4_MEDIA_CFYS: FormatV2 blocked by allow_in_camera_format=0 (drv='%c')",
              (drv_letter >= 0x20u && drv_letter < 0x7fu) ? (int)drv_letter : '.');
        return (int)0x80010002u;
    }
    if (drv_letter != 'A' && drv_letter != 'a') {
        logf_("G4_MEDIA_CFYS: FormatV2 refused non-SD drive '%c' (0x%02x)",
              (drv_letter >= 0x20u && drv_letter < 0x7fu) ? (int)drv_letter : '.',
              (unsigned)drv_letter);
        return (int)0x80010002u;
    }
    const g4media_fsys_api_t *api = g4media_resolve_g4_fsys();
    if (!api->fsys_format) {
        logf_("G4_MEDIA_CFYS: FormatV2 unavailable (libInfraFsys symbol missing)");
        return (int)0x80010002u;
    }
    if (api->available &&
        !g4media_probe_phys_card_present_in_g4(g4media_get_slot1_media_id(), NULL, 0u, NULL)) {
        logf_("G4_MEDIA_CFYS: FormatV2 refused (no physical SD card detected)");
        return (int)0x80010002u;
    }
    g4media_cancel_unmount_recovery();
    g4media_mpr_inflight_enter(13u, g4media_mpr_cur_tid(), g4media_mpr_mono_ms());
    int rc = api->fsys_format(drv_letter, opt);
    g4media_mpr_inflight_exit(13u);
    if (rc == 0) {
        g4media_slot1_offline(g4media_get_slot1_media_id());
        g4media_cancel_unmount_recovery();
        g4media_cache_clear_all();
    }
    logf_("G4_MEDIA_CFYS: FormatV2(drv='%c', opt=%u) -> rc=0x%x",
          (int)drv_letter, opt, (unsigned)rc);
    return rc;
}

typedef void (*g4fsys_mcmn_log_str_fn_t)(uint32_t cat, uint32_t sub, uint32_t code, const char *str);
static g4fsys_mcmn_log_str_fn_t g4fsys_orig_mcmn_log_str = NULL;

/* 四代 mcmn_log_record_string(+0x1ccd4) 对第4参执行定长 44B memcpy，页面尾短字符串需安全转储防 SIGSEGV */
static inline void g4fsys_copy_safe_log_str(const char *str, char out64[64])
{
    memset(out64, 0, 64u);
#if UINTPTR_MAX == 0xffffffffu
    int ptr_ok = (str != NULL && (uintptr_t)str >= 0x10000u && (uintptr_t)str < 0xc0000000u);
#else
    int ptr_ok = (str != NULL);
#endif
    if (ptr_ok) {
        for (size_t i = 0u; i < 44u && str[i] != '\0'; ++i) {
            out64[i] = str[i];
        }
    }
}

static void g4fsys_wrap_mcmn_log_str(uint32_t cat, uint32_t sub, uint32_t code, const char *str)
{
    char safe[64];
    g4fsys_copy_safe_log_str(str, safe);
    if (g4fsys_orig_mcmn_log_str != NULL) {
        g4fsys_orig_mcmn_log_str(cat, sub, code, safe);
    }
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_FSYS_H */
