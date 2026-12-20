#!/usr/bin/env python3
"""
SPDX-License-Identifier: GPL-3.0-or-later

从上游开源仓库导入五代创意外观 (Creative Look) 四管线硬件色彩数据：
  1. Nolan `ZPLOOK01` v1/v2 (nolan2628/ZVE10-Plugin `assets/lut/zvp_default.zplook`)
  2. Dino  `ZVLOOK01` v2   (dino2048/ZV-E10-Custom-LUT `looks/bundles/02-sony-creative-11.bin`)

支持输出：
  - `--emit-header src/g4host_bridge_isp_liro_looks.h`：生成内置 10 档五代创意外观 C 头文件
  - `--emit-zplook <out.zplook>`：将 `ZVLOOK01` v2 转换为兼容 `ZPLOOK01` v2 格式包（供 SD 卡直读）
"""

from __future__ import annotations

import argparse
import struct
import urllib.request
import zlib
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NOLAN_ZPLOOK_URL = (
    "https://raw.githubusercontent.com/nolan2628/ZVE10-Plugin/main/assets/lut/zvp_default.zplook"
)
DINO_BUNDLE_URL = (
    "https://raw.githubusercontent.com/dino2048/ZV-E10-Custom-LUT/main/looks/bundles/02-sony-creative-11.bin"
)

ZPLOOK_MAGIC = b"ZPLOOK01"
ZPLOOK_HDR_SIZE = 24
ZPLOOK_ENTRY_V1 = 2600
ZPLOOK_ENTRY_V2 = 2656
ZPLOOK_EXT_DYN_CHROMA = 1

ZVLOOK_MAGIC = b"ZVLOOK01"
ZVLOOK_HDR_SIZE = 20
ZVLOOK_ENTRY_V1 = 2156
ZVLOOK_ENTRY_V2 = 2204

CH_MATRIX = 1 << 0
CH_COEF8 = 1 << 1
CH_GAMMA96 = 1 << 2
CH_LUT3D = 1 << 3

FLAG_MATRIX_MUL = 1 << 1
FLAG_DYN_CHROMA = 1 << 2

EXPS_STD = (2, 2, 3, 4, 4, 4, 4, 3, 3)
EXPS_G0S1 = (2, 2, 3, 4, 4, 4, 3, 3, 4)
EC_START = (0, 32, 64, 128, 256, 512, 1024, 2048, 4096)
EC_WIDTH = (32, 32, 64, 128, 256, 512, 1024, 2048, 4096)

K_ST_CORR_6500K = (-32, -32, -32, -32, 128, 128, 128, 128)
K_STOCK_COEF8_6500K = (-30, -45, -107, 11, 95, 90, 141, 89)
K_ST_CHROMA_D1 = (-20, 21, -33, 26, 1, -22, -5, -3)
K_ST_CHROMA_D2 = (-34, 22, -11, -18, 20, -33, 6, -11)

# 与 src/g4host_bridge_isp.h 五代 PID 0x4039 线码严格对齐的 10 个槽位
GEN5_SLOT_DEFS = [
    (0, 0x00, "ST", ("zve10m2-st", "zv1m2-st", "sony-st", "st")),
    (1, 0x01, "VV", ("zve10m2-vv", "zv1m2-vv", "sony-vv", "vv")),
    (2, 0x10, "VV2", ("zve10m2-vv2", "zv1m2-vv2", "sony-vv2", "vv2")),
    (3, 0x02, "NT", ("zve10m2-nt", "zv1m2-nt", "sony-nt", "nt")),
    (4, 0x03, "PT", ("zve10m2-pt", "zv1m2-pt", "sony-pt", "pt")),
    (5, 0x0F, "FL", ("zve10m2-fl", "zv1m2-fl", "sony-fl", "fl")),
    (6, 0x11, "IN", ("zve10m2-in", "zv1m2-in", "sony-in", "in")),
    (7, 0x12, "SH", ("zve10m2-sh", "zv1m2-sh", "sony-sh", "sh")),
    (8, 0x05, "BW", ("zve10m2-bw", "zv1m2-bw", "sony-bw", "bw")),
    (9, 0x0D, "SE", ("zve10m2-se", "zv1m2-se", "sony-se", "se")),
]


@dataclass
class LookPreset:
    ident: str
    name: str
    ch_mask: int
    flags: int
    photo_mat: list[int]
    live_mat: list[int]
    photo_coef: list[int]
    live_coef: list[int]
    lut_blend_y: int
    lut_blend_c: int
    lut_mode_flag: int
    lut_bypass_hi: int
    lut3d_hw: list[int]
    ec_sub0_y96: list[int]
    ec_sub1_y96: list[int]
    ec_sub0_exps: list[int]
    ec_sub1_exps: list[int]
    ext_flags: int
    dyn_d1: list[int]
    dyn_d2: list[int]
    dyn_ref_offset: list[int]


def _asr8(v: int) -> int:
    return (v >> 8) if v >= 0 else -(((-v) + 255) >> 8)


def _clamp(v: int, lo: int, hi: int) -> int:
    return lo if v < lo else (hi if v > hi else v)


def _build_ec_axis(exps: tuple[int, ...] | list[int]) -> list[int]:
    xs: list[int] = []
    for k in range(9):
        e = exps[k]
        if e > 6:
            raise ValueError(f"非法 EC 指数 {e}")
        n = 1 << e
        step = EC_WIDTH[k] >> e
        for j in range(n):
            v = EC_START[k] + step * (j + 1)
            xs.append(min(v, 8191))
    if len(xs) != 96:
        raise ValueError(f"EC 指数节点数应为 96，实际为 {len(xs)}")
    return xs


def resample_gamma_std_to_g0s1(y_std_10bit: list[int]) -> list[int]:
    """与 dino2048/ZV-E10-Custom-LUT stub_fl4.c::zvc_resample_gamma_g0s1 完全等价的 10-bit 分段重采样。"""
    src_x = _build_ec_axis(EXPS_STD)
    dst_x = _build_ec_axis(EXPS_G0S1)
    dst_y: list[int] = []
    j = 0
    prev = 0
    for x in dst_x:
        while j + 1 < 96 and src_x[j] < x:
            j += 1
        if x <= src_x[0]:
            y = y_std_10bit[0]
        elif x >= src_x[95]:
            y = y_std_10bit[95]
        elif src_x[j] == x:
            y = y_std_10bit[j]
        else:
            x0, x1 = src_x[j - 1], src_x[j]
            y0, y1 = y_std_10bit[j - 1], y_std_10bit[j]
            dx = x1 - x0
            y = (y0 + (((y1 - y0) * (x - x0) + (dx >> 1)) // dx)) if dx else y1
        y = max(prev, min(1023, y))
        dst_y.append(y)
        prev = y
    return dst_y


def _is_monochrome(ident: str, mat: list[int]) -> bool:
    low = ident.lower()
    if any(tok in low for tok in ("mono", "sepia", "-bw", "-se")) or low in ("bw", "se"):
        return True
    max_diff = 0
    for c in range(3):
        vals = (mat[c], mat[3 + c], mat[6 + c])
        d = max(vals) - min(vals)
        if d > max_diff:
            max_diff = d
    return max_diff <= 48


def parse_zplook(raw: bytes) -> list[LookPreset]:
    if len(raw) < ZPLOOK_HDR_SIZE + 4 or raw[:8] != ZPLOOK_MAGIC:
        raise ValueError("无效 ZPLOOK01 头")
    ver, cnt, stride, _hdr_flags = struct.unpack_from("<4I", raw, 8)
    if (ver == 1 and stride != ZPLOOK_ENTRY_V1) or (ver == 2 and stride != ZPLOOK_ENTRY_V2) or ver not in (1, 2):
        raise ValueError(f"不支持的 ZPLOOK 版本/步长: ver={ver} stride={stride}")
    if len(raw) != ZPLOOK_HDR_SIZE + cnt * stride + 4:
        raise ValueError("ZPLOOK 文件长度不匹配")
    outer_crc = struct.unpack_from("<I", raw, len(raw) - 4)[0]
    if (zlib.crc32(raw[:-4]) & 0xFFFFFFFF) != outer_crc:
        raise ValueError("ZPLOOK 外层 CRC32 校验失败")

    presets: list[LookPreset] = []
    for idx in range(cnt):
        e = raw[ZPLOOK_HDR_SIZE + idx * stride : ZPLOOK_HDR_SIZE + (idx + 1) * stride]
        if ver >= 2:
            ecrc = struct.unpack_from("<I", e, stride - 4)[0]
            if (zlib.crc32(e[:-4]) & 0xFFFFFFFF) != ecrc:
                raise ValueError(f"ZPLOOK 槽位 {idx} CRC32 校验失败")
        ident = e[:32].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        name = e[32:96].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        ch_mask, flags = struct.unpack_from("<II", e, 112)
        pmat = list(struct.unpack_from("<9h", e, 120))
        lmat = list(struct.unpack_from("<9h", e, 138))
        pcoef = list(struct.unpack_from("<8h", e, 156))
        lcoef = list(struct.unpack_from("<8h", e, 172))
        by, bc, mf, bh = e[188], e[189], e[190], e[191]
        lut3d = [w & 0x007F7F7F for w in struct.unpack_from("<405I", e, 192)]
        sub0 = list(struct.unpack_from("<96I", e, 1812))
        sub1 = list(struct.unpack_from("<96I", e, 2196))
        exps0 = list(e[2580:2589])
        exps1 = list(e[2589:2598])
        ext_flags = 0
        dyn_d1 = [0] * 8
        dyn_d2 = [0] * 8
        dyn_ref = [0] * 8
        if ver >= 2 and stride >= ZPLOOK_ENTRY_V2:
            ext_flags = struct.unpack_from("<I", e, 2600)[0]
            if ext_flags & ZPLOOK_EXT_DYN_CHROMA:
                dyn_d1 = list(struct.unpack_from("<8h", e, 2604))
                dyn_d2 = list(struct.unpack_from("<8h", e, 2620))
                dyn_ref = list(struct.unpack_from("<8h", e, 2636))
                flags |= FLAG_DYN_CHROMA
        if not _is_monochrome(ident, pmat) and (ch_mask & CH_COEF8) and not (ext_flags & ZPLOOK_EXT_DYN_CHROMA):
            ratios = [_clamp_f(pcoef[4 + i] / float(K_STOCK_COEF8_6500K[4 + i]), 0.25, 1.85) for i in range(4)]
            r_cross = _clamp_f(sum(ratios) * 0.25, 0.75, 1.25)
            for i in range(8):
                si = r_cross if i < 4 else ratios[i - 4]
                dyn_d1[i] = int(round(K_ST_CHROMA_D1[i] * si))
                dyn_d2[i] = int(round(K_ST_CHROMA_D2[i] * si))
                dyn_ref[i] = K_ST_CORR_6500K[i] + _asr8(dyn_d1[i] * 337)
            ext_flags |= ZPLOOK_EXT_DYN_CHROMA
            flags |= FLAG_DYN_CHROMA
        presets.append(
            LookPreset(
                ident=ident,
                name=name or ident,
                ch_mask=ch_mask,
                flags=flags,
                photo_mat=pmat,
                live_mat=lmat,
                photo_coef=pcoef,
                live_coef=lcoef,
                lut_blend_y=by or 32,
                lut_blend_c=bc or 32,
                lut_mode_flag=mf or 1,
                lut_bypass_hi=bh,
                lut3d_hw=lut3d,
                ec_sub0_y96=sub0,
                ec_sub1_y96=sub1,
                ec_sub0_exps=exps0,
                ec_sub1_exps=exps1,
                ext_flags=ext_flags,
                dyn_d1=dyn_d1,
                dyn_d2=dyn_d2,
                dyn_ref_offset=dyn_ref,
            )
        )
    return presets


def _clamp_f(v: float, lo: float, hi: float) -> float:
    return lo if v < lo else (hi if v > hi else v)


def parse_zvlook(raw: bytes) -> list[LookPreset]:
    if len(raw) < ZVLOOK_HDR_SIZE + 4 or raw[:8] != ZVLOOK_MAGIC:
        raise ValueError("无效 ZVLOOK01 头")
    ver, cnt, stride = struct.unpack_from("<3I", raw, 8)
    if (ver == 1 and stride != ZVLOOK_ENTRY_V1) or (ver == 2 and stride != ZVLOOK_ENTRY_V2) or ver not in (1, 2):
        raise ValueError(f"不支持的 ZVLOOK 版本/步长: ver={ver} stride={stride}")
    if len(raw) != ZVLOOK_HDR_SIZE + cnt * stride + 4:
        raise ValueError("ZVLOOK 文件长度不匹配")
    outer_crc = struct.unpack_from("<I", raw, len(raw) - 4)[0]
    if (zlib.crc32(raw[:-4]) & 0xFFFFFFFF) != outer_crc:
        raise ValueError("ZVLOOK 外层 CRC32 校验失败")

    presets: list[LookPreset] = []
    for idx in range(cnt):
        e = raw[ZVLOOK_HDR_SIZE + idx * stride : ZVLOOK_HDR_SIZE + (idx + 1) * stride]
        ecrc = struct.unpack_from("<I", e, stride - 4)[0]
        if (zlib.crc32(e[:-4]) & 0xFFFFFFFF) != ecrc:
            raise ValueError(f"ZVLOOK 槽位 {idx} CRC32 校验失败")
        ident = e[:32].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        name = e[32:96].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        flags_raw = struct.unpack_from("<I", e, 100)[0]
        grid_enabled = bool(flags_raw & 1)
        mat = list(struct.unpack_from("<9h", e, 112))
        gamma_10 = list(struct.unpack_from("<96I", e, 148))
        for j, y in enumerate(gamma_10):
            if y > 1023 or (j > 0 and y < gamma_10[j - 1]):
                raise ValueError(f"ZVLOOK 槽位 {idx} ({ident}) gamma96 非单调或越界")
        sub0_y = [min(65500, y << 6) for y in gamma_10]
        sub1_10 = resample_gamma_std_to_g0s1(gamma_10)
        sub1_y = [min(65500, y << 6) for y in sub1_10]
        lut3d = [w & 0x007F7F7F for w in struct.unpack_from("<405I", e, 532)] if grid_enabled else [0] * 405

        is_mono = _is_monochrome(ident, mat)
        if ver == 2:
            coef24 = list(struct.unpack_from("<24h", e, 2152))
            base = coef24[:8]
            dyn_d1 = coef24[8:16]
            dyn_d2 = coef24[16:24]
            dyn_ref = [K_ST_CORR_6500K[i] + _asr8(dyn_d1[i] * 337) for i in range(8)]
            src_coef = [
                _clamp(base[i] + dyn_ref[i], -255 if i < 4 else 0, 255)
                for i in range(8)
            ]
            ext_flags = 0 if is_mono else ZPLOOK_EXT_DYN_CHROMA
        else:
            coef8 = list(struct.unpack_from("<8h", e, 132))
            src_coef = [_clamp(coef8[i], -255 if i < 4 else 0, 255) for i in range(8)]
            dyn_d1 = [0] * 8
            dyn_d2 = [0] * 8
            dyn_ref = [0] * 8
            ext_flags = 0

        ch_mask = CH_MATRIX | CH_COEF8 | CH_GAMMA96 | (CH_LUT3D if grid_enabled else 0)
        out_flags = 0 if is_mono else (FLAG_DYN_CHROMA if ext_flags else 0)
        presets.append(
            LookPreset(
                ident=ident,
                name=name or ident,
                ch_mask=ch_mask,
                flags=out_flags,
                photo_mat=mat,
                live_mat=mat,
                photo_coef=src_coef,
                live_coef=src_coef,
                lut_blend_y=32,
                lut_blend_c=32,
                lut_mode_flag=1,
                lut_bypass_hi=0,
                lut3d_hw=lut3d,
                ec_sub0_y96=sub0_y,
                ec_sub1_y96=sub1_y,
                ec_sub0_exps=list(EXPS_STD),
                ec_sub1_exps=list(EXPS_G0S1),
                ext_flags=ext_flags,
                dyn_d1=dyn_d1,
                dyn_d2=dyn_d2,
                dyn_ref_offset=dyn_ref,
            )
        )
    return presets


def serialize_zplook(presets: list[LookPreset]) -> bytes:
    """将 LookPreset 列表序列化为 ZPLOOK01 v2（stride=2656，带单条与总 CRC32）。"""
    entries: list[bytes] = []
    for p in presets:
        buf = bytearray(ZPLOOK_ENTRY_V2)
        id_b = p.ident.encode("utf-8")[:31]
        nm_b = p.name.encode("utf-8")[:63]
        buf[0 : len(id_b)] = id_b
        buf[32 : 32 + len(nm_b)] = nm_b
        struct.pack_into("<II", buf, 112, p.ch_mask, p.flags)
        struct.pack_into("<9h", buf, 120, *p.photo_mat)
        struct.pack_into("<9h", buf, 138, *p.live_mat)
        struct.pack_into("<8h", buf, 156, *p.photo_coef)
        struct.pack_into("<8h", buf, 172, *p.live_coef)
        buf[188] = p.lut_blend_y & 0xFF
        buf[189] = p.lut_blend_c & 0xFF
        buf[190] = p.lut_mode_flag & 0xFF
        buf[191] = p.lut_bypass_hi & 0xFF
        struct.pack_into("<405I", buf, 192, *p.lut3d_hw)
        struct.pack_into("<96I", buf, 1812, *p.ec_sub0_y96)
        struct.pack_into("<96I", buf, 2196, *p.ec_sub1_y96)
        buf[2580:2589] = bytes(p.ec_sub0_exps[:9])
        buf[2589:2598] = bytes(p.ec_sub1_exps[:9])
        struct.pack_into("<I", buf, 2600, p.ext_flags)
        struct.pack_into("<8h", buf, 2604, *p.dyn_d1)
        struct.pack_into("<8h", buf, 2620, *p.dyn_d2)
        struct.pack_into("<8h", buf, 2636, *p.dyn_ref_offset)
        ecrc = zlib.crc32(buf[:-4]) & 0xFFFFFFFF
        struct.pack_into("<I", buf, ZPLOOK_ENTRY_V2 - 4, ecrc)
        entries.append(bytes(buf))
    hdr = struct.pack("<8s4I", ZPLOOK_MAGIC, 2, len(entries), ZPLOOK_ENTRY_V2, 0)
    body = hdr + b"".join(entries)
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def select_gen5_10(presets: list[LookPreset]) -> list[tuple[int, int, str, LookPreset]]:
    by_id = {p.ident.lower(): p for p in presets}
    out: list[tuple[int, int, str, LookPreset]] = []
    for slot, wire, label, aliases in GEN5_SLOT_DEFS:
        found = None
        for a in aliases:
            if a in by_id:
                found = by_id[a]
                break
        if found is None:
            raise KeyError(f"输入包缺少五代预设 {label} (尝试别名 {aliases})")
        out.append((slot, wire, label, found))
    return out


def _fmt_array(vals: list[int], per_line: int, hex_u32: bool = False) -> str:
    rows = []
    for i in range(0, len(vals), per_line):
        chunk = vals[i : i + per_line]
        if hex_u32:
            rows.append("            " + ", ".join(f"0x{v:08x}u" for v in chunk))
        else:
            rows.append("            " + ", ".join(str(v) for v in chunk))
    return ",\n".join(rows)


def render_c_header(selected: list[tuple[int, int, str, LookPreset]], source_desc: str) -> str:
    entries_txt: list[str] = []
    for slot, wire, label, p in selected:
        entries_txt.append(
            f"""    /* [{slot}] {label} (PID 0x4039 wire=0x{wire:02x}, id={p.ident}) */
    {{
        "{label}", 0x{wire:02x}u, 0x{p.ch_mask:02x}u, 0x{p.flags:02x}u,
        {{ {", ".join(str(v) for v in p.photo_mat)} }},
        {{ {", ".join(str(v) for v in p.live_mat)} }},
        {{ {", ".join(str(v) for v in p.photo_coef)} }},
        {{ {", ".join(str(v) for v in p.live_coef)} }},
        {p.lut_blend_y}u, {p.lut_blend_c}u, {p.lut_mode_flag}u, {p.lut_bypass_hi}u,
        {{ {", ".join(str(v) for v in p.dyn_d1)} }},
        {{ {", ".join(str(v) for v in p.dyn_d2)} }},
        {{ {", ".join(str(v) for v in p.dyn_ref_offset)} }},
        {{ {", ".join(f"{v}u" for v in p.ec_sub0_exps)} }},
        {{ {", ".join(f"{v}u" for v in p.ec_sub1_exps)} }},
        {{
{_fmt_array(p.ec_sub0_y96, 12)}
        }},
        {{
{_fmt_array(p.ec_sub1_y96, 12)}
        }},
        {{
{_fmt_array(p.lut3d_hw, 9, hex_u32=True)}
        }}
    }}"""
        )

    body = ",\n".join(entries_txt)
    return f"""#ifndef G4HOST_BRIDGE_ISP_LIRO_LOOKS_H
#define G4HOST_BRIDGE_ISP_LIRO_LOOKS_H

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * 自动生成文件 — 由 tools/looks/import_upstream_looks.py 生成。
 * 数据来源: {source_desc}
 *
 * 致谢 (GPL-3.0):
 *   - nolan2628/ZVE10-Plugin (zvp_default.zplook 五代原生实测 4 管线数据)
 *   - dino2048/ZV-E10-Custom-LUT (02-sony-creative-11.bin ZV-1 II 前向标定方案)
 */

#include <stdint.h>

#define G4LIRO_PRESET_COUNT 10u

typedef struct {{
    const char *name;
    uint8_t  g5_wire;
    uint32_t ch_mask;
    uint32_t flags;
    int16_t  photo_mat[9];
    int16_t  live_mat[9];
    int16_t  photo_coef[8];
    int16_t  live_coef[8];
    uint8_t  lut_blend_y;
    uint8_t  lut_blend_c;
    uint8_t  lut_mode_flag;
    uint8_t  lut_bypass_hi;
    int16_t  dyn_d1[8];
    int16_t  dyn_d2[8];
    int16_t  dyn_ref_offset[8];
    uint8_t  ec_sub0_exps[9];
    uint8_t  ec_sub1_exps[9];
    uint32_t ec_sub0_y96[96];
    uint32_t ec_sub1_y96[96];
    uint32_t lut3d_hw[405];
}} g4liro_preset_t;

static const g4liro_preset_t g_g4liro_builtin_presets[G4LIRO_PRESET_COUNT] = {{
{body}
}};

#endif /* G4HOST_BRIDGE_ISP_LIRO_LOOKS_H */
"""


def load_bundle_bytes(path_or_url: str) -> bytes:
    if path_or_url.startswith(("http://", "https://")):
        req = urllib.request.Request(path_or_url, headers={"User-Agent": "zve10-astra-importer"})
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.read()
    return Path(path_or_url).read_bytes()


def parse_any_bundle(raw: bytes) -> list[LookPreset]:
    if raw[:8] == ZPLOOK_MAGIC:
        return parse_zplook(raw)
    if raw[:8] == ZVLOOK_MAGIC:
        return parse_zvlook(raw)
    raise ValueError(f"未知包魔数: {raw[:8]!r}")


def main() -> int:
    ap = argparse.ArgumentParser(description="导入/转换 ZV-E10 五代创意外观四管线预设包")
    src_grp = ap.add_mutually_exclusive_group(required=True)
    src_grp.add_argument("--input", help="本地 .zplook 或 .bin 文件路径")
    src_grp.add_argument("--fetch-nolan", action="store_true", help="从 nolan2628/ZVE10-Plugin 拉取 zvp_default.zplook")
    src_grp.add_argument("--fetch-dino", action="store_true", help="从 dino2048/ZV-E10-Custom-LUT 拉取 02-sony-creative-11.bin")
    ap.add_argument("--emit-header", help="输出 C 头文件 (g4host_bridge_isp_liro_looks.h)")
    ap.add_argument("--emit-zplook", help="输出转换后的 ZPLOOK01 v2 .zplook 文件")
    args = ap.parse_args()

    if args.fetch_nolan:
        src_desc = "nolan2628/ZVE10-Plugin assets/lut/zvp_default.zplook"
        raw = load_bundle_bytes(NOLAN_ZPLOOK_URL)
    elif args.fetch_dino:
        src_desc = "dino2048/ZV-E10-Custom-LUT looks/bundles/02-sony-creative-11.bin"
        raw = load_bundle_bytes(DINO_BUNDLE_URL)
    else:
        src_desc = Path(args.input).name
        raw = load_bundle_bytes(args.input)

    presets = parse_any_bundle(raw)
    print(f"OK parsed {len(presets)} looks from {src_desc}")

    if args.emit_zplook:
        out_zp = Path(args.emit_zplook)
        out_zp.parent.mkdir(parents=True, exist_ok=True)
        out_zp.write_bytes(serialize_zplook(presets))
        print(f"OK wrote ZPLOOK01 v2 ({out_zp.stat().st_size} B) -> {out_zp}")

    if args.emit_header:
        selected = select_gen5_10(presets)
        hdr = render_c_header(selected, src_desc)
        out_h = Path(args.emit_header)
        out_h.parent.mkdir(parents=True, exist_ok=True)
        out_h.write_text(hdr, encoding="utf-8", newline="\n")
        print(f"OK wrote {len(selected)} Gen5 presets ({out_h.stat().st_size} B) -> {out_h}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
