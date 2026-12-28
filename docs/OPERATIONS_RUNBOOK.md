# Sony ZV-E10 原生运行五代 ASTRA (`appFw.so`)：运行手册 (`ZVE10-AppFw` / 原 `ZVE10-ASTRA-Port`)
*(Sony ZV-E10 Gen 5 ASTRA Porting: Operations Runbook)*

---

## 0. 三分支管理与发版规程 (`main` / `testing` / `dev`)

```text
dev（正在开发 · 日常提交） ─(单测+门禁通过)─▶ testing（待真机实测 · 发测候选） ─(真机验收通过)─▶ main（已实测稳定版 + Tag）
```

- **`main`**：仅保留已通过真机实测的稳定版本（当前代码基线 `v0.6.0-verified` / `f9b76a5`），面向稳定版构建与普通开发者默认克隆。
- **`testing`**：已通过全部宿主机 C/Python 单测与 `PT_TLS`/`__tls_get_addr`/`GLIBC_2.4` ELF 门禁、待真机测试验收的候选分支。
- **`dev`**：日常开发、实验改动与外部 AI 补丁集成主分支；功能收敛并过测后合并到 `testing` 发测，真机通过后再合入 `main`。

---

## 1. 核心命令速查表 (Quick Reference)

所有 Python 操作均统一通过 `uv` 工具链执行。在终端进入项目根目录 `ZVE10-AppFw`（或 `ZVE10-Astra-Public`）后执行：

| 操作目标 | 终端执行命令 | 说明 |
| :--- | :--- | :--- |
| **编译真机生产版 `appFwBoot_real.so`** | `uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe` | 关闭高频 IPC probe 日志开销；需全目标调试编 `all` 时将参数替换为 `--target all` |
| **运行宿主机 C / Python 回归测试** | `uv run --with pytest pytest tests -q` | 运行配置键/构建/刷写/日志分析回归；C 单测用 `gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media` |
| **真机启动日志离线诊断** | `uv run python tools/diag/analyze_boot_log.py <boot.log>` | 自动汇总崩溃信号、看门狗复位、IPC 错误码、DMM 与连拍统计 |
| **无损主题 / 音效 / 配置叠加** | `uv run python tools/build/apply_theme_overlay.py --overlay-dir <主题目录> --staging-root <解包根目录>` | 支持 `--dry-run` 预检与 `--revert` 原样恢复备份 |
| **触发 Pico 串口注入 Fastboot** | `uv run --with pyserial python tools/flash/hardware\inject_payload.py --port COM7 --file tools/flash/hardware\stage1.bin --duration 15 --record-gap 0.002` | 通过 Pico 串口向 BootROM 注入配套 `stage1.bin` (`18D1:4EE0`, 15秒窗口，30秒内连接相机 USB 到电脑) |
| **设备超级块与 WBI1 状态探针** | `uv run --with pyusb --with libusb-package python tools/flash/probe_state.py` | 自动加载 `stage2-flash.bin` 并读取 `nflasha15` (0x16C000) 超级块与 `nflasha5` (0x2C000) `WBI1` 引导头 |
| **只读判定当前设备镜像指纹** | `uv run --with pyusb --with libusb-package python tools/flash/check_image.py` | 差分刷写前只读检查设备当前 `nflasha15` 镜像 |
| **差分 / 全量安全刷入 `/usr` 镜像** | `uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py --image <目标镜像> --diff-from <基准镜像> --flash` | 基于 `stage2-flash` 1 MiB Sparse 分片极速写入与回读校验，入口自动执行 Darwin `0x16` 保活，永不触碰 `0x2C000` (`WBI1`) |
| **一键恢复官方出厂 `/usr` 固件** | `uv run --with pyusb --with libusb-package python tools/flash/restore_factory_pure.py --fresh` | 100% 刷回 `firmware/backup/nflasha15.bin`，1 MiB Sparse 极速写入 + 全盘 `fetch` SHA-256 核验 |
| **独立修复 WBI1 引导头** | `uv run --with pyusb --with libusb-package python tools/flash/restore_wbi_auto.py` | 通过 `stage2-flash` 将 `firmware/backup/nflasha5.bin` 原厂 `WBI1` 头部写回 `nflasha5` (0x2C000) 并回读核验 |
| **长会话握手诊断 (toolkit 原生)** | `uv run --with pyusb --with libusb-package python tools/flash/toolkit_fastboot\host\bootstrap.py --usb-only` | 校验 `stage1` ABI 后加载 `stage2-flash.bin` 并激活 Darwin `0x16` 长会话 |
| **只读提取 FAT 持久日志** | `uv run --with pyusb --with libusb-package python tools/flash/extract_fat_logs.py --partitions all` | 从 Fastboot 只读提取 `/setting` (`nflasha2`)、`/log` (`nflasha11`)、`/tmp` (`nflasha10`) 日志 |
| **Jiritsu USB 在线调试 (开机模式)** | `uv run --with pyusb --with libusb-package --with pycryptodome python tools/flash/camtool\cam.py doctor` | 在原厂开机（MSC `054C:0D95` / Jiritsu `054C:0336`）下自检与执行真机 Shell |

---

## 2. 系统环境与 USB 驱动配置

### 步骤 1：安装 uv 工具链
在 PowerShell 中执行官方一键安装：
```powershell
powershell -ExecutionPolicy ByPass -c "irm https://astral.sh/uv/install.ps1 | iex"
```

### 步骤 2：配置 ZV-E10 Fastboot 的 Windows USB 驱动
当相机通过 Pico 注入进入 Fastboot（`18D1:4EE0`）时，Windows 需将其识别为 `libusbK` 或 `WinUSB`：
1. 打开 [Zadig](https://zadig.akeo.ie/)，`Options` -> 勾选 `List All Devices`；
2. 选中 `Android Bootloader Interface` 或 `ZV-E10-FASTBOOT`（硬件 ID `18D1:4EE0`）；
3. 目标驱动选择 **`libusbK`** 或 **`WinUSB`**，点击 **`Install Driver`** / **`Replace Driver`**。

### 步骤 3：验证 Fastboot USB 通信
```powershell
uv run --with pyusb --with libusb-package python -c "import usb.core, libusb_package; print(usb.core.find(idVendor=0x18d1, idProduct=0x4ee0, backend=libusb_package.get_libusb1_backend()) is not None)"
```

---

## 3. 进入 Fastboot 模式标准规程

1. **接线准备**：Pico 注入器 USB 插入电脑（确认串口号如 `COM7` / `COM12`），相机 Type-C 连接注入器转接板与电脑 USB；
2. **启动串口注入监听（15 秒窗口，注入配套 `stage1.bin`）**：
   ```powershell
   uv run --with pyserial python tools/flash/hardware\inject_payload.py --port COM7 --file tools/flash/hardware\stage1.bin --duration 15 --record-gap 0.002
   ```
3. **通电握手**：在 15 秒窗口内，相机装入电池并将开关拨至 **ON**，30 秒内将相机 USB-C 改接电脑，确认枚举出 `18D1:4EE0`；
4. **执行探测、刷写或恢复**：直接运行 `probe_state.py`、`flash_robust.py`、`restore_factory_pure.py` 或 `restore_wbi_auto.py`（脚本会自动校验 `stage1` ABI 并加载 `stage2-flash.bin` 激活长会话）。

---

## 4. 仓库目录结构 (`ZVE10-AppFw`)

```text
ZVE10-AppFw\
├── src\                              # 跨代引导垫片、平台适配、热配置与协议桥接源码
│   ├── appFwBoot_g4host.c            # 核心协调器与 16 MB 专属栈加载器
│   ├── g4host_target_qemu.h / _real.h# QEMU 与真机平台适配层
│   ├── g4host_core_hook.h            # 单页 W^X 跳板池、Thumb-2 校验器与 dl_iterate_phdr 缓存
│   ├── g4host_astra_config.h         # 38 项 /ASTRA/astra.ini 热配置解析与 SD 同步/导日志
│   ├── g4host_bridge_ipc.h           # 0x4074 / 0x4049 / 0x401b / 0x408b / 0x4122 / 0x1006 / 0x2040 / 0x204e 与提示音门控
│   ├── g4host_bridge_{isp,isp_liro,isp_liro_packs,optics,input,ui60,menu,media,fsys,dmm,avbbc,backup,usb,net,wireless,pwrsave,extras}.h
│   ├── libObjShim.S                  # 五代新增符号空桩 (93 函数 + 2 数据符号)
│   └── test_bridge_media.c           # 82 项宿主机 C 单元测试套件
├── tools\
│   ├── build\                        # prepare_inputs, elf_samehash_rename, build_appfwboot, build_prod_image, verify_prod_image, apply_theme_overlay
│   ├── diag\                         # analyze_boot_log.py 真机日志诊断脚本
│   ├── qemu\                         # prepare_astra_qemu.sh, astra_web_qemu.py, start-astra-web.ps1
│   └── flash\                        # hardware/, camtool/, toolkit_fastboot/, flash_robust.py, probe_state.py, restore_*.py
├── manifests\                        # prod_image_manifest.json, rename_plan.json, usr_tree.json
├── tests\                            # pytest 冒烟与回归测试套件
├── docs\                             # architecture.md, methodology.md, hardware-flashing-and-recovery.md 等
└── firmware\                         # 用户本地提取的固件工作目录 (.gitignore 忽略)
    ├── backup\                       # 【救砖基线】原厂 nflasha15.bin / nflasha5.bin / nflasha2.bin
    ├── gen4\ & gen4_fw203\          # 提取的四代明文宿主与库
    └── gen5\                         # 提取并隔离重命名的五代 ASTRA 库与资源
```

---

## 5. SD 卡热配置 (`/ASTRA/astra.ini`) 与自动日志导出

相机插入 SD 卡并开机后，会自动在卡内创建/同步 `/ASTRA/astra.ini`（同步至机身 `/setting/astra/astra.ini`）并导出 `/log/astra/*` 至 `/ASTRA/logs/`。常用开关（完整 38 项见 `src/g4host_astra_config.h`）：

| 配置键 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `efcs` | `1` | `1`=开启电子前帘快门 (`PID 0x4099=0`)，`0`=关闭（机械双响） |
| `silent_shutter` | `0` | `1`=强制全电子静音快门（电子后帘，`PID 0x40e3=1`）；也可创建 `/log/astra/silent` |
| `cont_hi_plus` | `0` | `0`=菜单连拍 `Hi` 对应 ZV-E10 原生 `Hi` (8fps)；`1`=升级为 ZV-E10 `Hi+` (11fps，需修正 `0x401b` 并改写 `cont_speed=3`) |
| `creative_look_liro` | `1` | `1`=启用 BIONZ X 4 管线 LIRO 硬件色彩引擎（支持 12 槽 + PrFILE2 `A:/` 12 目录多滤镜包）；`0`=回退 PP |
| `creative_look_pp` | `1` | `1`=在 LIRO 关闭时将五代 Creative Look (`FL`/`VV2`/`IN`/`SH`) 合成至四代硬件 Picture Profile (`0x4066` 54B) |
| `ui60_touch_opt` | `1` | `1`=启用 60Hz UI 锁相环与单击直达触控（重启生效） |
| `touch_fullscreen` | `1` | `1`=通过 `SetResourceTpMode(0)` 与底层 `touch_rect_tbl` 实时解除屏幕边缘触控死区（配合 Cokee「触摸校准」可做四角微调） |
| `anti_flicker` | `0` | `1`=强制防闪烁开启 (`PID 0x4116=1`) |
| `disp_histogram` | `1` | `1`=默认开启 DISP 实时直方图 (`BKID 0x02cf0cb0=0`) |
| `unlock_emount` | `1` | `1`=白名单解锁 E 卡口快门类型 (`PRM 0x0bd`) 与镜头卡口 (`PRM 0x235`) |
| `lens_comp_auto` | `0` | `1`=在 `0x4074` 中强制镜头阴影/色差/畸变补偿为自动 (`0x40a1..a3=1`) |
| `allow_in_camera_format` | `1` | `1`=允许桥接机内格式化 (`Fsys_FormatV2`，仅放行 A 盘并带安全护栏) |
| `hdmi_clean_output` | `0` | `1`=默认干净 HDMI 输出 (`BKID 0x02cf049a=0`) |
| `hide_iem_nag` | `1` | `1`=抑制 Creators' / Imaging Edge Mobile 提示弹窗 |
| `oobe_on_fresh_kv` | `1` | `1`=启动时 `/setting/astra/g5_backup.kv` 不存在则显示五代开机向导（OOBE，禁用自动跳过并在向导屏置位 UI 就绪）；`0`=始终按原逻辑自动跳过向导 |
| `auto_export_logs` | `1` | `1`=开机同步 SD 卡时自动拷出 `version.txt`/`boot*.log`/`crash*` 到 `/ASTRA/logs/` |

> **注**：WBI 热启动镜像写入（`make_wbi`）已排期延后至录像等核心闭环完成后再统一联调，日常测试请勿手动触发。

### 5.1 SD 卡危险功能开关（safe gate，防变砖）

4 代原厂 UI 已被删除，`ASTRA_FALLBACK` 的“回退四代 UI”路径无效（回退了也是黑屏）。
为防止新功能早期崩溃导致无限重启，容易崩溃的实验性功能改为 **SD 卡开关**控制：

- 开关文件：**`/mnt/sd/ASTRA/cfg/risky_on`**（空文件即可，存在=开）
- 存在 → 加载：Cokee MyMenu 标题钩子（`g4menu_install_hooks`）、OOBE 放行（`g5_should_allow_fresh_kv_oobe`）
- 不存在 / **拔掉 SD 卡** → 安全模式：跳过上述功能，并**复位 `/setting/astra/fail_v2` 计数**继续启动 5 代
- 若开了开关后崩溃：拔掉 SD 卡开机即可安全启动（不会卡在 fail 计数 / 无效四代回退里）

时序细节：开机 +3s 的 `Application_System_Init` 阶段内核还没枚举 SD（mount 返回 ENXIO），
所以早期的开关判定必然是 OFF；由 `real_heartbeat_thread` 在 +10s 心跳里重试
（`/dev/mmca1` 只读挂载到 `/mnt/sd`）——若读到开关文件就补装菜单钩子。
日志关键字：`ASTRA_SDGATE`。

---

## 6. 常见故障自愈指南 (Troubleshooting)

### Q1：插入电池后相机完全没反应，底盘红灯也不亮？
- **根因**：扇区 `0x2C000`（`nflasha5` 分区头部）的 `WBI1` 签名受损。
- **解法**：通过 Pico 注入进入 Fastboot 后运行：
  ```powershell
  uv run --with pyusb --with libusb-package python tools/flash/restore_wbi_auto.py
  ```

### Q2：刷机过程中报 `USBError` 或连接中断？
- **解法**：`flash_robust.py` 与 `restore_factory_pure.py` 均内置逐块断点续传。若为全量刷写中断，重新进 Fastboot 后再次运行同一命令即可续传；若在 `--diff-from` 差分刷写中途中断且不确定基准状态，请先用 `restore_factory_pure.py --fresh` 或全量刷写恢复确定基线。
