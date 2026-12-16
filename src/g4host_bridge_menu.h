#ifndef G4HOST_BRIDGE_MENU_H
#define G4HOST_BRIDGE_MENU_H

/* =========================================================================
 * g4host_bridge_menu.h —— Sony ZV-E10 (Gen 4) 宿主移植 Gen 5 ASTRA
 * 模块 8：Cokee 自定义菜单页标题桥接层 (My Menu 第 1 页 -> "Cokee")
 *
 * 机制说明：
 *   1. 在 appFw.so 中，"我的菜单" 第 1~6 页标题使用固定模板字符串 ID
 *      0x0200624e ("我的菜单${v1}") 与 IntFormatter::format(page_no, ...)、
 *      TextSprite::setString(0x0200624e) / TextSprite::setDictionary(...) 绘制。
 *   2. 本模块挂钩 appFw.so GOT 中的 IntFormatter::format、TextSprite::setString(uint32_t)
 *      与 TextSprite::setDictionary，以线程局部状态机同时兼容两种调用顺序：
 *      - 仅当格式化数字 == 1 且字符串 ID == 0x0200624e 时，改调
 *        TextSprite::setString(const char *) 写入 "Cokee"；
 *      - 第 2~6 页 ("我的菜单2"~"我的菜单6") 与其他字符串完全透传原逻辑。
 * ========================================================================= */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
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

#define G4MENU_STRID_MYMENU_PAGE_FMT              0x0200624eu /* 我的菜单${v1} */
#define G4MENU_COKEE_PAGE_TITLE                   "Cokee"

typedef void (*g4menu_int_formatter_format_fn_t)(int val, const void *fmt, void *out_str);
typedef void (*g4menu_text_sprite_set_str_id_fn_t)(void *sprite, uint32_t str_id);
typedef void (*g4menu_text_sprite_set_str_cstr_fn_t)(void *sprite, const char *cstr);
typedef void (*g4menu_text_sprite_set_dict_fn_t)(void *sprite, void *dict);
typedef void (*g4menu_got_hook_cb_t)(uintptr_t mod_base, uintptr_t got_off, void *new_fn, const char *label);

static g4menu_int_formatter_format_fn_t    g4menu_orig_int_formatter_format   = NULL;
static g4menu_text_sprite_set_str_id_fn_t   g4menu_orig_text_sprite_set_str_id = NULL;
static g4menu_text_sprite_set_str_cstr_fn_t g4menu_orig_text_sprite_set_str_cstr = NULL;
static g4menu_text_sprite_set_dict_fn_t     g4menu_orig_text_sprite_set_dict   = NULL;
static g4menu_got_hook_cb_t                 g4menu_custom_got_hook_cb          = NULL;

static int               g4menu_cokee_title_enabled = 1;
static volatile uint32_t g4menu_title_rewrite_logs  = 0u;

static __thread int   g4menu_tls_last_fmt_int        = -1;
static __thread void *g4menu_tls_pending_mymenu_sprite = NULL;

static inline void g4menu_set_cokee_title_enabled(int enable)
{
    __atomic_store_n(&g4menu_cokee_title_enabled, enable ? 1 : 0, __ATOMIC_RELEASE);
}

static inline void g4menu_reset_state_for_test(void)
{
    __atomic_store_n(&g4menu_cokee_title_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_title_rewrite_logs, 0u, __ATOMIC_RELEASE);
    g4menu_tls_last_fmt_int = -1;
    g4menu_tls_pending_mymenu_sprite = NULL;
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

static void g4menu_wrap_int_formatter_format(int val, const void *fmt, void *out_str)
{
    g4menu_tls_last_fmt_int = val;
    if (g4menu_orig_int_formatter_format != NULL) {
        g4menu_orig_int_formatter_format(val, fmt, out_str);
    }
}

static void g4menu_wrap_text_sprite_set_string_id(void *sprite, uint32_t str_id)
{
    int enabled = __atomic_load_n(&g4menu_cokee_title_enabled, __ATOMIC_ACQUIRE);
    if (enabled && sprite != NULL && str_id == G4MENU_STRID_MYMENU_PAGE_FMT &&
        g4menu_orig_text_sprite_set_str_cstr != NULL) {
        int fmt_val = g4menu_tls_last_fmt_int;
        if (fmt_val == 1) {
            g4menu_tls_last_fmt_int = -1;
            g4menu_tls_pending_mymenu_sprite = NULL;
            g4menu_orig_text_sprite_set_str_cstr(sprite, G4MENU_COKEE_PAGE_TITLE);
            g4menu_log_cokee_rewrite_once("fmt_first");
            return;
        }
        if (fmt_val >= 2 && fmt_val <= 6) {
            g4menu_tls_last_fmt_int = -1;
            g4menu_tls_pending_mymenu_sprite = NULL;
        } else {
            /* setString 先于 IntFormatter 调用，暂存 sprite 等待 setDictionary 命中后覆写 */
            g4menu_tls_pending_mymenu_sprite = sprite;
        }
    } else if (sprite != NULL && sprite == g4menu_tls_pending_mymenu_sprite &&
               str_id != G4MENU_STRID_MYMENU_PAGE_FMT) {
        g4menu_tls_pending_mymenu_sprite = NULL;
    }

    if (g4menu_orig_text_sprite_set_str_id != NULL) {
        g4menu_orig_text_sprite_set_str_id(sprite, str_id);
    }
}

static void g4menu_wrap_text_sprite_set_dict(void *sprite, void *dict)
{
    if (g4menu_orig_text_sprite_set_dict != NULL) {
        g4menu_orig_text_sprite_set_dict(sprite, dict);
    }
    int enabled = __atomic_load_n(&g4menu_cokee_title_enabled, __ATOMIC_ACQUIRE);
    if (enabled && sprite != NULL && sprite == g4menu_tls_pending_mymenu_sprite) {
        int fmt_val = g4menu_tls_last_fmt_int;
        g4menu_tls_pending_mymenu_sprite = NULL;
        if (fmt_val == 1 && g4menu_orig_text_sprite_set_str_cstr != NULL) {
            g4menu_tls_last_fmt_int = -1;
            g4menu_orig_text_sprite_set_str_cstr(sprite, G4MENU_COKEE_PAGE_TITLE);
            g4menu_log_cokee_rewrite_once("dict_after");
        } else if (fmt_val >= 2 && fmt_val <= 6) {
            g4menu_tls_last_fmt_int = -1;
        }
    }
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

static inline void *g4menu_resolve_sym(void *h_ob5, uintptr_t app_base, uintptr_t got_off, const char *sym_name)
{
    void *fn = NULL;
    if (h_ob5 != NULL && sym_name != NULL) {
        fn = dlsym(h_ob5, sym_name);
    }
    if (fn == NULL && sym_name != NULL) {
        fn = dlsym(RTLD_DEFAULT, sym_name);
    }
    if (fn == NULL && app_base != 0u && g4menu_custom_got_hook_cb == NULL) {
        fn = *(void **)(app_base + got_off);
    }
    return fn;
}

static inline void g4menu_install_hooks(uintptr_t app_base)
{
    if (app_base == 0u) {
        return;
    }

    void *h_ob5 = NULL;
    if (g4menu_custom_got_hook_cb == NULL) {
        h_ob5 = dlopen("libOb5.so", RTLD_NOLOAD | RTLD_LAZY);
    }

    if (!g4menu_orig_text_sprite_set_str_cstr) {
        g4menu_orig_text_sprite_set_str_cstr = (g4menu_text_sprite_set_str_cstr_fn_t)g4menu_resolve_sym(
            h_ob5, app_base, G4MENU_APPFW_GOT_TEXT_SPRITE_SET_STR_CSTR,
            "_ZN2ux6gfxeng10TextSprite9setStringEPKc");
    }
    if (!g4menu_orig_int_formatter_format) {
        g4menu_orig_int_formatter_format = (g4menu_int_formatter_format_fn_t)g4menu_resolve_sym(
            h_ob5, app_base, G4MENU_APPFW_GOT_INT_FORMATTER_FORMAT,
            "_ZN5libra12IntFormatter6formatEiPKNS_6StringERS1_");
    }
    if (!g4menu_orig_text_sprite_set_str_id) {
        g4menu_orig_text_sprite_set_str_id = (g4menu_text_sprite_set_str_id_fn_t)g4menu_resolve_sym(
            h_ob5, app_base, G4MENU_APPFW_GOT_TEXT_SPRITE_SET_STR_ID,
            "_ZN2ux6gfxeng10TextSprite9setStringEj");
    }
    if (!g4menu_orig_text_sprite_set_dict) {
        g4menu_orig_text_sprite_set_dict = (g4menu_text_sprite_set_dict_fn_t)g4menu_resolve_sym(
            h_ob5, app_base, G4MENU_APPFW_GOT_TEXT_SPRITE_SET_DICT,
            "_ZN2ux6gfxeng10TextSprite13setDictionaryEPN5libra10DictionaryE");
    }

    if (h_ob5 != NULL) {
        dlclose(h_ob5);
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

    logf_("G4_MENU: Cokee 自定义菜单标题钩子挂载完成 (app=%p fmt=%p setId=%p setStr=%p setDict=%p)",
          (void *)app_base,
          (void *)g4menu_orig_int_formatter_format,
          (void *)g4menu_orig_text_sprite_set_str_id,
          (void *)g4menu_orig_text_sprite_set_str_cstr,
          (void *)g4menu_orig_text_sprite_set_dict);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_MENU_H */
