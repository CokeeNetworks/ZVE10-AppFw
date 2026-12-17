# Creators' App 与无线/蓝牙跨代适配分析及现状说明

本文基于 ZV-E10（Gen 4, FW 2.03）`/lib` 实库与 ZV-1M2（Gen 5 ASTRA）`appFw.so` 导入表及真机启动日志的逐符号比对，记录 Creators' App 本地互联（Wi-Fi Direct / 扫码配对 / 传图 / 遥控拍摄）的跨代现状、已落地的桥接修复与后续实机核验项。

---

## 1. 四代宿主现成基础设施（无需从零移植）

`firmware/gen4/lib/libIMDB_fw_37204.so` 与 `nflasha15/lib` 验证，四代 ZV-E10 本身已经随系统拉起以下完整无线与 PTP 协议栈（`appFw.so` 直接 `DT_NEEDED` 复用）：

| 能力域 | 四代现成库 | 五代 `appFw.so` 对接匹配度 |
| :--- | :--- | :--- |
| Wi-Fi AP/P2P GO 状态机 | `libGOConnectionManager.so` (70 KB)、`libNetCommon.so` (122 KB) | `NetServiceWrapperForApConnection` (9/9)、`GOConnectionManager` 核心 15/17 符号直接匹配 |
| BLE 低功耗蓝牙与配对 | `libInfraBluetoothLowEnergy.so` (264 KB)、`libInfraBluetooth.so` (90 KB) | 共用 `infra_wrapper_bluetooth`、`libInfraBluetoothLowEnergy` 服务进程（存在命令版本差异，见第 3 节） |
| 手机传图与遥控控制 | `libInfraRemote.so` (8.7 MB)、`libInfraPtpExtCmd.so`、`libInfraNetConnectionManager.so` | 复用四代 HTTP/PTP/Content 服务端（Imaging Edge Mobile / Creators' App 本地基础传输通路） |
| 二维码生成 | `libqrencode.so` (27 KB) | 3/3 符号直接匹配（`QRcode_encodeString` / `free` / `clearCache`） |

---

## 2. 本次核查出的缺口与已落地修复（`src/g4host_bridge_net.h`）

在 `appFw.so` 全部 68 个网络/蓝牙/远程相关 `SHN_UNDEF` 符号中，四代 `/lib` 仅缺失 **11 个**符号，原先全部被 `src/libObjShim.S` 机械桩死为 `return 0`：

1. **高危断点（已修复）**：`GOConnectionManager` 缺少两个信息查询接口：
   - `_ZN4GCM_19GOConnectionManager13GetMacAddressEPcj`（`appFw.so` GOT `0x0377ac88`）：原先返回 `0` 但完全不写入调用方 `buf`，导致 MAC 字符串为空；
   - `_ZN4GCM_19GOConnectionManager8GetBSSIDEv`（`appFw.so` GOT `0x0377ae48`）：原先直接返回 `0`（`NULL` 指针），在 Wi-Fi Direct / Creators' App 二维码配对握手拼接 BSSID 时会直接失效或触发空指针解引用。
   - **修复方案（`src/g4host_bridge_net.h`）**：在 `astra_thread` 中调用 `g4net_install_hooks(app_base)` 接管上述两个 GOT 槽位，优先通过四代 `GOConnectionManager::GetInterfaceName()` 与 Linux `SIOCGIFHWADDR` / `/sys/class/net/<iface>/address` 读取活跃接口（`p2p0`/`wlan0`/`ap0`）的真实 MAC（大写 `"XX:XX:XX:XX:XX:XX"`），并在异常未初始化时兜底返回合法本地管理 MAC（`"02:00:00:00:00:00"`），保证 `GetBSSID()` 永不返回 `NULL`。

2. **五代云端专属模块（`libInfraCCPF` + `network::CertificateManager`，9+2=11 桩）**：
   - 包含 `DefInfraCCPFStatic::{Get,Delete}CameraRegisterInformation` 与 `CertificateManager` 共 9 个方法；
   - 该模块属于索尼五代“相机直连 Creators' Cloud 云端上传（相机绑定云账号与 HTTPS 客户端证书）”，四代机身不包含对应后台守护进程与证书分区；
   - **影响范围**：保留在 `libObjShim.S` 中安全返回 `0` 即可，不影响手机 App **本地直连**（扫码配对、遥控拍摄、选中照片传回手机）；云端直传相机端流程无法在无后台守护进程的四代底盘上启用。

---

## 3. 待实机专项排查的已知断点（下一步路线图）

1. **BLE 配对服务信息下发失败（真机日志已实锤）**：
   - 在 `stuck_frame(1).log` 第 835-836 行已记录开机期告警：
     - `sequence_bluetooth_set_support_info::run()(32) set_server_info_type_support_info NG`
     - `sequence_set_bluetooth_remote_control_mode ... set_server_info(REMOCON_START/STOP) NG`
   - **根因方向**：五代 `infra_wrapper_bluetooth::detail::create_set_server_info` 下发给四代 `libInfraBluetoothLowEnergy.so` 的服务器信息结构体/枚举号比四代新增了字段或类型码；需针对 `infra_wrapper_bluetooth::detail::create_msg_qid` 队列补齐跨代载荷日志与适配，才能打通 BLE 无感唤醒与蓝牙遥控。
2. **Creators' App Wi-Fi Direct 本地扫码连机实测清单**：
   - 在 SD 卡 `/ASTRA/astra.ini` 中可临时设置 `hide_iem_nag=0`（默认 `1` 仅屏蔽未装 App 提示弹窗），然后进入“连接至智能手机”触发 Wi-Fi Direct + 二维码：
   - 核对日志中 `G4_NET: GOConnectionManager::GetMacAddress` 与 `GetBSSID` 是否已填入真实 `p2p0`/`wlan0` MAC；
   - 抓包/查看 `appFw` seq 日志确认手机端能否通过 SSDP/PTP-IP 发现相机并完成 Creators' App 或 Imaging Edge Mobile 本地取景与传图。


---

## 4. Creators' App 3.4.1 APK 实证拆包分析（白名单与 BLE 过滤）

对实测 APK `Creators' App_3.4.1.apk`（`classes2.dex` / `classes3.dex` / `assets/camera_guide.json`）反编译验证，**手机端确实同时存在 BLE 代际码过滤与 PTP 机型白名单两道硬校验**：

1. **蓝牙列表扫描不到相机（BLE `mModelCode` 硬过滤）**：
   - `BluetoothLeUtil.startLeScanWithLowPower` 只扫描索尼厂商 ID **`0x012D`**；
   - `BluetoothLeDevice.<init>` 解析 `ManufacturerData` 载荷：`bytes[0..1] = 0x012D`（`mIsSony`）、`bytes[2..3] = 0x0003`（`mIsSonyCamera`）、`bytes[6..7]` 为 2 字节 ASCII **`mModelCode`**（`BluetoothLeDevice.<init>` 与 `libInfraBluetoothLowEnergy.so` `pvtCoreDmSetConfigAdvData` 反汇编均核实为偏移 6..7），配对能力位位于 TLV `Tag 2` (`0x22`)，包括 `PairingSupported (0x80)` 与 `PairingEnabled (0x40)`；
   - `ScanDeviceListController.isReadyToBond()` 严格要求：
     `PairingSupported && PairingEnabled && (mModelCode == "U0" || mModelCode == "U1")`。
   - 四代 ZV-E10 原生 BLE 栈不广播 `"U0"`/`"U1"`（五代配对代际码），且当前五代测得 `set_server_info_type_support_info NG`，因此手机 BLE 扫描阶段直接丢弃或隐藏该设备。

2. **连接后弹窗“不支持的设备”（`camera_guide.json` 机型白名单）**：
   - `ClientDbUtil.getSupportedCameraInfoInitialData` 读取 `assets/camera_guide.json`（并经 `ImagingEdgeApi.getApplicationAvailableCameras` 同步写入 Realm 表 `SupportedCameraObject`）。
   - 该表 VLOGCAM 分类下**仅列出 4 款机型**：`ZV-E1`、`ZV-E10M2`、`ZV-1M2`（且**无 `requiredUudVersion` 版本门槛**）、`ZV-1F`，**不包含 `ZV-E10`**。
   - `UsbSupportedCameraManager$set$deviceInfoUpdaterListener$1.onDeviceInfoChanged` 在收到 PTP `GetDeviceInfo` 后，将 `DeviceInfoDataset.getModel()` 与 `SupportedCameraObject.modelName` 做严格相等校验；若仍上报四代原生型号 `"ZV-E10"`，会直接命中 `NOT_SUPPORTED_CAMERA_FAIL` / `UnsupportedSonyDevice`。

3. **相机端后续适配路线（需从真机/固件提取四代 `/usr/lib/` 动态库）**：
   - **路线 A（USB/PTP 型号欺骗）**：提取四代 `libInfraPtpExtCmd.so`、`libInfraRemote.so` 及 MTP 相关组件，定位 `GetDeviceInfo` 写入 `"ZV-E10"` 的源码位点与 GOT/符号出口，桥接改写为 `"ZV-1M2"`，先打通 USB 有线直连与白名单校验。
   - **路线 B（BLE 广播与 Wi-Fi 配对）**：提取四代 `libInfraBluetoothLowEnergy.so`，定位 `0x012D` 厂商广播包组包接口（将 `mModelCode` 设为 `"U0"` 并置位配对标志）以及 `infra_wrapper_bluetooth::detail::create_set_server_info` 载荷差异；同步排查五代 `infra_wrapper_ssh_manager`（Creators' App 内置 `libssh2.so` / `libssh_module.so` 安全通道）。

---

## 5. 直接替换为五代通信库的可行性调查与结论

针对“是否可以用五代 ZV-1M2 的通信库直接替换四代 ZV-E10 原机通信库”的静态调查结论如下（基于五代 `appFw.so` 的 `DT_NEEDED` 与 `infra_wrapper_*` 模块边界）：

1. **`appFw.so` 直接 `DT_NEEDED` 依赖极少，其余服务走独立进程/OSAL 队列**：
   - `appFw.so` 在网络/无线域仅直接动态链接了 3 个客户端库：`libNetCommon.so`、`libGOConnectionManager.so`、`libqrencode.so`（缺口函数 `GetMacAddress`/`GetBSSID` 已在 [g4host_bridge_net.h](file:///h:/索尼zve10逆向/ZVE10-Astra-Public/src/g4host_bridge_net.h) 桥接）。
   - 真正决定 BLE 广播/配对与 USB PTP/Wi-Fi 服务端的模块：
     - BLE 低功耗广播与配对：`libInfraBluetoothLowEnergy.so` / `libInfraBluetooth.so`（经 `infra_wrapper_bluetooth` 发消息）
     - USB PTP / 手机直连传输：`libInfraPtpExtCmd.so`、`libInfraRemote.so`（四代约 8.7 MB，走 `infra_wrapper_mtp` / `infra_wrapper_remote`）
     - Wi-Fi 安全通道：`infra_wrapper_ssh_manager` / `sshd`（Creators' App APK 内自带 `libssh2.so` / `libssh_module.so`）
2. **直接整库替换五代通信库风险极高**：
   - 五代通信库强依赖五代专属内核驱动节点（如 HCI/BT/Wi-Fi HAL 接口）、五代专属私有 `DT_NEEDED` 共享库与升级版守护进程，且 `libInfraRemote.so` + 相关依赖体积巨大，受 `nflasha15` `/usr` 分区剩余空间约束明显，盲目整库替换极易引发守护进程起不来或依赖雪崩（未在本机提取到五代完整通信库全集，尚无法对其 `DT_NEEDED` 链逐一扫描）。
3. **更稳妥的工程结论与所需样本**：
   - **优先方案（定点 Hook 四代现有通信库）**：只需提取四代机内 `libInfraPtpExtCmd.so`、`libInfraRemote.so`、`libInfraBluetoothLowEnergy.so`，定位 PTP `GetDeviceInfo` 型号（`"ZV-E10" -> "ZV-1M2"`）与 BLE `0x012D` 厂商广播（`mModelCode -> "U0"` + 配对标志），体积零增加、风险最小。
   - **如需评估逐库半移植可行性**：请同时提供五代 ZV-1M2 固件中 `/usr/lib/` 下的对应通信 `.so` 文件列表或打包文件，以便用脚本做全量 ELF `DT_NEEDED` / 未定义符号兼容性扫描后再决定是否可单库替换。

---

## 6. 已实现：USB PTP/MTP 机型伪装开关 (`usb_spoof_zv1m2=1`)

基于对四代 FW 2.03 通信库 `PT_GNU_RELRO=False`、`DT_SYMBOLIC=None`、`DT_BIND_NOW=None` 及懒加载链路的纯静态分析，已在 [g4host_astra_config.h](file:///h:/索尼zve10逆向/ZVE10-Astra-Public/src/g4host_astra_config.h) 与 [g4host_bridge_usb.h](file:///h:/索尼zve10逆向/ZVE10-Astra-Public/src/g4host_bridge_usb.h) 落地路线 A（默认开启 `usb_spoof_zv1m2=1`）：

1. **懒加载捕捉**：`libInfraRemote.so`、`libInfraMtpServer.so` 与 `libInfraPtpControl.so` 均由 `libOnDemandLoader.so` 在切换 USB 模式时按需 `dlopen`。除在 `init_bridge_usb`、Gadget 状态变更（`actionGConfigureFunc` / `actionGStartGadget` / `StartGadget`）与心跳线程补装外，直接接管 `libOnDemandLoader.so GOT[0x00011560]`（`dlopen`）在目标库加载瞬间挂钩。
2. **零副作用定向 GOT 替换（不改 `0x003e0005` 本身，不影响 Exif 与机内显示）**：
   - `libInfraRemote.so`（PC Remote）：`GOT[0x0084a250]` (`ptp_put_str`) + `GOT[0x0084f854]` (`_ZN17MrpwDeviceManager10ReadBackupEmPvi`)；
   - `libInfraMtpServer.so`（MTP）：`GOT[0x00028ddc]` (`ptp_put_str`) + `GOT[0x00028e6c]` (`read_backup`)；
   - `libInfraPtpControl.so`（PTP/IP）：`GOT[0x0001b38c]` (`Backup_read`，过滤 `0x003e0005` 返回 `"ZV-E10"` 时覆写为 `"ZV-1M2"`）。
3. **热配置切换与真机实测步骤**：
   - 在 `/ASTRA/astra.ini` 中设置 `usb_spoof_zv1m2=1`（开启伪装，默认）或 `usb_spoof_zv1m2=0`（恢复原生 `"ZV-E10"`）；
   - 将相机 USB 连接模式设为“电脑遥控 / MTP”，用 USB-C 数据线直连手机（OTG）打开 **Creators' App**；
   - 导出 `/ASTRA/logs/boot.log` 核对 `G4USB_PTP_SPOOF: 已挂钩 libOnDemandLoader.so GOT[dlopen]`、`已挂载 libInfraRemote.so` 及 `-> 'ZV-1M2'` 命中日志。

---

## 7. 已实现：BLE `0x012D` 厂商广播伪装开关 (`ble_spoof_u0=1`)

基于 [ble-adv-and-server-info-disasm.md](file:///h:/索尼zve10逆向/ZVE10-Astra-Public/docs/research/ble-adv-and-server-info-disasm.md) 对 `libInfraBluetoothLowEnergy.so`（无 `PT_GNU_RELRO` / `DT_SYMBOLIC` / `DT_BIND_NOW`，经 `libOnDemandLoader.so` 按需加载）的静态反汇编与 `Creators' App_3.4.1.apk` 字节码互证，已在 [g4host_astra_config.h](file:///h:/索尼zve10逆向/ZVE10-Astra-Public/src/g4host_astra_config.h) 与 [g4host_bridge_usb.h](file:///h:/索尼zve10逆向/ZVE10-Astra-Public/src/g4host_bridge_usb.h) 落地 BLE 广播伪装（默认开启 `ble_spoof_u0=1`）：

1. **懒加载捕捉与唯一出口**：复用已挂钩的 `libOnDemandLoader.so GOT[0x00011560]` (`dlopen`) 与心跳重试机制，在 `libInfraBluetoothLowEnergy.so` 加载后接管 `GOT[0x00042394]`（`_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb`）。
2. **零副作用栈副本改写**：
   - 仅对 `isScanRsp == false` 且 `0x2D 0x01 0x03 0x00` 索尼厂商广播包生效（Scan Response 原样透传，不影响设备蓝牙名）；
   - 将原包拷贝至 32B 栈局部缓冲区，改写 `buf[6..7] = 'U', '0'`（不修改 `this + 0x08` 原状态与 `libbackup.so` `0x013e0012`/`0x013e0013`）；
   - 按 Sony TLV 从偏移 `8` 遍历，命中 `Tag 2` (`0x22`) 时对载荷首字节执行 `|= 0xC0`（同时置位 `PairingSupported 0x80` 与 `PairingEnabled 0x40`）；若原包未带 `Tag 2` 则在末尾安全补写 `0x22 0xC0 0x00`；
   - 若原包未含 `0x40` 且解析到 `_ZN29InfraBluetoothLowEnergyCommon16SetPairingEnableEb`，同步置位 `m_isPairingEnable = true` 以防配对握手被协议栈拒绝。
3. **热配置切换与真机实测步骤**：
   - 在 `/ASTRA/astra.ini` 中设置 `ble_spoof_u0=1`（默认开启）或 `ble_spoof_u0=0`（恢复四代原生广播）；
   - 手机打开 **Creators' App -> 添加相机（蓝牙扫描）**，相机开启蓝牙与配对模式；
   - 导出 `/ASTRA/logs/boot.log` 核对 `G4BLE_ADV_SPOOF: 已挂载 libInfraBluetoothLowEnergy.so` 与 `G4BLE_ADV_SPOOF: pvtCoreDmSetConfigAdvData ... ->U0` 命中记录。
