# ZVE10-AppFw

**Sony ZV-E10（Gen 4）× Gen 5 ASTRA 开放固件增强项目**

**简体中文** | [English](README.en.md) | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

> **CokeeNetworks/ZVE10-AppFw** 是一个面向开发者的社区持续维护开源固件增强工程，旨在将 **Sony ZV-1M2（Gen 5 ASTRA）** 的新版触控菜单 UI 与全套交互框架移植到 **Sony ZV-E10（Gen 4）** 硬件平台。本项目基于上游开源仓库 [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)（GNU GPLv3）独立演进，持续推进跨代协议逆向、真机稳定性修复与日常可用性增强。

<p>
  <img src="https://img.shields.io/badge/Audience-Developers%20Only-critical" height="20" alt="Audience: Developers Only">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" height="20" alt="License: GPLv3"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/stargazers"><img src="https://img.shields.io/github/stars/CokeeNetworks/ZVE10-AppFw?style=flat" height="20" alt="GitHub Stars"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/issues"><img src="https://img.shields.io/github/issues/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Issues"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/pulls"><img src="https://img.shields.io/github/issues-pr/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Pull Requests"></a>
  <a href="#赞助支持"><img src="https://img.shields.io/badge/Sponsor-Support%20Dev-ff69b4?logo=githubsponsors&logoColor=white" height="20" alt="Sponsor"></a>
</p>

> [!CAUTION]
> **仅面向开发者 · 严禁普通用户直接刷入（防变砖红线）**
> 本项目目前处于实验性工程研发阶段，**仅面向具备嵌入式 Linux、ARM 逆向、Fastboot/UART 硬件调试与救砖能力的开发者**。**严禁普通用户直接编译或向真机刷入固件**——分区基线不匹配、未复位保护计数或误写 `nflasha5` 的 `0x2C000` (`WBI1`) 扇区均会导致相机无法启动（硬变砖）。

> [!WARNING]
> **版权、免责与当前能力边界声明**
> 1. **零专有固件分发**：本仓库**不包含**任何索尼专有固件、分区镜像、共享库或 UI 资源（`appFw.so`、`libObj.so`、`nflasha15.bin` 等）。开发者需自行从合法拥有的设备或官方升级包提取基线至本地 `firmware/` 目录（已由 `.gitignore` 忽略）。
> 2. **保留非索尼开源/刷机载荷**：仓库仅包含非索尼的底层 Fastboot 刷机载荷（`tools/flash/stage2.bin`、`tools/flash/stage2_turbo_cmd25.bin`、`tools/flash/hardware/fastboot_zve10.bin`）与开源 `pmca` 组件（详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)）。
> 3. **已知功能边界（创意外观 / 自定义 LUT）**：
>    - **创意外观（`FL`、`VV` 等）**：目前仅 UI 菜单可展示，底层 ISP 查找表与渲染管线尚未打通，需开发者自行提取适配（参考：[751K/sony-look-bridge](https://github.com/751K/sony-look-bridge)）。
>    - **自定义 User LUT**：需配合 [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) 的流程进行训练与生成。
> 4. **刷机前置备份**：执行任何真机写操作前，必须完整备份原厂 `nflasha15.bin`（`/usr`）与 `nflasha5.bin`（`WBI1`），并严格遵守 `0x2C000` 扇区保护规程。

---

## 真机实拍展示（拍照 / 录像 UI & 触控交互演示）

| 真机静态拍照触控主界面 | 真机录像 / CineVlog 触控界面 | 真机相册回放与触控缩放 (`Zoom I/O`) |
| :---: | :---: | :---: |
| ![真机静态拍照触控主界面](docs/assets/demo-shooting-still.jpg) | ![真机录像与 CineVlog 触控界面](docs/assets/demo-shooting-movie.jpg) | ![真机相册回放与触控缩放](docs/assets/demo-playback-touch.jpg) |

**真机触控交互实录（9 宫格相册点选 → 双击/手势缩放平移 → 拍照主界面 → 滑动切图）：**

<p align="center">
  <img src="docs/assets/demo-real-touch.gif" width="480" alt="ZV-E10 真机触控交互演示动图"><br>
  <sub>完整原画带音频演示视频：<a href="docs/assets/demo-real-touch.mp4"><code>docs/assets/demo-real-touch.mp4</code></a></sub>
</p>

---

## 真机功能矩阵与工程路线图

| 功能模块 | 当前状态 | 技术实现与关键结论 |
| :--- | :--- | :--- |
| **开机直入静态拍照 + 新触控 UI** | ✅ 真机已验证 | 通过 `0x01d6eb5a` 启动分支补丁与 `0x02cf1111` 钳位直入拍照模式，触控与竖向菜单稳定运行 |
| **静态拍照存盘（`DSC*.JPG`）** | ✅ 真机已验证 | 修复 `osal_msg_size` 池桶 `>=` 判据与 `NID 0x1006` Gen4→Gen5 `+0x20 B` 对齐偏移，`mpr::RecordStill` 返回 `mpr_err = 0` |
| **手动镜头无镜头释放快门** | ✅ 真机已验证 | `CamUserIf` 消息 `0x4074` 原地协议重写 + `0x4085 = 1` 解锁无镜头快门释放 |
| **曝光 / ISO / VDF / DISP 联锁** | ✅ 真机已验证 | VDF 透传无超时，曝光三要素、半按快门与 `DISP_MODE_OPTION` 掩码正常联锁（`FL`/`VV` 渲染见上方边界声明） |
| **静态照片回放预览** | ✅ 真机已验证 | `6000×4000` 正常打开；部分滑动缩略图 DMM 池将在独立分支逐项验证，避免破坏主回放 |
| **五代 `0x02cf` 隔离设置持久化** | 🧪 PR #4 实测中 | 在 `/setting/astra/g5_backup.kv` 实现 `GBK5` + CRC32 写透原子落盘（**绝不触碰原厂 `BACKUP.BIN`**） |
| **全系统提示音 / 快门音** | 🧪 PR #4 实测中 | 挂钩 `appFw.so GOT[fopen]`（`0x0377ad38`），将 `/usr/share/avsystemsound/*.bin` 映射至 `Dslr_Emnt_*.bin` |
| **视频录制收尾 / 视频回放 / 关机断电** | 🚧 研发攻坚中 | 推进 `MprIfMcmd::RecSubCmd` / `AVBBC Enc*` 编码桥接、`MprIfMcmd::Play` 命令式播放与 `sen.elf` ↔ PMIC 断电通道 |
| **自定义皮肤 / HNCS 色彩 / 5GHz Wi-Fi & FTP** | 🔭 长期演进目标 | 在基础拍照/录像/设置/电源闭环完成后逐步推进UI 皮肤定制、色彩工作流与无线传图增强 |

---

## 跨代运行时桥接架构

```mermaid
flowchart TB
    subgraph G5["Gen 5 ASTRA 用户态（等长同 Hash 符号隔离）"]
        AppFw["appFw.so (ZV-1M2 UI / 序列引擎)"]
        LibMp5["libmp5.so / libOb5.so / libFsys5.so"]
    end

    subgraph Shim["跨代引导与运行时垫片 (src/)"]
        Loader["appFwBoot_g4host.c\n16 MB 专属栈加载器 · GOT/IPC 总线路由"]
        Bridges["模块化协议桥接层\nisp / optics / input / media / backup / usb / sched"]
        ObjShim["libObjShim.S\n最小兼容性符号桩"]
    end

    subgraph G4["Gen 4 原生宿主与硬件底盘 (ZV-E10)"]
        Host["im.elf (后台接力) · libObj.so · libmpr.so"]
        Drivers["libInfraSKD.so · libInfraLensCommunicator.so · /sabin/"]
    end

    AppFw --> Loader
    LibMp5 --> Loader
    Loader --> Bridges
    AppFw --> ObjShim
    Bridges --> Host
    ObjShim --> Host
    Host --> Drivers
```

### 核心源码模块（[src/](src/)）

| 文件 | 职责说明 |
| :--- | :--- |
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | 核心引导垫片：创建 **16 MB 专属栈线程**（规避 2,730 个 `.init_array` 构造函数栈溢出）、安装 GOT/IPC 钩子、执行 `g4_handoff_real_device` 显存/硬件交接 |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) | ISP、曝光参数、`NID 0x1006` 拍照载荷对齐、`0x4074` 原地协议改写与开机强制拍照分支补丁 |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF、光学与 MWF 影子继承桥接，兼顾带触点 E 卡口镜头与纯手动镜头 |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) | 物理按键（半按快门/REC/菜单）与 Gen 4 原生触控坐标（`0x026c`）协议映射 |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | DMM/DCF 媒体探测、AVBBC 音视频诊断、`avsystemsound` `fopen` 音效路径桥接与 `MprIfMcmd` 接口探测 |
| `src/g4host_bridge_backup.h` *(PR #4)* | 五代 `0x02cf` 设置隔离 KV 持久化层（`GBK5` + CRC32 + `fsync` + 写透落盘，严禁污染四代 `BACKUP.BIN`） |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB 连接与 PTP/MTP 协议跨代兼容桥接 |
| [src/g4host_bridge_sched.h](src/g4host_bridge_sched.h) | 线程调度与 `osal_msg_size` 池桶消息兼容辅助 |
| [src/libObjShim.S](src/libObjShim.S) | 提供五代依赖的最小 ELF 符号兼容桩（仅导出必要入口） |
| [src/test_bridge_media.c](src/test_bridge_media.c) | 无专有依赖的宿主机 C 单元测试套件（验证 IPC 载荷改写、DMM 保护、音效路径映射等核心逻辑） |

---

## 仓库目录结构

```text
ZVE10-AppFw/
├── src/                      # C/ASM 运行时垫片、跨代桥接头文件与宿主机单元测试
├── tools/
│   ├── build/                # 输入准备、等长同 Hash 符号重命名、补丁与 300 MB ext2 打包校验
│   ├── qemu/                 # QEMU (-M zve10) initramfs 打包、软光栅与 Web 触控控制台
│   └── flash/                # camtool (Jiritsu/MSC)、toolkit_fastboot、WBI1 保护差量刷写与救砖工具
├── manifests/                # prod_image_manifest.json、rename_plan.json 等确定性清单
├── docs/                     # 架构图、工程公理、固件提取、QEMU 搭建与真机刷写手册
│   └── assets/               # 真机截图、QEMU 录屏与赞助二维码
├── .agents/skills/           # 4 套标准化 AI 协作 Skill（总览/QEMU/移植/逆向方法论）
├── LICENSE                   # GNU General Public License v3.0
├── CITATION.cff              # 学术与工程引用元数据
└── THIRD_PARTY_NOTICES.md    # 第三方开源组件与刷机载荷声明
```

---

## 快速开始（开发者工作流）

### 前置依赖与开源致谢

| 资源 / 组件 | 来源 / 上游项目 | 本地约定 / 用途说明 |
| :--- | :--- | :--- |
| **ZV-E10 2.03 官方固件** | [Sony 官方下载](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | 自备 `Update_ZVE10V203.dmg` 提取 `nflasha15.bin` |
| **Sony Linux 内核源码** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz`（用于 QEMU 内核编译） |
| **QEMU 11.1.2 & 工具链** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | 用于 `-M zve10` 仿真环境 |
| **宿主机基础工具链** | [`uv`](https://docs.astral.sh/uv/)（自动拉取 `ziglang`、`pyelftools`、`pyusb` 等） | 宿主机安装 `uv` 与 WSL2（用于 `e2fsck`/`debugfs`/QEMU） |
| **基础移植上游** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | 本仓库的原始开源上游基础（GPLv3） |
| **USB / Camtool 套件** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC 在线调试与补丁注入（已集成至 `tools/flash/camtool/`） |
| **Fastboot 刷写架构** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse 刷写与 Darwin `0x16` 保活（集成至 `tools/flash/toolkit_fastboot/`） |
| **QEMU / 逆向 / LUT 参考** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` 机器模型、固件解包、自定义 LUT 与创意外观桥接研究 |

### Step 1：准备基线固件输入

按 [docs/firmware-extraction.md](docs/firmware-extraction.md) 从个人真机备份或官方安装包提取文件至本地 `firmware/` 后运行：

```powershell
uv run python tools/build/prepare_inputs.py `
  --gen4-image firmware/backup/nflasha15.bin `
  --gen5-root <你的_ZV1M2_解包根目录>
```

### Step 2：预处理宿主库与交叉编译垫片

```powershell
# 1. 四代宿主预处理（im.elf 后台接力 + libMWF 影子继承 + libIMDB 裁剪）
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/patch_libobj.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump

# 2. 五代库 SONAME 改写与等长同 Hash 符号隔离
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py

# 3. 交叉编译桩库与跨代引导垫片 (e_flags=0x05000002, GLIBC<=2.4)
uv run --with ziglang python tools/build/build_libobjshim.py
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
```

### Step 3A：运行宿主机单元测试（零专有固件依赖）

无需任何索尼二进制即可在 Linux / WSL2 / MSYS2 环境验证桥接逻辑：

```bash
gcc -Wall -Wextra -Werror -O2 src/test_bridge_media.c -o /tmp/test_bridge_media && /tmp/test_bridge_media
```

### Step 3B：QEMU (`-M zve10`) Web UI 仿真验证

按 [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) 配置好仿真环境（默认位于 `~/zve10-qemu/work`，可通过 `ZVE10_QEMU_WORK` 覆盖）：

```powershell
wsl -e bash tools/qemu/prepare_astra_qemu.sh
.\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser
```

### Step 3C：生成生产镜像并安全差量刷入（仅限开发者）

刷机前务必精读 [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md)：

```powershell
# 1. 打包并校验 300 MB ext2 生产镜像
uv run python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin

# 2. 指纹核对 + 保护 0x2C000 (WBI1) 的差量刷入
uv run python tools/flash/check_image.py
uv run python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin `
  --diff-from firmware/backup/nflasha15.bin `
  --flash
```

---

## 文档与 AI Skills 索引

### 工程文档（[docs/](docs/)）

- [docs/architecture.md](docs/architecture.md) —— 4 张系统架构图、加载时序与关键文件映射
- [docs/methodology.md](docs/methodology.md) —— 跨代移植四大工程公理与逆向定位方法论
- [docs/firmware-extraction.md](docs/firmware-extraction.md) —— 官方固件解包、真机备份与基线哈希核对
- [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) —— QEMU `-M zve10`、内核与 `initramfs-ui` 搭建教程
- [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) —— Pico 串口注入、USB 沙盒验证、差量刷写与救砖规程
- [docs/OPERATIONS_RUNBOOK.md](docs/OPERATIONS_RUNBOOK.md) —— 真机日常开发命令速查表与常见问题排查

### 内置 AI Agent Skills（[`.agents/skills/`](.agents/skills/zve10-astra-overview/SKILL.md)）

- [`zve10-astra-overview`](.agents/skills/zve10-astra-overview/SKILL.md) —— 仓库结构总览与任务路由入口
- [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md) —— QEMU 仿真构建、软光栅与 Web 触控控制台调试
- [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md) —— USB 沙盒预检、生产镜像构建、差量刷写与救砖
- [`zve10-astra-methodology`](.agents/skills/zve10-astra-methodology/SKILL.md) —— 跨代符号隔离、栈帧分析与崩溃定位方法论

---

## 参与贡献与协作

欢迎所有从事索尼微单逆向、嵌入式 ARM 与跨代驱动移植的开发者参与协作：

- **问题反馈与任务追踪**：[GitHub Issues](https://github.com/CokeeNetworks/ZVE10-AppFw/issues)（请尽量附带真机串口/启动日志与复现步骤）
- **提交代码**：[GitHub Pull Requests](https://github.com/CokeeNetworks/ZVE10-AppFw/pulls)

**提交 PR 前请确认遵守以下工程规范**：
1. 严禁提交任何索尼专有二进制、固件碎片或解密密钥；
2. 对 `src/` 桥接代码的修改须附带并通过 [src/test_bridge_media.c](src/test_bridge_media.c) 宿主机单测（`-Wall -Wextra -Werror`）；
3. 任何涉及 NVRAM（`BACKUP.BIN`）或高风险 DMM 重映射的改动，必须先经独立验证并提供隔离兜底方案。

---

## 赞助支持

如果本项目为你研究索尼相机逆向或跨代固件移植提供了帮助，欢迎通过微信赞赏码支持开发维护团队（**h** 与 **Cokee**），以持续覆盖真机损耗、硬件调试设备与 **AI 辅助逆向开销**：

| h 的赞赏码 | Cokee 的赞赏码 |
| :---: | :---: |
| <img src="docs/assets/sponsor-h.jpg" width="220" alt="h 的赞赏码"> | <img src="docs/assets/sponsor-cokee.jpg" width="220" alt="Cokee 的赞赏码"> |

---

## 开源协议与署名（License）

本仓库中的所有源码、构建脚本与原创文档均以 **[GNU General Public License v3.0 (GPLv3)](LICENSE)** 协议开源。任何基于本项目的二次开发、修改或分发行为，均须保留原始版权与上游仓库出处署名（[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) 及 [CITATION.cff](CITATION.cff)），并以相同的 GPLv3 协议公开衍生作品源码；第三方组件版权详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
