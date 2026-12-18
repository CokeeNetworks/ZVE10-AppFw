# ZVE10-Astra 真机实测 Bug 链 Batch 1 静态源码与二进制调研报告

> **分析范围**：`H:\索尼zve10逆向\ZVE10-Astra-Public` 仓库源码（只读）、已有调研文档（`docs/research/`、`docs/creators-app-notes.md`）、五代 ZV-1M2 `appFw.so`（来自 `H:\索尼zve10逆向\appfw.zip`）及四代 ZV-E10 FW 2.03 固件库（`firmware/gen4_fw203/.../libInfraBluetoothLowEnergy.so`、`libInfraBluetoothCore.so`）。
>
> **地址约定**：`appFw.so` 为 32-bit ARM Thumb-2 ELF，`PT_LOAD[1]`（`.text`/`.rodata`）范围为 `VA 0x00000000..0x0343eab0`（`vaddr - offset = +0x0`）；`PT_LOAD[2]`（`.data`/`.bss`）起始 `VA 0x03447000`、`file_off 0x0343f000`（`vaddr - offset = +0x8000`）。本文所有 `appFw.so` 偏移均统一标明为 **VA 偏移**。任何本轮静态分析未精确定位的符号或偏移均明确标注为 **“未定位，待补充”**，不做臆测。

---

## 任务 1：ISO 最高仅 12800（应支持 ZV-E10 原生 32000 / 扩展 51200）

### 1. 根因结论（已确认 vs 待真机日志确认）

- **已确认（排除源码钳位误判）**：
  1. `src/g4host_bridge_ipc.h:217-240` 的 `g5_normalize_nid_2040_gain_inplace()` 将 `NID 0x2040` 的 `buf[8]`（`gain_idx`）钳位在 `[0x07, 0x2f]`，**并不是导致 ISO 最高仅 12800 的原因**。经反汇编 `appFw.so` 中 `infra_wrapper_imaging::detail::iso_sensitivity_convert_to_iso_speed`（VA `0x02b3f2dc`）的 `tbb` 查表确认：**`0x2f` 实际对应 ISO 409600**，而 **ISO 12800 对应 `0x20`**、**ISO 32000 对应 `0x24`**、**ISO 51200 对应 `0x26`**。
  2. `appFw.so` 底层枚举与数值转换表（如 `iso_sensitivity_convert_to_iso_speed`、`iso_range_limit_convert_to_uint32` @ VA `0x01c7900c`、两张 `160..51200` u32 表 @ VA `0x02ebb960` / `0x02ef7bb0`）均已原生支持到 ISO 51200 甚至 409600；限制 ISO 选项停在 12800 的根因位于 **UI/Model 层的 ISO 范围上限 PRM（`PRM_normal_iso_range_max` / `PRM_iso_auto_range_max`）或四代上报给五代的 ISO 范围能力/扩展标志**。
  3. 另一处高疑点在 `src/g4host_bridge_ipc.h:232-238`：`g5_normalize_nid_2040_gain_inplace()` 强行将 `NID 0x2040` 的 `buf[9]`（`mode_flag`）清零。若四代相机在进入扩展 ISO（如 40000 / 51200）或 ISO Auto 上限时通过 `buf[9]` 传递扩展/状态标志，清零会导致五代将其当成普通/异常状态处理。
- **待真机日志确认**：
  1. ZV-E10 四代底层发送给五代的 `NID 0x2040`（以及可能承载 ISO 上下限的 `NID`）在 12800 / 32000 / 51200 时的真实 `buf[8]` 与 `buf[9]` 字节值。
  2. 五代 `appFw.so` 中 `PRM_normal_iso_range_max`（名称表索引 `0x1ca`）与 `PRM_iso_auto_range_max`（名称表索引 `0x481`）在真机运行时的当前返回值及对应 getter 函数（其精确 setter/getter VA 在本次静态扫描中 **未定位，待补充**）。

### 2. 精确源码位置 / `appFw.so` VA 偏移与关键指令证据

#### 2.1 仓库源码
- `src/g4host_bridge_ipc.h:217-240`：`g5_normalize_nid_2040_gain_inplace()`，在 `src/appFwBoot_g4host.c:1863-1871` 的 `NID 0x2040` 接收路径调用：
  - 将 `buf[8]` 钳位到 `[0x07, 0x2f]`；
  - 将 `buf[9]`（`mode_flag`）清零。

#### 2.2 `appFw.so` `gain_idx` 完整映射证据
- 函数：`infra_wrapper_imaging::detail::iso_sensitivity_convert_to_iso_speed`
- 位置：**VA `0x02b3f2dc`**，`cmp r0, #0x29` 后执行 `tbb [pc, r0]`（**VA `0x02b3f2e8`**），将五代内部 `setting_iso_sensitivity_t` 枚举（`0x00..0x29` 共 42 档）映射为 CamUserIf `gain_idx`：

| `setting_iso_sensitivity_t` 枚举 | ISO 标称值 | `gain_idx`（`NID 0x2040 buf[8]`） | 反汇编指令证据（VA） |
|---:|---:|---:|---|
| `0x00` | ISO AUTO | `0x00` | `0x02b3f2dc` 分支 |
| `0x01` | ISO 40 | `0x07` | `tbb` case 1 |
| `0x02..0x05` | ISO 50 / 64 / 80 / 100 | `0x08..0x0b` | `tbb` case 2..5 |
| **`0x1a` (26)** | **ISO 12800** | **`0x20`** | `0x02b3f376: movs r0, #0x20` |
| **`0x1b` (27)** | **ISO 16000** | **`0x21`** | `0x02b3f37a: movs r0, #0x21` |
| **`0x1c` (28)** | **ISO 20000** | **`0x22`** | `0x02b3f37e: movs r0, #0x22` |
| **`0x1d` (29)** | **ISO 25600** | **`0x23`** | `0x02b3f382: movs r0, #0x23` |
| **`0x1e` (30)** | **ISO 32000** | **`0x24`** | `0x02b3f386: movs r0, #0x24` |
| **`0x1f` (31)** | **ISO 40000** | **`0x25`** | `0x02b3f38a: movs r0, #0x25` |
| **`0x20` (32)** | **ISO 51200** | **`0x26`** | `0x02b3f38e: movs r0, #0x26` |
| `0x21..0x29` | ISO 64000..409600 | `0x27..0x2f` | `0x02b3f3b2: movs r0, #0x2f` |

#### 2.3 ISO 范围转换函数、数组与 PRM 字符串证据
- `iso_range_limit_convert_to_uint32`：**VA `0x01c7900c`**（`subs r0, #1; cmp r0, #0x28; bhi.w #0x1c79194; tbh [pc, r0, lsl #1]`），完整支持 41 个数值档位（从 `0x40`=64 起向上覆盖至 409600）。
- 只读 u32 ISO 数值表：**VA `0x02ebb960`** 与 **VA `0x02ef7bb0`**，均为 26 项 `[160, 200, ..., 12800, 16000, 20000, 25600, 32000, 40000, 51200]`。
- ISO 上限相关 PRM 名称与 `.data` 名称表（基址 `0x034b9a3c`）指针：
  - `PRM_normal_iso_range_max`：字符串 VA `0x02fe2c6a`，`.data` 引用 VA `0x034ba164`（名称表索引 `0x1ca`）
  - `PRM_normal_iso_range_min`：字符串 VA `0x02fe2c83`
  - `PRM_iso_auto_range_max`：字符串 VA `0x02fea381`，`.data` 引用 VA `0x034bac40`（名称表索引 `0x481`）
  - `PRM_expand_iso_range_min`：字符串 VA `0x02febbe6`，`.data` 引用 VA `0x034baf00`（名称表索引 `0x531`）
- **未定位，待补充**：
  - `PRM_normal_iso_range_max` / `PRM_iso_auto_range_max` 对应的运行时 PRM 函数表槽位及 getter VA（注：经核实 `0x037b7dcc` 函数指针表与 `0x034b9a3c` 名称表**不是同一套索引空间**，且 `0x0054e0b4..0x0054e73c` 共 60 个 `feature_manager` 机型表均只含 `0..10` 的小枚举值，不含 `12800` 或 `0x1a`）。

### 3. 可直接落地的最小修改方案

1. **无需放宽 `0x2f` 钳位**：`g5_normalize_nid_2040_gain_inplace()` 的上限 `0x2f`（ISO 409600）已经覆盖 ZV-E10 的 `0x24`（32000）和 `0x26`（51200），无需修改 `[0x07, 0x2f]` 区间。
2. **先保留/条件化 `buf[9]`（`mode_flag`）**：在确认真机 `NID 0x2040` 的 `buf[9]` 取值前，将 `src/g4host_bridge_ipc.h:232-238` 的无条件清零改为仅在非法值（非 `0`/`1`）时归零，避免吞掉扩展 ISO 标志。
3. **放宽五代 UI ISO 上限 PRM（需先通过探针或动态符号拿到 getter VA）**：参照 `src/g4host_bridge_optics.h:83-86` 对 `PRM[0x0bd]` / `PRM[0x235]` 的 Hook 模式，在定位 `PRM_normal_iso_range_max` 与 `PRM_iso_auto_range_max` 的 getter（或下发给 UI 的 ISO max 回调）后，将返回值从枚举 `0x1a`（ISO 12800）放宽为 `0x1e`（ISO 32000，原生上限）或 `0x20`（ISO 51200，含扩展）。
- **风险点**：若仅放宽 UI 选项但四代相机当前处于视频/特定拍摄模式不支持 51200，底层 `CamUserIf` 可能拒收或回退到 32000，因此建议先以原生上限 `0x1e`（32000）验证，再放开 `0x20`（51200）。

### 4. 最小真机 `boot.log` 探针项

- 在 `src/appFwBoot_g4host.c:1863`（`NID 0x2040` 入口）打印原始前 16 字节 hex：`nid2040 raw: buf[0..15]`，分别在 ISO 100 / 12800 及用外部（或四代原生）切到 32000 时各抓 1 条。
- 在 `appFw` PRM 读接口（或进入 ISO 菜单瞬间）打印 `PRM_normal_iso_range_max`（`0x1ca`）与 `PRM_iso_auto_range_max`（`0x481`）对应的查询 ID 与返回值。

---

## 任务 2：热靴闪光灯无法使用

### 1. 根因结论（已确认 vs 待真机日志确认）

- **已确认**：
  1. **IPC 命令面基本对齐，仅 1 项五代未填**：对照 `H:\索尼zve10逆向\cam4074_gen4_vs_gen5_table.md`，四代与五代在 `CamUserIf` 批量参数表（`PID 0x4074`）中与闪光灯直接相关的核心命令 **`0x4021`（`SET_STROBE_MODE`）、`0x4024`（`SET_STROBE_EV_SHIFT`）、`0x402c`（`SET_STROBE_CHARGE_ENABLE`）、`0x402d`（`SET_STROBE_POPUP`）、`0x402e`（`SET_HOTSHOE_STROBE`）、`0x407c`（`SET_STROBE_CONTROL_MODE`）、`0x4089`（`CheckSetEMntExtStrobe`）、`0x40a5`（`SET_MANUAL_STROBE_LEVEL`）、`0x40df`（`CheckSetGainUpLongFlashMode`）全部长度和偏移对齐**；仅 **`0x4030`（`SET_CA_EXT_STROBE`，`+0x150`，10B）在五代未填、原位全 0 保留**。且 `src/g4host_bridge_ipc.h` 与 `src/g4host_bridge_optics.h` 未主动拦截上述闪光灯 PID/NID。
  2. **真正阻塞层在五代 `appFw.so` 的机型能力表（`feature_manager`）+ 菜单可见性位 + 配件识别（`acsr_id`）**：
     - ZV-1M2 的 `model_index`（存放在 `VA 0x037e39ec`）在 `0x0054e0b4..0x0054e73c` 共 60 个 `feature_manager` 11 机型能力表中，多数可换镜头/热靴专属能力位为 `0`（例如已证实的 `PRM[0x235]` `FM_lens_mount` @ VA `0x0054e204`，查表 `VA 0x02ceb2dc`，仅 `model_index=3, 6` 为 `1`，其余为 `0`；同区段存在大量完全同构的 `[0,0,0,1,0,0,1,0,0,0,0]` 能力函数，如 `0x0054e140`、`0x0054e274`、`0x0054e290`、`0x0054e2ac`、`0x0054e648`）。
     - 闪光灯菜单项（`No365_ShootingSettingL2_flash_mode`、`No63_numeric_flash_compensation` 等）受控于 `MenuRoot` 的 BSS 可见性字节（类似 `src/g4host_bridge_menu.h:66-70` 已解锁的静音/快门菜单 `0x074359d8..0x07435a98`），当前尚未解锁闪光灯相关菜单项。
- **待真机日志确认**：
  1. 插上 MI 热靴闪光灯后，四代相机发往五代的 `acsr_id[48]` 及闪光灯状态 `NID`（如 `ext_flash_mnt_status` 对应的通知）是否正常到达 `appFw.so`，以及 `src/g4host_bridge_optics.h` 对 `acsr_id[48]` 的过滤是否误伤了 MI 热靴字节。
  2. 在 60 个 `feature_manager` getter 中，哪几个具体函数被 `PRM_ext_flash_mnt_status` / `PRM_setting_flash_mode` / `set_strobe_mode_i`（VA `0x02b3d3f6`）调用（逐一交叉引用映射 **未定位，待补充**）。

### 2. 精确源码位置 / `appFw.so` VA 偏移与关键指令证据

#### 2.1 仓库源码与 IPC 对照表
- `src/g4host_bridge_optics.h:83-86`：已有 PRM 白名单 Hook 框架，当前仅挂钩：
  - `PRM[0x0bd]` `still_shutter_type` @ VA `0x00b5ded4`（原始指令 `80b5 0020 00af 80bd` = `push {r7,lr}; movs r0,#0; add r7,sp,#0; pop {r7,pc}`）
  - `PRM[0x235]` `FM_lens_mount` @ VA `0x0054e204`（读 `model_index @ VA 0x037e39ec`，查 11 项表 `VA 0x02ceb2dc`）
- `src/g4host_bridge_menu.h:66-70`：菜单可见性 BSS 字节解锁表，已解锁 `0x0107`（`0x074359d8`）、`0x010d`（`0x07435a48`）、`0x010f`（`0x07435a68`）、`0x0110`（`0x07435a78`）、`0x0114`（`0x07435a98`），**尚未包含任何闪光灯菜单项**。
- `H:\索尼zve10逆向\cam4074_gen4_vs_gen5_table.md` 闪光灯 PID 对照：
  - `0x4021`（`+0x0e8`, 10B, 对齐）：`SET_STROBE_MODE`
  - `0x4024`（`+0x0f2`, 10B, 对齐）：`SET_STROBE_EV_SHIFT`
  - `0x402c`（`+0x135`, 9B, 对齐）：`SET_STROBE_CHARGE_ENABLE`
  - `0x402d`（`+0x13e`, 9B, 对齐）：`SET_STROBE_POPUP`
  - `0x402e`（`+0x147`, 9B, 对齐）：`SET_HOTSHOE_STROBE`
  - `0x4030`（`+0x150`, 10B, **五代未填，全 0 保留**）：`SET_CA_EXT_STROBE`
  - `0x407c`（`+0x2e9`, 9B, 对齐）：`SET_STROBE_CONTROL_MODE`
  - `0x4089`（`+0x316`, 9B, 对齐）：`CheckSetEMntExtStrobe`
  - `0x40a5`（`+0x37c`, 9B, 对齐）：`SET_MANUAL_STROBE_LEVEL`
  - `0x40df`（`+0x489`, 9B, 对齐）：`CheckSetGainUpLongFlashMode`

#### 2.2 `appFw.so` 闪光灯函数、PRM 与菜单描述符 VA 证据
- 底层发包函数：
  - `set_strobe_mode_i`：**VA `0x02b3d3f6`**
  - `set_e_mnt_ext_strobe_i`：**VA `0x02b499a8` 附近**
- 闪光灯 PRM 名称与 `.data` 名称表（`0x034b9a3c`）引用：
  - `PRM_ext_flash_mnt_status`：VA `0x02fdef68`（`.data` `0x034b9be4`，索引 `0x6a`）
  - `PRM_external_flash_mode_status`：VA `0x02fdef81`（`.data` `0x034b9be8`，索引 `0x6b`）
  - `PRM_external_flash_fel_function`：VA `0x02fdefa0`
  - `PRM_external_flash_flash_control`：VA `0x02fdefc0`
  - `PRM_setting_flash_mode`：VA `0x02fe2e51`（`.data` `0x034ba1a4`，索引 `0x1da`）
  - `PRM_setting_flash_compensation`：VA `0x02fe3fcb`（`.data` `0x034ba370`，索引 `0x24d`）
  - `PRM_flash_work_on_s2`：VA `0x02feb866`
- 菜单描述符结构（已验证 `.data` 指针）：
  - `No365_ShootingSettingL2_flash_mode`（VA `0x02e713dc`）：被 `.data` **VA `0x03acab34`** 与 **VA `0x03ad83ec`** 引用，其 `-0x08` 处 BSS 句柄指针为 `0x06661148`（ID `0x23a7`）。
  - `No63_numeric_flash_compensation`（VA `0x02e707dd`）：被 `.data` **VA `0x03a10b54`** 与 **VA `0x03a478e4`** 引用，其 `-0x08` 处 BSS 句柄指针为 `0x0666125c`。
- `feature_manager` 11 机型能力表区段（`VA 0x0054e0b4..0x0054e73c`，共 60 个 `0x1c` 字节定长函数，全部读 `VA 0x037e39ec`）：
  - 与 `FM_lens_mount`（`0x0054e204`，`tbl=0x02ceb2dc`，`[0,0,0,1,0,0,1,0,0,0,0]`）具有相同 E-mount 机型掩码（`idx=3, 6` 为 `1`）的候选函数包括：**`0x0054e140`**、**`0x0054e274`**、**`0x0054e290`**、**`0x0054e2ac`**、**`0x0054e648`**（以及 `idx=3,4,5,6` 为 `1` 的 `0x0054e124`、`0x0054e178`）。
- **未定位，待补充**：
  - 闪光灯菜单项（`flash_mode` / `flash_compensation` / `external_flash`）对应的 `0x07435xxx` 可见性 BSS 地址（`0x034637a8` / `0x03469e10` 指向 `0x074359d8` / `0x07435a48`，尚需反查其按 `menu_item_id` 的索引映射）。
  - 上述 60 个 `feature_manager` 函数中对应热靴/外接闪光灯开关的确切函数 VA。

### 3. 可直接落地的最小修改方案

1. **第一阶段（解锁热靴能力位与菜单可见性）**：
   - 在 `src/g4host_bridge_optics.h` 中，对照 `PRM[0x235]`（`0x0054e204`）的方法，先通过一次交叉引用/真机探针确认热靴与闪光灯对应的 `feature_manager` getter（上述 `0x0054e140` / `0x0054e274` / `0x0054e290` / `0x0054e2ac` / `0x0054e648` 候选集）及 `PRM_ext_flash_mnt_status` / `PRM_setting_flash_mode` 门控函数，将其返回值按白名单改为启用。
   - 在 `src/g4host_bridge_menu.h` 的可见性解锁数组中追加 `flash_mode`、`flash_compensation` 对应的 `0x07435xxx` BSS 字节写 `1`。
2. **第二阶段（确认 IPC 透传与 `0x4030` 兼容）**：
   - 验证插上 MI 闪光灯时，五代是否下发 `0x4021`（`SET_STROBE_MODE`）、`0x402e`（`SET_HOTSHOE_STROBE`）与 `0x4089`（`CheckSetEMntExtStrobe`）且不被桥接层丢弃；
   - 若四代热靴强依赖 `0x4030`（`SET_CA_EXT_STROBE`，五代为全 0 槽位），则在 `g4host_bridge_ipc.h` 补齐 `0x4030` 转发或由 `0x4089` 触发同步下发。
- **风险点**：切忌直接篡改全局 `model_index @ 0x037e39ec`（如改成 `3` 或 `6`），因为该变量同时驱动全部 60 个 `feature_manager` 能力表，会连带破坏屏幕、按键、EVF、卡槽与散热等非 ZV-E10 硬件配置；必须坚持 `g4host_bridge_optics.h` 的**单函数白名单 Hook** 策略。

### 4. 最小真机 `boot.log` 探针项

- 插拔 MI 热靴闪光灯时，在 `src/g4host_bridge_optics.h` 打印 `acsr_id[0..47]` 变化前后 hex。
- 在 `CamUserIf` 发送/接收桥接处针对 `PID 0x4021 / 0x4024 / 0x402e / 0x4030 / 0x4089` 打印发送日志，并在开机后打印 `PRM_ext_flash_mnt_status`（`0x6a`）与 `PRM_setting_flash_mode`（`0x1da`）的返回值。

---

## 任务 3：快门速度调整 UI 最高只显示到 1 秒（`1"`），但实际可继续调更慢

### 1. 根因结论（已确认 vs 待真机日志确认）

- **已确认**：
  1. **底层通知解析 `convert_shut_speed_notify`（VA `0x02b40e60..0x02b40eea`）未将快门数值截断在 `1"`**：该函数从 `NID 0x2014` 解析 32 位分子/分母数值写入 `[r1, #0x1c]`，并检查 `r3 == 0xffff`（Bulb 标志）写入 `[r1, #0x20]`，随后校验 `[r0, #0x23]`（仅允许 `0` 或 `1`，否则触发断言；`src/appFwBoot_g4host.c:1879-1887` 已对 `NID 0x2014` 的 `msg_rw[35]` 做清零以防崩溃）。这与实测“继续转波轮时底层快门确实能调得更慢”完全吻合。
  2. **ZV-1M2 电子快门 1" UI/PRM 限制仍未完全解除**：`src/g4host_bridge_optics.h:83` 虽然已 Hook `PRM[0x0bd]`（`still_shutter_type` @ VA `0x00b5ded4`，原始硬编码 `movs r0, #0` 仅电子快门），但五代 UI 仍存在独立的快门范围/Bulb 状态 PRM（`PRM_shutter_speed_bulb_state` 索引 `0x1e9`、`PRM_set_bulb_enable_state` 索引 `0x532`）以及快门文本格式化层（`view_mp_shutter_speed` @ VA `0x0076e6dc`、`translator_string_content_info_shutter_speed::translate` @ 字符串 VA `0x02efed69`）。ZV-1M2 原生机型（1 英寸机，无机械帘幕快门 / 特定模式下最慢 1"）在格式化或查表显示快门时会将超出其定义上限的值钳死在 `1"`。
- **待真机日志确认**：
  1. 当波轮调到 `1"`、`1.3"`、`2"`、`10"`、`30"`、`BULB` 时，四代发出的 `NID 0x2014` 原始分子/分母字节（`msg[0x1c..0x1f]` 及 `msg[0x20..0x23]`）的精确编码（确认是 `13/10`、`20/10`、`300/10` 还是倒数/APEX 编码）。
  2. `translator_string_content_info_shutter_speed::translate` 内部将 `> 1s` 截断为 `1"` 的精确分支指令 VA（本轮静态扫描因 `appFw.so` 无内部符号表且未完成该处全 `.text` PIC 反向引用，**未定位，待补充**）。

### 2. 精确源码位置 / `appFw.so` VA 偏移与关键指令证据

#### 2.1 仓库源码
- `src/appFwBoot_g4host.c:1879-1887`：对 `NID 0x2014`（快门速度通知）将 `msg_rw[35]`（即偏移 `+0x23`）强制置 `0`。
- `src/g4host_bridge_optics.h:83-84`：Hook `PRM[0x0bd]`（`still_shutter_type`，VA `0x00b5ded4`）。
- `src/g4host_bridge_menu.h:66-70`：解锁快门类型菜单项 `0x010d`（`0x07435a48`）、电子前帘 `0x010f`（`0x07435a68`）。

#### 2.2 `appFw.so` 关键函数与字符串 VA 证据
- `infra_wrapper_imaging::detail::convert_shut_speed_notify`：**VA `0x02b40e60..0x02b40eea`**
  ```text
  02b40e60: ldrb r4, [r0, #0x1e]
  02b40e62: orr.w r2, r2, r4, lsl #16
  02b40e66: ldrb r4, [r0, #0x1f]
  02b40e68: orr.w r2, r2, r4, lsl #24
  02b40e6c: str r2, [r1, #0x1c]       ; 写入快门值
  02b40e6e: movw r2, #0xffff
  02b40e72: cmp r3, r2                ; 判断是否为 0xffff (BULB)
  02b40e74: bne #0x2b40e7a
  02b40e76: movs r3, #1
  02b40e7c: str r3, [r1, #0x20]       ; 写入 bulb 标志
  02b40e7e: ldrb.w r3, [r0, #0x23]    ; 校验 flag23 ∈ {0, 1}
  02b40e82: cbz r3, #0x2b40e88
  02b40e84: cmp r3, #1
  02b40e86: bne #0x2b40e8e            ; 否则触发断言日志
  02b40e88: str r3, [r1, #0xc]
  ```
- 快门显示与 Bulb 相关符号/表：
  - `view_mp_shutter_speed`：RTTI 字符串 VA `0x02d31970`（`.data` `0x03542b9c`），虚表 RTTI 槽位 VA `0x03542ab4`，虚函数 `vt[0]` = **VA `0x0076e6dc`**、`vt[1]` = **VA `0x0076e710`**（构造/刷新调用 `0x0076f446`、`0x00776338`、`0x0076f58c`）。
  - `translator_string_content_info_shutter_speed::translate`：字符串 VA `0x02efed69`（函数体精确入口 **未定位，待补充**）。
  - `PRM_shutter_speed_bulb_state`：字符串 VA `0x02fe2fee`（`.data` `0x034ba1e0`，名称表索引 `0x1e9`）。
  - `PRM_set_bulb_enable_state`：字符串 VA `0x02febbff`（`.data` `0x034baf04`，名称表索引 `0x532`）。
  - 字符串 `"1\""` 命中 VA：`0x02f395a4` 等；`"BULB"` 命中 VA：`0x02d02be6`、`0x02d07f4c`、`0x030b7fdc`、`0x030baabb`。

### 3. 可直接落地的最小修改方案

1. **核实 `NID 0x2014` 编码与 `msg_rw[35]`**：保持 `convert_shut_speed_notify` 对 `msg[0x23]` 的合法性保护，同时检查四代在 `> 1"` 档位时是否改变了 `NID 0x2014` 中的其他标志字节（例如 `msg[0x18..0x1b]` 或 `msg[0x20..0x22]`），确认没有被桥接层改写或截断。
2. **补齐 Bulb / 慢门 PRM 白名单**：在 `src/g4host_bridge_optics.h` 中，除已 Hook 的 `PRM[0x0bd]`（`still_shutter_type`）外，进一步定位并解锁 `PRM_set_bulb_enable_state`（索引 `0x532`）与 `PRM_shutter_speed_bulb_state`（索引 `0x1e9`），并检查 `still_shutter_type` 的返回值是否被 UI 侧按机械快门（`!= 0`）识别（ZV-1M2 电子快门下最慢档位常与机械快门不同）。
3. **解除 UI 格式化上限**：待通过 `0x02efed69` PIC xref 精确定位 `translator_string_content_info_shutter_speed::translate`（或快门表长度检查函数）后，放宽其对 `> 1"`（如 `den == 10 && num > 10` 或索引上限）的钳位分支。
- **风险点**：若直接修改字符串表索引上限而未同步核对底层字符串资源数组长度，超过表长会导致 UI 文本越界读取或崩溃；必须先确认 `appFw.so` 资源表中是否已有 `1.3"`..`30"` 文本（从 `BULB` 字符串存在来看，大概率共享五代多机型资源表，仅被逻辑上限截断）。

### 4. 最小真机 `boot.log` 探针项

- 在 `src/appFwBoot_g4host.c:1879`（`NID 0x2014` 入口）打印 `nid2014 raw[0..39]`，在 M 档下依次旋转波轮经过 `1/2"` -> `0.8"` -> `1"` -> 再拧 3 格（实际应为 `1.3"` / `1.6"` / `2"`），观察 `raw[0x18..0x23]` 变化。
- 打印 `PRM[0x0bd]` 当前生效返回值，确认机械快门模式是否已生效。

---

## 任务 4：物理波轮与切换拍摄模式档位交互异常（合并两项输入问题）

### 1. 根因结论（已确认 vs 待真机日志确认）

#### 现象 A：不先触摸点击屏幕上对应参数框，无法直接用物理波轮调快门（Tv）/ 光圈（Av）
- **已确认（3 处源码层断链 + 1 处五代硬件能力差异）**：
  1. **事件订阅与兜底转发遗漏绝大多数 ZV-E10 拨轮原始码**：`src/g4host_target_real.h:681-711, 761-784` 中的 `g5_hook_appfw_in_set_keylist()` 与 `g5_real_diag_input_cb()` **仅检查并兜底转发了 `0x10000000`（`KURU_LEFT`）**，完全遗漏了 `0x10000001`（`KURU_RIGHT`）、`0x10000003/4`（`WHEEL_LEFT/RIGHT`）、`0x10000011`、`0x10000016`、`0x10000017` 以及 `0x02d2..0x02e9`！由于 ZV-1M2 硬件**没有顶部后拨盘（双拨轮）**，五代 `appFw.so` 调用 `InfraInput::SetEventKeyList` 时可能根本不订阅 ZV-E10 第二拨轮的原始码，导致底层 `libOb5` 直接丢弃事件。
  2. **多处键码映射表自相矛盾并折叠为单拨轮（WHEEL1）**：
     - `src/g4host_bridge_input.h:229-236`（`g4input_process_key_event()`）将 `0x20`、`0x10000016`、`0x10000011`、`0x7023` **全部折叠**为 `0x21`/`0x22`（`WHEEL_R`/`WHEEL_L` -> `0x02050000`/`0x02050001` = **WHEEL1**）。
     - `src/appFwBoot_g4host.c:3466-3469`（`g_key_bridge_map[]`）也将 `KURU_LEFT/RIGHT`（`0x10000000/1`）和 `WHEEL_LEFT/RIGHT`（`0x10000003/4`）**全部映射**到 `0x02050001`/`0x02050000`（**WHEEL1**）。
     - 虽然 `src/appFwBoot_g4host.c:3875-3916` 的 `g5_hook_translate_3_evs()` 试图将两组键码拆分为 **WHEEL1（`0x02050000/1`）** 与 **WHEEL2（`0x02050002/3`）**，但只要事件走了 `g_key_bridge_map` 或 `g4input_process_key_event` 就会被重新压扁成 WHEEL1；反之若走了 `translate_3_evs` 却没被 `SetEventKeyList` 订阅，则根本送不到 `translate_3_evs`。
  3. **ZV-1M2 单转轮机型策略导致主屏默认不绑定双拨轮调参**：在 `appFw.so` 中，主拍摄屏拨轮控制器 `master_input_eventgp_wheel_screen_screengp_Shoot_controller`（`execute_shutter_speed` @ VA `0x011299a4`、`execute_shutter_speed_during_m` @ VA `0x01129ffe`、`execute_apreture_during_m` 字符串 VA `0x02dbdd50`）区分 `dial_type_t` 且依赖 `PRM_iris_dial_available`（VA `0x02fe6fb8`）及机型拨轮配置。ZV-1M2 默认只有背面控制转轮（`WHEEL1`）用于焦点/曝光或点选框后微调，没有独立 Tv/Av 双拨轮；因此点选屏幕参数框（进入焦点微调态）时 `WHEEL1` 能调，不点选框时主屏不响应或只响应未送达的 `WHEEL2`/`WHEEL3`。

#### 现象 B：在“切换拍摄模式档位”界面时，转轮与触屏均无法切换
- **已确认**：
  1. `appFw.so` 存在专门的拍摄模式选择控制器 `scr_dummy_select_exposure_mode_controller`（RTTI VA `0x02ef6758`，虚表 VA `0x0376ad5c`，核心虚函数 `0x01b97abc`、`0x01b98018`、`0x01b96ed0`、`0x01b97a3a`），其命名 `scr_dummy_select_exposure_mode` 及内部状态检查（`0x01b96ed8: cmp r3, #0xbb`，检查 `0xce`/`0xd0` 等模式状态）表明：**ZV-1M2 原厂依靠顶部物理模式切换键/特定屏号流程，其 `scr_dummy_select_exposure_mode_controller` 的事件表仅明确暴露了 `process_EVENT_INPUT_TACT_ENTER_ON`（字符串 VA `0x02ef66f5`）等有限输入回调**。
  2. 结合现象 A 的拨轮原始码未订阅/折叠问题，当进入模式选择界面时，若该界面监听的是方向键（UP/DOWN/LEFT/RIGHT）或未被订阅的 `WHEEL2`，则物理拨轮无反应；而触屏无反应高度怀疑与该屏在 `appFw.so` 中被 `global_inhibit` / 触摸路由拦截或 `scr_dummy_select_exposure_mode` 本身未注册触屏项点击回调有关。
- **待真机日志确认**：
  1. 旋转 ZV-E10 **顶部后拨盘** 与 **背面控制转轮** 时，`libOb5` 实际吐出的精确四代原始键码（`raw_key`）及方向值。
  2. 打开“拍摄模式选择界面”时的真实五代 `screen_id`、当前活跃控制器名称、以及在该界面拧拨轮和点击屏幕时 `g5_real_diag_input_cb` / `g5_hook_translate_3_evs` / 触摸回调是否收到事件以及被哪一层拦截。

### 2. 精确源码位置 / `appFw.so` VA 偏移与关键指令证据

#### 2.1 当前 ZV-E10 双物理拨轮四代 -> 五代键码映射总表（源码实核）

| 源码位置 | 覆盖的四代原始码 | 当前映射到的五代事件码 | 存在问题 |
|---|---|---|---|
| `src/g4host_bridge_input.h:229-236` (`g4input_process_key_event`) | `0x20`、`0x10000016`、`0x10000011`、`0x7023` | 全部折叠为 `0x21`/`0x22` -> `0x02050000`/`0x02050001` (WHEEL1) | 顶部拨盘与背面转轮被合并，无法区分 Tv/Av |
| `src/appFwBoot_g4host.c:3466-3469` (`g_key_bridge_map[]`) | `0x10000000/1` (`KURU_LEFT/RIGHT`), `0x10000003/4` (`WHEEL_LEFT/RIGHT`) | 全部映射到 `0x02050001`/`0x02050000` (WHEEL1) | 与 `g5_hook_translate_3_evs` 语义冲突 |
| `src/appFwBoot_g4host.c:3875-3916` (`g5_hook_translate_3_evs` @ `0x0054bb78`, veneer `0x01910410`) | `0x10000000/1`, `0x02d2`, `0x02e1`, `0x10000011`, `0x02e9`, `0x10000017` -> WHEEL1；`0x02d3/4`, `0x10000003/4`, `0x02e7`, `0x10000016` -> WHEEL2 | `0x02050000/1` (WHEEL1) 与 `0x02050002/3` (WHEEL2) | 拆分方向正确，但前置订阅层漏放行 |
| `src/g4host_target_real.h:681-711, 761-784` (`g5_hook_appfw_in_set_keylist` / `g5_real_diag_input_cb`) | 仅检查 `0x10000000` (`KURU_LEFT`)、`0x01c0` (`MODE_BTN`)、`0x0021`、`0x001f` | 仅对 `0x10000000` 做未订阅兜底转发 | **`0x10000001`、`0x10000003/4`、`0x10000011/16/17`、`0x02d2..0x02e9` 未检查、未订阅、未转发** |

#### 2.2 `appFw.so` 拨轮与模式选择控制器 VA 证据
- `InfraInput::SetEventKeyList` 外部导入：`.dynsym` `_ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi`（精确调用点 `SetEventKeyList` 原始静态列表 VA 在本轮扫描中 **未定位，待补充**）。
- 主拍摄屏拨轮控制器 `master_input_eventgp_wheel_screen_screengp_Shoot_controller`：
  - 虚表 RTTI 槽位：**VA `0x0368d22c`**（虚函数 `vt[0]=0x01147a98`、`vt[1]=0x01147abc`、`vt[8]=0x011456a4`、`vt[12]=0x01147428`）。
  - `execute_shutter_speed`：**VA `0x011299a4`**（调用 `0x011287c6` 读模式状态 `r6`，`0` 走步进 `0x01c7e69c`/`0x01d18808`，`1` 走 `0x0112951a`）。
  - `execute_shutter_speed_during_m`：**VA `0x01129ffe`**（同构结构，带 `dial_type_t` 参数，对应字符串 `VA 0x02dbcea7`）。
  - `PRM_iris_dial_available`：字符串 VA `0x02fe6fb8`（精确 getter VA **未定位，待补充**）。
  - `.rodata` 拨轮事件表（如 `VA 0x0316d074..0x0317df24` 等 84 处）均成对注册 `0x02050000/1`（WHEEL1）与 `0x02050002/3`（WHEEL2）。
- 拍摄模式选择控制器 `scr_dummy_select_exposure_mode_controller`：
  - RTTI 字符串 VA `0x02ef6758`，源文件字符串 `cons/scr_dummy_select_exposure_mode_controller.cpp`（VA `0x02ef6784`）。
  - 虚表 RTTI 槽位：**VA `0x0376ad5c`**（`vt[0]=0x01b97abc` 构造/初始化、`vt[1]=0x01b98018`、`vt[2]=0x01b96ed0` 事件处理，`0x01b96ed8` 校验 `r3 == 0xbb`）。
  - 明确字符串：`open_screen`（VA `0x02ef667a`）、`process_EVENT_INPUT_TACT_ENTER_ON`（VA `0x02ef66f5`）。

### 3. 可直接落地的最小修改方案

1. **补全 `SetEventKeyList` 强制订阅与兜底转发（必做）**：
   - 在 `src/g4host_target_real.h:681-711` 的 `g5_hook_appfw_in_set_keylist()` 中，将 ZV-E10 双拨轮可能用到的全部四代原始码（`0x10000000/1`、`0x10000003/4`、`0x10000011`、`0x10000016/17`、`0x02d2/3/4`、`0x02e1/7/9`）统一补入订阅列表；
   - 在 `g5_real_diag_input_cb()`（`src/g4host_target_real.h:761-784`）中同步放开上述键码的兜底转发，避免事件在 `libOb5` 层被静默吞掉。
2. **统一三处映射表为双拨轮语义**：
   - 保持 `g5_hook_translate_3_evs()`（`src/appFwBoot_g4host.c:3875-3916`）中 **WHEEL1（`0x02050000/1`）** 与 **WHEEL2（`0x02050002/3`）** 的清晰分离，并将 `g_key_bridge_map[]`（`src/appFwBoot_g4host.c:3466-3469`）中 `WHEEL_LEFT/RIGHT`（`0x10000003/4`）从 `0x02050001/0` 改为 `0x02050003/2`（WHEEL2），同时去除 `g4host_bridge_input.h:229-236` 中把 `0x10000016` 强行折叠到 WHEEL1 的逻辑。
3. **解锁主屏双拨轮能力位 & 修复模式选择屏输入**：
   - 在定位 `PRM_iris_dial_available`（VA `0x02fe6fb8`）及 `feature_manager` 拨轮数量 getter 后，通过白名单启用双拨轮，使 M/S/A 档主屏无需点选参数框即可直接用顶部拨盘/背面转轮调 Tv/Av。
   - 针对拍摄模式选择屏，先抓实机 `screen_id` 与触屏/拨轮原始日志；若确认该屏仅响应方向键而不响应 `WHEEL2`，可在输入桥接层针对该 `screen_id` 将拨轮事件临时映射为 `UP/DOWN`（或 `LEFT/RIGHT`），同时排查 `g5_hook_global_inhibit_filter` 是否误拦截了该屏的触屏事件。
- **风险点**：若把 `SetEventKeyList` 中未知的 `0x02xx` 码盲目全部加入，可能与某些内部虚拟键码冲突；建议先按探针抓出 ZV-E10 实机两个波轮的精确 4 个原始码（左/右 × 2）后再精确加入白名单。

### 4. 最小真机 `boot.log` 探针项

- 在 `g5_real_diag_input_cb()` 入口打印所有原始按键/拨轮事件的 `key_code` 与 `state`：分别测试（1）主屏拧顶部后拨盘左右、（2）主屏拧背面转轮左右、（3）按下顶部 Mode 键进入模式切换屏后的 `screen_id`、拧双拨轮、点击屏幕模式图标时的触摸 `(x, y)` 坐标与返回状态。

---

## 任务 5：Creators' App 仍然无法扫描到相机

### 1. 根因结论（已确认 vs 待真机日志确认）

- **已确认（静态反汇编 + 代码审计发现 4 处高危缺陷）**：
  1. **`GOT[0x00042394]` 偏移本身正确，且内部调用确实走 PLT（排除了“库内直跳绕过 GOT”的猜测）**：
     - 实测四代 `libInfraBluetoothLowEnergy.so`：`PT_LOAD[0]` `0x0..0x39d5c`，`PT_LOAD[1]` `vaddr=0x42000`、`off=0x3a000`。
     - `.rel.plt` 确认 `GOT[0x00042394]` 确实为 `_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb`。
     - 反汇编 `SeSetAdv`（`0x00022a40`，调用点 `0x00022b54: blx #0x12714`）与 `SeStartAdv`（`0x00024798`，调用点 `0x00024804: blx #0x12714`）确认二者均经 PLT `0x12714` 调用；解码 ARM PLT `0x12714`（`add ip, pc, #0; add ip, ip, #0x2f000; ldr pc, [ip, #0xc78]!`）：`0x12714 + 8 + 0x2f000 + 0xc78 = 0x42394`，**100% 命中 `GOT[0x00042394]`**。
  2. **缺陷 A — `SetPairingEnable(this_ptr, true)` 仅写全局标志，不重发广播，且 Hook 未原地回写 `this+8`**：
     - 反汇编 `SetPairingEnable`（`0x0002627c..0x0002628a`）证实其签名确为 `(void *this, bool enable)`（`r1` 写入全局单字节标志 `strb r1, [r3]`），但**它只改内存标志，不会触发重新广播**。
     - `src/g4host_bridge_usb.h:856-918` 的 `g4usb_hook_ble_set_adv_data()` 仅将改写后的 `"U0"` 与 `Tag 2 |= 0xC0` 拷贝到局部栈缓冲区 `spoofed[32]` 传给原函数，**没有原地修改 `this+8`（`SeSetAdv` 的持久化广播缓冲区）**；若后续有路径绕过或重读 `this+8` / `g_DICamAdvData`（BSS `0x000484e0`）/ `m_funcFlagAdvData`（BSS `0x000526f9`），改写会丢失。
  3. **缺陷 B — `SeSetAdv` 第 5 参数门控 + 上游 `jobServerSetInfo` / `pvtSetRemoconStatus` 失败导致 `SeStartAdv` 可能根本未成功启播**：
     - 反汇编 `SeSetAdv`（`0x00022b48: ldr r3, [r7, #4]; cbz r3, #0x22b74`）显示：仅当第 5 参数 `bSetConfig != 0` 时才会调用 `pvtCoreDmSetConfigAdvData`。
     - 结合 `docs/research/ble-adv-and-server-info-disasm.md` 既有结论：四代 `jobServerSetInfo` 只接受 `type 1..7`，会以错误码 `4` 拒绝五代下发的 `type >= 8`，且 `pvtSetRemoconStatus` 曾返回 `0x11`；如果 BLE 状态机在 `SeStartAdv` 前就因初始化/参数报错中止，或者 `pvtCoreDmSetConfigAdvData` 内部调用 `libInfraBluetoothCore.so`（`0x00022860: blx #0x12708` -> `BSA_DmSetConfig`）返回非 0，则**即使 Hook 装上了也根本没有 BLE 射频广播发出**。
  4. **缺陷 C — Hook 安装时机 / 进程边界风险**：
     - `src/g4host_bridge_usb.h:1056-1134` 依赖 `libOnDemandLoader.so GOT[0x00011560]`（`dlopen`）+ `init_bridge_usb` + 3 处心跳点扫描 `/proc/self/maps` 来安装 `GOT[0x00042394]` Hook。若 `libInfraBluetoothLowEnergy.so` 在 Hook 安装前就已经执行过开机 `SeStartAdv`，或者其实际工作在独立蓝牙守护进程（而非 `appFw` 自身进程），则 `g4usb_hook_ble_set_adv_data` 根本不会被触发。
  5. **缺陷 D — Creators' App 3.4.1 广播包与 Scan Response 过滤条件核对**：
     - 对照 `docs/creators-app-notes.md:55-60`，`ScanDeviceListController.isReadyToBond()` 要求：`Manufacturer ID == 0x012D`、协议头 `0x0003`、`PairingSupported (0x80) && PairingEnabled (0x40)`、`mModelCode == "U0" || "U1"`。
     - 除上述 `0x012D` 字段外，Creators' App 扫描与展示还依赖：（1）BLE 广播标志含 `LE General Discoverable`（`0x02`）且处于可连接广播态；（2）Scan Response 中包含非空本地蓝牙名（Local Name）；（3）**未验证点**：`pvtCoreDmSetConfigAdvData(this, data, len, is_scan_rsp)` 中 `data[0..21]` 的前导字节布局（`data[0..1]` 是 `0x0003` 还是 `0x2D 0x01`、`data[6..7]` 是否确为 `mModelCode`、`Tag 2` 的长度与偏移是否严格对齐 `g4usb_hook_ble_set_adv_data` 的 TLV 解析）需通过真机原始 hex 一次性实证。
- **待真机日志确认**：
  1. `g4usb_try_install_ble_adv_spoof_hook()` 是否成功找到 `libInfraBluetoothLowEnergy.so` 并写入 `GOT[0x00042394]`。
  2. `g4usb_hook_ble_set_adv_data()` 是否实际被调用、调用次数、`len`、`arg3`、原始 `data[0..len-1]` 完整 hex、改写后 `spoofed[0..len-1]` 完整 hex，以及原函数 `orig_fn(...)` 的返回值。
  3. 手机端用 nRF Connect 等通用 BLE 扫描工具是否能看到该相机的 `0x012D` 广播包（用于一刀切区分“**完全没发出广播**” vs “**发出了广播但字段未过 Creators' App 过滤**”）。

### 2. 精确源码位置 / 固件库 VA 偏移与关键指令证据

#### 2.1 仓库源码与文档
- `src/g4host_bridge_usb.h:856-918`：`g4usb_hook_ble_set_adv_data()`，改写 `spoofed[6..7] = 'U', '0'`、TLV Tag 2 首字节 `|= 0xC0`，若 `orig_tag2 & 0x40 == 0` 则调用 `SetPairingEnable(this_ptr, true)`。
- `src/g4host_bridge_usb.h:1056-1134, 2042-2044`、`src/g4host_target_real.h:1057`：通过 `libOnDemandLoader.so GOT[0x00011560]`（`dlopen`）与心跳点调用 `g4usb_try_install_ble_adv_spoof_hook()` 安装 `GOT[0x00042394]`。
- `docs/creators-app-notes.md:55-60`：Creators' App 3.4.1 `ScanDeviceListController.isReadyToBond()` 过滤条件。
- `docs/research/ble-adv-and-server-info-disasm.md`：四代 `jobServerSetInfo` 拒绝 `type >= 8`（返回 `4`）与 `pvtSetRemoconStatus` 返回 `0x11` 的既有逆向记录。

#### 2.2 四代 `libInfraBluetoothLowEnergy.so` & `libInfraBluetoothCore.so` 关键偏移与指令证据
- **`libInfraBluetoothLowEnergy.so`**（`PT_LOAD[0] 0x0..0x39d5c`，`PT_LOAD[1] vaddr=0x42000 off=0x3a000`）：
  - `GOT[0x00042394]`（`.rel.plt`）：`_ZN29InfraBluetoothLowEnergyCommon25pvtCoreDmSetConfigAdvDataEPhhb`（实体 VA `0x000226b4`, sz `0x346`）
  - `GOT[0x00042238]`（`.rel.plt`）：`_ZN29InfraBluetoothLowEnergyCommon16SetPairingEnableEb`（实体 VA `0x0002627c`, sz `0x18`）
  - `GOT[0x00042354]`（`.rel.plt`）：`_ZN29InfraBluetoothLowEnergyCommon8SeSetAdvEhPhhb`（实体 VA `0x00022a40`, sz `0x14c`）
  - `GOT[0x0004281c]`（`.rel.plt`）：`_ZN29InfraBluetoothLowEnergyCommon10SeStartAdvEPFvNS_17ST_MSG_ASYNC_COMPEE`（实体 VA `0x00024798`, sz `0x2d8`）
  - PLT `0x00012714` 解码（验证命中 `GOT[0x00042394]`）：
    ```text
    00012714: add ip, pc, #0, #12
    00012718: add ip, ip, #0x2f000
    0001271c: ldr pc, [ip, #0xc78]!   ; 0x12714 + 8 + 0x2f000 + 0xc78 = 0x42394
    ```
  - `SeSetAdv`（`0x00022b48..0x00022b58`）调用 `pvtCoreDmSetConfigAdvData`：
    ```text
    00022b48: ldr r3, [r7, #4]        ; 5th arg: bSetConfig
    00022b4a: cbz r3, #0x22b74        ; 为 0 则跳过下发！
    00022b4c: mov r0, r5              ; this
    00022b4e: mov r1, fp              ; this + 8 (data[0..21])
    00022b50: movs r2, #0x16          ; len = 22
    00022b52: movs r3, #0             ; arg3 = 0
    00022b54: blx #0x12714            ; -> GOT[0x00042394]
    ```
  - `SetPairingEnable`（`0x0002627c..0x0002628a`）：
    ```text
    0002627c: ldr r3, [pc, #0xc]
    0002627e: ldr r2, [pc, #0x10]
    00026280: add r3, pc
    00026282: push {r7, lr}
    00026286: ldr r3, [r3, r2]
    00026288: strb r1, [r3]           ; 仅写入全局 bool，不触发广播刷新
    0002628a: pop {r7, pc}
    ```
  - `pvtCoreDmSetConfigAdvData`（`0x000226b4..0x00022920`）：构造 BSA 配置掩码（`0x8000` / `0x8004` / `0x1800`）并通过 `0x00022860: blx #0x12708` 下发至蓝牙核心层。
- **`libInfraBluetoothCore.so`**（`PT_LOAD[0] 0x0..0x2839c`，`PT_LOAD[1] vaddr=0x3039c off=0x2839c`）：
  - `GOT[0x00030898]`：`BSA_DmSetConfig`（实体 VA `0x00016bfd`, sz `0xb0`）；
  - `GOT[0x00030544]`：`BSA_DmSetConfigInit`（实体 VA `0x00016b45`, sz `0xb8`）。

### 3. 可直接落地的最小修改方案

1. **优先止血验证（不改架构，先加完整日志并修复原地回写）**：
   - 在 `src/g4host_bridge_usb.h` 的 `g4usb_hook_ble_set_adv_data()` 中，除修改 `spoofed[]` 外，同步对入参 `data`（当非只读时，即 `this+8`）原地写入 `"U0"` 与 `Tag 2 |= 0xC0`，避免后续重发读回旧值；
   - 若实机探针证实 `g4usb_hook_ble_set_adv_data()` **从未被调用**，则进一步同时 Hook `libInfraBluetoothCore.so GOT[0x00030898]`（`BSA_DmSetConfig`）或排查蓝牙服务是否运行在独立进程 / 被 `jobServerSetInfo`（`type >= 8` 返回 `4`）提前中止；
   - 若实机探针证实 `orig_fn` 返回 `0` 且 nRF Connect 能扫到包，则按实机抓到的原始 `data[0..21]` hex 逐字节校准 `data[6..7]`、`Tag 1`（设备类型）、`Tag 2`（功能位）与 Scan Response 本地蓝牙名。
- **风险点**：直接 Hook `BSA_DmSetConfig` 会拦截所有蓝牙 DM 配置调用（含 Classic BT 与 BLE Scan Response），必须严格按 `BSA_DM_CONFIG_BLE_ADV_DATA_MASK` 过滤，切勿误改非 `0x012D` 结构体字段。

### 4. 最小真机 `boot.log` 探针项

1. `g4usb_try_install_ble_adv_spoof_hook()`：打印安装结果（`installed` / `not_in_maps` / `already_installed`）与 `libInfraBluetoothLowEnergy.so` 加载基址。
2. `g4usb_hook_ble_set_adv_data()` 入口与出口：打印 `hit_cnt`、`len`、`arg3`、原始 `data[0..len-1]` 完整 hex、改写后 `spoofed[0..len-1]` 完整 hex、以及 `orig_fn(...)` 返回值 `ret`。
3. （可选辅助）在 `libInfraBluetoothCore.so GOT[0x00030898]`（`BSA_DmSetConfig`）加只读观察探针，打印 `config_mask` 与返回值，并与手机端 nRF Connect 实测抓到的原始 `0x012D` 广播包对比。
