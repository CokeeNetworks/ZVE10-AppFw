# ZVE10-Astra Batch 3 静态只读调研报告：四代/五代 `NID 0x2014` 快门结构对照与闪光灯菜单精确地址

> **调研范围与约束**：纯只读静态分析，未修改 `src/`、`tests/`、`tools/` 下任何文件，未执行任何 `git` 命令。  
> **地址约定**：
> - 五代 ZV-1M2 `appFw.so`（来自 `H:\索尼zve10逆向\appfw.zip`）：统一使用 **VA 偏移**（`.text/.rodata` `vaddr - off = 0`；`.data/.bss` `vaddr - off = +0x8000`）。
> - 四代 ZV-E10 FW 2.03 `libObj.so`（`firmware/gen4_fw203/firmware.tar_unpacked/0700_part_image/dev/nflasha15_unpacked/lib/libObj.so`）：`PT_LOAD[0]` `vaddr=0x00000000, off=0x00000000, filesz=0x0135ddd4`（`vaddr - off = 0`）；`PT_LOAD[1]` `vaddr=0x01365dd4, off=0x0135ddd4, filesz=0x000f3554`（`vaddr - off = +0x8000`）。
> - 未精确定位的项严格标明“未定位”，不作臆测。

---

## 一、任务 1：四代 `libObj.so` `NID 0x2014` 逐字节结构 vs 五代 `0x02b40e08` 对照

### 1.1 核心结论

**四代与五代的 `NID 0x2014`（`NID_SHUT_SPEED`）线缆协议结构体逐字段偏移、位宽与总长度（36 字节 / `0x24`）完全一致，不存在慢门（> 1 秒）结构错位。**

- 四代慢门（> 1 秒）时的 `cur_num / cur_den`、`min_num / min_den`、`max_num / max_den` 与五代 `convert_shut_speed_notify`（VA `0x02b40e08`）读取的偏移完全重合。
- 实测中“快门 UI 最高只显示到 `1"` 但底层仍可继续调慢”**并非** `NID 0x2014` 报文偏移错位所致，问题完全位于五代 `appFw.so` 的 UI/Model 显示或上限裁剪层。

### 1.2 四代 `libObj.so` 解析函数定位

- `pvt_ActionObjectShutSpeedEvt` 字符串位于 VA `0x00f6e4e1`，在包装函数 `0x004b363c`（`0x004b3648` PIC 引用，由 `0x004da432` 调用）中被引用，负责派发内部事件 `0x3100`/`0x8531` 至 `0x004637cc`。
- `NID 0x2014` 原始 IPC 报文解析函数位于 **`libObj.so` VA `0x00b0ad60`**（虚表/函数指针表引用位于 `0x013dd0e8`，存放 Thumb 地址 `0x00b0ad61`）。
- 该函数校验事件头 `+0x00 == 0x06`（`TYPE_PARAM_NOTIFY`）与 `+0x02 == 0x2014`（`NID_SHUT_SPEED`），随后逐字节解包并写入对应的 `PARAMID`（表基址可交叉核对至 `0x013712e0..0x0137468c`）。

### 1.3 逐字节结构对照表（以事件头为 `+0x00`，总长 `0x24` = 36 字节）

| 偏移 | 位宽 / 字节序 | 四代 `libObj.so @ 0x00b0ad60` 行为与目标 `PARAMID` | 五代 `appFw.so @ 0x02b40e08` 行为 | 是否一致 |
| :--- | :--- | :--- | :--- | :--- |
| `+0x00` | `u8` | 检查 `== 0x06`（`TYPE_PARAM_NOTIFY`），否则打印错误日志 `0x0112fba8` / `0x01138064` 返回 `4` | 由外层分发按 `NID 0x2014` 路由进入 | 一致 |
| `+0x01` | `u8` | 未读（保留/对齐） | 未读 | 一致 |
| `+0x02` | `u16 LE` | 拼接 `[+0x02] \| ([+0x03] << 8)`，检查 `== 0x2014`（`NID_SHUT_SPEED`） | 同上（路由键） | 一致 |
| `+0x04..+0x07` | `4 bytes` | 未读（事件头剩余字段） | 未读 | 一致 |
| **`+0x08`** | **`u16 LE`** | 写入 `PARAMID 0x951c`（`@0x013712e0` `PARAMID_SHUT_SPEED_NUMER`） | 写入输出结构体 `[r1+0x04]`（`cur_num`）；若 `== 0xffff` 置 BULB 标志 `[r1+0x20] = 1`，否则 `0` | **完全一致** |
| `+0x0a..+0x0b` | `2 bytes` | 未读（对齐填充） | 未读 | 一致 |
| **`+0x0c`** | **`u32 LE`** | 写入 `PARAMID 0x951d`（`@0x013712e4` `PARAMID_SHUT_SPEED_DENOM`） | 写入 `[r1+0x08]`（`cur_den`） | **完全一致** |
| **`+0x10`** | **`u16 LE`** | 写入 `PARAMID 0x95b8`（`@0x01371550` `PARAMID_SHUT_SPEED_MIN_NUMER`） | 写入 `[r1+0x10]`（`min_num`） | **完全一致** |
| `+0x12..+0x13` | `2 bytes` | 未读（对齐填充） | 未读 | 一致 |
| **`+0x14`** | **`u32 LE`** | 写入 `PARAMID 0x95b9`（`@0x01371554` `PARAMID_SHUT_SPEED_MIN_DENOM`） | 写入 `[r1+0x14]`（`min_den`） | **完全一致** |
| **`+0x18`** | **`u16 LE`** | 写入 `PARAMID 0x95ba`（`@0x01371558` `PARAMID_SHUT_SPEED_MAX_NUMER`） | 写入 `[r1+0x18]`（`max_num`） | **完全一致** |
| `+0x1a..+0x1b` | `2 bytes` | 未读（对齐填充） | 未读 | 一致 |
| **`+0x1c`** | **`u32 LE`** | 写入 `PARAMID 0x95bb`（`@0x0137155c` `PARAMID_SHUT_SPEED_MAX_DENOM`） | 写入 `[r1+0x1c]`（`max_den`） | **完全一致** |
| `+0x20` | `u8` | `uc_ShutSpeedDataValid`：`0 -> 1`、`1 -> 0` 写入 `PARAMID 0x95bc`（`@0x01371560` `PARAMID_SHUT_DATA_VALID`），其余值报错误日志 `0x01137fa9` 并置返回值 `r6 = 4` | 五代忽略 `+0x20` | 无错位（五代不读） |
| `+0x21..+0x22` | `u16 LE` | 写入 `PARAMID 0x9871`（`@0x01372034` `PARAMID_SHUT_SPEED_DEGREE`） | 五代忽略 `+0x21..+0x22` | 无错位（五代不读） |
| **`+0x23`** | **`u8`** | `uc_ShutSpeedType`：`0 -> 0x1002`、`1 -> 0x1003` 写入 `PARAMID 0xa207`（`@0x0137468c` `PARAMID_SHUT_SPEED_TYPE`），其余值报错误日志 `0x01138009` 返回 `4` | 检查 `0` 或 `1`（否则触发 `infra_wrapper_imaging.cpp:0x41f` 断言），写入 `[r1+0x0c]`（`flag23`） | **完全一致** |
| **总长度** | **`0x24` (36 B)** | 最高读到 `[r4, #0x23]` | 最高读到 `[r0, #0x23]` | **完全一致** |

### 1.4 关键反汇编证据（`libObj.so @ 0x00b0ad60..0x00b0af7c`）

```asm
; 校验头 +0x00 == 0x06, +0x02 == 0x2014
00b0ad6a: ldrb     r3, [r0, #0x0]
00b0ad6c: cmp      r3, #0x6
00b0ad6e: bne.w    #0x00b0af62
00b0ad72: ldrb     r2, [r0, #0x3]
00b0ad74: ldrb     r3, [r0, #0x2]
00b0ad76: orr.w    r2, r3, r2, lsl #8
00b0ad7a: movw     r3, #0x2014
00b0ad7e: cmp      r2, r3
00b0ad80: bne.w    #0x00b0af62

; +0x08 u16 -> PARAMID 0x951c (PARAMID_SHUT_SPEED_NUMER)
00b0ad84: ldrb     r1, [r0, #0x9]
00b0ad86: ldrb     r3, [r0, #0x8]
00b0ad8c: orr.w    r1, r3, r1, lsl #8
00b0ad96: movw     r1, #0x951c

; +0x0c u32 -> PARAMID 0x951d (PARAMID_SHUT_SPEED_DENOM)
00b0adaa: ldrb     r2, [r4, #0xd]
00b0adac: ldrb     r3, [r4, #0xc]
00b0adb2: ldrb     r1, [r4, #0xf]
00b0adb8: ldrb     r2, [r4, #0xe]
00b0adc8: movw     r1, #0x951d

; +0x10 u16 -> PARAMID 0x95b8 (MIN_NUMER), +0x14 u32 -> 0x95b9 (MIN_DENOM)
00b0addc: ldrb     r1, [r4, #0x11]  ; +0x10..+0x11 -> movw r1, #0x95b8
00b0ae02: ldrb     r2, [r4, #0x15]  ; +0x14..+0x17 -> movw r1, #0x95b9

; +0x18 u16 -> PARAMID 0x95ba (MAX_NUMER), +0x1c u32 -> 0x95bb (MAX_DENOM)
00b0ae34: ldrb     r1, [r4, #0x19]  ; +0x18..+0x19 -> movw r1, #0x95ba
00b0ae5a: ldrb     r2, [r4, #0x1d]  ; +0x1c..+0x1f -> movw r1, #0x95bb

; +0x21..+0x22 u16 -> PARAMID 0x9871 (DEGREE)
00b0ae8c: ldrb.w   r1, [r4, #0x22]
00b0ae90: ldrb.w   r3, [r4, #0x21]
00b0aea2: movw     r1, #0x9871

; +0x20 u8 -> PARAMID 0x95bc (VALID), +0x23 u8 -> PARAMID 0xa207 (TYPE)
00b0aeb6: ldrb.w   r1, [r4, #0x20]  ; 0->1, 1->0 -> movw r1, #0x95bc
00b0af0e: ldrb.w   r1, [r4, #0x23]  ; 0->0x1002, 1->0x1003 -> movw r1, #0xa207
```

---

## 二、任务 2：五代闪光灯菜单精确 `mid`、`vis_bss` 与 `feature_manager` 门控核查

### 2.1 关键结构突破与 Batch 2 候选区间勘误

1. **菜单描述符直接字段与 C++ 序列名映射表**：
   - 在 `appFw.so` 的菜单描述符（`0x03860000..0x03980000`，特征 `+0x4c == 0x011fb769` 且 `+0x70 == 0x00002715`）中：
     - `+0x00`：UXC 文本 ID；
     - `+0x38`：选项数量 `cnt`；
     - **`+0x44`**：菜单项 ID（`mid`）；
     - **`+0x48`**：设值序列 ID（`id58`，无设值序列时常为 `0x2715`）；
     - `+0x54` / `+0x58`：读值 / 设值回调（`cb58` 内部以 `MOVW r0/r1, #id58` 调用 `0x02ce6ae4` → `0x02c2b39c`）；
     - `+0x68`：可见性回调，内部调用 `0x01f38xxx..0x01f39xxx` thunk 返回 BSS 结构体基址 `struct`，`struct + 8` 即菜单可见性字节 `vis_bss`。
   - 反汇编 `0x02c2b39c` 确认 **`id58 -> C++ 序列名` 全局表位于 VA `0x03c05f18`**，步长 `0x190`，索引为 `id58 - 0x1be1`，条目 `+0x08` 指向 ASCII 序列名字符串。

2. **Batch 2 推测区间 `mid=0x04c6..0x04d4` 证伪**：
   - 经 `0x03c05f18` 全量反查，Batch 2 中怀疑的 `0x04c7`（33 选项）、`0x04c9`（5 选项）、`0x04ca/0x04cb`（4 选项）、`0x04d1/0x04d2/0x04d3`（3/6/3 选项）**均非闪光灯菜单**，而是音频与防抖菜单：
     - `0x04c7` (`cnt=33`) = `set_auto_slow_shutter_seq`
     - `0x04c9` (`cnt=5`) = `set_wind_noise_reduct_seq`
     - `0x04ca` (`cnt=4`) = `set_microphone_directivity`
     - `0x04cb` (`cnt=4`) = `external_mic_audio_format_seq`
     - `0x04d1` (`cnt=3`) = `set_still_steadyshot_seq`
     - `0x04d2` (`cnt=6`) = `set_steadyshot_movie_seq`
     - `0x04d3` (`cnt=3`) = `set_steadyshot_adjustment_seq`
     - `0x04d4` (`cnt=48`) = `set_steadyshot_focal_length_seq`
   - **真正的闪光灯核心菜单簇位于 `mid=0x051d..0x0529`**（另有两项闪光显示联动项位于 `0x04e9`/`0x04eb`）。

### 2.2 5 个目标闪光灯菜单项精确地址表

| 菜单项 | 状态 | `mid` (`+0x44`) | `desc VA` | UXC ID (`+0x00`) | 选项数 (`+0x38`) | `id58` (`+0x48`) & 序列名 (`0x03c05f18`) | `cb54` / `cb58` | `th68` thunk VA | `struct` 基址 | **可见性 BSS (`struct+8`)** |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **1. 闪光模式 (`flash_mode`)** | **已精确定位** | **`0x051d`** | `0x038d96d8` | `0x0200a353` | `7` | `0x1d59` (`flash_mode_seq`) | `0x01268e33` / `0x013d7c6d` | `0x01f39980` | `0x07436260` | **`0x07436268`** |
| **2. 闪光补偿 (`flash_compensation`)** | **已精确定位** | **`0x051e`** | `0x038c7770` | `0x0200a352` | `25` | `0x1d82` (`set_flash_compensation_seq`) | `0x01268ea7` / `0x013d7c95` | `0x01f399b0` | `0x07436274` | **`0x0743627c`** |
| **3. 无线闪光 (`wireless_flash`)** | **已精确定位** | **`0x0520`** | `0x038f5e6c` | `0x0200a576` | `2` | `0x1d58` (`wireless_flash_seq`) | `0x01268f8f` / `0x013d7cbd` | `0x01f39a10` | `0x074362ac` | **`0x074362b4`** |
| **4. 防红眼 (`red_eye_reduction`)** | **已精确定位** | **`0x0524`** | `0x03922fc8` | `0x02008e58` | `2` | `0x1d6b` (`red_eye_reduction_seq`) | `0x0126915f` / `0x013d7ce5` | `0x01f39ad0` | `0x074362f0` | **`0x074362f8`** |
| **5. 外部闪光灯设置 (`external_flash`)** | **主菜单项未定位**（见下说明） | 未定位（候选 `0x0526`/`0x0527`） | 候选 `0x038af9c0` / `0x0392cd50` | 候选 `0x021c627d` / `0x021c6591` | `0`（子界面入口） | 入口序列已定位：`0x1fcb` (`start_ext_flash_setting`，包装函数 `0x01cc58ec`) | `cb58=0` | 未定位 | 未定位 | 未定位 |

**关于“外部闪光灯设置 (`external_flash`)”的补充说明**：
- `0x03c05f18` 表中存在完整的外部闪光灯设置子界面序列族：`0x1fcb`（`start_ext_flash_setting`）以及 `0x1fcc..0x2001`（`ext_flash_backlight_seq` ~ `ext_flash_rcv_set_disp_seq`）和 `0x2028`（`e_mnt_ext_strobe_seq`）。
- 包装函数 `0x01cc58ec` 内部使用 `MOVW r0/r1, #0x1fcb`，被 `0x01ab335e..0x01accb5e` 等 15 处状态机入口调用，而非通过普通枚举菜单的 `+0x58` 回调直接触发。
- 在 `mid=0x0524`（`red_eye_reduction`）与 `mid=0x0528`（`set_synchro_terminal_setting`）之间，恰好存在两个 `cnt=0, cb58=0` 的子界面入口型描述符 `mid=0x0526`（`desc=0x038af9c0`, `uxc=0x021c627d`）和 `mid=0x0527`（`desc=0x0392cd50`, `uxc=0x021c6591`），属于外部闪光灯设置菜单入口的高置信候选；因本机无五代 UXC 语言包且未进一步反汇编其点击跳转表，此处严格标记为**未定位（待核实）**。

### 2.3 同簇额外发现的闪光灯相关菜单项

| `mid` | `desc VA` | UXC ID | 选项数 | `id58` & 序列名 | `th68` thunk VA | `vis_bss (+8)` |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `0x04e9` | `0x038bbd44` | `0x0200a434` | `2` | `0x1f04` (`set_flash_exposure_effect`) | `0x01f39008` | `0x07435d8c` |
| `0x04eb` | `0x038a7cc4` | `0x0200893c` | `2` | `0x2498` (`set_live_view_display_with_flash`) | `0x01f39068` | `0x07435dac` |
| `0x0528` | `0x0389f9e4` | `0x0200a85b` | `2` | `0x1d6c` (`set_synchro_terminal_setting`) | 未解码 | 未解码 |
| `0x0529` | `0x03900bf8` | `0x0200a889` | `2` | `0x26e0` (`set_shift_flash_firing_timing`) | `0x01f39bc0` | `0x07436348` |

### 2.4 `set_strobe_mode_i` / `set_e_mnt_ext_strobe_i` 上游与菜单可见性写入者的 `feature_manager` 门控核查

对 `0x0054e0b4..0x0054e73c` 区间所有 `feature_manager`（FM）getter 的 `BL` / `B.W` 调用扫描结果如下：

1. **底层闪光控制 API 及 L1 → L2 → L3（`sequence_set_strobe_*` 虚表）调用链均无独立 FM 门控（全部为 0 处 FM 调用）**：
   - `set_strobe_mode_i`（真实函数起点 **`0x02b3d3f4`**，非 `0x02b3d3f6`）：
     - L1：`0x02b546d0`（调用点 `0x02b546fa`）& `0x02b5d2e4` → **FM = 0**
     - L2：`0x02b17e62`（调用点 `0x02b17e76`）
     - L3：`0x02ae4b78`（`sequence_set_strobe_mode` 虚表 `0x03774fc8`）→ **FM = 0**
   - `set_e_mnt_ext_strobe_i`（真实函数起点 **`0x02b49984`**，非 `0x02b499a8`）：
     - L1：`0x02b5aea4`（调用点 `0x02b5aece`）& `0x02b5d7a4` → **FM = 0**
     - L2：`0x02b1942e`（调用点 `0x02b19442`）
     - L3：`0x02acea20`（`sequence_set_e_mnt_ext_strobe` 虚表 `0x03772e48`）→ **FM = 0**
   - `set_red_eye_reduction_mode_i`（真实函数起点 **`0x02b46250`**）：
     - L1：`0x02b54a38`（调用点 `0x02b54a64`）& `0x02b5d304` → **FM = 0**
     - L2：`0x02b18012`（调用点 `0x02b18026`）
     - L3：`0x02ae253c`（`sequence_set_red_eye_reduction_mode` 虚表 `0x03774a08`）→ **FM = 0**
   - `set_strobe_ev_shift_i`（真实函数起点 **`0x02b3d528`**）：
     - L1：`0x02b54ea8`（调用点 `0x02b54ed2`）& `0x02b5d2f8` → **FM = 0**
     - L2：`0x02b18276`（调用点 `0x02b1828a`）
     - L3：`0x02ae4ab8`（`sequence_set_strobe_ev_shift` 虚表 `0x03774f98`）→ **FM = 0**

2. **4 个核心闪光灯菜单可见性 BSS thunk 的唯一调用点亦无 FM 调用**：
   - `0x01f39980`（`flash_mode`）唯一调用点：`0x01257de6`（±`0x200` 内 **FM = 0**）
   - `0x01f399b0`（`flash_compensation`）唯一调用点：`0x01257e40`（±`0x200` 内 **FM = 0**）
   - `0x01f39a10`（`wireless_flash`）唯一调用点：`0x01257ef4`（±`0x200` 内 **FM = 0**）
   - `0x01f39ad0`（`red_eye_reduction`）唯一调用点：`0x0125805c`（±`0x200` 内 **FM = 0**）

3. **关联 PRM 索引（`PRM_` 表 `0x034b9a3c..0x034baf14`，共 1335 项）**：
   - `PRM[0x06a]`：`PRM_ext_flash_mnt_status`
   - `PRM[0x06b]`：`PRM_external_flash_mode_status`
   - `PRM[0x06c]`：`PRM_external_flash_fel_function`
   - `PRM[0x06d]`：`PRM_external_flash_flash_control`
   - `PRM[0x099]`：`PRM_FEATURE_MANAGER_flash_during_drive_mode_cont_self_timer`
   - `PRM[0x09a]`：`PRM_FEATURE_MANAGER_flash_during_drive_mode_cont_shooting`
   - `PRM[0x1da]`：`PRM_setting_flash_mode`（排他项 `PRM[0x1db]`、`PRM[0x1dc]`）
   - `PRM[0x24d]`：`PRM_setting_flash_compensation`

---

## 三、后续最小验证建议（只读调研收口）

1. **热靴闪光灯解锁验证**：优先对 `vis_bss`（`0x07436268`、`0x0743627c`、`0x074362b4`、`0x074362f8`）与 `PRM[0x06a..0x06d]` / `PRM[0x1da]` / `PRM[0x24d]` 进行真机放行验证；因底层 `set_strobe_*` 与菜单可见性读写路径均未发现独立 FM 门控，大概率无需额外 patch `0x0054e0b4..0x0054e73c`。
2. **慢门 > 1 秒 UI 截断**：既然四/五代 `NID 0x2014` 36 字节结构完全一致，下一步可直接聚焦五代 `appFw.so` 读取 `convert_shut_speed_notify` 输出（`[r1+0x04..+0x20]`）后在 UI 列表/滚轮渲染处的上限判断。
