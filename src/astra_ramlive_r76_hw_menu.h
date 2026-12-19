#ifndef ASTRA_RAMLIVE_R76_HW_MENU_H
#define ASTRA_RAMLIVE_R76_HW_MENU_H

/*
 * astra_ramlive_r76_hw_menu.h —— R76 恢复 ZV-E10 原生硬件隐藏菜单与自定义转盘/拨轮/按键闭环
 *
 * 这段代码证明什么：
 *   1. 经 appFw.so MenuTabTable (VMA 0x03902b40) 与机型硬件特征表簇 (0x0054e0b4..0x0054e728) 反汇编及真机
 *      crash.log (+0x1a690da fault=0x8) 实证：ZV-1M2 (*0x037e39ec==3, model_id==7) 在转盘构型表 0x02ceba44[3]
 *      为 2 (无控制转盘)，导致 scr7170_0001 (我的转盘设置) 与 scr0034_1001_dial (自定键/转盘页签) 命中未定义
 *      分支返回空表崩溃，且 0x011da2bc / 0x01840970 / 0x01842f30 按 model_id==7 查空表，0x007a82dc 等将后拨轮
 *      强制绑死在卡片机旧槽位 0x344；
 *   2. 纯内存将 0x02ceba44[3] 切为 3 (单右肩控制转盘 + 机背控制拨轮，对齐 ZV-E1 与 ZV-E10 物理双编码器)，将
 *      0x011da2bc / 0x01840970 / 0x01842f30 重定向至 model_id=5，并将 0x007a82dc / 0x007a8332 / 0x007a9f1e
 *      切至双转盘拨轮自定义槽位 (0x354/0x364)，同步解锁五表共 106 个原生硬件项并隐藏卡片机重复项。
 */

#ifdef ZVE10_RAMLIVE

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>
#include "astra_ramlive_r76_dial.h"

#define RL_R76_TAB0_OFF       0x03902b44u
#define RL_R76_TAB_STRIDE     0x00000fccu
#define RL_R76_GET_FUNC_OFF   0x011e5e59u
#define RL_R76_GET_SUB_OFF    0x011e58a1u
#define RL_R76_GET_ITEM_OFF   0x011e603du
#define RL_R76_GET_MAP4_OFF   0x011e61f9u
#define RL_R76_FUNC_SENT_OFF  0x0391bd58u
#define RL_R76_ITEM_SENT_OFF  0x0395485cu
#define RL_R76_MAP4_SENT_OFF  0x039354e8u
#define RL_R76_DASH_RES_ID    0x0200a0d7u

typedef const uint8_t *(*rl_r76_map_get_fn_t)(void *unused_self, uint32_t id);

static int rl_r76_always_sup(void)    { return 1; }
static int rl_r76_never_sup(void)     { return 0; }
static int rl_r76_not_inhibited(void) { return 0; }

static int rl_r76_unprot(uintptr_t addr, size_t len)
{
    if (!len || addr < 0x10000u || addr >= 0xc0000000u) return 0;
    uintptr_t p0 = addr & ~(uintptr_t)4095u, p1 = (addr + len - 1u) & ~(uintptr_t)4095u;
    return (mprotect((void *)p0, (size_t)((p1 - p0) + 4096u), PROT_READ | PROT_WRITE) == 0) ? 1 : 0;
}

static int rl_r76_write_v10(uintptr_t addr, uint8_t val)
{
    if (!rl_r76_unprot(addr, 10u)) return 0;
    memset((void *)addr, (int)val, 10u); return 1;
}

static int rl_r76_write_u32(uintptr_t addr, uint32_t val, int only_nz)
{
    if (addr < 0x10000u || addr >= 0xc0000000u || (only_nz && *(const volatile uint32_t *)addr == 0u) || !rl_r76_unprot(addr, 4u)) return 0;
    *(volatile uint32_t *)addr = val; return 1;
}

static inline const char *rl_r76_lookup_str(uint32_t res_id)
{
    static const char *const k_dial_titles[10] = {
        "控制转盘 (M模式)", "控制转盘 (P/A/S)", "控制拨轮 (M模式)", "控制拨轮 (P/A/S)",
        "我的转盘1 (转盘)", "我的转盘2 (转盘)", "我的转盘3 (转盘)",
        "我的转盘1 (拨轮)", "我的转盘2 (拨轮)", "我的转盘3 (拨轮)"
    };
    return (res_id >= 0x02ff2000u && res_id < 0x02ff200au) ? k_dial_titles[res_id - 0x02ff2000u] : NULL;
}

static uint32_t rl_r76_custom_title_res(uint32_t id)
{
    if (id == 0x02c7u || id == 0x02e8u) return 0x02ff2000u;
    if (id == 0x02c8u || id == 0x02e9u) return 0x02ff2001u;
    if (id == 0x02c9u || id == 0x02eau) return 0x02ff2002u;
    if (id == 0x02cau || id == 0x02ebu) return 0x02ff2003u;
    if (id >= 0x033eu && id <= 0x0340u) return 0x02ff2004u + (id - 0x033eu);
    if (id >= 0x034au && id <= 0x034cu) return 0x02ff2007u + (id - 0x034au);
    return 0u;
}

/* 返回: 1=解锁显示, 0=隐藏卡片机重复项, -1=保持原厂默认 */
static int rl_r76_target_vis(uint32_t parent_sub, uint32_t id)
{
    if (id == 0x02bcu || id == 0x02ddu || id == 0x0399u || id == 0x03bau) return 0;
    if (parent_sub == 0x0236u) return -1;
    switch (id) {
    case 0x008bu: case 0x008fu: case 0x0090u: case 0x0091u: case 0x0092u: case 0x0093u:
    case 0x00a7u: case 0x00a8u: case 0x00a9u: case 0x00aau: case 0x00abu:
    case 0x00d6u: case 0x00d9u: case 0x00dau: case 0x00dbu: case 0x00dcu:
    case 0x0100u: case 0x0102u: case 0x010cu: case 0x010eu: case 0x010fu:
    case 0x0118u: case 0x011cu: case 0x011du: case 0x0124u: case 0x0125u:
    case 0x0132u: case 0x0133u: case 0x0134u: case 0x0135u: case 0x0137u: case 0x0138u:
    case 0x0139u: case 0x013au: case 0x013cu: case 0x013du:
    case 0x0163u: case 0x0171u: case 0x017au: case 0x017bu:
    case 0x017fu: case 0x0183u: case 0x0184u: case 0x0185u: case 0x0186u:
    case 0x019cu: case 0x019du: case 0x019fu: case 0x01a1u: case 0x01a2u: case 0x01b4u: case 0x01c7u:
    case 0x01ffu: case 0x0205u:
    case 0x0246u: case 0x0247u: case 0x0238u: case 0x0249u: case 0x024au:
    case 0x023eu: case 0x023fu: case 0x0240u:
    case 0x0283u: case 0x0284u: case 0x0285u:
    case 0x02adu: case 0x02aeu: case 0x02afu: case 0x02b0u:
    case 0x02bbu:
    case 0x02bdu: case 0x02c7u: case 0x02c8u: case 0x02c9u: case 0x02cau:
    case 0x02cbu: case 0x02ccu: case 0x02d4u: case 0x02d5u: case 0x02d6u: case 0x02d7u:
    case 0x02dau: case 0x02dbu: case 0x02dcu:
    case 0x02deu: case 0x02e8u: case 0x02e9u: case 0x02eau: case 0x02ebu:
    case 0x02ecu: case 0x02edu: case 0x02f5u: case 0x02f6u: case 0x02f7u: case 0x02f8u:
    case 0x02fbu: case 0x02fcu: case 0x02fdu: case 0x0300u:
    case 0x0331u: case 0x0337u:
    case 0x033au: case 0x033eu: case 0x033fu: case 0x0340u: case 0x034au: case 0x034bu: case 0x034cu:
    case 0x034fu: case 0x0352u: case 0x0354u:
    case 0x0382u: case 0x0392u: case 0x039au: case 0x039bu:
    case 0x03b2u: case 0x03b6u: case 0x03b7u: case 0x03b9u:
        return 1;
    default:
        return -1;
    }
}

static int rl_r76_child_vis(uint32_t func_id, uint32_t cid)
{
    if (func_id == 0x010cu) return (cid == 0x034eu) ? 0 : 1;
    if (func_id == 0x010eu) return (cid == 0x0354u) ? 0 : 1;
    if (func_id == 0x0125u) return (cid == 0x03a2u || cid == 0x03a3u || cid == 0x03a5u || cid == 0x03a6u) ? 1 : 0;
    if (func_id == 0x01ffu) return (cid == 0x0832u || cid == 0x0833u) ? 1 : 0;
    if (func_id == 0x0238u) return (cid == 0x091eu || cid == 0x0921u || cid == 0x0922u) ? 1 : 0;
    if (func_id == 0x0331u) return (cid == 0x09bbu) ? 0 : 1;
    return 1;
}

static int rl_r76_patch_m4(uintptr_t m4p, uint8_t val, int keep_sup)
{
    if (!m4p || m4p < 0x10000u) return 0;
    int cnt = rl_r76_write_v10(m4p + 0x0eu, val);
    if (!keep_sup) cnt += rl_r76_write_u32(m4p + 0x28u, (uint32_t)(uintptr_t)(val ? rl_r76_always_sup : rl_r76_never_sup), 0);
    if (val == 1u) {
        cnt += rl_r76_write_u32(m4p + 0x2cu, (uint32_t)(uintptr_t)rl_r76_not_inhibited, 1);
        cnt += rl_r76_write_u32(m4p + 0x30u, (uint32_t)(uintptr_t)rl_r76_not_inhibited, 1);
    }
    return cnt;
}

static int rl_r76_patch_item(uintptr_t ip, uint8_t val)
{
    if (!ip || ip < 0x10000u) return 0;
    int is_dash = (*(const volatile uint32_t *)(ip + 0x04u) == RL_R76_DASH_RES_ID);
    int cnt = rl_r76_write_v10(ip + 0x1bu, val);
    if (!is_dash) cnt += rl_r76_write_u32(ip + 0x38u, (uint32_t)(uintptr_t)(val ? rl_r76_always_sup : rl_r76_never_sup), 0);
    if (val == 1u && !is_dash) {
        cnt += rl_r76_write_u32(ip + 0x5cu, (uint32_t)(uintptr_t)rl_r76_not_inhibited, 1);
        cnt += rl_r76_write_u32(ip + 0x60u, (uint32_t)(uintptr_t)rl_r76_not_inhibited, 1);
    }
    return cnt;
}

static int rl_r76_patch_func(uint32_t id, uintptr_t fp, uint8_t val,
                             rl_r76_map_get_fn_t gi, uintptr_t i_sent,
                             rl_r76_map_get_fn_t gm, uintptr_t m_sent)
{
    if (!fp || fp < 0x10000u) return 0;
    int cnt = rl_r76_write_v10(fp + 0x2bu, val);
    cnt += rl_r76_write_u32(fp + 0x4cu, (uint32_t)(uintptr_t)(val ? rl_r76_always_sup : rl_r76_never_sup), 0);
    if (val != 1u) return cnt;
    uint32_t tres = rl_r76_custom_title_res(id);
    if (tres) cnt += rl_r76_write_u32(fp + 0x00u, tres, 0);
    cnt += rl_r76_write_u32(fp + 0x68u, (uint32_t)(uintptr_t)rl_r76_not_inhibited, 1);
    cnt += rl_r76_write_u32(fp + 0x6cu, (uint32_t)(uintptr_t)rl_r76_not_inhibited, 1);
    uint32_t ch_cnt = *(const volatile uint32_t *)(fp + 0x38u);
    uintptr_t ch_p  = (uintptr_t)*(const volatile uint32_t *)(fp + 0x3cu);
    if (ch_p >= 0x10000u && ch_cnt > 0u && ch_cnt <= 64u) {
        for (uint32_t k = 0u; k < ch_cnt; ++k) {
            uintptr_t ip = ch_p + k * 0x70u;
            uint32_t cid = *(const volatile uint32_t *)ip;
            int is_dash  = (*(const volatile uint32_t *)(ip + 0x04u) == RL_R76_DASH_RES_ID);
            uint8_t cv   = (uint8_t)rl_r76_child_vis(id, cid);
            cnt += rl_r76_patch_item(ip, cv);
            uintptr_t mip = gi ? (uintptr_t)gi(NULL, cid) : 0u;
            if (mip && mip != i_sent && mip != ip) cnt += rl_r76_patch_item(mip, cv);
            uintptr_t m4c = gm ? (uintptr_t)gm(NULL, cid) : 0u;
            if (m4c && m4c != m_sent) cnt += rl_r76_patch_m4(m4c, cv, is_dash);
        }
    }
    return cnt;
}

static int rl_r76_patch_sub(uint32_t sub_id, uintptr_t sp, int sub_tv,
                            rl_r76_map_get_fn_t gf, uintptr_t f_sent,
                            rl_r76_map_get_fn_t gi, uintptr_t i_sent,
                            rl_r76_map_get_fn_t gm, uintptr_t m_sent)
{
    if (!sp || sp < 0x10000u) return 0;
    int cnt = 0;
    if (sub_tv >= 0) {
        cnt += rl_r76_write_v10(sp + 0x29u, (uint8_t)sub_tv);
        if (sub_tv == 1) {
            cnt += rl_r76_write_u32(sp + 0x1cu, (uint32_t)(uintptr_t)rl_r76_always_sup, 0);
            cnt += rl_r76_write_u32(sp + 0x24u, (uint32_t)(uintptr_t)rl_r76_not_inhibited, 1);
        }
    }
    uint32_t scnt = *(const volatile uint32_t *)(sp + 0x34u);
    if (scnt > 0u && scnt <= 40u) {
        for (uint32_t k = 0u; k < scnt; ++k) {
            uint32_t  sid = *(const volatile uint32_t *)(sp + 0x40u + k * 8u);
            uintptr_t sfp = (uintptr_t)*(const volatile uint32_t *)(sp + 0x44u + k * 8u);
            int sv = (sub_tv == 0) ? 0 : rl_r76_target_vis(sub_id, sid);
            if (sv < 0) continue;
            cnt += rl_r76_patch_func(sid, sfp, (uint8_t)sv, gi, i_sent, gm, m_sent);
            uintptr_t mfp = gf ? (uintptr_t)gf(NULL, sid) : 0u;
            if (mfp && mfp != f_sent && mfp != sfp) cnt += rl_r76_patch_func(sid, mfp, (uint8_t)sv, gi, i_sent, gm, m_sent);
            uintptr_t m4s = gm ? (uintptr_t)gm(NULL, sid) : 0u;
            if (m4s && m4s != m_sent) cnt += rl_r76_patch_m4(m4s, (uint8_t)sv, 0);
        }
    }
    return cnt;
}

static int rl_r76_apply_all(uintptr_t app_base, int query_maps)
{
    if (!app_base) return 0;
    rl_r76_map_get_fn_t gf = query_maps ? (rl_r76_map_get_fn_t)(app_base + RL_R76_GET_FUNC_OFF) : NULL;
    rl_r76_map_get_fn_t gs = query_maps ? (rl_r76_map_get_fn_t)(app_base + RL_R76_GET_SUB_OFF)  : NULL;
    rl_r76_map_get_fn_t gi = query_maps ? (rl_r76_map_get_fn_t)(app_base + RL_R76_GET_ITEM_OFF) : NULL;
    rl_r76_map_get_fn_t gm = query_maps ? (rl_r76_map_get_fn_t)(app_base + RL_R76_GET_MAP4_OFF) : NULL;
    uintptr_t f_sent = app_base + RL_R76_FUNC_SENT_OFF, i_sent = app_base + RL_R76_ITEM_SENT_OFF, m_sent = app_base + RL_R76_MAP4_SENT_OFF;
    int total = 0;
    for (uint32_t t = 2u; t < 8u; ++t) {
        uintptr_t tb   = app_base + RL_R76_TAB0_OFF + t * RL_R76_TAB_STRIDE;
        uint32_t  gcnt = *(const volatile uint32_t *)(tb + 0x08u);
        if (gcnt > 16u) continue;
        for (uint32_t g = 0u; g < gcnt; ++g) {
            uintptr_t gb   = tb + 0x0cu + g * 0x120u;
            uint32_t  icnt = *(const volatile uint32_t *)(gb + 0x08u);
            if (icnt > 26u) continue;
            for (uint32_t i = 0u; i < icnt; ++i) {
                uintptr_t ent = gb + 0x0cu + i * 12u;
                uint32_t  iid = *(const volatile uint32_t *)(ent + 0u);
                uintptr_t fp  = (uintptr_t)*(const volatile uint32_t *)(ent + 4u);
                uintptr_t sp  = (uintptr_t)*(const volatile uint32_t *)(ent + 8u);
                int tv = rl_r76_target_vis(0u, iid);
                if (fp && tv >= 0) {
                    total += rl_r76_patch_func(iid, fp, (uint8_t)tv, gi, i_sent, gm, m_sent);
                    uintptr_t mfp = gf ? (uintptr_t)gf(NULL, iid) : 0u;
                    if (mfp && mfp != f_sent && mfp != fp) total += rl_r76_patch_func(iid, mfp, (uint8_t)tv, gi, i_sent, gm, m_sent);
                    uintptr_t m4p = gm ? (uintptr_t)gm(NULL, iid) : 0u;
                    if (m4p && m4p != m_sent) total += rl_r76_patch_m4(m4p, (uint8_t)tv, 0);
                }
                if (sp) {
                    total += rl_r76_patch_sub(iid, sp, tv, gf, f_sent, gi, i_sent, gm, m_sent);
                    uintptr_t msp = (gs && tv >= 0) ? (uintptr_t)gs(NULL, iid) : 0u;
                    if (msp && msp != sp) total += rl_r76_patch_sub(iid, msp, tv, gf, f_sent, gi, i_sent, gm, m_sent);
                    uintptr_t m4s = (gm && tv >= 0) ? (uintptr_t)gm(NULL, iid) : 0u;
                    if (m4s && m4s != m_sent) total += rl_r76_patch_m4(m4s, (uint8_t)tv, 0);
                }
            }
        }
    }
    return total;
}

static inline int rl_r76_sync_hw_menu_maps(uintptr_t app_base) { return rl_r76_apply_all(app_base, 1); }

static inline void rl_r76_install_hw_menu(uintptr_t app_base)
{
    if (!app_base) return;
    rl_r76_patch_dial_model(app_base);
    int wr = rl_r76_apply_all(app_base, 0);
    logf_("RL_R76_HW_MENU_INIT: tab_writes=%d", wr);
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R76_HW_MENU_H */
