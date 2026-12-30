# 更新日志与版本说明（CHANGELOG）

本文档记录 **ZVE10-AppFw** 固件源码与 **Astra Flasher** 跨平台桌面刷机工具在 **`dev`（开发分支）**、**`testing`（测试验证分支）** 与 **`main`（稳定主干）** 各分支的完整版本变更说明与发版规范。

> 跳转导航：[各分支统一更新说明规范](#各分支统一更新说明规范) · [固件版本记录（`dev`）](#固件版本更新记录dev) · [Astra Flasher 刷机软件版本记录](#astra-flasher-刷机软件版本记录) · [测试分支记录（`testing`）](#testing-分支更新记录) · [稳定主干记录（`main`）](#main-分支稳定基线记录)

---

## 各分支统一更新说明规范

自 `2026-12-29` 起，本仓库所有活跃分支（`dev` / `testing` / `main`）的每次 GitHub 更新均须同步发布更新说明，确保用户无论在 GitHub 网页、Releases 还是 Astra Flasher 刷机软件内都能直达每个分支的完整变更记录：

1. **分支内同步维护 `CHANGELOG.md`**：
   - 每次在 `dev`、`testing` 或 `main` 推送固件或工具更新时，须在对应分支的 `CHANGELOG.md` 顶部追加条目，写明 **分支名、短 Commit SHA、日期、核心修复/特性、测试验收状态与风险/回退说明**；
   - 提交信息遵循 Conventional Commits（`feat(...)` / `fix(...)` / `docs(...)` / `ci(...)`），便于 Astra Flasher 在「编译固件」页自动抓取并直达提交详情。
2. **同步发布 GitHub Release 更新说明（零索尼专有固件）**：
   - **固件里程碑更新说明**：推送 `fw-<branch>-<sha>`（如 `fw-dev-8832054`、`fw-main-a56e7ff`、`fw-testing-2a2920a`）并创建对应的 GitHub Release（`dev`/`testing` 标记为 `Pre-release`），仅发布纯文字更新说明与源码/自测摘要，**严禁上传任何索尼专有固件镜像**；
   - **Astra Flasher 软件发版**：推送 `flasher-v*` 标签（预发布带 `-dev.N` / `-beta.N`，正式版不带后缀），由 GitHub Actions 自动构建并发布 **Windows x64 (`.exe`) + macOS Universal (`.app.zip`) + Linux x64 (`.tar.gz`)** 与 `SHA256SUMS.txt`。
3. **`dev → main` 合入准入门槛**：
   - 固件侧：宿主 Linux C 单元测试（`test_bridge_media.c`、`test_warmboot_bridge.c`）与 Python 回归测试（`pytest tests/`）全通过，ARMv7 三目标交叉编译零告警，且核心拍照/录像/回放/无线/触控已在 ZV-E10 真机验收；
   - 刷机软件侧：Rust 单元测试、本机端到端编译 + `e2fsck -fn` 与三平台 CI 全绿；
   - 文档侧：本 `CHANGELOG.md` 与对应分支 GitHub Release 同步更新。
4. **安全提示**：`dev` 与 `testing` 分支包含最新实验性修复，刷入真机前请先通过 Astra Flasher 执行「镜像体检」与「零写入预演」，并确保持有本机原厂 `nflasha15.bin` + `nflasha5.bin` 备份。

---

## 固件版本更新记录（`dev`）

### `[dev-latest]` `4b3863b` / `b5db6b9`（2026-12-30）— 回放退出死锁与 Gamma 显示辅助枚举错位偏色根治、B 门定时器/VPH 监看辅助及 Flasher 精简加固
- **根治回放退出卡死及电池电量图标消失（DMM `0x64d` 4 槽池自锁死循环）**：
  - 实机日志与反汇编证实：`appFw:dmm_alloc_core`（`0x02b74098`）硬编码 `timeout=-1`，而 `SeqQueueVgaCache` 进入回放后连续申请 5 块 `0x64d`；主池 `0x00000389`（Bank `0x13`，严格 4 槽）满后第 5 次申请被四代 `dmm.ko` 永久挂死在等待队列，导致退出回放（`curr[4]->next[2]`）时 `Queue 0` 自锁在已清空的 `0x0` 画面。
  - 在 `g4host_bridge_dmm.h` 新增线程安全的 `0x64d` 活跃句柄追踪表，按同 Bank `0x13` 三池容量路由：`0x00000389`（4 槽）→ `0x00050b3f`（1 槽）→ `0x0000022d`（1 槽第二兜底），满 4 槽后绝不再触碰满主池，超 5 槽零 IPC 快速失败；在 `g4host_bridge_media.h` 挂钩 `appFw:dmm_free_core`（`0x02b73f78`）精确回收句柄并对无效句柄 `0xffff` 短路；在 `appFwBoot_g4host.c` `GOT[osal_snd_msg]`（`QID 0x0061003c`）加装线程作用域 `NO_WAIT` 双保险（将 `timeout=-1` 改写为 `0` 并置位 `flag |= 0x10`），确保池满 0ms 快速失败绝不阻塞。
- **根治开机屏幕偏色（Gamma 显示辅助枚举错位导致关闭态误开 HLG 709）**：
  - 反汇编 `appFw:0x02b27210` `tbb` 跳转表与 `0x034e3588` 枚举表证实：`set_gamma_disp_assist_leaf`（`0x02b15332`）入参为 `gamma_disp_assist_state`（`0=SLOG2, 1=SLOG3, 2=HLG2020, 3=HLG709, 4=INVALID/OFF`）。
  - 在 `g4host_bridge_extras.h` 新增 `g4extras_map_appfw_gamma_assist_state()` 精确映射全部 5 档枚举，确保开机默认关闭态（`4`）零 VPH 写入保持 100% 原厂屏幕色彩；开启 S-Log2 / S-Log3 / HLG(BT.2020) / HLG(709) 时经 `g4host_bridge_lcd_cal.h` VPH Slot0 + 16 源模板实时渲染，关闭后无损还原。
- **用户态 B 门定时器与五代拍摄/回放菜单持久化补全**：
  - 挂钩 `set_bulb_timer_leaf`（`0x02b198ae`）/ `cancel_bulb_timer_leaf`（`0x02b198d2`），在帧循环与 1Hz 心跳线程实现用户态 B 门定时到期停止（`0x020f004a` 主停止事件 + `450ms` S2 脉冲兜底，关机/挂起自动撤防）。
  - 补全间隔拍摄、录像中强调显示（红框）、回放显示对焦框、Gamma 显示辅助开关/类型、B 门定时器与全时 DMF 的 BKID 持久化，并解锁录像红框、回放对焦框与回放自定义键入口。
- **Astra Flasher 桌面端加固与 Android 预览版入库（`b5db6b9`）**：
  - 退役旧版 Python Web Flasher（`tools/flasher/` 及对应旧测试/文档），桌面端统一维护纯 Rust 版 `tools/flasher_rs/`；加固 Windows 驱动签验与恢复、Linux udev 规则复用、预演/回读/内存锁定安全提示；合入 Android ARM64 开发预览版源码（`tools/flasher_android/`，尚未通过真机验证）并同步四语 README。
- **验证状态**：ARMv7 三目标生产构建（`--no-ipc-probe`）`0 warnings / 0 errors`（`e_flags=0x05000002`、无 `PT_TLS`、仅 `GLIBC_2.4`）；`pytest tests/` **72 passed, 4 skipped**；`test_bridge_media.c`（含 Test 21 DMM 三池/NO_WAIT 与 Test 90 Gamma 枚举映射）与 `test_warmboot_bridge.c` 通过 `ziglang cc -Wall -Wextra -Werror` 交叉编译校验；生产镜像 ext2 回读校验通过（原厂 `/bin/im.elf`、`/lib/libObj.so`、`/lib/appFw.so` 100% 未改动）。
- **注意事项**：`dev` 分支为开发验证分支，`tools/flasher_android/` 仍属尚未真机验证的预览代码；刷入真机前请确保保留原厂 `nflasha15.bin` + `nflasha5.bin` 备份。
- **查看提交**：[4b3863b](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/4b3863b) · [b5db6b9](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/b5db6b9) · **Release 说明**：[fw-dev-4b3863b](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-4b3863b)

### `ec60027`（2026-12-30）— Creators' App BLE SMP 全链路配对、SD 自动建库、WBI/STR 冷热启动与四霍尔姿态修复、视频亮度解锁及 Issues `#10`–`#24` 收口
- **Creators' App 蓝牙连接与 BLE SMP 系统配对全链路打通**：校准 `BSA_BLE_SE_WRITE_EVT(17)` / `READ_EVT(18)` 枚举、`0x2b0` 配对转发缓冲及 `tBSA_BLE_SE_WRITE_MSG` 尾部偏移（`need_rsp=+0x26c`、`is_prep=+0x26d`，解决 `0xEE39` CCCD 写入无回执 18 秒超时断连）；将 `0xEE04` 注册为加密权限 `perm=0x22` 以触发手机发起 BLE SMP 配对与机身 `0x30000002` 配对确认弹窗；跟踪 `OPEN_EVT(20)`/`CLOSE_EVT(21)` `conn_id`，将五代 `ct=0x00030000` 配对状态通过 `BSA_BleSeSendInd` 从 `0xEE03` 推送手机，捕获 `ct=3, info=14` `pair_handle_judge_info`，并补齐 `ct=0x10005`（`info=3..20`）与 `ct=4`（`info=5/7`）兼容降级。
- **SD 卡插入显示剩余可拍 0 张 / 0 分钟修复**：当既有 SD 卡尚无 `PRIVATE/DATABASE` 目录时，在 `g4media_c_fsys_open` 对带创建标志的合法盘符路径自动逐级补建缺失父目录（`A:/PRIVATE`、`A:/PRIVATE/DATABASE`，兼容 `/` 与 `\` 分隔符并排除原厂 MR `CAMPR` 探测路径），消除 `0x80000030 -> sidb_err[0x409]`。
- **WBI / STR 冷热启动与物理关机全链路专项修复**：
  - **消除「系统出错」（`0x2bf`）阻断关机与异常退化为冷启动（`im_factor=0x90`）**：真机物理拨片关机派发 `0x0002 st=1` 及进入 `scr_power_off`（`0x2bc`）瞬间立即置位 `poweroff_quiesce`；在 `g4wls_ble_compat_error` 兼容 `bsa_server` 已退出时的幂等关停返回码 `err=2`（`ct=1`、`ct=3/info=7`、`ct=0x10005/info=1,3`）；屏蔽 `INFRA_NOTIFY_BLUETOOTH_ERROR` 弹窗、规范化 `set_off_factor`（`0x31`/`0x15 -> 0x0e`）、补齐 `action 0x2121` 运行态合盖不关机补丁，并在 `pcm::open_screen` 拦截 `cur=0x2bc -> next=0x2bf` 抢占。
  - **冷/热启动翻转屏四霍尔 3-bit 真值表校准（Issue `#22`）**：过滤冷启动 `GetEventStatus` 未初始化哨兵 `prev_status=0x7ffffffe` 与 `GetPhyKeyStatus` 未命中残留（预填 `0xffffffff` 校验键码回写），对齐贴合机背 `State 1`（`7103=1, 70ff=1`）基线；`WBI_WAKE` 禁止回退读取已被 `infra_input_rfR` 清零的 `GetEventStatus`；对齐 `0x70ff = (0x7104<<2)|(0x7102<<1)|0x7103` 真值表，仅 `0x7104==1` 判为扣合朝内 `closed=1`，`0x7105=1` 拉开屏幕即时解除 `closed`。
  - **1Hz 帧无关 `InfraTp` 触控自愈与唤醒后 SD LUT 重扫**：将 `InfraTp` `ev_sw==0` / `mode` 自愈、唤醒 +2s 触控通道复核（`WBI_BG_2S`）、悬空 S1 释放与 `0x01d2` 关机兜底迁入 `real_heartbeat_thread` 1Hz 常驻循环，根除唤醒 +300ms 切屏重置后静态画面（`0 FPS`）导致的永久触控死锁；`WBI_WAKE` 自动复位 `g_real_pf2_lut_scanned` 并在挂载完成后补扫 `PrFILE2` LUT。
- **视频 / 4K / HFR / S&Q 屏幕亮度完全解锁 & 首次对焦提示音零延迟**：挂钩 `exclusion_model_accesor` 虚表完整保留视频模式下 `0x0680` 亮度模式（手动 / 晴朗天气）与 `0x0740` 手动 `±2` 全档；将四代不支持的 `0x0058003f cmd=0x0103`（`ADF_OUTPIN_MUTE`）自冷启动及每次 WBI 唤醒起 `0ms` 即时桩返回，消除首次 `S1` 合焦音约 3 秒阻塞延迟。
- **触控四角校准分轴补偿与边缘 `0..639` 单击全覆盖（Issues `#13`, `#16`）**：点击开始校准即切 `SetResourceTpMode(0)` 并拦截取景页误触对焦（`MENU`/`PLAY`/`FN` 自动取消），采满 4 角自动联动开启并持久化「全屏触控」；X 轴放宽至 `<=17`（左右最边缘单击直达 `0..639 px` 及回放页右上角退出按钮）、Y 轴钳位 `<=14`（保护视频顶部取消跟踪热区），启动自动治愈旧 `dg2tp.bin`，并将 `touch_corner_bypass` 与 `UI 60Hz` 解耦。
- **GitHub Issues `#10`–`#24` 剩余项收口**：
  - **ISO 100 原生标记与模式切换全量区间（Issues `#11`, `#21`）**：新增 `0x01f4b3fc`（`normal_iso_range_min`）16B thunk 钩子（`PP=Off` 时 `125->100`，消除 `ISO 100` 扩展横线），修复拍照↔视频切换时的 `G4OPTICS_ISO_SKIP`（保留 `iso_block[14]==iso_block[15]` 半写保护）。
  - **输入回调 32 槽扩容与快门热路径零延迟（Issues `#14`, `#15`, `#17`, `#23`）**：`InfraInput::SetCallback` 槽位由 `8` 扩容至 `32` 并支持暖启动复用；`g5_appfw_in_dispatch` 先零延迟调用 `orig(ch, ev_ptr)` 再输出按键追踪日志。
  - **无硬件支持菜单项全入口隐藏（Issue `#19`）**：全链路隐藏 ND 滤镜（`0x016e`）与 ZV-1M2 专属麦克风指向性（`0x011a`/`0x011b`）主菜单、Fn 选择器、视频默认 Fn 第 7 槽（`Not Set`）及自定义键选择器（`0x02deb890`）。
- **验证状态**：ARMv7 三目标生产构建 `0 warnings / 0 errors`；宿主 Linux C 单元测试（`test_bridge_media` **89/89**、`test_warmboot_bridge` **10/10**，`-Wall -Wextra -Werror`）全部通过；生产镜像通过 `image_audit`（`ready_to_flash=True, errors=[]`）与 `e2fsck -fn` 零错误校验。
- **查看提交**：[ec60027](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/ec60027) · **Release 说明**：[fw-dev-ec60027](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-ec60027)

### `8832054`（2026-12-29）— 7 项真机实测回归修复（HDMI 出画、视频亮度与跟踪取消、翻转屏/合盖策略、触控校准、UI 60Hz 与 Creators' App）
- **HDMI 全视频模式（4K & HD）无画面修复**：移除四代 `libInfraHdmi` QFHD 不支持的 `0x1f`（AUTO）帧率，自动清洗残留 `0x1f` 回合法默认帧率，并在 4K 24p 视频模式下开启 `+0x1c` 电视 24Hz 连接位以原生输出四代合法 `0x0b`（24p），恢复 4K 与 HD 全规格外接监视器正常出画。
- **视频模式屏幕亮度锁定解除**：拦截 `sequence_set_monitor_brightness`（`+0x02ad0a12` / `+0x02ad6774`）与 `set_lcd_brightness_ipc`（`+0x02b256ec`），同步清零 `+0x104`（手动亮度中止位）、`+0x10c`（视频热功耗降亮与 UPM `PWM=37` 锁定位）及 `+0x110`（4K/HFR 上限位）。
- **翻转屏方向同步与合盖仅息屏不关机**：修正 16 字节 `GetPhyKeyStatus` 读取结构与 `get_input_status` 误覆盖合法 `0` 低电平的问题，对齐 ZV-E10 真机双霍尔真值表（`0x7103` 正反、`0x7102` 贴机背，排除 `0x7100` 机顶模式键）并在 `+3.8s` 探针首拍、主循环与 WBI 唤醒点同步物理电平，消除 `rm_present` 二次 180° 翻转；修补 `appFw+0x01cff80c` 使屏幕朝内合盖仅关闭 LCD/背光并屏蔽触控，绝不触发自动关机，根除合盖开机导致暖启动退化为冷启动的问题。
- **触控四角校准增强**：点击「开始校准」自动退出菜单返回拍摄实时取景屏防菜单遮挡；放宽角点有效区（约 `22%`，`<56` / `>=200`）与漂移容差（`24`），并记录拒绝原因日志；每采满 1 角响 1 声对焦提示音，采满 4 角保存生效响 2 声。
- **UI 60Hz 双向热切换**：将 6 处触控去节流与 `80ms` 页签动画补丁改为双向幂等热切换，在 `g4ui60_set_enabled_live()` 中与 `9900us` Tick 及 `ws+0x4b0` 同步切换。
- **视频模式「取消跟踪」按钮**：在视频触摸跟踪（`PID 0x4122`）启停及目标丢失时向 `0x00020002` 合成注入 9 字节 `NID 0x20b5` 驱动 OSD 显示取消按钮，并挂钩 `0x01c89b90` 在点击取消时下发 `PID 0x4122 (0xffff, 0xffff)` + `PID 0x4009 (0)` 立即终止跟踪。
- **Creators' App 官方软件连接修复**：将 `libInfraRemote.so` `MrpwAppBoardManager::RegistBoardInfo` 在模块加载首拍修补为走通原厂 `RegistStubBoard` 默认桩表初始化（并在 `StartRemocon` 前自动兜底校验非空），解决相机显示已连接而 `StartRemocon` 报 `100102e` 卡住手机端的问题；修正 BLE `event=18` 的 `need_rsp`（`+0x26d`）偏移消除 30 秒超时断连，并将 `0xEE04`/`0xEE03` 配对特征双向桥接至原生 `DIPairingService`（`0xEE01`）。
- **验证状态**：ARMv7 三目标生产构建 0 warnings / 0 errors；Linux C 单测（`test_bridge_media` 84/84、`test_warmboot_bridge` 10/10）与 `pytest`（150 passed）全绿；实机镜像通过 `image_audit` 与 `e2fsck -fn` 零错误校验。
- **查看提交**：[8832054](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/8832054) · **Release 说明**：[fw-dev-8832054](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-8832054)

### `6d9e43f`（2026-12-28）— 11 项真机回归修复 & Creators' App BLE GATT 匹配
- **重点修复**：集中修复 11 项真机实测回归问题，包括 4K/HFR 亮度限幅钩子、视频模式 ISO 100 下限放开（含 60p）、HDMI 16:9 AF 坐标 Y 轴压缩、VDF `0x0117` 预屏蔽、UI 60Hz PLL 短超时保护与触摸 `button_down_mask` 卡死自愈、WBI 关屏保护及 Creators' App BLE `8000CC00`/`8000EE00` UUID 匹配。
- **查看提交**：[6d9e43f](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/6d9e43f) · **Release 说明**：[fw-dev-6d9e43f](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-6d9e43f)

### `beefa2c` / `d2456c8`（2026-12-28）— USB MSC 驱动接管、录像提示音、PrFILE2 12 目录与四点触摸校准
- **USB MSC**：新增 `/dev/mmca` `BLKGETSIZE64` 容量预检与 `libInfraMediaCommon.so` `mcmn_drv_open`/`close` 自动接管与退盘释放。
- **录像音频**：补全录像开始/结束提示音（ADF `0x0204` `slot=5/6` 零音量回退 `3` + `mpr::SetIssueEvent(0x1006/0x1007)` 异步音频线程兜底播音）。
- **LIRO 多滤镜包**：支持 PrFILE2 `A:/` 12 目录直扫与流式读取，完整兼容 ≥64GB exFAT SDXC 卡无 `/mnt/sd` 场景。
- **Cokee 第 12 项**：新增「触摸校准」（45 秒乱序四角采点、中心 `[64..191]` 零漂移边缘线性拉伸、原子落盘 `/setting/astra/dg2tp.bin`）。
- **查看提交**：[beefa2c](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/beefa2c) · [f1d4938](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/f1d4938) · **Release 说明**：[fw-dev-beefa2c](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-beefa2c)

### `73c3f78`（2026-12-27）— 相册滑动切图花屏修复
- 修复左右滑动切图花屏：`appFw:dmm_alloc_core` `0x64d -> 0x389(4)+0x50b3f(1)` 双池重映射，并修正 `dmm_get_unit_size` 指针签名 ABI。
- **查看提交**：[73c3f78](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/73c3f78) · **Release 说明**：[fw-dev-73c3f78](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-73c3f78)

### `1d3f132` / `d7f3f56`（2026-12-26 ~ 2026-12-27）— 全屏触控死区解除 & HDMI 触摸对焦对齐
- 通过 `SetResourceTpMode(0)` + 底层 `touch_rect_tbl` 实时联锁解除硬件边缘触控死区（`touch_fullscreen=1`）。
- 修复 HDMI 触摸对焦冗余 `PID 0x408b` 与 `PID 0x4122` `13B -> 12B` 缩容。
- **查看提交**：[1d3f132](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/1d3f132) · [d7f3f56](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/d7f3f56) · **Release 说明**：[fw-dev-1d3f132](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-1d3f132)

### `e9ba345` / `dcf0b15`（2026-12-26）— 516 张相册崩溃修复、Cokee 供体槽扩展与自定义键备份漂移修复
- 修复相册约 516 张照片触发的 `Fsys_Lock 0x10001` 崩溃与 `0x100f` 合成 ABI 对齐问题。
- 为 Cokee 菜单补齐「全屏触控」与「UI 60Hz」独立供体槽，并修复自定义键/Fn 备份漂移、ND Fn 槽位与回放卡顿。
- **查看提交**：[e9ba345](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/e9ba345) · [dcf0b15](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/dcf0b15) · **Release 说明**：[fw-dev-e9ba345](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-e9ba345)

### `eeae61e` / `4371d5d` / `8a2d773` / `6e693a4`（2026-12-24 ~ 2026-12-25）— WBI 多轮暖启动固化与 STR 挂起/唤醒防黑屏
- 驱动五代原生多阶段 `OFF_BY_BIS` 自动 WBI1 固化并绕过唤醒时的 `im.elf fsck` 分叉阻塞；完成多轮 `STR('mem')` 挂起/唤醒防 VDF 黑屏与蓝牙 `BSA_MgtClose` 归一化修复。
- 退役四代竞争线程 `I-InputMain`，兼容生产版 `libOb5.so` 混淆符号 `...MsecTimdf`，过滤冷启动 1ms 伪 `MEDIA_OUT` 事件并修复唤醒后关机卡死与音频 `0x0103` 超时动态熔断。
- **查看提交**：[eeae61e](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/eeae61e) · [4371d5d](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/4371d5d) · [8a2d773](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/8a2d773) · [6e693a4](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/6e693a4) · **Release 说明**：[fw-dev-eeae61e](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-dev-eeae61e)

### `e745186` / `29382c8` / `2f999f3` / `24c181b` / `d80ca07`（2026-12-23 ~ 2026-12-24）— ISO 排他钳位解除、高 ISO 透传与 SD/备份加固
- 在 `exclusion_model_accessor::set_active_val` 解除 ZV-1M2 对 ZV-E10 原生 ISO 区间的排他钳位，并修正高 ISO `0x4032`/`0x4074` 下发。
- 加固 `/mnt/sd` 只读挂载归属与用后释放逻辑，完善 WBI 唤醒、S1/AF 提示音、EFCS/ND、`mpr` 空指针护栏与 Backup 损坏自愈。
- **查看提交**：[e745186](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/e745186) · [24c181b](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/24c181b) · [d80ca07](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/d80ca07)

### `b762165` / `1c8db5b` / `5302955` / `5640a93` / `3102f77` / `f90c557`（2026-12-20 ~ 2026-12-23）— UI 60Hz 开关、原生 AF 提示音、ISO 50–51200 与拍照双拨轮映射
- 新增 Cokee UI 60Hz 菜单开关与边缘死区绕过，移除重复 MyMenu 页；将音频 `0x0202` 清洗置于真实 ADF 路径并对齐 H20 `0x1006` RawInfo 布局。
- 移植原生 AF 合焦提示音兜底、ZV-E10 原生 ISO 50–51200/100 区间、ND 描述项隐藏、视频拨轮 `gsm=1` 门控与 P/A/S/M 拍照页未分配 `0x49c -> 0x452/0x453` 双拨轮映射。
- **查看提交**：[b762165](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/b762165) · [5640a93](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/5640a93) · [f90c557](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/f90c557)

---

## Astra Flasher 刷机软件版本记录

### `flasher-v1.0.0-dev.7`（`dev` · `6261b3f` · 2026-12-30）— 四平台（Windows / macOS / Linux / Android）统一版本号治理与 CI Tag 自动注入
- **单一版本真相源与自动覆盖**：新增 `tools/FLASHER_VERSION` 作为四平台本地默认版本源；GitHub Actions 在 `flasher-v<semver>` 标签触发时自动剥离前缀并统一向 Windows / macOS / Linux / Android 注入精确版本号。
- **桌面端 Rust & PE / Info.plist 版本注入**：`tools/flasher_rs/build.rs` 优先读取 `ASTRA_FLASHER_VERSION` → `tools/FLASHER_VERSION` 并输出 `ASTRA_APP_VERSION` 驱动 `APP_VERSION`（UI 标题、免责声明、`--version`、诊断快照），同时为 Windows `.exe` 写入精确的 4 段 `FileVersion`/`ProductVersion`（`FILEVERSION`/`PRODUCTVERSION`）；macOS `Info.plist` 动态写入 `CFBundleShortVersionString` 与完整 `CFBundleVersion`。
- **Android 统一 `BuildConfig` 与单调递增 `versionCode`**：`tools/flasher_android/app/build.gradle` 启用 `buildConfig = true`，从 `-PappVersionName` / `ASTRA_FLASHER_VERSION` / `tools/FLASHER_VERSION` 解析 `versionName`，并按 `major*10_000_000 + minor*100_000 + patch*1_000 + suffix`（`dev` 0..299、`alpha` 300..499、`beta` 500..699、`rc` 700..899、正式版 `999`）确定性计算 `versionCode`（`1.0.0-dev.7 → 10000007`），确保升级覆盖安装严格单调不降级；`Interface.kt` 与日志 `manifest.json` 全部改读 `BuildConfig.VERSION_NAME` / `VERSION_CODE` / `BUILD_CHANNEL`，零硬编码；新增 `native/build.rs` 对齐原生库版本并将 `native/Cargo.toml` 同步至 `1.0.0`。
- **CI 升级**：`.github/workflows/flasher-release.yml` 升级 `actions/setup-java@v5`，在 `build-android` 中传入统一 `ASTRA_FLASHER_VERSION`、`ASTRA_CHANNEL` 与 Gradle `-PappVersionName` / `-PappChannel`。
- **验证状态**：Android Native 单测 **34/34 PASS**、桌面端单测 **35/35 PASS**（均为 0 警告）；桌面实测 `--version` 输出 `ZV-E10 Astra Flasher v1.0.0-dev.7 (DEV 开发版)`；Android APK 经 `aapt2 dump badging` 实测 `versionCode='10000007' versionName='1.0.0-dev.7'`。
- **注意事项**：Android APK 当前仍为调试签名测试预览版，新 `versionCode` (`10000007`) 高于旧版测试包 (`1..3`)，可直接覆盖升级。
- **查看提交**：[6261b3f](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/6261b3f) · **Release**：[flasher-v1.0.0-dev.7](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/flasher-v1.0.0-dev.7)

### `flasher-v1.0.0-dev.6`（`dev` · `9dcd3f9` · 2026-12-30）— Android 版 `0.3.0-dev` 全功能移植（USB 开机模式 / Pico OTG / 离线 `.so` 注入 / 自定义端口）与 CI 自动构建 APK
- **Android USB OTG 加固与 Fastboot `stage1 → stage2` 自动接管**：`otg.rs` 实现按 `16 KiB` 分块循环续写与读取钳位，适配 Android usbfs 16 KiB 限制并带超时/取消感知；`fastboot.rs` Android 端开启内嵌负载校验与 `stage1 → stage2` 自动 ABI 指纹核验接管，并新增 Fastboot 独立「重启相机」指令。
- **Android USB 开机模式全通道（`054C:0D95` / `054C:0336`）**：扩展 JNI `bridge.c` 与 Kotlin `UsbPipe`（支持 `controlTransfer (0x43)`、`CLEAR_FEATURE(ENDPOINT_HALT)` 与 `0D95 → 0336` 自动重新授权续接），直接复用共享 `usb_jiritsu.rs` 完整兼容 ZV-E10 **2.02 FileControl & 2.03 Jiritsu**，实现手机 OTG 原厂分区/全分区备份、清熔断、一键部署 Wi-Fi Agent（可选写入 `/etc/ld.so.preload`）及 `/tmp/jiritsu` 工作区检查/清理。
- **Android OTG Pico 串口注入 `stage1`（`2E8A:*` CDC-ACM）**：实现 USB CDC-ACM 115200 8N1 初始化与带缓冲 `BufferedCdcStream` 粘拆包处理，共享桌面端 `run_pico_inject_with_io` 注入逻辑，支持可调注入窗口（5~120 秒）与跳过 GP27 复位，实现免电脑「手机 + Pico」救砖闭环。
- **Android 离线 `.so` 快速注入镜像（纯 Rust）**：新增 `injectSo`，对 32 位 ARM `appFwBoot_real.so` 做 ELF 与零 `PT_TLS` 红线拦截，调用共享 `ext2.rs` 同步替换 300 MiB 底包的 `/lib/appFwBoot.so` 与 `/tool/LeakTracer.so`（`0755`），自动离线体检并直接载入待刷槽位、支持导出新镜像。
- **Wi-Fi 体验、详情面板与安全合规补齐**：修复双 Wi-Fi 加速机型 `singleOrNull` 网络绑定异常，新增自定义 TCP 端口（默认 `7777`）与局域网一键扫描相机 IP；同步桌面端刷写/恢复后 **清除 WBI1 前 512 字节提醒弹窗** 与常驻卡片；新增镜像内部文件体检明细、相机/镜像版本戳对比、大文件导入进度条、本机备份清单管理（一键填入 `nflasha5` SHA-256 及保留备份清缓存）、首次启动免责声明门禁、内置使用手册与含 `manifest.json` 的日志 ZIP 导出。
- **Gradle Wrapper 与 GitHub Actions 自动构建 Android APK**：内置 Gradle `8.11.1` Wrapper（`gradlew` / `gradlew.bat`），在 `.github/workflows/flasher-release.yml` 新增 `build-android` 任务，随 `flasher-v*` 自动测试并产出 ARM64 测试预览版 APK 并计入 `SHA256SUMS.txt`。
- **验证状态**：Android Native Rust 单测 **34/34 PASS**（0 告警）；桌面端 `flasher_rs` Rust 单测 **35/35 PASS**（0 告警）；ARM64 `libastra.so`（`1,998,720 B`）与 `app-debug.apk`（`23,978,289 B`）本机编译全绿。
- **注意事项**：Android APK 当前为调试签名测试预览版，尚未完成全机型真机实测；首次使用建议先执行离线体检、只读探测与原厂 `nflasha15` + `nflasha5` 备份。
- **查看提交**：[9dcd3f9](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/9dcd3f9) · **Release**：[flasher-v1.0.0-dev.6](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/flasher-v1.0.0-dev.6)

### `flasher-v1.0.0-dev.5`（`dev` · `c8bb430` · 2026-12-30）— 修复 USB Senser STALL/超时、复合设备 WinUSB 检测与免重装折叠、新增刷机后清除 WBI1 前 512 字节提醒
- **修复 USB 开机模式 `endpoint STALL` 与 10 秒超时**：修正 `usb_jiritsu.rs` 控制传输 `vendor_out` 接收者由 `Recipient::Device (0x40)` 改为 `Recipient::Other (0x43)`（对齐 Sony `StartSenser`/`StopSenser` 协议）；修正 `054C:0336` 端点选择保留首个 Bulk IN/OUT 对（Senser 端点）而非覆盖为末端端点，并在占用接口后自动 `clear_halt` 清除端点停滞状态。
- **修复驱动检测误报「未安装」并支持已安装免重复引导**：升级 `driver_helper.rs` 遍历 `HKLM\SYSTEM\CurrentControlSet\Enum\USB\*` 全键（兼容复合设备 `&MI_00`/`&REV_*`）并扫描 `C:\Windows\INF\oem*.inf` 驱动库记录；对 `usbccgp` 复合父设备下已安装 `WinUSB` 的接口正确识别为「已就绪」（同步在 `usb_jiritsu.rs` 放行 `usbccgp`）；已安装驱动时驱动面板自动折叠为绿色就绪横幅，下次打开无需再次安装。
- **修复「刷新驱动状态」离线灰显/点击无反馈 & 原生 UAC 启动 Zadig**：解除离线模式对只读驱动状态刷新的按钮禁用，修复 `ui.horizontal` 布局冲突并加入异步刷新动画、立即重绘与时间戳提示；Windows 下改用原生 Win32 `ShellExecuteW(..., "runas", ...)` 前台拉起 Zadig（修复中文路径编码与后台隐藏 UAC 窗口问题），替换失效的 404 备用下载源为 GitHub Releases。
- **新增刷机完成后清除 WBI1（`nflasha5`）分区头前 512 字节提醒**：真实刷写或原厂恢复成功后自动弹出一次醒目提醒，并在第 4 步保留提醒卡片及一键入口（Fastboot 通道直达三重确认清除弹窗并执行全零回读校验；Wi-Fi 通道引导前往「备份与救砖」）；同步写入 Fastboot/Wi-Fi 刷写摘要与内置使用说明。
- **验证状态**：`cargo test --offline` **26/26 PASS**（0 告警）；Release MSVC 单文件编译、`--self-check` 及实机 `--driver-status`（离线识别 `18D1:4EE0` 为 `WinUSB / Ready`）均通过；`flasher-v1.0.0-dev.5` 由 GitHub Actions 自动构建三平台发布包（Pre-release）。
- **查看提交**：[c8bb430](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/c8bb430) · **Release**：[flasher-v1.0.0-dev.5](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/flasher-v1.0.0-dev.5)

### `flasher-v1.0.0-dev.4`（`dev` · `59589bc` · 2026-12-30）— USB Senser 32 KiB/超时/2.03 Jiritsu 全兼容、WinUSB 驱动一键助手与上游致谢
- **全 USB 传输硬超时与取消感知**：在 `transports/mod.rs` 引入 `block_on_timeout` 替代无限阻塞执行器，覆盖 Fastboot 与 Senser 全部读写控制传输，支持 UI「中止」即时取消底层 URB。
- **修复 Windows USB Senser 32 KiB 阻塞 & 流式重读校验备份**：移除 `usb_jiritsu.rs` 512 B 倍数块多余读取，严格按响应头声明长度读取、跳过 ZLP 空包并同时校验 `sequence` 与 `pFunc`；分区备份改为 `.part` 流式写入 + `fsync` + 磁盘独立重读 SHA-256 核验后原子重命名。
- **ZV-E10 2.02 & 2.03 USB 开机模式双通道全兼容**：纯 Rust 零依赖实现 MD5 + AES-128-CTR 解密，探测只读路径遇 2.03 `FileControl 0x80` 自动降级零写入 Jiritsu `GET_FILE (0x4008)`；集成 MIT 开源 440 B `launch.so`（`tools/flash/toolkit_jiritsu/`），2.03 备份/清熔断/推送 Wi-Fi Agent 自动发 `MOUNT (cmd 2)` 并启动 `/tmp_network` 临时根会话（含防覆盖检查、双端分块 SHA-256 校验、退出清理确认），并新增 GUI/CLI「检查 / 清理残留 Jiritsu 工作区」。
- **跨平台 USB 握手与 Fastboot/Pico 加固**：补齐 macOS `ioreg` + `diskutil unmountDisk`（严禁 `eject`）+ BBB SCSI `INQUIRY` + `0336` 2s 稳定等待、Linux `detach_and_claim_interface(0)`；Fastboot 增加 Configuration/端点校验与 `stage2` eMMC/USB 诊断采集；Pico 注入补齐 `50 ms group_gap` 与响应长度上限校验。
- **USB 驱动快速安装 / 更新 / 恢复助手**：实时读取并显示 `054C:0D95` / `054C:0336` / `18D1:4EE0` 当前绑定驱动（精准提示 `USBSTOR` / `libusb0` / `WinUSB`）；Windows 一键下载/更新并提权启动官方 Zadig（`pbatard/libwdi`）安装 `WinUSB`，并支持一键恢复原厂存储驱动（`USBSTOR`）与打开设备管理器；Linux 一键生成 `99-sony-zve10.rules`。
- **文档与上游致谢**：在全部 4 语言 README、`tools/flasher_rs/README.md` 与 `THIRD_PARTY_NOTICES.md` 补齐 `dino2048/zv-e10-toolkit`、`nolan2628/Sony-ZVE-10-Camtool`、`ma1co/Sony-PMCA-RE` 与 `pbatard/libwdi (Zadig)` 致谢与引用。
- **验证状态**：`cargo test --offline` **24/24 PASS**（0 告警）；Release MSVC 单文件编译与 `--self-check` 通过；`flasher-v1.0.0-dev.4` 由 GitHub Actions 自动构建三平台发布包（Pre-release）。
- **查看提交**：[59589bc](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/59589bc) · **Release**：[flasher-v1.0.0-dev.4](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/flasher-v1.0.0-dev.4)

### `flasher-v1.0.0-dev.3`（`11e9450` ~ `bd93b50` · 2026-12-28）
- **三平台原生支持**：新增 **macOS Universal（Apple Silicon + Intel `.app.zip`）** 与 **Linux x64（`.tar.gz` 附 `.desktop` 与 `99-sony-zve10.rules`）** 完整适配与 GitHub Actions 三平台并行构建（`bd93b50` 切换至 `macos-15-intel` 防止 macOS 队列拥堵阻塞发版）。
- **一键环境编译自检（`--env-check`）**：在「编译固件」页与 CLI 中新增环境编译自检，实测 `git`、`uv`、工作区隔离缓存读写、`uv + ziglang + pyelftools` ARMv7 交叉编译烟雾测试与内置纯 Rust `ext2` 引擎，并按当前系统给出缺失项安装命令。
- **GitHub 版本直观展示与更新说明直达**：内联展示目标分支最近 6 条固件/软件更新摘要，提供一键跳转对应 commit、分支更新日志、本 `CHANGELOG.md` 与「相机/本地 → 远端」两版差异对比页。
- **向导第 1 步直达 Pico 注入 & 全分区备份**：在「连接相机 → 有线 Fastboot」直接内置 Pico `stage1` 注入面板；新增 Fastboot / Wi-Fi / USB **全分区备份**（GUI + CLI `--backup-all` 与 `--pico-inject`）。
- **界面排版与浏览器打开修复**：修复超长提交标题撑宽卡片与文字重叠问题；修复 Windows 下直接拉起 `explorer.exe` 触发 `0xc0000142` 的问题，改为原生 `ShellExecuteW` 打开并同步支持右键复制网址。
- **Release**：[flasher-v1.0.0-dev.3](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/flasher-v1.0.0-dev.3)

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

## `testing` 分支更新记录

`testing` 分支用于专项功能真机验证与向 `main` 晋级前的回归冻结：

### `2a2920a`（`testing` 基线）— `ZVLOOK01` 滤镜包致谢、双拨轮、5GHz 与 BLE GATT 专项验证基线
- **文档与致谢**：补充 `dino2048/ZV-E10-Mods` `ZVLOOK01` 滤镜包格式致谢（`2a2920a`），同步 4 语言 README 实机测试结论（`5f50ea0`、`01b02e6`、`8f2e55a`）。
- **输入与拨轮**：ZV-E10 双拨轮对齐 `WHEEL2`/`WHEEL3`（`dial_config=3`，含同轴防抖与步进修复，`9487525`），修复相册波轮二次派发同向翻页 bug（`fb98923`）。
- **无线与蓝牙**：5GHz Wi-Fi 原生四代 `Backup_write/read` 直通、`libWlanAdjust` NVRAM 挂钩与 `GOConnectionManager` 追踪（`1ec764c`、`07349d1`）；保留 `PairingEnabled`、伪装 `ScanRsp`、新增 GATT SE 追踪与 `8000CC00`/`8000EE00` 注入（`d1b3808`、`9af8041`）。
- **休眠与滤镜**：回退冲突的方向重写并跳过已完成 `wait_conflict` 项（`9af8041`）；支持多滤镜包切换（`d1b3808`）。
- **查看提交**：[2a2920a](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/2a2920a) · [9af8041](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/9af8041) · [1ec764c](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/1ec764c) · **Release 说明**：[fw-testing-2a2920a](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-testing-2a2920a)

---

## `main` 分支稳定基线记录

### `a56e7ff` / `6335472`（当前 `main` 稳定基线）
- **合并内容**：稳定汇入 `dev @ 9af8041` + `testing @ 1ec764c` + `2a2920a`（`ZVLOOK01` 格式致谢）及结构化 `CHANGELOG.md`（`6335472`）。
- **历史合并节点**：
  - `a56e7ff`：合并 `2a2920a`（`ZVLOOK01` 致谢）与文档完善。
  - `8b6a354`：同步全部已通过真机实测的更新（双拨轮 `WHEEL2`/`WHEEL3` 与相册翻页修复、5GHz 原生直通、BLE GATT 基础注入、LIRO 多滤镜包切换与休眠防盲拍）。
  - `193cc9d`：合并 `dev 9af8041` 与 `testing 1ec764c` 核心固件修复并同步 4 语言 README。
- **与 `dev` 的差异**：`dev` 相对 `main` 已新增全屏触控死区修复（`1d3f132`）、相册滑屏双池 DMM 修复（`73c3f78`）、USB MSC `/dev/mmca` / 录像提示音 / PrFILE2 12 目录 / 四点触摸校准（`beefa2c`）、11 项回归修复（`6d9e43f`）、7 项真机回归修复（`8832054`）、BLE SMP 全链路配对 / SD 自动建库 / WBI 冷热启动与四霍尔姿态校准 / Issues `#10`–`#24` 全量收口（`ec60027`）以及 Astra Flasher 跨平台桌面工具（`tools/flasher_rs/`）；待真机综合复测完毕后将统一合入 `main` 并发布正式稳定版。
- **查看提交**：[a56e7ff](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/a56e7ff) · [6335472](https://github.com/CokeeNetworks/ZVE10-AppFw/commit/6335472) · **Release 说明**：[fw-main-a56e7ff](https://github.com/CokeeNetworks/ZVE10-AppFw/releases/tag/fw-main-a56e7ff)
