#ifndef G4HOST_BRIDGE_EXTRAS_H
#define G4HOST_BRIDGE_EXTRAS_H

/* =========================================================================
 * g4host_bridge_extras.h —— Phase 3 扩展聚合入口（多语言/真实电量%/LCD VPH 校色）
 * ========================================================================= */

#include <time.h>
#include "g4host_bridge_lang.h"
#include "g4host_bridge_batt.h"
#include "g4host_bridge_lcd_cal.h"

static inline uint64_t g4extras_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000l);
}

static inline int g4extras_get_yap_grain(void)
{
#ifdef G4HOST_ASTRA_CONFIG_H
    int v = g4astra_cfg_get_yap_grain();
    return (v < 0) ? 0 : (v > 4 ? 4 : v);
#else
    return 0;
#endif
}

static inline void g4extras_set_yap_grain(int lv)
{
    int v = (lv < 0) ? 0 : (lv > 4 ? 4 : lv);
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_yap_grain(v);
    (void)g4astra_cfg_persist_key_to_internal("yap_grain", v);
#endif
#ifdef G4HOST_BRIDGE_ISP_LIRO_H
    (void)g4liro_apply_yap_grain((uint8_t)v);
#endif
}

static inline int g4extras_get_lcd_cal_preset(void)
{
#ifdef G4HOST_ASTRA_CONFIG_H
    int v = g4astra_cfg_get_lcd_cal_preset();
    return (v < 0) ? 0 : (v > 5 ? 5 : v);
#else
    return 0;
#endif
}

static inline void g4extras_set_lcd_cal_preset(int preset)
{
    int p = (preset < 0) ? 0 : (preset > 5 ? 5 : preset);
    int t = 0;
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_lcd_cal_preset(p);
    t = g4astra_cfg_get_lcd_cal_temp();
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_preset", p);
#endif
    g4cal_set_config((uint32_t)p, (int32_t)t);
    (void)g4cal_apply_now(g4extras_now_ms());
}

static inline int g4extras_get_lcd_cal_temp_idx(void)
{
    int t = 0;
#ifdef G4HOST_ASTRA_CONFIG_H
    t = g4astra_cfg_get_lcd_cal_temp();
#endif
    return (t <= -10) ? 0 : ((t >= 10) ? 6 : (int)((t + 14) / 4));
}

static inline void g4extras_set_lcd_cal_temp_idx(int idx)
{
    int k = (idx < 0) ? 0 : (idx > 6 ? 6 : idx);
    int t = (k - 3) * 4;
    int p = 0;
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_lcd_cal_temp(t);
    p = g4astra_cfg_get_lcd_cal_preset();
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_temp", t);
#endif
    g4cal_set_config((uint32_t)p, (int32_t)t);
    (void)g4cal_apply_now(g4extras_now_ms());
}

static inline int g4extras_get_lut_grp_cnt(void)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_grp_cnt();
#else
    return 1;
#endif
}

static inline int g4extras_get_lut_grp(void)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_cur_grp();
#else
    return 0;
#endif
}

static inline void g4extras_set_lut_grp(int grp)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    (void)g4liro_pack_set_group(grp);
#else
    (void)grp;
#endif
}

static inline const char *g4extras_get_lut_grp_name(int grp)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_grp_name(grp);
#else
    return (grp == 0) ? "原厂五代创意外观" : "未加载滤镜包";
#endif
}

static inline int g4extras_get_lut_look_cnt(int grp)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_look_cnt(grp);
#else
    (void)grp;
    return 12;
#endif
}

static inline int g4extras_get_lut_look(void)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_cur_look();
#else
    return 0;
#endif
}

static inline void g4extras_set_lut_look(int look_1based)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    (void)g4liro_pack_set_look(look_1based);
#else
    (void)look_1based;
#endif
}

static inline const char *g4extras_get_lut_look_name(int grp, int idx_0based)
{
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    return g4liro_pack_get_look_name(grp, idx_0based);
#else
    (void)grp;
    (void)idx_0based;
    return "未加载滤镜";
#endif
}

static inline void g4extras_reset_defaults(void)
{
    g4extras_set_yap_grain(0);
#ifdef G4HOST_BRIDGE_ISP_LIRO_PACKS_H
    (void)g4liro_pack_set_look(0);
    (void)g4liro_pack_set_group(0);
#endif
#ifdef G4HOST_ASTRA_CONFIG_H
    g4astra_cfg_set_lcd_cal_preset(0);
    g4astra_cfg_set_lcd_cal_temp(0);
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_preset", 0);
    (void)g4astra_cfg_persist_key_to_internal("lcd_cal_temp", 0);
#endif
    g4cal_set_config(0u, 0);
    (void)g4cal_apply_now(g4extras_now_ms());
#ifdef G4HOST_BRIDGE_INPUT_H
    g4input_tp_cal_reset_default();
#endif
}

static inline void g4extras_install_hooks(
    uintptr_t app_base, int enable_batt_pct, int lcd_preset, int lcd_temp)
{
    g4lang_install_hooks(app_base);
    g4batt_install_hooks(app_base, enable_batt_pct);
    g4cal_set_config((uint32_t)lcd_preset, (int32_t)lcd_temp);
#ifdef G4HOST_BRIDGE_MENU_H
    (void)g4menu_patch_iso_ui_masks(app_base);
    (void)g4menu_install_fl23_look_ui(app_base);
#endif
}

#endif /* G4HOST_BRIDGE_EXTRAS_H */
