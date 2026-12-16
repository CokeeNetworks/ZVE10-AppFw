# ZVE10-AppFw

**Sony ZV-E10 (Gen 4) × Gen 5 ASTRA Open Firmware Enhancement Project**

[简体中文](README.md) | **English** | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

> **CokeeNetworks/ZVE10-AppFw** is a community-maintained open firmware engineering repository for porting the **Sony ZV-1M2 (Gen 5 ASTRA)** touch menu UI and full interaction stack onto **Sony ZV-E10 (Gen 4)** hardware. Continued independently under GNU GPLv3 from upstream [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public), it focuses on cross-generation protocol reverse engineering, real-hardware stability, and daily camera usability.

<p>
  <img src="https://img.shields.io/badge/Audience-Developers%20Only-critical" height="20" alt="Audience: Developers Only">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" height="20" alt="License: GPLv3"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/stargazers"><img src="https://img.shields.io/github/stars/CokeeNetworks/ZVE10-AppFw?style=flat" height="20" alt="GitHub Stars"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/issues"><img src="https://img.shields.io/github/issues/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Issues"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/pulls"><img src="https://img.shields.io/github/issues-pr/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Pull Requests"></a>
  <a href="#sponsor"><img src="https://img.shields.io/badge/Sponsor-Support%20Dev-ff69b4?logo=githubsponsors&logoColor=white" height="20" alt="Sponsor"></a>
</p>

> [!CAUTION]
> **Developers Only · Do NOT Flash by End Users (Anti-Brick Warning)**
> This project is an active experimental R&D codebase **intended strictly for developers** experienced in embedded Linux, ARM reverse engineering, Fastboot/UART hardware debugging, and brick recovery. **End users must NOT build or flash firmware onto physical cameras**—mismatched partition baselines, unreset protection counters, or accidental writes to sector `0x2C000` (`WBI1`) on `nflasha5` can hard-brick the device.

> [!WARNING]
> **Copyright, Disclaimers & Current Limitations**
> 1. **Zero Proprietary Firmware Distribution**: This repository **does NOT contain** any Sony proprietary firmware, partition dumps, shared libraries, or UI assets (`appFw.so`, `libObj.so`, `nflasha15.bin`, etc.). Developers must extract baseline files from legally owned cameras or official updates into the local `firmware/` directory (ignored by `.gitignore`).
> 2. **Bundled Non-Sony Flashing Helpers**: Only non-Sony low-level payloads (`tools/flash/stage2.bin`, `tools/flash/stage2_turbo_cmd25.bin`, `tools/flash/hardware/fastboot_zve10.bin`) and open-source `pmca` components are bundled (see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
> 3. **Known Capability Boundaries (Creative Looks & User LUTs)**:
>    - **Creative Looks / Filters (`FL`, `VV2`, `IN`, `SH`, etc.)**: Now automatically synthesized onto Gen 4 hardware Picture Profile (`PID 0x4066` 54B) when `creative_look_pp=1` (enabled by default); native Gen 5 ISP lookup tables are not directly wired (for LUT-based bridging see [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge)).
>    - **Custom User LUTs**: Require external training/generation workflows via [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware).
> 4. **Mandatory Pre-Flash Backup**: Always dump full factory backups of `nflasha15.bin` (`/usr`) and `nflasha5.bin` (`WBI1`) before any write operation, and obey the `0x2C000` lockout rules.

---

## Real-Hardware Showcase (Still / Movie UI & Touch Demo)

| Real-Hardware Still Shooting Touch UI | Real-Hardware Movie & CineVlog Touch UI | Real-Hardware Touch Playback (`Zoom I/O`) |
| :---: | :---: | :---: |
| ![Real-Hardware Still Shooting Touch UI](docs/assets/demo-shooting-still.jpg) | ![Real-Hardware Movie and CineVlog Touch UI](docs/assets/demo-shooting-movie.jpg) | ![Real-Hardware Touch Playback and Zoom](docs/assets/demo-playback-touch.jpg) |

**Real-Hardware Touch Interaction Demo (9-Grid Gallery → Touch Zoom & Pan → Still Shooting UI → Photo Swiping):**

<p align="center">
  <img src="docs/assets/demo-real-touch.gif" width="480" alt="ZV-E10 Real-Hardware Touch Interaction Demo"><br>
  <sub>Full-resolution MP4 with audio: <a href="docs/assets/demo-real-touch.mp4"><code>docs/assets/demo-real-touch.mp4</code></a></sub>
</p>

---

## Hardware Verification Matrix & Engineering Roadmap

| Subsystem | Status | Implementation & Verification Notes |
| :--- | :--- | :--- |
| **Still-Mode Boot + New Touch UI** | ✅ Verified | `0x01d6eb5a` branch patch + `0x02cf1111` clamp forces Still mode on boot; touch & vertical menu stable |
| **Still Capture to SD (`DSC*.JPG`)** | ✅ Verified | Fixed `osal_msg_size` pool-bucket `>=` check and `NID 0x1006` Gen4→Gen5 `+0x20 B` alignment (`mpr_err = 0`) |
| **Manual Lens Shutter Release** | ✅ Verified | `CamUserIf` `0x4074` in-place protocol rewrite + `0x4085 = 1` manual lens shutter unlock |
| **Exposure / ISO / VDF / DISP & Histogram** | ✅ Verified | VDF passthrough with zero timeouts; exposure controls, half-press, `DISP_MODE_OPTION` mask & DISP live histogram (`0x02cf0cb0`) active |
| **Cont. Shooting `Hi` Crash Fix & `Hi+` (11fps)** | ✅ Fixed / Testing | Sanitizes `PID 0x401b` stacked-CMOS `cap_mode=0x21` → `0x01` (prevents ZV-E10 hard reset after 2 frames); `cont_hi_plus=1` maps menu `Hi` to `Hi+` (11fps) |
| **Still Photo Playback** | ✅ Verified | 6000×4000 decoding verified; extra swipe-thumbnail DMM pool remaps isolated to a separate branch to protect playback stability |
| **Gen 5 `0x02cf` Isolated Settings KV** | ✅ Integrated | Atomic CRC32 KV store at `/setting/astra/g5_backup.kv` (`GBK5`) with 500ms async debounce coalesce (**never touches stock `BACKUP.BIN`**) |
| **SD Hot-Config (`astra.ini`) & Auto Log Export** | ✅ Integrated | 26 runtime keys synced via `/ASTRA/astra.ini` (`efcs`, `silent_shutter`, `cont_hi_plus`, `anti_flicker`, `oobe_on_fresh_kv`, etc.) + auto export `/log/astra/*` to `/ASTRA/logs/` |
| **Creative Look PP / Vlog Keys / Selfie / E-Mount** | ✅ Integrated | `FL`/`VV2`/`IN`/`SH` → `0x4066` 54B hardware PP, top Still/Movie/S&Q & W/T zoom, 180° selfie OSD XOR, E-mount shutter/lens unlock & lens comp auto (`0x40a1..a3`) |
| **System Beep / Shutter Sound & Theme Overlay** | ✅ Integrated | `GOT[fopen]` remaps `/usr/share/avsystemsound/*.bin` → `Dslr_Emnt_*.bin`; `apply_theme_overlay.py` handles lossless overlay & `--revert` |
| **In-Camera Format, UVC/HDMI & IEM Suppression** | ✅ Integrated | Bridged `Fsys_FormatV2` (drive A safety guard), USB UVC/UAC streaming, Micro-HDMI jack sync, Clean HDMI (`hdmi_clean_output`), and IEM nag suppression |
| **Movie Recording & Clip Combine (`C*.MP4`)** | ✅ Verified | Isolated Gen 5 `0x02f9` Backup subsystem, adapted Gen 4 `0x18 B` `AudioInfo` stride (fixes `err=0xb`), and bridged `Fsys_Combine` via PrFILE2 `pf2_combine` (`f9b76a5`) |
| **WBI Warm-Boot Image Write** | ⏸️ Deferred | Scheduled after core recording closure (`nflasha5` `WBI1` warm-boot validation on hold) |
| **Custom Skins / Color Workflows / 5GHz Wi-Fi & FTP** | 🔭 Long-Term Vision | Planned milestones once core recording, playback, persistence, and power-off closures are completed |

---

## Cross-Generation Bridge Architecture

```mermaid
flowchart TB
    subgraph G5["Gen 5 ASTRA Userland (Same-Hash Symbol Isolation)"]
        AppFw["appFw.so (ZV-1M2 UI / Sequence Engine)"]
        LibMp5["libmp5.so / libOb5.so / libFsys5.so"]
    end

    subgraph Shim["Cross-Gen Bootloader & Runtime Shim (src/)"]
        Loader["appFwBoot_g4host.c\n16 MB Stack Coordinator · GOT/IPC Router"]
        Targets["target_qemu / target_real\nQEMU & Real-Device Platform Adapters"]
        CoreCfg["core_hook (W^X) / astra_config (astra.ini)"]
        Bridges["Modular Protocol Bridges\nipc / isp / optics / input / media(fsys,dmm,avbbc) / backup / usb"]
        ObjShim["libObjShim.S\nMinimal Compatibility Stubs"]
    end

    subgraph G4["Gen 4 Native Host & Hardware Chassis (ZV-E10)"]
        Host["im.elf (Relay) · libObj.so · libmpr.so"]
        Drivers["libInfraSKD.so · libInfraLensCommunicator.so · /sabin/"]
    end

    AppFw --> Loader
    LibMp5 --> Loader
    Loader --> Targets
    Loader --> CoreCfg
    Loader --> Bridges
    AppFw --> ObjShim
    Bridges --> Host
    Targets --> Host
    ObjShim --> Host
    Host --> Drivers
```

### Core Source Modules ([src/](src/))

| File | Responsibility |
| :--- | :--- |
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | Main shim coordinator (<5,500 lines): spawns a **16 MB dedicated stack thread**, installs GOT/IPC hooks, and dispatches to bridge submodules |
| [src/g4host_target_qemu.h](src/g4host_target_qemu.h) / [src/g4host_target_real.h](src/g4host_target_real.h) | Platform adapters: QEMU software rasterizer / UART input vs real-device `g4_handoff_real_device` display/WDT/WBI/log handling |
| [src/g4host_core_hook.h](src/g4host_core_hook.h) | Single-page W^X trampoline arena, Thumb-2 instruction/PC-rel validator, and `dl_iterate_phdr` module base cache |
| [src/g4host_astra_config.h](src/g4host_astra_config.h) | 26-key `/ASTRA/astra.ini` hot-config parser (`efcs`, `silent_shutter`, `cont_hi_plus`, `oobe_on_fresh_kv`, etc.), SD sync & auto log export |
| [src/g4host_bridge_ipc.h](src/g4host_bridge_ipc.h) | `CamUserIf` IPC rewriters: `0x4074`, `0x4049` (no-lens lock), `0x401b`/`0x400e` (`Hi` burst fix & `Hi+`), `0x1006`, `0x2040`, `0x204e` |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) | ISP/color-mode mapping, Creative Look (`FL`/`VV2`/`IN`/`SH`) → `0x4066` 54B Picture Profile synthesis & boot-still patch |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF, E-mount shutter/lens-mount unlock (PRM `0x0bd`/`0x235`), and `libMWF.so` shadow-inheritance bridge |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) | Vlog top Still/Movie/S&Q key & W/T zoom, 180° selfie OSD XOR, touch-wake guard, `osal_msg_size` & 100-frame health reset (merged `sched`) |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | Core media dispatcher & inflight `mpr` lock tracker; split submodules [fsys](src/g4host_bridge_fsys.h) (`Fsys_FormatV2`), [dmm](src/g4host_bridge_dmm.h), [avbbc](src/g4host_bridge_avbbc.h) |
| [src/g4host_bridge_backup.h](src/g4host_bridge_backup.h) | Isolated Gen 5 `0x02cf` KV store (`GBK5` + CRC32 + 500ms async debounce coalesce, DISP histogram / Clean HDMI / IEM virtual defaults) |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB MSC / PTP / UVC streaming bridge, ConflictLock wait, key cache & Micro-HDMI hotplug sync |
| [src/libObjShim.S](src/libObjShim.S) | Minimal ELF compatibility stub library exporting essential missing Gen 5 entrypoints |
| [src/test_bridge_media.c](src/test_bridge_media.c) | Standalone host C unit test suite (51 test cases covering IPC, config, DMM, KV, sound remapping, burst fix, etc.) |

---

## Repository Layout

```text
ZVE10-AppFw/
├── src/                      # C/ASM runtime shims, protocol bridge headers, and host unit tests
├── tools/
│   ├── build/                # Input preparation, same-hash ELF symbol renaming, patches, theme overlay & ext2 packaging
│   ├── diag/                 # Boot log analyzer & diagnostics
│   ├── qemu/                 # QEMU (-M zve10) initramfs builder, soft-rasterizer, and Web touch console
│   └── flash/                # camtool (Jiritsu/MSC), toolkit_fastboot, WBI1-safe differential flasher & recovery
├── tests/                    # Python regression, config smoke & build/flash unit tests
├── manifests/                # Deterministic build manifests (prod_image_manifest.json, rename_plan.json, etc.)
├── docs/                     # Architecture diagrams, engineering axioms, extraction, QEMU & flashing guides
│   └── assets/               # Real-hardware photos, QEMU screencast, and maintainer sponsor QR codes
├── .agents/skills/           # 4 standardized AI agent skills (overview, QEMU, porting, RE methodology)
├── LICENSE                   # GNU General Public License v3.0
├── CITATION.cff              # Citation metadata & upstream attribution
└── THIRD_PARTY_NOTICES.md    # Third-party open-source components & non-Sony helper notices
```

---

## Quickstart (Developer Workflow)

### Prerequisites & Upstream Credits

| Resource / Component | Upstream Source | Local Convention / Role |
| :--- | :--- | :--- |
| **ZV-E10 2.03 Firmware Update** | [Sony Official Downloads](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | User-supplied `Update_ZVE10V203.dmg` (`nflasha15.bin` baseline) |
| **Sony Linux Kernel Source** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz` (for building the QEMU kernel) |
| **QEMU 11.1.2 & Toolchain** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | Required for `-M zve10` QEMU emulation |
| **Host Toolchain** | [`uv`](https://docs.astral.sh/uv/) (auto-fetches `ziglang`, `pyelftools`, `pyusb`, etc.) | Host `uv` + WSL2 (`e2fsck` / `debugfs` / QEMU) |
| **Original Port Upstream** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | Original GPLv3 base repository this project continues from |
| **USB & Camtool Suite** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC online debugging & patching (`tools/flash/camtool/`) |
| **Fastboot Flasher Upstream** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse flashing & Darwin `0x16` keepalive (`tools/flash/toolkit_fastboot/`) |
| **QEMU / RE / LUT Research** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` machine model, firmware unpacking, User LUTs & Creative Look bridging |

### Step 1: Prepare Firmware Inputs

Follow [docs/firmware-extraction.md](docs/firmware-extraction.md) to populate local baselines under `firmware/`, then run:

```powershell
uv run python tools/build/prepare_inputs.py `
  --gen4-image firmware/backup/nflasha15.bin `
  --gen5-root <path_to_unpacked_ZV1M2>
```

### Step 2: Patch Libraries & Cross-Compile Shims

```powershell
# 1. Gen 4 host preprocessing (im.elf relay + libMWF shadow + libIMDB trim; libObj.so stays factory-intact)
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump

# 2. Gen 5 SONAME rewrite & same-hash symbol isolation
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py

# 3. Cross-compile stub & bootloader shim (e_flags=0x05000002, GLIBC<=2.4)
uv run --with ziglang python tools/build/build_libobjshim.py
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
# For production real-device release builds without IPC probe logging overhead:
# uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe
```

### Step 3A: Run Host Unit Tests (No Proprietary Binaries Needed)

Verify all 47 C unit tests and the Python smoke/regression suite locally without proprietary binaries:

```bash
gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media
uv run --with pytest pytest tests -q
```

### Step 3B: Verify Menu & Touch in QEMU (`-M zve10`) Web UI

After preparing the QEMU workspace per [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) (defaults to `~/zve10-qemu/work`, overridable via `ZVE10_QEMU_WORK`):

```powershell
wsl -e bash tools/qemu/prepare_astra_qemu.sh
.\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser
```

### Step 3C: Build Production Image & Flash Safely (Developers Only)

Read [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) in full before running:

```powershell
# 1. Build and validate the 300 MB ext2 production image
uv run python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin

# 2. Fingerprint check + WBI1-safe differential flash
uv run python tools/flash/check_image.py
uv run python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin `
  --diff-from firmware/backup/nflasha15.bin `
  --flash
```

---

## Documentation & AI Agent Skills

### Technical Guides *(under [docs/](docs/))*

- [docs/architecture.md](docs/architecture.md) — 4 Mermaid architecture diagrams, boot sequence & file mapping
- [docs/methodology.md](docs/methodology.md) — 4 engineering axioms & cross-generation RE methodology
- [docs/firmware-extraction.md](docs/firmware-extraction.md) — Firmware unpacking, hardware dumps & baseline hash checks
- [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) — Setting up QEMU `-M zve10`, kernel & `initramfs-ui`
- [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) — Pico UART injection, USB sandbox verification, diff flashing & brick recovery
- [docs/OPERATIONS_RUNBOOK.md](docs/OPERATIONS_RUNBOOK.md) — Daily hardware command cheatsheet & troubleshooting

### Built-in Project Skills (*[`.agents/skills/`](.agents/skills/zve10-astra-overview/SKILL.md)*)

- [`zve10-astra-overview`](.agents/skills/zve10-astra-overview/SKILL.md) — Repository overview & task router
- [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md) — QEMU builds, software rasterizer & Web touch console debugging
- [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md) — USB sandbox checks, image packaging, differential flashing & recovery
- [`zve10-astra-methodology`](.agents/skills/zve10-astra-methodology/SKILL.md) — Symbol isolation, stack analysis & crash triage methodology

---

## Contributing

Contributions from developers working on Sony camera reverse engineering, embedded ARM Linux, and driver bridging are warmly welcome:

- **Bug Reports & Roadmap Tracking**: [GitHub Issues](https://github.com/CokeeNetworks/ZVE10-AppFw/issues) (please include boot/UART logs and exact steps to reproduce)
- **Code & Documentation**: [GitHub Pull Requests](https://github.com/CokeeNetworks/ZVE10-AppFw/pulls)

**Before opening a PR, please ensure**:
1. Zero Sony proprietary binaries, partition dumps, or keys are committed;
2. Bridge changes under `src/` include passing host unit tests in [src/test_bridge_media.c](src/test_bridge_media.c) under `-Wall -Wextra -Werror`;
3. Changes touching NVRAM (`BACKUP.BIN`) or DMM pools are strictly isolated and verified without breaking still capture or playback.

---

## Sponsor

If this project helps your research in Sony camera reverse engineering or cross-generation firmware porting, feel free to support the maintainers (**h** & **Cokee**) to help cover real-hardware wear, test rigs, and **AI-assisted RE costs**:

| Sponsor h (WeChat) | Sponsor Cokee (WeChat) |
| :---: | :---: |
| <img src="docs/assets/sponsor-h.jpg" width="220" alt="Sponsor h"> | <img src="docs/assets/sponsor-cokee.jpg" width="220" alt="Sponsor Cokee"> |

---

## License & Attribution

All source code, build scripts, and original documentation in this repository are licensed under the **[GNU General Public License v3.0 (GPLv3)](LICENSE)**. Any derivative work, modification, or redistribution must preserve upstream attribution ([nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) and [CITATION.cff](CITATION.cff)) and release modifications under GPLv3. Third-party notices are documented in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
