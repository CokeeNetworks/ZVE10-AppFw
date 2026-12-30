# ZVE10-AppFw

**Sony ZV-E10（Gen 4）× Gen 5 ASTRA 开放固件增强项目**

**简体中文** | [English](README.en.md) | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md) | [更新日志 (CHANGELOG)](CHANGELOG.md)

> **CokeeNetworks/ZVE10-AppFw** 是一个面向开发者的社区持续维护开源固件增强工程，旨在将 **Sony ZV-1M2（Gen 5 ASTRA）** 的新版触控菜单 UI 与全套交互框架移植到 **Sony ZV-E10（Gen 4）** 硬件平台。本项目基于上游开源仓库 [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)（GNU GPLv3）独立演进，持续推进跨代协议逆向、真机稳定性修复与日常可用性增强。

<p>
  <img src="https://img.shields.io/badge/Audience-Developers%20Only-critical" height="20" alt="Audience: Developers Only">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" height="20" alt="License: GPLv3"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/stargazers"><img src="https://img.shields.io/github/stars/CokeeNetworks/ZVE10-AppFw?style=flat" height="20" alt="GitHub Stars"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/issues"><img src="https://img.shields.io/github/issues/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Issues"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/pulls"><img src="https://img.shields.io/github/issues-pr/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Pull Requests"></a>
  <a href="#赞助支持"><img src="https://img.shields.io/badge/Sponsor-Support%20Dev-ff69b4?logo=githubsponsors&logoColor=white" height="20" alt="Sponsor"></a>
</p>

> [!CAUTION]
> **仅面向开发者 · 严禁普通用户直接刷入（防变砖红线）**
> 本项目目前处于实验性工程研发阶段，**仅面向具备嵌入式 Linux、ARM 逆向、Fastboot/UART 硬件调试与救砖能力的开发者**。**严禁普通用户直接编译或向真机刷入固件**——分区基线不匹配、未复位保护计数或误写 `nflasha5` 的 `0x2C000` (`WBI1`) 扇区均会导致相机无法启动（硬变砖）。

> [!WARNING]
> **版权、免责与当前能力边界声明**
> 1. **零专有固件分发**：本仓库**不包含**任何索尼专有固件、分区镜像、共享库或 UI 资源（`appFw.so`、`libObj.so`、`nflasha15.bin` 等）。开发者需自行从合法拥有的设备或官方升级包提取基线至本地 `firmware/` 目录（已由 `.gitignore` 忽略）。
> 2. **保留非索尼开源/刷机载荷**：仓库仅包含非索尼的底层 Fastboot 刷机载荷（`tools/flash/stage2.bin`、`tools/flash/stage2_turbo_cmd25.bin`、`tools/flash/hardware/fastboot_zve10.bin`）与开源 `pmca` 组件（详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)）。
> 3. **已知功能边界（创意外观 / 自定义 LUT）**：
>    - **创意外观（`ST`/`PT`/`NT`/`VV`/`VV2`/`FL`/`FL2`/`FL3`/`IN`/`SH`/`BW`/`SE` 12 槽）与硬件胶片颗粒**：现已接入 **BIONZ X 4 管线 LIRO 硬件色彩引擎**（`creative_look_liro=1`，支持 128 帧休眠自愈、黑白实时矩阵同步、SD 卡 `ZPLOOK01`/`ZVLOOK01` 覆写与 YAP 五档硬件颗粒 `yap_grain`），同时保留 **`creative_look_pp=1`** 四代 Picture Profile（`PID 0x4066` 54B）作为回退通道（如需其他机型查表风格可参考 [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge)）。
>    - **自定义 User LUT / 流式样式**：除内置 SD 卡 `ZPLOOK01`/`ZVLOOK01` 槽位覆写外，完整训练/生成链路可配合 [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) 或 [hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10) 的 `.zplook` 研究参考。
> 4. **刷机前置备份**：执行任何真机写操作前，必须完整备份原厂 `nflasha15.bin`（`/usr`）与 `nflasha5.bin`（`WBI1`），并严格遵守 `0x2C000` 扇区保护规程。

> [!TIP]
> **Astra Flasher 跨平台桌面刷机与本机一键编译工具（推荐）**
> - **Windows / macOS / Linux 原生桌面版**（[tools/flasher_rs/](tools/flasher_rs/README.md) · [GitHub Releases 下载](https://github.com/CokeeNetworks/ZVE10-AppFw/releases)）：纯 Rust 零依赖原生程序（Windows 单文件 `.exe` / macOS Universal `.app` / Linux x64 `.tar.gz`，免 Python、零专有固件），默认离线安全启动并内置免责与使用指南；支持 **三平台 Wi-Fi 多网卡/ARP 全自动发现相机 IP**、有线 Fastboot（含 Pico 注入）、USB 开机模式部署 Agent；支持 **一键环境编译自检（实测 ARMv7 交叉编译）** 与 **纯本机一键拉取 GitHub 源码（或选本地目录 / `.zip` / `.so`）编译固件**（内置纯 Rust `ext2` 引擎免 WSL 直接生成 300 MiB 镜像并自动离线体检）；支持原厂防覆盖备份、独立修复 WBI1 与**清除 WBI1 前 512 字节**（3 项双重确认 + 写后回读校验）；支持**一键导出软件与相机日志并打包 `.zip`**。
> - **跨平台本机网页版**（[使用手册](docs/astra-flasher-guide.md)）：在仓库根目录运行 `python -IB tools/flasher/app.py`（Python 3.10+）。
> - **统一分支约定**：刷机软件与固件源码统一在 `dev`（开发）/ `main`（稳定）分支维护，推送 `flasher-v*` 标签由 GitHub Actions 自动构建发布 Windows / macOS / Linux 测试版与正式版。

---

## 真机实拍展示（拍照 / 录像 UI & 触控交互演示）

| 真机静态拍照触控主界面 | 真机录像 / CineVlog 触控界面 | 真机相册回放与触控缩放 (`Zoom I/O`) |
| :---: | :---: | :---: |
| ![真机静态拍照触控主界面](docs/assets/demo-shooting-still.jpg) | ![真机录像与 CineVlog 触控界面](docs/assets/demo-shooting-movie.jpg) | ![真机相册回放与触控缩放](docs/assets/demo-playback-touch.jpg) |

**真机触控交互实录（9 宫格相册点选 → 双击/手势缩放平移 → 拍照主界面 → 滑动切图）：**

<p align="center">
  <img src="docs/assets/demo-real-touch.gif" width="480" alt="ZV-E10 真机触控交互演示动图"><br>
  <sub>完整原画带音频演示视频：<a href="docs/assets/demo-real-touch.mp4"><code>docs/assets/demo-real-touch.mp4</code></a></sub>
</p>

---

## 真机功能矩阵与工程路线图

| 功能模块 | 当前状态 | 技术实现与关键结论 |
| :--- | :--- | :--- |
| **开机直入静态拍照 + 新触控 UI** | ✅ 真机已验证 | 通过 `0x01d6eb5a` 启动分支补丁与 `0x02cf1111` 钳位直入拍照模式，触控与竖向菜单稳定运行 |
| **静态拍照存盘（`DSC*.JPG`）** | ✅ 真机已验证 | 修复 `osal_msg_size` 池桶 `>=` 判据与 `NID 0x1006` Gen4→Gen5 `+0x20 B` 对齐偏移，`mpr::RecordStill` 返回 `mpr_err = 0` |
| **手动镜头无镜头释放快门** | ✅ 真机已验证 | `CamUserIf` 消息 `0x4074` 原地协议重写 + `0x4085 = 1` 解锁无镜头快门释放 |
| **曝光 / ISO / VDF / DISP 联锁与直方图** | ✅ 真机已验证 | VDF 透传无超时，曝光三要素、半按快门、`DISP_MODE_OPTION` 掩码及 DISP 实时直方图（`0x02cf0cb0`）正常联锁 |
| **连拍 `Hi` 崩溃修复与 `Hi+` (11fps)** | ✅ 真机已验证 | 拦截 `PID 0x401b` 将五代堆栈专用 `cap_mode=0x21` 改写为四代 `0x01` 消除 2 张后硬复位；`cont_hi_plus=1` 可选将菜单 `Hi` 升级为 ZV-E10 `Hi+`（11fps） |
| **静态照片回放预览、滑动防花屏与 516 张崩溃修复** | ✅ 真机已验证 | `6000×4000` 正常打开；修复 `~516` 张照片 `Fsys_Lock 0x10001` 崩溃与 `0x100f` 合成 ABI（`e9ba345`）；修复左右滑动切图花屏（`appFw:dmm_alloc_core` `0x64d -> 0x389(4)+0x50b3f(1)` 双池重映射 + `dmm_get_unit_size` 指针签名修复，`73c3f78`）；合入 `CondVar::wait_timed` 120ms 与 VDF 端口自愈、回放 SDF `0x0056000f` 防绿边、`ReceiveASync(Ex)` 350ms 封顶、AVBBC `signalLock::wait` 2.5s 封顶、`DecChangeSpeed`（`0x20->4B`）、`mcmn_log_record_string` 越界防护与 `PCM_OPEN_GUARD_DROP` |
| **五代 `0x02cf` 隔离设置持久化** | ✅ 真机已验证 | `/setting/astra/g5_backup.kv` 实现 `GBK5` + CRC32 + 500ms 异步合并防抖落盘（**绝不触碰原厂 `BACKUP.BIN`**） |
| **SD 卡热配置（`astra.ini`）与自动导日志** | ✅ 真机已验证 | 支持 **38 项**运行配置同步至 `/ASTRA/astra.ini`（EFCS、静音电子快门 `silent_shutter`、`cont_hi_plus`、`creative_look_liro`、`yap_grain`、`anti_flicker`、`lens_comp_auto`、`ui60_touch_opt`、`touch_fullscreen`、`wifi_5ghz_unlock`、`bt_debug`、`wake_orient_fix`、`lcd_cal_*` 等）并自动导出 `/log/astra/*` 至 `/ASTRA/logs/` |
| **SD 卡防砖逃生门禁（safe gate）** | ✅ 真机已验证 | `/ASTRA/cfg/risky_on` 门控高风险特性；拔卡默认安全模式，并支持 `/ASTRA/cfg/ASTRA_SAFE`（极简安全模式）与 `ASTRA_RESET`（复位 `fail_v2`） |
| **BIONZ X LIRO 硬件色彩引擎 + PrFILE2 12 目录多滤镜包 + `FL2`/`FL3` + YAP 颗粒** | ✅ 真机已验证 | `/dev/mem` 直驱 `PA 0x04720000`/`0x04724000`（12 槽全含 `FL2`/`FL3`）、SD 卡多滤镜包流式切换（[g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h)，支持 **PrFILE2 `A:/` 12 目录直扫与流式读取**，兼容 ≥64GB exFAT 卡无 `/mnt/sd` 场景，支持 `.zplook`/`.zvlook`/`.bin`/`.zpl`/`.zvl` 与 `*.ZPL*` 8.3 回退、自动分页与 10+2 槽位映射）、128 帧探活自愈、黑白矩阵同步与 YAP `PA 0x044AAAA6` 五档硬件颗粒；同步支持四代 PP 实时回退 |
| **硬件按键 / 翻转屏 / 双编码器与五表菜单解灰** | ✅ 真机已验证 | 物理电源拨片 `OFF` 关机已验证；顶部 Still/Movie/S&Q 与 W/T 变焦、180° 自拍 OSD XOR、双拨轮 `dial_config=3` 对齐（顶转盘 `WHEEL2` / 机背拨轮 `WHEEL3` + 同轴防抖 + `out_evt[5]` ±1 步进归一化，**修复相册波轮同向翻页 bug** 并新增 `Shoot_controller::execute_dial_function` `0x0112a438` 拍照 P/A/S/M 映射）与我的转盘（`0x02ddaf7c`/`0x02deb890`）、ISO 32000 与 ISO/ISO 范围限制机型掩码解灰（`0x0161`/`0x0162`）、`ISO AUTO` 最小快门 `0x0164`、1" 以上慢门 UI、外接热靴闪光灯 4 项基础菜单（`flash_mode`/`flash_comp`/`wireless_flash`/`red_eye`，需机械快门）、`NTSC/PAL` 制式选择器（`0x02cf0004`）、防闪烁（`anti_flicker`）、镜头自动补偿（`lens_comp_auto`）、106 项硬件菜单五表同步与 `is_inhibited`（`1->0`）解灰（隐藏重复旧快门项 `0x010c`，拦截像素映射防死机项 `0x03b6`/`0x03b7`） |
| **UI 60Hz 锁相环、全屏触控、四点触摸校准与 HDMI 触摸对焦** | ✅ 已修复待复测 | `GOT[osal_rcv_msg_tmo]` 60Hz PLL、`WidgetSystem+0x4b0=0` 单击直达（`ui60_touch_opt=1`）；通过 `SetResourceTpMode(0)` + 底层 `touch_rect_tbl` 实时联锁解除硬件边缘触控死区（`touch_fullscreen=1`，`1d3f132`）；新增 Cokee 第 12 项「触摸校准」（45 秒乱序四角采点、中心 `[64..191]` 零漂移边缘线性拉伸、原子落盘 `/setting/astra/dg2tp.bin`，默认恒等映射不叠加过拉伸）；修复 HDMI 触摸对焦冗余 `PID 0x408b` 与 `PID 0x4122` `13B->12B` 缩容 |
| **Creators' App 伪装 & 5GHz Wi-Fi / BLE 桥接** | ✅ 真机已验证 | 2.4GHz 手动 AP 二开与 Wi-Fi Direct 已验证；原生四代 `Backup_write/read` 直通与 `wifi_5ghz_unlock=0` 零挂钩回退、`libWlanAdjust` NVRAM 挂钩、USB PTP `ZV-1M2` 与 BLE `U0` 伪装（保留原生 `PairingEnabled (0x40)` + ScanRsp `ZV-1M2` 伪装）、`BLE ct=0x10006` 旁路、停用 `libInfraBluetooth` `0x1d7a0` NOOP、常驻 GATT SE 追踪（`G4BLE_SE_EVT/RSP`）与 `bt_debug`、**五代 BLE GATT 服务特征注入（`8000CC00`: `CC0A`/`CC0B`/`CC0D`/`CC09`+CCCD/`CCA2`/`CCA7`/`CCAB`；`8000EE00`: `EE03`+CCCD/`EE04`，经 `BSA_BleSeCreateService`/`AddChar`/`StartService` 挂钩）**、`GOConnectionManager` `bool` 语义修复与三级原厂 MAC 兜底、5GHz NVRAM 虚拟读覆写、缺失 ODL（含 `0x02d9`）虚拟化、`0x02bb6244` 5s 异步等待封顶防死锁、NetService `0x013e8402`（含 Gen5 独有 `cmd=0x25` `set_ap_dns_type` 旁路与 `0x013e0002` 截断 KV 保护）及 BLE `0x01a00581`（完整保留 Creators' App 模式 4 链路） |
| **休眠 S1/S2 唤醒防盲拍 & 麦克风防卡顿** | ✅ 真机已验证 | 息屏 S1/S2 防盲拍守卫与 20B 唤醒包、调暗态半按 S1 直通与 S1 松开对账、麦克风指向性 `0x028d0f48` NOOP 去卡顿；冷启动翻转屏霍尔基线校准与原厂重力透传防重复旋转 |
| **机背 LCD 校色 / 34 国语言解锁 / 真实电量 %** | ✅ 真机已验证 | InfoLITHIUM 真实电量 % 已验证（无有效上报时自动安全回退原厂电量条，避免假 `0%`）；VPH 机背 LCD 实时校色（`lcd_cal_preset`/`lcd_cal_temp`，零 `libm`）、无刷写 34 国语言解锁（`+0x02bc31bc` + `build_cn_font_wicon.py`） |
| **全系统提示音 / 录像起止提示音 / 快门音 & 主题叠加工具** | ✅ 真机已验证 | `GOT[fopen]` 映射 `/usr/share/avsystemsound/*.bin` → `Dslr_Emnt_*.bin`（含 `20fps_KaSha.bin` 回退）；新增 **录像开始/结束提示音补全**（ADF `0x0204` `slot=5/6` 零音量回退 `3` + `mpr::SetIssueEvent(0x1006/0x1007)` 独立异步音频线程兜底播音）；`apply_theme_overlay.py` 支持无损叠加与 `--revert` 回退 |
| **机内格式化 & USB MSC 驱动接管 / UVC / HDMI / IEM 弹窗** | ✅ 真机已验证 | 桥接 `Fsys_FormatV2`（A 盘安全护栏）、USB MSC `wait_conflict` 完成态判定与 **`/dev/mmca` `BLKGETSIZE64` 容量预检 + `libInfraMediaCommon.so` `mcmn_drv_open`/`close` 自动接管与退盘释放**、USB UVC/UAC 推流、Micro-HDMI 同步与 Clean HDMI（`hdmi_clean_output`）、抑制 IEM 弹窗（`hide_iem_nag`） |
| **视频录制与成片合片 / ShotMark** | ✅ 真机已验证 | 隔离五代 `0x02f9` Backup、适配四代 `0x18 B` `AudioInfo` + WP TOCTOU 快照隔离（含空环边界，消除 `err=0xb`）、PrFILE2 `Fsys_Combine` 合片；修正 `Fsys_Lock(fd)` 放行 ShotMark |
| **Cokee 自定义页（12 项）& 快门三元组联动** | ✅ 真机已验证 | `My Menu` 第 1 页 `Tab[0]` 标题覆写 `Cokee` 并原生融合 **12 项**（第 1 页 7 项：`ISO AUTO` 最小快门 `0x0164`、`LIRO` 创意外观 `0x0116`、`SD 滤镜包` `0x0069`、`滤镜风格` `0x0201`、`YAP` 胶片颗粒、`Hi+` `0x0123`、`全屏触控` `0x0073`；第 2 页 5 项：`触摸校准` `0x01d4`、`UI 60Hz 与触控` `0x0072`、屏幕实时校色、屏幕色温微调、一键恢复默认）；已修正 `0x4099` EFCS 极性与 `0x4074[0x0d4]` 防竞态 |
| **首次无 KV 五代开机向导 (OOBE)** | ✅ 真机已验证 | `oobe_on_fresh_kv=1`（默认）：启动时无 `/setting/astra/g5_backup.kv` 则放行五代 OOBE 并置位 UI 就绪防回退；已有 KV 或设为 `0` 按原逻辑跳过 |
| **WBI 热启动镜像写入** | ⏸️ 排期延后 | 阶段性延后至核心录像闭环之后再统一联调 `nflasha5` `WBI1` 暖启动写入 |
| **自定义皮肤 / 无锁快门音 / FTP** | 🔭 长期演进目标 | 推进 UI 皮肤定制、无锁双槽快门音（`adf=12/13`）及 FTP 无线工作流 |

---

## 跨代运行时桥接架构

```mermaid
flowchart TB
    subgraph G5["Gen 5 ASTRA 用户态（等长同 Hash 符号隔离）"]
        AppFw["appFw.so (ZV-1M2 UI / 序列引擎)"]
        LibMp5["libmp5.so / libOb5.so / libFsys5.so"]
    end

    subgraph Shim["跨代引导与运行时垫片 (src/)"]
        Loader["appFwBoot_g4host.c\n16 MB 专属栈调度 · GOT/IPC 路由"]
        Targets["target_qemu / target_real\nQEMU 与真机平台适配层"]
        CoreCfg["core_hook (W^X) / astra_config (astra.ini)"]
        Bridges["模块化协议桥接层\nipc / isp(liro) / optics / input / ui60 / menu / media / backup / usb / net / wireless / pwrsave / extras"]
        ObjShim["libObjShim.S\n最小兼容性符号桩"]
    end

    subgraph G4["Gen 4 原生宿主与硬件底盘 (ZV-E10)"]
        Host["im.elf (后台接力) · libObj.so · libmpr.so"]
        Drivers["libInfraSKD.so · libInfraLensCommunicator.so · /sabin/"]
    end

    AppFw --> Loader
    LibMp5 --> Loader
    Loader --> Targets
    Loader --> CoreCfg
    Loader --> Bridges
    AppFw --> ObjShim
    Bridges --> Host
    Targets --> Host
    ObjShim --> Host
    Host --> Drivers
```

### 核心源码模块（[src/](src/)）

| 文件 | 职责说明 |
| :--- | :--- |
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | 核心引导垫片：创建 **16 MB 专属栈线程**、安装 GOT/IPC 钩子并协调各桥接子模块与目标适配层 |
| [src/g4host_target_qemu.h](src/g4host_target_qemu.h) / [src/g4host_target_real.h](src/g4host_target_real.h) | 平台适配拆分：QEMU 软光栅 / UART 注入后端 与 真机 `g4_handoff_real_device` 显存/看门狗/WBI/日志采集后端 |
| [src/g4host_core_hook.h](src/g4host_core_hook.h) | 单页 W^X 跳板池、Thumb-2 指令边界与 PC 相对预检校验器、`dl_iterate_phdr` 模块基址缓存 |
| [src/g4host_astra_config.h](src/g4host_astra_config.h) | `/ASTRA/astra.ini` **38 项**热配置解析、`creative_look_liro`/`yap_grain`/`anti_flicker`/`lens_comp_auto`/`ui60_touch_opt`/`touch_fullscreen`/`wifi_5ghz_unlock`/`bt_debug`/`wake_orient_fix` 等开关、SD 卡 `ASTRA_SAFE`/`ASTRA_RESET` 与自动导日志 |
| [src/g4host_bridge_ipc.h](src/g4host_bridge_ipc.h) | `CamUserIf` / `ADF` 跨代消息改写与门控：`0x4074`（含 `0x4099` 极性/`0x0d4` 竞态锁/三元组）、`0x4049`、`0x401b`/`0x400e`/`0x412e`、`0x408b`/`0x4122` HDMI 对焦对齐、`0x1006`/`0x2040`/`0x204e`、AF 与录像起止提示音门控 |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) / [src/g4host_bridge_isp_liro.h](src/g4host_bridge_isp_liro.h) / [src/g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h) | 色彩模式映射、ADF 录像提示音零音量回退与播音追踪、Creative Look → `0x4066` PP 合成、**BIONZ X 4 管线 LIRO** 硬件色彩引擎（12 槽、`ZPLOOK01/ZVLOOK01`、128 帧探活自愈与 YAP 五档硬件颗粒），以及 **PrFILE2 `A:/` 12 目录直扫**与多滤镜包流式切换 |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF、E 卡口物理快门/镜头卡口解锁（PRM `0x0bd`/`0x235`）、双编码器/我的转盘矩阵、ISO 32000 与 `libMWF.so` 影子继承桥接 |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) / [src/g4host_bridge_ui60.h](src/g4host_bridge_ui60.h) | Vlog 物理按键与 W/T 变焦、ZV-E10 双拨轮 `WHEEL2`/`WHEEL3` 对齐与拍照 P/A/S/M 映射、180° 自拍 OSD XOR、`SetResourceTpMode(0)` 全屏触控 + **四点触摸边缘线性校准（`DG7-TP`）**，以及 **UI 60Hz PLL**、静态菜单防假死与单击直达触控 |
| [src/g4host_bridge_menu.h](src/g4host_bridge_menu.h) | `Tab[0]` `Cokee` **12 项**原生融合（最小快门 `0x0164`、LIRO `0x0116`、SD 滤镜包 `0x0069`、滤镜风格 `0x0201`、YAP 颗粒、Hi+ `0x0123`、全屏触控 `0x0073`、触摸校准 `0x01d4`、UI 60Hz `0x0072`、屏幕校色/色温、一键恢复默认）、`FL2`/`FL3` 与 1" 以上慢门 UI、ISO/ISO 范围掩码解灰、106 项五表硬件菜单解锁与像素映射防死机保护 |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | 媒体管理核心调度、`AudioInfo` 步长/WP 快照、`0x1006/0x1007` 录像事件回调与 ShotMark 钩子；拆分 [fsys](src/g4host_bridge_fsys.h)（`Fsys_FormatV2`/`Fsys_Combine`/`Fsys_Lock`、`mcmn` 防越界、挂载前释放 MSC 驱动）、[dmm](src/g4host_bridge_dmm.h)（含 `0x64d -> 0x389(4)+0x50b3f(1)` 回放滑动防花屏双池）、[avbbc](src/g4host_bridge_avbbc.h) |
| [src/g4host_bridge_backup.h](src/g4host_bridge_backup.h) | 五代 `0x02cf`/`0x02f9` 隔离 KV（`GBK5` + CRC32 + 500ms 防抖、OOBE 启动态判定、Cokee 4B 虚拟默认值与 NVRAM 读覆写扩展接口） |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB MSC（`wait_conflict` 完成态过滤 + **`/dev/mmca` `BLKGETSIZE64` 容量预检与 `mcmn_drv_open`/`close` 接管**）/ PTP（`ZV-1M2` Creators' App 伪装）/ UVC 推流、BLE `U0` 广播伪装、`bt_debug`、GATT SE 追踪与五代 `8000CC00`/`8000EE00` 特征注入、冷启动霍尔基线与 Micro-HDMI 同步 |
| [src/g4host_bridge_net.h](src/g4host_bridge_net.h) / [src/g4host_bridge_wireless.h](src/g4host_bridge_wireless.h) | `GOConnectionManager` `bool` MAC+BSSID 与三级原厂兜底、5GHz NVRAM 读覆写、缺失五代 ODL（含 `0x02d9`）虚拟化、`0x02bb6244` 5s 异步等待封顶、NetService `0x013e8402`（含 `cmd=0x25` 旁路与 `0x013e0002` 截断 AP KV 保护）与 BLE `0x01a00581` 桥接 |
| [src/g4host_bridge_pwrsave.h](src/g4host_bridge_pwrsave.h) | `CondVar::wait_timed` & VDF 端口自愈、回放 SDF 绿边修复、休眠 S1/S2 防盲拍、重力 `0x13000001` 原厂透传回退（防重复旋转）与麦克风指向性 NOOP |
| [src/g4host_bridge_extras.h](src/g4host_bridge_extras.h) | 扩展能力聚合模块：机背 LCD VPH 校色（[lcd_cal](src/g4host_bridge_lcd_cal.h)）、无刷写 34 国语言解锁（[lang](src/g4host_bridge_lang.h)）与 InfoLITHIUM 真实电量 %（[batt](src/g4host_bridge_batt.h)） |
| [src/libObjShim.S](src/libObjShim.S) | 提供五代依赖的最小 ELF 符号兼容桩（仅导出必要入口） |
| [src/test_bridge_media.c](src/test_bridge_media.c) | 无专有依赖的宿主机 C 单元测试套件（**82 项**用例，全面覆盖 IPC、LIRO/YAP、PrFILE2 `A:/` 12 目录多滤镜包、回放双池 DMM、全屏触控与四点触摸校准、USB MSC `/dev/mmca` 驱动接管、录像提示音、菜单解灰、5GHz 无线、BLE/GATT、双拨轮、休眠防盲拍、校色/语言/电量与 OOBE 等逻辑） |

---

## 仓库目录结构

```text
ZVE10-AppFw/
├── src/                      # C/ASM 运行时垫片、跨代桥接头文件与宿主机单元测试
├── tools/
│   ├── build/                # 输入准备、等长同 Hash 符号重命名、补丁、主题叠加、cn_wIcon 字体合成与 300 MB ext2 打包校验
│   ├── diag/                 # 真机 boot.log 自动诊断与离线 ARM/Thumb-2 探针（re_probe.py）
│   ├── qemu/                 # QEMU (-M zve10) initramfs 打包、软光栅与 Web 触控控制台
│   ├── flash/                # camtool (Jiritsu/MSC), toolkit_fastboot, WBI1 保护差量刷写与救砖工具
│   ├── flasher_rs/           # Astra Flasher 原生桌面版（Rust 单文件 EXE：三通道刷写、免 WSL 本机一键编译、WBI1 维护与日志打包）
│   ├── flasher/              # Astra 快速刷机工具（Python 跨平台本机网页版）
│   └── cam_agent/            # 相机端 LD_PRELOAD agent（TCP 7777 命令通道）：源码/预编译/客户端/文档
├── tests/                    # Python 回归、配置键冒烟检查与构建/刷写单测套件
├── manifests/                # prod_image_manifest.json、rename_plan.json 等确定性清单
├── docs/                     # 架构图、工程公理、固件提取、QEMU 搭建与真机刷写手册
│   └── assets/               # 真机截图、QEMU 录屏与赞助二维码
├── .agents/skills/           # 4 套标准化 AI 协作 Skill（总览/QEMU/移植/逆向方法论）
├── LICENSE                   # GNU General Public License v3.0
├── CITATION.cff              # 学术与工程引用元数据
└── THIRD_PARTY_NOTICES.md    # 第三方开源组件与刷机载荷声明
```

---

## 前置依赖与开源致谢

| 资源 / 组件 | 来源 / 上游项目 | 本地约定 / 用途说明 |
| :--- | :--- | :--- |
| **ZV-E10 2.03 官方固件** | [Sony 官方下载](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | 自备 `Update_ZVE10V203.dmg` 或真机备份提取 `nflasha15.bin` |
| **Sony Linux 内核源码** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz`（用于 QEMU 内核编译） |
| **QEMU 11.1.2 & 工具链** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | 用于 `-M zve10` 仿真环境 |
| **宿主机基础工具链** | [`uv`](https://docs.astral.sh/uv/)（自动拉取 `ziglang`、`pyelftools`、`pyusb` 等） | 宿主机安装 `uv` 与 WSL2 / Linux（提供 `e2fsck`/`debugfs`/QEMU） |
| **基础移植上游** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | 本仓库的原始开源上游基础（GPLv3） |
| **社区跨代逆向参考 & 移植来源** | [hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10)（MIT License） | 移植 UI 60Hz PLL 与单击直达触控、双编码器/五表硬件菜单解锁、5GHz Wi-Fi/ODL/BLE 桥接与 MAC 兜底、S1/S2 防盲拍与重力双写、VDF/SDF 绿边修复、LIRO 128 帧自愈与 YAP 颗粒、LCD VPH 校色、34 国语言/`cn_wIcon`、真实电量 %、`re_probe.py` 及刷机/QEMU 修复 |
| **ISO AUTO 最小快门 & `ZVLOOK01` 来源** | [dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) | `ISO AUTO` 最小快门速度（`0x0164`）原生菜单表与回调解锁研究（经 `hgong0505-cpu/zve-10` 参考移植），以及 `ZVLOOK01`（v1/v2）多滤镜包格式兼容 |
| **USB / Camtool 套件** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC 在线调试与补丁注入（已集成至 `tools/flash/camtool/`） |
| **Fastboot 刷写架构** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse 刷写与 Darwin `0x16` 保活（集成至 `tools/flash/toolkit_fastboot/`） |
| **QEMU / 逆向 / LUT 参考** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` 机器模型、固件解包、自定义 LUT 与创意外观桥接研究 |

---

## 🤖 AI Agent 自主构建、打包与部署操作手册（For AI Agents）

> [!IMPORTANT]
> **面向外部 AI Coding Agent（Claude Code / Codex / Cursor / Gemini CLI 等）的机器可读执行规范**。
> 接到人类用户的编译、打包、验证或真机部署指令时，请**严格按本节决策树与 Stage 0–6 门禁执行**；严禁猜测固件基线、跳过校验或未经授权触发硬件写盘。

### 1. AI 强制安全红线（Hard Guardrails）

1. **先读 Skill 与清单再动手**：先阅读 [`.agents/skills/zve10-astra-overview/SKILL.md`](.agents/skills/zve10-astra-overview/SKILL.md) 及对应专项 Skill（真机打包刷写读 [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md)，QEMU 读 [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md)）。
2. **分区与 NVRAM 红线**：
   - 绝对禁止修改 `nflasha3`（内核/initrd/`av-cam.bin`）、`nflasha7`（rootfs）与 **`nflasha5` `0x2C000` (`WBI1`)**，唯一可写分区为 `nflasha15`（`/usr`，314,572,800 B）。
   - 绝对禁止在任何 C/H 代码中打开、改写或删除 `/setting/BACKUP.BIN`（所有五代持久化只写隔离的 `/setting/astra/g5_backup.kv`）。
3. **ELF ABI 与符号隔离硬门禁**：
   - 严禁在 `src/` 使用 `__thread` / `_Thread_local`：会引入 `PT_TLS`、`__tls_get_addr` 与 `R_ARM_TLS_DTPMOD32`，导致四代 `im.elf` / `glibc 2.4` 无法开机。`tools/build/build_appfwboot.py` 已内置断言强制拦截。
   - 严禁用 `dlsym(RTLD_DEFAULT, ...)` 查找五代 `libOb5.so` 中的已改名符号（须先对照 `manifests/rename_plan.json` 使用同 Hash 改名符号，仅在 `libOb5.so` 句柄上解析，失败则安全跳过）。
   - 目标产物须满足 `e_flags=0x05000002` 且仅依赖 `<= GLIBC_2.4`；建议按职责拆分子模块头文件保持主入口清晰易测（不再设置 5,500 行硬上限）。
4. **Git 零污染原则**：严禁 `git add` 任何 `firmware/`、`build_out/`、`.bin`、`.so`、`.elf` 或发布归档文件。
5. **硬件操作授权门禁**：执行任何 `flash_robust.py --flash`、`restore_*` 或相机端 Shell 写入前，**必须向人类用户确认已备妥原厂 `firmware/backup/nflasha15.bin` + `nflasha5.bin` 且获得明确批准**。

### 2. AI 版本、基线与构建目标决策矩阵

#### A. Git 三分支流转模型与分支选择

```text
dev（正在开发 · 日常提交/AI 集成） ─(单测+门禁通过)─▶ testing（待真机实测 · 打包发测） ─(真机验收通过)─▶ main（已实测稳定版 + Tag）
```

| 分支名 | 定位 | AI 何时选用 |
| :--- | :--- | :--- |
| **`main`** | **已通过真机验证的稳定基线** | **构建稳定版默认首选**：用户未指明要测实验特性时一律基于 `main` 构建与交付 |
| **`testing`** | **待真机验收发测分支** | 当用户要求编译最新待测包时使用 |
| **`dev`** | **活跃开发主分支**（已含回放滑动防花屏、`SetResourceTpMode(0)` 全屏触控、Cokee **12 项**含四点触摸校准、USB MSC `/dev/mmca` 驱动接管、录像起止提示音、PrFILE2 `A:/` 12 目录 LUT 扫描与 **82 项** C 单测） | 进行代码研发、接收/整理新补丁与跑单测时在 `dev` 工作，验收通过后再合入 `testing`/`main` |

#### B. 输入固件基线版本与变体选择
| 资产 | 期望基线与精确判据 | 选型规则与异常处理 |
| :--- | :--- | :--- |
| **四代 `/usr` 镜像 (`nflasha15.bin`)** | Sony **ZV-E10 Ver 2.03**，`314,572,800 B`（参考 SHA-256 `cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60`） | 内部 `/lib/libObj.so` SHA-256 须为 `bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea`。若 SHA-256 不一致，**停止自动生成镜像**并提示用户核对是否为 2.03 或是否存在历史修改 |
| **四代 `libIMDB.so` 变体 (`--variant`)** | `dump`：`37,044 B`（真机导出 `/usr` 提取）<br>`fw`：`37,204 B`（官方 `Update_ZVE10V203.dmg` 解包提取） | `generate_hybrid_imdb.py` 默认使用 `--variant dump`（匹配 `manifests/prod_image_manifest.json`）；若仅提供官方升级包解包出的 `libIMDB.so`（`37,204 B`），显式传入 `--variant fw`（并在最终打包前核对清单约束） |
| **五代源固件 (`--gen5-root`)** | Sony **ZV-1M2** 解包根目录，产出须匹配 `manifests/prod_image_manifest.json` | 校验关键体量：`appFw.so` `64,273,528 B`、`libOb5.so` `3,931,624 B`、`libmp5.so` `3,038,540 B`、`AdjChkConfig.so` `82,440 B`、`libappFwBoot_g5.so` `8,312 B`、`/share/app/` `232` 文件。**禁止直接套用其他五代机型或不同版本固件**而不重新校准 GOT 偏移 |
| **四代 `WBI1` 备份 (`nflasha5.bin`)** | `62,914,560 B`（含 `0x2C000` 出厂 `WBI1` 头） | 存放于 `firmware/backup/nflasha5.bin` 专作救砖与 `check_image` 保护底线；WBI 热写功能当前处于延后状态，**切勿触发写 `nflasha5`** |

#### C. 编译目标 (`tools/build/build_appfwboot.py`) 选择
| 命令参数 | 生成产物 | 适用场景 | 备注 |
| :--- | :--- | :--- | :--- |
| **`--target real --no-ipc-probe`** | `build_out/appFwBoot_real.so` | **真机发布 / 长期实测首选** | 关闭高频 OSAL IPC 探针，最低运行开销，含 `PT_TLS`/`__tls_get_addr`/`GLIBC_2.4` ELF 门禁 |
| **`--target real`** | `build_out/appFwBoot_real.so` | 真机协议排错 / 抓 `G5_CAM_TX_*` | 打开完整 IPC 读写诊断日志 |
| **`--target sandbox`** | `build_out/appFwBoot_sandbox.so` | USB `/log/g5/` 零刷机沙盒预检 | `cam.py` 注入到 `/log/g5/` 做动态库闭合测试 |
| **`--target qemu`** | `build_out/appFwBoot.so` | QEMU `-M zve10` 软件仿真 | 使用软光栅、UART 触控与按键注入 |
| **`--target all`** | 以上全部 3 个目标 | 开发提交前回归 & 全镜像构建前准备 | 当 `firmware/gen5/lib/appFwBoot.so` 存在时，**任意目标均会自动重命名生成 `build_out/libappFwBoot_g5.so`** |

#### D. 交付 / 部署模式选择
- **场景 1（无专有固件，仅改 `src/` 源码回归或帮用户编译组件替换包）**：无需 `firmware/` 目录，可直接运行 `--target all` / `--target real --no-ipc-probe` 与全部宿主机 C / Python 测试；注意无 `firmware/gen5/lib/appFwBoot.so` 时会跳过 `libappFwBoot_g5.so`，不影响 `appFwBoot_real.so` 产出。
- **场景 2（真机已刷过 Astra，快速迭代更新垫片）**：只编译 `appFwBoot_real.so`，按规范输出到发布目录（含 `appFwBoot_real.so`、`SHA256SUMS.txt`、`README_测试说明.txt` 及 ZIP 包），供替换真机 `/usr/lib/appFwBoot.so`（同步替换 `/tool/LeakTracer.so` 更佳）或二次打包 `nflasha15`。
- **场景 3（完整重构 300 MB `nflasha15` 分区镜像并安全差量刷写）**：必须备齐 `firmware/backup/nflasha15.bin` + `--gen5-root`，严格执行下方 Stage 1–6 全流程与 `verify_prod_image.py`。

### 3. AI 端到端确定性流水线（Stage 0 -> Stage 6）

```powershell
# === Stage 0：环境与仓库状态核对 ===
git status --short
uv run --with ziglang python -c "import ziglang; print('zig ok')"
# 若需打包/校验 ext2 镜像，Windows 上须确保 WSL2 含 e2fsck 与 debugfs：
wsl -e bash -c "which debugfs e2fsck"

# === Stage 1：无专有依赖的编译与宿主机回归（任何改动必过）===
# 1) 编译 appFwBoot 目标（内置 PT_TLS / __tls_get_addr / GLIBC_2.4 / e_flags 检查）
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
# 若要打真机正式发布件，再补一遍关闭 IPC probe：
# uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe

# 2) 运行 Python 冒烟/诊断/构建单测 (Windows/Linux/WSL 通用)
uv run --with pytest pytest tests -q

# 3) 编译并运行 82 项宿主机 C 单测 (Linux / WSL2 下直接编译并执行；Windows 下亦可用 zig cc 交叉校验 0 警告)
wsl -e bash -c "cd \"$(wsl wslpath -a '$PWD')\" && gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media"
```
> **Stage 1 门禁**：`build_appfwboot.py` 退出码 `0` 且输出 `GLIBC_2.4`、零 `PT_TLS`、零 `__tls_get_addr`；`pytest` 与 `test_bridge_media` 全部 PASS。**未通过则 STOP**。

```powershell
# === Stage 2：提取四/五代固件输入（构建完整镜像前执行，无真机镜像可跳过）===
uv run python tools/build/prepare_inputs.py `
  --gen4-image firmware/backup/nflasha15.bin `
  --gen5-root <你的_ZV1M2_解包根目录>

# === Stage 3：预处理宿主与重命名五代冲突符号 ===
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py
uv run --with ziglang python tools/build/build_libobjshim.py
# 若此前 Stage 1 在准备 inputs 之前运行，此时重跑一次确保生成 libappFwBoot_g5.so：
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe

# === Stage 4：组装 300 MB ext2 生产镜像并执行严格离线审计 ===
uv run --with pyelftools python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run --with pyelftools python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin
```
> **Stage 4 门禁**：`nflasha15_astra_prod.bin` 严格为 `314,572,800 B`，且 `verify_prod_image.py` 全项 PASS（10 个 `.so`、`232` 个 `/share/app` 文件、符号链接、`e2fsck -fn` 与未改动文件 100% 一致）。**若报任何不一致，严禁进入刷机**。

```powershell
# === Stage 5：可选交付打包（仅需向人工测试员交付组件包时）===
# 将 build_out/appFwBoot_real.so 复制到 release_builds/<git_sha>/，生成 SHA256SUMS.txt 与 README_测试说明.txt，
# 严禁提交 release_builds/ 到代码仓库，并核验 SHA-256 与构建时间戳完全一致。

# === Stage 6：真机安全差量刷入（必须获人类用户明确确认且已有原厂备份后方可执行）===
# 1) USB 开机下清除残留熔断计数（确保不被 fail_v2 回退拦截）
uv run --with pyusb --with libusb-package --with pycryptodome python tools/flash/camtool/cam.py sh `
  "> /log/astra/boot.log && echo 0 > /setting/astra/fail_v2 && rm -rf /tmp/astra* /setting/astra/disable"

# 2) 相机通过 Pico 注入进入 Fastboot (18D1:4EE0) 后，先只读探针 + 指纹校验 + dry-run：
uv run --with pyusb --with libusb-package python tools/flash/probe_state.py
uv run --with pyusb --with libusb-package python tools/flash/check_image.py
uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin `
  --diff-from firmware/backup/nflasha15.bin `
  --dry-run

# 3) dry-run 差异块合理且 check_image 确认基线匹配后，执行差量刷入（若机器内已刷过旧版 Astra，请将 --diff-from 换成当前机内对应镜像，或直接全量刷入）：
uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin `
  --diff-from firmware/backup/nflasha15.bin `
  --flash
```
> **Stage 6 日志排查与紧急恢复**：
> - 开机验证导出日志运行 `uv run python tools/diag/analyze_boot_log.py <boot.log> --fail-on-issue`。
> - 无法开机进系统时，进 Fastboot 运行 `uv run --with pyusb --with libusb-package python tools/flash/extract_fat_logs.py --partitions all` 拉取 `/log/astra/boot.log`。
> - 仅误伤 `WBI1`（红灯不亮）运行 `restore_wbi_auto.py`；需要彻底回退原厂执行 `restore_factory_pure.py --fresh`。

---

## 🧑‍💻 人类开发者详细教程（从零准备到真机部署与日常排错）

> [!NOTE]
> 如果你已经有另一个开发者的 AI 助手，也可以直接让你的 AI 阅读本页的 [🤖 AI Agent 操作手册](#-ai-agent-自主构建打包与部署操作手册for-ai-agents) 来替你执行检查、编译和打包命令。下面给人类开发者梳理每一步该怎么选、怎么做、怎么排查。

### 第一步：准备工具与环境

1. **系统要求**：推荐 **Windows 10/11 + WSL2（Ubuntu）** 或原生 **Linux**（制作 300 MB `ext2` 镜像需要 Linux 下的 `debugfs` 与 `e2fsck`）。
2. **安装 Python 工具链 [`uv`](https://docs.astral.sh/uv/)**（无需手动 `pip install`，`uv` 会自动隔离管理所有依赖与 `ziglang` 交叉编译器）：
   ```powershell
   powershell -ExecutionPolicy ByPass -c "irm https://astral.sh/uv/install.ps1 | iex"
   ```
3. **克隆仓库（按目标选择分支）**：
   ```powershell
   # 1) 稳定版（已通过真机实测，推荐默认）：
   git clone -b main https://github.com/CokeeNetworks/ZVE10-AppFw.git
   # 2) 参与最新特性真机测试（待实测候选版）：
   # git clone -b testing https://github.com/CokeeNetworks/ZVE10-AppFw.git
   # 3) 参与日常研发与提交代码（开发主分支）：
   # git clone -b dev https://github.com/CokeeNetworks/ZVE10-AppFw.git
   cd ZVE10-AppFw
   ```
4. **若需刷机 / USB 救砖，提前准备硬件与驱动**：
   - Raspberry Pi Pico Fastboot 串口注入线（用于开机窗口注入 `tools/flash/hardware/stage1.bin` 进入 `18D1:4EE0`）。
   - 用 [Zadig](https://zadig.akeo.ie/) 在 Fastboot 模式下勾选 `Options -> List All Devices`，选中 `Android Bootloader Interface` / `ZV-E10-FASTBOOT`（`18D1:4EE0`），驱动选择 **`libusbK`** 或 **`WinUSB`** 并安装。

### 第二步：怎么选择分支、固件版本与构建方式？

| 你要选什么 | 推荐选择 | 什么时候选别的 |
| :--- | :--- | :--- |
| **Git 分支** | **`main`**（已实测稳定基线）或 **`dev`**（最新开发版，含全屏触控/四点校准/回放滑动防花屏/USB MSC 驱动接管/录像提示音/PrFILE2 exFAT LUT 扫盘） | 验证待发测候选切 **`testing`**；日常写代码研发切 **`dev`** |
| **相机本体固件** | **ZV-E10 官方 Ver 2.03**（需确保 `nflasha15.bin` 来自 2.03 基线） | 相机低于 2.03 请先官方升级到 2.03，再备份 `nflasha15` 与 `nflasha5` |
| **五代移植源固件** | **ZV-1M2 官方固件解包目录** | 当前仓库偏移/签名均针对 ZV-1M2，不要直接替换成 ZV-E10M2 / A7M4 |
| **`libIMDB` 版本 (`Patch` 脚本)** | `--variant dump`（真机导出 `37,044 B` 版） | 只有手头拿的是官方 `Update_ZVE10V203.dmg` 解出的 `37,204 B` 版时才换 `--variant fw` |
| **构建模式 (`build_appfwboot.py`)** | 日常使用选 **`--target real --no-ipc-probe`**（体积更小、无 IPC 刷屏开销） | 抓底包通信日志调试选 `--target real`；QEMU 仿真选 `--target qemu`；全检查选 `--target all` |
| **上机部署方式** | **首次上机**：打包完整 300 MB `nflasha15` 镜像差量刷入<br>**已有 Astra 升级**：只替换 `/usr/lib/appFwBoot.so`（更快更安全） | 开发期不想动分区只想验证动态库加载闭合，选 `--target sandbox` 走 `/log/g5/` 沙盒 |

### 第三步：提取固件并编译构建（从零完整流程）

1. **提取四代与五代输入到 `firmware/`**（详见 [docs/firmware-extraction.md](docs/firmware-extraction.md)）：
   - 把你自己的 ZV-E10 2.03 出厂备份 `nflasha15.bin`（`314,572,800 B`）和 `nflasha5.bin`（`62,914,560 B`）放到 `firmware/backup/`。
   - 运行提取脚本：
     ```powershell
     uv run python tools/build/prepare_inputs.py `
       --gen4-image firmware/backup/nflasha15.bin `
       --gen5-root <你的_ZV1M2_解包根目录>
     ```
2. **预处理四/五代二进制与交叉编译垫片**：
   ```powershell
   # 1. 四代宿主预处理（保持原厂 libObj.so 不动）
   uv run python tools/build/patch_im_elf.py
   uv run python tools/build/patch_mwf_shadow.py
   uv run python tools/build/generate_hybrid_imdb.py --variant dump

   # 2. 五代库 SONAME 改名与 557+ 冲突符号隔离
   uv run python tools/build/p2_patch_soname.py
   uv run python tools/build/batch_rename_g5.py

   # 3. 编译兼容性桩与真机版引导垫片（自动校验 GLIBC_2.4 且禁止 PT_TLS）
   uv run --with ziglang python tools/build/build_libobjshim.py
   uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe
   ```
3. **运行测试验证（强烈推荐每次改动后执行）**：
   ```powershell
   uv run --with pytest pytest tests -q
   # 在 Linux / WSL2 中编译并运行全部 82 项 C 单元测试：
   wsl -e bash -c "cd \"$(wsl wslpath -a '$PWD')\" && gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media"
   ```
4. **（可选）QEMU (`-M zve10`) 本地仿真**：
   按 [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) 配好内核与环境后可直接在电脑浏览器体验 UI（需先跑 `--target qemu` 或 `--target all`）：
   ```powershell
   wsl -e bash tools/qemu/prepare_astra_qemu.sh
   .\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser
   ```
5. **打包并严格校验 300 MB 生产镜像**：
   ```powershell
   uv run --with pyelftools python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
   uv run --with pyelftools python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin
   ```
   看到校验全部 `PASS` 后，即可进入真机部署。

### 第四步：真机部署（二选一）

#### 方式 A：相机已刷过 Astra，只想快速升级最新版（推荐日常迭代）
1. 只需编译产物 `build_out/appFwBoot_real.so`（不涉及改 `/share/app` 与其他系统库，数秒即可完成构建）。
2. 通过 `cam.py` / 调试壳将 `build_out/appFwBoot_real.so` 重命名为 **`appFwBoot.so`**，替换相机上的 **`/usr/lib/appFwBoot.so`**（注：仓库完整镜像中 `/tool/LeakTracer.so` 也与 `appFwBoot_real.so` 同步；直接替换 `/usr/lib/appFwBoot.so` 后重启即可生效，或把 `appFwBoot_real.so` 放进 `build_out/` 按方式 B 重打包差量刷写）。
3. 重启相机后检查 SD 卡 `/ASTRA/logs/version.txt` 中的 `git=` 与 `build=` 是否已更新为新版本。

#### 方式 B：首次刷入或需要更新全套系统库 / UI 资源（完整镜像差量刷写）
> 完整细则与救砖命令行见 [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) 与 [OPERATIONS_RUNBOOK.md](OPERATIONS_RUNBOOK.md)。

1. **清零防回退计数**（相机正常开机连 USB 后运行，否则可能触发自动回退四代）：
   ```powershell
   uv run --with pyusb --with libusb-package --with pycryptodome python tools/flash/camtool/cam.py sh `
     "> /log/astra/boot.log && echo 0 > /setting/astra/fail_v2 && rm -rf /tmp/astra* /setting/astra/disable"
   ```
2. **拔电池静置 3 秒，Pico 注入进 Fastboot (`18D1:4EE0`)**：
   ```powershell
   uv run --with pyserial python tools/flash/hardware/inject_payload.py --port COM12 --file tools/flash/hardware/stage1.bin --duration 15
   ```
   （在 15 秒监听窗口内装入电池并开机，随后把 USB-C 接电脑）
3. **先体检与 `--dry-run` 预演，再正式 `--flash`**：
   ```powershell
   uv run --with pyusb --with libusb-package python tools/flash/probe_state.py
   uv run --with pyusb --with libusb-package python tools/flash/check_image.py
   uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
     --image build_out/nflasha15_astra_prod.bin `
     --diff-from firmware/backup/nflasha15.bin `
     --dry-run
   # 确认无报错且基线一致后，去掉 --dry-run 改为 --flash（若机内当前为上一版 Astra 镜像，把 --diff-from 换成上一版镜像文件，不传 --diff-from 则安全全量写入）
   uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
     --image build_out/nflasha15_astra_prod.bin `
     --diff-from firmware/backup/nflasha15.bin `
     --flash
   ```

### 第五步：开机验收与 SD 卡热配置（`/ASTRA/astra.ini`）

1. **插卡开机自动生成文件**：插 SD 卡开机后，相机自动同步生成 `/ASTRA/astra.ini` 并将 `/log/astra/*`（含 `version.txt`、`boot.log`）导出到 `/ASTRA/logs/`。
2. **首次开机向导 (OOBE) 与 Cokee 页面**：
   - 若相机内尚未创建 `/setting/astra/g5_backup.kv`（全新设置），默认 `oobe_on_fresh_kv=1` 会展示五代开机向导；若不想进向导或遇到向导卡屏，只需在电脑上打开 SD 卡 `/ASTRA/astra.ini` 改为 **`oobe_on_fresh_kv=0`** 再开机即可直接进入主界面。
   - 打开 `MENU -> 我的菜单`，第 1 页标题会显示为 **`Cokee`**（原生融合 **12 项**：第 1 页含 `ISO AUTO` 最小快门、`LIRO` 创意外观、SD 滤镜包、滤镜风格、`YAP` 胶片颗粒、`Hi+` 连拍、`全屏触控`；第 2 页含 `触摸校准`、`UI 60Hz 与触控`、屏幕实时校色、屏幕色温微调、一键恢复默认），支持在机内自由调整与覆盖保存。
3. **常用热配置键速查**（完整 38 项说明见 [src/g4host_astra_config.h](src/g4host_astra_config.h) 与 [OPERATIONS_RUNBOOK.md](OPERATIONS_RUNBOOK.md)）：
   - `efcs=1` / `silent_shutter=0/1` / `cont_hi_plus=0/1`：电子前帘快门、全局静音快门、8fps `Hi` 升级 11fps `Hi+`。
   - `creative_look_liro=1` / `yap_grain=0..5` / `creative_look_pp=1`：BIONZ X 4 管线 LIRO 硬件色彩引擎、五档 YAP 硬件颗粒与 PP 回退。
   - `ui60_touch_opt=1` / `touch_fullscreen=1` / `wake_orient_fix=1` / `wifi_5ghz_unlock=1`：60Hz PLL+单击直达触控、硬件全屏无死区触控（配合机内「触摸校准」可精细微调四角边界）、S1/S2 唤醒防盲拍、5GHz Wi-Fi 频段与无线桥接。
   - `usb_spoof_zv1m2=1` / `ble_spoof_u0=1` / `bt_debug=0/1`：Creators' App USB/BLE 伪装与蓝牙调试日志开关。
   - `battery_pct=1` / `lcd_cal_preset=0..5` / `lcd_cal_temp=-30..30`：真实电量百分比与机背 LCD 硬件校色。
   - `oobe_on_fresh_kv=1/0`：首次无 `g5_backup.kv` 时是否显示五代开机向导；另有 SD 卡 `/ASTRA/cfg/ASTRA_SAFE`（安全模式）与 `ASTRA_RESET`（复位 `fail_v2`）逃生开关。

### 第六步：常见故障与救砖速查

| 现象 | 可能原因 | 解决与救砖步骤 |
| :--- | :--- | :--- |
| **开机黑屏 / 自动回退成四代菜单** | 触发 15 秒看门狗未就绪或动态库加载异常 | 进 Fastboot 运行 `extract_fat_logs.py --partitions all` 导出 `/log/astra/boot.log`，再用 `uv run python tools/diag/analyze_boot_log.py <boot.log>` 查看卡在 G1~G4 哪一步 |
| **装电池红灯完全不亮（假死）** | 误写或损坏了 `nflasha5` `0x2C000` (`WBI1`) | 通过 Pico 强制进 Fastboot 后运行 `uv run --with pyusb --with libusb-package python tools/flash/restore_wbi_auto.py` 恢复原厂引导头 |
| **差量刷写中途 USB 断线** | 线材松动或超时 | **绝对禁止再继续差量刷写**；请移除 `--diff-from` 做全量写入，或执行下方的出厂一键还原 |
| **彻底恢复 ZV-E10 2.03 官方原厂系统** | 需要回退出厂 `/usr` | 进 Fastboot 运行 `uv run --with pyusb --with libusb-package python tools/flash/restore_factory_pure.py --fresh`（要求 `firmware/backup/nflasha15.bin` 与 `nflasha5.bin` 完好） |

---

## 文档与 AI Skills 索引

### 工程文档（[docs/](docs/)）

- [docs/architecture.md](docs/architecture.md) —— 4 张系统架构图、加载时序与关键文件映射
- [docs/methodology.md](docs/methodology.md) —— 跨代移植四大工程公理与逆向定位方法论
- [docs/firmware-extraction.md](docs/firmware-extraction.md) —— 官方固件解包、真机备份与基线哈希核对
- [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) —— QEMU `-M zve10`、内核与 `initramfs-ui` 搭建教程
- [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) —— Pico 串口注入、USB 沙盒验证、差量刷写与救砖规程
- [docs/OPERATIONS_RUNBOOK.md](docs/OPERATIONS_RUNBOOK.md) —— 真机日常开发命令速查表与常见问题排查

### 内置 AI Agent Skills（[`.agents/skills/`](.agents/skills/zve10-astra-overview/SKILL.md)）

- [`zve10-astra-overview`](.agents/skills/zve10-astra-overview/SKILL.md) —— 仓库结构总览与任务路由入口
- [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md) —— QEMU 仿真构建、软光栅与 Web 触控控制台调试
- [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md) —— USB 沙盒预检、生产镜像构建、差量刷写与救砖
- [`zve10-astra-methodology`](.agents/skills/zve10-astra-methodology/SKILL.md) —— 跨代符号隔离、栈帧分析与崩溃定位方法论

---

## 参与贡献与协作

欢迎所有从事索尼微单逆向、嵌入式 ARM 与跨代驱动移植的开发者参与协作：

- **问题反馈与任务追踪**：[GitHub Issues](https://github.com/CokeeNetworks/ZVE10-AppFw/issues)（请尽量附带真机串口/启动日志与复现步骤）
- **提交代码**：[GitHub Pull Requests](https://github.com/CokeeNetworks/ZVE10-AppFw/pulls)

**提交 PR 前请确认遵守以下工程规范**：
1. 严禁提交任何索尼专有二进制、固件碎片或解密密钥；
2. 对 `src/` 桥接代码的修改须附带并通过 [src/test_bridge_media.c](src/test_bridge_media.c) 宿主机单测（`-Wall -Wextra -Werror`）；
3. 任何涉及 NVRAM（`BACKUP.BIN`）或高风险 DMM 重映射的改动，必须先经独立验证并提供隔离兜底方案。

---

## 赞助支持

如果本项目为你研究索尼相机逆向或跨代固件移植提供了帮助，欢迎通过微信赞赏码支持开发维护团队（**h** 与 **Cokee**），以持续覆盖真机损耗、硬件调试设备与 **AI 辅助逆向开销**：

| h 的赞赏码 | Cokee 的赞赏码 |
| :---: | :---: |
| <img src="docs/assets/sponsor-h.jpg" width="220" alt="h 的赞赏码"> | <img src="docs/assets/sponsor-cokee.jpg" width="220" alt="Cokee 的赞赏码"> |

---

## 致谢与上游引用（Acknowledgements & References）

本项目的跨代固件桥接、USB 服务模式（2.02 / 2.03）、BootROM Fastboot 救砖工具与 Astra Flasher 桌面刷机软件，建立在以下社区开源项目与逆向研究的基础之上，谨此致谢：

- **[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)**（GPLv3）：原始 Gen 5 ASTRA on Gen 4 ZV-E10 引导/垫片架构、符号隔离与刷机安全红线基线。
- **[dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)**（MIT）：ZV-E10 BootROM Fastboot `stage1.bin` / `stage2-flash.bin`、Pico 串口注入协议、Windows 长度界定 Senser 帧读取（修复 32 KiB 阻塞）、ZV-E10 2.03 Jiritsu `GET_FILE`/`MOUNT`/440 B 临时根会话加载器（`launch.S`/`launch.so`）与残留工作区安全清理机制。
- **[nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool)**：ZV-E10 USB 服务模式（Senser / Jiritsu）协议观测、macOS 握手流程与 Windows 驱动/USB 挂死诊断参考。
- **[ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)**（MIT）：Sony Senser USB 认证与底层通信协议基础。
- **[hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10)**（MIT）与 **[dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods)**：多项跨代菜单、光学、无线与滤镜逆向研究。
- **[pbatard/libwdi (Zadig)](https://github.com/pbatard/libwdi)**（GPLv3，[zadig.akeo.ie](https://zadig.akeo.ie/)）：Astra Flasher 内置 Windows WinUSB 驱动快速下载与安装助手所调用的官方开源工具。

完整依赖与版权许可列表详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

---

## 开源协议与署名（License）

本仓库中的所有源码、构建脚本与原创文档均以 **[GNU General Public License v3.0 (GPLv3)](LICENSE)** 协议开源。任何基于本项目的二次开发、修改或分发行为，均须保留原始版权与上游仓库出处署名（[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) 及 [CITATION.cff](CITATION.cff)），并以相同的 GPLv3 协议公开衍生作品源码；第三方组件版权详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
