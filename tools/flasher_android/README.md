# Astra Flasher Android

Android 10 及以上，ARM64，Material 3。开发测试版与桌面版共享 Rust 镜像体检、差量计算、预演、分区限制和回读代码。未在真实手机和相机上验证，首次测试建议只做离线体检和只读操作。

## 使用范围

- 默认离线。导入 300 MiB BIN 或包含镜像的 ZIP，支持基准差量和全量预演。选择文件时会复制到应用内部，导入上限为 512 MiB。ZIP 的清单随包校验，单独选择 BIN 不会读取同目录的其他文件。正式刷写需额外约 300 MiB 内存。
- Wi-Fi 需相机已有 Astra Agent。直连相机热点可自动填入网关地址，普通局域网请手动输入相机 IPv4，端口 7777。仅允许私网或链路本地 IPv4。该通道未提供对端加密身份认证，请核实相机和地址。支持日常刷写、断点续传、重置熔断、备份、日志与重启。
- USB OTG 需手机支持 USB Host，且相机已运行匹配的 Astra Fastboot stage2 长会话。Android 使用系统 USB 授权，不安装 WinUSB。支持 Fastboot 探测、备份、刷写、日志、原厂恢复及 WBI1 维护。普通 Sony USB 模式仅识别，不自动切入服务模式。当前不含 Pico 注入、服务模式 Agent 部署、局域网自动发现或手机本地编译固件。
- 维护页将备份写入应用私有目录，再通过系统文件夹选择器导出并逐文件回读校验。请独立保存完整原厂备份及 backup_metadata.json。恢复 WBI1 需要完整的 60 MiB 文件和备份时记录的 SHA-256。移除应用会丢失内部数据。
- 刷写前需要连接探测、匹配当前目标和参数的预演、风险确认。变更目标或断点需重新预演。使用前台服务及唤醒锁降低后台中断风险。无法保证系统不杀进程，中断不会自动回滚。切勿强制停止、断电、断开 OTG 或切换网络。
- 开发包使用调试签名，只供本地测试，包名 com.astra.flasher。应用不内置相机分区镜像。

## 构建

从完整项目的 tools/flasher_android 目录运行。需要 JDK 21、Gradle 8.11.1、Android SDK 36、NDK 28.2.13676358、Rust stable 和 aarch64-linux-android 标准库。设置 ANDROID_HOME。NDK 位于其他目录时，PowerShell 脚本使用 -Ndk 参数，Linux 脚本读取 ANDROID_NDK_HOME。

```powershell
.\build-native.ps1
gradle :app:assembleDebug
```

```sh
bash build-native.sh
gradle :app:assembleDebug
```

APK 位于 app/build/outputs/apk/debug/app-debug.apk。执行 Gradle clean 会删除生成的 JNI 库，需再运行原生构建。Android 端所有 USB 操作只在单个后台工作线程内同步调用。JNI 不保存跨任务 USB 引用。

## 集中验证

1. 在桌面运行 `cargo test --manifest-path native/Cargo.toml`。如有本地合法镜像，把 image.bin 和 base.bin 放入独立目录并设置 ASTRA_TEST_IMAGES，然后运行 `cargo test --manifest-path native/Cargo.toml offline_mobile_plans -- --ignored --nocapture`。测试不会连接设备。
2. 手机验证离线导入、错误文件拒绝、旋转屏幕、切换深色、通知权限拒绝、导出目录不可写、存储空间不足。核对离线模式没有硬件访问。
3. 使用已准备好的相机分别验证 Wi-Fi 和 OTG 探测、USB 授权拒绝、多设备拒绝、设备拔插失效、备份导出和哈希一致性。用模拟设备测试中断和恢复。禁止在真机写入中人为断电。
4. 确认可恢复的原厂备份、供电及救援条件后，再对专用测试机验证全量、差量、续传、写后回读及独立恢复。记录机型、系统、相机版本、通道和导出日志，日志分享前清除个人信息。
