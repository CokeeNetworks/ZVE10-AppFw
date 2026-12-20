# 四代 ZV-E10（FW 2.03）蓝牙 BLE 协议栈与启动脚本静态调研报告

> 分析范围：仅基于 `firmware/gen4_fw203/firmware.tar_unpacked/0700_part_image/dev/nflasha15_unpacked/` 下的静态只读 ELF 符号、节区、字符串与 Shell 脚本；结合 `docs/creators-app-notes.md` 第 3、4 节背景。

---

## 1. 四代蓝牙后台服务启动机制（`bin/startBTCore.sh` 与相关进程/脚本）

### 1.1 启动调用链

四代 ZV-E10 采用 **Broadcom BSA（Bluetooth Stack Architecture）** 守护进程架构，整体启动链路如下：

1. **资源管理入口**：`libResourceBluetooth.so` 导出系统生命周期接口 `ResourceBluetooth_init` / `ResourceBluetooth_res` / `ResourceBluetooth_sus` 及 `rsrc_bt_startBluetooth` / `rsrc_bt_stopBluetooth`。
2. **上层服务触发**：`libInfraBluetooth.so`（`InfraBluetooth::jobStartBtOnBoot` / `jobStartBt` → `pvtStartBT`）与 `libInfraBluetoothLowEnergy.so`（`InfraBluetoothLowEnergyCommon::StartBT`）均链接 `libInfraBluetoothCore.so`。
3. **进程拉起与同步**：`libInfraBluetoothCore.so` 中的 `InfraBTCore_::CBTCoreProcess` 负责管理后台守护进程：
   - 入口：`startProcess` / `startProcessOnBoot` → `startProcess_BCM_BSA` → `startBcmBsaServer` → `startBcmBsaServerCommon`。
   - 准备阶段：初始化 `/tmp_bt` 目录，通过 `makeLocalKeyFile` 将 `libbackup.so` 持久化密钥写入 `/tmp_bt/ble_local_keys`；按需通过 `makeToken` 写入 `/tmp_bt/NOTLOAD` 或 `/tmp_bt/DEBUG` 标志文件。
   - 异步拉起：借助 `libBTUtils.so`（内置命令字符串 `"/usr/bin/startBTCore.sh &"`，偏移 `0x000034cc`）在后台启动 `/usr/bin/startBTCore.sh`。
   - 就绪等待：依次调用 `waitPidFile("/tmp_bt/bsa_s_pid")` 与 `waitDaemonFile("/tmp_bt/bt-daemon-socket")`，随后经 `libosal_uipc.so` 通过 Unix Socket（`/tmp_bt/bt-daemon-socket`）与守护进程通信。
4. **待机低功耗唤醒（WoLE）**：`libInfraBluetoothCore.so` 另内置 `InfraBTCore_::CBTWoLE`，在关机/休眠阶段绕过 `bsa_server`，直接打开 `/dev/ttyBT` 向 BCM4339 芯片下发原始 HCI 命令（`hci_set_adv_param` / `hci_set_adv_data` / `hci_set_adv_enable` / `hci_adv_packet_content_filter` 与 LE Hibernate VSC）。

### 1.2 `bin/startBTCore.sh` 执行逻辑与涉及进程/文件

| 类别 | 路径 / 名称 | 作用说明 |
| :--- | :--- | :--- |
| 启动脚本 | `/usr/bin/startBTCore.sh`（`bin/startBTCore.sh`, 1,283 B） | 根据标志文件组装参数启动 `bsa_server`，并轮询写入单 PID 文件 |
| 后台守护进程 | `/usr/bin/bsa_server`（`bin/bsa_server`, 5.39 MB） | Broadcom BSA 蓝牙协议栈服务端 |
| 蓝牙串口与固件 | `/dev/ttyBT`、`/usr/bin/bt_firm.hcd`（61.8 KB） | BCM4339 HCI UART 设备与固件补丁（同目录另有 `bt_firm_sar.hcd`、`btRFTest.elf`、`btblog.elf`） |
| 运行时控制/IPC 文件 | `/tmp_bt/ble_local_keys`、`/tmp_bt/bsa_s_pid`、`/tmp_bt/bt-daemon-socket` | BLE 绑定密钥文件、守护进程 PID 文件、BSA UIPC 通信套接字 |
| 模式开关文件 | `/tmp_bt/DEBUG`、`/tmp_bt/NOTLOAD` | 开启日志/HCI snoop 抓包（`snoop.cfa` + `bsa_log.txt`）与跳过 `.hcd` 固件重载 |

`startBTCore.sh` 的四路启动分支如下：

- **常规 + 加载固件**（无 `DEBUG`、无 `NOTLOAD`）：
  `/usr/bin/bsa_server -k /tmp_bt/ble_local_keys -u /tmp_bt/ -d /dev/ttyBT -p /usr/bin/bt_firm.hcd -all=0 &`
- **常规 + 跳过固件加载**（无 `DEBUG`、有 `NOTLOAD`）：
  `/usr/bin/bsa_server -r 14 -k /tmp_bt/ble_local_keys -u /tmp_bt/ -d /dev/ttyBT -all=0 &`
- **调试模式**（存在 `/tmp_bt/DEBUG`）：在上述两路基础上增加 `-b /tmp_bt/snoop.cfa -all=5 > /tmp_bt/bsa_log.txt`（可通过创建 `/tmp_bt/DEBUG` 在真机直接抓到 HCI BLE 广播包与交互日志）。
- **PID 同步循环**：脚本末尾以 `while :` 持续执行 `pidof bsa_server > /tmp_bt/bsa_s_pid`，确认文件非空且不含空白字符（仅存在单个有效 PID）后退出，通知 `CBTCoreProcess::waitPidFile` 启动完成。

---

## 2. 四个蓝牙动态库的 `DT_NEEDED` 与关键导出符号

### 2.1 总览与依赖关系

| 库文件 | 体积 | 导出 / 导入符号数 | `DT_NEEDED` | 职责定位 |
| :--- | ---: | ---: | :--- | :--- |
| `libInfraBluetoothLowEnergy.so` | 264,596 B | 685 / 74 | `libbackup.so`, `libInfraBluetoothCore.so`, `libBTUtils.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1` | BLE 业务状态机、厂商广播组包、配对与 4 个索尼私有 GATT 服务 |
| `libInfraBluetooth.so` | 90,200 B | 224 / 85 | `libbackup.so`, `libInfraBluetoothCore.so`, `libBTUtils.so`, `libBTAdjust.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1` | 公共/经典 BT 启停、OOB、配对认证、扫描与 LE 广播间隔查询 |
| `libInfraBluetoothCore.so` | 168,992 B | 602 / 122 | `libosal_uipc.so`, `libBTUtils.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1` | BSA 客户端 API（`BSA_Dm*` / `BSA_Sec*` / `BSA_Ble*`）、`CBTCoreProcess` 进程管理、`CBTWoLE` 待机 HCI |
| `libResourceBluetooth.so` | 7,800 B | 14 / 28 | `libbackup.so`, `libBTUtils.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1` | 系统资源层薄封装（`ResourceBluetooth_{init,res,sus}`、`rsrc_bt_{start,stop}Bluetooth`） |

### 2.2 `libInfraBluetoothLowEnergy.so` 关键导出符号与字符串

该库包含 6 个核心 C++ 类：顶层状态机 `InfraBluetoothLowEnergy`（18 张 `evtTbl_*` 表，线程名 `InfraBluetoothLowEnergyMainThread`）、BSA 适配层 `InfraBluetoothLowEnergyCommon`，以及 4 个索尼私有 GATT 服务——`DICameraDeviceControlService`（UUID 基址 `8000CC00CC00FFFFFFFFFFFFFFFFFFFF`）、`DILocationService`（`8000DD00...`）、`DIPairingService`（`8000EE00...`）、`DIRemoteControlService`（`8000FF00...`）。

**（1）广播组包、启停与解析相关符号**

| 虚拟地址 | 大小 | 导出符号（mangled / 语义） |
| :--- | ---: | :--- |
| `0x000226b5` | 838 B | `_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb`（`pvtCoreDmSetConfigAdvData`：向 BSA 下发广播数据） |
| `0x00022a41` | 332 B | `_ZN29InfraBluetoothLowEnergyCommon8SeSetAdvEhPhhb`（`SeSetAdv`：服务端设置广播内容） |
| `0x00024799` | 728 B | `_ZN29InfraBluetoothLowEnergyCommon10SeStartAdvEPFvNS_17ST_MSG_ASYNC_COMPEE`（`SeStartAdv`：读取 backup 并启动广播） |
| `0x000229fd` | 68 B | `_ZN29InfraBluetoothLowEnergyCommon16SeSetPreviousAdvEb` |
| `0x0001cea9` | 112 B | `_ZN23InfraBluetoothLowEnergy16pvtSetRemoconAdvEv`（更新遥控广播字段） |
| `0x0001b99d` | 468 B | `_ZN23InfraBluetoothLowEnergy23jobCommonSeStartAdvCompEPNS_15ST_INTERNAL_MSGE` |
| `0x0001e445` | 92 B | `_ZN29InfraBluetoothLowEnergyCommon18ClIsSonyCamFromAdvEPKh`（客户端侧校验 `0x012D` 索尼相机广播） |
| `0x0001e50d` | 132 B | `_ZN29InfraBluetoothLowEnergyCommon24ClGetManufacturerAdvDataEhPKhPhh` |
| `0x000164e1` | 132 B | `_ZN23InfraBluetoothLowEnergy22pvtGetDICamInfoFromAdvEPKhPN25nsInfraBluetoothLowEnergy14ST_BT_ADV_DATAE` |
| `0x0001664d` | 228 B | `_ZN23InfraBluetoothLowEnergy16pvtDecodeAdvDataEPKhPN25nsInfraBluetoothLowEnergy14ST_BT_ADV_DATAE` |
| `0x000484e0` | 8 B | `g_DICamAdvData`（`.bss` 相机广播载荷缓存） |
| `0x000526f9` | 2 B | `_ZN23InfraBluetoothLowEnergy17m_funcFlagAdvDataE`（`.bss` 广播功能标志位） |

**（2）`server_info` / `support_info` / `remocon` 相关符号**

| 虚拟地址 | 大小 | 导出符号 |
| :--- | ---: | :--- |
| `0x0001d0b9` | 1,572 B | `_ZN23InfraBluetoothLowEnergy16jobServerSetInfoEPNS_15ST_INTERNAL_MSGE`（服务端信息设置主分发器） |
| `0x0001caad` | 252 B | `_ZN23InfraBluetoothLowEnergy16jobServerGetInfoEPNS_15ST_INTERNAL_MSGE` |
| `0x0001cf19` | 416 B | `_ZN23InfraBluetoothLowEnergy19pvtSetRemoconStatusEPN25nsInfraBluetoothLowEnergy10ST_MSG_REQE`（遥控模式启停） |
| `0x000163e5` | 112 B | `_ZN23InfraBluetoothLowEnergy38jobDICamServerRemoteSettingSupportInfoEPNS_15ST_INTERNAL_MSGE` |
| `0x000171f9` | 256 B | `_ZN23InfraBluetoothLowEnergy21jobDICamServerSetInfoEPNS_15ST_INTERNAL_MSGE` |
| `0x00013c01` | 436 B | `_ZN23InfraBluetoothLowEnergy28pvtGetUnifiedIdFromRequestIdEl`（OSAL 请求 ID → 内部事件 ID 映射） |
| `0x0002ddd1` | 176 B | `_ZN28DICameraDeviceControlService26SeRemoteSettingSupportInfoENS_43ST_DICAM_SERVER_REMOTE_SETTING_SUPPORT_INFOE` |
| `0x00033a21` | 80 B | `_ZN17DILocationService19pvtCheckSupportInfoEPKhPh` |
| `0x00036f11` | 200 B | `_ZN22DIRemoteControlService9SeSetInfoEhRKNS_14ST_SE_SET_INFOE` |
| `0x00047ea0` | 24 B | `_ZN28DICameraDeviceControlService22m_serverSupportIDTableE`（`.data` 服务端支持 ID 表） |
| `0x000526e8` | 16 B | `_ZN23InfraBluetoothLowEnergy26m_remoteSettingSupportInfoE`（`.bss` 远程设置支持信息缓存） |

**（3）配对相关符号与 `.rodata` 字符串**

- 关键函数与状态：`InfraBluetoothLowEnergyCommon::SetPairingEnable(bool)`（`0x0002627d`, 24 B）、`m_isPairingEnable`（`0x00054d00`, 1 B）、`AuthenticatePairing`（`0x000281d5`）、`DIPairingService::SeStart`（`0x00030405`）、`g_pairingServiceTable`（`0x00045b8c`, 60 B）。
- `.rodata` 关键字符串：`EN_COMP_ID_SE_START_ADV`（`0x000376a8`）、`EN_COMP_ID_AUTHENTICATE_PAIRING`（`0x00037688`）、`EN_COMP_ID_CL_PAIRING_REQ`（`0x000377f4`）、`EN_ID_PAIRING_REQ_AUTH_EVT`（`0x0003786d`）、`EN_ID_PAIRING_COMPLETE_EVT`（`0x00037888`）。

### 2.3 其余 3 个 `.so` 的关键符号

- **`libInfraBluetooth.so`**：`InfraBluetooth::pvtGetLeAdvIntervalMin`（`0x0000ad75`）、`pvtGetLeAdvIntervalMax`（`0x0000adc1`）、`jobGetBtPairingInfo`（`0x00009e51`）、`jobAuthenticatePairing`（`0x0000bee9`）、`jobRequestPairing`（`0x0000c0a5`）、`jobCancelPairing`（`0x0000c339`）、`jobStartBtOnBoot`（`0x0000f319`）、`pvtStartBT`（`0x0000e525`）；`.rodata` 含 `CT_ID_GET_BT_PAIRING_INFO`、`CT_ID_AUTHENTICATE_PAIRING`、`CT_ID_REQUEST_PAIRING`、`CT_ID_CANCEL_PAIRING`。
- **`libInfraBluetoothCore.so`**：
  - BSA 设备配置 API：`BSA_DmSetConfigInit`（`0x00016b45`）、`BSA_DmSetConfig`（`0x00016bfd`）、`BSA_DmGetConfigInit`（`0x00016a39`）、`BSA_DmGetConfig`（`0x00016a95`）；
  - 待机 WoLE 广播：`CBTWoLE::LE_Set_Advertise_Parameters`（`0x0000be99`）、`LE_Set_Advertise_Data`（`0x0000bfe5`）、`LE_Set_Advertise_Enable`（`0x0000c425`）、`LE_ADV_BRCM_Packet_Content_Filter`（`0x0000c4a5`），及 `.data` 模板 `hci_set_adv_data`（`0x00030dae`, 32 B）、`hci_set_adv_param`（`0x00030e50`, 15 B）、`hci_set_adv_enable`（`0x00030d99`, 1 B）；
  - 进程与密钥管理：`CBTCoreProcess::startBcmBsaServerCommon`（`0x0000d3a5`）、`stopBcmBsaServer`（`0x0000d709`）、`makeLocalKeyFile`（`0x0000d15d`）；`.rodata` 含 `/tmp_bt/ble_local_keys`、`/tmp_bt/NOTLOAD`、`/tmp_bt/DEBUG`、`/tmp_bt/bsa_s_pid`、`/tmp_bt/bt-daemon-socket`，`.data` 含 `/dev/ttyBT`。
- **`libResourceBluetooth.so`**：仅导出 `ResourceBluetooth_init`（`0x00001239`）、`ResourceBluetooth_res`（`0x00001399`）、`ResourceBluetooth_sus`（`0x00001425`）、`rsrc_bt_startBluetooth`（`0x000014c1`）、`rsrc_bt_stopBluetooth`（`0x000014cd`），无 BLE 业务与广播字符串。

---

## 3. `0x012D` 厂商广播组包线索与 `set_server_info` 结构体/错误码线索

### 3.1 `0x012D` 厂商广播组包线索

1. **常量扫描结果**：
   - `libInfraBluetoothLowEnergy.so` 与 `libInfraBluetoothCore.so` 的 `.rodata`/`.data` 中**不存在**静态字节串 `2d 01 03 00` 或 `01 2d 00 03`，说明厂商广播载荷是**运行时动态拼装**而非写死在只读静态数组中。
   - 在 `libInfraBluetoothLowEnergy.so` `.text` 中直接检索到 Thumb-2 立即数指令：`0x0001e478: MOVW r2, #0x012d`（位于 `InfraBluetoothLowEnergyCommon::ClIsSonyCamFromAdv(unsigned char const*)`），证实协议栈确实以小端 `0x012D` 作为索尼相机厂商 ID；另在 `jobSeStartComp`（`0x0001c1b6`）亦出现 `0x012d` 常量。
2. **运行时广播装配路径**：
   - `InfraBluetoothLowEnergyCommon::SeStartAdv`（`0x00024799`）在启动广播前多次调用 `pvtReadBackup`（`0x00028869`）从 `libbackup.so` 读取机身/配对配置；
   - `InfraBluetoothLowEnergy` 将相机广播能力/状态维护于 `.bss` 的 `g_DICamAdvData`（`0x000484e0`, 8 B）与 `m_funcFlagAdvData`（`0x000526f9`, 2 B），配对开关维护于 `m_isPairingEnable`（`0x00054d00`, 1 B）；遥控模式变化时由 `pvtSetRemoconAdv`（`0x0001cea9`）更新广播数据；
   - 广播字节最终通过 `InfraBluetoothLowEnergyCommon::SeSetAdv(uchar, uchar*, uchar, bool)`（`0x00022a41`）写入，并由 `InfraBluetoothLowEnergyCommon::pvtCoreDmSetConfigAdvData(uchar*, uchar, bool)`（`0x000226b5`, 838 B）封装进 `tBSA_DM_SET_CONFIG` 结构体，调用 `libInfraBluetoothCore.so` 的 `BSA_DmSetConfig`（`0x00016bfd`）经 UIPC 送入 `bsa_server`。
   - 休眠/关机 WoLE 广播则走独立路径：`libInfraBluetoothCore.so::CBTWoLE::LE_Set_Advertise_Data`（`0x0000bfe5`）填充 `.data` 的 32 B 缓冲 `hci_set_adv_data`（`0x00030dae`，静态初始仅第 13 字节为 `0x21`）后直发 `/dev/ttyBT`。

### 3.2 `set_server_info` 错误码与结构体线索

结合 `docs/creators-app-notes.md` 第 3 节中真机报错：
- `sequence_bluetooth_set_support_info::run()(32) set_server_info_type_support_info NG`
- `sequence_set_bluetooth_remote_control_mode ... set_server_info(REMOCON_START/STOP) NG`

四代 `libInfraBluetoothLowEnergy.so` 中的对应处理结构如下：

1. **OSAL 消息分发链路**：
   - `appFw.so`（`infra_wrapper_bluetooth::detail::create_set_server_info`）通过 OSAL 队列向 `InfraBluetoothLowEnergyMainThread` 投递 `nsInfraBluetoothLowEnergy::ST_MSG_REQ`；
   - 入口 `pvtGetUnifiedIdFromRequestId(long)`（`0x00013c01`, 436 B）将请求码映射为内部事件 ID，并依据当前状态机表（`evtTbl_idle` / `evtTbl_started_bt` / `evtTbl_started_profile` / `evtTbl_connected` 等 18 张 1,200 B 状态表）路由到具体 `job*`；未注册或状态不匹配的请求会被直接拒收并返回错误码（上层记录为 `NG`）。
2. **`jobServerSetInfo` 与子服务结构**：
   - `InfraBluetoothLowEnergy::jobServerSetInfo(ST_INTERNAL_MSG*)`（`0x0001d0b9`, 1,572 B）是处理 `set_server_info` 类消息的主函数，内部调用 `SetPairingEnable`、`DILocationService::pvtCheckSupportInfo`、`DICameraDeviceControlService::SeNotifyInfo` 等；
   - 遥控模式由 `InfraBluetoothLowEnergy::pvtSetRemoconStatus(ST_MSG_REQ*)`（`0x0001cf19`, 416 B）与 `DIRemoteControlService::SeSetInfo(uchar, ST_SE_SET_INFO const&)`（`0x00036f11`）处理；
   - 远程设置支持信息由 `jobDICamServerRemoteSettingSupportInfo`（`0x000163e5`）→ `DICameraDeviceControlService::SeRemoteSettingSupportInfo`（`0x0002ddd1`）处理，四代侧支持信息缓存 `m_remoteSettingSupportInfo` 仅 **16 字节**，且 `m_serverSupportIDTable` 仅 **24 字节**。
3. **跨代失败（NG）机理推断**：
   - 五代 `appFw.so` 下发的 `set_server_info_type_support_info` 与 `REMOCON_START/STOP` 载荷中，很可能包含五代新增的 `server_info_type` 枚举值、扩展后的 `ST_MSG_REQ` 结构体尺寸/字段偏移，或下发时机早于四代状态机进入 `evtTbl_started_profile`，从而在 `pvtGetUnifiedIdFromRequestId` / `jobServerSetInfo` / `pvtSetRemoconStatus` 校验分支失败返回 NG。

---

## 4. 初步判断：最可能下手的 `.so` 与目标函数

### 4.1 修改 BLE 广播 `mModelCode`（`"U0"`/`"U1"`）与配对能力位

| 优先级 | 目标 `.so` | 目标函数 / 地址 | 理由与实施思路 |
| :---: | :--- | :--- | :--- |
| **首选（统一出口）** | `libInfraBluetoothLowEnergy.so` | `InfraBluetoothLowEnergyCommon::pvtCoreDmSetConfigAdvData(uchar*, uchar, bool)` (`0x000226b5`) | 所有常规开机态 BLE 广播最终都经此函数组装 `tBSA_DM_SET_CONFIG`；Hook 入口或出口即可集中定位 `0x012D 0x0003` 厂商 AD 结构，将 `mModelCode`（偏移 `+5..+6`）覆写为 `"U0"`（`0x55 0x30`）并在配对窗口置位 `PairingSupported | PairingEnabled`（`0xC0`） |
| **备选（更底层）** | `libInfraBluetoothCore.so` | `BSA_DmSetConfig` (`0x00016bfd`) | 作为发往 `bsa_server` 的总出口，可在 `adv_data` / `mfg_data` 生效前做无侵入改写，同时便于抓包打印四代原始厂商广播字节（也可配合 `/tmp_bt/DEBUG` 生成 `/tmp_bt/snoop.cfa` 验证） |
| **源头核查** | `libInfraBluetoothLowEnergy.so` | `SeSetAdv` (`0x00022a41`)、`SeStartAdv` (`0x00024799`)、`SetPairingEnable` (`0x0002627d`) | 反汇编核对 `g_DICamAdvData`（8 B）与 `m_funcFlagAdvData`（2 B）各字节定义，确认 `mModelCode` 来源是 `libbackup.so` 还是硬编码 |
| **待机扩展（按需）** | `libInfraBluetoothCore.so` | `CBTWoLE::LE_Set_Advertise_Data` (`0x0000bfe5`) | 仅在需要支持“关机/待机状态下被 Creators' App BLE 发现唤醒”时才需同步改写 `hci_set_adv_data` |

### 4.2 修复 `set_server_info_type_support_info NG` 与 `REMOCON_START/STOP NG`

| 优先级 | 目标位置 | 目标函数 / 地址 | 理由与实施思路 |
| :---: | :--- | :--- | :--- |
| **首选（零改动四代库）** | 五代 `appFw.so` OSAL 队列边界（`g4host` 桥接层） | `infra_wrapper_bluetooth::detail::create_set_server_info` 对应 OSAL 发送队列 | 与现有 `g4host` 跨代消息桥接方案一致：先抓取五代发往 `libInfraBluetoothLowEnergy.so` 的原始 `ST_MSG_REQ`（消息 ID、长度、payload hex），再将五代扩展的 `support_info` / `REMOCON` 类型与偏移翻译为四代兼容布局 |
| **配合反汇编定位** | `libInfraBluetoothLowEnergy.so` | `InfraBluetoothLowEnergy::jobServerSetInfo` (`0x0001d0b9`)、`pvtGetUnifiedIdFromRequestId` (`0x00013c01`)、`pvtSetRemoconStatus` (`0x0001cf19`)、`jobDICamServerRemoteSettingSupportInfo` (`0x000163e5`) | 静态反汇编提取四代 `ST_MSG_REQ` 的精确 `req_id`、子类型 `switch` 表、结构体字段偏移及返回错误码，对照五代载荷即可确认是枚举号差异、字段长度不匹配还是状态机时序拒绝 |
