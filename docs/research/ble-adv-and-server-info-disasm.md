# 四代 ZV-E10（FW 2.03）BLE `0x012D` 广播包与 `set_server_info` 静态反汇编精查报告

本文基于 `firmware/gen4_fw203/firmware.tar_unpacked/0700_part_image/dev/nflasha15_unpacked/lib/` 下四代 ZV-E10（FW 2.03）实库 `libInfraBluetoothLowEnergy.so`、`libInfraBluetoothCore.so` 与 `libIMDB.so` 的纯静态只读 ELF 解析与 ARM/Thumb-2 反汇编，精确定位：

1. `0x012D` 索尼厂商 BLE 广播包的完整字节布局、Backup ID 来源、核心全局变量位定义及最安全 GOT Hook 出口；
2. 真机开机日志中 `set_server_info_type_support_info NG` 与 `set_server_info(REMOCON_START/STOP) NG` 的指令级失败根因与按需加载链路；
3. 面向 `appFwBoot_real.so` 的可落地 GOT Hook 摘要表。

---

## 一、`0x012D` 厂商广播包精确字节布局与 Hook 出口

### 1.1 目标函数反汇编与 ARM EABI 调用约定核对

| 函数 | VA（Thumb） | 大小 | ARM EABI 参数寄存器 (`r0..r3` + 栈) | 核心职责 |
| :--- | :--- | :--- | :--- | :--- |
| `InfraBluetoothLowEnergyCommon::pvtCoreDmSetConfigAdvData(unsigned char*, unsigned char, bool)` | `0x000226b5` | 838 B | `r0 = this` (`fp`)<br>`r1 = data` (`sl`)<br>`r2 = len` (`r5`)<br>`r3 = isScanRsp` (`r8`) | 通过 OSAL 同步队列 `0x01a10589` 调用 `BSA_DmSetConfigInit`（opcode `0`）与 `BSA_DmSetConfig`（opcode `1`）下发 `0x2d0` 字节 `tBSA_DM_SET_CONFIG` |
| `InfraBluetoothLowEnergyCommon::SeSetAdv(unsigned char, unsigned char*, unsigned char, bool)` | `0x00022a41` | 332 B | `r0 = this` (`r5`)<br>`r1 = tag` (`sl`)<br>`r2 = data` (`r8`)<br>`r3 = len` (`r6`)<br>`[sp+0x30] = bApply` | 维护 `this + 0x08` 处 22 字节 (`0x16`) 厂商广播缓冲区（`this + 0x1e` 为当前长度），按 Sony 内部 TLV 追加/原地覆写子项；若 `bApply != 0` 则调用 `pvtCoreDmSetConfigAdvData(this, this+8, 0x16, false)` |
| `InfraBluetoothLowEnergyCommon::SeStartAdv(void (*)(ST_MSG_ASYNC_COMP))` | `0x00024799` | 728 B | `r0 = this` (`r6`)<br>`r1 = cb` (`sb`) | 先调 `pvtCoreDmSetConfigAdvData(this, this+8, 0x16, false)` 下发厂商广播包；再从 `libbackup.so` 读取蓝牙设备名，调 `pvtCoreDmSetConfigAdvData(this, nameBuf, 0x1f, true)` 下发 Scan Response；最后发 `InfraBT` 消息 `0x1000`/`0x100b` 启动广播 |
| `InfraBluetoothLowEnergyCommon::ClIsSonyCamFromAdv(unsigned char const*)` | `0x0001e445` | 92 B | `r0 = this`<br>`r1 = adv` (`r4`) | 调用 `pvtGetByteNumInAdvData(this, 0xff, adv)` 定位 AD Type `0xFF`，校验 `adv[idx+1..2] == 0x012D` 且 `adv[idx+3..4] == 0x0003` |
| `InfraBluetoothLowEnergyCommon::InfraBluetoothLowEnergyCommon()`（构造函数） | `0x000293e5` | 672 B | `r0 = this` (`r8`) | 初始化 `this + 0x08` 前 8 字节固定头（含 `0x012D`、`0x0003`、`0x0064` 及从 Backup 读取的 2 字节 `mModelCode`），将 `this + 0x1e` 置为 `8` |

#### `pvtCoreDmSetConfigAdvData` 写入 `tBSA_DM_SET_CONFIG` 结构体偏移（总长 `0x2d0` B）

在 `0x0002276c` 将 `BSA_DmSetConfigInit` 返回的 `0x2d0` 字节结构体拷贝至栈上 `cfg = r7 + 4` 后，各字段写入偏移如下（均相对于 `cfg` 起始地址 `r7 + 4`）：

| `tBSA_DM_SET_CONFIG` 偏移 | 栈址 (`r7 + off`) | 类型/长度 | 写入值与语义 |
| :--- | :--- | :--- | :--- |
| `+0x000` | `[r7, #0x004]` | `uint32_t` | `config_mask`：`isScanRsp == 0` 时为 `0x00008000` (`BLE_ADV_CONFIG_MASK`)；`isScanRsp == 1` 时为 `0x00008004` (`BLE_ADV_CONFIG_MASK \| NAME_MASK`) |
| `+0x004` | `[r7, #0x008]` | `uint8_t` | `enable = 1` |
| `+0x00d` | `[r7, #0x011]` | `char[249]` | `name`：仅 `isScanRsp == 1` 时 `memcpy(cfg + 0x0d, data, len)`（`len = 0x1f`），并在 `cfg + 0x105` (`[r7, #0x109]`) 写 `0x00` |
| **`+0x214`** | `[r7, #0x218]` | `uint8_t` | **`adv_config.len`**（厂商广播数据长度，由 `SeSetAdv`/`SeStartAdv` 传入 `0x16` = 22 B） |
| `+0x215` | `[r7, #0x219]` | `uint8_t` | `adv_config.flag = 0x07`（仅 `isScanRsp == 0`） |
| **`+0x216`** | `[r7, #0x21a]` | `uint8_t[31]` | **`adv_config.p_val[31]`（厂商广播数据缓冲区）**：先 `memset(cfg + 0x216, 0, 0x1f)`，再 `memcpy(cfg + 0x216, data, len)` |
| `+0x238` | `[r7, #0x23c]` | `uint32_t` | `adv_config.adv_data_mask`：`isScanRsp == 0` 时写入 `0x46`（含 Manufacturer Specific Data `0x40` + Services + Flags）；`isScanRsp == 1` 时写入 `0x01` (`DEV_NAME`) |
| `+0x23e` | `[r7, #0x242]` | `uint8_t` | `adv_config.num_service`（自增 1，并在 `+0x24c/+0x250/+0x254` 及 UUID 数组写入 `0x1800` GAP Service） |
| `+0x283` | `[r7, #0x287]` | `uint8_t` | `adv_config.is_scan_rsp`（`0` = Advertising Data，`1` = Scan Response） |

---

### 1.2 22 字节厂商广播数组 (`data[0..21]`) 精确字节布局与 Backup ID 来源

`InfraBluetoothLowEnergyCommon` 构造函数（`0x0002944a..0x000294d8`）先写入前 8 字节固定头至 `this + 0x08`；随后 `InfraBluetoothLowEnergy::jobSeStartComp`（`0x0001c24e` 与 `0x0001c3aa`）依次通过 `SeSetAdv(tag=1, ...)` 和 `SeSetAdv(tag=2, ...)` 在下标 `8` 之后按 Sony 内部 TLV 格式（1 字节头 `header = ((len & 0xf) << 4) | (tag & 0xf)` + `len` 字节载荷）追加子字段：

| `data[]` 下标 | `tBSA_DM_SET_CONFIG` 偏移 | 长度 | 内容 / 字节值 | 来源与说明 |
| :--- | :--- | :--- | :--- | :--- |
| `data[0..1]` | `+0x216..+0x217` | 2 B | `0x2D, 0x01` | Sony Company ID **`0x012D`**（小端），构造函数硬编码 |
| `data[2..3]` | `+0x218..+0x219` | 2 B | `0x03, 0x00` | Sony Camera Device Type **`0x0003`**（小端），构造函数硬编码 |
| `data[4..5]` | `+0x21a..+0x21b` | 2 B | `0x64, 0x00` | 协议版本/子类型 **`0x0064`**（小端），构造函数硬编码 (`0x2d - 0x2a = 0x03`, `0x03 + 0x61 = 0x64`) |
| **`data[6]`** | **`+0x21c`** | 1 B | **`mModelCode[0]`** | **通过 `pvtReadBackup` 从 `libbackup.so` Backup ID `0x013e0012` 读取 1 字节** |
| **`data[7]`** | **`+0x21d`** | 1 B | **`mModelCode[1]`** | **通过 `pvtReadBackup` 从 `libbackup.so` Backup ID `0x013e0013` 读取 1 字节** |
| `data[8]` | `+0x21e` | 1 B | `0x21` | Tag `1` TLV 头：`(len=2 << 4) \| tag=1`（`jobSeStartComp` 首次写入） |
| `data[9]` | `+0x21f` | 1 B | `g_DICamAdvData[0]` | DICam 状态标志字节 0（见 1.3 节） |
| `data[10]` | `+0x220` | 1 B | `g_DICamAdvData[4]` | DICam 状态标志字节 4（见 1.3 节） |
| `data[11]` | `+0x221` | 1 B | `0x22` | Tag `2` TLV 头：`(len=2 << 4) \| tag=2`（`jobSeStartComp` 紧随 Tag 1 写入） |
| **`data[12]`** | **`+0x222`** | 1 B | **`m_funcFlagAdvData[0]`** | **功能与配对标志字节**：`PairingSupported = 0x80`（bit 7）、`PairingEnabled = 0x40`（bit 6） |
| `data[13]` | `+0x223` | 1 B | `m_funcFlagAdvData[1]` | 功能标志字节 1（默认 `0x00`） |
| `data[14..21]` | `+0x224..+0x22b` | 8 B | `0x00` 填充 | 剩余未用缓冲（总长度固定 `0x16` = 22 B） |

> **关键说明（四代原厂值与动态偏移）**：
> 1. **原厂 `mModelCode`**：并非硬编码在 `.so` 代码段中，而是每次构造 `InfraBluetoothLowEnergyCommon` 时从 **`libbackup.so` 的 `0x013e0012` / `0x013e0013`** 读出（纯静态固件镜像不含真机 NVRAM 内容，结合 `docs/creators-app-notes.md` 第 4 节，四代 ZV-E10 原厂值不是五代配对代际码 `"U0"`/`"U1"`）。
> 2. **原厂配对标志字节**：`m_funcFlagAdvData[0]` 位于 `.bss`（初始 `0x00`）；`jobSeStartComp` 置位 `0x03`，`jobServerSetInfo` `type=3` 仅操作 **bit 6 (`0x40`, `PairingEnabled`)**，全库反汇编未见对 **bit 7 (`0x80`, `PairingSupported`)** 的置位指令，因此四代原厂广播默认 bit 7 恒为 `0`。
> 3. **Scan Response 设备名 Backup ID**：`SeStartAdv` 读取蓝牙名称依次使用 `0x013e0001`（1 B 开关）→ `0x013e0000`（21 B）或 `0x003e0005`（17 B 默认机型名），以及 `0x019e0020`（1 B 覆盖开关）→ `0x019e001f`（21 B）。
> 4. **TLV 动态定位原则**：虽然正常启动顺序下 `Tag 1` 在 `data[8..10]`、`Tag 2` 在 `data[11..13]`（配对字节位于 `data[12]`），但 `SeSetAdv` 按调用顺序动态追加，因此 Hook 改写时**必须从 `data[8]` 起按 Sony TLV 步进**（`hdr = data[i]; tag = hdr & 0x0f; tlen = hdr >> 4; i += tlen + 1`）定位 `tag == 2`，避免假设固定偏移 `12`。

---

### 1.3 核心全局变量逐位/逐字节含义

1. **`g_DICamAdvData`（VA `0x000484e0`，大小 8 B，`.bss`，GOT `0x000429d8`）**
   - 仅 `[0]` 和 `[4]` 被打包进 `SeSetAdv(tag=1, buf, 2, ...)`：
   - **`[0]`**：
     - `bit 7 (0x80)`：由 `jobSeStartComp` (`0x1c21e`) 和 `jobServerSetInfo` `type=2` (`0x1d362`) 写入，来源为 **Backup ID `0x01a00001`**（1 B，远程开关机/状态使能）；
     - `bit 6 (0x40)`：`jobSeStartComp` (`0x1c226`) 无条件置 `1` (`orr r2, r2, #0x40`)；
     - `bit 4 (0x10)`：`Backup(0x01a00008) ? Backup(0x01a00001) : 0`（`0x1c214..0x1c22a`、`0x1d350..0x1d366`）。
   - **`[4]`**：
     - `bits 3..1`（mask `0x0e`）：由 `jobServerSetInfo` `type=1` (`0x1d282`, `bfi r3, r1, #1, #3`) 写入（合法输入 `0..3`，同步写入 **Backup ID `0x01a00000`**）。
   - `[1..3]`、`[5..7]`：保留未在广播中发送。

2. **`m_funcFlagAdvData`（VA `0x000526f9`，大小 2 B，`.bss`，GOT `0x0004293c`）**
   - 打包进 `SeSetAdv(tag=2, buf, 2, ...)`：
   - **`[0]`**：
     - `bit 7 (0x80)`：Creators' App 要求的 `PairingSupported`（四代代码未置位，默认 `0`）；
     - `bit 6 (0x40)`：`PairingEnabled`（`jobServerSetInfo` `type=3`：`val==1` 清 0、`val==2` 置 1，同步调用 `SetPairingEnable`）；
     - `bit 4 (0x10)`：位置信息服务（DILS）活跃位（`jobServerSetInfo` `type=4`：`val==1` 清 0、`val==2` 置 1；`type=5` 或 `m_transMode == 2` 时会被清 0）；
     - `bit 2 (0x04)`：蓝牙遥控（DIRC）使能位（`pvtSetRemoconStatus`：`val==2` 置 1、`val==1` 清 0；`m_transMode == 2` 时强清 0）；
     - `bits 1..0 (0x03)`：DICam 服务启动就绪位（`jobSeStartComp` 在 `DICameraDeviceControlService::SeSetTransMode` 成功后执行 `|= 0x03`）。
   - **`[1]`**：扩展功能标志字节，默认 `0x00`。

3. **`m_isPairingEnable`（VA `0x00054d00`，大小 1 B，`.bss`，GOT `0x00042ae4`）**
   - `bool`（`0` = 禁止配对，`1` = 允许配对），由 `InfraBluetoothLowEnergyCommon::SetPairingEnable(bool)`（`0x0002627d`，GOT `0x00042238`）唯一写入。
   - `jobSeStartComp`（`0x1c368..0x1c394`）和 `jobServerSetInfo` `type=3`（`0x1d3ba..0x1d3e4`）均根据 `m_funcFlagAdvData[0] & 0x40` 同步更新该布尔值，控制底层 BLE 安全层是否接受对端配对请求。

---

### 1.4 ELF 安全属性、GOT 偏移与 Hook 点选型评估

#### ELF 保护状态对比

| 目标库 | `PT_GNU_RELRO` | `DT_SYMBOLIC` | `DT_BIND_NOW` / `DT_FLAGS` | `.got` 范围 | GOT 可写性 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `libInfraBluetoothLowEnergy.so` | **False**（无） | 无 | 无 | `0x000421b8`（2,496 B / `0x9c0`） | **直接可写** |
| `libInfraBluetoothCore.so` | **False**（无） | 无 | 无 | `0x000304f4`（2,192 B / `0x890`） | **直接可写** |

#### 关键 `.rel.plt` (`R_ARM_JUMP_SLOT`, type=22) GOT 偏移

| 所在 `.so` | 符号 | GOT 偏移 | 说明 |
| :--- | :--- | :--- | :--- |
| `libInfraBluetoothLowEnergy.so` | `_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb` | **`0x00042394`** | **所有 BLE 广播/ScanRsp 更新的唯一汇聚出口（推荐 Hook 点）** |
| `libInfraBluetoothLowEnergy.so` | `_ZN29InfraBluetoothLowEnergyCommon8SeSetAdvEhPhhb` | `0x00042354` | 仅更新子 TLV，无法单独覆盖 `SeStartAdv` 的初始下发路径 |
| `libInfraBluetoothLowEnergy.so` | `_ZN29InfraBluetoothLowEnergyCommon10SeStartAdvEPFvNS_17ST_MSG_ASYNC_COMPEE` | `0x0004281c` | 仅启动广播时调用，无法覆盖运行期 `SeSetAdv` 刷新 |
| `libInfraBluetoothLowEnergy.so` | `_ZN29InfraBluetoothLowEnergyCommon16SetPairingEnableEb` | `0x00042238` | 控制协议栈配对使能状态 `m_isPairingEnable` |
| `libInfraBluetoothLowEnergy.so` | `Backup_read` / `pvtReadBackup` | `0x00042278` / `0x00042220` | 构造期读 `0x013e0012`/`0x013e0013`（但无法控制配对标志位） |
| `libInfraBluetoothCore.so` | `BSA_DmSetConfig` | `0x00030898` | 底层 Broadcom BSA 通用 DM 配置入口（`libInfraBluetoothLowEnergy.so` 不直接 PLT 调用它，而是走 OSAL 队列 `0x01a10589`） |
| `libInfraBluetoothCore.so` | `BSA_DmSetConfigInit` | `0x00030544` | 底层 `tBSA_DM_SET_CONFIG` 初始化 |

#### Hook 点安全性评估：`pvtCoreDmSetConfigAdvData` 明显优于 `BSA_DmSetConfig`

1. **零跨模块副作用**：`BSA_DmSetConfig` 位于 `libInfraBluetoothCore.so`，同时服务于经典蓝牙名称、可见性、Scan Response 及所有 DM 配置，且与 `libInfraBluetoothLowEnergy.so` 之间隔着 OSAL 队列 `0x01a10589`。而 `pvtCoreDmSetConfigAdvData(this, data, len, isScanRsp)` 位于 `libInfraBluetoothLowEnergy.so` 内，是 `SeStartAdv`、`SeSetAdv`、`jobSeStartComp`、`jobServerSetInfo`、`pvtSetRemoconAdv` 的**唯一汇聚点**，天然以 `isScanRsp == false` 区分广播包与 Scan Response。
2. **不污染原缓冲区与 NVRAM，支持秒级回退**：Hook 函数只需在 `isScanRsp == false && data != NULL && len >= 8 && data[0]==0x2d && data[1]==0x01 && data[2]==0x03 && data[3]==0x00` 时，将 `data[0..len-1]` 拷贝至栈上 22 字节临时数组 `buf[22]`，改写 `buf[6] = 'U'; buf[7] = '0';` 并按 TLV 扫描 `tag == 2` 对首字节执行 `|= 0xC0`（若尚未包含 `tag == 2` 且 `len <= 19`，可在首个 `0x00` 处补写 `0x22, 0xC0, 0x00`），再转发给原 `pvtCoreDmSetConfigAdvData(this, buf, len, false)`。既不修改 `this + 8` 原始状态，也不触碰 `libbackup.so` 分区。
3. **配对握手配套注意**：仅在广播包置位 `0xC0` 可让 Creators' App 扫描列表显示相机；当用户实际点击配对时，若 `m_isPairingEnable` (`0x00054d00`) 仍为 `0`，协议栈会拒绝配对请求。因此在开启配对广播时（或当 `tag == 2` 原本不含 `0x40` 时），需确认已触发配对窗口或同步调用 `SetPairingEnable(this, true)`。

---

## 二、`set_server_info` 与 `REMOCON_START/STOP` 失败根因反汇编

### 2.1 `pvtGetUnifiedIdFromRequestId(long)` (`0x00013c01`, 436 B) 完整映射表

该函数将上层 `ST_MSG_REQ` 中的 `request_id` (`r0`) 转换为内部 `unified_id`，未命中任何分支时返回 `0x000`：

| `request_id` (Hex) | `unified_id` (Hex) | `request_id` (Hex) | `unified_id` (Hex) | `request_id` (Hex) | `unified_id` (Hex) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `0x00000000` | `0x001` | `0x00010004` | `0x00e` | `0x10000007` | `0x108` |
| `0x00000001` | `0x002` | `0x00010005` | `0x00f` | `0x10000008` | `0x109` |
| `0x00000002` | `0x003` | `0x00010006` | `0x010` | **`0x10000009`** | **`0x10b`** *(交叉)* |
| `0x00000003` | `0x004` | `0x00010007` | `0x011` | **`0x1000000a`** | **`0x10a`** *(交叉)* |
| `0x00000004` | `0x005` | `0x10000000` | `0x101` | `0x1000000b` | `0x112` |
| `0x00000005` | `0x006` | `0x10000001` | `0x102` | `0x10010000` | `0x10c` |
| `0x00000006` | `0x007` | `0x10000002` | `0x103` | `0x10010001` | `0x10d` |
| `0x00000007` | `0x008` | `0x10000003` | `0x104` | `0x10010002` | `0x10e` |
| `0x00000008` | `0x009` | `0x10000004` | `0x105` | `0x10020000` | `0x10f` |
| `0x00010000` | `0x00a` | `0x10000005` | `0x106` | `0x10020001` | `0x110` |
| `0x00010001` | `0x00b` | `0x10000006` | `0x107` | `0x10020002` | `0x111` |
| `0x00010002` | `0x00c` | — | — | `0x10030000` | `0x113` |
| `0x00010003` | `0x00d` | — | — | **其他所有值** | **`0x000`** |

---

### 2.2 `jobServerSetInfo(ST_INTERNAL_MSG*)` (`0x0001d0b9`, 1,572 B) 完整分支与校验条件

入口读取 `type = *(uint32_t*)(msg + 0x1c)`，计算 `r8 = type - 1` 后执行无符号范围校验：

```assembly
0x0001d0ca: ldr.w  r8, [r0, #0x1c]    ; type = msg->type
0x0001d0d8: add.w  r8, r8, #-1        ; r8 = type - 1
0x0001d0e2: cmp.w  r8, #6             ; 仅允许 type ∈ [1, 7]
0x0001d0e6: bhi.w  #0x1d6c6           ; 超界直接返回错误码 4 (INVALID_PARAM)
0x0001d0ea: tbh    [pc, r8, lsl #1]   ; 7 项半字跳转表 @ 0x0001d0ee
```

全部 7 个 `type` 分支、入参偏移、校验规则与失败返回码如下：

| `type` | TBH 跳转目标 | 入参字段偏移与类型 | 合法取值/前置条件 | 失败分支与返回码 | 实际执行动作 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`1`** | `0x0001d222` | `[msg + 0x20]` (`uint32_t`) | `val <= 3`（`0..3`） | `val > 3` → 返回 `4`；Backup 写失败 → 返回 `0x10` | 写 Backup `0x01a00000` (1 B)，更新 `g_DICamAdvData[4]` bits `3..1`，调 `SeSetAdv(tag=1)` |
| **`2`** | `0x0001d2d0` | `[msg + 0x24]` (`uint8_t`) | Backup `0x01a00001` / `0x01a00008` 可读写 | 任一 Backup 读写 `<= 0` → 返回 `0x10` | 写 `0x01a00001`、读 `0x01a00008`，更新 `g_DICamAdvData[0]` bit 7/bit 4，调 `SeSetAdv(tag=1)` |
| **`3`** | `0x0001d39e` | `[msg + 0x28]` (`uint32_t`) | `val == 1`（关配对）或 `val == 2`（开配对） | `val ∉ {1, 2}` → 返回 `4` | 清/置 `m_funcFlagAdvData[0]` bit 6 (`0x40`)，调 `SetPairingEnable(false/true)`，调 `SeSetAdv(tag=2)` |
| **`4`** | `0x0001d456` | `[msg + 0x2c]` (`uint32_t`) | 发送方 `[msg+0x04] == 0x00a1034c` 直接返回 `0`；否则 `val ∈ {1, 2}` 且 `DILocationService` 已激活 | `val ∉ {1, 2}` → 返回 `4`；DILS 未激活或 profile 表未找到 → 返回 `2` | 清/置 `m_funcFlagAdvData[0]` bit 4 (`0x10`)，调 `SeSetAdv(tag=2)` 与 `DILocationService::SeSetInfo` |
| **`5`** | `0x0001d0fc` | `[msg + 0x30]` (`uint32_t`) | `val == 1` 或 `val == 2` | `val ∉ {1, 2}` → 返回 `4`；DILS 激活但 profile 表未找到 → 返回 `2` | 写静态状态字 `0x00045228`，更新 `SeSetAdv(tag=2)`，若 DILS 激活则同步 `DILocationService::SeSetInfo` |
| **`6`** | `0x0001d60c` | `[msg + 0x34]` (`uint32_t`) | 转发至 `pvtSetRemoconStatus(msg + 0x10)`（其 `req+0x24` 即 `msg+0x34`） | 见 2.3 节（`0x10` / **`0x11`** / `2` / `4`） | 控制蓝牙遥控器状态（`REMOCON_START/STOP`） |
| **`7`** | `0x0001d622` | `[msg + 0x38]` (`uint32_t`) | `val ∈ {1, 2, 3}`（`val - 1 <= 2`） | `val ∉ {1, 2, 3}` → 返回 `4`；`SeSetTransMode` 失败 → 返回 `0x10` | 更新 `m_transMode` (`0x00042b34`)，若 DICam 服务已激活则调用 `DICameraDeviceControlService::SeSetTransMode` |

---

### 2.3 两类真机日志 `NG` 根因定位与静态表 Dump

#### 1) `set_server_info_type_support_info NG` 根因

1. **`jobServerSetInfo` 枚举越界直拒（主因）**：四代 `jobServerSetInfo` 仅支持 `type = 1..7`。五代 `appFw.so`（`sequence_bluetooth_set_support_info`）通过 `set_server_info` 下发五代新增的 `support_info` 类型号（`type >= 8`），在 **`0x0001d0e2: cmp.w r8, #6; bhi.w 0x1d6c6`** 直接越界失败并返回 `4`（`INVALID_PARAM`）。
2. **`jobDICamServerRemoteSettingSupportInfo` (`0x000163e5`, 112 B) 与 `SeRemoteSettingSupportInfo` (`0x0002ddd1`, 176 B) 的严格约束**：
   - `jobDICamServerRemoteSettingSupportInfo` 首先调用 `pvtGetActiveServiceInstance(1, 1, 1)`：**若 DICam 服务已启动则直接返回 `2`**；其次检查 `*(uint32_t*)(msg + 0x1c) == 1`，非 `1` 直接返回 `4`；仅当 `== 1` 时拷贝 `msg + 0x1c` 起的 16 字节至 `m_remoteSettingSupportInfo` (`0x000526e8`)。
   - `DICameraDeviceControlService::SeRemoteSettingSupportInfo` 要求对象状态 `[this] == 1`（否则返回 `4`）、入参首字段 `== 1`（否则返回 `2`）、且 `m_DICamAttibuteNum <= 0x14`（否则返回 `6`）。
3. **`DICameraDeviceControlService::m_serverSupportIDTable` (`0x00047ea0`, 24 B) 原始 Dump**：
   - 原始字节：`00 00 00 3e 00 00 00 6a 00 00 00 4c 00 00 00 7f 00 00 00 33 ff ff ff ff`
   - 小端 `uint32_t[6]`：**`0x3e000000`、`0x6a000000`、`0x4c000000`、`0x7f000000`、`0x33000000`、`0xffffffff`（终止符）**。
   - 四代服务端仅内置上述 5 个支持 ID，不包含五代 Creators' App 扩展的支持项。

#### 2) `set_server_info(REMOCON_START/STOP) NG` 根因

`jobServerSetInfo` `type = 6` 调用 `InfraBluetoothLowEnergy::pvtSetRemoconStatus(ST_MSG_REQ*)` (`0x0001cf19`, 416 B)，其内部有 **4 道直接返回错误的门禁**：

1. **Backup 读取校验（`0x1cf34..0x1cf6a`）**：读取 Backup ID `0x01a00007`（1 B），失败直接返回 `0x10`；若读出字节 `bit 0 == 1`，会强制将 `*(uint32_t*)(req + 0x24)` 覆盖为 `2`（强制开启遥控）。
2. **DIRC 服务未启动门禁（`0x1cf7a..0x1cf94`，开机期最常见失败点）**：调用 `pvtGetActiveServiceInstance(4, 1, 5)` 查询 `DIRemoteControlService` 实例；**在开机初始化阶段蓝牙遥控服务尚未启动（返回 `NULL`），直接打 warning (`0x2ccf`) 并返回错误码 `0x11`！**
3. **Profile 表查找失败（`0x1cfa0..0x1cfd2`）**：遍历 `m_activeProfileInfo`（21 项 × `0x1b0` B）寻找 `profile_id == 4`；未找到返回 `2`。
4. **枚举值校验（`0x1cfa6..0x1d01a`）**：要求 `*(uint32_t*)(req + 0x24)`（即 `msg + 0x34`）严格等于 `1`（STOP：清 `m_funcFlagAdvData[0]` bit 2）或 `2`（START：置 bit 2），其他值报错（`0x2cf2`）并返回 `4`。随后经 `pvtSetRemoconAdv()` 刷新广播并调用 `DIRemoteControlService::SeSetInfo`。

---

### 2.4 `libInfraBluetoothLowEnergy.so` 加载方式核实

对 `nflasha15_unpacked/lib/` 静态核查确认：
- `libOnDemandLoader.so` 存在于 `nflasha15_unpacked/lib/libOnDemandLoader.so`；
- `libIMDB.so`（文件偏移 `0x5d12`）包含连续注册表项：
  ```text
  libInfraBluetoothLowEnergy.so\0InfraBluetoothLowEnergy_init\0InfraBluetoothLowEnergy_exit
  ```
- **结论**：`libInfraBluetoothLowEnergy.so` 与 `libInfraRemote.so` / `libInfraMtpServer.so` 相同，登记在 `libIMDB.so` 中并由 **`libOnDemandLoader.so` 按需 `dlopen` 加载**。因此 `appFwBoot_real.so` 可直接复用现有 `libOnDemandLoader.so GOT[0x00011560]`（`dlopen`）拦截器，在 `libInfraBluetoothLowEnergy.so` 加载瞬间自动完成 GOT Hook 注入。

---

## 三、可落地 GOT Hook 方案摘要（`appFwBoot_real.so`）

| 项目 | 精确参数与实现要点 |
| :--- | :--- |
| **懒加载捕获点** | 复用 `libOnDemandLoader.so` `GOT[0x00011560]`（`dlopen`），当返回句柄对应 `"libInfraBluetoothLowEnergy.so"` 时触发挂钩（并保留已加载库 `dl_iterate_phdr` 补装） |
| **主 Hook 目标 `.so`** | `libInfraBluetoothLowEnergy.so`（`PT_GNU_RELRO=False`、无 `DT_SYMBOLIC`、无 `DT_BIND_NOW`，`.got` 直接可写） |
| **主 Hook GOT 偏移** | **`0x00042394`**（`.rel.plt` `R_ARM_JUMP_SLOT`） |
| **主 Hook 函数签名** | `int (*orig)(void* this_ptr, unsigned char* data, unsigned char len, bool isScanRsp)`<br>（`_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb`） |
| **修改字节偏移与逻辑** | 仅当 `isScanRsp == false && data != NULL && len >= 8 && data[0]==0x2d && data[1]==0x01 && data[2]==0x03 && data[3]==0x00` 时：<br>1. 将 `data[0..len-1]` 拷贝到栈上局部数组 `uint8_t buf[31]`（`len <= 22`）；<br>2. 改写 `mModelCode`：**`buf[6] = 'U' (0x55)`、`buf[7] = '0' (0x30)`**；<br>3. 从 `i = 8` 起按 Sony TLV 遍历（`hdr = buf[i]; tag = hdr & 0x0f; tlen = hdr >> 4`）：命中 `tag == 2 && tlen >= 1`（常规位于 `buf[11]`）时置位 **`buf[i + 1] \|= 0xC0`**（`PairingSupported 0x80 \| PairingEnabled 0x40`）；若遍历至 `hdr == 0` 仍无 `tag == 2` 且 `i + 3 <= len`，原地写入 `buf[i]=0x22, buf[i+1]=0xC0, buf[i+2]=0x00`；<br>4. 调用 `orig(this_ptr, buf, len, false)` |
| **配对握手配套（可选）** | `libInfraBluetoothLowEnergy.so` `GOT[0x00042238]`（`SetPairingEnable(void* this_ptr, bool enable)`）：若实测广播可见但手机发起配对被拒，可在配对窗口内同步确保 `m_isPairingEnable` (`0x00054d00`) 置 `1` |
| **回退与安全保护** | 1. **热开关**：在 `/ASTRA/astra.ini` 增加独立开关（如 `ble_spoof_u0=1`），为 `0` 时 Hook 直接透传 `orig(this_ptr, data, len, isScanRsp)`；<br>2. **零状态污染**：仅改写栈上副本 `buf`，绝不修改 `this + 0x08` 原始缓冲区，亦不改动 `libbackup.so`（`0x013e0012`/`0x013e0013`）；<br>3. **Scan Response 透传**：`isScanRsp == true` 时原样透传，不影响设备蓝牙名称广播 |
