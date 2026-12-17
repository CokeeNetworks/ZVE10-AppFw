#!/usr/bin/env python3
"""
SPDX-License-Identifier: GPL-3.0-or-later

使用 ziglang + pyelftools 编译 ZV-E10 FW 2.03 freestanding ARMv7-A Thumb-2 LIRO 色彩 Hook，
验证零未解析符号与头部入口合法性，并生成 C 数组头文件 src/g4host_bridge_isp_liro_blob.h。

参考与上游致谢：nolan2628/ZVE10-Plugin (GPL-3.0) tools/build_color_blob.py。
"""

from __future__ import annotations

import struct
import subprocess
import sys
from pathlib import Path

from elftools.elf.elffile import ELFFile

ROOT = Path(__file__).resolve().parents[2]
LIRO_DIR = ROOT / "src" / "liro"
LD_SCRIPT = LIRO_DIR / "g4isp_liro.ld"
SRC_C = LIRO_DIR / "g4isp_liro_hook.c"
BUILD_OUT = ROOT / "build_out"
ELF_OUT = BUILD_OUT / "g4isp_liro_hook.elf"
BIN_OUT = BUILD_OUT / "g4isp_liro_hook.bin"
HDR_OUT = ROOT / "src" / "g4host_bridge_isp_liro_blob.h"

CODE_VMA = 0x64724000
SHM_VMA = 0x64720000
MAX_BIN_SIZE = 0x4000
HDR_MAGIC = 0x5A504348
PROTO_VER = 1
CAP_CNT = 7
LIVE_CNT = 11


def extract_flat_binary(elf_path: Path) -> tuple[bytes, list[str]]:
    """使用 pyelftools 校验零未解析符号，并按 objcopy -O binary 语义拼装 SHF_ALLOC 段。"""
    SHF_ALLOC = 0x2
    with open(elf_path, "rb") as fp:
        ef = ELFFile(fp)
        symtab = ef.get_section_by_name(".symtab")
        if symtab is None:
            raise RuntimeError(f"{elf_path} 缺少 .symtab 段")
        undef = [
            s.name
            for s in symtab.iter_symbols()
            if s.name and s["st_shndx"] == "SHN_UNDEF"
        ]

        chunks: list[tuple[int, bytes]] = []
        max_end = 0
        for sec in ef.iter_sections():
            if not (sec["sh_flags"] & SHF_ALLOC) or sec["sh_type"] == "SHT_NOBITS":
                continue
            if sec["sh_size"] == 0:
                continue
            vaddr = sec["sh_addr"]
            if vaddr < CODE_VMA:
                raise RuntimeError(
                    f"ALLOC 段 {sec.name} 地址越界: 0x{vaddr:08X} < 0x{CODE_VMA:08X}"
                )
            off = vaddr - CODE_VMA
            data = sec.data()
            chunks.append((off, data))
            if off + len(data) > max_end:
                max_end = off + len(data)

    if max_end == 0 or not chunks:
        raise RuntimeError("ELF 未包含有效 SHF_ALLOC 数据")
    if max_end > MAX_BIN_SIZE:
        raise RuntimeError(f"g4isp_liro_hook.bin 超出 16 KiB 上限: {max_end} bytes")

    buf = bytearray(max_end)
    for off, data in chunks:
        buf[off : off + len(data)] = data
    return bytes(buf), undef


def main() -> int:
    BUILD_OUT.mkdir(parents=True, exist_ok=True)
    cmd = [
        sys.executable,
        "-m",
        "ziglang",
        "cc",
        "-target",
        "thumb-freestanding-eabi",
        "-mcpu=cortex_a9",
        "-mfloat-abi=soft",
        "-ffreestanding",
        "-fno-builtin",
        "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables",
        "-nostdlib",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wl,-e,zvp_color_header",
        "-I",
        str(LIRO_DIR),
        "-T",
        str(LD_SCRIPT),
        str(SRC_C),
        "-o",
        str(ELF_OUT),
    ]
    print("[*]", " ".join(cmd))
    subprocess.run(cmd, check=True)

    blob_raw, undef = extract_flat_binary(ELF_OUT)
    if undef:
        raise RuntimeError(f"ELF 存在未解析外部符号: {undef}")

    hdr_fmt = f"<6I{CAP_CNT}I{LIVE_CNT}I"
    hdr_size = struct.calcsize(hdr_fmt)
    if len(blob_raw) < hdr_size:
        raise RuntimeError(f"镜像长度不足头部: {len(blob_raw)} < {hdr_size}")

    fields = struct.unpack_from(hdr_fmt, blob_raw, 0)
    hdr_magic, proto_ver, code_vma, shm_vma, _placeholder, sync_fn = fields[:6]
    cap_thunks = fields[6 : 6 + CAP_CNT]
    live_thunks = fields[6 + CAP_CNT : 6 + CAP_CNT + LIVE_CNT]

    if hdr_magic != HDR_MAGIC:
        raise RuntimeError(f"头部魔数不匹配: 0x{hdr_magic:08X}")
    if proto_ver != PROTO_VER or code_vma != CODE_VMA or shm_vma != SHM_VMA:
        raise RuntimeError("头部版本/基址字段不匹配")

    hi = CODE_VMA + len(blob_raw)
    checks = [("sync_ec_dir_fn", sync_fn)]
    checks += [(f"cap_thunks[{i}]", v) for i, v in enumerate(cap_thunks)]
    checks += [(f"live_thunks[{i}]", v) for i, v in enumerate(live_thunks)]
    for label, fn in checks:
        if (fn & 1) == 0 or not (CODE_VMA <= fn < hi):
            raise RuntimeError(
                f"非法 Thumb 入口 {label} = 0x{fn:08X} (期望 [0x{CODE_VMA:08X}, 0x{hi:08X}))"
            )

    blob_mut = bytearray(blob_raw)
    struct.pack_into("<I", blob_mut, 16, len(blob_mut))
    blob = bytes(blob_mut)
    BIN_OUT.write_bytes(blob)

    lines = []
    for i in range(0, len(blob), 12):
        chunk = ", ".join(f"0x{b:02X}" for b in blob[i : i + 12])
        lines.append(f"    {chunk},")
    array_body = "\n".join(lines)

    hdr_text = f"""#ifndef G4HOST_BRIDGE_ISP_LIRO_BLOB_H
#define G4HOST_BRIDGE_ISP_LIRO_BLOB_H

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * 自动生成文件 — 由 tools/build/build_isp_liro_blob.py 构建。
 * 长度: {len(blob)} bytes (load @ 0x{CODE_VMA:08X}, SHM @ 0x{SHM_VMA:08X})
 */

#include <stdint.h>

#define G4LIRO_COLOR_BLOB_SIZE {len(blob)}U

static const uint8_t g_g4liro_color_hook_blob[G4LIRO_COLOR_BLOB_SIZE] = {{
{array_body}
}};

#endif /* G4HOST_BRIDGE_ISP_LIRO_BLOB_H */
"""
    HDR_OUT.write_text(hdr_text, encoding="utf-8", newline="\n")
    print(
        f"OK built {BIN_OUT.name} ({len(blob)} / {MAX_BIN_SIZE} bytes), "
        f"0 undef syms, sync=0x{sync_fn:08X}, hdr={hdr_size}B -> {HDR_OUT.name}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
