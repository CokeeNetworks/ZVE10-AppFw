# ZVE10-AppFw

**Sony ZV-E10 (Gen 4) × Gen 5 ASTRA Open Firmware Enhancement Project**

[简体中文](README.md) | **English** | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md) | [Changelog](CHANGELOG.md)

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
>    - **Creative Looks (`FL`, `VV2`, `IN`, `SH`, `BW`, `SE`, etc.) & Film Grain**: Now powered primarily by Gen 4 LIRO hardware 4-pipeline injection (`creative_look_liro=1` by default, with real-time BW matrix sync, 128-frame sleep self-healing, and YAP 5-level hardware grain `yap_grain`), plus Picture Profile (`PID 0x4066` 54B, `creative_look_pp=1`) as fallback. Custom `.zplook` packages are supported (for extended LUT research see [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge)).
>    - **Custom User LUTs**: Can be generated as `.zplook` packages or paired with external LUT training/generation workflows via [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware).
> 4. **Mandatory Pre-Flash Backup**: Always dump full factory backups of `nflasha15.bin` (`/usr`) and `nflasha5.bin` (`WBI1`) before any write operation, and obey the `0x2C000` lockout rules.

> [!TIP]
> **Astra Flasher Cross-Platform Desktop Utility & Local Firmware Builder (Recommended)**
> - **Native Windows / macOS / Linux Desktop App** ([tools/flasher_rs/](tools/flasher_rs/README.md) · [GitHub Releases](https://github.com/CokeeNetworks/ZVE10-AppFw/releases)): Pure Rust zero-dependency builds (Windows x64 `.exe`, macOS Universal `.app`, Linux x64 `.tar.gz`; no Python, zero proprietary Sony files), launches in Offline Safe Mode with a mandatory disclaimer & built-in guide; supports **cross-platform multi-NIC/ARP Wi-Fi camera IP discovery**, wired Fastboot (with built-in Pico UART injector), and USB normal-boot agent deployment; **one-click build environment self-check (`--env-check`)** & **local PC one-click firmware pull & build** (from GitHub URL or local folder / `.zip` / `.so`, featuring a built-in pure-Rust `ext2` injector that builds `e2fsck -fn`-clean 300 MiB images without WSL); factory backups, standalone WBI1 restore & **clear WBI1 first 512 bytes** (triple-confirmed + readback verified); and **one-click app + camera log export to `.zip`**.
> - **Cross-Platform Local Web UI** ([Guide (Chinese)](docs/astra-flasher-guide.md)): Run `python -IB tools/flasher/app.py` from the repository root (Python 3.10+).
> - **Unified Branching**: Both firmware and flasher live together on `dev` / `main`; pushing `flasher-v*` tags triggers GitHub Actions to publish Windows, macOS Universal, and Linux builds together.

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
| **Cont. Shooting `Hi` Crash Fix & `Hi+` (11fps)** | ✅ Verified | Sanitizes `PID 0x401b` stacked-CMOS `cap_mode=0x21` → `0x01` (prevents ZV-E10 hard reset after 2 frames); `cont_hi_plus=1` maps menu `Hi` to `Hi+` (11fps) |
| **Still Photo Playback, Swipe Glitch & 516-Photo Fix** | ✅ Verified | 6000×4000 decoding verified; fixes ~516-photo `Fsys_Lock 0x10001` crash & `0x100f` ABI (`e9ba345`), playback swipe corruption via `appFw:dmm_alloc_core` `0x64d -> 0x389(4)+0x50b3f(1)` dual-pool remap (`73c3f78`), SDF `0x0056000f` green borders, `ReceiveASync(Ex)` timeouts & `AvbbcDecChangeSpeed` |
| **Gen 5 `0x02cf` Isolated Settings KV** | ✅ Verified | Atomic CRC32 KV store at `/setting/astra/g5_backup.kv` (`GBK5`) with 500ms async debounce coalesce (**never touches stock `BACKUP.BIN`**) |
| **SD Hot-Config (`astra.ini`), Safe Mode & Log Export** | ✅ Verified | **38** runtime keys synced via `/ASTRA/astra.ini` (`efcs`, `silent_shutter`, `ui60_touch_opt`, `touch_fullscreen`, `wifi_5ghz_unlock`, `bt_debug`, `wake_orient_fix`, `yap_grain`, `lcd_cal_preset`, `oobe_on_fresh_kv`, etc.) + `ASTRA_SAFE`/`ASTRA_RESET` escape gates & auto log export |
| **LIRO Hardware Looks, PrFILE2 12-Dir Multi-Pack, `FL2`/`FL3`, YAP Grain & LCD Cal** | ✅ Verified | 4-pipeline Gen 4 LIRO hardware injection (`creative_look_liro=1`, 12 slots incl. `FL2`/`FL3`), SD multi-filter-pack switching ([g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h): **PrFILE2 `A:/` 12-dir direct scan & streaming read** for exFAT SDXC without `/mnt/sd`, `.zplook`/`.zvlook`/`.bin`/`.zpl`/`.zvl` + `*.ZPL*` 8.3 fallback, auto-paging & 10+2 slot map), BW matrix sync & 128-frame sleep self-healing, YAP 5-level grain, PP fallback & VPH rear LCD calibration |
| **60Hz UI, Full-Screen Touch, 4-Corner Calibration, HDMI Spot-Focus & Dual-Dial** | ✅ Fixed / Pending Field Retest | Physical `OFF` switch power-off verified; 60Hz UI PLL + one-tap touch (`ui60_touch_opt`), hardware edge deadzone cleared via `SetResourceTpMode(0)` + live `touch_rect_tbl` (`touch_fullscreen`, `1d3f132`), Cokee 12th item **Touch Calibration** (45s order-independent 4-corner capture, zero-center-drift border stretch, atomic `/setting/astra/dg2tp.bin`, identity `(0,0,0,0)` default), HDMI touch spot-focus IPC alignment (`PID 0x408b` dedup & `PID 0x4122` `13B->12B`), ZV-E10 dual-dial `dial_config=3` + P/A/S/M mapping, `ISO AUTO` min shutter `0x0164`, 106-item five-table menu, Vlog keys & 180° selfie OSD XOR |
| **System Sounds, Movie Rec Beep, Multi-Language & Theme Overlay** | ✅ Verified | `GOT[fopen]` remaps `/usr/share/avsystemsound/*.bin` → `Dslr_Emnt_*.bin`; **Movie Rec Start/Stop beep restored** (ADF `0x0204` `slot=5/6` zero-vol fallback `0->3` + `mpr::SetIssueEvent(0x1006/0x1007)` async audio worker fallback); 34-language unlock + `cn_wIcon.ttf`; `apply_theme_overlay.py` lossless overlay & `--revert` |
| **5GHz Wi-Fi, BLE, Creators' App & USB MSC / HDMI** | ✅ Verified | 2.4GHz manual AP reopen & Wi-Fi Direct verified; 5GHz Wi-Fi NVRAM (`wifi_5ghz_unlock=0` zero-hook fallback), NetService `0x013e8402`, ODL virtualization, `0x02bb6244` 5s async-wait cap, `GetMacAddress` bool + 3-tier factory MAC fallback, Creators' App spoofing (`usb_spoof_zv1m2`, `ble_spoof_u0`), `G4BLE_SE_EVT/RSP` + `bt_debug`, **Gen5 BLE GATT injection (`8000CC00`/`8000EE00`)**, USB MSC `wait_conflict` active-entry filter + **`/dev/mmca` `BLKGETSIZE64` capacity probe & `libInfraMediaCommon.so` `mcmn_drv_open`/`close` driver lifecycle**, UVC/UAC & Clean HDMI |
| **Sleep Wake Guard, Rotation Passthrough & Battery %** | ✅ Verified | True InfoLITHIUM battery % verified (safely falls back to stock bar indicator when UPM reports `0%`); screen-off S1/S2 wake anti-blind-shot, dimmed-screen S1 wake & release reconcile, UIPC mic-directivity anti-hang & cold-boot Hall baseline calibration |
| **Movie Recording, Combine & ShotMark** | ✅ Verified | Isolated Gen 5 `0x02f9` Backup, Gen 4 `0x18 B` `AudioInfo` + WP TOCTOU snapshot (fixes `err=0xb`), PrFILE2 `Fsys_Combine`, `Fsys_FormatV2`, `Fsys_Lock(fd)`, `mcmn_log_record_string` 44B OOB read guard & EFCS polarity fix (`0x4099`) |
| **Cokee Custom Page (12 Slots) & Gen 5 OOBE** | ✅ Verified | Rewrites `My Menu` Page 1 (`Tab[0]`) title to `Cokee` and natively fuses **12** items (Page 1: `ISO AUTO` Min SS `0x0164`, `LIRO` `0x0116`, SD Filter Pack `0x0069`, Filter Style `0x0201`, `YAP` Grain, `Hi+` `0x0123`, Full-Screen Touch `0x0073`; Page 2: Touch Calibration `0x01d4`, UI 60Hz `0x0072`, LCD Calibration, LCD Temp, Reset Defaults); `oobe_on_fresh_kv=1` shows OOBE on fresh KV |
| **WBI Warm-Boot Image Write** | ⏸️ Deferred | Scheduled after core closure (`nflasha5` `WBI1` warm-boot validation on hold) |
| **Custom Skins / Lock-Free Shutter Sound / FTP** | 🔭 Long-Term Vision | Planned UI skinning, lock-free dual-slot shutter sound (`adf=12/13`), and FTP enhancements |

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
        Bridges["Modular Protocol Bridges\nipc / isp(+liro) / optics / input / ui60 / pwrsave / menu / net(+wireless) / extras(lang,batt,lcd_cal) / media(fsys,dmm,avbbc) / backup / usb"]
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
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | Main shim coordinator: spawns a **16 MB dedicated stack thread**, installs GOT/IPC hooks, and dispatches to bridge submodules |
| [src/g4host_target_qemu.h](src/g4host_target_qemu.h) / [src/g4host_target_real.h](src/g4host_target_real.h) | Platform adapters: QEMU software rasterizer / UART input vs real-device `g4_handoff_real_device` display/WDT/WBI/log handling |
| [src/g4host_core_hook.h](src/g4host_core_hook.h) | Single-page W^X trampoline arena, Thumb-2 instruction/PC-rel validator, and `dl_iterate_phdr` module base cache |
| [src/g4host_astra_config.h](src/g4host_astra_config.h) | **38-key** `/ASTRA/astra.ini` hot-config parser (`ui60_touch_opt`, `touch_fullscreen`, `wifi_5ghz_unlock`, `bt_debug`, `wake_orient_fix`, `yap_grain`, `battery_pct`, `lcd_cal_*`, `usb_spoof_zv1m2`, `ble_spoof_u0`, etc.), `ASTRA_SAFE`/`ASTRA_RESET` gates & auto log export |
| [src/g4host_bridge_ipc.h](src/g4host_bridge_ipc.h) | `CamUserIf` / `ADF` IPC rewriters & gates: `0x4074` (`fixed[0x0d4]` mode lock), `0x4099`/`0x4105`/`0x40e3` EFCS truth-table, `0x4044`/`0x4049`, `0x401b`, `0x412e`, `0x408b`/`0x4122` HDMI spot-focus, `0x2040`/`0x204e`/`0x2053`, AF & movie rec beep gates |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) / [src/g4host_bridge_isp_liro.h](src/g4host_bridge_isp_liro.h) / [src/g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h) | ISP/color mapping, ADF movie rec beep zero-vol fallback (`0x0204`) & play tracking (`0x0203`), 4-pipeline Gen 4 LIRO hardware LUT injection (`FL2`/`FL3`), **PrFILE2 `A:/` 12-dir LUT scan** & streaming switching, BW matrix sync, 128-frame sleep self-healing, YAP 5-level grain & `0x4066` PP fallback |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF, E-mount shutter/lens-mount unlock (PRM `0x0bd`/`0x235`), ZV-E1 dual-encoder / My Dial remapping & `libMWF.so` shadow-inheritance bridge |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) & [src/g4host_bridge_ui60.h](src/g4host_bridge_ui60.h) | Vlog keys & W/T zoom, ZV-E10 `WHEEL2`/`WHEEL3` dual-dial alignment & P/A/S/M remap, 180° selfie OSD/TP XOR, `SetResourceTpMode(0)` full-screen touch + **4-corner touch calibration (`DG7-TP`)**, 60Hz UI PLL + one-tap touch, PCM bounds guard & 100-frame health reset |
| [src/g4host_bridge_pwrsave.h](src/g4host_bridge_pwrsave.h) | `CondVar::wait_timed` & VDF port self-healing, screen-off S1/S2 wake anti-blind-shot, `0x13000001` native passthrough revert, SDF `0x0056000f` green-border & `ReceiveASync(Ex)` fixes, mic-directivity anti-hang |
| [src/g4host_bridge_menu.h](src/g4host_bridge_menu.h) | `Tab[0]` `Cokee` **12**-item native fusion (`ISO AUTO` Min SS `0x0164`, `LIRO` `0x0116`, SD Filter Pack `0x0069`, Filter Style `0x0201`, `YAP` Grain, `Hi+` `0x0123`, Full-Screen Touch `0x0073`, Touch Calibration `0x01d4`, UI 60Hz `0x0072`, LCD cal/temp, Reset Defaults), ISO/ISO-range mask unlock, 106-item five-table hardware menu & pixel-mapping crash guard |
| [src/g4host_bridge_net.h](src/g4host_bridge_net.h) / [src/g4host_bridge_wireless.h](src/g4host_bridge_wireless.h) | 5GHz Wi-Fi NVRAM overlay, NetService `0x013e8402` remap (`cmd=0x25` bypass & truncated `0x013e0002` AP KV fallback), missing ODL virtualization (incl. `0x02d9`), `0x02bb6244` 5s async-wait cap, BLE `0x01a00581` allowlist, `GetMacAddress` bool + 3-tier MAC fallback & Creators' App mode preservation |
| [src/g4host_bridge_extras.h](src/g4host_bridge_extras.h) ([lang](src/g4host_bridge_lang.h), [batt](src/g4host_bridge_batt.h), [lcd_cal](src/g4host_bridge_lcd_cal.h)) | Extensions aggregator: 34-language unlock (`cn_wIcon.ttf` symlinks), true battery % (`0x01bb794c`), and VPH rear LCD color calibration (`/dev/mem`) |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | Core media dispatcher, `AudioInfo` stride/WP snapshot, `0x1006/0x1007` rec event callback & ShotMark hooks; submodules [fsys](src/g4host_bridge_fsys.h) (`mcmn_log_record_string` guard, `Fsys_FormatV2`/`Combine`/`Lock`, pre-mount MSC release), [dmm](src/g4host_bridge_dmm.h) (`0x64d -> 0x389(4)+0x50b3f(1)` playback swipe dual-pool remap), [avbbc](src/g4host_bridge_avbbc.h) |
| [src/g4host_bridge_backup.h](src/g4host_bridge_backup.h) | Isolated Gen 5 `0x02cf`/`0x02f9` KV (`GBK5` + CRC32 + 500ms debounce, OOBE boot check, Cokee defaults & 5GHz virtual NVRAM read overlay) |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB MSC (`wait_conflict` active-entry filter + **`/dev/mmca` `BLKGETSIZE64` probe & `mcmn_drv_open`/`close` driver lifecycle**) / PTP (`usb_spoof_zv1m2`) / UVC streaming bridge, BLE `U0` spoof, `bt_debug`, `G4BLE_SE_EVT/RSP` tracer & Gen5 `8000CC00`/`8000EE00` GATT injection, cold-boot Hall baseline & Micro-HDMI hotplug sync |
| [src/libObjShim.S](src/libObjShim.S) | Minimal ELF compatibility stub library exporting essential missing Gen 5 entrypoints |
| [src/test_bridge_media.c](src/test_bridge_media.c) | Standalone host C unit test suite (**82** test cases covering IPC, EFCS, SDF, playback dual-pool DMM, LIRO/YAP, PrFILE2 `A:/` 12-dir packs, full-screen touch & 4-corner calibration, USB MSC `/dev/mmca` driver, movie rec beep, LCD cal, 5GHz KV, MAC, BLE/GATT, dual-dial, sound, wake guard, menu & OOBE logic) |

---

## Repository Layout

```text
ZVE10-AppFw/
├── src/                      # C/ASM runtime shims, protocol bridge headers, and host unit tests
├── tools/
│   ├── build/                # Input preparation, same-hash ELF renaming, patches, `cn_wIcon.ttf` synthesis, theme overlay & ext2 verify
│   ├── diag/                 # Boot log analyzer (`analyze_boot_log.py`) & ARM/Thumb-2 offline RE probe (`re_probe.py`)
│   ├── qemu/                 # QEMU (-M zve10) initramfs builder, soft-rasterizer, and Web touch console
│   ├── flash/                # camtool (Jiritsu/MSC), toolkit_fastboot, WBI1-safe differential flasher & recovery
│   ├── flasher_rs/           # Astra Flasher native desktop app (Rust single-file EXE: 3-channel flash, local no-WSL build, WBI1 tools & log zip)
│   └── flasher/              # Astra Flasher cross-platform local Web UI (Python)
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

## Prerequisites & Upstream Credits

| Resource / Component | Upstream Source | Local Convention / Role |
| :--- | :--- | :--- |
| **ZV-E10 2.03 Firmware Update** | [Sony Official Downloads](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | User-supplied `Update_ZVE10V203.dmg` or device dump (`nflasha15.bin`) |
| **Sony Linux Kernel Source** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz` (for building the QEMU kernel) |
| **QEMU 11.1.2 & Toolchain** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | Required for `-M zve10` QEMU emulation |
| **Host Toolchain** | [`uv`](https://docs.astral.sh/uv/) (auto-fetches `ziglang`, `pyelftools`, `pyusb`, etc.) | Host `uv` + WSL2 / Linux (`e2fsck` / `debugfs` / QEMU) |
| **Original Port Upstream** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | Original GPLv3 base repository this project continues from |
| **USB & Camtool Suite** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC online debugging & patching (`tools/flash/camtool/`) |
| **RAM-Live & RE Research** | [hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10) | MIT License; ported LIRO sync/YAP grain, 60Hz UI & touch opt, dual-dial, 5GHz Wi-Fi/BLE/ODL, wake/orient, SDF/CondVar self-heal, LCD cal, battery %, language unlock, `re_probe.py` & `cn_wIcon.ttf` font synthesis |
| **ISO AUTO Min Shutter & `ZVLOOK01` Ref** | [dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) | `ISO AUTO` minimum shutter speed (`0x0164`) mod mechanics (via `zve-10`) and `ZVLOOK01` (v1/v2) filter-pack format compatibility |
| **Fastboot Flasher Upstream** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse flashing & Darwin `0x16` keepalive (`tools/flash/toolkit_fastboot/`) |
| **QEMU / RE / LUT Research** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` machine model, firmware unpacking, User LUTs & Creative Look bridging |

---

## 🤖 AI Agent Autonomous Build, Packaging & Deployment Handbook (For AI Agents)

> [!IMPORTANT]
> **Machine-actionable runbook for external AI coding agents (Claude Code, Codex, Cursor, Gemini CLI, etc.)**.
> When asked to select firmware versions, build, package, verify, or deploy on hardware, follow the decision matrices and Stage 0–6 gates strictly. Never guess baselines, skip verification, or flash hardware without explicit user confirmation.

### 1. Hard Guardrails

1. **Read context skills first**: Inspect [`.agents/skills/zve10-astra-overview/SKILL.md`](.agents/skills/zve10-astra-overview/SKILL.md), [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md) for hardware packaging/flashing, or [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md) for QEMU work.
2. **Partition & NVRAM boundaries**:
   - **NEVER** modify `nflasha3`, `nflasha7`, or **`nflasha5` sector `0x2C000` (`WBI1`)**. Only `nflasha15` (`/usr`, `314,572,800 B`) may be modified.
   - **NEVER** read/write/unlink `/setting/BACKUP.BIN` in C/H code (Gen 5 settings belong strictly in `/setting/astra/g5_backup.kv`).
3. **ELF ABI & symbol isolation gates**:
   - **NEVER** use `__thread` / `_Thread_local` in `src/` (it emits `PT_TLS`, `__tls_get_addr`, and `R_ARM_TLS_DTPMOD32`, breaking Gen 4 `im.elf` / `glibc 2.4` boot; `tools/build/build_appfwboot.py` enforces assertions against this).
   - **NEVER** use `dlsym(RTLD_DEFAULT, ...)` for renamed `libOb5.so` symbols (check `manifests/rename_plan.json`, resolve on `libOb5.so` handle only, skip safely if incomplete).
   - Built `.so` outputs must stay `e_flags=0x05000002` with `<= GLIBC_2.4` (prefer modular bridge headers for maintainability; no rigid 5,500-line hard cap).
4. **Clean Git**: Never stage `firmware/`, `build_out/`, `release_builds/`, `.bin`, `.so`, or `.elf`.
5. **Hardware flash authorization**: Before any `--flash`, `restore_*`, or device shell mutation, confirm with the user that factory `firmware/backup/nflasha15.bin` + `nflasha5.bin` exist and obtain explicit approval.

### 2. Version, Branch & Target Selection Matrix

#### A. 3-Branch Release Workflow
```text
dev (active dev) ─(unit tests + ELF gates pass)─▶ testing (pending hardware test) ─(hardware verified)─▶ main (verified release + Tag)
```
| Branch | Role | When AI should choose it |
| :--- | :--- | :--- |
| **`main`** | **Hardware-verified stable baseline** | Default for building stable user/developer artifacts unless testing newer fixes |
| **`testing`** | **QA candidate branch** | Use when building QA packages for field verification |
| **`dev`** | **Active development** (includes playback swipe DMM dual-pool fix, `SetResourceTpMode(0)` full-screen touch, **12**-item Cokee menu with 4-corner Touch Calibration, USB MSC `/dev/mmca` driver takeover, movie rec beep, PrFILE2 `A:/` 12-dir LUT scan & **82** host unit tests) | Use for ongoing code edits and integration; promote to `testing`/`main` once verified cleanly |

#### B. Firmware Baseline Matrix
| Asset | Expected Baseline | Selection Rule / Stop Condition |
| :--- | :--- | :--- |
| **Gen 4 `/usr` (`nflasha15.bin`)** | Sony **ZV-E10 Ver 2.03**, `314,572,800 B` (SHA-256 `cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60`) | Internal `/lib/libObj.so` SHA-256 must match `bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea`; abort image build on mismatch |
| **`libIMDB.so` (`--variant`)** | `dump`: `37,044 B` (from device `/usr`)<br>`fw`: `37,204 B` (from `Update_ZVE10V203.dmg`) | Default `--variant dump` matches `manifests/prod_image_manifest.json`; use `--variant fw` only if supplying updater-extracted `37,204 B` input |
| **Gen 5 source (`--gen5-root`)** | Unpacked Sony **ZV-1M2** matching `manifests/prod_image_manifest.json` | Expected sizes: `appFw.so` `64,273,528 B`, `libOb5.so` `3,931,624 B`, `libmp5.so` `3,038,540 B`, `AdjChkConfig.so` `82,440 B`, `libappFwBoot_g5.so` `8,312 B`, `/share/app/` `232` files. Never substitute another model/version without re-auditing GOT offsets |
| **`WBI1` backup (`nflasha5.bin`)** | `62,914,560 B` (`0x2C000` header) | Recovery baseline only; do not write `nflasha5` during routine workflows |

#### C. `build_appfwboot.py` Targets & Delivery Modes
- **`--target real --no-ipc-probe`**: Primary real-device production shim (`build_out/appFwBoot_real.so`), lowest runtime logging overhead.
- **`--target real` / `--target sandbox` / `--target qemu` / `--target all`**: Full IPC probe real build / `/log/g5/` USB sandbox / QEMU `-M zve10` / all 3 targets. Whenever `firmware/gen5/lib/appFwBoot.so` exists, `libappFwBoot_g5.so` is emitted automatically.
- **Mode 1 (No proprietary firmware / code QA & component package)**: Run Stage 1 + Stage 5 (`appFwBoot_real.so` + `SHA256SUMS.txt` + `README`).
- **Mode 2 (Full 300 MB `nflasha15` build & safe differential flash)**: Run Stages 0–6 with `verify_prod_image.py`.

### 3. Deterministic Execution Pipeline (Stage 0 -> Stage 6)

```powershell
# Stage 0: Check repo, ziglang & WSL2 ext2 tools
git status --short
uv run --with ziglang python -c "import ziglang; print('zig ok')"
wsl -e bash -c "which debugfs e2fsck"

# Stage 1: Proprietary-free build & host regression tests (MANDATORY gate)
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
# Production release binary (low-overhead IPC):
# uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe
uv run --with pytest pytest tests -q
wsl -e bash -c "cd \"$(wsl wslpath -a '$PWD')\" && gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media"

# Stage 2 & 3: Extract baselines & patch Gen4/Gen5 ELF libraries
uv run python tools/build/prepare_inputs.py --gen4-image firmware/backup/nflasha15.bin --gen5-root <path_to_unpacked_ZV1M2>
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py
uv run --with ziglang python tools/build/build_libobjshim.py
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe

# Stage 4: Assemble & strictly audit the 300 MB ext2 image (STOP on any failure)
uv run --with pyelftools python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run --with pyelftools python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin

# Stage 6: Reset fuse counter + dry-run + authorized differential flash
uv run --with pyusb --with libusb-package --with pycryptodome python tools/flash/camtool/cam.py sh `
  "> /log/astra/boot.log && echo 0 > /setting/astra/fail_v2 && rm -rf /tmp/astra* /setting/astra/disable"
uv run --with pyusb --with libusb-package python tools/flash/probe_state.py
uv run --with pyusb --with libusb-package python tools/flash/check_image.py
uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin --diff-from firmware/backup/nflasha15.bin --dry-run
uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin --diff-from firmware/backup/nflasha15.bin --flash
```

---

## 🧑‍💻 Detailed Guide for Human Developers

> [!NOTE]
> You can also ask your own AI coding assistant to follow the [🤖 AI Agent Handbook](#-ai-agent-autonomous-build-packaging--deployment-handbook-for-ai-agents) above to run checks, compile, and package builds for you.

### 1. Environment & Branch Selection
- **Host setup**: Windows 10/11 + **WSL2 (Ubuntu)** or native **Linux**, install [`uv`](https://docs.astral.sh/uv/) (`powershell -ExecutionPolicy ByPass -c "irm https://astral.sh/uv/install.ps1 | iex"`). For hardware flashing/recovery, install `libusbK` or `WinUSB` onto `18D1:4EE0` (`Android Bootloader Interface`) via [Zadig](https://zadig.akeo.ie/) while in Fastboot mode.
- **Clone & pick your branch**:
  ```powershell
  # Stable hardware-verified release (recommended default):
  git clone -b main https://github.com/CokeeNetworks/ZVE10-AppFw.git
  # Or latest QA candidate (testing) / active dev branch (dev):
  # git clone -b testing https://github.com/CokeeNetworks/ZVE10-AppFw.git
  cd ZVE10-AppFw
  ```
- **Version selection quick rule**: Keep your camera on **ZV-E10 2.03** (`nflasha15.bin` + `nflasha5.bin` backed up in `firmware/backup/`), supply an unpacked **ZV-1M2** directory for `--gen5-root`, use `--target real --no-ipc-probe` for normal builds, `--variant dump` for dumped `libIMDB.so` (`37,044 B`, or `--variant fw` for `37,204 B` from `Update_ZVE10V203.dmg`).

### 2. Build, Verify & Package
1. Follow Stages 1–4 above (`prepare_inputs.py` → `patch_*` / `p2_patch_soname.py` / `batch_rename_g5.py` → `build_libobjshim.py` / `build_appfwboot.py` → `pytest` / C **82** unit tests → `build_prod_image.py` & `verify_prod_image.py`).
2. Optional QEMU preview (built after `--target qemu` or `--target all`, see [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md)):
   ```powershell
   wsl -e bash tools/qemu/prepare_astra_qemu.sh
   .\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser
   ```

### 3. Deploy to Camera (2 Options)
- **Option A (Fast shim upgrade if Astra is already installed)**: Rename `build_out/appFwBoot_real.so` to `appFwBoot.so` and replace `/usr/lib/appFwBoot.so` on the camera (optionally also `/tool/LeakTracer.so`), then reboot and check `/ASTRA/logs/version.txt`.
- **Option B (Full initial install / system-wide image update)**: Reset `/setting/astra/fail_v2` via `cam.py`, inject `tools/flash/hardware/stage1.bin` via Pico serial within the 15s power-on window (`18D1:4EE0`), verify with `probe_state.py` + `check_image.py` + `--dry-run`, then flash with `flash_robust.py --flash` (see [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md)).

### 4. SD Hot-Config (`/ASTRA/astra.ini`) & Recovery
- On boot with an SD card inserted, logs auto-export to `/ASTRA/logs/` and settings sync with all **38** `/ASTRA/astra.ini` options (`efcs=1`, `silent_shutter=0`, `creative_look_liro=1`, `yap_grain`, `ui60_touch_opt`, `touch_fullscreen=1`, `wifi_5ghz_unlock`, `bt_debug`, `wake_orient_fix`, `battery_pct`, `lcd_cal_preset`, `oobe_on_fresh_kv=1`, etc.; place `/ASTRA_SAFE` or `/ASTRA_RESET` for safe-mode boot or config reset). `MENU -> My Menu` Page 1 shows `"Cokee"` with **12** native items (incl. `ISO AUTO` min shutter `0x0164`, SD filter pack `0x0069`, filter style `0x0201`, Full-Screen Touch `0x0073`, and 4-corner Touch Calibration `0x01d4`).
- **No red LED / won't power on (`WBI1` damaged)**: Enter Fastboot via Pico and run `uv run --with pyusb --with libusb-package python tools/flash/restore_wbi_auto.py`.
- **Boot hang / fallback to Gen 4**: Extract `/log/astra/boot.log` in Fastboot (`extract_fat_logs.py --partitions all`) and inspect with `uv run python tools/diag/analyze_boot_log.py <boot.log>`. To restore stock ZV-E10 2.03 `/usr`, run `restore_factory_pure.py --fresh`.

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

## Acknowledgements & Upstream References

This project and **Astra Flasher** build upon and reference the following open-source projects and Sony camera reverse-engineering research:

- **[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)** (GPLv3): Original Gen 5 ASTRA on Gen 4 ZV-E10 boot/shim architecture, symbol isolation, and flashing safety guardrails.
- **[dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)** (MIT): BootROM Fastboot `stage1.bin` / `stage2-flash.bin`, Pico serial injection protocol & timing, Windows length-delimited Senser framing (fixing the 32 KiB hang), and ZV-E10 2.03 Jiritsu `GET_FILE` / `MOUNT` / 440-byte MIT temporary loader (`launch.S` / `launch.so`) & workspace reset protocol.
- **[nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool)**: ZV-E10 USB service-mode (Senser / Jiritsu) protocol observations, macOS handshake sequence, and Windows USB/driver diagnostics reference.
- **[ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)** (MIT): Sony Senser USB authentication and transport protocol.
- **[hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10)** (MIT) & **[dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods)**: Cross-generation hardware menu, wireless, optics, and filter-pack research.
- **[pbatard/libwdi (Zadig)](https://github.com/pbatard/libwdi)** (GPLv3, [zadig.akeo.ie](https://zadig.akeo.ie/)): Official open-source Windows WinUSB driver installer launched by Astra Flasher's built-in driver helper.

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the complete license and attribution table.

---

## License & Attribution

All source code, build scripts, and original documentation in this repository are licensed under the **[GNU General Public License v3.0 (GPLv3)](LICENSE)**. Any derivative work, modification, or redistribution must preserve upstream attribution ([nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) and [CITATION.cff](CITATION.cff)) and release modifications under GPLv3. Third-party notices are documented in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
