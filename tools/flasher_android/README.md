# Astra Flasher Android

Android 10 及以上，ARM64，Material 3。与桌面版共享统一版本号（由 `tools/FLASHER_VERSION` 与发版标签 `flasher-v*` 驱动，`versionCode` 自动按 semver 单调递增）及同一套 Rust 镜像体检、差量计算、预演、分区限制、纯 Rust `ext2` 注入、Fastboot stage2 接管、Sony Senser/Jiritsu（2.02/2.03）与 Pico `stage1` 注入核心代码。未在真实手机和相机上完成全流程验证，首次测试建议只做离线体检和只读操作。

## 使用范围

- **默认离线 & 安全门禁**：首次启动须确认零专有固件声明与安全红线；顶部常驻内置使用手册入口。导入 300 MiB BIN 或包含镜像的 ZIP（显示实时导入进度），展示逐项内部文件体检明细及「相机当前版本 vs 目标镜像版本」对比；支持基准差量和全量预演。选择文件时会复制到应用内部，导入上限为 512 MiB；正式刷写需额外约 300 MiB 内存。
- **Wi-Fi 通道（支持自定义端口，默认 `7777`）**：需相机已运行 Astra Wi-Fi Agent。支持**一键并发扫描局域网相机**与直连热点自动填网关，自动适配双 Wi-Fi 加速机型，按目标网段绑定非 VPN Wi-Fi 网络。仅允许私网或链路本地 IPv4（该通道未提供对端加密身份认证，请核实相机和地址）。支持日常刷写、断点续传、重置熔断、备份、日志与重启。
- **Fastboot OTG 通道（`18D1:4EE0`）**：支持已运行 Astra Fastboot stage2 长会话及**刚注入 stage1 后的自动 ABI 核验与 stage2 接管**，底层按 16 KiB 分块续写适配 Android usbfs 限制。支持 Fastboot 探测、备份、刷写、日志、独立重启、原厂恢复及 WBI1 前 512 字节清除/修复。
- **USB 开机模式通道（`054C:0D95` / `054C:0336`）**：手机 OTG 直连正常开机的相机（相机 USB 模式设为「大容量存储」），自动兼容 2.02 FileControl 与 2.03 Jiritsu（首次 MSC 切入 `0336` 服务模式时自动拉起系统 USB 授权弹窗并续接）。支持探测、原厂分区与全分区备份、重置熔断、**一键部署 Wi-Fi Agent（可选同步写入 `/etc/ld.so.preload`）** 及 2.03 `/tmp/jiritsu` 临时工作区检查/清理。
- **Pico OTG 注入 `stage1`（`2E8A:*` CDC-ACM）**：手机 OTG 直连刷有 `zve10_uart_od 15` 固件的 Pico，可自定义注入窗口（5~120 秒）与是否跳过 GP27 复位，退出自动释放 UART；完成后 30 秒内改插相机切 Fastboot 即可全流程免电脑救砖/刷机。
- **离线 `.so` 快速注入镜像（纯 Rust）**：无需电脑，导入 300 MiB 底包与已编译的 32 位 ARM `appFwBoot_real.so`（严格 ELF/无 `PT_TLS` 门禁），纯 Rust 秒级同步替换 `/lib/appFwBoot.so` 与 `/tool/LeakTracer.so`，自动执行全量离线体检，直接载入刷写向导并支持导出新镜像。
- **备份、存储管理与诊断日志**：维护页展示本机私有目录备份清单与 `nflasha5` SHA-256（支持一键填入 WBI1 修复框、导出并逐文件回读校验、以及保留备份前提下清理导入/注入缓存）。日志导出 ZIP 自动附带 `manifest.json` 校验清单。移除应用会丢失内部数据，请务必独立保存原厂备份及 `backup_metadata.json`。
- **刷写保护**：写入前须通过探测、预演匹配、多级风险确认与 20% 电量门控；刷写/恢复完成后自动弹窗并常驻**清除 WBI1 前 512 字节**提醒入口。使用前台服务与唤醒锁降低中断风险，切勿断电、拔线或强制停止。
- 开发测试包使用调试签名，包名 `com.astra.flasher`。应用不内置相机分区镜像。

## 构建

从完整项目的 `tools/flasher_android` 目录运行。需要 JDK 21、Android SDK 36、NDK 28.2.13676358、Rust stable 和 `aarch64-linux-android` 标准库（已内置 Gradle 8.11.1 Wrapper，无需全局预装 Gradle）。设置 `ANDROID_HOME`；NDK 位于其他目录时，PowerShell 脚本使用 `-Ndk` 参数，Linux/macOS 脚本读取 `ANDROID_NDK_HOME`。

```powershell
.\build-native.ps1
.\gradlew.bat :app:assembleDebug
```

```sh
bash build-native.sh
./gradlew :app:assembleDebug
```

APK 位于 `app/build/outputs/apk/debug/app-debug.apk`。执行 Gradle clean 会删除生成的 JNI 库，需再运行原生构建。Android 端所有 USB 操作只在单个后台工作线程内同步调用，JNI 不保存跨任务 USB 引用。

## 集中验证

1. 在桌面运行 `cargo test --manifest-path native/Cargo.toml`。如有本地合法镜像，把 image.bin 和 base.bin 放入独立目录并设置 ASTRA_TEST_IMAGES，然后运行 `cargo test --manifest-path native/Cargo.toml offline_mobile_plans -- --ignored --nocapture`。测试不会连接设备。
2. 手机验证离线导入、错误文件拒绝、旋转屏幕、切换深色、通知权限拒绝、导出目录不可写、存储空间不足。核对离线模式没有硬件访问。
3. 使用已准备好的相机分别验证 Wi-Fi 和 OTG 探测、USB 授权拒绝、多设备拒绝、设备拔插失效、备份导出和哈希一致性。用模拟设备测试中断和恢复。禁止在真机写入中人为断电。
4. 确认可恢复的原厂备份、供电及救援条件后，再对专用测试机验证全量、差量、续传、写后回读及独立恢复。记录机型、系统、相机版本、通道和导出日志，日志分享前清除个人信息。
