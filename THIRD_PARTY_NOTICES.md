# Third-Party Notices and Attribution

This repository contains or references third-party open-source projects and tools.
All Sony firmware binaries, libraries, assets, and update packages remain the
intellectual property of Sony Group Corporation and are **NOT** distributed in this
repository.

## Original Base Repository & Bundled Third-Party Components

0. **ZVE10-Astra-Public (Original Base Project)**
   - Upstream: https://github.com/nolan2628/ZVE10-Astra-Public
   - Usage: Original Gen 5 ASTRA on Gen 4 ZV-E10 boot/shim architecture, symbol isolation, QEMU harness, flashing safety tooling, and methodology documentation upon which `CokeeNetworks/ZVE10-AppFw` continues community maintenance.
   - License: GNU General Public License v3.0 (GPLv3).

1. **Sony-PMCA-RE (`tools/flash/camtool/vendor/pmca/`)**
   - Upstream: https://github.com/ma1co/Sony-PMCA-RE
   - Usage: USB Jiritsu/MSC communication protocol helpers used by `camtool`.
   - License: MIT License (Copyright (c) 2015-2023 ma1co and contributors).

2. **Sony-ZVE-10-Camtool (`tools/flash/camtool/`)**
   - Upstream: https://github.com/nolan2628/Sony-ZVE-10-Camtool
   - Usage: ZV-E10 USB Jiritsu/MSC online debugging, shell, and patching suite.

3. **zv-e10-toolkit (`tools/flash/toolkit_fastboot/`, `tools/flash/toolkit_jiritsu/`)**
   - Upstream: https://github.com/dino2048/zv-e10-toolkit
   - Usage: Fastboot protocol, `stage1.bin` BootROM injection payload, `stage2-flash.bin` 1 MiB Sparse partition flashing engine, Darwin `0x16` watchdog immunity keepalive, Python host session bootstrap, and MIT-licensed 440-byte ARM Linux Jiritsu temporary loader (`launch.S`, `build.py`, `launch.so`) plus length-delimited Windows Senser framing research (`zve10_senser.py`, `zve10_jiritsu.py`).
   - License: MIT License (Copyright (c) 2024-2026 dino2048).

4. **libwdi / Zadig (On-demand Windows Driver Installer Helper)**
   - Upstream: https://github.com/pbatard/libwdi (https://zadig.akeo.ie/)
   - Usage: Not bundled in Git; downloaded on demand by Astra Flasher (`src/driver_helper.rs`) from official releases to help Windows users install WinUSB drivers for `054C:0D95`, `054C:0336`, and `18D1:4EE0`.
   - License: GNU General Public License v3.0 (GPLv3).

## Community Reference & Ported Reverse-Engineering Research

- **zve-10**: https://github.com/hgong0505-cpu/zve-10 (MIT License)
  - Referenced and selectively ported cross-generation reverse-engineering work and host utilities: UI 60Hz PLL & single-tap touch tuning (`g4host_bridge_ui60.h`), dual-encoder/MyDial & 5-table ZV-E10 hardware menu unlocking (`g4host_bridge_menu.h`, `g4host_bridge_optics.h`), 5GHz Wi-Fi NVRAM / missing ODL / NetService `0x013e8402` / BLE `0x01a00581` bridging & factory MAC fallback (`g4host_bridge_wireless.h`, `g4host_bridge_net.h`), S1/S2 wake anti-blind-shoot & gravity `0x13000001` dual-orientation sync (`g4host_bridge_pwrsave.h`), `CondVar::wait_timed` & VDF port self-healing + SDF playback green-border fix, LIRO 128-frame alive probe & 5-level YAP film grain (`g4host_bridge_isp_liro.h`), rear LCD VPH calibration (`g4host_bridge_lcd_cal.h`), zero-flash 34-language unlock & `build_cn_font_wicon.py` (`g4host_bridge_lang.h`), InfoLITHIUM battery % (`g4host_bridge_batt.h`), mic directivity NOOP, `re_probe.py`, and flash/QEMU script fixes.
- **ZV-E10-Mods**: https://github.com/dino2048/ZV-E10-Mods
  - Original reverse engineering of `ISO AUTO` minimum shutter speed (`0x0164`) table/callback unlocking (referenced via `hgong0505-cpu/zve-10`), and `ZVLOOK01` (v1/v2) filter-pack format compatibility (`g4host_bridge_isp_liro_packs.h`).

## External Upstream Dependencies & Prerequisite Repositories

- **zve10-qemu**: https://github.com/chocotan/zve10-qemu (`-M zve10` QEMU machine model & ZV-E10 emulation environment)
- **a7c2-qemu**: https://github.com/chocotan/a7c2-qemu (QEMU machine model / Sony camera emulation reference)
- **fwtool.py / PR #52**: https://github.com/ma1co/fwtool.py & https://github.com/ma1co/fwtool.py/pull/52 (Sony `"FDAT"` firmware unpacking tool, including `CXD90057` and `CXD90045_k8` support by DavidBuchanan314)
- **ILCE-7M4-RE**: https://github.com/DavidBuchanan314/ILCE-7M4-RE (Sony Gen4/Gen5 reverse engineering research & tooling)
- **sony-a7m4-custom-firmware**: https://github.com/erlla/sony-a7m4-custom-firmware (Sony custom firmware, flashing workflows, and custom LUT training)
- **sony-look-bridge**: https://github.com/751K/sony-look-bridge (Creative Look `FL`/`VV` extraction & bridging from other Sony models)
- **QEMU 11.1.2**: https://download.qemu.org/qemu-11.1.2.tar.xz
- **Sony Open Source Linux Kernel (ZV-E10 Ver. 2.02)**: https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz
- **Bootlin ARMv7 EABIhf Toolchain (2020.08-1)**: https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2
- **Zig (`ziglang`)**: Used via `uv run` for cross-compiling ARM EABI (`arm-linux-gnueabi.2.4`) shared libraries.
