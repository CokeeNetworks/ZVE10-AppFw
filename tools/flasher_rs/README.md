# ZV-E10 Astra Flasher（Rust 原生跨平台桌面刷机工具）

纯 Rust 原生 GUI（`egui / eframe`）+ 全原生三通道刷写与本机固件编译引擎，全面支持 **Windows x64 / macOS Universal (Apple Silicon + Intel) / Linux x64**（零 Python、零 WebView2、零外部 DLL 依赖，不含任何索尼专有固件）。

> 源码与固件统一维护在同一仓库的 `dev` / `main` 分支中，通过推送 `flasher-v*` 标签由 GitHub Actions 自动编译发布三平台安装包：
> <https://github.com/CokeeNetworks/ZVE10-AppFw/releases>

## 刷写前检查

桌面刷机工具仅维护 Rust 版。固件编译和底层维护脚本仍可能使用 Python。

1. 先选镜像并运行零写入预演。更换镜像、差量基准、写入参数、Wi-Fi 地址或续传断点后，请重新预演。预演不验证真机状态。
2. 进入硬件模式后只连接目标相机，确认窗口中核对设备和镜像。刷写期间会额外使用约 300 MiB 内存固定镜像。差量和续传会先核对跳过的区间，所有正式刷写均强制回读。窗口在任务结束前不接受正常关闭请求，强制结束进程仍会中断任务。
3. 原厂 /usr 恢复会自动执行预演，完成后停留在 Fastboot。WBI1 清除和恢复需要单独确认。恢复只接受本机完整的 60 MiB 备份，需同时保留同目录的 `backup_metadata.json`。无清单的旧备份需提供备份时独立保存的 SHA-256。摘要只能核对内容，设备归属需自行确认。
4. Windows 启动 Zadig 前核验 Authenticode 签名和发布者。驱动恢复仅处理独占驱动包的在线 WinUSB 实例。Linux 随包规则与程序生成规则共用同一文件，Pico 串口规则限定为 `2e8a:000a`。macOS 无法唯一确定相机磁盘或卸载失败时会停止 USB 模式切换。

## 平台安装与权限说明

- **Windows x64**：下载单文件 `AstraFlasher-*.exe` 直接双击运行（Fastboot/USB 需用 Zadig 绑定 WinUSB 驱动）。
- **macOS (Apple Silicon & Intel)**：下载 `AstraFlasher-*-macOS-universal.zip` 解压得到 `Astra Flasher.app`；未签名构建首次打开如遇 Gatekeeper 拦截，在终端运行 `xattr -cr "Astra Flasher.app"` 后双击启动。
- **Linux x64 (X11 / Wayland)**：下载 `AstraFlasher-*-linux-x86_64.tar.gz` 解压运行 `./astra-flasher`；包内附 `99-sony-zve10.rules`，复制到 `/etc/udev/rules.d/` 并执行 `sudo udevadm control --reload-rules && sudo udevadm trigger` 即可免 `sudo` 访问 USB/Fastboot/Pico。

## 核心特性

- **启动必读免责与使用说明**：每次启动先展示完整的免责声明、安全红线、开源仓库地址与详细使用指南，需勾选确认后才进入主界面。
- **一键环境编译自检（`--env-check`）**：在「编译固件」页可一键实测本机 `git`、`uv`、工作区隔离缓存可写性、`uv + ziglang + pyelftools` ARMv7 Thumb-2 交叉编译烟雾测试、内置纯 Rust `ext2` 引擎与可选 `debugfs`，并按当前系统（Windows / macOS / Linux）给出缺失项安装命令。
- **极简居中 4 步向导**：轻盈浅色默认主题 + 顶栏一键深色切换，按「① 连接相机 → ② 选择镜像 → ③ 预演核对 → ④ 执行刷写」推进，默认以**离线安全模式**启动（禁止任何 USB/串口/局域网访问）；支持原生文件选择器与拖放 `.bin` / `.zip`。
- **全原生三通道**：
  - **有线 Fastboot (`18D1:4EE0`)**：基于 `nusb` (WinUSB)，全 USB 操作带硬超时与中止感知、自动校验 USB Configuration 与端点并输出 `stage2` eMMC/USB 诊断变量；内嵌开源 `stage1.bin` / `stage2-flash.bin`、1 MiB `libsparse`、断点续传、跳过前回读校验、写后全分区 SHA-256 校验、流式备份（`.part` + `fsync` + 磁盘独立重读校验）、FAT 日志提取、原厂 `/usr` 恢复、高风险独立 **修复 WBI1** 与 **清除 WBI1 前 512 字节**；内置 Pico (`zve10_uart_od 15`，含 `group_gap` 时序与长度防护) 串口注入。
  - **Wi-Fi (`TCP 7777`)**：多网卡 + ARP 并发自动发现相机 IP、差量/全量刷写、写前清熔断、SYNC + 逐块回读校验、分区备份、开机日志拉取与重启。
  - **USB 开机模式 (`054C:0D95 / 0336`)**：完整支持 **ZV-E10 2.02（FileControl `0xFF01`）与 2.03（Jiritsu `0x40`）**：
    - 严格按响应头长度界定读取（彻底修复 Windows 32 KiB ZLP 处阻塞）、跳过空包并同步校验 `sequence` 与 `pFunc`；
    - 跨平台握手：macOS 自动 `ioreg` + `diskutil unmountDisk`（严禁 `eject`）+ BBB SCSI `INQUIRY` + `0336` 稳定等待；Linux 自动 `detach_and_claim_interface(0)`；Windows 精准区分 `0D95`/`0336` 驱动缺失、回退 `0994` (HID) 与 USB 栈挂死；
    - 2.03 兼容：只读探测自动降级至零写入 Jiritsu `GET_FILE (0x4008)` + AES-128-CTR 解密；2.03 备份/清熔断/推送 Wi-Fi Agent 自动发 `MOUNT (cmd 2)` 并启动 MIT 开源 440 B `launch.so` 临时 RAM 会话（含防覆盖检查、双端分块 SHA-256 校验、退出清理校验及独立的「检查/清理残留 Jiritsu 工作区」工具）。
- **USB 驱动快速安装与切换助手（Windows / Linux / macOS）**：
  - 实时读取当前已连接相机（`054C:0D95` / `054C:0336` / `18D1:4EE0`）绑定的实际驱动名（精准识别 `USBSTOR` / `libusb0` / `WinUSB`）；
  - Windows 支持**一键下载/更新并提权启动官方 Zadig (`pbatard/libwdi`)** 安装 `WinUSB`，并支持**一键卸载自定义 WinUSB 恢复原厂存储驱动 (`USBSTOR`)** 与直达设备管理器；
  - Linux 一键生成 `99-sony-zve10.rules` udev 规则；macOS 提供原生权限与免驱指引。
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
.\AstraFlasher-Dev.exe --driver-status
.\AstraFlasher-Dev.exe --install-driver [--update]
.\AstraFlasher-Dev.exe --jiritsu-workspace inspect
.\AstraFlasher-Dev.exe --jiritsu-workspace reset --confirm-cold-boot
.\AstraFlasher-Dev.exe --pico-inject [COM7] [--duration 15] [--no-reset]
.\AstraFlasher-Dev.exe --backup-all --transport fastboot [--output .\firmware\backup]
.\AstraFlasher-Dev.exe --audit <path\to\nflasha15.bin|release.zip>
.\AstraFlasher-Dev.exe --diff <new.bin> <base.bin> [chunk_kb]
.\AstraFlasher-Dev.exe --dry-run <new.bin> --base <base.bin> --transport fastboot
.\AstraFlasher-Dev.exe --build-test <repo_dir_or_url> --base <base_nflasha15.bin>
```

## 致谢与上游引用（Acknowledgements & References）

Astra Flasher 的刷机通道、2.03 USB 服务模式兼容、BootROM Fastboot 与驱动安装方案参考或直接集成了以下开源研究与工具，谨此致谢：

| 项目 | 作者 | 协议 | 用途与参考内容 |
| :--- | :--- | :--- | :--- |
| [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | dino2048 | MIT | 预编译开源 `stage1.bin` / `stage2-flash.bin`、Pico BootROM 注入协议与时序、Windows 长度界定 Senser 帧读取研究（`zve10_senser.py`）、ZV-E10 2.03 Jiritsu `GET_FILE` / `MOUNT` / 440 B 开源加载器 `launch.S`/`launch.so` 及工作区清理协议 |
| [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | nolan2628 | 见原仓库 | ZV-E10 USB 服务模式（Senser / Jiritsu）协议观测、macOS 握手顺序（`unmountDisk` + SCSI `INQUIRY` + `0336` 等待）与 Windows 驱动/USB 挂死诊断思路参考 |
| [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) | ma1co | MIT | Sony Senser USB 三轮认证与底层协议文档 |
| [pbatard/libwdi (Zadig)](https://github.com/pbatard/libwdi) | Pete Batard | GPLv3 | Windows 一键快速下载与拉起的官方开源 WinUSB 驱动安装工具（[zadig.akeo.ie](https://zadig.akeo.ie/)） |
| [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | nolan2628 | GPLv3 | 原始跨代架构与刷机安全红线基线 |

完整第三方许可声明详见仓库根目录 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)。
