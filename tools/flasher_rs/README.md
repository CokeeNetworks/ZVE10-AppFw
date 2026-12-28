# ZV-E10 Astra Flasher（Rust 原生跨平台桌面刷机工具）

纯 Rust 原生 GUI（`egui / eframe`）+ 全原生三通道刷写与本机固件编译引擎，全面支持 **Windows x64 / macOS Universal (Apple Silicon + Intel) / Linux x64**（零 Python、零 WebView2、零外部 DLL 依赖，不含任何索尼专有固件）。

> 源码与固件统一维护在同一仓库的 `dev` / `main` 分支中，通过推送 `flasher-v*` 标签由 GitHub Actions 自动编译发布三平台安装包：
> <https://github.com/CokeeNetworks/ZVE10-AppFw/releases>

## 平台安装与权限说明

- **Windows x64**：下载单文件 `AstraFlasher-*.exe` 直接双击运行（Fastboot/USB 需用 Zadig 绑定 WinUSB 驱动）。
- **macOS (Apple Silicon & Intel)**：下载 `AstraFlasher-*-macOS-universal.zip` 解压得到 `Astra Flasher.app`；未签名构建首次打开如遇 Gatekeeper 拦截，在终端运行 `xattr -cr "Astra Flasher.app"` 后双击启动。
- **Linux x64 (X11 / Wayland)**：下载 `AstraFlasher-*-linux-x86_64.tar.gz` 解压运行 `./astra-flasher`；包内附 `99-sony-zve10.rules`，复制到 `/etc/udev/rules.d/` 并执行 `sudo udevadm control --reload-rules && sudo udevadm trigger` 即可免 `sudo` 访问 USB/Fastboot/Pico。

## 核心特性

- **启动必读免责与使用说明**：每次启动先展示完整的免责声明、安全红线、开源仓库地址与详细使用指南，需勾选确认后才进入主界面。
- **一键环境编译自检（`--env-check`）**：在「编译固件」页可一键实测本机 `git`、`uv`、工作区隔离缓存可写性、`uv + ziglang + pyelftools` ARMv7 Thumb-2 交叉编译烟雾测试、内置纯 Rust `ext2` 引擎与可选 `debugfs`，并按当前系统（Windows / macOS / Linux）给出缺失项安装命令。
- **极简居中 4 步向导**：轻盈浅色默认主题 + 顶栏一键深色切换，按「① 连接相机 → ② 选择镜像 → ③ 预演核对 → ④ 执行刷写」推进，默认以**离线安全模式**启动（禁止任何 USB/串口/局域网访问）；支持原生文件选择器与拖放 `.bin` / `.zip`。
- **全原生三通道**：
  - **有线 Fastboot (`18D1:4EE0`)**：基于 `nusb` (WinUSB)，内嵌开源 `stage1.bin` / `stage2-flash.bin`、1 MiB `libsparse`、断点续传、跳过前回读校验、写后全分区 SHA-256 校验、FAT 日志提取、原厂 `/usr` 恢复、高风险独立 **修复 WBI1** 与 **清除 WBI1 前 512 字节**（均强制 3 项双重确认 + 写后 512 字节回读核验）；内置 Pico (`zve10_uart_od 15`) 串口注入。
  - **Wi-Fi (`TCP 7777`)**：多网卡 + ARP 并发自动发现相机 IP、差量/全量刷写、写前清熔断、SYNC + 逐块回读校验、分区备份、开机日志拉取与重启。
  - **USB 开机模式 (`054C:0D95 / 0336`)**：Sony Senser 3 轮挑战认证、分区备份、清熔断与带 SHA-256 回读校验的 `zve10_agent.so` 部署（免 Pico 起步）。
- **本机一键拉取源码与编译固件（「编译固件」页）**：
  - 项目来源默认直填 GitHub 地址（`https://github.com/CokeeNetworks/ZVE10-AppFw`），也支持选择本地项目目录、本地源码压缩包 `.zip` 或本地已编译 `.so` 文件。
  - 自动对比本地源码、远端提交、相机当前运行的 Astra 版本（`/log/astra/version.txt`）、镜像内嵌版本戳与刷机软件新版本标签。
  - **纯本机电脑编译**：内置纯 Rust `ext2` 原地注入引擎（免 WSL、免远端 Linux，自动隔离 `uv`/`zig` 工作区缓存，~10 秒生成并通过 `e2fsck -fn` 零错误校验的 300 MiB `nflasha15` 镜像），同时保留可选本地 WSL (`debugfs`)、仅编译 `appFwBoot_real.so` 与 `build_prod_image.py` 从零组装模式；编译完成后自动全量离线体检，一键选用进入刷写或差量刷写。
- **一键导出软件与相机日志并打包 `.zip`（「日志」页）**：
  - 持久化记录软件全会话运行日志与脱敏诊断快照（`app_session.log` / `current_job.log` / `diagnostics.json`）；
  - 支持指定相机日志目录（递归打包，自动防 `.zip` 套娃）、额外多选手选日志文件，硬件模式下可选导出前同步拉取相机最新日志（Wi-Fi / Fastboot）；
  - 一键生成带 `manifest.json` 逐文件 SHA-256 清单的 `AstraLogs_YYYYMMDD_HHMMSS.zip`（支持指定目录或「另存为 .zip」），并可一键定位打开所在目录。

## 本机编译与发版

```bash
# 单元测试
cargo test

# 开发版（顶栏显示 DEV 开发版角标）
cargo build --release --target x86_64-pc-windows-msvc

# 正式版（顶栏显示 RELEASE 正式版角标）
cargo build --release --target x86_64-pc-windows-msvc --no-default-features --features release-channel
```

推送标签自动触发 GitHub Actions 云端发布：
- 测试版（Pre-release）：`git tag flasher-v1.0.0-dev.2 && git push origin flasher-v1.0.0-dev.2`
- 正式版（Release）：`git tag flasher-v1.0.0 && git push origin flasher-v1.0.0`

## CLI 离线自检命令

双击 `.exe` 直接打开原生桌面窗口；也可在终端执行无头核验：

```powershell
.\AstraFlasher-Dev.exe --version
.\AstraFlasher-Dev.exe --self-check
.\AstraFlasher-Dev.exe --env-check
.\AstraFlasher-Dev.exe --pico-inject [COM7] [--duration 15] [--no-reset]
.\AstraFlasher-Dev.exe --backup-all --transport fastboot [--output .\firmware\backup]
.\AstraFlasher-Dev.exe --audit <path\to\nflasha15.bin|release.zip>
.\AstraFlasher-Dev.exe --diff <new.bin> <base.bin> [chunk_kb]
.\AstraFlasher-Dev.exe --dry-run <new.bin> --base <base.bin> --transport fastboot
.\AstraFlasher-Dev.exe --build-test <repo_dir_or_url> --base <base_nflasha15.bin>
```
