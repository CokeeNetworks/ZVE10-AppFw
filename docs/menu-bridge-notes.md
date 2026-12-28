# ZV-1M2 菜单跨代桥接与自定义菜单备忘

本文记录在 ZV-E10（Gen4）上移植 ZV-1M2（Gen5 ASTRA）菜单时的已验证结论，供后续新增菜单项、解锁隐藏菜单和接入 My Menu 页面使用。地址均以本仓库当前 ZV-1M2 `appFw.so` 为参考；换固件版本必须先重新核对。

## 1. 静音模式（静音快门 / 电子后帘）已实现

菜单 “静音模式” 的设置通过 BKID 存储：

- `BKID_APP_extern_menu_silent_shutter_mode = 0x02cf016a`，1 字节。
- 枚举值来自 appFw 名称表：`INVALID=0`、`OFF=1`、`ON=2`。
- appFw 切换该菜单项时只写 BKID（`Backup_write`），**不会自动发 0x4074 全量同步包**，因此不能只改 0x4074。

Gen4 侧的 `PID_SET_SILENT_SHUTTER_MODE`：

- PID 号为 `0x40e3`。
- `0x40e3=1` 走全电子快门（电子前帘+电子后帘，静音、无机械快门动作）。
- `0x40e3=0` 恢复默认（配合 `0x4099=0` 即 EFCS：电子前帘、机械后帘）。
- 相关 PID：`0x4099 PID_SET_FRONT_ESHUTTER_MODE`（EFCS）、`0x4105 PID_SET_SHUTTER_TYPE`。

实现方式（提交 `8be874b`）：

1. 在 `g4backup_write_cb` 中监听 `0x02cf016a` 写入；`ON=2 → 发 0x40e3=1`，`OFF=1/INVALID=0 → 发 0x40e3=0`。
2. 通过 `osal_valloc_msg_wait(0x00030001, 16, 1)` 分配消息，填 9 字节 CamUserIf PID 包：
   `[0]=5 [1]=0 [2..3]=0x40e3 LE [4..7]=最近一次 appFw TX 头 [8]=value`，
   再用 `osal_snd_msg(0x00030001, msg)` 发给四代；失败才 `osal_free_msg`。
3. 0x4074 全量同步包里也保留覆盖：`want_silent` 为真时写 `buf[0x4b8]=1`，并打印覆盖前后值。
4. 完全事件驱动：没有轮询线程、没有定时器；只有菜单写入 BKID 或 0x4074 同步时执行。日常运行只多一次 `if (id == 0x02cf016a)` 判断。

注意：`0x40e3=1` 是“静音/全电子快门”，会禁掉机械后帘和闪光同步。不要在普通拍摄时无条件强制打开，否则所有照片都会变成电子快门。

## 2. My Menu（我的菜单）存储

ZV-1M2 appFw 的 My Menu 项由 BKID 保存：

| BKID | 名称 | 说明 |
| --- | --- | --- |
| `0x02cf0c85..0x02cf0c8b` | group1 setting_list0..6 | 第 1 页 7 个槽位 |
| `0x02cf0c8c..0x02cf0c92` | group2 | 第 2 页 |
| `0x02cf0c93..0x02cf0c99` | group3 | 第 3 页 |
| `0x02cf0c9a..0x02cf0ca0` | group4 | 第 4 页 |
| `0x02cf0ca1..0x02cf0ca7` | group5 | 第 5 页 |
| `0x02cf0ca8..0x02cf0cad` | group6 list0..5 | 第 6 页 |
| `0x02cf0b59` | group6 setting_list6 | 名称表里 group6 第 7 槽（ID 不连续） |

页面/编辑状态 BKID：

- `0x02cf0e15` = `BKID_APP_mymenu_add_tab_number`
- `0x02cf0e16` = `BKID_APP_mymenu_add_group_number`
- `0x02cf0e17` = `BKID_APP_mymenu_add_item_number`

标题字符串（`string_simplifiedchinese_g.uxc`）：

- `0x6229` = `我的菜单`
- `0x624e` = `我的菜单${v1}`（`${v1}` 为页号占位）

要新增 “Cokee” 页面，最直接的做法是：
1. 预置某个 `mymenu_groupN_setting_listK` 为要显示的菜单项 ID；
2. 把对应页标题字符串改为 Cokee（或在标题生成处按页号返回自定义字符串）；
3. 若要用新菜单项（而不是现有项），还需要按下一节的菜单项描述表注册新项。

（注意：`mymenu_groupN_setting_listK` 的 BSS 实现是 4 字节槽位，但槽位里菜单项 ID 的完整编码/校验逻辑尚未通过实机流程确认，后续加页面时先以现有项验证。）

## 3. ZV-1M2 菜单项描述表（新增菜单项参考）

ZV-1M2 appFw 的菜单项描述记录为 `0x78` 字节，散布在 `.data` 段。记录大致字段（以 0x0200xxxx 标题资源为锚点）：

- `+0x00`：外部菜单回调函数指针（`model_extern::extern_BKID_APP_MENU_*` 一类）
- `+0x08`：固定标记 `0x00002715`
- `+0x0c`：内部 ID/分组字段
- `+0x10`：标题资源 ID，高字 `0x0200`，低 16 位是 `string_*` 的字符串 ID
- `+0x1c`：帮助/说明资源 ID
- 其余字段为策略/权限、子菜单或回调

已定位的标题资源示例（菜单主标题用 `string_simplifiedchinese_vertical.uxc` / `horizontal`）：

| 标题 | 资源 ID | 说明 |
| --- | --- | --- |
| 快门类型 | `0x0200a96a` | 描述项在 appFw 文件偏移 `0x38aaf60` |
| 快门速度 | `0x0200a6dd` | 偏移 `0x38aafd8` |
| 静音模式 | `0x0200a500` | 偏移 `0x3929f0c` |
| 电子快门 | `0x0200a890` | — |
| 机械快门 | `0x0200a6e1` | — |

字符串表约定：

- `string_<lang>_vertical.uxc` / `_horizontal.uxc`：主菜单标题；
- `string_<lang>_func_j.uxc`：帮助/功能项文本（常带 `\ue662` 等私有区图标前缀）；
- `string_<lang>_g.uxc`：通用 UI（含“我的菜单”“我的菜单${v1}”）。

新增菜单项时，不能只改能力值（`PRM_FEATURE_MANAGER_*`）；需要：
1. 复制一个现有描述项，替换 `+0x00` 回调、标题资源 ID、帮助文本和策略字段；
2. 如涉及新菜单编号，还需在菜单分组表/事件映射表中登记（ZV-1M2 的具体表位置尚未确认，A7M4 参考见下节）；
3. 在全部语言/方向 UXC 里补字符串或复用现有字符串。

## 4. A7M4 参考做法

参考仓库：<https://github.com/Erlla/sony-a7m4-custom-firmware>

关键思路（`methods/08-custom-lut/IMPLEMENTATION.md`、`FN-MENU.md`）：

- 新增菜单项以新 `MID` 为单位（例如自定义创意外观 `MID 1589`）。
- 在菜单分组表里追加 `(MID, group)`；在事件反查表里追加 `(event, MID)`。
- 菜单项描述/图标/策略复制现有同类项，再改标题与事件。
- 如需在 Fn 菜单出现，把新 MID 加到 Fn 菜单候选分组；
- 标题/说明字符串通过修改 UXC 语言库并重算长度/偏移完成。
- 菜单项描述记录和权限表必须同时修改，只改标题或在某个页面加一个孤立项通常不够。

对 ZV-1M2 的启示：先定位“菜单分组表 + 菜单项描述表 + 事件映射表”三件套，再谈从 My Menu 添加新项；当前只确认了描述表的形态，分组/事件表位置待后续逆向。

## 5. 连拍（待办）

ZV-1M2 appFw 名称表中连拍速度枚举：

- `0 = DRIVE_MODE_CONT_SHOOTING_OPTION_HI_PLUS`
- `1 = HI`
- `2 = MID`
- `3 = LOW`

当前 `G5_CAM_TX_401B_RAW` / `G5_CAM_TX_400E_RAW` 日志会记录 5th-gen 发往四代的原始 `cap_mode/spd`。已观察到 `0x401b` 在启动/菜单切换时发送 `cap=0x21 spd=0`（已把 `0x21` 改写为四代合法的 `0x01`）。`Hi/Lo` 与 ZV-E10 四代速度档位的最终映射仍需结合实拍日志确认。

## 6. 闪光灯（待办）

ZV-1M2 appFw 的闪光相关 PID（从 PID 名称表解析）：

- `0x4021 PID_SET_STROBE_MODE`
- `0x402e PID_SET_HOTSHOE_STROBE`
- `0x402c PID_SET_STROBE_CHARGE_ENABLE`
- `0x402d PID_SET_STROBE_POPUP`
- `0x4024 PID_SET_STROBE_EV_SHIFT`
- `0x4095 PID_SET_STROBE_TEST`
- `0x4070 PID_SET_HOTSHOE_VIDEOLIGHT`
- `0x4071 PID_SET_HOTSHOE_IRLIGHT`
- `0x4089 PID_SET_E_MNT_EXT_STROBE`
- `0x40a5 PID_SET_MANUAL_STROBE_LEVEL`
- `0x40df PID_SET_GAIN_UP_LONGFLASH`
- `0x4140..0x416c PID_SET_EXT_FLASH_*`

日志前缀 `G5_CAM_TX_FLASH` 会记录这些 PID 的 qid、sz 和原始字节。单触点热靴不工作的根因尚未确认（可能涉及 5th/4th 闪光 PID 值差异或 4th-gen 热靴检测），待结合实拍日志继续。

## 7. 已排除的路径

- 把 `PRM_FEATURE_MANAGER_camera_parameters` 强制成 0/2（`TYPE_MENU_ITEM_*`）在 ZV-1M2 上没有菜单变化；它不是 ZV-1M2 的菜单结构选择器。
- ZV-1M2 appFw 只有 10 个 `PRM_FEATURE_MANAGER_*` 名称，而 ZV-E10M2 有 32 个；`PRM_FEATURE_MANAGER_menu_item` 在 ZV-1M2 中不存在。
- 修改 `lens_mount/mecha_shutter/shutter_curtain` 等能力 getter 不会让隐藏菜单项凭空出现；隐藏项需要菜单模型/描述表本身存在。

## 8. Cokee 自定义页面（阶段 1，已合入 `testing`/`dev` 待真机验证）

已在 `g4host_bridge_menu.h` 中实现并修复开机兼容性，目前合入 `testing` / `dev` 分支待真机复测：

- My Menu 第 1 页槽位 `0x02cf0c85..0x02cf0c88` 虚拟默认值（KV 无用户记录时生效）：
  - `0x0107` = 静音模式
  - `0x010d` = 快门类型
  - `0x010f` = 电子前帘快门
  - `0x015c` = 快门速度
- 用户一旦在 My Menu 编辑，KV 用户值覆盖虚拟默认值。
- 页面标题：仅第 1 页的 `0x0200624e` 渲染文本替换为 `"Cokee"`。实现挂钩 `appFw.so GOT[IntFormatter::format]`（`0x0377ad7c`）、`GOT[TextSprite::setString(uint32_t)]`（`0x0377af14`）、`GOT[TextSprite::setDictionary]`（`0x0377b354`），兼容两种调用顺序及 4 寄存器参数/返回值透传（`r0..r3`）。
- 开机加载硬约束（`a0ddbda` 修复）：使用 `pthread_mutex_t` + `pthread_self()` 状态表替代 `__thread`（禁止生成 `PT_TLS` / `__tls_get_addr`）；`libOb5.so` 中的 `TextSprite::setString*` 优先查找五代改名符号（`...EPLB` / `...FI`）且严禁回落 `RTLD_DEFAULT`（防止误调四代 `libObj.so`）。
- 这些 My Menu 槽位值确认是小型菜单项 ID（不是 `0x0200xxxx` 标题资源 ID）；后续要加新项，需要先为新项取得可用 ID，并确保菜单描述表/分组表认识它。

## 9. 关于“电子后帘”与快门的结论

- 4th-gen ZV-E10 没有独立的“电子后帘”PID；`0x40e3 (PID_SET_SILENT_SHUTTER_MODE)` 就是“静音模式/全电子快门”。
- Sony 英文说明也确认：`Uses the electronic shutter when Silent Mode is On. No mechanical or electronic sounds are heard.`
- 因此把 `0x40e3` 全局强制为 1 会让所有照片都变成电子快门且没有任何快门声；不要默认全局强制。正确做法是保留“静音模式”菜单或 Cokee 菜单项作为开关。
- 四代 libObj.so 的 VALUEID 表（文件偏移 `0x1379d68`）和转换代码（`0xb15950`、`0xb2888c`）表明，`0x4099` 的 0 为前帘开启、1 为关闭。`0x4105` 的 0、1、2 分别表示自动、机械、电子。两个字段独立编码，实际帘幕动作还需要真机对照。

## 10. Cokee 自定义页面（阶段 2：子菜单表、可见性解锁与快门 BKID 全联动）

最新反汇编 `appFw.so` 已精确定位“快门/静音”子菜单树与 3 个关键菜单项的运行时可见性 BSS 开关：

1. **子菜单入口表与描述项指针**：
   - `0x038fd1b0`（12 字节步长 `{id, desc+0x10, sub}`，共 9 项 `0x0105..0x0112`）：含 `0x010d`（快门类型，desc `0x038b2f60`）与 `0x010f`（电子前帘快门，desc `0x038ed88c`）；
   - `0x039307e8`（8 字节步长 `{id, desc+0x10}`，`0x0107..0x010b`）：含 `0x0107`（静音模式，desc `0x03931f0c`）。
2. **描述项 `+0x00` 可见性回调对应 BSS 字节偏移**：
   - 快门类型 (`0x010d`)：`appFw + 0x074363bc`（`0x01227d9e` -> `0x01f39ce0`）
   - 电子前帘快门 (`0x010f`)：`appFw + 0x0743773c`（`0x01214172` -> `0x01f3cedc`）
   - 静音模式 (`0x0107`)：`appFw + 0x07436884`（`0x01226c0a` -> `0x01f3a930`）
   - 当 `unlock_emount=1` 且进入 `MENU`（`0x2ef` / `0x27f`）时，`g4menu_sync_emount_shutter_visibility()` 会以原生可见的“静音模式”状态字节同步点亮 `shutter_type` 与 `efcs`，防止部分模式下 My Menu 槽位因可见性为 0 而被隐藏/跳过。
3. **快门菜单项 BKID -> 四代 CamUserIf 联动**：
   - `0x02cf016a`（静音模式）-> `0x40e3`（`ON(2)->1` / `OFF(1)->0`）；
   - `0x02cf00f8`（电子前帘快门）-> 现已接入 `g5_backup_write_cb` 与 `g5_effective_efcs_setting()`，支持机内 Cokee 菜单即时切换 `0x4099` 并覆盖 `astra.ini` 的 `efcs` 默认值；
   - `0x02cf014d`（快门类型）-> 按菜单值设置 `0x4105`。未保存或值无效时使用自动（0），机械（1）不受电子前帘开关影响。静音优先，显式电子快门也使用全电子组合（`0x4105=2`、`0x4099=0`、`0x40e3=1`）。菜单写入、单条指令和整包同步共用此规则。
4. **阶段 3 后续路线（造新描述项如 `release_wo_lens`）**：
   - 基于上述 `0x78` 字节描述项与 `0x038fd1b0` 查找表，阶段 3 可复制现有两态布尔开关描述项（例如静音模式），替换 `+0x00` 可见性、标题/说明 `asrid` 及 `+0x60/+0x64` 读写 `0x02cf02df` 回调，并为其分配空闲 `menu_item_id` 填入 Cokee 页面第 5 槽（`0x02cf0c89`）。

## 11. Cokee 自定义页面（阶段 3：描述项精确结构、隐藏原生项解锁与自定义克隆项，已实现）

通过对 ZV-1M2 `appFw.so` 的完整反汇编验证，修正并完成了阶段 3 全部闭环：

1. **描述项 (`desc`, `0x78` B) 与选项 (`opt`, `0x70` B) 精确结构**：
   - `desc + 0x00`：`title_asrid`（`0x0200xxxx`）；`+0x0c`：`help_asrid`；
   - `desc + 0x38`：`num_options`；`+0x3c`：`options` 指针数组（每项 `0x70` B）；`+0x40`：icon (`0xffffffff`)；`+0x44`：`notify_prop_id`；`+0x48`：`seq_id`；
   - `desc + 0x4c`：`uint32_t (*is_enabled)(void)`（复用 `app_base + 0x011fb769` 恒返回 `1`）；
   - `desc + 0x50`：`uint32_t (*get_value)(void)`（返回当前选项 ID）；
   - `desc + 0x54`：`void (*set_value)(uint32_t opt_id)`（写入设置后调用 `app_base + 0x01c1f70d(notify_prop_id)` 刷新 UI）；
   - `desc + 0x58`：`void (*exec_seq)(void)`；
   - `desc + 0x68`：`uint32_t (*get_visibility)(void)`（读取菜单 UI 可见性 BSS 结构体 `+8` 字节；选项可见性在 `opt + 0x5c`，读 BSS `+9/+10/+11`）。
2. **修正阶段 2 UI 可见性 BSS 字节偏移（新增 0x0110 与 0x0114）**：
   - `0x0107` 静音模式：`0x074359d8`（struct `0x074359d0 + 8`）
   - `0x010d` 快门类型：`0x07435a48`（含 `+1..+3` 3 个选项字节）
   - `0x010f` 电子前帘快门：`0x07435a68`（含 `+1..+2` 2 个选项字节）
   - `0x0110` **无镜头释放快门**：`0x07435a78`（含 `+1..+2`；对应 BKID `0x02cf02df`，同步接入 `G5_MENU_RWL_WR`）
   - `0x0114` **防闪烁拍摄**：`0x07435a98`（含 `+1..+2`；对应 BKID `0x02cf02e3`，同步接入 `G5_MENU_AF_WR -> 0x4116`）
   - （早期 `0x074363bc`/`0x0743773c`/`0x07436884` 为外设 model 字节，现已统一替换为真正决定菜单绘制/准入的 `desc+0x68` BSS 字节。）
3. **克隆两项自定义 ON/OFF 开关（劫持 ZV-1M2 MenuRoot 中两项恒不启用槽位）**：
   - **`0x0116`**（原 `launch_high_res_ss_set`，MenuRoot 槽位 `@0x039052d4`，原 desc `@0x038fb224`，opts `@0x038d7a94`，`nid=0x04c6`）→ **`"LIRO Creative Look"`**（即时切换 `creative_look_liro`，自动联动四代 PP 回退/接管并原子持久化至 `/setting/astra/astra.ini`）；
   - **`0x0123`**（原 `setting_tc_make`，MenuRoot 槽位 `@0x03905430`，原 desc `@0x038e54c0`，opts `@0x0391f8c0`，`nid=0x04d0`）→ **`"Hi+ Burst (11fps)"`**（即时切换 `cont_hi_plus` 并原子持久化至 `/setting/astra/astra.ini`）。
   - 自定义名称与说明使用哨兵 `0x0200ffe0..0x0200ffe7` 经由 `TextSprite::setString(uint32_t)` GOT 钩子注入英文文本，选项“开/关”标签直接复用原生多语言 `0x0200a024` / `0x0200a00f`。
4. **Cokee 页面第 1 页全 7 槽位默认清单 (`0x02cf0c85..0x02cf0c8b`)**：
   - 槽 0：`0x0107` 静音模式
   - 槽 1：`0x010d` 快门类型
   - 槽 2：`0x010f` 电子前帘快门
   - 槽 3：`0x0110` 无镜头释放快门（原生解锁）
   - 槽 4：`0x0114` 防闪烁拍摄（原生解锁 + `0x4116`）
   - 槽 5：`0x0116` LIRO Creative Look（阶段 3 克隆项）
   - 槽 6：`0x0123` Hi+ Burst (11fps)（阶段 3 克隆项）
5. **真机测试检查项**：
   - 确保 SD 卡 `/ASTRA/cfg/risky_on` 存在；进入 My Menu 第 1 页，确认标题为 `"Cokee"` 且 7 个槽位完整显示；
   - 测试切换 `无镜头释放快门` / `防闪烁拍摄` 确认可进入且写日志出现 `G5_MENU_RWL_WR` / `G5_MENU_AF_WR`；
   - 测试切换 `LIRO Creative Look`（关->四代 PP/开->硬件 LIRO）与 `Hi+ Burst (11fps)`，确认日志出现 `G4_MENU_COKEE_WR` 且重启后配置仍保持生效；
   - 拔掉 SD 卡（安全模式）确认可正常安全启动。

## 12. Tab[0] Cokee 12 项原生融合现状（含全屏触控 `0x0073` 与触摸校准 `0x01d4`）

在 `g4host_bridge_menu.h`（`G4MENU_COKEE_DONOR_COUNT = 9`）中，`Tab[0]` Cokee 单页已扩展至 **12 项**原生融合（保留单页 `g0` 结构避免冗余 My Menu 默认页），覆盖 9 个零冲突供体与 3 个原生/克隆项：

1. **Tab[0] 12 项页面布局**：
   - **第 1 页（7 项）**：`0x0164` ISO AUTO 最小快门 → `0x0116` LIRO 创意外观 → `0x0069` SD 滤镜包（donor 4） → `0x0201` 滤镜风格（donor 5） → `0x004a` YAP 胶片颗粒（donor 0） → `0x0123` Hi+ 11fps → `0x0073` 全屏触控（donor 7）
   - **第 2 页（5 项）**：`0x01d4` 触摸校准（donor 8） → `0x0072` UI 60Hz 与触控（donor 6） → `0x0083` 屏幕实时校色（donor 1） → `0x00e4` 屏幕色温微调（donor 2） → `0x0084` 一键恢复默认（donor 3）
2. **新增触控供体明细**：
   - **donor 6 (`0x0072`, `fp=0x038e2b58`, `cid=0x01c0..0x01c1`, `sid=0x045e`)**：`UI 60Hz 与触控`（持久化 `ui60_touch_opt`，重启生效）。
   - **donor 7 (`0x0073`, `fp=0x038f7b9c`, `cid=0x01c2..0x01c3`, `sid=0x045f`)**：`全屏触控`（实时切换 `touch_fullscreen`，联动 `SetResourceTpMode(0/1)` 与底层 `touch_rect_tbl` 死区表）。
   - **donor 8 (`0x01d4`, `fp=0x0389f404`, `cid=0x07af..0x07b0`, `sid=0x0566`)**：`触摸校准`（子项 `0x02ff0300`=`取消`、`0x02ff0301`=`开始校准`，说明 `0x02ff0028`=`横屏点齐四角，顺序不限`；主标题 `0x02ff0018` 通过 `g4menu_cokee_ops.get_tp_cal_title` 动态返回 `待校准 / 请补点 / 1/4 / 2/4 / 缺左上 / 缺右上 / 缺左下 / 缺右下 / 已校准 / 临时 / 未完成`，结果原子保存至 `/setting/astra/dg2tp.bin`，未校准默认严格为 `(0,0,0,0)` 恒等映射，「一键恢复默认」同步清除）。
