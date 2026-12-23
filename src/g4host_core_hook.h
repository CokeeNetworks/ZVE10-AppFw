/**
 * @file g4host_core_hook.h
 * @brief ZV-E10 ASTRA 核心内联挂钩深模块：单页 W^X 跳板池 + Thumb-2 边界/PC 相对指令静态预检 (A1 + L7)
 *
 * 设计要点：
 * 1. 单页 W^X Arena 跳板池（最多 128 槽 x 32 字节 = 4 KB 单页）：
 *    - 消除此前每个 Hook 独立 mmap 4 KB RWX 页的 VMA 碎片；
 *    - 写入/刷新指令缓存期间短暂提升为 RWX（避免双线程或懒加载期间使已激活槽位丧失 X 权限），
 *      完成后立即降权回 PROT_READ | PROT_EXEC，保持常驻严格 W^X。
 * 2. Thumb-2 静态序言预检器（L7）：
 *    - 在写入任何跳转前逐条解码 copy_len (8B/12B) 覆盖区内的 Thumb-1 (16-bit) 与 Thumb-2 (32-bit) 指令；
 *    - 若恰好在 +6/+10 处将 32-bit 指令（0xE800/0xF000/0xF800 前缀）劈成两半，返回 G4HOOK_ERR_SPLIT_INSN；
 *    - 若序言区含 PC 相对指令（LDR literal/ADR/CBZ/CBNZ/B/BL/BLX/TBB/TBH/ADD|MOV Rd, PC），返回 G4HOOK_ERR_PCREL_INSN；
 *    - 两类风险一律在安装前拦截并拒绝落桩，根绝跳板重定位错位导致的 SIGILL。
 * 3. 仅依赖 GLIBC_2.4 POSIX/mmap/mprotect 原语。
 */

#ifndef G4HOST_CORE_HOOK_H
#define G4HOST_CORE_HOOK_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <elf.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

static void logf_(const char *fmt, ...);

#define G4HOOK_OK              0
#define G4HOOK_ERR_NULL       -1
#define G4HOOK_ERR_SPLIT_INSN -2
#define G4HOOK_ERR_PCREL_INSN -3

#define G4HOOK_ARENA_PAGE_SZ   4096u
#define G4HOOK_SLOT_SZ         32u
#define G4HOOK_MAX_SLOTS       (G4HOOK_ARENA_PAGE_SZ / G4HOOK_SLOT_SZ)

static pthread_mutex_t g4hook_arena_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t        *g4hook_arena_page = NULL;
static uint32_t        g4hook_arena_used = 0u;

static inline uint16_t g4hook_rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline int g4hook_is_thumb32_hw1(uint16_t hw)
{
    uint16_t top = hw & 0xF800u;
    return (top == 0xE800u || top == 0xF000u || top == 0xF800u);
}

static inline int g4hook_is_thumb16_pcrel(uint16_t hw)
{
    if ((hw & 0xF800u) == 0x4800u) return 1; /* LDR Rt, [PC, #imm] */
    if ((hw & 0xF800u) == 0xA000u) return 1; /* ADR Rd, label */
    if ((hw & 0xFF78u) == 0x4478u) return 1; /* ADD Rd/Rdn, PC (high reg) */
    if ((hw & 0xFF78u) == 0x4678u) return 1; /* MOV Rd, PC */
    if ((hw & 0xF500u) == 0xB100u) return 1; /* CBZ / CBNZ */
    if ((hw & 0xF000u) == 0xD000u && (hw & 0x0F00u) < 0x0E00u) return 1; /* B<cond> (exclude UDF/SVC) */
    if ((hw & 0xF800u) == 0xE000u) return 1; /* B (unconditional) */
    return 0;
}

static inline int g4hook_is_thumb32_pcrel(uint16_t hw1, uint16_t hw2)
{
    /* B.W / B<cond>.W / BL / BLX */
    if ((hw1 & 0xF800u) == 0xF000u && (hw2 & 0x8000u) != 0u) {
        return 1;
    }
    /* LDR*.W / PLD / PLI with Rn == 15 (PC literal loads; bit 7 U-flag covered by & 0xFF7Fu) */
    if ((hw1 & 0xFF7Fu) == 0xF85Fu ||
        (hw1 & 0xFF7Fu) == 0xF81Fu ||
        (hw1 & 0xFF7Fu) == 0xF83Fu) {
        return 1;
    }
    /* ADR.W (ADDW/SUBW Rd, PC, #imm12) */
    if (hw1 == 0xF20Fu || hw1 == 0xF2AFu) {
        return 1;
    }
    /* TBB / TBH [PC, Rm] */
    if (hw1 == 0xE8DFu) {
        return 1;
    }
    return 0;
}

static inline int g4hook_validate_thumb_prologue(const uint8_t *code, size_t copy_len)
{
    if (!code || copy_len == 0u || (copy_len & 1u) != 0u) {
        return G4HOOK_ERR_NULL;
    }
    size_t off = 0u;
    while (off < copy_len) {
        uint16_t hw1 = g4hook_rd16(code + off);
        if (g4hook_is_thumb32_hw1(hw1)) {
            if (off + 4u > copy_len) {
                return G4HOOK_ERR_SPLIT_INSN;
            }
            uint16_t hw2 = g4hook_rd16(code + off + 2u);
            if (g4hook_is_thumb32_pcrel(hw1, hw2)) {
                return G4HOOK_ERR_PCREL_INSN;
            }
            off += 4u;
        } else {
            if (g4hook_is_thumb16_pcrel(hw1)) {
                return G4HOOK_ERR_PCREL_INSN;
            }
            off += 2u;
        }
    }
    return G4HOOK_OK;
}

static inline void *g4hook_arena_emit_trampoline(uintptr_t src_addr, size_t copy_len)
{
    if (!src_addr || (copy_len != 8u && copy_len != 12u)) {
        return NULL;
    }
    const uint8_t *src = (const uint8_t *)src_addr;

    pthread_mutex_lock(&g4hook_arena_lock);
    if (g4hook_arena_page == NULL) {
        uint8_t *p = (uint8_t *)mmap(NULL, G4HOOK_ARENA_PAGE_SZ,
                                     PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            pthread_mutex_unlock(&g4hook_arena_lock);
            return NULL;
        }
        g4hook_arena_page = p;
        g4hook_arena_used = 0u;
    }
    if (g4hook_arena_used >= G4HOOK_MAX_SLOTS) {
        pthread_mutex_unlock(&g4hook_arena_lock);
        logf_("HOOK_ARENA_ERR: 单页 W^X 跳板池已满 (%u/%u)", g4hook_arena_used, G4HOOK_MAX_SLOTS);
        return NULL;
    }

    if (mprotect(g4hook_arena_page, G4HOOK_ARENA_PAGE_SZ,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        pthread_mutex_unlock(&g4hook_arena_lock);
        logf_("HOOK_ARENA_ERR: mprotect(RWX) 失败 errno=%d", errno);
        return NULL;
    }

    uint8_t *slot = g4hook_arena_page + (size_t)g4hook_arena_used * G4HOOK_SLOT_SZ;
    memcpy(slot, src, copy_len);
    uint16_t *t16 = (uint16_t *)(slot + copy_len);
    t16[0] = 0xF8DFu; /* ldr.w pc, [pc, #0] */
    t16[1] = 0xF000u;
    uint32_t ret_thumb = (uint32_t)(src_addr + (uintptr_t)copy_len + 1u);
    memcpy(slot + copy_len + 4u, &ret_thumb, sizeof(ret_thumb));
    __builtin___clear_cache((char *)slot, (char *)(slot + copy_len + 8u));

    if (mprotect(g4hook_arena_page, G4HOOK_ARENA_PAGE_SZ, PROT_READ | PROT_EXEC) != 0) {
        logf_("HOOK_ARENA_WARN: mprotect(RX) 降权失败 errno=%d", errno);
    }

    g4hook_arena_used++;
    pthread_mutex_unlock(&g4hook_arena_lock);
    return (void *)(slot + 1u);
}

static inline void g4hook_patch_thumb_jump(void *target, void *replacement, const char *name)
{
    uintptr_t addr = (uintptr_t)target & ~(uintptr_t)1u;
    if ((addr & 3u) != 0u) {
        logf_("HOOK_ERR: %s (%p) 非 4 字节对齐，拒绝写入 8B Thumb 跳板（请改用 patch_thumb_jump_unaligned12）",
              name ? name : "?", (void *)addr);
        return;
    }
    uintptr_t page = addr & ~(uintptr_t)4095u;
    size_t mlen = ((addr & 4095u) + 8u > 4096u) ? 8192u : 4096u;
    if (mprotect((void *)page, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        unsigned char *p = (unsigned char *)addr;
        p[0] = 0xdf; p[1] = 0xf8; p[2] = 0x00; p[3] = 0xf0; /* ldr.w pc, [pc, #0] */
        uint32_t to = (uint32_t)(uintptr_t)replacement;
        memcpy(p + 4, &to, 4);
        __builtin___clear_cache((char *)addr, (char *)addr + 8);
        (void)mprotect((void *)page, mlen, PROT_READ | PROT_EXEC);
        logf_("HOOK: %s (%p -> %p) 安装成功", name ? name : "?", (void *)addr, replacement);
    } else {
        logf_("HOOK: %s (%p) mprotect(%zu) 失败 errno=%d", name ? name : "?", (void *)addr, mlen, errno);
    }
}

static inline void g4hook_patch_thumb_jump_unaligned12(uintptr_t target, void *replacement, const char *name)
{
    uintptr_t addr = target & ~(uintptr_t)1u;
    uintptr_t page = addr & ~(uintptr_t)4095u;
    size_t mlen = ((addr & 4095u) + 12u > 4096u) ? 8192u : 4096u;
    if (mprotect((void *)page, mlen, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        uint16_t *p16 = (uint16_t *)addr;
        p16[0] = 0xBF00u; /* nop.n 使 addr+2 为 4B 对齐 */
        p16[1] = 0xF8DFu; /* ldr.w pc, [pc, #0] */
        p16[2] = 0xF000u;
        uint32_t to = (uint32_t)(uintptr_t)replacement;
        memcpy((void *)(addr + 6u), &to, 4);
        p16[5] = 0xBF00u; /* nop.n */
        __builtin___clear_cache((char *)addr, (char *)addr + 12);
        (void)mprotect((void *)page, mlen, PROT_READ | PROT_EXEC);
        logf_("HOOK: %s (0x%lx -> %p) 12B 非对齐跳转安装成功", name ? name : "?", (unsigned long)addr, replacement);
    } else {
        logf_("HOOK: %s (0x%lx) mprotect(%zu) 失败 errno=%d", name ? name : "?", (unsigned long)addr, mlen, errno);
    }
}

static inline void *g4hook_make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name)
{
    uintptr_t addr = va & ~(uintptr_t)1u;
    if ((addr & 3u) != 0u) {
        logf_("HOOK_GL: %s (%p) 未按 4 字节对齐，拒绝安装 ldr.w pc,[pc,#0] 跳板以防 Align(PC,4) 错位崩溃",
              name ? name : "?", (void *)addr);
        return NULL;
    }
    int vrc = g4hook_validate_thumb_prologue((const uint8_t *)addr, 8u);
    if (vrc != G4HOOK_OK) {
        logf_("HOOK_ERR: %s (%p) 8B 序言预检失败 rc=%d (%s)，拒绝安装防 SIGILL",
              name ? name : "?", (void *)addr, vrc,
              (vrc == G4HOOK_ERR_SPLIT_INSN) ? "SPLIT_32B_INSN" : "PCREL_INSN");
        return NULL;
    }
    void *tramp = g4hook_arena_emit_trampoline(addr, 8u);
    if (!tramp) return NULL;
    g4hook_patch_thumb_jump((void *)addr, hook_fn, name);
    logf_("HOOK_GL: %s (%p -> %p, tramp=%p slot=%u) 安装成功",
          name ? name : "?", (void *)addr, hook_fn, tramp, g4hook_arena_used);
    return tramp;
}

static inline void *g4hook_make_thumb_trampoline_12(uintptr_t va, void *hook_fn, const char *name)
{
    uintptr_t addr = va & ~(uintptr_t)1u;
    if ((addr & 3u) != 0u) {
        logf_("HOOK_GL: %s (%p) 未按 4 字节对齐，拒绝安装 12B 跳板", name ? name : "?", (void *)addr);
        return NULL;
    }
    int vrc = g4hook_validate_thumb_prologue((const uint8_t *)addr, 12u);
    if (vrc != G4HOOK_OK) {
        logf_("HOOK_ERR: %s (%p) 12B 序言预检失败 rc=%d (%s)，拒绝安装防 SIGILL",
              name ? name : "?", (void *)addr, vrc,
              (vrc == G4HOOK_ERR_SPLIT_INSN) ? "SPLIT_32B_INSN" : "PCREL_INSN");
        return NULL;
    }
    void *tramp = g4hook_arena_emit_trampoline(addr, 12u);
    if (!tramp) return NULL;
    g4hook_patch_thumb_jump((void *)addr, hook_fn, name);
    logf_("HOOK_GL: %s (%p -> %p, tramp12=%p slot=%u) 安装成功",
          name ? name : "?", (void *)addr, hook_fn, tramp, g4hook_arena_used);
    return tramp;
}

static inline void *g4hook_make_thumb_trampoline_unaligned12(uintptr_t va, void *hook_fn, const char *name)
{
    uintptr_t addr = va & ~(uintptr_t)1u;
    if ((addr & 3u) != 2u) {
        logf_("REAL_OBS: %s (%p) 非 2-mod-4 对齐，拒绝安装 12B 非对齐跳板", name ? name : "?", (void *)addr);
        return NULL;
    }
    int vrc = g4hook_validate_thumb_prologue((const uint8_t *)addr, 12u);
    if (vrc != G4HOOK_OK) {
        logf_("HOOK_ERR: %s (%p) 12B 非对齐序言预检失败 rc=%d (%s)，拒绝安装防 SIGILL",
              name ? name : "?", (void *)addr, vrc,
              (vrc == G4HOOK_ERR_SPLIT_INSN) ? "SPLIT_32B_INSN" : "PCREL_INSN");
        return NULL;
    }
    void *tramp = g4hook_arena_emit_trampoline(addr, 12u);
    if (!tramp) return NULL;
    g4hook_patch_thumb_jump_unaligned12(addr, hook_fn, name);
    logf_("REAL_OBS: %s (%p -> %p, tramp=%p slot=%u) 12B 非对齐跳板安装成功",
          name ? name : "?", (void *)addr, hook_fn, tramp, g4hook_arena_used);
    return tramp;
}

/* ========================================================================= */
/* dl_iterate_phdr 模块基址解析与缓存 (L8: 取代重复 /proc/self/maps 扫描)      */
/* ========================================================================= */

#define G4HOOK_MOD_CACHE_CAP 32u

typedef struct {
    char      name[64];
    uintptr_t base;
} g4hook_mod_cache_entry_t;

typedef struct {
    const char *query;
    const char *self_exe;
    uintptr_t   out_base;
} g4hook_dl_iter_ctx_t;

static pthread_mutex_t          g4hook_mod_cache_lock = PTHREAD_MUTEX_INITIALIZER;
static g4hook_mod_cache_entry_t g4hook_mod_cache[G4HOOK_MOD_CACHE_CAP];
static uint32_t                 g4hook_mod_cache_cnt = 0u;
static char                     g4hook_self_exe[256] = {0};
static int                      g4hook_self_exe_loaded = 0;

static inline const char *g4hook_basename(const char *p)
{
    if (!p) return "";
    const char *slash = strrchr(p, '/');
    return slash ? (slash + 1) : p;
}

static inline int g4hook_mod_name_matches(const char *dlpi_name, const char *query)
{
    if (!dlpi_name || !query || dlpi_name[0] == '\0' || query[0] == '\0') {
        return 0;
    }
    if (strcmp(dlpi_name, query) == 0) {
        return 1;
    }
    const char *qbase = g4hook_basename(query);
    const char *dbase = g4hook_basename(dlpi_name);
    if (qbase[0] == '\0' || dbase[0] == '\0') {
        return 0;
    }
    return (strcmp(dbase, qbase) == 0);
}

static int g4hook_dl_phdr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    g4hook_dl_iter_ctx_t *ctx = (g4hook_dl_iter_ctx_t *)data;
    if (!info || !ctx || !ctx->query) {
        return 0;
    }

    const char *cand_name = (info->dlpi_name && info->dlpi_name[0] != '\0')
        ? info->dlpi_name
        : ctx->self_exe;
    if (!g4hook_mod_name_matches(cand_name, ctx->query)) {
        return 0;
    }

    uintptr_t min_vaddr = (uintptr_t)-1;
    if (info->dlpi_phdr != NULL && info->dlpi_phnum > 0) {
        for (ElfW(Half) i = 0; i < info->dlpi_phnum; i++) {
            if (info->dlpi_phdr[i].p_type == PT_LOAD) {
                uintptr_t pv = (uintptr_t)info->dlpi_phdr[i].p_vaddr;
                if (pv < min_vaddr) {
                    min_vaddr = pv;
                }
            }
        }
    }
    ctx->out_base = (min_vaddr != (uintptr_t)-1)
        ? ((uintptr_t)info->dlpi_addr + min_vaddr)
        : (uintptr_t)info->dlpi_addr;
    return 1;
}

static inline uintptr_t g4hook_find_module_base_maps_fallback(const char *name)
{
    if (!name || name[0] == '\0') return 0u;
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return 0u;
    char line[512];
    uintptr_t base = 0u;
    while (fgets(line, sizeof(line), fp)) {
        const char *path = strchr(line, '/');
        if (!path) continue;
        char path_buf[256];
        size_t plen = 0u;
        while (path[plen] != '\0' && path[plen] != '\n' && path[plen] != '\r' &&
               plen + 1u < sizeof(path_buf)) {
            path_buf[plen] = path[plen];
            plen++;
        }
        path_buf[plen] = '\0';
        if (g4hook_mod_name_matches(path_buf, name)) {
            char *dash = strchr(line, '-');
            if (dash) {
                *dash = '\0';
                base = (uintptr_t)strtoul(line, NULL, 16);
                break;
            }
        }
    }
    fclose(fp);
    return base;
}

static inline uintptr_t g4hook_find_module_base(const char *name)
{
    if (!name || name[0] == '\0') {
        return 0u;
    }

    char exe_copy[256];
    pthread_mutex_lock(&g4hook_mod_cache_lock);
    for (uint32_t i = 0u; i < g4hook_mod_cache_cnt; i++) {
        if (strcmp(g4hook_mod_cache[i].name, name) == 0) {
            uintptr_t cached = g4hook_mod_cache[i].base;
            pthread_mutex_unlock(&g4hook_mod_cache_lock);
            return cached;
        }
    }
    if (!g4hook_self_exe_loaded) {
        ssize_t n = readlink("/proc/self/exe", g4hook_self_exe, sizeof(g4hook_self_exe) - 1u);
        if (n > 0) {
            g4hook_self_exe[n] = '\0';
        } else {
            g4hook_self_exe[0] = '\0';
        }
        g4hook_self_exe_loaded = 1;
    }
    memcpy(exe_copy, g4hook_self_exe, sizeof(exe_copy));
    pthread_mutex_unlock(&g4hook_mod_cache_lock);

    g4hook_dl_iter_ctx_t ctx;
    ctx.query = name;
    ctx.self_exe = exe_copy;
    ctx.out_base = 0u;
    (void)dl_iterate_phdr(g4hook_dl_phdr_cb, &ctx);

    uintptr_t found = ctx.out_base;
    if (found == 0u) {
        found = g4hook_find_module_base_maps_fallback(name);
    }

    if (found != 0u) {
        pthread_mutex_lock(&g4hook_mod_cache_lock);
        int updated = 0;
        for (uint32_t i = 0u; i < g4hook_mod_cache_cnt; i++) {
            if (strcmp(g4hook_mod_cache[i].name, name) == 0) {
                g4hook_mod_cache[i].base = found;
                updated = 1;
                break;
            }
        }
        if (!updated && g4hook_mod_cache_cnt < G4HOOK_MOD_CACHE_CAP &&
            strlen(name) < sizeof(g4hook_mod_cache[0].name)) {
            g4hook_mod_cache_entry_t *e = &g4hook_mod_cache[g4hook_mod_cache_cnt++];
            snprintf(e->name, sizeof(e->name), "%s", name);
            e->base = found;
        }
        pthread_mutex_unlock(&g4hook_mod_cache_lock);
    }
    return found;
}

/* 实时无缓存模块基址查询（用于 libOnDemandLoader 可卸载/重载的无线/蓝牙/PTP 动态库） */
static inline uintptr_t g4hook_find_module_base_live(const char *name)
{
    if (!name || name[0] == '\0') {
        return 0u;
    }

    char exe_copy[256];
    pthread_mutex_lock(&g4hook_mod_cache_lock);
    if (!g4hook_self_exe_loaded) {
        ssize_t n = readlink("/proc/self/exe", g4hook_self_exe, sizeof(g4hook_self_exe) - 1u);
        if (n > 0) {
            g4hook_self_exe[n] = '\0';
        } else {
            g4hook_self_exe[0] = '\0';
        }
        g4hook_self_exe_loaded = 1;
    }
    memcpy(exe_copy, g4hook_self_exe, sizeof(exe_copy));
    pthread_mutex_unlock(&g4hook_mod_cache_lock);

    g4hook_dl_iter_ctx_t ctx;
    ctx.query = name;
    ctx.self_exe = exe_copy;
    ctx.out_base = 0u;
    (void)dl_iterate_phdr(g4hook_dl_phdr_cb, &ctx);

    uintptr_t found = ctx.out_base;
    if (found == 0u) {
        found = g4hook_find_module_base_maps_fallback(name);
    }
    return found;
}

/* ========================================================================= */
/* 运行时 ELF .rel.plt 动态 GOT 槽位解析器 (兼容 FW 2.01 / FW 2.03 偏移差异)  */
/* ========================================================================= */

static inline uintptr_t g4hook_find_got_offset(uintptr_t mod_base, const char *sym_name)
{
#if defined(__linux__)
    if (mod_base < 0x10000u || sym_name == NULL || sym_name[0] == '\0') {
        return 0u;
    }
    const ElfW(Ehdr) *ehdr = (const ElfW(Ehdr) *)mod_base;
    if (ehdr->e_ident[EI_MAG0] != ELFMAG0 ||
        ehdr->e_ident[EI_MAG1] != ELFMAG1 ||
        ehdr->e_ident[EI_MAG2] != ELFMAG2 ||
        ehdr->e_ident[EI_MAG3] != ELFMAG3 ||
        ehdr->e_phnum == 0u || ehdr->e_phnum > 64u ||
        ehdr->e_phentsize < sizeof(ElfW(Phdr))) {
        return 0u;
    }
    const uint8_t *ph_base = (const uint8_t *)(mod_base + (uintptr_t)ehdr->e_phoff);
    uintptr_t min_vaddr = (uintptr_t)-1;
    const ElfW(Dyn) *dyn = NULL;
    for (uint32_t i = 0u; i < (uint32_t)ehdr->e_phnum; ++i) {
        const ElfW(Phdr) *ph = (const ElfW(Phdr) *)(ph_base + (size_t)i * ehdr->e_phentsize);
        if (ph->p_type == PT_LOAD) {
            if ((uintptr_t)ph->p_vaddr < min_vaddr) {
                min_vaddr = (uintptr_t)ph->p_vaddr;
            }
        } else if (ph->p_type == PT_DYNAMIC) {
            dyn = (const ElfW(Dyn) *)ph;
        }
    }
    if (min_vaddr == (uintptr_t)-1 || dyn == NULL) {
        return 0u;
    }
    const ElfW(Phdr) *dyn_ph = (const ElfW(Phdr) *)dyn;
    uintptr_t load_bias = mod_base - min_vaddr;
    const ElfW(Dyn) *dyn_arr = (const ElfW(Dyn) *)(load_bias + (uintptr_t)dyn_ph->p_vaddr);
    size_t dyn_cnt = (size_t)(dyn_ph->p_memsz / sizeof(ElfW(Dyn)));
    if (dyn_cnt == 0u || dyn_cnt > 1024u) {
        return 0u;
    }

    uintptr_t strtab_p = 0u;
    uintptr_t symtab_p = 0u;
    uintptr_t jmprel_p = 0u;
    size_t    jmprel_sz = 0u;
    uintptr_t pltrel_type = DT_REL;
    for (size_t i = 0u; i < dyn_cnt; ++i) {
        if (dyn_arr[i].d_tag == DT_NULL) {
            break;
        }
        switch (dyn_arr[i].d_tag) {
        case DT_STRTAB:   strtab_p = (uintptr_t)dyn_arr[i].d_un.d_ptr; break;
        case DT_SYMTAB:   symtab_p = (uintptr_t)dyn_arr[i].d_un.d_ptr; break;
        case DT_JMPREL:   jmprel_p = (uintptr_t)dyn_arr[i].d_un.d_ptr; break;
        case DT_PLTRELSZ: jmprel_sz = (size_t)dyn_arr[i].d_un.d_val; break;
        case DT_PLTREL:   pltrel_type = (uintptr_t)dyn_arr[i].d_un.d_val; break;
        default: break;
        }
    }
    if (strtab_p == 0u || symtab_p == 0u || jmprel_p == 0u || jmprel_sz == 0u) {
        return 0u;
    }
    /* glibc 动态链接器可能已将 d_ptr 重定位为运行时 VA，也可能是未重定位偏移 */
    if (strtab_p < mod_base) strtab_p += load_bias;
    if (symtab_p < mod_base) symtab_p += load_bias;
    if (jmprel_p < mod_base) jmprel_p += load_bias;

    const char *strtab = (const char *)strtab_p;
    const ElfW(Sym) *symtab = (const ElfW(Sym) *)symtab_p;
#if UINTPTR_MAX > 0xffffffffu
#define G4HOOK_ELF_R_SYM(i) ELF64_R_SYM(i)
#else
#define G4HOOK_ELF_R_SYM(i) ELF32_R_SYM(i)
#endif
    if (pltrel_type == DT_RELA) {
        size_t n = jmprel_sz / sizeof(ElfW(Rela));
        const ElfW(Rela) *rels = (const ElfW(Rela) *)jmprel_p;
        for (size_t i = 0u; i < n; ++i) {
            uint32_t si = (uint32_t)G4HOOK_ELF_R_SYM(rels[i].r_info);
            if (si == 0u) continue;
            const char *sname = strtab + symtab[si].st_name;
            if (sname != NULL && strcmp(sname, sym_name) == 0) {
                return (uintptr_t)rels[i].r_offset - min_vaddr;
            }
        }
    } else {
        size_t n = jmprel_sz / sizeof(ElfW(Rel));
        const ElfW(Rel) *rels = (const ElfW(Rel) *)jmprel_p;
        for (size_t i = 0u; i < n; ++i) {
            uint32_t si = (uint32_t)G4HOOK_ELF_R_SYM(rels[i].r_info);
            if (si == 0u) continue;
            const char *sname = strtab + symtab[si].st_name;
            if (sname != NULL && strcmp(sname, sym_name) == 0) {
                return (uintptr_t)rels[i].r_offset - min_vaddr;
            }
        }
    }
#undef G4HOOK_ELF_R_SYM
    return 0u;
#else
    (void)mod_base;
    (void)sym_name;
    return 0u;
#endif
}

static inline uintptr_t g4hook_resolve_got_or_fallback(
    uintptr_t mod_base, const char *sym_name, uintptr_t fallback_off, int mock_mode)
{
    if (!mock_mode && mod_base >= 0x10000u && sym_name != NULL && sym_name[0] != '\0') {
        uintptr_t dyn = g4hook_find_got_offset(mod_base, sym_name);
        if (dyn != 0u) {
            return dyn;
        }
    }
    return fallback_off;
}

/* ========================================================================= */
/* 五代内部事件总线唯一原语 (L4: appFw.so @ 0x0054e9d9 规范 24B 包格式)       */
/* ========================================================================= */

#ifndef G5_EV_TACT_POWER_ON
#define G5_EV_TACT_POWER_ON          0x020f0005u
#define G5_EV_TACT_POWER_OFF         0x020f0004u
#endif

/* ZV-E10 / Gen5 Vlog 实体操控与模式切换内部事件 ID (appFw.so 0x034cxxxx 事件名表精确实证) */
#define G5_EV_TACT_EXPOSURE_MODE_ON   0x02240001u /* EVENT_INPUT_TACT_EXPOSURE_MODE_ON (顶部 Still/Movie/S&Q 切换) */
#define G5_EV_TACT_EXPOSURE_MODE_OFF  0x0216008eu /* EVENT_INPUT_TACT_EXPOSURE_MODE_OFF */
#define G5_EV_TACT_TELE_ON            0x020f00e7u /* EVENT_INPUT_TACT_TELE_ON (W/T 变焦杆 TELE 按下) */
#define G5_EV_TACT_TELE_REPEAT        0x020f00e8u /* EVENT_INPUT_TACT_TELE_REPEAT */
#define G5_EV_TACT_TELE_OFF           0x020f00e9u /* EVENT_INPUT_TACT_TELE_OFF */
#define G5_EV_TACT_WIDE_ON            0x020f00eau /* EVENT_INPUT_TACT_WIDE_ON (W/T 变焦杆 WIDE 按下) */
#define G5_EV_TACT_WIDE_REPEAT        0x020f00ebu /* EVENT_INPUT_TACT_WIDE_REPEAT */
#define G5_EV_TACT_WIDE_OFF           0x020f00ecu /* EVENT_INPUT_TACT_WIDE_OFF */
#define G5_EV_LENS_ZOOM_OFF           0x02090000u /* EVENT_INPUT_KEY_LENS_ZOOM_LEVER_OFF */
#define G5_EV_LENS_ZOOM_TELE_ON       0x02090001u /* EVENT_INPUT_KEY_LENS_ZOOM_LEVER_TELE_ON */
#define G5_EV_LENS_ZOOM_WIDE_ON       0x02090002u /* EVENT_INPUT_KEY_LENS_ZOOM_LEVER_WIDE_ON */

typedef int (*g4hook_g5_send_ev_fn_t)(const void *payload, uint32_t size);
static g4hook_g5_send_ev_fn_t g4hook_custom_g5_send_ev_fn = NULL;

static inline int g4hook_send_g5_internal_event(uintptr_t app_base, uint32_t event_id)
{
    /* pkt[0]=event_id, pkt[1]=0, pkt[2]=status(1), pkt[3]=prev_status(0) */
    uint32_t pkt[6] = { event_id, 0u, 1u, 0u, 0u, 0u };
    if (g4hook_custom_g5_send_ev_fn != NULL) {
        return g4hook_custom_g5_send_ev_fn(pkt, (uint32_t)sizeof(pkt));
    }
    if (!app_base) {
        logf_("ASTRA_KEY_ERR: app_base=0 (event=0x%08x)", event_id);
        return -1;
    }
    const uint8_t *fn_addr = (const uint8_t *)(app_base + 0x0054e9d8u);
    static const uint8_t expected[4] = { 0x2du, 0xe9u, 0xf0u, 0x41u }; /* push.w {r4-r8, lr} */
    if (memcmp(fn_addr, expected, sizeof(expected)) != 0) {
        logf_("ASTRA_KEY_ERR: appFw+0x54e9d8 签名不匹配 (%02x %02x %02x %02x)",
              fn_addr[0], fn_addr[1], fn_addr[2], fn_addr[3]);
        return -2;
    }
    g4hook_g5_send_ev_fn_t send_fn = (g4hook_g5_send_ev_fn_t)(app_base + 0x0054e9d9u);
    return send_fn(pkt, (uint32_t)sizeof(pkt));
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_CORE_HOOK_H */
