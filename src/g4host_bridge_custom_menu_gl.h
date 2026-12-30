#ifndef G4HOST_BRIDGE_CUSTOM_MENU_GL_H
#define G4HOST_BRIDGE_CUSTOM_MENU_GL_H

/* Astra 内置自定义菜单的 GLES 叠加后端（无外挂 so）。
 * - 只在 libOb5 渲染器虚表槽 +0x3c（drawFramebuffer 提交前）包一层；
 * - 菜单关闭时仅执行一次 open 判断后调用原槽，零 GL/零内存写；
 * - 菜单打开时把 640x480 RGBA4444 软件缓冲上传为纹理并画一个全屏 quad；
 * - 仅在软件缓冲变化时上传纹理，静态页面每帧只有 1 次 quad 绘制。 */

#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include "g4host_bridge_custom_menu.h"
#include "g4host_bridge_custom_menu_render.h"

typedef uint32_t g4cm_gl_enum_t;
typedef uint32_t g4cm_gl_uint_t;
typedef int32_t  g4cm_gl_int_t;
typedef int32_t  g4cm_gl_size_t;
typedef uint8_t  g4cm_gl_bool_t;

typedef struct {
    uint32_t (*get_error)(void);
    void (*get_integerv)(g4cm_gl_enum_t, g4cm_gl_int_t *);
    g4cm_gl_bool_t (*is_enabled)(g4cm_gl_enum_t);
    const char *(*get_string)(g4cm_gl_enum_t);
    void (*active_texture)(g4cm_gl_enum_t);
    void (*use_program)(g4cm_gl_uint_t);
    g4cm_gl_uint_t (*create_shader)(g4cm_gl_enum_t);
    void (*shader_source)(g4cm_gl_uint_t, g4cm_gl_size_t, const char *const *, const g4cm_gl_int_t *);
    void (*compile_shader)(g4cm_gl_uint_t);
    void (*get_shaderiv)(g4cm_gl_uint_t, g4cm_gl_enum_t, g4cm_gl_int_t *);
    void (*get_shader_info_log)(g4cm_gl_uint_t, g4cm_gl_size_t, g4cm_gl_size_t *, char *);
    void (*get_shader_source)(g4cm_gl_uint_t, g4cm_gl_size_t, g4cm_gl_size_t *, char *);
    g4cm_gl_uint_t (*create_program)(void);
    void (*attach_shader)(g4cm_gl_uint_t, g4cm_gl_uint_t);
    void (*link_program)(g4cm_gl_uint_t);
    void (*get_programiv)(g4cm_gl_uint_t, g4cm_gl_enum_t, g4cm_gl_int_t *);
    void (*get_program_info_log)(g4cm_gl_uint_t, g4cm_gl_size_t, g4cm_gl_size_t *, char *);
    g4cm_gl_int_t (*get_attrib_location)(g4cm_gl_uint_t, const char *);
    g4cm_gl_int_t (*get_uniform_location)(g4cm_gl_uint_t, const char *);
    void (*uniform2f)(g4cm_gl_int_t, float, float);
    void (*uniform1i)(g4cm_gl_int_t, g4cm_gl_int_t);
    void (*vertex_attrib_pointer)(g4cm_gl_uint_t, g4cm_gl_int_t, g4cm_gl_enum_t, g4cm_gl_bool_t, g4cm_gl_size_t, const void *);
    void (*enable_vertex_attrib_array)(g4cm_gl_uint_t);
    void (*gen_textures)(g4cm_gl_size_t, g4cm_gl_uint_t *);
    void (*bind_texture)(g4cm_gl_enum_t, g4cm_gl_uint_t);
    void (*tex_parameteri)(g4cm_gl_enum_t, g4cm_gl_enum_t, g4cm_gl_int_t);
    void (*tex_image_2d)(g4cm_gl_enum_t, g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_int_t,
                         g4cm_gl_int_t, g4cm_gl_enum_t, g4cm_gl_enum_t, const void *);
    void (*tex_sub_image_2d)(g4cm_gl_enum_t, g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_int_t,
                             g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_enum_t, g4cm_gl_enum_t, const void *);
    void (*bind_buffer)(g4cm_gl_enum_t, g4cm_gl_uint_t);
    void (*clear)(uint32_t);
    void (*clear_color)(float, float, float, float);
    void (*blend_func)(g4cm_gl_enum_t, g4cm_gl_enum_t);
    void (*blend_func_separate)(g4cm_gl_enum_t, g4cm_gl_enum_t, g4cm_gl_enum_t, g4cm_gl_enum_t);
    void (*enable)(g4cm_gl_enum_t);
    void (*disable)(g4cm_gl_enum_t);
    void (*viewport)(g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_int_t);
    void (*scissor)(g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_int_t, g4cm_gl_int_t);
    void (*draw_arrays)(g4cm_gl_enum_t, g4cm_gl_int_t, g4cm_gl_int_t);
    void (*flush)(void);
    void (*finish)(void);
} g4cm_gl_api_t;

static g4cm_gl_api_t g_g4cm_gl;
static uintptr_t g_g4cm_gl_ob5_base = 0u;
static int (*g_g4cm_gl_orig_slot3c)(int, int, int, int) = NULL;
static int g_g4cm_gl_installed = 0;
static uintptr_t g_g4cm_gl_pending_base = 0u;
static uint32_t g_g4cm_gl_install_tries = 0u;
static int g_g4cm_gl_sd_checked = 0;
static int g_g4cm_gl_sd_ok = 0;
static uint32_t g_g4cm_gl_sd_wait_frames = 0u;

/* 非阻塞 SD 介质存在检测：优先看只读挂载；否则读 sysfs 块设备容量（>0 表示卡在）。
 * 卡物理拔出时 sysfs 设备/容量消失，不会像 /dev 节点那样残留。 */
static inline int g4cm_sd_boot_safe(void)
{
    if (g4astra_sd_is_mounted_raw()) return 1;
    int fd = open("/sys/block/mmca10/size", O_RDONLY);
    if (fd < 0) return 0;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1u);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    unsigned long long sectors = 0ULL;
    for (ssize_t i = 0; i < n && buf[i] >= '0' && buf[i] <= '9'; ++i) {
        sectors = sectors * 10ULL + (unsigned long long)(buf[i] - '0');
    }
    return sectors > 0ULL;
}
static int g_g4cm_gl_ready = 0;
static int g_g4cm_gl_failed = 0;
static int g_g4cm_gl_logged_first = 0;
static g4cm_gl_uint_t g_g4cm_gl_program = 0u;
static g4cm_gl_uint_t g_g4cm_gl_texture = 0u;
static g4cm_gl_int_t g_g4cm_gl_a_pos = -1;
static g4cm_gl_int_t g_g4cm_gl_a_color = -1;
static g4cm_gl_int_t g_g4cm_gl_a_uv = -1;
static g4cm_gl_int_t g_g4cm_gl_a_m0 = -1;
static g4cm_gl_int_t g_g4cm_gl_a_m1 = -1;
static g4cm_gl_int_t g_g4cm_gl_u_tex = -1;
static g4cm_gl_int_t g_g4cm_gl_u_inv_screen = -1;
static int g_g4cm_gl_tex_uploaded = 0;
static uint32_t g_g4cm_gl_draw_count = 0u;
static int g_g4cm_gl_native_program = 0;

static uint64_t g4cm_now_us(void)
{
    struct timespec ts;
    ts.tv_sec = 0; ts.tv_nsec = 0;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

#define G4CM_GL_API_LOAD(field, off) g_g4cm_gl.field = (void *)(g_g4cm_gl_ob5_base + (uintptr_t)(off) | 1u)

static void g4cm_gl_load_api(void)
{
    G4CM_GL_API_LOAD(get_error, 0x16ac90u);
    G4CM_GL_API_LOAD(get_integerv, 0x16a7d0u);
    G4CM_GL_API_LOAD(is_enabled, 0x169880u);
    G4CM_GL_API_LOAD(get_string, 0x16a100u);
    G4CM_GL_API_LOAD(active_texture, 0x16deb0u);
    G4CM_GL_API_LOAD(use_program, 0x167590u);
    G4CM_GL_API_LOAD(create_shader, 0x16cab0u);
    G4CM_GL_API_LOAD(shader_source, 0x168c80u);
    G4CM_GL_API_LOAD(compile_shader, 0x16d0c0u);
    G4CM_GL_API_LOAD(get_shaderiv, 0x16a410u);
    G4CM_GL_API_LOAD(get_shader_info_log, 0x16a320u);
    G4CM_GL_API_LOAD(get_shader_source, 0x16a190u);
    G4CM_GL_API_LOAD(create_program, 0x16cbb0u);
    G4CM_GL_API_LOAD(attach_shader, 0x16dda0u);
    G4CM_GL_API_LOAD(link_program, 0x1692e0u);
    G4CM_GL_API_LOAD(get_programiv, 0x16a6e0u);
    G4CM_GL_API_LOAD(get_program_info_log, 0x16a5f0u);
    G4CM_GL_API_LOAD(get_attrib_location, 0x16afa0u);
    G4CM_GL_API_LOAD(get_uniform_location, 0x169ca0u);
    G4CM_GL_API_LOAD(uniform2f, 0x167fc0u);
    G4CM_GL_API_LOAD(uniform1i, 0x168120u);
    G4CM_GL_API_LOAD(vertex_attrib_pointer, 0x166f80u);
    G4CM_GL_API_LOAD(enable_vertex_attrib_array, 0x16be00u);
    G4CM_GL_API_LOAD(gen_textures, 0x16b3b0u);
    G4CM_GL_API_LOAD(bind_texture, 0x16d9a0u);
    G4CM_GL_API_LOAD(tex_parameteri, 0x1684b0u);
    G4CM_GL_API_LOAD(tex_image_2d, 0x168780u);
    G4CM_GL_API_LOAD(tex_sub_image_2d, 0x1682f0u);
    G4CM_GL_API_LOAD(bind_buffer, 0x16dc20u);
    G4CM_GL_API_LOAD(clear, 0x16d400u);
    G4CM_GL_API_LOAD(clear_color, 0x16d360u);
    G4CM_GL_API_LOAD(blend_func, 0x16d750u);
    G4CM_GL_API_LOAD(blend_func_separate, 0x16d6b0u);
    G4CM_GL_API_LOAD(enable, 0x16be90u);
    G4CM_GL_API_LOAD(disable, 0x16c100u);
    G4CM_GL_API_LOAD(viewport, 0x166ee0u);
    G4CM_GL_API_LOAD(scissor, 0x168e70u);
    G4CM_GL_API_LOAD(draw_arrays, 0x16bfc0u);
    G4CM_GL_API_LOAD(flush, 0x16baa0u);
    G4CM_GL_API_LOAD(finish, 0x16bc50u);
}

static int g4cm_gl_init_resources(void)
{
    static const char vs_src[] =
        "attribute vec3 inPosition;\n"
        " attribute vec4 inColor;\n"
        " attribute vec2 inUV;\n"
        " attribute vec3 mtxL2W_0;\n"
        " attribute vec3 mtxL2W_1;\n"
        " varying vec4 varColor;\n"
        " varying vec2 varUV;\n"
        " uniform vec2 invScreenSize;\n"
        " void main()\n"
        " {\n"
        "    gl_Position.x = dot(inPosition, mtxL2W_0);\n"
        "    gl_Position.y = dot(inPosition, mtxL2W_1);\n"
        "    gl_Position.xy *= invScreenSize;\n"
        "    gl_Position.xy = gl_Position.xy * 2.0 - 1.0;\n"
        "    gl_Position.y *= -1.0;\n"
        "    gl_Position.w = 1.0;\n"
        "    varColor = inColor;\n"
        "    varUV = inUV;\n"
        " }\n";
    static const char fs_src[] =
        "varying vec2 varUV;\n"
        " uniform sampler2D tex;\n"
        " void main()\n"
        " {\n"
        "    gl_FragColor = texture2D(tex, varUV);\n"
        " }\n";
    const char *vsrc = vs_src;
    const char *fsrc = fs_src;
    g4cm_gl_uint_t vs, fs, prog;
    g4cm_gl_int_t ok = 0;
    const char *gl_ver = g_g4cm_gl.get_string(0x1F02u); /* GL_VERSION */
    const char *gl_vendor = g_g4cm_gl.get_string(0x1F00u);
    const char *gl_renderer = g_g4cm_gl.get_string(0x1F01u);
    const char *glsl_ver = g_g4cm_gl.get_string(0x8B8Cu); /* GL_SHADING_LANGUAGE_VERSION */
    logf_("G4CM_GL: context version=%s vendor=%s renderer=%s glsl=%s",
          gl_ver ? gl_ver : "(null)", gl_vendor ? gl_vendor : "(null)",
          gl_renderer ? gl_renderer : "(null)", glsl_ver ? glsl_ver : "(null)");

    vs = g_g4cm_gl.create_shader(0x8B31u); /* GL_VERTEX_SHADER */
    fs = g_g4cm_gl.create_shader(0x8B30u); /* GL_FRAGMENT_SHADER */
    logf_("G4CM_GL: create_shader vs=%u fs=%u err=0x%x", vs, fs, g_g4cm_gl.get_error());
    if (!vs || !fs) { logf_("G4CM_GL: create_shader failed vs=%u fs=%u", vs, fs); return 0; }
    g_g4cm_gl.shader_source(vs, 1, &vsrc, NULL);
    {
        char rbuf[256]; g4cm_gl_size_t rlen = 0;
        memset(rbuf, 0, sizeof(rbuf));
        g_g4cm_gl.get_shader_source(vs, sizeof(rbuf) - 1u, &rlen, rbuf);
        logf_("G4CM_GL: shader_source readback len=%u src=%s", (unsigned)rlen, rbuf);
    }
    g_g4cm_gl.compile_shader(vs);
    logf_("G4CM_GL: vertex compile done err=0x%x", g_g4cm_gl.get_error());
    ok = 0; g_g4cm_gl.get_shaderiv(vs, 0x8B81u, &ok); /* GL_COMPILE_STATUS */
    if (!ok) {
        char info[512]; g4cm_gl_size_t ilen = 0;
        memset(info, 0, sizeof(info));
        g_g4cm_gl.get_shader_info_log(vs, sizeof(info) - 1u, &ilen, info);
        logf_("G4CM_GL: vertex shader compile failed ok=%d err=0x%x len=%u info=%s",
              ok, g_g4cm_gl.get_error(), (unsigned)ilen, info);
        return 0;
    }
    g_g4cm_gl.shader_source(fs, 1, &fsrc, NULL);
    logf_("G4CM_GL: fragment shader_source done err=0x%x", g_g4cm_gl.get_error());
    g_g4cm_gl.compile_shader(fs);
    logf_("G4CM_GL: fragment compile done err=0x%x", g_g4cm_gl.get_error());
    ok = 0; g_g4cm_gl.get_shaderiv(fs, 0x8B81u, &ok);
    if (!ok) {
        char info[512]; g4cm_gl_size_t ilen = 0;
        memset(info, 0, sizeof(info));
        g_g4cm_gl.get_shader_info_log(fs, sizeof(info) - 1u, &ilen, info);
        logf_("G4CM_GL: fragment shader compile failed ok=%d err=0x%x len=%u info=%s",
              ok, g_g4cm_gl.get_error(), (unsigned)ilen, info);
        return 0;
    }
    prog = g_g4cm_gl.create_program();
    if (!prog) { logf_("G4CM_GL: create_program failed"); return 0; }
    g_g4cm_gl.attach_shader(prog, vs);
    g_g4cm_gl.attach_shader(prog, fs);
    g_g4cm_gl.link_program(prog);
    ok = 0; g_g4cm_gl.get_programiv(prog, 0x8B82u, &ok); /* GL_LINK_STATUS */
    if (!ok) {
        char info[512]; g4cm_gl_size_t ilen = 0;
        memset(info, 0, sizeof(info));
        g_g4cm_gl.get_program_info_log(prog, sizeof(info) - 1u, &ilen, info);
        logf_("G4CM_GL: program link failed ok=%d err=0x%x len=%u info=%s",
              ok, g_g4cm_gl.get_error(), (unsigned)ilen, info);
        return 0;
    }
    g_g4cm_gl_program = prog;
    g_g4cm_gl_a_pos = g_g4cm_gl.get_attrib_location(prog, "inPosition");
    g_g4cm_gl_a_color = g_g4cm_gl.get_attrib_location(prog, "inColor");
    g_g4cm_gl_a_uv = g_g4cm_gl.get_attrib_location(prog, "inUV");
    g_g4cm_gl_a_m0 = g_g4cm_gl.get_attrib_location(prog, "mtxL2W_0");
    g_g4cm_gl_a_m1 = g_g4cm_gl.get_attrib_location(prog, "mtxL2W_1");
    g_g4cm_gl_u_tex = g_g4cm_gl.get_uniform_location(prog, "tex");
    g_g4cm_gl_u_inv_screen = g_g4cm_gl.get_uniform_location(prog, "invScreenSize");
    if (g_g4cm_gl_a_pos < 0 || g_g4cm_gl_a_color < 0 || g_g4cm_gl_a_uv < 0 ||
        g_g4cm_gl_a_m0 < 0 || g_g4cm_gl_a_m1 < 0 || g_g4cm_gl_u_inv_screen < 0) {
        logf_("G4CM_GL: attrib/uniform lookup failed pos=%d color=%d uv=%d m0=%d m1=%d inv=%d",
              g_g4cm_gl_a_pos, g_g4cm_gl_a_color, g_g4cm_gl_a_uv,
              g_g4cm_gl_a_m0, g_g4cm_gl_a_m1, g_g4cm_gl_u_inv_screen);
        return 0;
    }
    g_g4cm_gl.gen_textures(1, &g_g4cm_gl_texture);
    if (!g_g4cm_gl_texture) { logf_("G4CM_GL: gen_textures failed"); return 0; }
    logf_("G4CM_GL: initialized prog=%u tex=%u pos=%d color=%d uv=%d m0=%d m1=%d inv=%d texloc=%d",
          g_g4cm_gl_program, g_g4cm_gl_texture, g_g4cm_gl_a_pos, g_g4cm_gl_a_color,
          g_g4cm_gl_a_uv, g_g4cm_gl_a_m0, g_g4cm_gl_a_m1, g_g4cm_gl_u_inv_screen, g_g4cm_gl_u_tex);
    g_g4cm_gl_tex_uploaded = 0;
    g_g4cm_gl_native_program = 0;
    return 1;
}

/* DMP 运行时 GLSL 编译器在本机返回 "Compile failed. Cause unknown"。
 * 复用 libOb5 当前已链接好的原生 sprite program（属性/统一变量名与其内嵌源码一致），
 * 只替换纹理/顶点数据，不再调用编译接口。 */
static int g4cm_gl_init_from_current_program(g4cm_gl_uint_t prog)
{
    if (!prog) return 0;
    g4cm_gl_int_t pos = g_g4cm_gl.get_attrib_location(prog, "inPosition");
    g4cm_gl_int_t color = g_g4cm_gl.get_attrib_location(prog, "inColor");
    g4cm_gl_int_t uv = g_g4cm_gl.get_attrib_location(prog, "inUV");
    g4cm_gl_int_t m0 = g_g4cm_gl.get_attrib_location(prog, "mtxL2W_0");
    g4cm_gl_int_t m1 = g_g4cm_gl.get_attrib_location(prog, "mtxL2W_1");
    g4cm_gl_int_t inv = g_g4cm_gl.get_uniform_location(prog, "invScreenSize");
    g4cm_gl_int_t texloc = g_g4cm_gl.get_uniform_location(prog, "tex");
    if (texloc < 0) texloc = g_g4cm_gl.get_uniform_location(prog, "tex_0");
    logf_("G4CM_GL: reuse native program=%u pos=%d color=%d uv=%d m0=%d m1=%d inv=%d tex=%d",
          prog, pos, color, uv, m0, m1, inv, texloc);
    if (pos < 0 || uv < 0 || m0 < 0 || m1 < 0) return 0;
    /* 该驱动/封装下 getUniformLocation 返回异常大值，不能用于 glUniform*；原生 program 的
     * invScreenSize 与 sampler 已由原生渲染器配置好，直接复用，不再改写 uniform。 */
    if (inv < 0 || inv > 1024) inv = -1;
    if (texloc < 0 || texloc > 1024) texloc = -1;
    g_g4cm_gl_program = prog;
    g_g4cm_gl_a_pos = pos;
    g_g4cm_gl_a_color = color;
    g_g4cm_gl_a_uv = uv;
    g_g4cm_gl_a_m0 = m0;
    g_g4cm_gl_a_m1 = m1;
    g_g4cm_gl_u_inv_screen = inv;
    g_g4cm_gl_u_tex = texloc;
    g_g4cm_gl.gen_textures(1, &g_g4cm_gl_texture);
    if (!g_g4cm_gl_texture) { logf_("G4CM_GL: gen_textures failed (native program reuse)"); return 0; }
    g_g4cm_gl_tex_uploaded = 0;
    g_g4cm_gl_native_program = 1;
    logf_("G4CM_GL: reusing native sprite program OK tex=%u", g_g4cm_gl_texture);
    return 1;
}

static void g4cm_gl_draw_overlay(void)
{
    /* 与 libOb5 内置 sprite shader 相同的属性布局：
     * pos3 + color4 + uv2 + mtxL2W_0(3) + mtxL2W_1(3) = 15 floats/vertex。 */
    static const float verts[60] = {
         0.0f,480.0f,0.0f, 1.0f,1.0f,1.0f,1.0f, 0.0f,1.0f, 1.0f,0.0f,0.0f, 0.0f,1.0f,0.0f,
       640.0f,480.0f,0.0f, 1.0f,1.0f,1.0f,1.0f, 1.0f,1.0f, 1.0f,0.0f,0.0f, 0.0f,1.0f,0.0f,
         0.0f,  0.0f,0.0f, 1.0f,1.0f,1.0f,1.0f, 0.0f,0.0f, 1.0f,0.0f,0.0f, 0.0f,1.0f,0.0f,
       640.0f,  0.0f,0.0f, 1.0f,1.0f,1.0f,1.0f, 1.0f,0.0f, 1.0f,0.0f,0.0f, 0.0f,1.0f,0.0f
    };
    if (g_g4cm_gl_failed) return;
    if (!g_g4cm_gl_ready) {
        g4cm_gl_load_api();
        g4cm_gl_int_t cur_prog = 0;
        g_g4cm_gl.get_integerv(0x8B8Du, &cur_prog); /* GL_CURRENT_PROGRAM */
        if (!g4cm_gl_init_from_current_program((g4cm_gl_uint_t)cur_prog)) {
            logf_("G4CM_GL: current native program not reusable; trying own shader compile");
            if (!g4cm_gl_init_resources()) { g_g4cm_gl_failed = 1; return; }
        }
        g_g4cm_gl_ready = 1;
    }
    g4cm_gl_int_t prev_prog = 0, prev_active = 0x84C0, prev_buf = 0;
    g4cm_gl_int_t prev_view[4] = {0,0,0,0};
    g4cm_gl_bool_t prev_blend = g_g4cm_gl.is_enabled(0x0BE2u);
    g4cm_gl_bool_t prev_depth = g_g4cm_gl.is_enabled(0x0B71u);
    g4cm_gl_bool_t prev_cull = g_g4cm_gl.is_enabled(0x0B44u);
    g4cm_gl_bool_t prev_scissor = g_g4cm_gl.is_enabled(0x0C11u);
    g4cm_gl_int_t prev_bsrc_rgb = 0, prev_bdst_rgb = 0, prev_bsrc_a = 0, prev_bdst_a = 0;
    if (prev_blend) {
        g_g4cm_gl.get_integerv(0x80C9u, &prev_bsrc_rgb); /* GL_BLEND_SRC_RGB */
        g_g4cm_gl.get_integerv(0x80C8u, &prev_bdst_rgb); /* GL_BLEND_DST_RGB */
        g_g4cm_gl.get_integerv(0x80CBu, &prev_bsrc_a);   /* GL_BLEND_SRC_ALPHA */
        g_g4cm_gl.get_integerv(0x80CAu, &prev_bdst_a);   /* GL_BLEND_DST_ALPHA */
    }
    g_g4cm_gl.get_integerv(0x8B8Du, &prev_prog);   /* GL_CURRENT_PROGRAM */
    g_g4cm_gl.get_integerv(0x84E0u, &prev_active); /* GL_ACTIVE_TEXTURE */
    g_g4cm_gl.get_integerv(0x0BA2u, prev_view);    /* GL_VIEWPORT */
    g_g4cm_gl.get_integerv(0x8894u, &prev_buf);    /* GL_ARRAY_BUFFER_BINDING */
    g_g4cm_gl.active_texture(0x84C0u);             /* GL_TEXTURE0 */
    g4cm_gl_int_t prev_tex = 0;
    g_g4cm_gl.get_integerv(0x8069u, &prev_tex);    /* GL_TEXTURE_BINDING_2D */

    g_g4cm_gl.use_program(g_g4cm_gl_program);
    if (!g_g4cm_gl_native_program && g_g4cm_gl_u_inv_screen >= 0) {
        g_g4cm_gl.uniform2f(g_g4cm_gl_u_inv_screen, 1.0f / (float)G4CM_W, 1.0f / (float)G4CM_H);
    }
    g_g4cm_gl.bind_texture(0x0DE1u, g_g4cm_gl_texture);
    if (!g_g4cm_gl_tex_uploaded) {
        g_g4cm_gl.tex_parameteri(0x0DE1u, 0x2801u, 0x2600u); /* MIN_FILTER, NEAREST */
        g_g4cm_gl.tex_parameteri(0x0DE1u, 0x2800u, 0x2600u); /* MAG_FILTER, NEAREST */
        g_g4cm_gl.tex_parameteri(0x0DE1u, 0x2802u, 0x812Fu); /* WRAP_S, CLAMP_TO_EDGE */
        g_g4cm_gl.tex_parameteri(0x0DE1u, 0x2803u, 0x812Fu); /* WRAP_T, CLAMP_TO_EDGE */
        g_g4cm_gl.tex_image_2d(0x0DE1u, 0, 0x1908u, (g4cm_gl_int_t)G4CM_W, (g4cm_gl_int_t)G4CM_H, 0,
                               0x1908u, 0x8033u, g4custommenu_render_pixels());
        g_g4cm_gl_tex_uploaded = 1;
        g4custommenu_render_texture_clean();
        logf_("G4CM_GL: texture uploaded %ux%u RGBA4444", (unsigned)G4CM_W, (unsigned)G4CM_H);
    } else if (g4custommenu_render_texture_dirty()) {
        g_g4cm_gl.tex_sub_image_2d(0x0DE1u, 0, 0, 0, (g4cm_gl_int_t)G4CM_W, (g4cm_gl_int_t)G4CM_H,
                                   0x1908u, 0x8033u, g4custommenu_render_pixels());
        g4custommenu_render_texture_clean();
    }

    g_g4cm_gl.bind_buffer(0x8892u, 0u); /* GL_ARRAY_BUFFER=0 -> client arrays */
    g_g4cm_gl.viewport(0, 0, (g4cm_gl_int_t)G4CM_W, (g4cm_gl_int_t)G4CM_H);
    g_g4cm_gl.disable(0x0B71u); /* GL_DEPTH_TEST */
    g_g4cm_gl.disable(0x0B44u); /* GL_CULL_FACE */
    g_g4cm_gl.disable(0x0C11u); /* GL_SCISSOR_TEST */
    g_g4cm_gl.enable(0x0BE2u);  /* GL_BLEND */
    g_g4cm_gl.blend_func(0x0302u, 0x0303u); /* SRC_ALPHA, ONE_MINUS_SRC_ALPHA */
    if (!g_g4cm_gl_native_program && g_g4cm_gl_u_tex >= 0) g_g4cm_gl.uniform1i(g_g4cm_gl_u_tex, 0);
    g_g4cm_gl.vertex_attrib_pointer((g4cm_gl_uint_t)g_g4cm_gl_a_pos, 3, 0x1406u, 0, 60, &verts[0]);
    if (g_g4cm_gl_a_color >= 0) {
        g_g4cm_gl.vertex_attrib_pointer((g4cm_gl_uint_t)g_g4cm_gl_a_color, 4, 0x1406u, 0, 60, &verts[3]);
        g_g4cm_gl.enable_vertex_attrib_array((g4cm_gl_uint_t)g_g4cm_gl_a_color);
    }
    g_g4cm_gl.vertex_attrib_pointer((g4cm_gl_uint_t)g_g4cm_gl_a_uv, 2, 0x1406u, 0, 60, &verts[7]);
    g_g4cm_gl.vertex_attrib_pointer((g4cm_gl_uint_t)g_g4cm_gl_a_m0, 3, 0x1406u, 0, 60, &verts[9]);
    g_g4cm_gl.vertex_attrib_pointer((g4cm_gl_uint_t)g_g4cm_gl_a_m1, 3, 0x1406u, 0, 60, &verts[12]);
    g_g4cm_gl.enable_vertex_attrib_array((g4cm_gl_uint_t)g_g4cm_gl_a_pos);
    g_g4cm_gl.enable_vertex_attrib_array((g4cm_gl_uint_t)g_g4cm_gl_a_uv);
    g_g4cm_gl.enable_vertex_attrib_array((g4cm_gl_uint_t)g_g4cm_gl_a_m0);
    g_g4cm_gl.enable_vertex_attrib_array((g4cm_gl_uint_t)g_g4cm_gl_a_m1);
    g_g4cm_gl.draw_arrays(0x0005u, 0, 4); /* GL_TRIANGLE_STRIP */
    if (!g_g4cm_gl_logged_first) {
        g_g4cm_gl_logged_first = 1;
        logf_("G4CM_GL: first overlay quad drawn; glGetError=0x%x", g_g4cm_gl.get_error());
    }

    /* 恢复原程序/纹理/缓冲/viewport/活动纹理/混合开关，减少对原渲染器后续提交的影响 */
    g_g4cm_gl.bind_buffer(0x8892u, (g4cm_gl_uint_t)prev_buf);
    g_g4cm_gl.use_program((g4cm_gl_uint_t)prev_prog);
    g_g4cm_gl.viewport(prev_view[0], prev_view[1], prev_view[2], prev_view[3]);
    g_g4cm_gl.bind_texture(0x0DE1u, (g4cm_gl_uint_t)prev_tex);
    g_g4cm_gl.active_texture((g4cm_gl_enum_t)prev_active);
    if (prev_blend && prev_bsrc_rgb && prev_bdst_rgb) {
        g_g4cm_gl.blend_func_separate((g4cm_gl_enum_t)prev_bsrc_rgb, (g4cm_gl_enum_t)prev_bdst_rgb,
                                      (g4cm_gl_enum_t)(prev_bsrc_a ? prev_bsrc_a : prev_bsrc_rgb),
                                      (g4cm_gl_enum_t)(prev_bdst_a ? prev_bdst_a : prev_bdst_rgb));
    }
    if (prev_blend) g_g4cm_gl.enable(0x0BE2u);
    else g_g4cm_gl.disable(0x0BE2u);
    if (prev_depth) g_g4cm_gl.enable(0x0B71u); else g_g4cm_gl.disable(0x0B71u);
    if (prev_cull) g_g4cm_gl.enable(0x0B44u); else g_g4cm_gl.disable(0x0B44u);
    if (prev_scissor) g_g4cm_gl.enable(0x0C11u); else g_g4cm_gl.disable(0x0C11u);
}

static int g4cm_gl_slot3c(int a, int b, int c, int d)
{
    if (__atomic_load_n(&g_g4cm_gl_installed, __ATOMIC_ACQUIRE) != 0) {
        if (g4custommenu_is_open()) {
            uint64_t t0 = g4cm_now_us();
            uint64_t now = g5_msec_now();
            g4custommenu_tick(now);
            g4custommenu_render_update(now);
            g4cm_gl_draw_overlay();
            if (g_g4cm_gl_failed) {
                /* GLES 初始化失败：立即关闭自定义菜单并让原始渲染/触摸继续，避免吞触摸或空白模态 */
                logf_("G4CM_GL: overlay init failed; closing custom menu and falling back to native UI");
                g4custommenu_close();
                return g_g4cm_gl_orig_slot3c != NULL ? g_g4cm_gl_orig_slot3c(a, b, c, d) : 0;
            }
            uint64_t dt = g4cm_now_us() - t0;
            uint32_t n = __sync_add_and_fetch(&g_g4cm_gl_draw_count, 1u);
            if (n <= 8u || (n % 600u) == 0u) {
                logf_("G4CM_GL_FRAME #%u: draw+render+upload=%llu us (menu open)", n, (unsigned long long)dt);
            }
        }
    }
    if (g_g4cm_gl_orig_slot3c != NULL) {
        return g_g4cm_gl_orig_slot3c(a, b, c, d);
    }
    return 0;
}

static void g4custommenu_gl_try_install(void)
{
    if (g_g4cm_gl_installed || g_g4cm_gl_pending_base == 0u) return;
    if (!g_g4cm_gl_sd_checked) {
        if (!g4cm_sd_boot_safe()) {
            if (g_g4cm_gl_sd_wait_frames < 300u) {
                g_g4cm_gl_sd_wait_frames++;
                return;
            }
            g_g4cm_gl_sd_checked = 1;
            g_g4cm_gl_sd_ok = 0;
            g_g4cm_gl_pending_base = 0u;
            logf_("G4CM_SAFE: SD card not mounted after grace; custom menu/GL overlay disabled for boot safety");
            return;
        }
        g_g4cm_gl_sd_checked = 1;
        g_g4cm_gl_sd_ok = 1;
        logf_("G4CM_SAFE: SD card mounted; custom menu overlay allowed");
    }
    if (!g_g4cm_gl_sd_ok) return;
    uintptr_t ob5_base = g_g4cm_gl_pending_base;
    uintptr_t table_ptr_addr = ob5_base + 0x3c82d0u;
    uintptr_t table = *(volatile uintptr_t *)table_ptr_addr;
    if (table < 0x10000u || table >= 0xf0000000u) {
        if (g_g4cm_gl_install_tries == 0u || g_g4cm_gl_install_tries == 60u ||
            (g_g4cm_gl_install_tries % 600u) == 0u) {
            logf_("G4CM_GL: renderer table still zero/invalid (0x%lx at 0x%lx, try=%u); will retry",
                  (unsigned long)table, (unsigned long)table_ptr_addr, g_g4cm_gl_install_tries);
        }
        g_g4cm_gl_install_tries++;
        return;
    }
    uintptr_t *slot = (uintptr_t *)(table + 0x3cu);
    uintptr_t old_fn = *slot;
    if (old_fn < ob5_base || old_fn >= ob5_base + 0x3c8000u) {
        logf_("G4CM_GL: slot3c old=0x%lx not in libOb5 range; overlay disabled",
              (unsigned long)old_fn);
        return;
    }
    uintptr_t page = ((uintptr_t)slot) & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        logf_("G4CM_GL: mprotect RW failed errno=%d", errno);
        return;
    }
    g_g4cm_gl_ob5_base = ob5_base;
    g_g4cm_gl_orig_slot3c = (int (*)(int, int, int, int))old_fn;
    *slot = (uintptr_t)&g4cm_gl_slot3c;
    __builtin___clear_cache((char *)slot, (char *)slot + 4);
    /* 该渲染表页位于 libOb5 的 RW BSS/data 段（同页还有其他可写全局）；
     * 绝不能恢复为只读，否则后续写入同页其他变量会 SIGSEGV。 */
    (void)mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE);
    __atomic_store_n(&g_g4cm_gl_installed, 1, __ATOMIC_RELEASE);
    logf_("G4CM_GL: installed slot3c overlay wrapper after %u tries (old=0x%lx new=%p)",
          g_g4cm_gl_install_tries, (unsigned long)old_fn, (void *)&g4cm_gl_slot3c);
}

static void g4custommenu_gl_install(uintptr_t ob5_base)
{
    if (g_g4cm_gl_installed || g_g4cm_gl_pending_base != 0u || ob5_base == 0u) return;
    g_g4cm_gl_pending_base = ob5_base;
    g_g4cm_gl_install_tries = 0u;
    logf_("G4CM_GL: armed lazy slot3c install (base=0x%lx)", (unsigned long)ob5_base);
    g4custommenu_gl_try_install();
}

#endif /* G4HOST_BRIDGE_CUSTOM_MENU_GL_H */
