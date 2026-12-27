#ifndef G4HOST_BRIDGE_MEDIA_H
#error "Include g4host_bridge_media.h instead of g4host_bridge_dmm.h directly."
#endif

#ifndef G4HOST_BRIDGE_DMM_H
#define G4HOST_BRIDGE_DMM_H

/*
 * ============================================================================
 * 模块 1c：DMM 动态内存池跨代映射与 DCF 兜底分配器子模块 (A5 拆分)
 *   - 维护 DMM 0x660 (0x114000 B mmap) 合成句柄表，透传并保护 dmm_alloc_core / dmm_close_and_free
 *   - 挂钩 appFw:dmm_alloc_core (0x02b74098) 与 dmm_get_unit_size (0x02b747b0，首参为指针)，
 *     将五代回放滑屏缓存 0x64d 双池映射至四代 0x00000389 (4 槽) + 0x00050b3f (1 槽)，消除滑屏花屏/SDF 0x5
 *   - 保留 libmp5 18 项五代 DmmMemInfo unit_type 映射表
 * ============================================================================
 */

#ifdef __cplusplus
extern "C" {
#endif

#define G4MEDIA_DMM_DCF_UNIT_TYPE         0x660u
#define G4MEDIA_DMM_DCF_SIZE              0x00113898u
#define G4MEDIA_DMM_DCF_MMAP_SIZE         0x00114000u
#define G4MEDIA_DMM_HANDLE_BASE           0x7f00u
#define G4MEDIA_DMM_MAX_SLOTS             16u

typedef void *(*g4media_dmm_alloc_core_fn_t)(uint32_t unit_type, uint32_t a1, uint32_t cmd, uint32_t a3,
                                             void *out_unit, uint32_t flag, void *p_munmap);
typedef int (*g4media_dmm_close_and_free_fn_t)(uint32_t unit_handle);
typedef int (*g4media_appfw_dmm_alloc_core_fn_t)(uint32_t unit_type, uint32_t flag, void *out_unit);
typedef void (*g4media_appfw_dmm_get_unit_size_fn_t)(const uint32_t *in_unit_type_ptr, uint32_t *out_pair);

typedef struct {
    void     *addr;
    size_t    size;
    uint16_t  handle;
    uint32_t  unit_type;
    uint8_t   in_use;
} g4media_dmm_slot_t;

static g4media_dmm_alloc_core_fn_t          g4media_orig_dmm_alloc_core          = NULL;
static g4media_dmm_close_and_free_fn_t      g4media_orig_dmm_close_and_free      = NULL;
static g4media_appfw_dmm_alloc_core_fn_t    g4media_orig_appfw_dmm_alloc_core    = NULL;
static g4media_appfw_dmm_get_unit_size_fn_t g4media_orig_appfw_dmm_get_unit_size = NULL;
static volatile int                         g4media_appfw_dmm_remap_enabled      = 1;
static g4media_dmm_slot_t                   g4media_dmm_slots[G4MEDIA_DMM_MAX_SLOTS];
static pthread_mutex_t                      g4media_dmm_lock                     = PTHREAD_MUTEX_INITIALIZER;

static inline void g4media_set_appfw_dmm_remap_enabled(int en)
{
    g4media_appfw_dmm_remap_enabled = en ? 1 : 0;
}

/**
 * @brief 将 appFw.so 五代回放滑屏缓存 DMM unit_type=0x64d 优先映射为四代 4 槽物理池 0x00000389 (1920x1088x2 = 0x3fc000)
 */
static inline uint32_t g4media_remap_appfw_dmm_unit_type(uint32_t unit_type)
{
    if (unit_type == 0x0000064du) {
        return 0x00000389u;
    }
    return unit_type;
}

/**
 * @brief 当主池 0x00000389 (4 槽) 满时，将 0x64d 兜底回退至同 Bank 0x13 的单槽池 0x00050b3f (凑齐 5 槽)
 */
static inline uint32_t g4media_remap_appfw_dmm_fallback_unit_type(uint32_t unit_type)
{
    if (unit_type == 0x0000064du) {
        return 0x00050b3fu;
    }
    return 0u;
}

/**
 * @brief 将 libmp5.so 仅存在于五代的 18 个 DmmMemInfo unit_type 映射为四代 av-cam.bin 真实物理池与备选链
 */
static inline int g4media_remap_mp5_dmm_unit_type(uint32_t unit_type,
                                                  uint32_t *out_primary,
                                                  uint32_t *out_fallback1,
                                                  uint32_t *out_fallback2)
{
    uint32_t p0 = 0u, p1 = 0u, p2 = 0u;
    switch (unit_type) {
    case 0x0008122bu:
    case 0x00081227u:
        p0 = 0x000003ceu;
        break;
    case 0x0008120cu:
        p0 = 0x000003cfu;
        break;
    case 0x00080f1au:
    case 0x00080f1bu:
    case 0x00080f1cu:
        p0 = 0x000002bcu;
        p1 = 0x00000321u;
        break;
    case 0x0008101au:
    case 0x0008101cu:
        p0 = 0x000002bdu;
        break;
    case 0x0008111eu:
    case 0x00081120u:
    case 0x00081123u:
    case 0x00081159u:
    case 0x000002c1u:
        p0 = 0x000002beu;
        p1 = 0x00000311u;
        p2 = 0x00000337u;
        break;
    case 0x00080f1du:
    case 0x0008105cu:
    case 0x000003c3u:
        p0 = 0x000003c6u;
        break;
    case 0x0008101du:
        p0 = 0x000002c6u;
        p1 = 0x000002bdu;
        break;
    case 0x0000039bu:
        p0 = 0x0000039au;
        p1 = 0x000002c6u;
        break;
    case 0x0000064du:
        p0 = 0x00000389u;
        p1 = 0x00050b3fu;
        break;
    default:
        return 0;
    }
    if (out_primary)   *out_primary   = p0;
    if (out_fallback1) *out_fallback1 = p1;
    if (out_fallback2) *out_fallback2 = p2;
    return 1;
}

static void *g4media_hook_dmm_alloc_core(uint32_t unit_type, uint32_t a1, uint32_t cmd, uint32_t a3,
                                         void *out_unit, uint32_t flag, void *p_munmap)
{
    /* 保持原样透传四代 DMM，不再抢先重映射 codec unit_type（避免回归导致相册回放 munmap EINVAL） */
    void *orig_rc = g4media_orig_dmm_alloc_core
        ? g4media_orig_dmm_alloc_core(unit_type, a1, cmd, a3, out_unit, flag, p_munmap)
        : NULL;
    if (orig_rc != NULL) {
        return orig_rc;
    }

    if (cmd == 1u && unit_type == G4MEDIA_DMM_DCF_UNIT_TYPE && out_unit != NULL) {
        void *buf = mmap(NULL, G4MEDIA_DMM_DCF_MMAP_SIZE, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (buf == MAP_FAILED) {
            logf_("G4_MEDIA_DMM_ERR: fallback mmap(0x%x) 失败 errno=%d",
                  (unsigned)G4MEDIA_DMM_DCF_MMAP_SIZE, errno);
            return NULL;
        }

        uint16_t handle = 0u;
        pthread_mutex_lock(&g4media_dmm_lock);
        for (size_t i = 0u; i < G4MEDIA_DMM_MAX_SLOTS; i++) {
            if (!g4media_dmm_slots[i].in_use) {
                handle = (uint16_t)(G4MEDIA_DMM_HANDLE_BASE + i);
                g4media_dmm_slots[i].addr      = buf;
                g4media_dmm_slots[i].size      = G4MEDIA_DMM_DCF_MMAP_SIZE;
                g4media_dmm_slots[i].handle    = handle;
                g4media_dmm_slots[i].unit_type = unit_type;
                g4media_dmm_slots[i].in_use    = 1u;
                break;
            }
        }
        pthread_mutex_unlock(&g4media_dmm_lock);

        if (handle == 0u) {
            munmap(buf, G4MEDIA_DMM_DCF_MMAP_SIZE);
            logf_("G4_MEDIA_DMM_ERR: 合成句柄表已满 (max=%u)，回退分配失败", (unsigned)G4MEDIA_DMM_MAX_SLOTS);
            return NULL;
        }

        uint8_t *uo = (uint8_t *)out_unit;
        memset(uo, 0, 0x60u);
        g4media_wr16(uo + 0x04u, handle);
        g4media_wr32(uo + 0x0cu, unit_type);
        g4media_wr32(uo + 0x10u, G4MEDIA_DMM_DCF_SIZE);
        g4media_wr32(uo + 0x14u, (uint32_t)(uintptr_t)buf);
        g4media_wr32(uo + 0x50u, (uint32_t)(uintptr_t)buf);

        logf_("G4_MEDIA_DMM: fallback mmap for unit_type=0x%x -> handle=0x%04x buf=%p size=0x%x",
              unit_type, (unsigned)handle, buf, (unsigned)G4MEDIA_DMM_DCF_MMAP_SIZE);
        return buf;
    }

    if (cmd == 1u && g4media_cfys_take_log_slot(0)) {
        logf_("G4_MEDIA_DMM_WARN: dmm_alloc_core(unit_type=0x%x, cmd=%u, out=%p) -> NULL",
              unit_type, cmd, out_unit);
    }
    return NULL;
}

static int g4media_hook_dmm_close_and_free(uint32_t unit_handle)
{
    uint16_t h = (uint16_t)(unit_handle & 0xffffu);
    if (h == 0xffffu) {
        /* #10: 拦截 0x064d 分配失败残留的无效哨兵句柄 0xFFFF，避免反复向四代 DMM 发送非法释放 */
        return 0;
    }
    if (h >= G4MEDIA_DMM_HANDLE_BASE && h < G4MEDIA_DMM_HANDLE_BASE + G4MEDIA_DMM_MAX_SLOTS) {
        size_t idx = (size_t)(h - G4MEDIA_DMM_HANDLE_BASE);
        void *addr = NULL;
        size_t sz  = 0u;
        uint32_t utype = 0u;
        pthread_mutex_lock(&g4media_dmm_lock);
        if (g4media_dmm_slots[idx].in_use && g4media_dmm_slots[idx].handle == h) {
            addr  = g4media_dmm_slots[idx].addr;
            sz    = g4media_dmm_slots[idx].size;
            utype = g4media_dmm_slots[idx].unit_type;
            g4media_dmm_slots[idx].in_use    = 0u;
            g4media_dmm_slots[idx].addr      = NULL;
            g4media_dmm_slots[idx].size      = 0u;
            g4media_dmm_slots[idx].handle    = 0u;
            g4media_dmm_slots[idx].unit_type = 0u;
        }
        pthread_mutex_unlock(&g4media_dmm_lock);

        if (addr != NULL && sz > 0u) {
            munmap(addr, sz);
            logf_("G4_MEDIA_DMM: close_and_free handle=0x%04x unit_type=0x%x -> munmap(%p, 0x%x)",
                  (unsigned)h, utype, addr, (unsigned)sz);
            return 0;
        }
    }
    return g4media_orig_dmm_close_and_free ? g4media_orig_dmm_close_and_free(unit_handle) : 0;
}

static int g4media_hook_appfw_dmm_alloc_core(uint32_t unit_type, uint32_t flag, void *out_unit)
{
    if (!g4media_orig_appfw_dmm_alloc_core) {
        return -1;
    }
    if (!g4media_appfw_dmm_remap_enabled) {
        return g4media_orig_appfw_dmm_alloc_core(unit_type, flag, out_unit);
    }
    uint32_t primary  = g4media_remap_appfw_dmm_unit_type(unit_type);
    uint32_t fallback = g4media_remap_appfw_dmm_fallback_unit_type(unit_type);
    if (primary != unit_type) {
        uint32_t used = primary;
        int rc = g4media_orig_appfw_dmm_alloc_core(primary, flag, out_unit);
        if (rc != 0 && fallback != 0u) {
            rc = g4media_orig_appfw_dmm_alloc_core(fallback, flag, out_unit);
            used = fallback;
        }
        static volatile uint32_t s_appfw_dmm_log = 0u;
        uint32_t seq = __sync_add_and_fetch(&s_appfw_dmm_log, 1u);
        if (seq <= 32u || (seq % 64u) == 0u) {
            uint32_t hdl  = out_unit ? g4media_rd32((const uint8_t *)out_unit + 4u) : 0u;
            uint32_t addr = out_unit ? g4media_rd32((const uint8_t *)out_unit + 8u) : 0u;
            uint32_t sz   = out_unit ? g4media_rd32((const uint8_t *)out_unit + 12u) : 0u;
            logf_("G4_MEDIA_DMM: appFw alloc_core #%u (0x%08x -> 0x%08x, flag=0x%x) -> rc=%d handle=0x%x addr=0x%x size=0x%x",
                  seq, unit_type, used, flag, rc, hdl, addr, sz);
        }
        return rc;
    }
    return g4media_orig_appfw_dmm_alloc_core(unit_type, flag, out_unit);
}

static void g4media_hook_appfw_dmm_get_unit_size(const uint32_t *in_unit_type_ptr, uint32_t *out_pair)
{
    if (!g4media_orig_appfw_dmm_get_unit_size) {
        return;
    }
    if (g4media_appfw_dmm_remap_enabled && in_unit_type_ptr != NULL) {
        uint32_t orig_ut   = *in_unit_type_ptr;
        uint32_t mapped_ut = g4media_remap_appfw_dmm_unit_type(orig_ut);
        if (mapped_ut != orig_ut) {
            g4media_orig_appfw_dmm_get_unit_size(&mapped_ut, out_pair);
            return;
        }
    }
    g4media_orig_appfw_dmm_get_unit_size(in_unit_type_ptr, out_pair);
}

#ifdef __cplusplus
}
#endif

#endif /* G4HOST_BRIDGE_DMM_H */
