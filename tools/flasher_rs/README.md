# ZV-E10 Astra Flasher (Rust 原生桌面版)

纯 Rust 原生 GUI（`egui / eframe`）+ 全原生三通道刷写引擎，编译为**单个独立 `.exe`**（约 4.3 MB，零 Python、零 WebView2、零外部 DLL 依赖，不含任何索尼专有固件）。

## 核心特性

- **视觉与交互**：极简轻盈浅色默认主题 + 顶栏一键深色切换，按「① 连接相机 → ② 选择镜像 → ③ 预演核对 → ④ 执行刷写」推进，支持先连相机确认在线或跳过连接做离线体检/预演，专业参数默认收在可折叠抽屉中；支持原生文件选择框与拖放 `.bin`/`.zip`。
- **安全模式切换**：默认启动为**离线安全模式**（禁止任何 USB/串口/局域网访问）；需连相机时在顶栏切换至**硬件连接模式**，所有真实刷写、原厂恢复、WBI1 修复与刷写中止均强制二次确认。
- **全原生三通道**：
  - **有线 Fastboot (`18D1:4EE0`)**：基于 `nusb` (WinUSB)，内嵌开源 `stage1.bin` / `stage2-flash.bin`、1 MiB `libsparse`、断点续传、跳过前回读校验、写后全分区 SHA-256 校验、FAT 日志提取、原厂恢复与独立 WBI1 512 B 恢复；内置 Pico (`zve10_uart_od 15`) 串口注入。
  - **Wi-Fi (`TCP 7777`)**：局域网并发扫描、差量/全量刷写、写前清熔断、SYNC + 逐块回读校验、分区备份、开机日志拉取与重启。
  - **USB 开机模式 (`054C:0D95 / 0336`)**：Sony Senser 3 轮挑战认证、分区备份、清熔断与带 SHA-256 回读校验的 `zve10_agent.so` 部署。

## 编译开发版与正式版

```bash
# 单元测试
cargo test

# 开发版（顶栏显示 DEV 开发版角标）
cargo build --release --target x86_64-pc-windows-gnu

# 正式版（顶栏显示 RELEASE 正式版角标）
cargo build --release --target x86_64-pc-windows-gnu --no-default-features --features release-channel
```

## CLI 离线自检命令

双击 `.exe` 直接打开原生桌面窗口；也可在终端执行无头离线核验：

```powershell
.\AstraFlasher-Dev.exe --version
.\AstraFlasher-Dev.exe --self-check
.\AstraFlasher-Dev.exe --audit <path\to\nflasha15.bin|release.zip>
.\AstraFlasher-Dev.exe --diff <new.bin> <base.bin> [chunk_kb]
.\AstraFlasher-Dev.exe --dry-run <new.bin> --base <base.bin> --transport fastboot
```
