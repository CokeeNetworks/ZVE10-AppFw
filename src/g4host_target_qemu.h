/*
 * Auto-extracted QEMU target adapter sections from appFwBoot_g4host.c (A2).
 * Guarded by single-use G4HOST_TARGET_QEMU_PHASE_* macros to preserve C declaration order.
 */

#ifdef G4HOST_TARGET_QEMU_PHASE_FB
/* QEMU FB / VRAM mmap */
#ifndef ZVE10_REAL_DEVICE

static uintptr_t get_phys_addr(void *vaddr)
{
    uintptr_t page_size = 4096;
    uintptr_t v_page = (uintptr_t)vaddr / page_size;
    int fd = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0) return 0;
    off_t offset = v_page * 8;
    uint64_t entry = 0;
    if (pread(fd, &entry, 8, offset) != 8) {
        close(fd);
        return 0;
    }
    close(fd);
    if (!(entry & (1ULL << 63))) return 0;
    uint64_t pfn = entry & ((1ULL << 55) - 1);
    return (pfn * page_size) + ((uintptr_t)vaddr % page_size);
}

/* 校验虚拟地址区间 [addr, addr+len) 在 /proc/self/maps 中完整覆盖且具备 rw 权限，避免单页探测导致越界段错误 */
static int g5_va_range_rw_ok(uintptr_t addr, size_t len, uintptr_t expected_phys)
{
    if (addr < 0x10000u || len == 0 || addr > (uintptr_t)(-1) - len) return 0;
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return 0;

    uintptr_t cur = addr;
    uintptr_t end_req = addr + len;
    int covered = 0;
    int all_devmem = 1;
    char buf[2048];
    size_t carry = 0;

    for (;;) {
        ssize_t n = read(fd, buf + carry, sizeof(buf) - 1u - carry);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        size_t total = carry + (size_t)n;
        buf[total] = '\0';

        char *line = buf;
        for (;;) {
            char *nl = strchr(line, '\n');
            if (!nl && n > 0) break;
            if (!nl && line[0] == '\0') break;
            if (nl) *nl = '\0';

            char *dash = NULL;
            unsigned long v_start = strtoul(line, &dash, 16);
            if (dash && *dash == '-') {
                char *sp = NULL;
                unsigned long v_end = strtoul(dash + 1, &sp, 16);
                while (sp && *sp == ' ') sp++;
                if (sp && sp[0] != '\0' && sp[1] != '\0') {
                    if ((uintptr_t)v_end > cur) {
                        if ((uintptr_t)v_start > cur) {
                            close(fd);
                            return 0;
                        }
                        if (sp[0] != 'r' || sp[1] != 'w') {
                            close(fd);
                            return 0;
                        }
                        if (!strstr(sp, "/dev/mem")) {
                            all_devmem = 0;
                        }
                        cur = (uintptr_t)v_end;
                        if (cur >= end_req) {
                            covered = 1;
                            break;
                        }
                    }
                }
            }
            if (!nl) break;
            line = nl + 1;
        }
        if (covered || n == 0) break;
        carry = total - (size_t)(line - buf);
        if (carry >= sizeof(buf) - 1u) {
            /* 单行过长时安全丢弃余下片段，避免死循环 */
            carry = 0;
        } else if (carry > 0) {
            memmove(buf, line, carry);
        }
    }
    close(fd);
    if (!covered) return 0;

    if (!all_devmem) {
        uintptr_t p0 = get_phys_addr((void *)addr);
        if (p0 == 0) return 0;
        if (expected_phys != 0 && p0 != expected_phys) return 0;
    }
    return 1;
}

struct surface_mapping {
    void *base;
    size_t length;
    unsigned char *pixels;
};

static inline uint16_t ui_u16(const void *v) { uint16_t n; memcpy(&n, v, 2); return n; }
static inline uint32_t ui_u32(const void *v) { uint32_t n; memcpy(&n, v, 4); return n; }
static inline int16_t  ui_s16(const void *v) { return (int16_t)ui_u16(v); }
static inline unsigned ui_bpp(unsigned f) { return f == 0 ? 2 : (f == 3 ? 1 : (f == 1 || f == 7 ? 4 : 0)); }

static int map_surface(uint32_t physical, size_t span, struct surface_mapping *m)
{
    static int mem_fd = -1;
    if (physical < 0x00100000u || physical >= 0x40000000u || span > 0x40000000u - physical)
        return -5;
    if (mem_fd < 0) mem_fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (mem_fd < 0) return -5;
    unsigned delta = physical & 4095;
    m->length = (span + delta + 4095) & ~(size_t)4095;
    m->base = mmap(NULL, m->length, PROT_READ | PROT_WRITE, MAP_SHARED, mem_fd, physical & ~4095u);
    if (m->base == MAP_FAILED) return -5;
    m->pixels = (unsigned char *)m->base + delta;
    return 0;
}

static inline void ui_pixel_get(const unsigned char *p, unsigned f, unsigned c[4])
{
    if (f == 0) {
        unsigned n = ui_u16(p);
        for (int i = 0; i < 4; ++i) c[i] = ((n >> (12 - i * 4)) & 15) * 17;
    } else if (f == 3) {
        c[0] = c[1] = c[2] = 255; c[3] = p[0];
    } else {
        for (int i = 0; i < 4; ++i) c[i] = p[f == 1 ? 3 - i : i];
    }
}

static inline void ui_pixel_put(unsigned char *p, unsigned f, const unsigned c[4])
{
    if (f == 0) {
        uint16_t n = 0;
        for (int i = 0; i < 4; ++i) n |= (c[i] >> 4) << (12 - i * 4);
        memcpy(p, &n, 2);
    } else {
        for (int i = 0; i < 4; ++i) p[f == 1 ? 3 - i : i] = c[i];
    }
}

static inline unsigned ui_scale(unsigned x, unsigned a) { return (x * a + 127) / 255; }

static inline void ui_composite(unsigned char *dst, unsigned fmt, unsigned c[4], unsigned opacity, unsigned mode)
{
    unsigned old[4], out[4];
    ui_pixel_get(dst, fmt, old);
    unsigned factor = mode ? ui_scale(c[3], opacity) : opacity;
    for (int i = 0; i < 3; ++i) out[i] = ui_scale(c[i], factor) + ui_scale(old[i], 255 - factor);
    out[3] = ui_scale(c[3], opacity) + ui_scale(old[3], 255 - factor);
    for (int i = 0; i < 4; ++i) if (out[i] > 255) out[i] = 255;
    ui_pixel_put(dst, fmt, out);
}

static int ui_surface_check(const unsigned char *p, size_t *span)
{
    unsigned w = ui_u16(p + 4), h = ui_u16(p + 6), bpp = ui_bpp(ui_u32(p + 16));
    if (!w || !h || w > 8192 || h > 8192 || !bpp || ui_u32(p + 20)) return -5;
    *span = (size_t)w * h * bpp;
    return *span <= 64 * 1024 * 1024 ? 0 : -5;
}

static int ui_fill_rect(unsigned char *dst, size_t capacity, const unsigned char *p)
{
    size_t span;
    unsigned fmt = ui_u32(p + 16), bpp = ui_bpp(fmt), sw = ui_u16(p + 4), sh = ui_u16(p + 6);
    int x = ui_s16(p + 8), y = ui_s16(p + 10), w = ui_s16(p + 12), h = ui_s16(p + 14);
    unsigned mode = ui_u32(p + 36);
    if (ui_surface_check(p, &span) || capacity < span || fmt == 3 || w <= 0 || h <= 0 || mode > 1 || ui_u32(p + 24)) return -5;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > (int)sw ? (int)sw : x + w, y1 = y + h > (int)sh ? (int)sh : y + h;
    for (int j = y0; j < y1; ++j) for (int i = x0; i < x1; ++i) {
        unsigned c[4] = {p[28], p[29], p[30], p[31]};
        ui_composite(dst + ((size_t)j * sw + i) * bpp, fmt, c, p[32], mode);
    }
    return 0;
}

static int ui_blit_surface(unsigned char *dst, size_t dc, const unsigned char *src, size_t sc, const unsigned char *p)
{
    size_t ss, ds;
    const unsigned char *d = p + 24;
    unsigned sf = ui_u32(p + 16), df = ui_u32(d + 24), sb = ui_bpp(sf), db = ui_bpp(df);
    unsigned char descriptor[24];
    memcpy(descriptor, d, 8); memcpy(descriptor + 16, p + 48, 8);
    if (ui_surface_check(p, &ss) || ui_surface_check(descriptor, &ds) || dc < ds || sc < ss || df == 3) return -5;
    unsigned sw = ui_u16(p + 4), sh = ui_u16(p + 6), dw = ui_u16(d + 4), dh = ui_u16(d + 6);
    int sx = ui_s16(p + 8), sy = ui_s16(p + 10), rw = ui_s16(p + 12), rh = ui_s16(p + 14);
    int dx = ui_s16(p + 32), dy = ui_s16(p + 34), ow = ui_s16(p + 36), oh = ui_s16(p + 38);
    int cx = ui_s16(p + 40), cy = ui_s16(p + 42), cw = ui_s16(p + 44), ch = ui_s16(p + 46);
    unsigned flags = ui_u32(p + 144), mode = ui_u32(p + 68);
    if (sx < 0 || sy < 0 || rw <= 0 || rh <= 0 || sx + rw > (int)sw || sy + rh > (int)sh ||
        ow <= 0 || oh <= 0 || cw <= 0 || ch <= 0 || mode > 1 || (flags & ~15u) || ui_u32(p + 56) ||
        cx < 0 || cy < 0 || cx + cw > (int)dw || cy + ch > (int)dh) return -5;
    int x0 = dx < cx ? cx : dx, y0 = dy < cy ? cy : dy;
    int x1 = dx + ow > cx + cw ? cx + cw : dx + ow, y1 = dy + oh > cy + ch ? cy + ch : dy + oh;
    for (int j = y0; j < y1; ++j) {
        int sj = sy + (j - dy) * rh / oh;
        for (int i = x0; i < x1; ++i) {
            int si = sx + (i - dx) * rw / ow;
            unsigned c[4];
            ui_pixel_get(src + ((size_t)sj * sw + si) * sb, sf, c);
            ui_composite(dst + ((size_t)j * dw + i) * db, df, c, 255, mode);
        }
    }
    return 0;
}

/* Morton 瓦片解包算法（将 GPE 内部瓦片平铺数据解包为标准行优先 RGBA4444 Framebuffer） */
static int g5_present_unpack(unsigned char *dst, size_t ds,
                             const unsigned char *src, size_t ss,
                             unsigned width, unsigned height)
{
    if (!dst || !src || ds < width * height * 2 || ss < width * height * 2)
        return -1;
    for (unsigned y = 0; y < height; ++y) {
        unsigned sy = height - 1 - y; /* Morton bottom-up 坐标翻转 */
        for (unsigned x = 0; x < width; ++x) {
            unsigned tile = (sy >> 3) * (width >> 3) + (x >> 3);
            unsigned z = (x & 1) | ((sy & 1) << 1) | ((x & 2) << 1) |
                         ((sy & 2) << 2) | ((x & 4) << 2) | ((sy & 4) << 3);
            size_t from = (tile * 64 + z) * 2;
            size_t to = (y * width + x) * 2;
            dst[to] = src[from];
            dst[to + 1] = src[from + 1];
        }
    }
    return 0;
}

#endif /* !ZVE10_REAL_DEVICE */
#endif /* G4HOST_TARGET_QEMU_PHASE_FB */

#ifdef G4HOST_TARGET_QEMU_PHASE_RENDER
/* QEMU GLES / Surface / Draw compositor */
#ifndef ZVE10_REAL_DEVICE

static volatile uint32_t g_fb_sync_seq = 0;
static uint64_t g_last_fb_hash = 0;
static volatile int g_web_interactive_cached = -1;

static int g5_is_web_interactive(void)
{
    if (g_web_interactive_cached >= 0) return g_web_interactive_cached;
    int flag = 0;
    int fd = open("/proc/cmdline", O_RDONLY);
    if (fd >= 0) {
        char buf[512];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            if (g5_cmdline_has_token(buf, "web_ui=1")) flag = 1;
        }
    }
    g_web_interactive_cached = flag;
    return flag;
}

static uint64_t g5_fnv1a_64(const uint8_t *buf, size_t len)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    /* 步进按 4 字节采样的快速一致摘要，足够精确感知 UI 变更且保持高帧率 */
    const uint32_t *w = (const uint32_t *)(const void *)buf;
    size_t nw = len / 4u;
    for (size_t i = 0; i < nw; i++) {
        h ^= (uint64_t)w[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static void export_frame_data(const void *pixels, size_t span, uint32_t fallback_phys, const char *source_tag, int sync_vram)
{
    if (!pixels || span < 640u * 480u * 2u) return;
    int interactive = g5_is_web_interactive();
    if (!interactive) {
        size_t nonzero = 0;
        const unsigned char *px = (const unsigned char *)pixels;
        for (size_t k = 0; k < span; k++) {
            if (px[k] != 0) nonzero++;
        }
        logf_("[%s] 像素缓冲区非零字节数 = %zu / %zu (%.1f%%)",
              source_tag, nonzero, span, (double)nonzero * 100.0 / span);
        if (nonzero <= 500u) return;
    } else if (!sync_vram) {
        return;
    }

    uintptr_t phys = get_phys_addr((void *)pixels);
    if (!phys) phys = fallback_phys;

    if (interactive) {
        uint64_t h = g5_fnv1a_64((const uint8_t *)pixels, span);
        if (h == g_last_fb_hash && g_fb_sync_seq > 0u) return;
        g_last_fb_hash = h;
    } else {
        logf_("ASTRA_FB_READY physical=0x%08lx w=640 h=480 size=%zu fb=%p tag=%s",
              (unsigned long)phys, span, pixels, source_tag);
        int fd = open("/log/astra/astra_frame.bin", O_WRONLY | O_CREAT | O_TRUNC | O_SYNC, 0644);
        if (fd >= 0) {
            (void)write(fd, pixels, span);
            fsync(fd);
            close(fd);
            logf_("  [★ 成功捕获五代真实全彩图像！] 已写入 /log/astra/astra_frame.bin");
        }
    }

    int ready_fd = open("/log/astra/frame_ready", O_WRONLY | O_CREAT | O_TRUNC | O_SYNC, 0644);
    if (ready_fd >= 0) {
        fsync(ready_fd);
        close(ready_fd);
    }

    if (sync_vram) {
        struct surface_mapping vram_map = {0};
        if (map_surface(0x20000000u, span, &vram_map) == 0) {
            memcpy(vram_map.pixels, pixels, span);
            __sync_synchronize();
            munmap(vram_map.base, vram_map.length);
            uint32_t seq = __sync_add_and_fetch(&g_fb_sync_seq, 1u);
            if (interactive) {
                logf_("ASTRA_FB_SYNC seq=%u phys=0x20000000", seq);
            } else {
                logf_("  [★ 显存同步完成] 已将 %zu 字节镜像写入 0x20000000", span);
            }
        }
    }
}

static unsigned g_present_frame_count = 0;

static uintptr_t g5_hook_present(uintptr_t params, uintptr_t b, uintptr_t c, uintptr_t d)
{
    (void)b; (void)c; (void)d;
    const uint32_t *p = (const uint32_t *)params;
    if (!p) return (uintptr_t)-1;
    uint32_t src_phys = p[0];
    uint32_t dst_phys = p[1];
    unsigned w = (p[6] == 640u || p[6] == 480u) ? p[6] : 640u;
    unsigned h = (p[7] == 480u || p[7] == 640u) ? p[7] : 480u;
    size_t span = (size_t)w * h * 2u;
    int is_main_present = (p[5] == 0x4401u || src_phys == 0x20589300u);

    g_present_frame_count++;
    if (!g5_is_web_interactive() || g_present_frame_count <= 5u) {
        logf_("G5_PRESENT [#%u]: src_phys=0x%08x dst_phys=0x%08x w=%u h=%u (params[2..5]=%08x,%08x,%08x,%08x)",
              g_present_frame_count, src_phys, dst_phys, w, h, p[2], p[3], p[4], p[5]);
    }

    struct surface_mapping src_map = {0}, dst_map = {0};
    if (map_surface(src_phys, span, &src_map) == 0) {
        if (map_surface(dst_phys, span, &dst_map) == 0) {
            g5_present_unpack(dst_map.pixels, span, src_map.pixels, span, w, h);
            __sync_synchronize();
            export_frame_data(dst_map.pixels, span, dst_phys, "PRESENT_UNPACKED", is_main_present);
            munmap(dst_map.base, dst_map.length);
        } else {
            /* dst_phys (如 0xfe33a000) 不可映射时也必须将 Morton 瓦片解包为线性底图再导出，避免花屏 */
            static pthread_mutex_t s_unpack_mtx = PTHREAD_MUTEX_INITIALIZER;
            static unsigned char *s_unpack_buf = NULL;
            static size_t s_unpack_cap = 0;
            pthread_mutex_lock(&s_unpack_mtx);
            if (!s_unpack_buf || s_unpack_cap < span) {
                free(s_unpack_buf);
                s_unpack_buf = (unsigned char *)malloc(span);
                s_unpack_cap = s_unpack_buf ? span : 0;
            }
            if (s_unpack_buf && s_unpack_cap >= span &&
                g5_present_unpack(s_unpack_buf, span, src_map.pixels, span, w, h) == 0) {
                export_frame_data(s_unpack_buf, span, src_phys, "PRESENT_UNPACK_BUF", is_main_present);
            }
            pthread_mutex_unlock(&s_unpack_mtx);
        }
        munmap(src_map.base, src_map.length);
    } else if (!g5_is_web_interactive()) {
        logf_("G5_PRESENT [#%u]: map_surface(src_phys=0x%08x) 失败", g_present_frame_count, src_phys);
    }
    return 0;
}

typedef uintptr_t (*g5_entry_fn)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
static g5_entry_fn g_orig_update_records = NULL;

/* Thumb 跳板安装器（专用于 0x124bb4 等第 6 字节含 ldr rX, [pc, #imm] 的函数） */
static int install_update_records_hook(uintptr_t ob5_base, uint32_t offset, g5_entry_fn replacement, g5_entry_fn *original)
{
    unsigned char *address = (unsigned char *)(ob5_base + offset);
    static const unsigned char expected[8] = {0xb0, 0xb5, 0x0c, 0x46, 0x86, 0xb0, 0x1c, 0x49};
    if (memcmp(address, expected, 8) != 0) {
        logf_("HOOK_TRAMP: 0x%x prologue mismatch!", offset);
        return -1;
    }
    uint16_t load = ui_u16(address + 6); /* 0x491c */
    uint32_t literal = *(uint32_t *)(((uintptr_t)(address + 10) & ~(uintptr_t)3) + (load & 255) * 4);
    unsigned char *code = (unsigned char *)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) {
        logf_("HOOK_TRAMP: mmap failed errno=%d", errno);
        return -1;
    }
    if (mprotect((void *)((uintptr_t)address & ~(uintptr_t)4095), 4096, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        logf_("HOOK_TRAMP: mprotect failed errno=%d", errno);
        munmap(code, 4096);
        return -1;
    }
    memcpy(code, address, 12);
    uint16_t relocated = (load & 0xff00) | 3; /* 指向 code + 20 */
    memcpy(code + 6, &relocated, 2);
    /* 跳回 address + 12 (Thumb 模式) */
    code[12] = 0xdf; code[13] = 0xf8; code[14] = 0x00; code[15] = 0xf0;
    uint32_t resume_addr = ((uint32_t)(uintptr_t)(address + 12)) | 1u;
    memcpy(code + 16, &resume_addr, 4);
    memcpy(code + 20, &literal, 4);
    __builtin___clear_cache((char *)code, (char *)code + 24);
    *original = (g5_entry_fn)((uintptr_t)code | 1u);

    /* 在 address 安装跳转至 replacement */
    address[0] = 0xdf; address[1] = 0xf8; address[2] = 0x00; address[3] = 0xf0;
    uint32_t to = (uint32_t)(uintptr_t)replacement;
    memcpy(address + 4, &to, 4);
    __builtin___clear_cache((char *)address, (char *)address + 8);
    logf_("HOOK_TRAMP: libOb5:update_records (%p -> %p, orig_tramp=%p, lit=0x%08x) 安装成功",
          (void *)address, (void *)replacement, (void *)*original, literal);
    return 0;
}

static uintptr_t g5_hook_engine_wait(uintptr_t engine, uintptr_t b, uintptr_t c, uintptr_t d)
{
    (void)b; (void)c; (void)d;
    static unsigned wait_count = 0;
    if (++wait_count <= 10 || (wait_count % 30 == 0)) {
        logf_("G5_WAIT [#%u]: engine=%p (模拟 GPU 处理完成)", wait_count, (void *)engine);
    }
    if (engine == 2) return 0x40000000u; /* 匹配四代 present 完成标志 */
    return 1; /* 返回 1 表示 GPU 等待完成 */
}

static uintptr_t g5_ob5_base = 0;
static unsigned g_rec_cb_calls = 0;

static uintptr_t g5_hook_update_records(uintptr_t records, uintptr_t count, uintptr_t c, uintptr_t d)
{
    (void)c;
    (void)d;
    static unsigned rec_calls = 0;
    rec_calls++;
    if (rec_calls <= 15 || (rec_calls % 20 == 0)) {
        logf_("G5_RECORDS [#%u]: records=%p count=%lu", rec_calls, (void *)records, (unsigned long)count);
    }
    if (records && count > 0 && count <= 8) {
        for (unsigned i = 0; i < count; i++) {
            const unsigned char *r = (const unsigned char *)records + i * 32;
            uint32_t bitmap = *(const uint32_t *)(r + 28);
            uint32_t phys   = *(const uint32_t *)(r + 20);
            if (rec_calls <= 5) {
                logf_("  [Record #%u]: bitmap=0x%08x phys=0x%08x", i, bitmap, phys);
            }
            if (bitmap > 0x1000) {
                const void *pixels = *(const void *const *)(bitmap + 8);
                if (rec_calls <= 5) {
                    logf_("  [Record #%u]: pixels=%p", i, pixels);
                }
                if (pixels) {
                    int sync_rec = (phys == 0x22bb2000u || phys == 0x22c48000u);
                    export_frame_data(pixels, 640u * 480u * 2u, phys, "RECORD_BITMAP", sync_rec);
                }
            }
        }
    }
    /* 确保即使在 install_g5_vdf_if_hooks 执行前进入也能拿到 libOb5.so 基址 */
    if (!g5_ob5_base && records) {
        Dl_info dli = {0};
        if (dladdr((const void *)records, &dli) && dli.dli_fbase) {
            g5_ob5_base = (uintptr_t)dli.dli_fbase;
        }
    }
    /*
     * 关键：0x122a4a 获取 0x3c874c 递归互斥锁后尾调 0x124bb4 (update_records),
     * 依赖远端 0x8004 回调触发 *(base+0x3c8fb8)(*(base+0x3c8fb0)) (0x122964) 来解锁 0x3c874c。
     * QEMU 中无远端核，且递归锁属主为当前线程，因此必须在当前线程同步完成回调并跳过 DSP IPC。
     */
    if (g5_ob5_base) {
        typedef void (*vdf_update_cb_fn)(void *);
        vdf_update_cb_fn cb = *(vdf_update_cb_fn *)(g5_ob5_base + 0x3c8fb8u);
        void *cb_arg = *(void **)(g5_ob5_base + 0x3c8fb0u);
        if (cb && cb_arg && records == (uintptr_t)cb_arg + 0xb0u) {
            if (++g_rec_cb_calls <= 15) {
                logf_("G5_RECORDS_CB #%u: 同步执行更新完成回调 %p(%p) 以释放 0x3c874c",
                      g_rec_cb_calls, (void *)cb, cb_arg);
            }
            cb(cb_arg);
        }
    }
    return 0;
}

static unsigned g_gemini_solid_calls = 0;
static unsigned g_gemini_rect_calls = 0;
static unsigned g_gemini_quad_calls = 0;
static unsigned g_gl_teximg_calls = 0;
static unsigned g_gl_texsub_calls = 0;
static unsigned g_g5_swap_calls = 0;

/* GL 纹理影子缓存：记录线性纹理像素供纯软件 GEMINI 光栅器直接采样 */
typedef struct {
    uint32_t tex_id;
    int      w;
    int      h;
    uint32_t fmt;
    uint32_t type;
    uint8_t *rgba; /* RGBA8888 线性缓冲 (w * h * 4) */
} GeminiTexSlot;

#define MAX_GEMINI_TEX 256
static GeminiTexSlot g_tex_slots[MAX_GEMINI_TEX];
static uint32_t      g_cur_gl_tex_id = 0;
static int           g_gl_hooks_done = 0;
static uintptr_t     g_libob5_base_cached = 0;

typedef void (*gl_bind_fn_t)(uint32_t target, uint32_t texture);
typedef void (*gl_teximg_fn_t)(uint32_t target, int32_t level, int32_t internalformat,
                               int32_t width, int32_t height, int32_t border,
                               uint32_t format, uint32_t type, const void *pixels);
typedef void (*gl_texsub_fn_t)(uint32_t target, int32_t level, int32_t xoffset, int32_t yoffset,
                               int32_t width, int32_t height, uint32_t format, uint32_t type,
                               const void *pixels);
typedef uintptr_t (*g5_swap_fn_t)(uintptr_t s);

static gl_bind_fn_t   g_orig_gl_bind = NULL;
static gl_teximg_fn_t g_orig_gl_teximg = NULL;
static gl_texsub_fn_t g_orig_gl_texsub = NULL;
static g5_swap_fn_t   g_orig_g5_swap = NULL;

static GeminiTexSlot *find_or_alloc_tex_slot(uint32_t tex_id, int create)
{
    if (tex_id == 0) return NULL;
    for (int i = 0; i < MAX_GEMINI_TEX; i++) {
        if (g_tex_slots[i].tex_id == tex_id) return &g_tex_slots[i];
    }
    if (!create) return NULL;
    for (int i = 0; i < MAX_GEMINI_TEX; i++) {
        if (g_tex_slots[i].tex_id == 0) {
            g_tex_slots[i].tex_id = tex_id;
            return &g_tex_slots[i];
        }
    }
    return NULL;
}

static inline void decode_gl_pixel(const uint8_t *src, uint32_t fmt, uint32_t type, uint8_t out[4])
{
    if (type == 0x8033u) { /* GL_UNSIGNED_SHORT_4_4_4_4 (RGBA4444) */
        uint16_t v = (uint16_t)(src[0] | ((uint16_t)src[1] << 8));
        out[0] = (uint8_t)(((v >> 12) & 0xFu) * 17u);
        out[1] = (uint8_t)(((v >> 8)  & 0xFu) * 17u);
        out[2] = (uint8_t)(((v >> 4)  & 0xFu) * 17u);
        out[3] = (uint8_t)((v         & 0xFu) * 17u);
    } else if (type == 0x8034u) { /* GL_UNSIGNED_SHORT_5_5_5_1 (RGBA5551) */
        uint16_t v = (uint16_t)(src[0] | ((uint16_t)src[1] << 8));
        out[0] = (uint8_t)((((v >> 11) & 0x1Fu) * 255u) / 31u);
        out[1] = (uint8_t)((((v >> 6)  & 0x1Fu) * 255u) / 31u);
        out[2] = (uint8_t)((((v >> 1)  & 0x1Fu) * 255u) / 31u);
        out[3] = (v & 1u) ? 255u : 0u;
    } else if (type == 0x8363u) { /* GL_UNSIGNED_SHORT_5_6_5 (RGB565) */
        uint16_t v = (uint16_t)(src[0] | ((uint16_t)src[1] << 8));
        out[0] = (uint8_t)((((v >> 11) & 0x1Fu) * 255u) / 31u);
        out[1] = (uint8_t)((((v >> 5)  & 0x3Fu) * 255u) / 63u);
        out[2] = (uint8_t)(((v         & 0x1Fu) * 255u) / 31u);
        out[3] = 255u;
    } else if (fmt == 0x1906u) { /* GL_ALPHA */
        out[0] = 255u;
        out[1] = 255u;
        out[2] = 255u;
        out[3] = src[0];
    } else if (fmt == 0x1907u) { /* GL_RGB */
        out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = 255u;
    } else if (fmt == 0x1909u) { /* GL_LUMINANCE */
        out[0] = src[0]; out[1] = src[0]; out[2] = src[0]; out[3] = 255u;
    } else if (fmt == 0x190Au) { /* GL_LUMINANCE_ALPHA */
        out[0] = src[0]; out[1] = src[0]; out[2] = src[0]; out[3] = src[1];
    } else { /* GL_RGBA / GL_UNSIGNED_BYTE */
        out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = src[3];
    }
}

static size_t gl_bpp(uint32_t fmt, uint32_t type)
{
    if (type == 0x8033u || type == 0x8034u || type == 0x8363u) return 2;
    if (fmt == 0x1906u || fmt == 0x1909u) return 1;
    if (fmt == 0x190Au) return 2;
    if (fmt == 0x1907u) return 3;
    return 4;
}

static void g5_hook_gl_bind_texture(uint32_t target, uint32_t texture)
{
    if (target == 0x0DE1u) g_cur_gl_tex_id = texture;
    if (g_orig_gl_bind) g_orig_gl_bind(target, texture);
}

static void g5_hook_gl_tex_image_2d(uint32_t target, int32_t level, int32_t internalformat,
                                    int32_t width, int32_t height, int32_t border,
                                    uint32_t format, uint32_t type, const void *pixels)
{
    if (++g_gl_teximg_calls <= 15) {
        logf_("G5_GL_TEXIMG [#%u]: tex=%u tgt=%#x lvl=%d ifmt=%#x wh=%dx%d fmt=%#x type=%#x pix=%p",
              g_gl_teximg_calls, g_cur_gl_tex_id, target, level, internalformat,
              width, height, format, type, pixels);
    }
    if (target == 0x0DE1u && level == 0 && width > 0 && height > 0 && width <= 4096 && height <= 4096) {
        GeminiTexSlot *slot = find_or_alloc_tex_slot(g_cur_gl_tex_id, 1);
        if (slot) {
            size_t need = (size_t)width * (size_t)height * 4u;
            if (!slot->rgba || slot->w != width || slot->h != height) {
                if (slot->rgba) munmap(slot->rgba, ((size_t)slot->w * (size_t)slot->h * 4u + 4095u) & ~4095u);
                slot->rgba = (uint8_t *)mmap(NULL, (need + 4095u) & ~4095u,
                                             PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (slot->rgba == MAP_FAILED) slot->rgba = NULL;
            }
            slot->w = width;
            slot->h = height;
            slot->fmt = format;
            slot->type = type;
            if (slot->rgba && pixels) {
                const uint8_t *src = (const uint8_t *)pixels;
                size_t bpp = gl_bpp(format, type);
                size_t total = (size_t)width * (size_t)height;
                for (size_t i = 0; i < total; i++) {
                    decode_gl_pixel(src + i * bpp, format, type, &slot->rgba[i * 4u]);
                }
            } else if (slot->rgba) {
                memset(slot->rgba, 0, need);
            }
        }
    }
    if (g_orig_gl_teximg) g_orig_gl_teximg(target, level, internalformat, width, height, border, format, type, pixels);
}

static void g5_hook_gl_tex_sub_image_2d(uint32_t target, int32_t level, int32_t xoffset, int32_t yoffset,
                                        int32_t width, int32_t height, uint32_t format, uint32_t type,
                                        const void *pixels)
{
    if (++g_gl_texsub_calls <= 15) {
        logf_("G5_GL_TEXSUB [#%u]: tex=%u tgt=%#x lvl=%d xy=%d,%d wh=%dx%d fmt=%#x type=%#x pix=%p",
              g_gl_texsub_calls, g_cur_gl_tex_id, target, level, xoffset, yoffset,
              width, height, format, type, pixels);
    }
    if (target == 0x0DE1u && level == 0 && pixels && width > 0 && height > 0) {
        GeminiTexSlot *slot = find_or_alloc_tex_slot(g_cur_gl_tex_id, 0);
        if (slot && slot->rgba) {
            const uint8_t *src = (const uint8_t *)pixels;
            size_t bpp = gl_bpp(format, type);
            for (int row = 0; row < height; row++) {
                int dy = yoffset + row;
                if (dy < 0 || dy >= slot->h) continue;
                for (int col = 0; col < width; col++) {
                    int dx = xoffset + col;
                    if (dx < 0 || dx >= slot->w) continue;
                    decode_gl_pixel(src + ((size_t)row * (size_t)width + (size_t)col) * bpp,
                                    format, type, &slot->rgba[((size_t)dy * (size_t)slot->w + (size_t)dx) * 4u]);
                }
            }
        }
    }
    if (g_orig_gl_texsub) g_orig_gl_texsub(target, level, xoffset, yoffset, width, height, format, type, pixels);
}

/* ---- GEMINI 纯软件 2D 光栅画布与状态管理 ---- */
#define GEMINI_MAX_W 800
#define GEMINI_MAX_H 600
#define G5_MAIN_PRESENT_SRC_PHYS 0x20589300u

static uint32_t g_gemini_fb[GEMINI_MAX_W * GEMINI_MAX_H];
static int g_gemini_fb_w = 640;
static int g_gemini_fb_h = 480;
static int g_gemini_fb_inited = 0;
static uintptr_t g_last_surface_ctx = 0;
static struct surface_mapping g_gemini_present_sm = {0};
static int g_gemini_present_sm_failed = 0;

static float g5_abs_f(float v) { return v < 0.0f ? -v : v; }

static int g5_floor_i(float v)
{
    int i = (int)v;
    return ((float)i > v) ? (i - 1) : i;
}

static int g5_ceil_i(float v)
{
    int i = (int)v;
    return ((float)i < v) ? (i + 1) : i;
}

static int g5_clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void g5_ensure_fb_init(uintptr_t s)
{
    if (!g_gemini_fb_inited) {
        size_t total = (size_t)GEMINI_MAX_W * (size_t)GEMINI_MAX_H;
        for (size_t i = 0; i < total; i++) {
            g_gemini_fb[i] = 0xff000000u; /* 默认不透明黑 */
        }
        g_gemini_fb_inited = 1;
    }
    if (s > 0x10000u) {
        g_last_surface_ctx = s;
        uint16_t sw = *(const uint16_t *)(s + 0x14);
        uint16_t sh = *(const uint16_t *)(s + 0x16);
        if (sw >= 16 && sw <= GEMINI_MAX_W && sh >= 16 && sh <= GEMINI_MAX_H) {
            g_gemini_fb_w = (int)sw;
            g_gemini_fb_h = (int)sh;
        }
    }
}

/* 保留上一帧完整 OSD 内容；局部脏矩形/全屏清理由 glClear / SurfaceContext::clear 按 Scissor 裁剪框精准执行 */
static void g5_prepare_fb_for_draw(uintptr_t s)
{
    g5_ensure_fb_init(s);
}

/* 对坐标点应用 GEMINI 4x4 列主序仿射/正交矩阵；自动适配屏幕像素或 NDC 坐标空间 */
static void g5_transform_pt(const float *m, int fb_w, int fb_h, float x, float y, float *ox, float *oy)
{
    if (!m) {
        *ox = x;
        *oy = y;
        return;
    }
    float tx = m[0] * x + m[4] * y + m[12];
    float ty = m[1] * x + m[5] * y + m[13];
    int is_ndc = (g5_abs_f(m[0]) < 0.05f && g5_abs_f(m[5]) < 0.05f &&
                  g5_abs_f(m[1]) < 0.05f && g5_abs_f(m[4]) < 0.05f &&
                  g5_abs_f(m[12]) <= 2.5f && g5_abs_f(m[13]) <= 2.5f);
    if (is_ndc) {
        *ox = (tx + 1.0f) * 0.5f * (float)fb_w;
        *oy = (m[5] <= 0.0f)
                  ? ((1.0f - ty) * 0.5f * (float)fb_h)
                  : ((ty + 1.0f) * 0.5f * (float)fb_h);
    } else {
        *ox = tx;
        *oy = ty;
    }
}

static inline void g5_blend_px(int x, int y, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa)
{
    if ((unsigned)x >= (unsigned)g_gemini_fb_w || (unsigned)y >= (unsigned)g_gemini_fb_h || sa == 0) {
        return;
    }
    uint32_t *dstp = &g_gemini_fb[y * g_gemini_fb_w + x];
    if (sa == 255) {
        *dstp = (uint32_t)sr | ((uint32_t)sg << 8) | ((uint32_t)sb << 16) | (0xffu << 24);
        return;
    }
    uint32_t d = *dstp;
    uint32_t dr = d & 0xffu;
    uint32_t dg = (d >> 8) & 0xffu;
    uint32_t db = (d >> 16) & 0xffu;
    uint32_t da = (d >> 24) & 0xffu;
    uint32_t inv_a = 255u - (uint32_t)sa;
    uint32_t or_ = ((uint32_t)sr * sa + dr * inv_a + 127u) / 255u;
    uint32_t og  = ((uint32_t)sg * sa + dg * inv_a + 127u) / 255u;
    uint32_t ob  = ((uint32_t)sb * sa + db * inv_a + 127u) / 255u;
    uint32_t oa  = (uint32_t)sa + (da * inv_a + 127u) / 255u;
    if (oa > 255u) oa = 255u;
    *dstp = (or_ & 0xffu) | ((og & 0xffu) << 8) | ((ob & 0xffu) << 16) | ((oa & 0xffu) << 24);
}

/* 获取 SurfaceContext 裁剪框 (转换为 top-down [cx0,cx1) x [cy0,cy1)) */
static void g5_get_scissor_clip(uintptr_t s, int *cx0, int *cy0, int *cx1, int *cy1)
{
    *cx0 = 0; *cy0 = 0; *cx1 = g_gemini_fb_w; *cy1 = g_gemini_fb_h;
    if (s > 0x10000u) {
        uint32_t sc_en = *(const uint32_t *)(s + 0x28u + 0x0cu);
        if (sc_en != 0) {
            const int16_t *sc = (const int16_t *)(s + 0x28u + 0x44u);
            int x0 = (int)sc[0];
            int y_gl = (int)sc[1];
            int w = (int)sc[2];
            int h = (int)sc[3];
            if (w > 0 && h > 0) {
                int y0 = g_gemini_fb_h - y_gl - h;
                *cx0 = g5_clamp_i(x0, 0, g_gemini_fb_w);
                *cy0 = g5_clamp_i(y0, 0, g_gemini_fb_h);
                *cx1 = g5_clamp_i(x0 + w, 0, g_gemini_fb_w);
                *cy1 = g5_clamp_i(y0 + h, 0, g_gemini_fb_h);
            }
        }
    }
}

/* 三角形光栅化（支持任意仿射变换后的纯色或纹理贴图 Quad 切分绘制，并尊重 Scissor 裁剪） */
static void g5_raster_tri(
    int clip_x0, int clip_y0, int clip_x1, int clip_y1,
    float x0, float y0, float u0, float v0,
    float x1, float y1, float u1, float v1,
    float x2, float y2, float u2, float v2,
    const uint8_t *tex_rgba, int tex_w, int tex_h, uint32_t tex_fmt,
    uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca)
{
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (g5_abs_f(area) < 1e-4f || clip_x0 >= clip_x1 || clip_y0 >= clip_y1) return;

    float minxf = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    float maxxf = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    float minyf = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    float maxyf = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);

    int minx = g5_clamp_i(g5_floor_i(minxf), clip_x0, clip_x1 - 1);
    int maxx = g5_clamp_i(g5_ceil_i(maxxf) - 1, clip_x0, clip_x1 - 1);
    int miny = g5_clamp_i(g5_floor_i(minyf), clip_y0, clip_y1 - 1);
    int maxy = g5_clamp_i(g5_ceil_i(maxyf) - 1, clip_y0, clip_y1 - 1);
    if (minx > maxx || miny > maxy) return;

    float inv_area = 1.0f / area;
    float sgn = area > 0.0f ? 1.0f : -1.0f;

    for (int py = miny; py <= maxy; py++) {
        float cy = (float)py + 0.5f;
        for (int px = minx; px <= maxx; px++) {
            float cx = (float)px + 0.5f;
            float w0 = ((x1 - cx) * (y2 - cy) - (y1 - cy) * (x2 - cx)) * sgn;
            float w1 = ((x2 - cx) * (y0 - cy) - (y2 - cy) * (x0 - cx)) * sgn;
            float w2 = ((x0 - cx) * (y1 - cy) - (y0 - cy) * (x1 - cx)) * sgn;
            if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;

            if (!tex_rgba) {
                g5_blend_px(px, py, cr, cg, cb, ca);
                continue;
            }
            float b0 = w0 * (inv_area * sgn);
            float b1 = w1 * (inv_area * sgn);
            float b2 = w2 * (inv_area * sgn);
            int tx = g5_clamp_i(g5_floor_i(b0 * u0 + b1 * u1 + b2 * u2), 0, tex_w - 1);
            int ty = g5_clamp_i(g5_floor_i(b0 * v0 + b1 * v1 + b2 * v2), 0, tex_h - 1);
            const uint8_t *sp = tex_rgba + ((size_t)ty * (size_t)tex_w + (size_t)tx) * 4u;
            uint8_t sr = sp[0], sg = sp[1], sb = sp[2], sa = sp[3];
            if (tex_fmt == 0x1906u) { /* GL_ALPHA 字模遮罩：颜色固定白，提取 Alpha 乘以调制色 */
                sr = 255; sg = 255; sb = 255;
            }
            uint8_t mr = (uint8_t)(((uint32_t)sr * cr + 127u) / 255u);
            uint8_t mg = (uint8_t)(((uint32_t)sg * cg + 127u) / 255u);
            uint8_t mb = (uint8_t)(((uint32_t)sb * cb + 127u) / 255u);
            uint8_t ma = (uint8_t)(((uint32_t)sa * ca + 127u) / 255u);
            g5_blend_px(px, py, mr, mg, mb, ma);
        }
    }
}

/* 高速光栅轴对齐或任意变换 Quad（支持纯色或纹理采样 + Scissor 裁剪） */
static void g5_draw_transformed_quad(
    int clip_x0, int clip_y0, int clip_x1, int clip_y1,
    const float *m,
    float x0, float y0, float u0, float v0,
    float x1, float y1, float u1, float v1,
    float x2, float y2, float u2, float v2,
    float x3, float y3, float u3, float v3,
    const uint8_t *tex_rgba, int tex_w, int tex_h, uint32_t tex_fmt,
    uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca)
{
    if (ca == 0 || clip_x0 >= clip_x1 || clip_y0 >= clip_y1) return;

    float qx0, qy0, qx1, qy1, qx2, qy2, qx3, qy3;
    g5_transform_pt(m, g_gemini_fb_w, g_gemini_fb_h, x0, y0, &qx0, &qy0);
    g5_transform_pt(m, g_gemini_fb_w, g_gemini_fb_h, x1, y1, &qx1, &qy1);
    g5_transform_pt(m, g_gemini_fb_w, g_gemini_fb_h, x2, y2, &qx2, &qy2);
    g5_transform_pt(m, g_gemini_fb_w, g_gemini_fb_h, x3, y3, &qx3, &qy3);

    int is_axis_aligned =
        g5_abs_f(qy0 - qy1) < 0.01f &&
        g5_abs_f(qx1 - qx2) < 0.01f &&
        g5_abs_f(qy2 - qy3) < 0.01f &&
        g5_abs_f(qx3 - qx0) < 0.01f &&
        g5_abs_f(qx1 - qx0) >= 0.5f &&
        g5_abs_f(qy3 - qy0) >= 0.5f;

    if (is_axis_aligned) {
        float minxf = qx0 < qx1 ? qx0 : qx1;
        float maxxf = qx0 > qx1 ? qx0 : qx1;
        float minyf = qy0 < qy3 ? qy0 : qy3;
        float maxyf = qy0 > qy3 ? qy0 : qy3;
        int minx = g5_clamp_i(g5_floor_i(minxf + 0.01f), clip_x0, clip_x1 - 1);
        int maxx = g5_clamp_i(g5_ceil_i(maxxf - 0.01f) - 1, clip_x0, clip_x1 - 1);
        int miny = g5_clamp_i(g5_floor_i(minyf + 0.01f), clip_y0, clip_y1 - 1);
        int maxy = g5_clamp_i(g5_ceil_i(maxyf - 0.01f) - 1, clip_y0, clip_y1 - 1);
        if (minx > maxx || miny > maxy) return;

        if (!tex_rgba) {
            if (ca == 255) {
                uint32_t packed = (uint32_t)cr | ((uint32_t)cg << 8) | ((uint32_t)cb << 16) | (0xffu << 24);
                for (int py = miny; py <= maxy; py++) {
                    uint32_t *row = &g_gemini_fb[py * g_gemini_fb_w];
                    for (int px = minx; px <= maxx; px++) {
                        row[px] = packed;
                    }
                }
            } else {
                for (int py = miny; py <= maxy; py++) {
                    for (int px = minx; px <= maxx; px++) {
                        g5_blend_px(px, py, cr, cg, cb, ca);
                    }
                }
            }
            return;
        }

        float inv_dx = 1.0f / (qx1 - qx0);
        float inv_dy = 1.0f / (qy3 - qy0);
        for (int py = miny; py <= maxy; py++) {
            float vnorm = ((float)py + 0.5f - qy0) * inv_dy;
            int ty = g5_clamp_i(g5_floor_i(v0 + vnorm * (v3 - v0)), 0, tex_h - 1);
            const uint8_t *tex_row = tex_rgba + (size_t)ty * (size_t)tex_w * 4u;
            for (int px = minx; px <= maxx; px++) {
                float unorm = ((float)px + 0.5f - qx0) * inv_dx;
                int tx = g5_clamp_i(g5_floor_i(u0 + unorm * (u1 - u0)), 0, tex_w - 1);
                const uint8_t *sp = tex_row + (size_t)tx * 4u;
                uint8_t sr = sp[0], sg = sp[1], sb = sp[2], sa = sp[3];
                if (tex_fmt == 0x1906u) {
                    sr = 255; sg = 255; sb = 255;
                }
                uint8_t mr = (uint8_t)(((uint32_t)sr * cr + 127u) / 255u);
                uint8_t mg = (uint8_t)(((uint32_t)sg * cg + 127u) / 255u);
                uint8_t mb = (uint8_t)(((uint32_t)sb * cb + 127u) / 255u);
                uint8_t ma = (uint8_t)(((uint32_t)sa * ca + 127u) / 255u);
                g5_blend_px(px, py, mr, mg, mb, ma);
            }
        }
        return;
    }

    /* 一般旋转/斜切 Quad：切分为两个三角形绘制 */
    g5_raster_tri(clip_x0, clip_y0, clip_x1, clip_y1,
                  qx0, qy0, u0, v0, qx1, qy1, u1, v1, qx2, qy2, u2, v2,
                  tex_rgba, tex_w, tex_h, tex_fmt, cr, cg, cb, ca);
    g5_raster_tri(clip_x0, clip_y0, clip_x1, clip_y1,
                  qx0, qy0, u0, v0, qx2, qy2, u2, v2, qx3, qy3, u3, v3,
                  tex_rgba, tex_w, tex_h, tex_fmt, cr, cg, cb, ca);
}

static inline uint32_t g5_morton_8x8(uint32_t lx, uint32_t ly)
{
    /* 标准 DMP/GEMINI 8x8 Z-order Morton：x 在 bit 0,2,4，y 在 bit 1,3,5 */
    return (lx & 1u)
         | ((ly & 1u) << 1)
         | ((lx & 2u) << 1)
         | ((ly & 2u) << 2)
         | ((lx & 4u) << 2)
         | ((ly & 4u) << 3);
}

static void g5_pack_fb_rgba4444_morton(uint16_t *dst16, int w, int h, uint32_t *out_nonzero, uint32_t *out_nonblack)
{
    uint32_t nz = 0, nb = 0;
    int tiles_x = w / 8;
    int tiles_y = h / 8;
    for (int ty = 0; ty < tiles_y; ty++) {
        for (int tx = 0; tx < tiles_x; tx++) {
            size_t tile_base = (size_t)(ty * tiles_x + tx) * 64u;
            for (int ly = 0; ly < 8; ly++) {
                /* OpenGL ES surface 原点在左下角，g5_present_unpack 按底朝上解包，因此需 Y 轴翻转对齐顶朝下屏幕 */
                int src_y = (h - 1) - (ty * 8 + ly);
                const uint32_t *src_row = &g_gemini_fb[src_y * w + (tx * 8)];
                for (int lx = 0; lx < 8; lx++) {
                    uint32_t p = src_row[lx];
                    uint32_t r4 = (p >> 4) & 0xfu;
                    uint32_t g4 = (p >> 12) & 0xfu;
                    uint32_t b4 = (p >> 20) & 0xfu;
                    uint32_t a4 = (p >> 28) & 0xfu;
                    uint16_t p16 = (uint16_t)((r4 << 12) | (g4 << 8) | (b4 << 4) | a4);
                    dst16[tile_base + g5_morton_8x8((uint32_t)lx, (uint32_t)ly)] = p16;
                    if (p16 != 0) nz++;
                    if ((p16 & 0xfff0u) != 0) nb++;
                }
            }
        }
    }
    if (out_nonzero) *out_nonzero = nz;
    if (out_nonblack) *out_nonblack = nb;
}

static void g5_log_proc_maps_interesting(void)
{
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return;
    char line[256];
    int printed = 0;
    while (fgets(line, sizeof(line), fp) && printed < 25) {
        if (strstr(line, "/dev/") || strstr(line, "[heap]") ||
            strstr(line, "1d") || strstr(line, "1c") ||
            strstr(line, "20") || strstr(line, "22") || strstr(line, "00000 rw")) {
            size_t len = 0;
            while (line[len] && line[len] != '\n') len++;
            line[len] = '\0';
            logf_("  MAP: %s", line);
            printed++;
        }
    }
    fclose(fp);
}

/* 解析输入地址：若在当前进程虚拟空间内有效则直接访问，否则按物理地址映射 /dev/mem */
static unsigned char *g5_resolve_buf(uint32_t addr, size_t span, struct surface_mapping *sm, int *out_mapped)
{
    *out_mapped = 0;
    if (addr > 0x10000u && get_phys_addr((void *)(uintptr_t)addr) != 0) {
        return (unsigned char *)(uintptr_t)addr;
    }
    if (map_surface(addr, span, sm) == 0) {
        *out_mapped = 1;
        return sm->pixels;
    }
    return NULL;
}

static void g5_unresolve_buf(struct surface_mapping *sm, int mapped)
{
    if (mapped && sm->base && sm->base != MAP_FAILED) {
        munmap(sm->base, sm->length);
    }
}

static inline size_t g5_surf_px_off(int x, int y, int w, int is_tile, unsigned bpp)
{
    if (is_tile) {
        size_t tx = (size_t)(x >> 3);
        size_t ty = (size_t)(y >> 3);
        size_t tiles_x = (size_t)(w >> 3);
        size_t m = (size_t)g5_morton_8x8((uint32_t)(x & 7), (uint32_t)(y & 7));
        return ((ty * tiles_x + tx) * 64u + m) * (size_t)bpp;
    }
    return ((size_t)y * (size_t)w + (size_t)x) * (size_t)bpp;
}

static inline void g5_dmp_write_px(unsigned char *p, unsigned fmt, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if (fmt == 0u) {
        uint16_t v = (uint16_t)(((uint32_t)(r >> 4) << 12) | ((uint32_t)(g >> 4) << 8) |
                                ((uint32_t)(b >> 4) << 4) | (uint32_t)(a >> 4));
        p[0] = (uint8_t)(v & 0xffu);
        p[1] = (uint8_t)(v >> 8);
    } else if (fmt == 3u) {
        p[0] = a;
    } else if (fmt == 1u) {
        p[0] = a; p[1] = b; p[2] = g; p[3] = r;
    } else {
        p[0] = r; p[1] = g; p[2] = b; p[3] = a;
    }
}

static unsigned g_sw_dmp_fill_calls = 0;
static unsigned g_sw_dmp_blit_calls = 0;
static int g_sw_dmp_installed = 0;

/* 接管 libOb5 dmp_fill (0x182410)，支持 VA/PA 自动识别与 8x8 tile/linear 填充 */
static uintptr_t g5_sw_dmp_fill(uintptr_t req, uintptr_t mode, uintptr_t params, uintptr_t unused)
{
    (void)unused;
    if (mode > 2u || params <= 0x10000u) return (uintptr_t)-5;
    const unsigned char *p = (const unsigned char *)params;
    uint32_t dst_addr = ui_u32(p + 0x00);
    uint16_t dst_w = ui_u16(p + 0x04);
    uint16_t dst_h = ui_u16(p + 0x06);
    int16_t dx = ui_s16(p + 0x08);
    int16_t dy = ui_s16(p + 0x0a);
    int16_t dw = ui_s16(p + 0x0c);
    int16_t dh = ui_s16(p + 0x0e);
    uint32_t fmt = ui_u32(p + 0x10);
    uint32_t tile = ui_u32(p + 0x14);
    uint8_t r = p[0x1c], g = p[0x1d], b = p[0x1e], a = p[0x1f];
    unsigned bpp = ui_bpp(fmt);

    if (++g_sw_dmp_fill_calls <= 8) {
        logf_("SW_DMP_FILL [#%u]: req=%p mode=%u dst=%08x(%ux%u) rect=(%d,%d,%d,%d) fmt=%u tile=%u rgba=(%u,%u,%u,%u) pm=%08x",
              g_sw_dmp_fill_calls, (void *)req, (unsigned)mode, dst_addr, dst_w, dst_h,
              dx, dy, dw, dh, fmt, tile, r, g, b, a,
              dst_addr > 0x10000u ? (unsigned)get_phys_addr((void *)(uintptr_t)dst_addr) : 0u);
    }

    if (!dst_addr || !dst_w || !dst_h || dw <= 0 || dh <= 0 || bpp == 0) return 0;

    size_t span = (size_t)dst_w * (size_t)dst_h * (size_t)bpp;
    struct surface_mapping sm = {0};
    int mapped = 0;
    unsigned char *dst_buf = g5_resolve_buf(dst_addr, span, &sm, &mapped);
    if (!dst_buf) return (uintptr_t)-5;

    int x0 = g5_clamp_i(dx, 0, (int)dst_w);
    int y0 = g5_clamp_i(dy, 0, (int)dst_h);
    int x1 = g5_clamp_i(dx + dw, 0, (int)dst_w);
    int y1 = g5_clamp_i(dy + dh, 0, (int)dst_h);
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            size_t off = g5_surf_px_off(x, y, (int)dst_w, (int)tile, bpp);
            g5_dmp_write_px(dst_buf + off, fmt, r, g, b, a);
        }
    }
    g5_unresolve_buf(&sm, mapped);
    return 0;
}

/* 接管 libOb5 dmp_blit (0x1824a0)，支持 VA/PA 自动识别、缩放与 SrcOver 合成 */
static uintptr_t g5_sw_dmp_blit(uintptr_t req, uintptr_t mode, uintptr_t params, uintptr_t unused)
{
    (void)unused;
    if (mode > 2u || params <= 0x10000u) return (uintptr_t)-5;
    const unsigned char *p = (const unsigned char *)params;
    uint32_t src_addr = ui_u32(p + 0x00);
    uint16_t src_w = ui_u16(p + 0x04), src_h = ui_u16(p + 0x06);
    int16_t sx = ui_s16(p + 0x08), sy = ui_s16(p + 0x0a);
    int16_t sw = ui_s16(p + 0x0c), sh = ui_s16(p + 0x0e);
    uint32_t sfmt = ui_u32(p + 0x10), stile = ui_u32(p + 0x14);

    uint32_t dst_addr = ui_u32(p + 0x18);
    uint16_t dst_w = ui_u16(p + 0x1c), dst_h = ui_u16(p + 0x1e);
    int16_t dx = ui_s16(p + 0x20), dy = ui_s16(p + 0x22);
    int16_t cw = ui_s16(p + 0x24), ch = ui_s16(p + 0x26);
    int16_t dw = ui_s16(p + 0x2c), dh = ui_s16(p + 0x2e);
    uint32_t dfmt = ui_u32(p + 0x30), dtile = ui_u32(p + 0x34);
    uint32_t flags = ui_u32(p + 0x90);

    if (++g_sw_dmp_blit_calls <= 12) {
        logf_("SW_DMP_BLIT [#%u]: req=%p s=%08x(%ux%u %d,%d %dx%d fmt=%u tile=%u pm=%08x) -> d=%08x(%ux%u %d,%d %dx%d clip=%dx%d fmt=%u tile=%u pm=%08x) fl=%#x c=(%u,%u,%u,%u)",
              g_sw_dmp_blit_calls, (void *)req,
              src_addr, src_w, src_h, sx, sy, sw, sh, sfmt, stile,
              src_addr > 0x10000u ? (unsigned)get_phys_addr((void *)(uintptr_t)src_addr) : 0u,
              dst_addr, dst_w, dst_h, dx, dy, dw, dh, cw, ch, dfmt, dtile,
              dst_addr > 0x10000u ? (unsigned)get_phys_addr((void *)(uintptr_t)dst_addr) : 0u,
              flags, p[0x3c], p[0x3d], p[0x3e], p[0x3f]);
    }

    unsigned sbpp = ui_bpp(sfmt);
    unsigned dbpp = ui_bpp(dfmt);
    if (!src_addr || !dst_addr || !src_w || !src_h || !dst_w || !dst_h ||
        sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || sbpp == 0 || dbpp == 0) {
        return 0;
    }

    struct surface_mapping sm_s = {0}, sm_d = {0};
    int map_s = 0, map_d = 0;
    unsigned char *sbuf = g5_resolve_buf(src_addr, (size_t)src_w * (size_t)src_h * sbpp, &sm_s, &map_s);
    unsigned char *dbuf = g5_resolve_buf(dst_addr, (size_t)dst_w * (size_t)dst_h * dbpp, &sm_d, &map_d);
    if (!sbuf || !dbuf) {
        g5_unresolve_buf(&sm_s, map_s);
        g5_unresolve_buf(&sm_d, map_d);
        return (uintptr_t)-5;
    }

    uint32_t cr = 255u, cg = 255u, cb = 255u, ca = 255u;
    if ((flags & 0x2u) != 0u && p[0x3f] != 0u) {
        cr = p[0x3c]; cg = p[0x3d]; cb = p[0x3e]; ca = p[0x3f];
    }
    int eff_cw = (cw > 0 && cw < (int)dw) ? (int)cw : (int)dw;
    int eff_ch = (ch > 0 && ch < (int)dh) ? (int)ch : (int)dh;
    int min_x = g5_clamp_i(dx, 0, (int)dst_w);
    int min_y = g5_clamp_i(dy, 0, (int)dst_h);
    int max_x = g5_clamp_i(dx + eff_cw, 0, (int)dst_w);
    int max_y = g5_clamp_i(dy + eff_ch, 0, (int)dst_h);

    for (int py = min_y; py < max_y; py++) {
        int u_y = sy + ((py - dy) * (int)sh) / (int)dh;
        if (u_y < 0 || u_y >= (int)src_h) continue;
        for (int px = min_x; px < max_x; px++) {
            int u_x = sx + ((px - dx) * (int)sw) / (int)dw;
            if (u_x < 0 || u_x >= (int)src_w) continue;
            size_t soff = g5_surf_px_off(u_x, u_y, (int)src_w, (int)stile, sbpp);
            unsigned sc[4] = {0, 0, 0, 0};
            ui_pixel_get(sbuf + soff, sfmt, sc);
            uint32_t sr = (sc[0] * cr + 127u) / 255u;
            uint32_t sg = (sc[1] * cg + 127u) / 255u;
            uint32_t sb_ = (sc[2] * cb + 127u) / 255u;
            uint32_t sa = (sc[3] * ca + 127u) / 255u;

            size_t doff = g5_surf_px_off(px, py, (int)dst_w, (int)dtile, dbpp);
            if ((flags & 1u) == 0u) {
                g5_dmp_write_px(dbuf + doff, dfmt, (uint8_t)sr, (uint8_t)sg, (uint8_t)sb_, (uint8_t)sa);
            } else {
                if (sa == 0) continue;
                if (sa >= 255u) {
                    g5_dmp_write_px(dbuf + doff, dfmt, (uint8_t)sr, (uint8_t)sg, (uint8_t)sb_, (uint8_t)sa);
                } else {
                    unsigned dc[4] = {0, 0, 0, 0};
                    ui_pixel_get(dbuf + doff, dfmt, dc);
                    uint32_t inv_a = 255u - sa;
                    uint32_t or_ = (sr * sa + dc[0] * inv_a + 127u) / 255u;
                    uint32_t og  = (sg * sa + dc[1] * inv_a + 127u) / 255u;
                    uint32_t ob  = (sb_ * sa + dc[2] * inv_a + 127u) / 255u;
                    uint32_t oa  = sa + (dc[3] * inv_a + 127u) / 255u;
                    if (oa > 255u) oa = 255u;
                    g5_dmp_write_px(dbuf + doff, dfmt, (uint8_t)or_, (uint8_t)og, (uint8_t)ob, (uint8_t)oa);
                }
            }
        }
    }
    g5_unresolve_buf(&sm_s, map_s);
    g5_unresolve_buf(&sm_d, map_d);
    return 0;
}

typedef uintptr_t (*g5_tex2_upload_fn_t)(uintptr_t t, uintptr_t a1);
static g5_tex2_upload_fn_t g_orig_tex2_upload = NULL;
static uint8_t g_tex_unswizzled[512];
static uint8_t g_tex_swizzled_flag[512];
static unsigned g_tex2_up_calls = 0;
static uint8_t *g_unswizzle_tmp = NULL;
static size_t g_unswizzle_tmp_cap = 0;

static uintptr_t g5_hook_tex2_upload(uintptr_t t, uintptr_t a1)
{
    uintptr_t ret = g_orig_tex2_upload ? g_orig_tex2_upload(t, a1) : 0;
    if (t > 0x10000u) {
        uint32_t gl_id = *(const uint32_t *)(t + 0x20u);
        uint8_t fl44 = *(const uint8_t *)(t + 0x44u);
        if (gl_id < 512u) {
            g_tex_swizzled_flag[gl_id] = (fl44 & 1u) ? 1u : 0u;
            g_tex_unswizzled[gl_id] = 0u;
        }
        if (++g_tex2_up_calls <= 35) {
            logf_("TEX2_UP [#%u]: t=%p gl_id=%u wh=%ux%u fl44=%#x",
                  g_tex2_up_calls, (void *)t, gl_id,
                  *(const uint16_t *)(t + 0x14u), *(const uint16_t *)(t + 0x16u), fl44);
        }
    }
    return ret;
}

/* 将 8x8 Morton 排列的纹理槽位就地转为线性 RGBA8888（每个 gl_id 上传周期仅转换一次） */
static void g5_unswizzle_slot_once(GeminiTexSlot *slot, uint32_t gl_id, int is_tiled)
{
    if (!slot || !slot->rgba || !is_tiled || gl_id >= 512u || g_tex_unswizzled[gl_id]) return;
    int w = slot->w, h = slot->h;
    if (w < 8 || h < 8 || (w & 7) != 0 || (h & 7) != 0) {
        g_tex_unswizzled[gl_id] = 1u;
        return;
    }
    size_t need = (size_t)w * (size_t)h * 4u;
    if (need > g_unswizzle_tmp_cap) {
        if (g_unswizzle_tmp) {
            munmap(g_unswizzle_tmp, g_unswizzle_tmp_cap);
            g_unswizzle_tmp = NULL;
            g_unswizzle_tmp_cap = 0;
        }
        size_t alloc_sz = (need + 4095u) & ~(size_t)4095u;
        void *p = mmap(NULL, alloc_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return;
        g_unswizzle_tmp = (uint8_t *)p;
        g_unswizzle_tmp_cap = alloc_sz;
    }
    const uint32_t *src32 = (const uint32_t *)(const void *)slot->rgba;
    int tiles_x = w / 8, tiles_y = h / 8;
    for (int ty = 0; ty < tiles_y; ty++) {
        for (int tx = 0; tx < tiles_x; tx++) {
            size_t tile_base = (size_t)(ty * tiles_x + tx) * 64u;
            for (int ly = 0; ly < 8; ly++) {
                uint32_t *dst_row = (uint32_t *)(void *)(g_unswizzle_tmp + ((size_t)(ty * 8 + ly) * (size_t)w + (size_t)(tx * 8)) * 4u);
                for (int lx = 0; lx < 8; lx++) {
                    dst_row[lx] = src32[tile_base + g5_morton_8x8((uint32_t)lx, (uint32_t)ly)];
                }
            }
        }
    }
    memcpy(slot->rgba, g_unswizzle_tmp, need);
    g_tex_unswizzled[gl_id] = 1u;
}

static void *make_thumb_trampoline_8(uintptr_t va, void *hook_fn, const char *name);

static void g5_install_sw_dmp_once(void)
{
    if (g_sw_dmp_installed || !g_libob5_base_cached) return;
    g_sw_dmp_installed = 1;
    patch_thumb_jump((void *)(g_libob5_base_cached + 0x182410u), (void *)g5_sw_dmp_fill, "libOb5:sw_dmp_fill");
    patch_thumb_jump((void *)(g_libob5_base_cached + 0x1824a0u), (void *)g5_sw_dmp_blit, "libOb5:sw_dmp_blit");
    g_orig_tex2_upload = (g5_tex2_upload_fn_t)make_thumb_trampoline_8(g_libob5_base_cached + 0x19e098u, (void *)g5_hook_tex2_upload, "Texture2:upload");
}

static void g5_log_fb_ascii_slice(const char *tag, int x0, int y0, int w, int h)
{
    char line[96];
    if (w > 80) w = 80;
    logf_("=== FB_ASCII %s (%d,%d %dx%d) ===", tag, x0, y0, w, h);
    for (int y = y0; y < y0 + h && y < g_gemini_fb_h; y++) {
        int has_ink = 0;
        for (int x = 0; x < w && (x0 + x) < g_gemini_fb_w; x++) {
            uint32_t p = g_gemini_fb[y * g_gemini_fb_w + (x0 + x)];
            int r = (int)(p & 0xffu);
            int g = (int)((p >> 8) & 0xffu);
            int b = (int)((p >> 16) & 0xffu);
            int ink = ((r + g + b) < 500) || (r > b + 40);
            line[x] = ink ? '#' : '.';
            if (ink) has_ink = 1;
        }
        line[w] = '\0';
        if (has_ink) {
            logf_("y=%3d: %s", y, line);
        }
    }
}

static void g5_log_matrix_brief(const char *tag, uint32_t idx, uintptr_t s, const float *m)
{
    if (m && (uintptr_t)m > 0x10000u) {
        logf_("  %s [#%u] m*1000=(%d,%d,%d,%d | tx=%d,ty=%d)",
              tag, idx,
              (int)(m[0] * 1000.0f), (int)(m[1] * 1000.0f),
              (int)(m[4] * 1000.0f), (int)(m[5] * 1000.0f),
              (int)(m[12] * 1000.0f), (int)(m[13] * 1000.0f));
    } else {
        logf_("  %s [#%u] m=NULL", tag, idx);
    }
    if (s > 0x10000u && idx <= 60) {
        const int16_t *vp = (const int16_t *)(s + 0xc0);
        uint32_t sc_en = *(const uint32_t *)(s + 0x28u + 0x0cu);
        const int16_t *sc_r = (const int16_t *)(s + 0x28u + 0x44u);
        logf_("  %s [#%u] s_wh=%ux%u vp=(%d,%d,%d,%d) scissor(en=%u rect=%d,%d,%d,%d)",
              tag, idx, *(const uint16_t *)(s + 0x14), *(const uint16_t *)(s + 0x16),
              vp[0], vp[1], vp[2], vp[3],
              sc_en, sc_r[0], sc_r[1], sc_r[2], sc_r[3]);
    }
}

static uintptr_t g5_hook_swap_buffers(uintptr_t s)
{
    g5_ensure_fb_init(s);
    g_g5_swap_calls++;

    uintptr_t esurf = (s > 0x10000u) ? *(const uintptr_t *)(s + 0x184) : 0;
    uintptr_t win = (s > 0x10000u) ? *(const uintptr_t *)(s + 0x17c) : 0;
    uintptr_t dbuf78 = (esurf > 0x10000u) ? *(const uintptr_t *)(esurf + 0x78) : 0;
    uintptr_t dbuf78_v = 0;
    uint32_t dbuf78_p = 0, dbuf78_sz = 0;
    if (dbuf78 > 0x10000u) {
        const uint32_t *dw = (const uint32_t *)dbuf78;
        dbuf78_v = (uintptr_t)dw[0];
        dbuf78_p = dw[1];
        dbuf78_sz = dw[3];
    }

    if (g_g5_swap_calls <= 5) {
        logf_("G5_SWAP [#%u]: s=%p wh=%dx%d esurf=%p dbuf78=%p(v=%p p=%08x sz=%#x)",
              g_g5_swap_calls, (void *)s, g_gemini_fb_w, g_gemini_fb_h,
              (void *)esurf, (void *)dbuf78, (void *)dbuf78_v, dbuf78_p, dbuf78_sz);
        if (dbuf78_v > 0x10000u) {
            logf_("  SWAP dbuf78 pm(v)=%08x", (unsigned)get_phys_addr((void *)dbuf78_v));
        }
        if (win > 0x10000u) {
            const uint32_t *ww = (const uint32_t *)win;
            uintptr_t slots = ww[0xb0 / 4];
            uint32_t idx = ww[0xbc / 4];
            logf_("  SWAP win=%p win+b0(slots)=%p win+bc(idx)=%u",
                  (void *)win, (void *)slots, idx);
            if (slots > 0x10000u && idx < 16u) {
                const uint32_t *sl = (const uint32_t *)slots;
                logf_("  SWAP slots[0..1]=(%08x,%08x) (%08x,%08x)", sl[0], sl[1], sl[2], sl[3]);
                uintptr_t bobj = sl[idx * 2u];
                if (bobj > 0x10000u) {
                    const uint32_t *bw = (const uint32_t *)bobj;
                    logf_("  SWAP bobj[0..7]=%08x %08x %08x %08x %08x %08x %08x %08x",
                          bw[0], bw[1], bw[2], bw[3], bw[4], bw[5], bw[6], bw[7]);
                }
            }
        }
    }

    if (g_g5_swap_calls == 1) {
        g5_log_proc_maps_interesting();
        g5_log_fb_ascii_slice("SWAP1_ROW1_ENGLISH", 267, 72, 80, 42);
    } else if (g_g5_swap_calls == 3) {
        g5_log_fb_ascii_slice("SWAP3_LANG1", 18, 76, 80, 36);
    } else if (g_g5_swap_calls == 4) {
        g5_log_fb_ascii_slice("SWAP4_ORANGE", 154, 300, 80, 38);
        g5_log_fb_ascii_slice("SWAP4_BOTRIGHT", 552, 426, 80, 54);
    }

    size_t need_bytes = (size_t)g_gemini_fb_w * (size_t)g_gemini_fb_h * 2u;
    uint32_t nz = 0, nb = 0;

    /* 优先在 g_orig_g5_swap 之前打包写入物理显示源缓冲 (8x8 Morton)，避免 1 帧滞后 */
    uint32_t target_phys = G5_MAIN_PRESENT_SRC_PHYS;
    if (dbuf78_v >= 0x20500000u && dbuf78_v < 0x28000000u) {
        target_phys = (uint32_t)dbuf78_v;
    }

    if (dbuf78_v > 0x10000u && dbuf78_sz >= need_bytes &&
        g5_va_range_rw_ok((uintptr_t)dbuf78_v, need_bytes, (uintptr_t)dbuf78_p)) {
        g5_pack_fb_rgba4444_morton((uint16_t *)dbuf78_v, g_gemini_fb_w, g_gemini_fb_h, &nz, &nb);
    }

    if (!g_gemini_present_sm.pixels && !g_gemini_present_sm_failed) {
        if (map_surface(G5_MAIN_PRESENT_SRC_PHYS, (size_t)640u * 480u * 2u, &g_gemini_present_sm) != 0) {
            g_gemini_present_sm_failed = 1;
            logf_("G5_SWAP [!] map_surface(%08x) failed", G5_MAIN_PRESENT_SRC_PHYS);
        } else {
            logf_("G5_SWAP [+] mapped present src %08x -> %p",
                  G5_MAIN_PRESENT_SRC_PHYS, (void *)g_gemini_present_sm.pixels);
        }
    }
    if (target_phys == G5_MAIN_PRESENT_SRC_PHYS) {
        if (g_gemini_present_sm.pixels && need_bytes <= (size_t)640u * 480u * 2u) {
            g5_pack_fb_rgba4444_morton((uint16_t *)(void *)g_gemini_present_sm.pixels, g_gemini_fb_w, g_gemini_fb_h, &nz, &nb);
        }
    } else {
        struct surface_mapping alt_sm = {0};
        if (map_surface(target_phys, need_bytes, &alt_sm) == 0) {
            g5_pack_fb_rgba4444_morton((uint16_t *)(void *)alt_sm.pixels, g_gemini_fb_w, g_gemini_fb_h, &nz, &nb);
            if (alt_sm.base && alt_sm.base != MAP_FAILED) {
                munmap(alt_sm.base, alt_sm.length);
            }
        }
    }

    uintptr_t ret = g_orig_g5_swap ? g_orig_g5_swap(s) : 0;

    static int s_ui_ready_emitted = 0;
    if (!s_ui_ready_emitted && nb > 0u && __atomic_load_n(&g_ui_ready_pcm_ok, __ATOMIC_ACQUIRE) != 0u) {
        s_ui_ready_emitted = 1;
        logf_("ASTRA_UI_READY fb=%u nb=%u scr=0x%x",
              g_fb_sync_seq, nb, __atomic_load_n(&g_ui_ready_scr_hint, __ATOMIC_ACQUIRE));
    }

    if (g_g5_swap_calls <= 15 || (g_g5_swap_calls % 20u) == 0u) {
        logf_("G5_SWAP_OUT [#%u]: target_phys=%08x %dx%d nonzero=%u nonblack=%u (rect=%u solid=%u quad=%u)",
              g_g5_swap_calls, target_phys, g_gemini_fb_w, g_gemini_fb_h, nz, nb,
              g_gemini_rect_calls, g_gemini_solid_calls, g_gemini_quad_calls);
    }
    return ret;
}

typedef void (*surface_clear_fn_t)(uintptr_t s, const uint8_t *rgba);
typedef void (*gl_clear_fn_t)(uint32_t mask);

static surface_clear_fn_t g_orig_surface_clear = NULL;
static gl_clear_fn_t      g_orig_gl_clear = NULL;
static int                g_in_surface_clear = 0;
static unsigned           g_surface_clear_calls = 0;
static unsigned           g_gl_clear_calls = 0;

static void g5_clear_fb_rect(uintptr_t s, uint32_t rgba32)
{
    g5_ensure_fb_init(s);
    int cx0 = 0, cy0 = 0, cx1 = g_gemini_fb_w, cy1 = g_gemini_fb_h;
    if (s > 0x10000u) {
        g5_get_scissor_clip(s, &cx0, &cy0, &cx1, &cy1);
    }
    if (cx0 >= cx1 || cy0 >= cy1) return;
    for (int py = cy0; py < cy1; py++) {
        uint32_t *row = &g_gemini_fb[py * g_gemini_fb_w];
        for (int px = cx0; px < cx1; px++) {
            row[px] = rgba32;
        }
    }
}

static void g5_hook_surface_clear(uintptr_t s, const uint8_t *rgba)
{
    g5_ensure_fb_init(s);
    g_surface_clear_calls++;
    if ((uintptr_t)rgba > 0x10000u) {
        uint8_t r = rgba[0], g = rgba[1], b = rgba[2], a = rgba[3];
        /* 透明背景层清屏时在无视频流背景下映射为不透明黑 0xff000000u，防止局部更新误抹除其余 OSD */
        uint32_t px = (a == 0u)
            ? 0xff000000u
            : ((uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24));
        if (g_surface_clear_calls <= 15) {
            int cx0 = 0, cy0 = 0, cx1 = g_gemini_fb_w, cy1 = g_gemini_fb_h;
            if (s > 0x10000u) g5_get_scissor_clip(s, &cx0, &cy0, &cx1, &cy1);
            logf_("G5_SURF_CLEAR [#%u]: s=%p rgba=(%u,%u,%u,%u) clip=(%d,%d,%d,%d)",
                  g_surface_clear_calls, (void *)s, r, g, b, a, cx0, cy0, cx1, cy1);
        }
        g5_clear_fb_rect(s, px);
    }
    if (g_orig_surface_clear) {
        g_in_surface_clear++;
        g_orig_surface_clear(s, rgba);
        g_in_surface_clear--;
    }
}

static void g5_hook_gl_clear(uint32_t mask)
{
    if (!g_in_surface_clear && (mask & 0x4000u) != 0u) {
        g_gl_clear_calls++;
        uintptr_t s = g_last_surface_ctx;
        if (g_gl_clear_calls <= 15) {
            int cx0 = 0, cy0 = 0, cx1 = g_gemini_fb_w, cy1 = g_gemini_fb_h;
            if (s > 0x10000u) g5_get_scissor_clip(s, &cx0, &cy0, &cx1, &cy1);
            logf_("G5_GL_CLEAR [#%u]: mask=0x%x s=%p clip=(%d,%d,%d,%d)",
                  g_gl_clear_calls, mask, (void *)s, cx0, cy0, cx1, cy1);
        }
        g5_clear_fb_rect(s, 0xff000000u);
    }
    if (g_orig_gl_clear) {
        g_orig_gl_clear(mask);
    }
}

static void ensure_gl_shadow_hooks(uintptr_t s)
{
    if (g_gl_hooks_done || s <= 0x10000u) return;
    g_gl_hooks_done = 1;
    Dl_info dli = {0};
    uintptr_t vt = *(const uintptr_t *)s;
    if (!dladdr((void *)vt, &dli) || !dli.dli_fbase) {
        logf_("HOOK_GL: dladdr 解析 libOb5 基址失败 (vt=%p)", (void *)vt);
        return;
    }
    g_libob5_base_cached = (uintptr_t)dli.dli_fbase;
    logf_("HOOK_GL: 解析 libOb5 基址 = %p，安装 GL 纹理/Clear/Swap 影子钩子...", (void *)g_libob5_base_cached);
    g_orig_gl_bind       = (gl_bind_fn_t)make_thumb_trampoline_8(g_libob5_base_cached + 0x16d9a0u, (void *)g5_hook_gl_bind_texture, "glBindTexture");
    g_orig_gl_teximg     = (gl_teximg_fn_t)make_thumb_trampoline_8(g_libob5_base_cached + 0x168780u, (void *)g5_hook_gl_tex_image_2d, "glTexImage2D");
    g_orig_gl_texsub     = (gl_texsub_fn_t)make_thumb_trampoline_8(g_libob5_base_cached + 0x1682f0u, (void *)g5_hook_gl_tex_sub_image_2d, "glTexSubImage2D");
    g_orig_gl_clear      = (gl_clear_fn_t)make_thumb_trampoline_8(g_libob5_base_cached + 0x16d400u, (void *)g5_hook_gl_clear, "glClear");
    g_orig_surface_clear = (surface_clear_fn_t)make_thumb_trampoline_8(g_libob5_base_cached + 0x19ecf8u, (void *)g5_hook_surface_clear, "s->vt[+0x10]");
    g_orig_g5_swap       = (g5_swap_fn_t)make_thumb_trampoline_8(g_libob5_base_cached + 0x196504u, (void *)g5_hook_swap_buffers, "s->vt[+0x18]");
}

static uintptr_t g5_hook_gemini_solid(uintptr_t r, uintptr_t s, uintptr_t m, uintptr_t c, uintptr_t dst)
{
    (void)r;
    ensure_gl_shadow_hooks(s);
    g5_install_sw_dmp_once();
    g5_prepare_fb_for_draw(s);
    g_gemini_solid_calls++;

    int16_t dx = dst > 0x10000u ? *(const int16_t *)dst : 0;
    int16_t dy = dst > 0x10000u ? *(const int16_t *)(dst + 2) : 0;
    int16_t dw = dst > 0x10000u ? *(const int16_t *)(dst + 4) : (int16_t)g_gemini_fb_w;
    int16_t dh = dst > 0x10000u ? *(const int16_t *)(dst + 6) : (int16_t)g_gemini_fb_h;
    const uint8_t *rgba = c > 0x10000u ? (const uint8_t *)c : NULL;
    uint8_t cr = rgba ? rgba[0] : 255;
    uint8_t cg = rgba ? rgba[1] : 255;
    uint8_t cb = rgba ? rgba[2] : 255;
    uint8_t ca = rgba ? rgba[3] : 255;

    if (g_gemini_solid_calls <= 15) {
        logf_("G5_GEMINI_SOLID [#%u]: s=%p c=(%u,%u,%u,%u) dst=(%d,%d,%d,%d)",
              g_gemini_solid_calls, (void *)s, cr, cg, cb, ca, dx, dy, dw, dh);
        g5_log_matrix_brief("SOLID", g_gemini_solid_calls, s,
                            (m > 0x10000u) ? (const float *)m : NULL);
    }

    if (dw > 0 && dh > 0) {
        int cx0, cy0, cx1, cy1;
        g5_get_scissor_clip(s, &cx0, &cy0, &cx1, &cy1);
        const float *mf = (m > 0x10000u) ? (const float *)m : NULL;
        float x0 = (float)dx, y0 = (float)dy;
        float x1 = (float)dx + (float)dw, y1 = (float)dy + (float)dh;
        g5_draw_transformed_quad(
            cx0, cy0, cx1, cy1, mf,
            x0, y0, 0.0f, 0.0f,
            x1, y0, 0.0f, 0.0f,
            x1, y1, 0.0f, 0.0f,
            x0, y1, 0.0f, 0.0f,
            NULL, 0, 0, 0, cr, cg, cb, ca);
    }
    return 1;
}

static uintptr_t g5_hook_gemini_rect(uintptr_t r, uintptr_t s, uintptr_t m, uintptr_t c, uintptr_t src, uintptr_t dst)
{
    (void)r;
    ensure_gl_shadow_hooks(s);
    g5_install_sw_dmp_once();
    g5_prepare_fb_for_draw(s);
    g_gemini_rect_calls++;

    int16_t sx = src > 0x10000u ? *(const int16_t *)src : 0;
    int16_t sy = src > 0x10000u ? *(const int16_t *)(src + 2) : 0;
    int16_t sw = src > 0x10000u ? *(const int16_t *)(src + 4) : 0;
    int16_t sh = src > 0x10000u ? *(const int16_t *)(src + 6) : 0;
    int16_t dx = dst > 0x10000u ? *(const int16_t *)dst : 0;
    int16_t dy = dst > 0x10000u ? *(const int16_t *)(dst + 2) : 0;
    int16_t dw = dst > 0x10000u ? *(const int16_t *)(dst + 4) : 0;
    int16_t dh = dst > 0x10000u ? *(const int16_t *)(dst + 6) : 0;

    const uint8_t *rgba = c > 0x10000u ? (const uint8_t *)c : NULL;
    uint8_t cr = rgba ? rgba[0] : 255;
    uint8_t cg = rgba ? rgba[1] : 255;
    uint8_t cb = rgba ? rgba[2] : 255;
    uint8_t ca = rgba ? rgba[3] : 255;

    uintptr_t t = (s > 0x10000u) ? *(const uintptr_t *)(s + 0xd0) : 0;
    uint32_t gl_id = (t > 0x10000u) ? *(const uint32_t *)(t + 0x20) : 0;
    GeminiTexSlot *cached = gl_id ? find_or_alloc_tex_slot(gl_id, 0) : NULL;
    int is_tiled = (gl_id < 512u && g_tex_swizzled_flag[gl_id])
                || (t > 0x10000u && (*(const uint8_t *)(t + 0x44u) & 1u));
    if (cached && cached->rgba) {
        g5_unswizzle_slot_once(cached, gl_id, is_tiled);
    }

    if (g_gemini_rect_calls <= 60) {
        logf_("G5_GEMINI_RECT [#%u]: c=(%u,%u,%u,%u) src=(%d,%d,%d,%d) dst=(%d,%d,%d,%d) gl_id=%u tiled=%d cache=%p(%dx%d fmt=%#x)",
              g_gemini_rect_calls, cr, cg, cb, ca, sx, sy, sw, sh, dx, dy, dw, dh,
              gl_id, is_tiled, cached ? (void *)cached->rgba : NULL,
              cached ? cached->w : 0, cached ? cached->h : 0, cached ? cached->fmt : 0);
        g5_log_matrix_brief("RECT", g_gemini_rect_calls, s,
                            (m > 0x10000u) ? (const float *)m : NULL);
        if (cached && cached->rgba && (g_gemini_rect_calls <= 6 || (cached->fmt == 0x1908u && g_gemini_rect_calls <= 18))) {
            const uint8_t *raw = (const uint8_t *)(uintptr_t)cached->rgba;
            size_t total = (size_t)cached->w * (size_t)cached->h;
            size_t vis_cnt = 0, nz_cnt = 0, first_idx = 0, first_nz_idx = 0;
            uint8_t fr = 0, fg = 0, fb = 0, fa = 0;
            uint8_t nr = 0, ng = 0, nb_ = 0, na = 0;
            for (size_t pi = 0; pi < total; pi++) {
                const uint8_t *p = raw + pi * 4u;
                if (p[0] || p[1] || p[2] || p[3]) {
                    if (nz_cnt == 0) {
                        first_nz_idx = pi;
                        nr = p[0]; ng = p[1]; nb_ = p[2]; na = p[3];
                    }
                    nz_cnt++;
                }
                if (p[3] > 0) {
                    if (vis_cnt == 0) {
                        first_idx = pi;
                        fr = p[0]; fg = p[1]; fb = p[2]; fa = p[3];
                    }
                    vis_cnt++;
                }
            }
            logf_("  RECT [#%u] tex nz=%u vis=%u/%u nz@%u=(%u,%u,%u,%u) vis@%u=(%u,%u,%u,%u)",
                  g_gemini_rect_calls, (unsigned)nz_cnt, (unsigned)vis_cnt, (unsigned)total,
                  (unsigned)first_nz_idx, nr, ng, nb_, na,
                  (unsigned)first_idx, fr, fg, fb, fa);
            if (g_gemini_rect_calls == 1 && t > 0x10000u) {
                uintptr_t obj48 = *(const uintptr_t *)(t + 0x48);
                if (obj48 > 0x10000u) {
                    const uintptr_t *vt = *(const uintptr_t *const *)obj48;
                    typedef int (*o48_phys_fn)(uintptr_t, uint32_t *);
                    typedef int (*o48_lock_fn)(uintptr_t, int, uintptr_t *);
                    typedef int (*o48_unlock_fn)(uintptr_t);
                    uint32_t ophys = 0;
                    uintptr_t ova = 0;
                    int r_p = ((o48_phys_fn)vt[0x34 / 4])(obj48, &ophys);
                    int r_l = ((o48_lock_fn)vt[0x44 / 4])(obj48, -1, &ova);
                    uint32_t pmap_va = (ova > 0x10000u) ? (uint32_t)get_phys_addr((void *)ova) : 0;
                    size_t va_nz16 = 0, pa_nz16 = 0;
                    uint16_t first_va16 = 0, first_pa16 = 0;
                    if (ova > 0x10000u && pmap_va != 0) {
                        const uint16_t *vp = (const uint16_t *)ova;
                        for (size_t k = 0; k < total; k++) {
                            if (vp[k] != 0) { if (va_nz16 == 0) first_va16 = vp[k]; va_nz16++; }
                        }
                    }
                    if (ophys >= 0x01000000u && ophys < 0x3f000000u) {
                        struct surface_mapping sm_chk = {0};
                        if (map_surface(ophys, total * 2u, &sm_chk) == 0) {
                            const uint16_t *pp = (const uint16_t *)(void *)sm_chk.pixels;
                            for (size_t k = 0; k < total; k++) {
                                if (pp[k] != 0) { if (pa_nz16 == 0) first_pa16 = pp[k]; pa_nz16++; }
                            }
                            if (sm_chk.base && sm_chk.base != MAP_FAILED) munmap(sm_chk.base, sm_chk.length);
                        }
                    }
                    if (r_l == 0) ((o48_unlock_fn)vt[0x48 / 4])(obj48);
                    logf_("  RECT [#1] obj48=%p r_p=%d ophys=%08x r_l=%d ova=%p pmap(va)=%08x va_nz16=%u(%04x) pa_nz16=%u(%04x)",
                          (void *)obj48, r_p, ophys, r_l, (void *)ova, pmap_va,
                          (unsigned)va_nz16, first_va16, (unsigned)pa_nz16, first_pa16);
                }
            }
        }
    }

    if (!cached || !cached->rgba || cached->w <= 0 || cached->h <= 0 || dw <= 0 || dh <= 0) {
        if ((!cached || !cached->rgba) && g_gemini_rect_calls <= 50) {
            logf_("G5_GEMINI_RECT [MISS #%u]: gl_id=%u s=%p t=%p cached=%p",
                  g_gemini_rect_calls, gl_id, (void *)s, (void *)t, (void *)cached);
        }
        return 1;
    }

    if (src <= 0x10000u) {
        sx = 0; sy = 0;
        sw = (int16_t)cached->w;
        sh = (int16_t)cached->h;
    }
    if (sw <= 0 || sh <= 0) return 1;

    int cx0, cy0, cx1, cy1;
    g5_get_scissor_clip(s, &cx0, &cy0, &cx1, &cy1);
    const float *mf = (m > 0x10000u) ? (const float *)m : NULL;
    const uint8_t *tex_bytes = (const uint8_t *)(uintptr_t)cached->rgba;
    float x0 = (float)dx, y0 = (float)dy;
    float x1 = (float)dx + (float)dw, y1 = (float)dy + (float)dh;
    float u0 = (float)sx, v0 = (float)sy;
    float u1 = (float)sx + (float)sw, v1 = (float)sy + (float)sh;

    g5_draw_transformed_quad(
        cx0, cy0, cx1, cy1, mf,
        x0, y0, u0, v0,
        x1, y0, u1, v0,
        x1, y1, u1, v1,
        x0, y1, u0, v1,
        tex_bytes, cached->w, cached->h, cached->fmt,
        cr, cg, cb, ca);
    return 1;
}

static uintptr_t g5_hook_gemini_quad(uintptr_t r, uintptr_t s, uintptr_t m, uintptr_t c, uintptr_t src, uintptr_t points)
{
    (void)r;
    ensure_gl_shadow_hooks(s);
    g5_install_sw_dmp_once();
    g5_prepare_fb_for_draw(s);
    g_gemini_quad_calls++;

    if (g_gemini_quad_calls <= 20) {
        logf_("G5_GEMINI_QUAD [#%u]: s=%p m=%p c=%p src=%p pts=%p",
              g_gemini_quad_calls, (void *)s, (void *)m, (void *)c, (void *)src, (void *)points);
        if (points > 0x10000u) {
            const float *pf = (const float *)points;
            const int16_t *pi = (const int16_t *)points;
            logf_("  QUAD pts_i16=(%d,%d %d,%d %d,%d %d,%d) pts_f*1000=(%d,%d %d,%d %d,%d %d,%d)",
                  pi[0], pi[1], pi[2], pi[3], pi[4], pi[5], pi[6], pi[7],
                  (int)(pf[0] * 1000.0f), (int)(pf[1] * 1000.0f),
                  (int)(pf[2] * 1000.0f), (int)(pf[3] * 1000.0f),
                  (int)(pf[4] * 1000.0f), (int)(pf[5] * 1000.0f),
                  (int)(pf[6] * 1000.0f), (int)(pf[7] * 1000.0f));
        }
    }

    if (points <= 0x10000u) return 1;
    const float *pf = (const float *)points;
    uintptr_t t = (s > 0x10000u) ? *(const uintptr_t *)(s + 0xd0) : 0;
    uint32_t gl_id = (t > 0x10000u) ? *(const uint32_t *)(t + 0x20) : 0;
    GeminiTexSlot *cached = gl_id ? find_or_alloc_tex_slot(gl_id, 0) : NULL;
    int is_tiled = (gl_id < 512u && g_tex_swizzled_flag[gl_id])
                || (t > 0x10000u && (*(const uint8_t *)(t + 0x44u) & 1u));
    if (cached && cached->rgba) {
        g5_unswizzle_slot_once(cached, gl_id, is_tiled);
    }
    const uint8_t *rgba = c > 0x10000u ? (const uint8_t *)c : NULL;
    uint8_t cr = rgba ? rgba[0] : 255;
    uint8_t cg = rgba ? rgba[1] : 255;
    uint8_t cb = rgba ? rgba[2] : 255;
    uint8_t ca = rgba ? rgba[3] : 255;
    const float *mf = (m > 0x10000u) ? (const float *)m : NULL;
    int cx0, cy0, cx1, cy1;
    g5_get_scissor_clip(s, &cx0, &cy0, &cx1, &cy1);

    int looks_float = 1;
    for (int i = 0; i < 8; i++) {
        if (!(pf[i] >= -4096.0f && pf[i] <= 4096.0f)) {
            looks_float = 0;
            break;
        }
    }
    if (looks_float) {
        if (cached && cached->rgba && src > 0x10000u) {
            int16_t sx = *(const int16_t *)src, sy = *(const int16_t *)(src + 2);
            int16_t sw = *(const int16_t *)(src + 4), sh = *(const int16_t *)(src + 6);
            if (sw > 0 && sh > 0) {
                g5_draw_transformed_quad(
                    cx0, cy0, cx1, cy1, mf,
                    pf[0], pf[1], (float)sx, (float)sy,
                    pf[2], pf[3], (float)(sx + sw), (float)sy,
                    pf[4], pf[5], (float)(sx + sw), (float)(sy + sh),
                    pf[6], pf[7], (float)sx, (float)(sy + sh),
                    (const uint8_t *)(uintptr_t)cached->rgba, cached->w, cached->h, cached->fmt,
                    cr, cg, cb, ca);
            }
        } else if (!cached && src <= 0x10000u) {
            g5_draw_transformed_quad(
                cx0, cy0, cx1, cy1, mf,
                pf[0], pf[1], 0.0f, 0.0f,
                pf[2], pf[3], 0.0f, 0.0f,
                pf[4], pf[5], 0.0f, 0.0f,
                pf[6], pf[7], 0.0f, 0.0f,
                NULL, 0, 0, 0, cr, cg, cb, ca);
        }
    }
    return 1;
}

static uintptr_t g5_hook_dmp_fill(uintptr_t request, uintptr_t mode, uintptr_t params, uintptr_t unused)
{
    (void)unused;
    static unsigned fill_count = 0;
    const unsigned char *p = (const unsigned char *)params;
    if (!p || mode > 2) return (uintptr_t)-5;
    if (++fill_count <= 8) {
        logf_("G5_DMP_FILL [#%u]: req=%p mode=%lu target_phys=0x%08x",
              fill_count, (void *)request, (unsigned long)mode, ui_u32(p));
    }
    size_t span = 0;
    struct surface_mapping m = {0};
    int status = -5;
    if (ui_surface_check(p, &span) == 0 && map_surface(ui_u32(p), span, &m) == 0) {
        status = ui_fill_rect(m.pixels, span, p);
        munmap(m.base, m.length);
    }
    if (ui_u32(p + 40)) {
        void (*cb)(uint32_t, uint32_t) = (void (*)(uint32_t, uint32_t))(uintptr_t)ui_u32(p + 40);
        cb(request, ui_u32(p + 44));
    }
    return (uintptr_t)status;
}

static uintptr_t g5_hook_dmp_blit(uintptr_t request, uintptr_t mode, uintptr_t params, uintptr_t unused)
{
    (void)unused;
    static unsigned blit_count = 0;
    const unsigned char *p = (const unsigned char *)params;
    if (!p || mode > 2) return (uintptr_t)-5;
    if (++blit_count <= 8) {
        logf_("G5_DMP_BLIT [#%u]: req=%p mode=%lu src_phys=0x%08x dst_phys=0x%08x",
              blit_count, (void *)request, (unsigned long)mode, ui_u32(p), ui_u32(p + 24));
    }
    size_t ss = 0, ds = 0;
    unsigned char desc[24] = {0};
    memcpy(desc, p + 24, 8); memcpy(desc + 16, p + 48, 8);
    struct surface_mapping src = {0}, dst = {0};
    int status = -5;
    if (ui_surface_check(p, &ss) == 0 && ui_surface_check(desc, &ds) == 0) {
        uint32_t s = ui_u32(p), d = ui_u32(p + 24);
        if (map_surface(s, ss, &src) == 0) {
            if (map_surface(d, ds, &dst) == 0) {
                status = ui_blit_surface(dst.pixels, ds, src.pixels, ss, p);
                munmap(dst.base, dst.length);
            }
            munmap(src.base, src.length);
        }
    }
    if (ui_u32(p + 148)) {
        void (*cb)(uint32_t, uint32_t) = (void (*)(uint32_t, uint32_t))(uintptr_t)ui_u32(p + 148);
        cb(request, ui_u32(p + 152));
    }
    return (uintptr_t)status;
}

#endif /* !ZVE10_REAL_DEVICE */
#endif /* G4HOST_TARGET_QEMU_PHASE_RENDER */

#ifdef G4HOST_TARGET_QEMU_PHASE_DBG
/* QEMU debug & mock helpers */
#ifndef ZVE10_REAL_DEVICE

extern int ioctl(int __fd, unsigned long __request, ...);

static pthread_mutex_t g_ldec_fd_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_ldec_fds[32] = {
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
};
static volatile uint32_t g_ldec_dec_calls = 0;

static void g5_ldec_track_fd(int fd) {
    pthread_mutex_lock(&g_ldec_fd_lock);
    for (int i = 0; i < 32; i++) {
        if (g_ldec_fds[i] < 0) { g_ldec_fds[i] = fd; break; }
    }
    pthread_mutex_unlock(&g_ldec_fd_lock);
}

static int g5_ldec_is_fd(int fd) {
    if (fd < 0) return 0;
    int found = 0;
    pthread_mutex_lock(&g_ldec_fd_lock);
    for (int i = 0; i < 32; i++) {
        if (g_ldec_fds[i] == fd) { found = 1; break; }
    }
    pthread_mutex_unlock(&g_ldec_fd_lock);
    return found;
}

static void g5_ldec_untrack_fd(int fd) {
    if (fd < 0) return;
    pthread_mutex_lock(&g_ldec_fd_lock);
    for (int i = 0; i < 32; i++) {
        if (g_ldec_fds[i] == fd) { g_ldec_fds[i] = -1; break; }
    }
    pthread_mutex_unlock(&g_ldec_fd_lock);
}

/* 纯软件兼容 Sony LDEC/LZ77 格式解压器（对齐官方 lz77_inflate.c 与 ui-lz77.h 语义） */
static int g5_lz77_decode(const uint8_t *src, size_t ss, uint8_t *dst, size_t ds, size_t *out_written) {
    static const uint8_t lengths[16] = {3,4,5,6,7,8,9,10,11,12,13,14,15,16,32,64};
    if (!src || !dst || ss < 4u || ds == 0u) return -5;
    uintptr_t s = (uintptr_t)src, d = (uintptr_t)dst;
    if (s <= d ? (d - s < ss) : (s - d < ds)) return -5;

    size_t in = 0, out = 0;
    while (in < ss) {
        size_t block = out;
        uint8_t method = src[in++];
        if (method == 0x0fu) {
            if (ss - in < 3u) return -5;
            size_t length = (size_t)src[in + 1] | ((size_t)src[in + 2] << 8);
            in += 3u;
            if (length == 0u || length > ds - out || length > ss - in) return -5;
            memcpy(dst + out, src + in, length);
            in += length;
            out += length;
        } else if (method == 0xf0u) {
            int ended = 0;
            while (in < ss && !ended) {
                uint8_t flags = src[in++];
                for (unsigned bit = 0; bit < 8u; bit++) {
                    if (flags & (1u << bit)) {
                        if (ss - in < 2u) return -5;
                        unsigned count = lengths[src[in] >> 4];
                        unsigned dist = (((unsigned)(src[in] & 0x0fu)) << 8) | (unsigned)src[in + 1];
                        in += 2u;
                        if (dist == 0u) { ended = 1; break; }
                        if (dist > out - block || count > ds - out) return -5;
                        while (count--) {
                            dst[out] = dst[out - dist];
                            out++;
                        }
                    } else {
                        if (in == ss || out == ds) return -5;
                        dst[out++] = src[in++];
                    }
                }
            }
            if (!ended || out == block) return -5;
        } else if (out > 0u && method == 0x00u && (ss - in) < 16u) {
            /* 允许资源块末尾最多 16 字节以内的零对齐填充 */
            int all_zero = 1;
            for (size_t k = in; k < ss; k++) {
                if (src[k] != 0u) { all_zero = 0; break; }
            }
            if (!all_zero) return -5;
            break;
        } else {
            return -5;
        }
    }
    if (out_written) *out_written = out;
    return (out > 0u && out <= ds) ? 0 : -5;
}

/* 将解压缩缓冲写入 LDEC 目标地址（优先通过 /dev/mem 物理地址写入，异常范围回退到 PA/VA 自适应） */
static int g5_ldec_write_target(uint32_t dst_pa, const uint8_t *buf, size_t len, int *used_map_out) {
    struct surface_mapping sm = {0};
    if (map_surface(dst_pa, len, &sm) == 0) {
        memcpy(sm.pixels, buf, len);
        __sync_synchronize();
        g5_unresolve_buf(&sm, 1);
        if (used_map_out) *used_map_out = 1;
        return 0;
    }
    int mem_fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (mem_fd >= 0) {
        uint32_t delta = dst_pa & 4095u;
        size_t map_len = (len + delta + 4095u) & ~(size_t)4095u;
        void *m = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, mem_fd, (off_t)(dst_pa & ~4095u));
        close(mem_fd);
        if (m != MAP_FAILED) {
            memcpy((uint8_t *)m + delta, buf, len);
            __sync_synchronize();
            munmap(m, map_len);
            if (used_map_out) *used_map_out = 2;
            return 0;
        }
    }
    int map_fallback = 0;
    uint8_t *vbuf = g5_resolve_buf(dst_pa, len, &sm, &map_fallback);
    if (vbuf) {
        memcpy(vbuf, buf, len);
        __sync_synchronize();
        g5_unresolve_buf(&sm, map_fallback);
        if (used_map_out) *used_map_out = 3 + map_fallback;
        return 0;
    }
    return -1;
}

/* 接管 libOb5.so GOT[open/ioctl/close]：在无内核 ldec.ko 的 QEMU 环境中提供纯软件 /dev/ldec 解压驱动 */
static int g5_hook_ob5_open(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (path && strcmp(path, "/dev/ldec") == 0) {
        int fd = open("/dev/null", O_RDONLY);
        if (fd >= 0) {
            g5_ldec_track_fd(fd);
            return fd;
        }
    }
    return (flags & O_CREAT) ? open(path, flags, mode) : open(path, flags);
}

static int g5_hook_ob5_ioctl(int fd, unsigned long req, uintptr_t arg) {
    if (!g5_ldec_is_fd(fd)) {
        return ioctl(fd, req, (void *)arg);
    }
    if (req != 1u || arg <= 0x10000u) {
        errno = EINVAL;
        return -1;
    }
    const uint32_t *p = (const uint32_t *)arg;
    uint32_t src_va = p[0], src_size = p[1], dst_pa = p[2], dst_size = p[3];
    uint32_t call_id = __sync_add_and_fetch(&g_ldec_dec_calls, 1u);

    if (src_va <= 0x10000u || src_size < 4u || src_size > 64u * 1024u * 1024u ||
        dst_pa == 0u || dst_size == 0u || dst_size > 64u * 1024u * 1024u) {
        logf_("G5_LDEC_IOCTL [ERR #%u]: bad args src=%08x(%u) dst_pa=%08x(%u)",
              call_id, src_va, src_size, dst_pa, dst_size);
        errno = EINVAL;
        return -1;
    }

    uint8_t *scratch = (uint8_t *)malloc(dst_size);
    if (!scratch) {
        errno = ENOMEM;
        return -1;
    }
    const uint8_t *sptr = (const uint8_t *)(uintptr_t)src_va;
    size_t out_n = 0;
    int rc = g5_lz77_decode(sptr, (size_t)src_size, scratch, (size_t)dst_size, &out_n);
    if (rc != 0) {
        logf_("G5_LDEC_IOCTL [DEC_FAIL #%u]: src=%08x(%uB %02x %02x %02x %02x %02x %02x) dst_pa=%08x(%uB) out=%u",
              call_id, src_va, src_size, sptr[0], sptr[1], sptr[2], sptr[3], sptr[4], sptr[5],
              dst_pa, dst_size, (unsigned)out_n);
        free(scratch);
        errno = EIO;
        return -1;
    }
    if (out_n < dst_size) {
        memset(scratch + out_n, 0, (size_t)dst_size - out_n);
    }

    int used_map = 0;
    int wrc = g5_ldec_write_target(dst_pa, scratch, (size_t)dst_size, &used_map);
    if (call_id == 1u || wrc != 0) {
        logf_("G5_LDEC_IOCTL [#%u]: src=%08x(%uB) -> dst_pa=%08x(%uB dec=%uB map=%d wrc=%d)",
              call_id, src_va, src_size, dst_pa, dst_size, (unsigned)out_n, used_map, wrc);
    }
    free(scratch);
    if (wrc != 0) {
        errno = EIO;
        return -1;
    }
    return 0;
}

static int g5_hook_ob5_close(int fd) {
    g5_ldec_untrack_fd(fd);
    return close(fd);
}

#endif /* !ZVE10_REAL_DEVICE */
#endif /* G4HOST_TARGET_QEMU_PHASE_DBG */

#ifdef G4HOST_TARGET_QEMU_PHASE_HOOKS
/* QEMU hook helpers */
#ifndef ZVE10_REAL_DEVICE

static unsigned g_vdf_break_cnt = 0;
static unsigned g_vdf_exec_cnt = 0;
static unsigned g_vdf_mute_cnt = 0;
static unsigned g_osdpin_send_cnt = 0;

static int g5_hook_send_break(void)
{
    if (++g_vdf_break_cnt <= 20) {
        logf_("G5_VDF_BREAK #%u: 直接放行 (跳过 0x3c8fb4 DSP 信号量死等)", g_vdf_break_cnt);
    }
    return 0;
}

static int g5_hook_send_exec(void)
{
    if (++g_vdf_exec_cnt <= 20) {
        logf_("G5_VDF_EXEC #%u: 直接放行 (跳过 0x3c8fc0 DSP 信号量死等)", g_vdf_exec_cnt);
    }
    return 0;
}

static void *g5_mute_cb_worker(void *unused)
{
    (void)unused;
    usleep(1000);
    if (!g5_ob5_base) return NULL;
    typedef void (*mute_cb_fn)(void *);
    mute_cb_fn cb = *(mute_cb_fn *)(g5_ob5_base + 0x3c8d68u);
    void *cb_arg = *(void **)(g5_ob5_base + 0x3c8fa8u);
    if (cb) cb(cb_arg);
    return NULL;
}

static int g5_hook_send_mute(uint32_t mute)
{
    if (++g_vdf_mute_cnt <= 20) {
        logf_("G5_VDF_MUTE #%u: mute=%u -> 异步触发回调并放行(0)", g_vdf_mute_cnt, (unsigned)mute);
    }
    if (g5_ob5_base && *(void **)(g5_ob5_base + 0x3c8d68u)) {
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 64 * 1024);
        if (pthread_create(&th, &at, g5_mute_cb_worker, NULL) != 0) {
            logf_("G5_VDF_MUTE: 创建异步回调线程失败");
        }
        pthread_attr_destroy(&at);
    }
    return 0;
}

static int g5_hook_osdpin_send(void *this_pin, uint32_t msg, uint32_t type)
{
    if (++g_osdpin_send_cnt <= 20) {
        logf_("G5_OSDPIN_SEND #%u: pin=%p msg=0x%x type=%u -> 模拟下发成功(1)",
              g_osdpin_send_cnt, this_pin, (unsigned)msg, (unsigned)type);
    }
    return 1; /* OSDPin::send 成功返回 1，0 为失败 */
}

static void install_g5_vdf_if_hooks(void *pGetWS)
{
    Dl_info dli = {0};
    if (!pGetWS || !dladdr(pGetWS, &dli) || !dli.dli_fbase) {
        logf_("HOOK_VDF: 获取 libOb5.so 基址失败");
        return;
    }
    uintptr_t base = (uintptr_t)dli.dli_fbase;
    g5_ob5_base = base;
    logf_("HOOK_VDF: libOb5.so base=%p sems(fb4=%#x fc0=%#x fbc=%#x fac=%#x)",
          (void *)base,
          *(uint32_t *)(base + 0x3c8fb4u),
          *(uint32_t *)(base + 0x3c8fc0u),
          *(uint32_t *)(base + 0x3c8fbcu),
          *(uint32_t *)(base + 0x3c8facu));

    static const unsigned char exp_brk[8] = {0x80, 0xb5, 0x86, 0xb0, 0x17, 0x49, 0x00, 0xaf};
    static const unsigned char exp_exc[8] = {0x80, 0xb5, 0x86, 0xb0, 0x17, 0x49, 0x00, 0xaf};
    static const unsigned char exp_mut[8] = {0x90, 0xb5, 0x87, 0xb0, 0x18, 0x49, 0x00, 0xaf};
    static const unsigned char exp_pin[8] = {0x2d, 0xe9, 0xf0, 0x41, 0x04, 0x46, 0x90, 0xf8};

    if (memcmp((const void *)(base + 0x124a18u), exp_brk, 8) == 0)
        patch_thumb_jump((void *)(base + 0x124a19u), (void *)g5_hook_send_break, "libOb5:vdf_if_send_break");
    else
        logf_("HOOK_VDF: send_break 前言不匹配");

    if (memcmp((const void *)(base + 0x124aa0u), exp_exc, 8) == 0)
        patch_thumb_jump((void *)(base + 0x124aa1u), (void *)g5_hook_send_exec, "libOb5:vdf_if_send_exec");
    else
        logf_("HOOK_VDF: send_exec 前言不匹配");

    if (memcmp((const void *)(base + 0x124b28u), exp_mut, 8) == 0)
        patch_thumb_jump((void *)(base + 0x124b29u), (void *)g5_hook_send_mute, "libOb5:vdf_if_send_mute");
    else
        logf_("HOOK_VDF: send_mute 前言不匹配");

    if (memcmp((const void *)(base + 0x120cd0u), exp_pin, 8) == 0)
        patch_thumb_jump((void *)(base + 0x120cd1u), (void *)g5_hook_osdpin_send, "libOb5:OSDPin::send");
    else
        logf_("HOOK_VDF: OSDPin::send 前言不匹配");
}

#endif /* !ZVE10_REAL_DEVICE */
#endif /* G4HOST_TARGET_QEMU_PHASE_HOOKS */

#ifdef G4HOST_TARGET_QEMU_PHASE_TOUCH_UART
/* QEMU touch & UART helpers */
#ifndef ZVE10_REAL_DEVICE

struct g5_kernel_termios {
    uint32_t iflag, oflag, cflag, lflag;
    unsigned char line, cc[19];
};

static volatile uint32_t g_render_cycle = 0;
static volatile uint32_t g_render_stage = 0;
static volatile uint32_t g_uart_rx_bytes = 0;
static volatile uint32_t g_uart_cmds = 0;
static volatile uint32_t g_uart_reopens = 0;

static int16_t g5_clamp_touch_coord(long v, int16_t max_val)
{
    if (v < 0) return 0;
    if (v > max_val) return max_val;
    return (int16_t)v;
}

static int g5_touch_pop(struct g5_touch_ev *out, unsigned *remaining_out)
{
    int got = 0;
    pthread_mutex_lock(&g_touch_mtx);
    while (g_touch_tail != g_touch_head) {
        *out = g_touch_q[g_touch_tail];
        g_touch_tail = (g_touch_tail + 1u) % G5_TOUCH_Q_CAP;
        got = 1;
        /* 连续堆积 MOVE 时折叠为最新位置，消除拖拽滞后，DOWN/UP 严格保持独立帧边界 */
        if (out->kind == G5_TOUCH_MOVE && g_touch_tail != g_touch_head &&
            g_touch_q[g_touch_tail].kind == G5_TOUCH_MOVE) {
            continue;
        }
        break;
    }
    if (remaining_out) {
        *remaining_out = (g_touch_head + G5_TOUCH_Q_CAP - g_touch_tail) % G5_TOUCH_Q_CAP;
    }
    pthread_mutex_unlock(&g_touch_mtx);
    return got;
}

static void g5_touch_wait_ms(unsigned ms)
{
    pthread_once(&g_wake_pipe_once, g5_init_wake_pipe);
    int has_work = 0;
    pthread_mutex_lock(&g_touch_mtx);
    if (g_touch_tail != g_touch_head) has_work = 1;
    pthread_mutex_unlock(&g_touch_mtx);
    if (has_work) {
        return;
    }
    if (__atomic_load_n(&g_pending_switch_target, __ATOMIC_ACQUIRE) != 0 && ms > 16u) {
        /* 切屏等待期间保持 16ms 上限刷新节拍，避免 0ms 忙等空转 */
        ms = 16u;
    }
    if (g_wake_pipe[0] >= 0) {
        /* 仅依赖 poll 相对毫秒超时等待管道唤醒，完全免疫 wall-clock 回绕 */
        struct pollfd pfd;
        pfd.fd = g_wake_pipe[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        int timeout = (ms > 60000u) ? 60000 : (int)ms;
        int rc = poll(&pfd, 1, timeout);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            char drain[64];
            while (read(g_wake_pipe[0], drain, sizeof(drain)) > 0) { }
        }
        return;
    }
    usleep((useconds_t)ms * 1000u);
}

typedef struct {
    const char *name;
    uint32_t    ev_on;
    uint32_t    ev_off;
} g5_tact_key_def_t;

static const g5_tact_key_def_t g5_tact_key_table[] = {
    { "UP",          0x02010000u, 0x02010001u },
    { "DOWN",        0x02010003u, 0x02010004u },
    { "LEFT",        0x02010006u, 0x02010007u },
    { "RIGHT",       0x02010009u, 0x0201000au },
    { "ENTER",       0x0201000cu, 0x0201000du },
    { "OK",          0x0201000cu, 0x0201000du },
    { "CENTER",      0x0201000cu, 0x0201000du },
    { "MENU",        0x0201000fu, 0x02010010u },
    { "MS_UP",       0x02010011u, 0x02010012u },
    { "MS_DOWN",     0x02010014u, 0x02010015u },
    { "MS_LEFT",     0x02010017u, 0x02010018u },
    { "MS_RIGHT",    0x0201001au, 0x0201001bu },
    { "MS_ENTER",    0x0201001du, 0x0201001eu },
    { "FN",          0x02020000u, 0x02020001u },
    { "PLAY",        0x02020003u, 0x02020004u },
    { "DELETE",      0x02030000u, 0x02030001u },
    { "DEL",         0x02030000u, 0x02030001u },
    { "DISP",        0x0213000au, 0x0213000bu },
    { "C1",          0x02060000u, 0x02060001u },
    { "CUSTOM1",     0x02060000u, 0x02060001u },
    { "C2",          0x02030000u, 0x02030001u },
    { "REC",         0x020f000du, 0x020f000eu },
    { "SHUTTER_HALF",0x020e000eu, 0x020e000fu },
    { "S1",          0x020e000eu, 0x020e000fu },
    { "SHUTTER",     0x020e0000u, 0x020e0001u },
    { "SHUTTER_FULL",0x020e0000u, 0x020e0001u },
    { "S2",          0x020e0000u, 0x020e0001u },
    { "WHEEL_RIGHT", 0x02050000u, 0u },
    { "WHEEL_LEFT",  0x02050001u, 0u },
    { "WHEEL_R",     0x02050000u, 0u },
    { "WHEEL_L",     0x02050001u, 0u },
    { "DIAL_R",      0x02050000u, 0u },
    { "DIAL_L",      0x02050001u, 0u },
    { "LOCK",        0x02060000u, 0x02060001u },
};

static const g5_tact_key_def_t *g5_find_tact_key(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (unsigned i = 0; i < (unsigned)(sizeof(g5_tact_key_table) / sizeof(g5_tact_key_table[0])); i++) {
        if (strcasecmp(name, g5_tact_key_table[i].name) == 0) {
            return &g5_tact_key_table[i];
        }
    }
    return NULL;
}

static void g5_send_tact_key_name(const char *name, int mode)
{
    /* mode: 0 = press+release, 1 = press only, 2 = release only */
    const g5_tact_key_def_t *kd = g5_find_tact_key(name);
    if (!kd) {
        logf_("ASTRA_KEY_ERR: 未知按键 '%s'", name ? name : "");
        return;
    }
    int rc_on = 0, rc_off = 0;
    if (mode == 0 || mode == 1) {
        rc_on = g5_send_internal_event(kd->ev_on);
    }
    if (mode == 0 && kd->ev_off != 0) {
        usleep(70000);
        rc_off = g5_send_internal_event(kd->ev_off);
    } else if (mode == 2 && kd->ev_off != 0) {
        rc_off = g5_send_internal_event(kd->ev_off);
    }
    logf_("ASTRA_KEY_ACK key=%s mode=%d on=0x%08x(%d) off=0x%08x(%d)",
          kd->name, mode, kd->ev_on, rc_on, kd->ev_off, rc_off);
}

#define ASTRA_KEY_Q_CAP 32u
typedef struct {
    char name[24];
    int  mode;
} g5_key_req_t;

static g5_key_req_t    g_key_q[ASTRA_KEY_Q_CAP];
static unsigned        g_key_q_head = 0u;
static unsigned        g_key_q_tail = 0u;
static pthread_mutex_t g_key_q_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_key_q_cv  = PTHREAD_COND_INITIALIZER;
static pthread_once_t  g_key_tx_once = PTHREAD_ONCE_INIT;

static void *g5_key_tx_thread(void *unused)
{
    (void)unused;
    for (;;) {
        g5_key_req_t req;
        pthread_mutex_lock(&g_key_q_mtx);
        while (g_key_q_head == g_key_q_tail) {
            pthread_cond_wait(&g_key_q_cv, &g_key_q_mtx);
        }
        req = g_key_q[g_key_q_tail];
        g_key_q_tail = (g_key_q_tail + 1u) % ASTRA_KEY_Q_CAP;
        pthread_mutex_unlock(&g_key_q_mtx);

        g5_send_tact_key_name(req.name, req.mode);
        __atomic_store_n(&g_boost_render_flag, 1, __ATOMIC_RELEASE);
        g5_wake_render_driver();
    }
    return NULL;
}

static void g5_start_key_tx_thread(void)
{
    pthread_attr_t at;
    pthread_t kth;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 128u * 1024u);
    if (pthread_create(&kth, &at, g5_key_tx_thread, NULL) != 0) {
        logf_("ASTRA_KEY_ERR: 无法创建异步按键派发线程");
    }
    pthread_attr_destroy(&at);
}

/* 将按键入队由独立线程派发，防止 usleep(70ms) 与 OSAL IPC 等待阻塞 uart_touch_rx_thread */
static void g5_enqueue_tact_key(const char *name, int mode)
{
    const g5_tact_key_def_t *kd = g5_find_tact_key(name);
    if (!kd) {
        logf_("ASTRA_KEY_ERR: 未知按键 '%s'", name ? name : "");
        return;
    }
    pthread_once(&g_key_tx_once, g5_start_key_tx_thread);
    pthread_mutex_lock(&g_key_q_mtx);
    unsigned next = (g_key_q_head + 1u) % ASTRA_KEY_Q_CAP;
    if (next == g_key_q_tail) {
        g_key_q_tail = (g_key_q_tail + 1u) % ASTRA_KEY_Q_CAP;
        logf_("ASTRA_KEY_WARN: 按键队列已满，丢弃最旧请求");
    }
    snprintf(g_key_q[g_key_q_head].name, sizeof(g_key_q[g_key_q_head].name), "%s", kd->name);
    g_key_q[g_key_q_head].mode = mode;
    g_key_q_head = next;
    pthread_cond_signal(&g_key_q_cv);
    pthread_mutex_unlock(&g_key_q_mtx);
}

#ifndef SIGSTKFLT
#define SIGSTKFLT 16
#endif

static volatile struct {
    int ready;
    long tid;
    uintptr_t pc;
    uintptr_t lr;
    uintptr_t sp;
    uintptr_t bt[10];
    int nbt;
} g_stack_snap;

static void g5_stack_snap_handler(int sig, siginfo_t *si, void *uc_)
{
    (void)sig;
    (void)si;
    ucontext_t *uc = (ucontext_t *)uc_;
    if (!uc) return;
    uintptr_t app_lo = g_appfw_base;
    uintptr_t app_hi = app_lo ? (app_lo + 0x03700000u) : 0;
    uintptr_t sp = (uintptr_t)uc->uc_mcontext.arm_sp;
    g_stack_snap.tid = (long)syscall(SYS_gettid);
    g_stack_snap.pc = (uintptr_t)uc->uc_mcontext.arm_pc;
    g_stack_snap.lr = (uintptr_t)uc->uc_mcontext.arm_lr;
    g_stack_snap.sp = sp;
    int nbt = 0;
    if (app_lo != 0 && sp >= 0x10000u && (sp & 3u) == 0) {
        uintptr_t page_end = (sp & ~(uintptr_t)4095u) + 4096u;
        uintptr_t max_end = sp + 512u;
        if (max_end > page_end) max_end = page_end;
        for (uintptr_t p = sp; p + 4u <= max_end && nbt < 10; p += 4u) {
            uintptr_t v = *(const volatile uintptr_t *)p;
            if (v >= app_lo && v < app_hi) {
                g_stack_snap.bt[nbt++] = v - app_lo;
            }
        }
    }
    g_stack_snap.nbt = nbt;
    __atomic_store_n(&g_stack_snap.ready, 1, __ATOMIC_RELEASE);
}

static int g5_ensure_stack_handler(void)
{
    static int installed = 0;
    if (installed > 0) return 0;
    if (installed < 0) return -1;
    struct sigaction old_sa;
    memset(&old_sa, 0, sizeof(old_sa));
    if (sigaction(SIGSTKFLT, NULL, &old_sa) != 0 || old_sa.sa_handler != SIG_DFL) {
        installed = -1;
        logf_("STACKS: SIGSTKFLT 已被占用 (handler=%p)", (void *)old_sa.sa_handler);
        return -1;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = g5_stack_snap_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    if (sigaction(SIGSTKFLT, &sa, NULL) != 0) {
        installed = -1;
        return -1;
    }
    installed = 1;
    return 0;
}

static void g5_sample_thread_stack(long tid, const char *comm)
{
    long self = (long)syscall(SYS_gettid);
    if (tid <= 0 || tid == self) return;
    if (g5_ensure_stack_handler() != 0) return;
    __atomic_store_n(&g_stack_snap.ready, 0, __ATOMIC_RELEASE);
    if (syscall(SYS_tgkill, (long)getpid(), tid, SIGSTKFLT) != 0) {
        logf_("  STACK tid=%ld (%s): tgkill 失败 errno=%d", tid, comm ? comm : "?", errno);
        return;
    }
    for (int i = 0; i < 40; i++) {
        if (__atomic_load_n(&g_stack_snap.ready, __ATOMIC_ACQUIRE) != 0) break;
        usleep(5000);
    }
    if (!__atomic_load_n(&g_stack_snap.ready, __ATOMIC_ACQUIRE)) {
        logf_("  STACK tid=%ld (%s): 采样超时", tid, comm ? comm : "?");
        return;
    }
    uintptr_t app_lo = g_appfw_base;
    uintptr_t app_hi = app_lo ? (app_lo + 0x03700000u) : 0;
    uintptr_t pc = g_stack_snap.pc, lr = g_stack_snap.lr;
    uintptr_t pc_off = (app_lo && pc >= app_lo && pc < app_hi) ? (pc - app_lo) : 0;
    uintptr_t lr_off = (app_lo && lr >= app_lo && lr < app_hi) ? (lr - app_lo) : 0;
    char bt_str[160] = "";
    int pos = 0;
    for (int i = 0; i < g_stack_snap.nbt && pos < (int)sizeof(bt_str) - 16; i++) {
        pos += snprintf(bt_str + pos, sizeof(bt_str) - (size_t)pos, "%s0x%lx",
                        i ? "," : "", (unsigned long)g_stack_snap.bt[i]);
    }
    logf_("  STACK tid=%ld %-16s pc=%#lx(off=0x%lx) lr=%#lx(off=0x%lx) bt=[%s]",
          tid, comm ? comm : "?", (unsigned long)pc, (unsigned long)pc_off,
          (unsigned long)lr, (unsigned long)lr_off, bt_str);
}

static void g5_dump_threads_wchan(int sample_app_stacks)
{
    DIR *d = opendir("/proc/self/task");
    if (!d) {
        logf_("ASTRA_THREADS: opendir 失败 errno=%d", errno);
        return;
    }
    logf_("=== ASTRA_THREADS_BEGIN (app_base=%#lx) ===", (unsigned long)g_appfw_base);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char path[128], comm[64] = "?", wchan[64] = "?", sysb[128] = "?", statb[256] = "";
        char st_ch = '?';
        unsigned long utime = 0, stime = 0;
        snprintf(path, sizeof(path), "/proc/self/task/%s/comm", de->d_name);
        int fd = open(path, O_RDONLY);
        if (fd >= 0) {
            int n = (int)read(fd, comm, sizeof(comm) - 1);
            if (n > 0) { comm[n] = 0; if (comm[n - 1] == '\n') comm[n - 1] = 0; }
            close(fd);
        }
        snprintf(path, sizeof(path), "/proc/self/task/%s/wchan", de->d_name);
        fd = open(path, O_RDONLY);
        if (fd >= 0) {
            int n = (int)read(fd, wchan, sizeof(wchan) - 1);
            if (n > 0) { wchan[n] = 0; if (wchan[n - 1] == '\n') wchan[n - 1] = 0; }
            close(fd);
        }
        snprintf(path, sizeof(path), "/proc/self/task/%s/stat", de->d_name);
        fd = open(path, O_RDONLY);
        if (fd >= 0) {
            int n = (int)read(fd, statb, sizeof(statb) - 1);
            if (n > 0) {
                statb[n] = 0;
                const char *rp = strrchr(statb, ')');
                if (rp && rp[1] == ' ' && rp[2] != '\0') {
                    st_ch = rp[2];
                    /* 手动跳过 state 及后续 10 个空白分隔字段，读取第 14/15 个字段 utime/stime，避免引入 GLIBC_2.7 sscanf */
                    const char *p = rp + 2;
                    for (int field = 0; field < 11 && *p; field++) {
                        while (*p && *p != ' ') p++;
                        while (*p == ' ') p++;
                    }
                    if (*p) {
                        char *endp = NULL;
                        utime = strtoul(p, &endp, 10);
                        if (endp && *endp) {
                            stime = strtoul(endp, NULL, 10);
                        }
                    }
                }
            }
            close(fd);
        }
        if (!sample_app_stacks) {
            snprintf(path, sizeof(path), "/proc/self/task/%s/syscall", de->d_name);
            fd = open(path, O_RDONLY);
            if (fd >= 0) {
                int n = (int)read(fd, sysb, sizeof(sysb) - 1);
                if (n > 0) { sysb[n] = 0; if (sysb[n - 1] == '\n') sysb[n - 1] = 0; }
                close(fd);
            }
            logf_("  TID=%-5s %c u=%lu s=%lu comm=%-18s wchan=%-22s sys=%s",
                  de->d_name, st_ch, utime, stime, comm, wchan, sysb);
        } else if (strcmp(comm, "THREAD_APP") == 0 || strcmp(comm, "RemotePresenter") == 0 ||
                   strcmp(comm, "I-InputMain") == 0 || strcmp(comm, "ScreenReaderMai") == 0) {
            long tid = strtol(de->d_name, NULL, 10);
            logf_("  TARGET tid=%ld %c u=%lu s=%lu comm=%s wchan=%s", tid, st_ch, utime, stime, comm, wchan);
            g5_sample_thread_stack(tid, comm);
        }
    }
    closedir(d);
    logf_("=== ASTRA_THREADS_END ===");
}

#endif /* !ZVE10_REAL_DEVICE */
#endif /* G4HOST_TARGET_QEMU_PHASE_TOUCH_UART */

#ifdef G4HOST_TARGET_QEMU_PHASE_DRIVER
/* QEMU key / touch / render driver thread */
#ifndef ZVE10_REAL_DEVICE

static void g5_handle_uart_cmd(const char *raw_line)
{
    if (!raw_line || !raw_line[0]) return;
    char cmd_buf[128];
    while (*raw_line == ' ' || *raw_line == '\t') raw_line++;
    size_t clen = strlen(raw_line);
    if (clen >= sizeof(cmd_buf)) clen = sizeof(cmd_buf) - 1u;
    memcpy(cmd_buf, raw_line, clen);
    while (clen > 0u && (cmd_buf[clen - 1u] == ' ' || cmd_buf[clen - 1u] == '\t' || cmd_buf[clen - 1u] == '\r' || cmd_buf[clen - 1u] == '\n')) {
        clen--;
    }
    cmd_buf[clen] = '\0';
    if (clen == 0u) return;
    const char *line = cmd_buf;
    __atomic_add_fetch(&g_uart_cmds, 1u, __ATOMIC_RELAXED);
    if (strcmp(line, "PING") == 0) {
        uint32_t cur_scr = __atomic_load_n(&g_cached_top_scr, __ATOMIC_ACQUIRE);
        if (cur_scr == ASTRA_SCR_INVALID || cur_scr == 0u) {
            cur_scr = __atomic_load_n(&g_last_next_scr, __ATOMIC_RELAXED);
        }
        logf_("ASTRA_PONG seq=%u fb=%u cycle=%u stage=%u uart_rx=%u cmds=%u reopens=%u pcm=%p scr=0x%x",
              g_touch_rx_seq, g_fb_sync_seq,
              __atomic_load_n(&g_render_cycle, __ATOMIC_RELAXED),
              __atomic_load_n(&g_render_stage, __ATOMIC_RELAXED),
              __atomic_load_n(&g_uart_rx_bytes, __ATOMIC_RELAXED),
              __atomic_load_n(&g_uart_cmds, __ATOMIC_RELAXED),
              __atomic_load_n(&g_uart_reopens, __ATOMIC_RELAXED),
              __atomic_load_n(&g_pcm_obj, __ATOMIC_ACQUIRE),
              cur_scr);
        return;
    }
    if (strncmp(line, "DBGLOG ", 7) == 0) {
        long val = strtol(line + 7, NULL, 10);
        if (val <= 0) {
            g_appfw_dbglog_muted = 1;
            __atomic_store_n(&g_appfw_dbglog_budget, 0, __ATOMIC_RELAXED);
        } else {
            g_appfw_dbglog_muted = 0;
            __atomic_store_n(&g_appfw_dbglog_budget, (int32_t)val, __ATOMIC_RELAXED);
        }
        logf_("ASTRA_DBGLOG muted=%d budget=%ld", g_appfw_dbglog_muted, val);
        return;
    }
    if (strcmp(line, "THREADS") == 0) {
        g5_dump_threads_wchan(0);
        return;
    }
    if (strcmp(line, "STACKS") == 0) {
        g5_dump_threads_wchan(1);
        return;
    }
    if (strncmp(line, "STACK ", 6) == 0) {
        long tid = strtol(line + 6, NULL, 10);
        g5_sample_thread_stack(tid, "manual");
        return;
    }
    g5_refresh_dbglog_budget(500);
    if (strcasecmp(line, "OPEN_MENU") == 0 || strcasecmp(line, "OPENMENU") == 0) {
        g5_request_screen_switch(1, "uart_open_menu");
        return;
    }
    if (strcasecmp(line, "OPEN_SHOOT") == 0 || strcasecmp(line, "OPENSHOOT") == 0) {
        g5_request_screen_switch(2, "uart_open_shoot");
        return;
    }
    if (strcmp(line, "MENU") == 0) {
        g5_enqueue_tact_key("MENU", 0);
        return;
    }
    if (strncmp(line, "KEY ", 4) == 0) {
        g5_enqueue_tact_key(line + 4, 0);
        return;
    }
    if (strncmp(line, "KEYDOWN ", 8) == 0) {
        g5_enqueue_tact_key(line + 8, 1);
        return;
    }
    if (strncmp(line, "KEYUP ", 6) == 0) {
        g5_enqueue_tact_key(line + 6, 2);
        return;
    }
    if (strncmp(line, "EVENT ", 6) == 0) {
        uint32_t eid = (uint32_t)strtoul(line + 6, NULL, 16);
        int rc = g5_send_internal_event(eid);
        __atomic_store_n(&g_boost_render_flag, 1, __ATOMIC_RELEASE);
        g5_wake_render_driver();
        logf_("ASTRA_EVENT_ACK eid=0x%08x rc=%d", eid, rc);
        return;
    }
    if (strncmp(line, "G4KEY ", 6) == 0) {
        char *endp = NULL;
        uint32_t g4c = (uint32_t)strtoul(line + 6, &endp, 16);
        int is_press = endp ? (int)strtol(endp, NULL, 10) : 1;
        int rc = g5_inject_g4_key(g4c, is_press);
        __atomic_store_n(&g_boost_render_flag, 1, __ATOMIC_RELEASE);
        g5_wake_render_driver();
        logf_("G4KEY_ACK g4_code=0x%x is_press=%d rc=%d", g4c, is_press, rc);
        return;
    }
    if (strncmp(line, "TOUCH ", 6) != 0) {
        logf_("UART_TOUCH_UNKNOWN: '%s'", line);
        return;
    }
    const char *p = line + 6;
    while (*p == ' ') p++;
    uint8_t kind = 0;
    int is_tap = 0;
    if (strncmp(p, "DOWN ", 5) == 0) { kind = G5_TOUCH_DOWN; p += 5; }
    else if (strncmp(p, "MOVE ", 5) == 0) { kind = G5_TOUCH_MOVE; p += 5; }
    else if (strncmp(p, "UP ", 3) == 0) { kind = G5_TOUCH_UP; p += 3; }
    else if (strncmp(p, "TAP ", 4) == 0) { is_tap = 1; p += 4; }
    else return;

    char *end1 = NULL;
    long rx = strtol(p, &end1, 10);
    if (!end1 || end1 == p) return;
    long ry = strtol(end1, NULL, 10);
    int16_t x = g5_clamp_touch_coord(rx, 639);
    int16_t y = g5_clamp_touch_coord(ry, 479);
    uint32_t seq = __sync_add_and_fetch(&g_touch_rx_seq, 1u);
    if (is_tap) {
        g5_touch_push(G5_TOUCH_DOWN, x, y);
        g5_touch_push(G5_TOUCH_UP, x, y);
    } else {
        g5_touch_push(kind, x, y);
    }
    logf_("ASTRA_TOUCH_RX seq=%u kind=%s x=%d y=%d", seq, is_tap ? "TAP" : (kind == 1 ? "DOWN" : kind == 2 ? "MOVE" : "UP"), (int)x, (int)y);
}

static int g5_open_uart_device(const char **dev_out)
{
    const char *dev = "/dev/ttyAM0";
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        dev = "/dev/ttyAMA0";
        fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    }
    if (fd < 0) {
        if (dev_out) *dev_out = NULL;
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int fdfl = fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);

    /* Sony 内核 PL011 扩展模式切换至 1 (正常用户态收发)，并设 36 字节内核 termios 为 raw 非阻塞模式 */
    uint32_t mode = 1;
    int mrc = ioctl(fd, _IOW('u', 2, uint32_t), &mode);
    struct g5_kernel_termios tio = {0};
    int trc = ioctl(fd, 0x5401u, &tio);
    if (trc == 0) {
        tio.iflag = 0u;
        tio.oflag = 0u;
        tio.lflag = 0u;
        tio.cflag = (tio.cflag & ~0x130u) | 0x8b0u;
        tio.cc[6] = 1u; /* VMIN = 1：配合 O_NONBLOCK 无数据时返回 EAGAIN 而非 0 */
        tio.cc[5] = 0u; /* VTIME = 0 */
        (void)ioctl(fd, 0x5402u, &tio);
    }
    if (dev_out) *dev_out = dev;
    logf_("UART_TOUCH: 已监听 %s (fd=%d mode_rc=%d termios_rc=%d nonblock=1)", dev, fd, mrc, trc);
    return fd;
}

static void *uart_touch_rx_thread(void *unused)
{
    (void)unused;
    const char *dev = NULL;
    int fd = g5_open_uart_device(&dev);
    if (fd < 0) {
        logf_("UART_TOUCH: 初次打开串口失败 errno=%d，将在后台重试", errno);
    }

    char line[128];
    size_t pos = 0;
    while (g_astra_running) {
        if (fd < 0) {
            usleep(500000);
            fd = g5_open_uart_device(&dev);
            if (fd >= 0) {
                __atomic_add_fetch(&g_uart_reopens, 1u, __ATOMIC_RELAXED);
                pos = 0;
            }
            continue;
        }

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int prc = poll(&pfd, 1, 2000);
        if (prc < 0) {
            if (errno == EINTR) continue;
            logf_("UART_TOUCH: poll 失败 errno=%d，重新打开串口", errno);
            close(fd);
            fd = -1;
            continue;
        }
        if (prc == 0) continue;

        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            logf_("UART_TOUCH: revents=0x%x，重新打开串口", (unsigned)pfd.revents);
            close(fd);
            fd = -1;
            continue;
        }

        char buf[256];
        int need_reopen = 0;
        size_t rx_this_poll = 0;
        for (;;) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n > 0) {
                rx_this_poll += (size_t)n;
                __atomic_add_fetch(&g_uart_rx_bytes, (uint32_t)n, __ATOMIC_RELAXED);
                for (ssize_t i = 0; i < n; i++) {
                    char ch = buf[i];
                    if (ch == '\r' || ch == '\n') {
                        if (pos > 0) {
                            line[pos] = '\0';
                            g5_handle_uart_cmd(line);
                            pos = 0;
                        }
                    } else if (pos + 1 < sizeof(line)) {
                        line[pos++] = ch;
                    } else {
                        pos = 0;
                    }
                }
            } else if (n == 0) {
                /* TTY 无更多可读数据时不可关闭重开，直接退出本轮排空等待下次 poll */
                break;
            } else {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                logf_("UART_TOUCH: read 失败 errno=%d，重新打开串口", errno);
                need_reopen = 1;
                break;
            }
        }
        if (need_reopen) {
            close(fd);
            fd = -1;
            usleep(200000);
        } else if (rx_this_poll == 0) {
            usleep(10000);
        }
    }
    if (fd >= 0) close(fd);
    return NULL;
}

static void *render_driver_thread(void *unused)
{
    (void)unused;
    int interactive = g5_is_web_interactive();
    logf_("RENDER_DRIVER: 启动五代图形渲染驱动监听 (interactive=%d, boot_mode=%d, 等待 WidgetSystem 就绪以安装 vdf_if 钩子)...",
          interactive, (int)g5_get_boot_mode());
    for (int w = 0; w < 1000 && !g_ws_syms_ready; w++) {
        usleep(10000);
    }
    if (g_ws_syms_ready && g_pGetWS) {
        install_g5_vdf_if_hooks((void *)g_pGetWS);
    }
    if (interactive) {
        pthread_attr_t at;
        pthread_t uth;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 256u * 1024u);
        if (pthread_create(&uth, &at, uart_touch_rx_thread, NULL) == 0) {
            logf_("RENDER_DRIVER: uart_touch_rx_thread 已启动");
        }
        pthread_attr_destroy(&at);
        logf_("ASTRA_WEB_READY mode=interactive");
    }
    sleep(interactive ? 2 : 3);
    logf_("RENDER_DRIVER: sleep 醒来，开始循环调度渲染管道...");

    uint64_t active_until_ms = g5_msec_now() + 2500ULL;
    for (int cycle = 1; interactive ? g_astra_running : (cycle <= 45); cycle++) {
        __atomic_store_n(&g_render_cycle, (uint32_t)cycle, __ATOMIC_RELAXED);
        __atomic_store_n(&g_render_stage, 0u, __ATOMIC_RELAXED);
        if (!interactive || cycle <= 5 || (cycle % 100) == 0) {
            logf_("RENDER_DRIVER [轮次 %d]: g_astra_running=%d g_ws_syms_ready=%d", cycle, g_astra_running, g_ws_syms_ready);
        }
        if (!g_astra_running || !g_ws_syms_ready) {
            usleep(interactive ? 100000 : 1000000);
            continue;
        }
        if (__atomic_load_n(&g_pending_switch_target, __ATOMIC_ACQUIRE) != 0) {
            /* 切屏操作由 THREAD_APP 事件边界安全执行，RENDER_DRIVER 仅保持高频刷新窗口 */
            active_until_ms = g5_msec_now() + 1500ULL;
        }
        if (__atomic_exchange_n(&g_boost_render_flag, 0, __ATOMIC_ACQ_REL) != 0) {
            uint64_t boost_until = g5_msec_now() + 1500ULL;
            if (boost_until > active_until_ms) active_until_ms = boost_until;
        }

        unsigned pending_touch = 0;
        if (g_pGetWS && g_pUpdateFrame && g_pNotifyDraw) {
            void *ws = g_pGetWS();
            if (ws) {
                uint64_t t_now = g5_msec_now();
                __atomic_store_n(&g_render_stage, 1u, __ATOMIC_RELAXED);
                if (!interactive) {
                    const uint64_t t_zero = 0;
                    if (cycle == 4 && g_pPress && g_pRel) {
                        logf_("RENDER_DRIVER [#%d]: 模拟触控点击屏幕中央 (320, 240) 唤醒取景 UI...", cycle);
                        if (g_pMove) g_pMove(ws, 0, 320, 240, &t_zero);
                        g_pPress(ws, 0, 1, &t_zero);
                        g_pRel(ws, 0, 1, &t_zero);
                    } else if (cycle == 7 && g_pPress && g_pRel) {
                        logf_("RENDER_DRIVER [#%d]: 模拟触控点击左上角 MENU 区域 (40, 40)...", cycle);
                        if (g_pMove) g_pMove(ws, 0, 40, 40, &t_zero);
                        g_pPress(ws, 0, 1, &t_zero);
                        g_pRel(ws, 0, 1, &t_zero);
                    } else if (cycle == 10 && g_pPress && g_pRel) {
                        logf_("RENDER_DRIVER [#%d]: 再次点击左上角 MENU 区域 (40, 40)...", cycle);
                        if (g_pMove) g_pMove(ws, 0, 40, 40, &t_zero);
                        g_pPress(ws, 0, 1, &t_zero);
                        g_pRel(ws, 0, 1, &t_zero);
                    } else if (cycle == 13 && g_pPress && g_pRel) {
                        logf_("RENDER_DRIVER [#%d]: 模拟触控点击拍摄设置主菜单 (160, 120)...", cycle);
                        if (g_pMove) g_pMove(ws, 0, 160, 120, &t_zero);
                        g_pPress(ws, 0, 1, &t_zero);
                        g_pRel(ws, 0, 1, &t_zero);
                    } else if (cycle == 16 && g_pPress && g_pRel) {
                        logf_("RENDER_DRIVER [#%d]: 模拟触控点击 Fn 菜单区域 (580, 420)...", cycle);
                        if (g_pMove) g_pMove(ws, 0, 580, 420, &t_zero);
                        g_pPress(ws, 0, 1, &t_zero);
                        g_pRel(ws, 0, 1, &t_zero);
                    }
                } else {
                    struct g5_touch_ev ev = {0};
                    if (g5_touch_pop(&ev, &pending_touch)) {
                        active_until_ms = t_now + 1200ULL;
                        if (ev.kind == G5_TOUCH_DOWN) {
                            if (g_pMove) g_pMove(ws, 0, ev.x, ev.y, &t_now);
                            if (g_pPress) g_pPress(ws, 0, 1, &t_now);
                        } else if (ev.kind == G5_TOUCH_MOVE) {
                            if (g_pMove) g_pMove(ws, 0, ev.x, ev.y, &t_now);
                        } else if (ev.kind == G5_TOUCH_UP) {
                            if (g_pMove) g_pMove(ws, 0, ev.x, ev.y, &t_now);
                            if (g_pRel) g_pRel(ws, 0, 1, &t_now);
                        }
                        uint32_t aseq = __sync_add_and_fetch(&g_touch_applied_seq, 1u);
                        logf_("ASTRA_TOUCH_ACK aseq=%u kind=%u xy=(%d,%d)", aseq, (unsigned)ev.kind, (int)ev.x, (int)ev.y);
                    }
                }

                __atomic_store_n(&g_render_stage, 2u, __ATOMIC_RELAXED);
                if (g_pUpdateCurTime) g_pUpdateCurTime(ws);
                __atomic_store_n(&g_render_stage, 3u, __ATOMIC_RELAXED);
                if (g_pProcessEvent) {
                    typedef int (*ws_proc_ev_fn_t)(void *);
                    ws_proc_ev_fn_t proc_fn = (ws_proc_ev_fn_t)(void *)g_pProcessEvent;
                    for (int ev_i = 0; ev_i < 8; ev_i++) {
                        if (proc_fn(ws) == 0) break;
                    }
                }
                __atomic_store_n(&g_render_stage, 4u, __ATOMIC_RELAXED);
                g_pUpdateFrame(ws);
                __atomic_store_n(&g_render_stage, 5u, __ATOMIC_RELAXED);
                g_pNotifyDraw(ws);
                if (!interactive) {
                    logf_("RENDER_DRIVER [#%d]: WidgetSystem Pipeline (time+event+frame+draw) OK (ws=%p)", cycle, ws);
                    if (cycle == 12) {
                        uint32_t has_layer = *(const uint32_t *)((const char *)ws + 0x544);
                        logf_("WS_INSPECT: ws=%p ws[+0x544]=0x%08x", ws, has_layer);
                    }
                    if (access("/log/astra/frame_ready", F_OK) == 0) {
                        logf_("RENDER_DRIVER [#%d]: [★★★ 发现 frame_ready 标记！ASTRA 全彩画面已就绪！★★★]", cycle);
                    }
                }
            } else if (!interactive || cycle <= 5) {
                logf_("RENDER_DRIVER [#%d]: WidgetSystem::sys_getInstance 返回 NULL (尚未就绪)", cycle);
            }
        } else if (!interactive || cycle <= 5) {
            logf_("RENDER_DRIVER [#%d]: WidgetSystem 符号缺失", cycle);
        }

        __atomic_store_n(&g_render_stage, 6u, __ATOMIC_RELAXED);
        if (!interactive) {
            if (cycle == 12 || cycle == 25) {
                dump_all_threads_status();
                if (g_astra_th) {
                    logf_("DIAG: 向主 UI 线程发送 SIGUSR2 采集堆栈快照...");
                    pthread_kill(g_astra_th, SIGUSR2);
                }
            }
            sleep(1);
        } else {
            uint64_t now_after = g5_msec_now();
            unsigned wait_ms = pending_touch ? 24u : (now_after < active_until_ms ? 35u : 180u);
            g5_touch_wait_ms(wait_ms);
        }
    }
    return NULL;
}

#endif /* !ZVE10_REAL_DEVICE */
#endif /* G4HOST_TARGET_QEMU_PHASE_DRIVER */

