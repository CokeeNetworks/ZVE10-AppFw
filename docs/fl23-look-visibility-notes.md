# FL2/FL3 创意外观 + 菜单可见性 阶段笔记（2026-12-18）

工作分支：`/root/fw/astra_pub` (dev 92f262f + 本地未提交改动)
相关文件：`src/g4host_bridge_menu.h`, `tests/test_theme_overlay_and_smoke.py`

## 1. 地址约定（重要）

- `readelf -S` 里 `.data` 的 VMA 与 file offset 差 `0x8000`：`file_off = VMA - 0x8000`。
  `objdump -h` 有：.data `sh_addr=0x037e30a8`, `sh_offset=0x037db0a8`.
- 本文以下地址都是 **VMA**（= `app_base + offset`，代码里用的）。
- `.text` 的 sh_addr == sh_offset（0x52ab00），所以 text 地址直接可用。

## 2. 创意外观 menu（5代 ZV-1M2 appFw）

- 描述项 D（表项里的“desc+0x10”指针）= `0x0389e844`（= base `0x0389e834` + 0x10）:
  - D+0x00 = 0x0200a2fd ("创意外观" title)
  - D+0x38 = 0x11 (17 = num_options)    ← 改数量就改这里
  - D+0x3c = 0x038db378 (options 指针)
  - D+0x4c = 0x011fb769 (fn ret1)
  - D+0x50 = 0x1227d7b, D+0x54 = 0x1269743, D+0x58 = 0x13d7dd5 (get_visibility 等回调)
- 其 menu 表项（id=0x191）: 0x038fe064 起 12B 一步 `{id, ptr(desc+0x10), 0}`，见 0x038fe064:
  `{0x190, 0x38b2ef8, 0}, {0x191, 0x389e844, 0}, {0x192, 0x38d3730, 0}, ...`
  另有一个 8B 步长 `{0x17, ptr}` 表在 0x3a813c 附近（0x389e834/0x389e880）。
- **options 数组 `0x038db378`**（16 条记录 + 第 17 条 (index16)）步长 0x70:
  - rec[i] +0x00 = widget id（0..9: 0x6a3..0x6ac; 10..15: 0x6ae..0x6b3; 16: 0x6b3）
  - +0x04 = 标题 strid: 0..9 = look 名 (0x0200a30d,0x309,0x308,0x30e,0x2ff,0x304,0x30a,0x2fe,0x300,0x30b)
    10..15 = 0x0200a302 ("自定义外观" ×6); 16 = 0x0200a0d7
  - +0x3c? (word 15) = enum 值 0..15
  - flags: rec+0x18=0x1000101 (all), +0x1c: normal 0x1010101 / custom 0x1010001,
    +0x20: normal 0x1010101 / custom 0x1010100, +0x24=1
  - rec+0x6c (word27)=0（本 dump 内）
- 92f262f 已把 rec14/rec15 的标题改成哨兵 FL2/FL3 (0x0200ffe8/e9) —— boxes=2 ✓。
- “Custom Look 隐藏”的候选 gate 就是我们唯一看到的两处差异字：rec+0x1c/+0x20。
  本轮已做实验性修补：把 14/15 这两字改回 `0x1010101`（`lookvis_ok`），待真机看是否出现。

## 3. 本轮修改的代码（都在 g4host_bridge_menu.h）

- `g4menu_fl23_look_widget_ids[12]`：0x6a3..0x6ac + 0x6a8,0x6a8 (FL 图标)。
- `look_widget_id` 修复（之前 `HOOK_ERR: ... rc=-3 (PCREL_INSN)`，`wid=0`）:
  8B trampoline 的预检会因序言里 `bhi.n` 失败 → 原地改:
  - `0x197db0c`: `cmp r1,#9` 2909 → 290b (`cmp r1,#11`)
  - `0x197db24` literal: 原 0x154171e(=0x2ebf238-0x197db1a) → 指向 `g4menu_fl23_look_widget_ids`
    （= arr - (wid_va+0xe)）
- `g4menu_apply_ui60fps()`：libOb5 `_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceFU`
  → ws → `*(u32*)(ws+0x4b0)=0` → `sys_getFrameStep` 返回1 → 60fps（概念来自 A6400 PrefFix，
  其 +0x480；5代偏移是 +0x4b0，`sys_getFrameStep@0x10580e` 读它）
- `lookvis` 实验：rec14/15 的 +0x1c/+0x20 → 0x1010101；日志 `lookvis=%d`。

构建：`build_appfwboot.py --target real --no-ipc-probe` → 402,076 B,
sha256 `e80b8e309b03ccaea015d960ad1889a3b65fdb2113397fcb388a00322069b1ec`（dirty 版）
`pytest tests -q` → 60 passed。

## 4. xref 扫描结论

- `objdump -d` 全量输出 14,465,561 行（/tmp/appfw_dis.txt, 694MB）。
- 所有 `ldr rX,[pc,#imm] @ (ADDR)` 指向 0x38db378/0x38db99c/0x38dba0c 等 → 0 命中。
- `movw/movt` 组成目标地址 → 0（唯一 movw #0xb378 0x9376c2 是普通数值 0xb378 不是地址）。
- 结论：代码不直接引用该数组/标题字段，全通过 desc 的 +0x3c 指针拿——所以 xrefs 找不到读者。
  要追只能从调用 desc 的地方（menu 表 0x38fe064 的 id 0x191）出发，但目前栈式数据调用仍需 Ghidra。
- REA Ghidra 尝试 3 次均失败（时间/内存限制）。如果将来要再试：
  - GHIDRA_INSTALL_DIR=/mnt/build/tools/ghidra_12.1.4/ghidra_12.1.4_PUBLIC
  - 需 `REA_GHIDRA_STARTUP_TIMEOUT_MS` 很大 → 30min 仍超时；`GHIDRA_HEADLESS_MAXMEM=6G` 时 30min 超时（没 OOM）。
  - 可配合 `REA_GHIDRA_DISABLED_ANALYZERS` 关贵 analyzer 再试。
- capstone 全 detail 扫描因内存 cgroup 会拖死整机（勿再跑）。

## 5. 4 个快门类菜单项（快门类型/电子前帘/无镜头释放/防闪烁）

- 描述项存在；runtime 读到的 visible BSS 字节（app base 0x18d69000 那 boot）:
  静音=0 (0x74359d8), 快门类型=2 (0x7435a48), EFCS=1 (0x7435a68), RWL=0 (0x7435a78), AF=0 (0x7435a98)
- 静音可见却字节=0 → “把 silent_vis 复制给它”是错前提（g4menu_sync_emount_shutter_visibility 在
  silent_vis==0 时早退；boot.log 无 “解锁 Cokee/快门菜单项可见性” 行）。
- 是否这些项“在 5 代菜单树注册”仍未知（若不在，需要克隆法）。
- 待真机（有相机时）: 重读这些字节在不同时点/不同屏、确认是否“0=可见”。

## 6. 备选路线：直接“新增创意外观”（若 Custom Look flag 不生效）

不依赖 6 个自定义外观槽，直接给 16 项 option 数组加 2 条记录（VMA 0x038db378, desc D=0x389e844）:

1. 复制原 17 条 (+ 原本已有 17th=0x200a0d7) 到我们 BSS 的 19×0x70=2128B 数组；
2. 新 rec16/17 = `memcpy(rec[0])` 后改:
   - +0x00 (widget id) = 0x6a8 (FL 图标)
   - +0x04 (title) = 0x0200ffe8 / 0x0200ffe9 (FL2/FL3 哨兵)
   - word15 (enum 值) = 10 / 11
   - flags 沿用 (普通 look 的 0x1010101)
3. 改 D+0x38 num_options 17→19；D+0x3c options 指针 → 新数组。
4. 现有 92f262f 的 `look_uxc_names/look_order/opt_meta` 都已扩到 12，本来 10/11 就代表着 FL2/FL3。
5. 需真机验证：创意外观主列表是否真用这 16/17 项数组而非 10 项 names 表；
   若主列表用 names 表的话，FL2/FL3 已经该显示（配 look_widget_id 补丁后）。

注：目前（本轮）只做了上面第 0 步的“flag 解锁实验”（lookvis_ok），还没做数组扩容代码。

## 7. Ghidra 范围 xref 扫描（2026-12-18 19:36）

成功运行 (Ghidra 12.1.4 headless, 禁用贵 analyzer, 6G heap, ~20min):
preScript DisableHeavy + postScript XrefScan（/tmp/ghscripts/）扫描 desc/options 范围的全部 instruction 操作数引用：
- 162 条命中：131 WRITE / 19 DATA / 12 PARAM → **全是初始化写（构造 option 数组的 init 代码，0x12a9…/0x128… 等），无 READ 引用**。
- 说明：option 数组没有静态直接“读”引用（Ghidra Reference 抓不到指针算术寻址），无法从 xref 侧找到“读可见性 flags 的地方”。
- 对 0x389e844 / 0x38db378 / 0x38fe064 / 0x3a8144 / 0x13d7dd5 的 getReferencesTo = 0。
- 0x13d7dd4 被 Ghidra 标成 _INIT_369 @0x13e7080（不准确，仅 CONTaining 函数边界）。
- 复现：GHIDRA_INSTALL_DIR=…12.1.4…; GHIDRA_HEADLESS_MAXMEM=6G;
  analyzeHeadless /tmp/ghproj appfw_r4 -import appFw.so -scriptPath /tmp/ghscripts -preScript DisableHeavy.java -postScript XrefScan.java

## 9. e3e1ec2 (2026-12-18 21:41)

e3e1ec2 修了 0fe9a58 日志暴露的根因：
- 去掉 silent_vis==0 阻塞；可见性改用 silent_vis→cl_st_vis(0x074363cd)→cl_item_vis(0x074363cc)→1u 兜底，
  解锁 4×快门 + 4×热靴闪光 + 静音；
- FL2/FL3 主列表可见性：直接点 0x074363db/0x074363dc (opt14/15 的 cb5c 可见性字节)；
- 新增 g4menu_patch_shutter_type_modemask() 改 0x038b2f70+0x28 的 16B mode_mask；
- ISO 第二上限 iso_limit_max (0x01f51934 -> 0x07481a58) 也挂上了；
- 修 Cokee 第2页被 “2 Cokee” 污染; BLE 早拦截 BSA_DmSetConfig GOT hook; 2014 探针窗口放宽。
- 本地在 e3e1ec2 上只重放了 g4menu_apply_ui60fps（不重放 lookvis：e3e1ec2 自己的可见性已覆盖）。
