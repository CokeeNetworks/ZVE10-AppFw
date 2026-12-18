#ifndef G4HOST_BRIDGE_LANG_H
#define G4HOST_BRIDGE_LANG_H

/* =========================================================================
 * g4host_bridge_lang.h —— 多语言区域解锁与中文字库兜底桥接层
 *
 *   1. 拦截 appFw.so + 0x02bc31bc (lib::backup_get_language_dst)：仅禁用无独立 .uxc 包的
 *      0x010d00b0/0x010d00b1，在零修改闪存 /setting/BACKUP.BIN 前提下解锁全部 34 套实存语言。
 *   2. 若 /tmp/images/MYingHeiC-{GB18030,Big5}-SJ_wIcon.ltt 缺失，则自动创建兜底软链
 *      指向 cn_wIcon.ttf（绝不覆盖真机原厂已有中文字库）。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G4LANG_OFF_BACKUP_GET_LANG_DST   0x02bc31bcu
#define G4LANG_BK_LATIN_SPANISH          0x010d00b0u
#define G4LANG_BK_SIMPLIFIED_ENGLISH     0x010d00b1u

static int g4lang_hook_backup_get_language_dst(uint32_t bk_id)
{
    if (bk_id == G4LANG_BK_LATIN_SPANISH || bk_id == G4LANG_BK_SIMPLIFIED_ENGLISH) {
        return 0;
    }
    return 1;
}

static inline void g4lang_link_font_if_missing(const char *dst_path, const char *const *cands, unsigned n_cands)
{
    struct stat st;
    if (stat(dst_path, &st) == 0 && st.st_size > 0) {
        logf_("[G4LANG] 保留已有中文字库: %s (%ld B)", dst_path, (long)st.st_size);
        return;
    }
    for (unsigned i = 0u; i < n_cands; i++) {
        if (stat(cands[i], &st) == 0 && st.st_size > 0) {
            (void)unlink(dst_path);
            if (symlink(cands[i], dst_path) == 0) {
                logf_("[G4LANG] 已建立中文字库兜底软链: %s -> %s (%ld B)",
                      dst_path, cands[i], (long)st.st_size);
                return;
            }
            logf_("[G4LANG_WARN] symlink %s -> %s 失败 errno=%d", dst_path, cands[i], errno);
        }
    }
}

static inline void g4lang_ensure_cn_font_links(void)
{
    (void)mkdir("/tmp", 0777);
    (void)mkdir("/tmp/images", 0755);

    static const char *const sc_cands[] = {
        "/usr/share/app/MYingHeiC-GB18030-SJ_wIcon.ltt",
        "/log/astra_g5/share/app/MYingHeiC-GB18030-SJ_wIcon.ltt",
        "/usr/share/app/cn_wIcon.ttf",
        "/log/astra_g5/share/app/cn_wIcon.ttf",
        "/usr/share/app/cn_fallback.ttf",
        "/log/astra_g5/share/app/cn_fallback.ttf",
        "/usr/share/app/HeiseiKakuGothW5-SJ_wIcon.ltt",
    };
    static const char *const tc_cands[] = {
        "/usr/share/app/MYingHeiC-Big5-SJ_wIcon.ltt",
        "/log/astra_g5/share/app/MYingHeiC-Big5-SJ_wIcon.ltt",
        "/usr/share/app/cn_wIcon.ttf",
        "/log/astra_g5/share/app/cn_wIcon.ttf",
        "/usr/share/app/cn_fallback.ttf",
        "/log/astra_g5/share/app/cn_fallback.ttf",
        "/usr/share/app/HeiseiKakuGothW5-SJ_wIcon.ltt",
    };
    g4lang_link_font_if_missing("/tmp/images/MYingHeiC-GB18030-SJ_wIcon.ltt",
                                sc_cands, (unsigned)(sizeof(sc_cands) / sizeof(sc_cands[0])));
    g4lang_link_font_if_missing("/tmp/images/MYingHeiC-Big5-SJ_wIcon.ltt",
                                tc_cands, (unsigned)(sizeof(tc_cands) / sizeof(tc_cands[0])));
}

static inline void g4lang_install_hooks(uintptr_t app_base)
{
    g4lang_ensure_cn_font_links();
    if (app_base == 0u) {
        return;
    }

    static const uint8_t exp_sig[8] = { 0x2du, 0xe9u, 0xf0u, 0x43u, 0x83u, 0xb0u, 0x00u, 0xafu };
    uintptr_t va = app_base + G4LANG_OFF_BACKUP_GET_LANG_DST;
    if (memcmp((const void *)va, exp_sig, 8u) == 0) {
        patch_thumb_jump((void *)va, (void *)g4lang_hook_backup_get_language_dst,
                         "appFw:backup_get_language_dst");
        logf_("[G4LANG] 已解锁 34 套语言区域（含简繁中文，零修改 BACKUP.BIN）");
    } else {
        logf_("[G4LANG_WARN] backup_get_language_dst @ 0x%lx 前言不匹配，跳过区域解锁",
              (unsigned long)va);
    }
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_LANG_H */
