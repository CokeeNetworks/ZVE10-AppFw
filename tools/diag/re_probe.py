#!/usr/bin/env python3
r"""Reusable ARM/Thumb-2 ELF & log probe CLI for ZVE10-Astra-Public.

Usage:
  .\.venv\Scripts\python.exe re_probe.py info appfw
  .\.venv\Scripts\python.exe re_probe.py sym appfw KeyTranslate --limit 30
  .\.venv\Scripts\python.exe re_probe.py dis appfw 0x52ab01 -n 30
  .\.venv\Scripts\python.exe re_probe.py xref appfw 0x123456 --mode all
  .\.venv\Scripts\python.exe re_probe.py hexdump libobj 0x144e438 -l 64
  .\.venv\Scripts\python.exe re_probe.py strings appfw "usb_jack" -n 30
  .\.venv\Scripts\python.exe re_probe.py logwin -p "ERROR|FAIL|HEAL" -c 2 -n 40
"""
from __future__ import annotations

import argparse
import pathlib
import re
import struct
import sys
from typing import Dict, List, Optional, Tuple

from capstone import CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB, Cs
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

ROOT = pathlib.Path(__file__).resolve().parents[2]

ALIASES: Dict[str, str] = {
    "appfw": "firmware/gen5/lib/appFw.so",
    "appfwboot": "build_out/appFwBoot.so",
    "appfwboot_real": "build_out/appFwBoot_real.so",
    "libobj": "firmware/gen4/lib/libObj.so",
    "libob5": "firmware/gen5/lib/libOb5.so",
    "libmp5": "firmware/gen5/lib/libmp5.so",
    "libmwf": "firmware/gen4/lib/libMWF.so",
    "libmpr": "firmware/gen4/lib/libmpr.so",
    "libfsys": "firmware/gen4/lib/libInfraFsys.so",
}

DEFAULT_LOG = ROOT / "build_out" / "boot.log"


def parse_int(s: str) -> int:
    return int(s, 0)


def resolve_bin(target: str) -> pathlib.Path:
    key = target.lower()
    if key in ALIASES:
        p = ROOT / ALIASES[key]
        if p.exists():
            return p
    p = pathlib.Path(target)
    if not p.is_absolute():
        p = ROOT / target
    if not p.exists():
        raise FileNotFoundError(f"Binary not found: {target} (resolved: {p})")
    return p


class BinView:
    def __init__(self, path: pathlib.Path):
        self.path = path
        self.data = path.read_bytes()
        self.segs: List[Tuple[int, int, int, int, int]] = []  # vaddr, filesz, offset, memsz, flags
        with path.open("rb") as f:
            elf = ELFFile(f)
            self.machine = elf.header.e_machine
            self.elfclass = elf.elfclass
            self.etype = elf.header.e_type
            self.entry = elf.header.e_entry
            for seg in elf.iter_segments():
                if seg.header.p_type == "PT_LOAD":
                    h = seg.header
                    self.segs.append((h.p_vaddr, h.p_filesz, h.p_offset, h.p_memsz, h.p_flags))

    def v2o(self, va: int) -> Optional[int]:
        for vaddr, filesz, off, _memsz, _flags in self.segs:
            if vaddr <= va < vaddr + filesz:
                return off + (va - vaddr)
        return None

    def o2v(self, foff: int) -> Optional[int]:
        for vaddr, filesz, off, _memsz, _flags in self.segs:
            if off <= foff < off + filesz:
                return vaddr + (foff - off)
        return None

    def is_exec_va(self, va: int) -> bool:
        for vaddr, filesz, _off, _memsz, flags in self.segs:
            if vaddr <= va < vaddr + filesz:
                return bool(flags & 1)
        return False

    def read_va(self, va: int, length: int) -> Tuple[int, bytes]:
        off = self.v2o(va)
        if off is None:
            raise ValueError(f"VA 0x{va:x} not mapped in PT_LOAD")
        return off, self.data[off : off + length]

    def load_symbols(self) -> List[Tuple[int, int, str, str]]:
        syms: List[Tuple[int, int, str, str]] = []
        with self.path.open("rb") as f:
            elf = ELFFile(f)
            for sec in elf.iter_sections():
                if isinstance(sec, SymbolTableSection):
                    for s in sec.iter_symbols():
                        if s.name:
                            val = s["st_value"]
                            sz = s["st_size"]
                            stype = s["st_info"]["type"]
                            syms.append((val, sz, stype, s.name))
        return syms


def cmd_info(args: argparse.Namespace) -> None:
    bv = BinView(resolve_bin(args.bin))
    print(f"File: {bv.path.relative_to(ROOT)} ({len(bv.data):,} bytes)")
    print(f"Arch: {bv.machine} {bv.elfclass}-bit {bv.etype} entry=0x{bv.entry:x}")
    print("PT_LOAD segments:")
    for vaddr, filesz, off, memsz, flags in bv.segs:
        rwx = ("R" if flags & 4 else "-") + ("W" if flags & 2 else "-") + ("X" if flags & 1 else "-")
        print(f"  VA 0x{vaddr:08x}..0x{vaddr+memsz:08x}  FOFF 0x{off:08x}  filesz=0x{filesz:x}  memsz=0x{memsz:x}  {rwx}")


def cmd_sym(args: argparse.Namespace) -> None:
    bv = BinView(resolve_bin(args.bin))
    pat = re.compile(args.pattern, re.IGNORECASE if args.ignore_case else 0)
    hits = []
    for val, sz, stype, name in bv.load_symbols():
        if pat.search(name):
            hits.append((val, sz, stype, name))
    print(f"Matched {len(hits)} symbols in {bv.path.name} (showing up to {args.limit}):")
    for val, sz, stype, name in hits[: args.limit]:
        foff = bv.v2o(val & ~1)
        foff_s = f"0x{foff:x}" if foff is not None else "UNMAPPED"
        print(f"  VA=0x{val:08x} FOFF={foff_s:>10} SZ={sz:>6} {stype:<10} {name}")


def cmd_dis(args: argparse.Namespace) -> None:
    bv = BinView(resolve_bin(args.bin))
    raw_va = parse_int(args.addr)
    if args.file_offset:
        foff = raw_va
        va = bv.o2v(foff)
        if va is None:
            raise ValueError(f"File offset 0x{foff:x} not mapped")
    else:
        va = raw_va
    if args.thumb:
        is_thumb = True
        va &= ~1
    elif args.arm:
        is_thumb = False
        va &= ~3
    else:
        is_thumb = bool(va & 1)
        va &= ~1

    foff, buf = bv.read_va(va, args.bytes)
    mode = CS_MODE_THUMB if is_thumb else CS_MODE_ARM
    md = Cs(CS_ARCH_ARM, mode)
    md.detail = False

    sym_map: Dict[int, str] = {}
    if args.resolve_syms:
        for val, _sz, _st, name in bv.load_symbols():
            if val:
                sym_map[val & ~1] = name

    mode_tag = "THUMB" if is_thumb else "ARM"
    print(f"=== {bv.path.name} @ VA=0x{va:08x} (FOFF=0x{foff:08x}) [{mode_tag}] ===")
    count = 0
    for ins in md.disasm(buf, va):
        if count >= args.count:
            break
        hx = ins.bytes.hex()
        note = ""
        if ins.address in sym_map:
            note = f"  ; <{sym_map[ins.address]}>"
        # Annotate PC-relative LDR literal if obvious [pc, #imm]
        m = re.search(r"\[pc, #0x([0-9a-fA-F]+)\]", ins.op_str)
        if not m:
            m = re.search(r"\[pc, #([0-9]+)\]", ins.op_str)
            imm = int(m.group(1)) if m else None
        else:
            imm = int(m.group(1), 16)
        if imm is not None and ins.mnemonic.startswith("ldr"):
            pc_base = ((ins.address + 4) & ~3) if is_thumb else (ins.address + 8)
            lit_va = pc_base + imm
            lo = bv.v2o(lit_va)
            if lo is not None and lo + 4 <= len(bv.data):
                lit_val, = struct.unpack_from("<I", bv.data, lo)
                note += f"  ; [0x{lit_va:x}] = 0x{lit_val:08x}"
                so = bv.v2o(lit_val)
                if so is not None and so + 4 <= len(bv.data):
                    s = bv.data[so : so + 40].split(b"\x00")[0]
                    if 3 <= len(s) <= 36 and all(32 <= b < 127 for b in s):
                        note += f' "{s.decode("ascii")}"' 
        print(f"  0x{ins.address:08x}: {hx:<10} {ins.mnemonic:<8} {ins.op_str}{note}")
        count += 1


def cmd_hexdump(args: argparse.Namespace) -> None:
    bv = BinView(resolve_bin(args.bin))
    addr = parse_int(args.addr)
    if args.file_offset:
        foff = addr
        va = bv.o2v(foff)
        buf = bv.data[foff : foff + args.length]
    else:
        va = addr
        foff, buf = bv.read_va(va, args.length)
    va_s = f"0x{va:08x}" if va is not None else "UNMAPPED"
    print(f"=== {bv.path.name} VA={va_s} FOFF=0x{foff:08x} len={len(buf)} ===")
    for i in range(0, len(buf), 16):
        chunk = buf[i : i + 16]
        hx = " ".join(f"{b:02x}" for b in chunk)
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        cur_va = (va + i) if va is not None else (foff + i)
        print(f"  0x{cur_va:08x}: {hx:<47}  |{asc}|")


def cmd_strings(args: argparse.Namespace) -> None:
    bv = BinView(resolve_bin(args.bin))
    flags = re.IGNORECASE if args.ignore_case else 0
    pat = re.compile(args.pattern.encode("utf-8"), flags)
    hits = []
    for m in pat.finditer(bv.data):
        if len(hits) >= args.limit:
            break
        start = m.start()
        while start > 0 and 32 <= bv.data[start - 1] < 127 and m.start() - start < 120:
            start -= 1
        end = m.end()
        while end < len(bv.data) and 32 <= bv.data[end] < 127 and end - m.end() < 120:
            end += 1
        s = bv.data[start:end].decode("ascii", errors="replace")
        va = bv.o2v(start)
        hits.append((va, start, s))
    print(f"Strings matching /{args.pattern}/ in {bv.path.name} (showing {len(hits)}, limit {args.limit}):")
    for va, foff, s in hits:
        va_s = f"0x{va:08x}" if va is not None else "UNMAPPED"
        print(f"  VA={va_s} FOFF=0x{foff:08x}  {s}")


def _scan_arm_thumb_calls(bv: BinView, target_va: int, limit: int) -> List[Tuple[int, str]]:
    target = target_va & ~1
    hits: List[Tuple[int, str]] = []
    data = bv.data
    for vaddr, filesz, off, _memsz, flags in bv.segs:
        if not (flags & 1):
            continue
        seg_end = off + filesz
        # 1) Thumb-2 BL / BLX (32-bit, halfword aligned)
        pos = off
        while pos + 4 <= seg_end and len(hits) < limit:
            hw1, hw2 = struct.unpack_from("<HH", data, pos)
            if (hw1 & 0xF800) == 0xF000 and ((hw2 & 0xD000) == 0xD000 or (hw2 & 0xD001) == 0xC000):
                S = (hw1 >> 10) & 1
                imm10 = hw1 & 0x3FF
                J1 = (hw2 >> 13) & 1
                J2 = (hw2 >> 11) & 1
                I1 = 1 ^ (J1 ^ S)
                I2 = 1 ^ (J2 ^ S)
                va = vaddr + (pos - off)
                is_blx = (hw2 & 0x1000) == 0
                if is_blx:
                    imm10L = (hw2 >> 1) & 0x3FF
                    off_val = (S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm10L << 2)
                    if S:
                        off_val -= 1 << 25
                    dest = ((va + 4) & ~3) + off_val
                    if dest == target:
                        hits.append((va, "T32 BLX"))
                else:
                    imm11 = hw2 & 0x7FF
                    off_val = (S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm11 << 1)
                    if S:
                        off_val -= 1 << 25
                    dest = (va + 4) + off_val
                    if dest == target:
                        hits.append((va, "T32 BL"))
            pos += 2
        # 2) ARM BL / BLX (32-bit, word aligned)
        pos = off
        while pos + 4 <= seg_end and len(hits) < limit:
            w, = struct.unpack_from("<I", data, pos)
            va = vaddr + (pos - off)
            if (w & 0x0F000000) == 0x0B000000 and (w >> 28) != 0xF:
                imm24 = w & 0xFFFFFF
                if imm24 & 0x800000:
                    imm24 -= 1 << 24
                dest = (va + 8) + (imm24 << 2)
                if dest == target:
                    hits.append((va, "ARM BL"))
            elif (w & 0xFE000000) == 0xFA000000:
                imm24 = w & 0xFFFFFF
                if imm24 & 0x800000:
                    imm24 -= 1 << 24
                H = (w >> 24) & 1
                dest = (va + 8) + (imm24 << 2) + (H << 1)
                if dest == target:
                    hits.append((va, "ARM BLX"))
            pos += 4
    return hits


def cmd_xref(args: argparse.Namespace) -> None:
    bv = BinView(resolve_bin(args.bin))
    target = parse_int(args.addr)
    print(f"=== XREF to 0x{target:08x} in {bv.path.name} (mode={args.mode}) ===")
    if args.mode in ("all", "ptr"):
        pats = [target]
        if (target & 1) == 0:
            pats.append(target | 1)
        else:
            pats.append(target & ~1)
        hits = []
        for val in pats:
            pat = struct.pack("<I", val)
            pos = 0
            while len(hits) < args.limit:
                idx = bv.data.find(pat, pos)
                if idx < 0:
                    break
                if idx % 4 == 0:
                    hits.append((bv.o2v(idx), idx, val))
                pos = idx + 4
        print(f"[ptr/u32] {len(hits)} hits (limit {args.limit}):")
        for va, foff, val in hits:
            va_s = f"0x{va:08x}" if va is not None else "UNMAPPED"
            print(f"  VA={va_s} FOFF=0x{foff:08x}  word=0x{val:08x}")
    if args.mode in ("all", "call"):
        calls = _scan_arm_thumb_calls(bv, target, args.limit)
        print(f"[branch BL/BLX] {len(calls)} hits (limit {args.limit}):")
        for va, kind in calls:
            foff = bv.v2o(va)
            print(f"  VA=0x{va:08x} FOFF=0x{foff:08x}  {kind}")


def cmd_logwin(args: argparse.Namespace) -> None:
    log_path = pathlib.Path(args.file) if args.file else DEFAULT_LOG
    if not log_path.is_absolute():
        log_path = ROOT / log_path
    lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()
    total = len(lines)
    if args.range:
        a, b = args.range.split(":")
        lo = max(1, int(a) if a else 1)
        hi = min(total, int(b) if b else total)
        print(f"=== {log_path.name} lines {lo}..{hi} / {total} ===")
        for idx in range(lo, hi + 1):
            print(f"{idx:>5}: {lines[idx - 1]}")
        return

    if args.tail:
        lo = max(1, total - args.tail + 1)
        print(f"=== {log_path.name} tail {args.tail} (lines {lo}..{total}) ===")
        for idx in range(lo, total + 1):
            print(f"{idx:>5}: {lines[idx - 1]}")
        return

    if not args.pattern:
        raise ValueError("Provide --pattern, --range, or --tail")
    pat = re.compile(args.pattern, re.IGNORECASE if args.ignore_case else 0)
    matched = [i for i, ln in enumerate(lines) if pat.search(ln)]
    print(f"=== {log_path.name}: {len(matched)} matches for /{args.pattern}/ (showing up to {args.limit}) ===")
    shown = 0
    last_printed = -1
    for idx in matched:
        if shown >= args.limit:
            break
        lo = max(0, idx - args.context)
        hi = min(total - 1, idx + args.context)
        if last_printed >= 0 and lo > last_printed + 1:
            print("  --")
        for j in range(max(lo, last_printed + 1), hi + 1):
            mark = ">" if j == idx else " "
            print(f"{mark}{j+1:>5}: {lines[j]}")
        last_printed = hi
        shown += 1


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="ZVE10-Astra ARM/Thumb ELF & log probe")
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("info", help="ELF header & PT_LOAD map")
    s.add_argument("bin")
    s.set_defaults(func=cmd_info)

    s = sub.add_parser("sym", help="Search ELF symbols")
    s.add_argument("bin")
    s.add_argument("pattern")
    s.add_argument("-i", "--ignore-case", action="store_true", default=True)
    s.add_argument("-n", "--limit", type=int, default=40)
    s.set_defaults(func=cmd_sym)

    s = sub.add_parser("dis", help="Disassemble ARM/Thumb code at VA or file offset")
    s.add_argument("bin")
    s.add_argument("addr")
    s.add_argument("-n", "--count", type=int, default=35)
    s.add_argument("-b", "--bytes", type=int, default=256)
    s.add_argument("--thumb", action="store_true")
    s.add_argument("--arm", action="store_true")
    s.add_argument("--file-offset", action="store_true")
    s.add_argument("--no-syms", dest="resolve_syms", action="store_false", default=True)
    s.set_defaults(func=cmd_dis)

    s = sub.add_parser("hexdump", help="Hexdump bytes at VA or file offset")
    s.add_argument("bin")
    s.add_argument("addr")
    s.add_argument("-l", "--length", type=int, default=64)
    s.add_argument("--file-offset", action="store_true")
    s.set_defaults(func=cmd_hexdump)

    s = sub.add_parser("strings", help="Search ASCII strings with VA/FOFF")
    s.add_argument("bin")
    s.add_argument("pattern")
    s.add_argument("-i", "--ignore-case", action="store_true", default=True)
    s.add_argument("-n", "--limit", type=int, default=30)
    s.set_defaults(func=cmd_strings)

    s = sub.add_parser("xref", help="Find u32 pointer and ARM/Thumb BL/BLX xrefs")
    s.add_argument("bin")
    s.add_argument("addr")
    s.add_argument("--mode", choices=["all", "ptr", "call"], default="all")
    s.add_argument("-n", "--limit", type=int, default=40)
    s.set_defaults(func=cmd_xref)

    s = sub.add_parser("logwin", help="Slice/grep ramlive or other log files")
    s.add_argument("-f", "--file", default=None)
    s.add_argument("-p", "--pattern", default=None)
    s.add_argument("-r", "--range", default=None, help="1-based start:end")
    s.add_argument("--tail", type=int, default=0)
    s.add_argument("-c", "--context", type=int, default=2)
    s.add_argument("-i", "--ignore-case", action="store_true", default=True)
    s.add_argument("-n", "--limit", type=int, default=40)
    s.set_defaults(func=cmd_logwin)

    return p


def main() -> None:
    args = build_parser().parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
