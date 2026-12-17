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
 *      与 TextSprite::setDictionary，以互斥保护的按线程状态表同时兼容两种调用顺序：
 *      - 仅当格式化数字 == 1 且字符串 ID == 0x0200624e 时，改调
 *        TextSprite::setString(const char *) 写入 "Cokee"；
 *      - 第 2~6 页 ("我的菜单2"~"我的菜单6") 与其他字符串完全透传原逻辑；
 *      - 严格从 libOb5.so 解析五代同名冲突改名后的符号，严禁落回四代 libObj.so。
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

/* appFw.so extern_menu_visibility BSS 字节偏移 (desc+0x00 getter 返回 struct+8) */
#define G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE    0x074363bcu /* 0x010d 快门类型 */
#define G4MENU_APPFW_OFF_EFCS_VIS_BYTE            0x0743773cu /* 0x010f 电子前帘快门 */
#define G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE     0x07436884u /* 0x0107 静音模式 */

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

static inline void g4menu_reset_state_for_test(void)
{
    __atomic_store_n(&g4menu_cokee_title_enabled, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_title_rewrite_logs, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g4menu_emount_vis_logs, 0u, __ATOMIC_RELEASE);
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
    int rewrite_now = 0;

    if (sprite != NULL) {
        pthread_t self = pthread_self();
        pthread_mutex_lock(&g4menu_state_mu);
        if (enabled && str_id == G4MENU_STRID_MYMENU_PAGE_FMT &&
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
            if (st != NULL && st->pending_sprite == sprite &&
                str_id != G4MENU_STRID_MYMENU_PAGE_FMT) {
                st->pending_sprite = NULL;
            }
        }
        pthread_mutex_unlock(&g4menu_state_mu);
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
}

static inline void g4menu_sync_emount_shutter_visibility(uintptr_t app_base, int unlock_emount)
{
    if (app_base == 0u || unlock_emount == 0) {
        return;
    }
    volatile uint8_t *p_silent = (volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SILENT_MODE_VIS_BYTE);
    volatile uint8_t *p_shutter = (volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_SHUTTER_TYPE_VIS_BYTE);
    volatile uint8_t *p_efcs = (volatile uint8_t *)(app_base + G4MENU_APPFW_OFF_EFCS_VIS_BYTE);

    uint8_t silent_vis = *p_silent;
    if (silent_vis == 0u) {
        return; /* 菜单属性尚未完成首次初始化 */
    }
    uint8_t prev_shutter = *p_shutter;
    uint8_t prev_efcs = *p_efcs;
    int changed = 0;
    if (prev_shutter == 0u) {
        *p_shutter = silent_vis;
        changed = 1;
    }
    if (prev_efcs == 0u) {
        *p_efcs = silent_vis;
        changed = 1;
    }
    if (changed != 0) {
        uint32_t cnt = __atomic_add_fetch(&g4menu_emount_vis_logs, 1u, __ATOMIC_RELAXED);
        if (cnt <= 4u) {
            logf_("G4_MENU: 解锁 Cokee/快门菜单项可见性 (silent=%u shutter:%u->%u efcs:%u->%u)",
                  (unsigned)silent_vis, (unsigned)prev_shutter, (unsigned)*p_shutter,
                  (unsigned)prev_efcs, (unsigned)*p_efcs);
        }
    }
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_MENU_H */
