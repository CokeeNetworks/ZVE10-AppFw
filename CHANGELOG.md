# 更新日志与版本说明（CHANGELOG）

本文档记录 **ZVE10-AppFw** 固件源码与 **Astra Flasher** 跨平台桌面刷机工具的各版本变更说明，以及 **`dev`（开发分支）** 与 **`main`（稳定主干）** 后续版本的更新维护规范。

> 跳转导航：[`dev` 分支未来更新规范](#dev-分支未来更新说明规范) · [`main` 分支稳定版策略](#main-分支稳定版与合入说明) · [固件版本记录](#固件版本更新记录dev) · [Astra Flasher 刷机软件版本记录](#astra-flasher-刷机软件版本记录) · [`main` 稳定基线历史](#main-分支当前稳定基线记录)

---

## `dev` 分支未来更新说明规范

`dev` 是**固件源码与 Astra Flasher 刷机软件统一的活跃研发分支**（已合并移除旧的独立 `flasher/dev` 与 `flasher/release` 分支）。后续 `dev` 分支的每次迭代均遵循以下约定：

1. **适用范围**：所有新固件特性、真机回归修复、跨平台刷机工具功能更新，以及三平台（Windows / macOS / Linux）CI 改进均先提交到 `dev`。
2. **更新说明维护要求**：
   - 每次关键固件改动或发版前，均须在本文档顶部「固件版本更新记录」或「Astra Flasher 版本记录」中追加对应条目，写明 **短 Commit SHA / 版本标签、日期、变更摘要、真机验证状态与潜在风险/回退说明**；
   - 提交信息遵循 Conventional Commits（如 `feat(...)` / `fix(...)` / `docs(...)` / `ci(...)`），便于 Astra Flasher 在「编译固件」页自动抓取并直达对应提交详情。
3. **测试版发包方式**：
   - 在 `dev` 分支推送带预发布后缀的标签（如 `flasher-v1.0.0-dev.3`、`flasher-v1.1.0-beta.1`），GitHub Actions 将自动构建并发布 **Windows x64 (`.exe`) + macOS Universal (`.app.zip`) + Linux x64 (`.tar.gz`)** 预发布测试包与统一 `SHA256SUMS.txt`。
4. **风险提示**：`dev` 分支包含最新实验性修复，刷入真机前请先通过 Astra Flasher 的「镜像体检」与「零写入预演」，并确保持有本机原厂 `nflasha15.bin` + `nflasha5.bin` 备份。

---

## `main` 分支稳定版与合入说明

`main` 是**面向稳定复现与正式发布的主干分支**，定位如下：

1. **合入准入门槛（`dev → main`）**：
   - 固件侧：宿主 C 单元测试（`test_bridge_media.c`）与 Python 回归测试全部通过，且核心拍照/录像/回放/无线/触控已在 ZV-E10 真机完成实测验收；
   - 刷机软件侧：Rust 单元测试全部通过，本机端到端编译 + `e2fsck -fn` 校验通过，且 Windows / macOS / Linux 三平台 CI 全绿；
   - 文档侧：4 语言 README（简中 / EN / 繁中 / 日本語）与本 `CHANGELOG.md` 同步更新。
2. **未来 `main` 分支更新说明规范**：
   - 每次 `dev → main` 合并后，将已验收的周期改动汇总归档到「`main` 分支稳定版记录」并注明对应合并 Commit SHA 与版本号；
   - 推送正式标签（如 `flasher-v1.0.0`，不含 `-dev`/`-beta` 后缀）后，GitHub Actions 自动发布三平台 **Release 正式版**（非 Pre-release）。

---

## 固件版本更新记录（`dev`）

### `[dev-latest]` `6d9e43f`（2026-12-28）— 11 项真机回归修复 & Creators' App BLE GATT 匹配
- **重点修复**：集中修复 11 项真机实测回归问题，对齐 Creators' App BLE GATT UUID 匹配逻辑（涉及 `appFwBoot_g4host.c`、`bridge_input/ipc/isp/optics/pwrsave/ui60/usb` 与 `target_real.h`）。
- **验证状态**：宿主机 C 单测与真机编译镜像（`e2fsck -fn` 零错误）通过，待真机综合复测后合入 `main`。
- **查看提交**：[6d9e43f](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/6d9e43f)

### `beefa2c` / `d2456c8`（2026-12-27）— USB MSC 驱动接管、录像提示音、PrFILE2 12 目录与四点触摸校准
- **USB MSC**：新增 `/dev/mmca` `BLKGETSIZE64` 容量预检与 `libInfraMediaCommon.so` `mcmn_drv_open`/`close` 自动接管与退盘释放。
- **录像音频**：补全录像开始/结束提示音（ADF `0x0204` `slot=5/6` 零音量回退 `3` + `mpr::SetIssueEvent(0x1006/0x1007)` 异步音频线程兜底播音）。
- **LIRO 多滤镜包**：支持 PrFILE2 `A:/` 12 目录直扫与流式读取，完整兼容 ≥64GB exFAT SDXC 卡无 `/mnt/sd` 场景。
- **Cokee 第 12 项**：新增「触摸校准」（45 秒乱序四角采点、中心 `[64..191]` 零漂移边缘线性拉伸、原子落盘 `/setting/astra/dg2tp.bin`）。
- **查看提交**：[beefa2c](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/beefa2c) · [f1d4938](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/f1d4938)

### `73c3f78`（2026-12-27）— 相册滑动切图花屏修复
- 修复左右滑动切图花屏：`appFw:dmm_alloc_core` `0x64d -> 0x389(4)+0x50b3f(1)` 双池重映射，并修正 `dmm_get_unit_size` 指针签名 ABI。
- **查看提交**：[73c3f78](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/73c3f78)

### `1d3f132` / `d7f3f56`（2026-12-26）— 全屏触控死区解除 & HDMI 触摸对焦对齐
- 通过 `SetResourceTpMode(0)` + 底层 `touch_rect_tbl` 实时联锁解除硬件边缘触控死区（`touch_fullscreen=1`）。
- 修复 HDMI 触摸对焦冗余 `PID 0x408b` 与 `PID 0x4122` `13B -> 12B` 缩容。
- **查看提交**：[1d3f132](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/1d3f132) · [d7f3f56](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/d7f3f56)

---

## Astra Flasher 刷机软件版本记录

### `flasher-v1.0.0-dev.3`（`11e9450` ~ `3077713` · 2026-12-28）
- **三平台原生支持**：新增 **macOS Universal（Apple Silicon + Intel `.app.zip`）** 与 **Linux x64（`.tar.gz` 附 `.desktop` 与 `99-sony-zve10.rules`）** 完整适配与 GitHub Actions 三平台并行构建。
- **一键环境编译自检（`--env-check`）**：在「编译固件」页与 CLI 中新增环境编译自检，实测 `git`、`uv`、工作区隔离缓存读写、`uv + ziglang + pyelftools` ARMv7 交叉编译烟雾测试与内置纯 Rust `ext2` 引擎，并按当前系统给出缺失项安装命令。
- **GitHub 版本直观展示与更新说明直达**：内联展示目标分支最近 6 条固件/软件更新摘要，提供一键跳转对应 commit、分支更新日志、本 `CHANGELOG.md` 与「相机/本地 → 远端」两版差异对比页。
- **向导第 1 步直达 Pico 注入 & 全分区备份**：在「连接相机 → 有线 Fastboot」直接内置 Pico `stage1` 注入面板；新增 Fastboot / Wi-Fi / USB **全分区备份**（GUI + CLI `--backup-all` 与 `--pico-inject`）。
- **界面排版与浏览器打开修复**：修复超长提交标题撑宽卡片与文字重叠问题；修复 Windows 下直接拉起 `explorer.exe` 触发 `0xc0000142` 的问题，改为原生 `ShellExecuteW` 打开并同步支持右键复制网址。

### `flasher-v1.0.0-dev.2`（`a358985` · 2026-12-28）
- **分支统一**：将刷机软件与固件合并至同一 `dev` 分支维护，清理冗余的 `flasher/dev` 与 `flasher/release` 分支。
- **纯本机一键编译固件（免 WSL）**：新增「编译固件」页，默认直填 GitHub 地址（亦支持本地目录 / 源码 `.zip` / 已编译 `.so`）；内置**纯 Rust `ext2` 原地注入引擎**（免 WSL、免远端 Linux，自动隔离 `uv`/`zig` 缓存，端到端 ~10 秒生成通过 `e2fsck -fn` 的 300 MiB 镜像并自动离线体检）。
- **三方版本识别**：自动提取相机固件版本（`/version.txt`）、相机当前 Astra 版本（`/log/astra/version.txt`）与镜像内嵌 Astra 版本戳（`git_sha` / `build_time` / `target`）。
- **清除 WBI1 前 512 字节**：在「备份与救砖」新增仅限 Fastboot 的独立高风险操作（3 项双重确认 + 写后 512 字节全零回读核验）。
- **一键导出软件与相机日志 `.zip`**：持久化记录软件全会话日志与脱敏诊断快照，支持指定相机日志目录、额外手选文件及导出前同步拉取相机日志，打包带 `manifest.json` 校验清单的压缩包。
- **Release**：[flasher-v1.0.0-dev.2](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/flasher-v1.0.0-dev.2)

### `flasher-v1.0.0-dev.1`（`fcff3eb` · 2026-12-28）
- **Rust 原生极简桌面端首发**：零 Python、零外部 DLL 的单文件 Windows x64 桌面刷机工具（`egui / eframe`），内置应用图标与 PE 版本信息。
- **安全与体验**：默认离线安全启动、每次启动必读免责说明与详细使用指南、先连相机 4 步向导、Wi-Fi 多网卡 + ARP 并发自动发现相机 IP、全原生 Fastboot / Wi-Fi / USB 三通道引擎。
- **Release**：[flasher-v1.0.0-dev.1](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/flasher-v1.0.0-dev.1)

---

## `main` 分支当前稳定基线记录

### `a56e7ff`（当前 `main` 稳定基线）
- 合并并稳定包含：`dev @ 9af8041` + `testing @ 1ec764c` + `2a2920a`（`ZVLOOK01` 格式致谢）。
- **已验证稳定特性**：ZV-E10 双拨轮 `WHEEL2`/`WHEEL3` 对齐与相册波轮同向翻页修复（`fb98923` / `9487525`）、5GHz Wi-Fi 原生四代 `Backup_write/read` 直通与 NVRAM 挂钩（`1ec764c` / `07349d1`）、BLE `PairingEnabled` / `ScanRsp` / GATT SE 追踪与 `8000CC00`/`8000EE00` 注入（`d1b3808` / `9af8041`）、LIRO 多滤镜包切换、休眠 S1/S2 防盲拍与重力原厂透传。
- **与 `dev` 的差异**：`dev` 相对 `main` 新增了全屏触控死区修复（`1d3f132`）、相册滑屏双池 DMM 修复（`73c3f78`）、USB MSC `/dev/mmca` / 录像提示音 / PrFILE2 12 目录 / 四点触摸校准（`beefa2c`）、11 项真机回归修复（`6d9e43f`）以及 Astra Flasher 跨平台桌面工具（`tools/flasher_rs/`）；待真机综合复测完毕后将统一合并至 `main` 并发布稳定版。
