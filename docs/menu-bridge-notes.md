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
- `0x40e3=0` 恢复默认（配合 `0x4099=1` 即 EFCS：电子前帘、机械后帘）。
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
