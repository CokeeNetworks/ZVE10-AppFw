# 可移植功能调研：ZVE10-Plugin 与 A6400-Extra-Menu

日期：2026-12-18（goal: goal-2dc82657…）
目的：评估 nolan2628/ZVE10-Plugin 与 PCIEARIA/A6400-Extra-Menu 有哪些功能适合移植到
Astra（ZV-E10 跑 ZV-1M2 五代 appFw）的 appFwBoot hook 体系。

## 0. 许可（先看）

| 项目 | 许可 | 能否直接抄代码 |
|---|---|---|
| nolan2628/ZVE10-Plugin | **GPL-3.0** | 可以（同 GPLv3，保留署名/许可） |
| PCIEARIA/A6400-Extra-Menu | **PolyForm Noncommercial 1.0.0** | **不可以**：非商业许可与 GPLv3 不兼容。只能参考"思路/技术点"，重写实现 |

## 1. 两项目概览

### ZVE10-Plugin（nolan2628，ZV-E10 4 代，GPLv3）
常驻 LD_PRELOAD 插件（libzve10plugin.so）+ 自建 LVGL 覆盖菜单（C1 键呼出）。
主要功能（README.en.md `Key Features`）：

- Film Color Filters & 2D Color Pad：78 个内置 zplook、9 轴实时调整、SD 热导入；
- 4.9K 超采样 / Full-FOV Binning 1080p / 3:2 Open Gate；
- Full Stock Menu、Fn、回放触控（其触摸外挂）；
- LCD-Only Display Calibration（机背屏校色，不影响成片）；
- Custom Shutter Sounds & Zoom Lever Remap（W/T 键 11 个自定义快捷键）；
- Framing Guides（12 种比例参考线、三分线）& 5GHz Wi-Fi 开关；
- Clean Overlay UI、拔卡/ ZVP_OFF 急停、Safe Reset。

### A6400-Extra-Menu（PCIEARIA，ILCE-6400 FW2.00，PolyForm NC）
无源码插件式（SMOD v2，/tmp_bt RAM-only）＋原生 Tab 7「模块」页面。
主要功能（README.zh-CN.md / docs/功能狀態.md）：

- 双重曝光 DoubleExp（5 种混合模式、40% 鬼影叠层）——重；
- 静音快门解锁 SilentShutterUnlock、静音快门；
- 胶片模拟 LUT（10 款内置胶片、7 槽微调、SD 18 格）；
- UI 60fps 加速 PerfFix、机背屏 60fps；
- DisplayCal 机背屏 5 档校色（VPH CCM）；
- 自定义 WAV 快门音（SD /SOUNDS）；
- 10-bit 4:2:2（cine422）、FastBoot、5GHz Wi-Fi、3×3 参考线等。

## 2. Astra 现状对照（已具备 / 候选）

已具备（不重复）：
- 创意外观 LIRO 12 档（ST..SE + FL2/FL3）与滑块 / SD ZVLOOK01 热换包；
- 静音模式（静音快门）菜单项、Cokee 阶段 3 自定义菜单项；
- NTSC/PAL 选择器、OOBE 向导、Wi-Fi MAC 桥接、ShotMark、连拍 Hi 修复、
  Vlog 实体键、180° 自拍旋转、安全模式防护、BLE/USB 伪装（Creators' App）。

候选（未做）：

| 候选 | 来源 | 难度 | 备注 |
|---|---|---|---|
| **UI 60fps** | A6400 PerfFix（理念） | 低 | 5 代 libOb5 对应字段已定位：`ux::wgtsys::WidgetSystem` 的 `[ws+0x4b0]`（`sys_getFrameStep` = (v+1)&0xff）。已实现 `g4menu_apply_ui60fps()`，待真机验证 |
| 5GHz Wi-Fi | ZVE10-Plugin / A6400 | 中 | 5 代 appFw 有 `BKID_APP_setting_wi_fi_frequency_band` (0x3ff)、`lib::backup_get_wi_fi_frequency_band_dst` 和 `WI_FI_FREQUENCY_BAND_AVAILABLE_2_4_GHZ_OR_5_GHZ` 等枚举；能否像 NTSC 那样用虚拟默认放出来待查 |
| LCD 校色 DisplayCal | 两者都有 | 中 | 需写 VPH CCM 寄存器；A6400 的寄存器地址不能照抄（不同机型也非 GPL），要自己反 5 代/4 代 |
| 自定义快门音（WAV） | ZVE10-Plugin / A6400 | 中 | 已有 avsystemsound 5→4 路径映射基础（`g4media_resolve_beep_sound_path`）|
| 4.9K 超采样 / Full-FOV Binning / 3:2 Open Gate | ZVE10-Plugin | 高 | 4 代（ZV-E10）机身管线专有，5 代 appFw 菜单/管线差异大 |
| Framing Guides（比例参考线） | ZVE10-Plugin | 高 | 该插件自带 LVGL 绘制层；Astra 无通用 overlay 绘图层 |
| 触控（Full Stock Menu/Fn touch） | ZVE10-Plugin | 高 | 与现 Astra 五代码触摸桥（libOb5 InfraTp）冲突面大 |
| 双重曝光 | A6400 | 高 | 需 hook MprIf::WriteStill、帧缓冲合成，重 |
| 10-bit 4:2:2 / FastBoot | A6400 | 中/高 | 依赖 4 代管线常量 |

## 3. 已落地的移植（代码）

### UI 60fps（A6400 PerfFix 概念 → 5 代 libOb5）

- 5 代 libOb5 符号：`_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceFU`(0x1057d1)，
  `_ZNK2ux6wgtsys12WidgetSystem16sys_getFrameStepFU`(0x10580f)：
  `return (*(uint8_t*)(ws+0x4b0) + 1) & 0xff`。
- 改法（`src/g4host_bridge_menu.h: g4menu_apply_ui60fps`）：
  `ws = sys_getInstance(); *(uint32_t*)(ws+0x4b0) = 0;` → 帧步进 1 = 60fps。
  在 `g4menu_install_hooks()` 里、dlclose(h_ob5) 前调用（受 SD `risky_on` 门控，和其它菜单 hook 一致）。
- 日志：`G4_MENU: UI60FPS WidgetSystem frame step %u -> 0 (60fps)`（只记前 2 次）。
- 状态：**已改，待真机验证**；编译/`pytest` 已过。
