#ifndef G4HOST_BRIDGE_GLPROBE_H
#define G4HOST_BRIDGE_GLPROBE_H

/* 临时诊断：只在 /setting/astra/glprobe 存在时启用。
 * 在 libOb5 渲染器表槽 +0x3c（drawFramebuffer 提交前）调用已确认的
 * glClear wrapper (libOb5+0x16d400)，验证该点 GL 上下文/FBO 是否有效。
 * 无 flag 时零开销、零改写。 */

#include <stdint.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/mman.h>

#define G4GLPROBE_FLAG_PATH "/setting/astra/glprobe"
#define G4GLPROBE_RENDERER_TABLE_OFF 0x3c82d0u
#define G4GLPROBE_SLOT_OFF 0x3cu
#define G4GLPROBE_GLCLEAR_OFF 0x16d400u
#define G4GLPROBE_FRAMES 120u

static uintptr_t g4glprobe_ob5_base = 0u;
static int (*g4glprobe_orig_slot3c)(int, int, int, int) = NULL;
static volatile int g4glprobe_active = 0;
static volatile uint32_t g4glprobe_frames_left = 0u;

static int g4glprobe_slot3c(int a, int b, int c, int d)
{
    if (__atomic_load_n(&g4glprobe_active, __ATOMIC_ACQUIRE) != 0 &&
        g4glprobe_ob5_base != 0u &&
        __atomic_load_n(&g4glprobe_frames_left, __ATOMIC_ACQUIRE) > 0u) {
        uint32_t left = __atomic_sub_fetch(&g4glprobe_frames_left, 1u, __ATOMIC_ACQ_REL);
        if (left == (G4GLPROBE_FRAMES - 1u)) {
            logf_("G4GLPROBE: first frame before slot3c args=(%d,%d,%d,%d) base=0x%lx; calling glClear(0x4000)",
                  a, b, c, d, (unsigned long)g4glprobe_ob5_base);
        }
        void (*glclear_fn)(uint32_t) = (void (*)(uint32_t))(g4glprobe_ob5_base + G4GLPROBE_GLCLEAR_OFF);
        glclear_fn(0x4000u); /* GL_COLOR_BUFFER_BIT */
        if (left == 0u) {
            logf_("G4GLPROBE: probe finished after %u frames; original slot3c restored behavior continues",
                  (unsigned)G4GLPROBE_FRAMES);
        }
    }
    if (g4glprobe_orig_slot3c != NULL) {
        return g4glprobe_orig_slot3c(a, b, c, d);
    }
    return 0;
}

static void g4glprobe_install(uintptr_t ob5_base)
{
    if (ob5_base == 0u || access(G4GLPROBE_FLAG_PATH, F_OK) != 0) {
        return;
    }
    uintptr_t table_ptr_addr = ob5_base + G4GLPROBE_RENDERER_TABLE_OFF;
    uintptr_t table = *(volatile uintptr_t *)table_ptr_addr;
    logf_("G4GLPROBE: flag present ob5=0x%lx table_ptr_addr=0x%lx table=0x%lx",
          (unsigned long)ob5_base, (unsigned long)table_ptr_addr, (unsigned long)table);
    if (table < 0x10000u || table >= 0xf0000000u) {
        logf_("G4GLPROBE: invalid table pointer, abort");
        return;
    }
    uintptr_t *slot = (uintptr_t *)(table + G4GLPROBE_SLOT_OFF);
    uintptr_t old_fn = *slot;
    logf_("G4GLPROBE: slot=%p old=0x%lx ob5_range=0x%lx..0x%lx",
          (void *)slot, (unsigned long)old_fn, (unsigned long)ob5_base,
          (unsigned long)(ob5_base + 0x3c8000u));
    if (old_fn < ob5_base || old_fn >= ob5_base + 0x3c8000u) {
        logf_("G4GLPROBE: old slot is not inside libOb5, abort (do not patch)");
        return;
    }
    uintptr_t page = ((uintptr_t)slot) & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4GLPROBE: mprotect RW failed errno=%d", errno);
        return;
    }
    g4glprobe_ob5_base = ob5_base;
    g4glprobe_orig_slot3c = (int (*)(int, int, int, int))old_fn;
    g4glprobe_frames_left = G4GLPROBE_FRAMES;
    __atomic_store_n(&g4glprobe_active, 1, __ATOMIC_RELEASE);
    *slot = (uintptr_t)&g4glprobe_slot3c;
    __builtin___clear_cache((char *)slot, (char *)slot + 4);
    /* 该表页在 libOb5 的 RW BSS/data 段；必须保留可写，不能降为只读。 */
    (void)mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE);
    logf_("G4GLPROBE: installed slot3c hook -> %p", (void *)&g4glprobe_slot3c);
}

#endif /* G4HOST_BRIDGE_GLPROBE_H */
