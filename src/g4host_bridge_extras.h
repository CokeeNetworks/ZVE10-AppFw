#ifndef G4HOST_BRIDGE_EXTRAS_H
#define G4HOST_BRIDGE_EXTRAS_H

/* =========================================================================
 * g4host_bridge_extras.h —— Phase 3 扩展聚合入口（多语言/真实电量%/LCD VPH 校色）
 * ========================================================================= */

#include "g4host_bridge_lang.h"
#include "g4host_bridge_batt.h"
#include "g4host_bridge_lcd_cal.h"

static inline void g4extras_install_hooks(
    uintptr_t app_base, int enable_batt_pct, int lcd_preset, int lcd_temp)
{
    g4lang_install_hooks(app_base);
    g4batt_install_hooks(app_base, enable_batt_pct);
    g4cal_set_config((uint32_t)lcd_preset, (int32_t)lcd_temp);
}

#endif /* G4HOST_BRIDGE_EXTRAS_H */
