#!/usr/bin/env python3
"""Pure-Python parser for Sony Gen 5 Creative Look Adobe DCP profiles.

Reads standard TIFF/IFD tags from Adobe DNG Camera Profile (.dcp) files:
  - 0xC614 UniqueCameraModel
  - 0xC6F8 ProfileName
  - 0xC6FC ProfileToneCurve (FLOAT pairs: x, y in [0, 1])
  - 0xC725 ProfileLookTableDims (LONG[3]: hue_divs, sat_divs, val_divs)
  - 0xC726 ProfileLookTableData (FLOAT[V*H*S*3]: hue_shift_deg, sat_scale, val_scale)
  - 0xC781 ProfileLookTableEncoding (LONG: 0=Linear, 1=sRGB; optional)

Computes objective quantitative metrics for each Creative Look relative to the
baseline look (default: ST / Standard):
  - Tone curve: black level (x=0.0), toe (x=0.02..0.05), shadow (0.10..0.25),
    midtone (0.40..0.60), highlight (0.75..0.90), and contrast slope
    (y(0.75) - y(0.25)) / 0.50.
  - 3D HSV Look Table: per-sector average Hue shift (deg), Saturation scale,
    and Value scale across the 6 primary/secondary hue sectors (R, Y, G, C, B, M),
    plus global chromatic averages.

Exports structured JSON and Markdown comparison reports.
"""

from __future__ import annotations

import argparse
import json
import math
import re
import struct
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any, Sequence

# Standard TIFF / DNG Camera Profile (DCP) tags
TAG_UNIQUE_CAMERA_MODEL = 0xC614
TAG_PROFILE_NAME = 0xC6F8
TAG_PROFILE_TONE_CURVE = 0xC6FC
TAG_PROFILE_LOOK_TABLE_DIMS = 0xC725
TAG_PROFILE_LOOK_TABLE_DATA = 0xC726
TAG_PROFILE_LOOK_TABLE_ENCODING = 0xC781

# TIFF magic numbers: 0x4352 ("CR") for Adobe DCP, 0x002A (42) for standard TIFF
VALID_TIFF_MAGICS = (0x4352, 0x002A)

# TIFF field type -> (struct format char, byte size)
TIFF_TYPE_FORMATS: dict[int, tuple[str, int]] = {
    1: ("B", 1),  # BYTE
    2: ("s", 1),  # ASCII
    3: ("H", 2),  # SHORT
    4: ("I", 4),  # LONG
    5: ("II", 8),  # RATIONAL
    6: ("b", 1),  # SBYTE
    7: ("B", 1),  # UNDEFINED
    8: ("h", 2),  # SSHORT
    9: ("i", 4),  # SLONG
    10: ("ii", 8),  # SRATIONAL
    11: ("f", 4),  # FLOAT
    12: ("d", 8),  # DOUBLE
}

# Target 8 Sony Gen 5 Creative Looks mapped to ASTRA/looks/*.ini
TARGET_LOOKS: tuple[str, ...] = ("fl", "vv2", "in", "sh", "st", "pt", "nt", "vv")

# Match order puts VV2 before VV so "Camera VV2" never matches "VV"
LOOK_MATCH_ORDER: tuple[str, ...] = ("vv2", "fl", "in", "sh", "st", "pt", "nt", "vv")

HUE_SECTORS: tuple[tuple[str, float], ...] = (
    ("R", 0.0),
    ("Y", 60.0),
    ("G", 120.0),
    ("C", 180.0),
    ("B", 240.0),
    ("M", 300.0),
)

TOE_SAMPLE_XS: tuple[float, ...] = (0.02, 0.05)
SHADOW_SAMPLE_XS: tuple[float, ...] = (0.10, 0.15, 0.20, 0.25)
MIDTONE_SAMPLE_XS: tuple[float, ...] = (0.40, 0.45, 0.50, 0.55, 0.60)
HIGHLIGHT_SAMPLE_XS: tuple[float, ...] = (0.75, 0.80, 0.85, 0.90)


class DCPParseError(ValueError):
    """Raised when a .dcp / TIFF file is malformed or missing required tags."""


@dataclass(frozen=True)
class SectorHSV:
    hue_deg: float
    sat_scale: float
    val_scale: float


@dataclass(frozen=True)
class ToneMetrics:
    black_y: float
    toe_y: float
    shadow_y: float
    midtone_y: float
    highlight_y: float
    contrast_slope: float


@dataclass(frozen=True)
class ParsedDCP:
    path: str
    look_code: str | None
    profile_name: str
    camera_model: str
    byte_order: str
    has_tone_curve: bool
    tone_curve_points: list[tuple[float, float]]
    tone_metrics: ToneMetrics
    has_look_table: bool
    look_table_dims: tuple[int, int, int] | None
    look_table_encoding: int | None
    hue_sectors: dict[str, SectorHSV]
    global_hsv: SectorHSV


def _decode_tiff_value(
    data: bytes,
    endian: str,
    field_type: int,
    count: int,
    value_offset_bytes: bytes,
) -> Any:
    if field_type not in TIFF_TYPE_FORMATS:
        return None
    fmt_char, unit_size = TIFF_TYPE_FORMATS[field_type]
    total_bytes = count * unit_size
    if total_bytes <= 4:
        raw = value_offset_bytes[:total_bytes]
    else:
        (offset,) = struct.unpack(endian + "I", value_offset_bytes)
        if offset + total_bytes > len(data):
            raise DCPParseError(
                f"Tag data out of bounds: offset={offset}, size={total_bytes}, file_size={len(data)}"
            )
        raw = data[offset : offset + total_bytes]

    if field_type == 2:  # ASCII
        text = raw.decode("utf-8", errors="replace")
        return text.split("\x00", 1)[0].strip()

    if field_type in (5, 10):  # RATIONAL / SRATIONAL
        vals = struct.unpack(endian + (fmt_char * count), raw)
        out: list[float] = []
        for i in range(0, len(vals), 2):
            num, den = vals[i], vals[i + 1]
            out.append(float(num) / float(den) if den != 0 else 0.0)
        return out

    return list(struct.unpack(endian + f"{count}{fmt_char}", raw))


def read_tiff_ifds(data: bytes) -> tuple[str, dict[int, Any]]:
    """Parse all chained TIFF IFDs from raw bytes and return (byte_order, tags)."""
    if len(data) < 8:
        raise DCPParseError(f"File too short ({len(data)} bytes) to be a TIFF/DCP header")

    bom = data[0:2]
    if bom == b"II":
        endian = "<"
        byte_order = "little"
    elif bom == b"MM":
        endian = ">"
        byte_order = "big"
    else:
        raise DCPParseError(f"Invalid TIFF/DCP byte order marker: {bom!r}")

    (magic,) = struct.unpack(endian + "H", data[2:4])
    if magic not in VALID_TIFF_MAGICS:
        raise DCPParseError(
            f"Unsupported TIFF/DCP magic 0x{magic:04X} (expected 0x4352 or 0x002A)"
        )

    (ifd_offset,) = struct.unpack(endian + "I", data[4:8])
    tags: dict[int, Any] = {}
    visited: set[int] = set()

    while ifd_offset != 0:
        if ifd_offset in visited:
            break
        visited.add(ifd_offset)
        if ifd_offset + 2 > len(data):
            raise DCPParseError(f"IFD offset 0x{ifd_offset:X} exceeds file size {len(data)}")

        (entry_count,) = struct.unpack(endian + "H", data[ifd_offset : ifd_offset + 2])
        entries_end = ifd_offset + 2 + entry_count * 12
        if entries_end + 4 > len(data):
            raise DCPParseError(
                f"IFD with {entry_count} entries at 0x{ifd_offset:X} exceeds file size {len(data)}"
            )

        cursor = ifd_offset + 2
        for _ in range(entry_count):
            tag, field_type, count = struct.unpack(endian + "HHI", data[cursor : cursor + 8])
            val_off = data[cursor + 8 : cursor + 12]
            cursor += 12
            if tag in (
                TAG_UNIQUE_CAMERA_MODEL,
                TAG_PROFILE_NAME,
                TAG_PROFILE_TONE_CURVE,
                TAG_PROFILE_LOOK_TABLE_DIMS,
                TAG_PROFILE_LOOK_TABLE_DATA,
                TAG_PROFILE_LOOK_TABLE_ENCODING,
            ):
                tags[tag] = _decode_tiff_value(data, endian, field_type, count, val_off)

        (ifd_offset,) = struct.unpack(endian + "I", data[entries_end : entries_end + 4])

    return byte_order, tags


def detect_look_code(profile_name: str, filename: str = "") -> str | None:
    """Detect Sony Creative Look code (fl/vv2/in/sh/st/pt/nt/vv) from ProfileName or filename."""
    candidates = [profile_name, Path(filename).stem if filename else ""]
    for text in candidates:
        if not text:
            continue
        upper = text.upper()
        for code in LOOK_MATCH_ORDER:
            token = code.upper()
            if re.search(rf"(?<![A-Z0-9]){re.escape(token)}(?![A-Z0-9])", upper):
                return code
    return None


def eval_tone_curve(points: Sequence[tuple[float, float]], x: float) -> float:
    """Evaluate a 1D piecewise-linear tone curve at x in [0.0, 1.0]."""
    if not points:
        return x
    if x <= points[0][0]:
        return points[0][1]
    if x >= points[-1][0]:
        return points[-1][1]
    for i in range(len(points) - 1):
        x0, y0 = points[i]
        x1, y1 = points[i + 1]
        if x0 <= x <= x1:
            if math.isclose(x1, x0):
                return y1
            t = (x - x0) / (x1 - x0)
            return y0 + t * (y1 - y0)
    return points[-1][1]


def compute_tone_metrics(points: Sequence[tuple[float, float]]) -> ToneMetrics:
    """Compute objective black, toe, shadow, midtone, highlight, and contrast slope metrics."""
    black_y = eval_tone_curve(points, 0.0)
    toe_y = sum(eval_tone_curve(points, x) for x in TOE_SAMPLE_XS) / len(TOE_SAMPLE_XS)
    shadow_y = sum(eval_tone_curve(points, x) for x in SHADOW_SAMPLE_XS) / len(SHADOW_SAMPLE_XS)
    midtone_y = sum(eval_tone_curve(points, x) for x in MIDTONE_SAMPLE_XS) / len(MIDTONE_SAMPLE_XS)
    highlight_y = sum(eval_tone_curve(points, x) for x in HIGHLIGHT_SAMPLE_XS) / len(
        HIGHLIGHT_SAMPLE_XS
    )
    contrast_slope = (eval_tone_curve(points, 0.75) - eval_tone_curve(points, 0.25)) / 0.50
    return ToneMetrics(
        black_y=black_y,
        toe_y=toe_y,
        shadow_y=shadow_y,
        midtone_y=midtone_y,
        highlight_y=highlight_y,
        contrast_slope=contrast_slope,
    )


def _assign_hue_sector(hue_deg: float) -> str:
    """Assign a hue angle in [0, 360) to the nearest of the 6 sectors (R, Y, G, C, B, M)."""
    h = hue_deg % 360.0
    best_name = "R"
    best_dist = 360.0
    for name, center in HUE_SECTORS:
        diff = abs(h - center)
        dist = min(diff, 360.0 - diff)
        if dist < best_dist:
            best_dist = dist
            best_name = name
    return best_name


def compute_hue_sector_averages(
    dims: tuple[int, int, int],
    table_data: Sequence[float],
) -> tuple[dict[str, SectorHSV], SectorHSV]:
    """Aggregate 3D ProfileLookTableData (V -> H -> S) into R/Y/G/C/B/M sector averages.

    Per DNG 1.2+ spec:
      - Table layout is Value (outer) -> Hue (middle) -> Saturation (inner),
        3 floats per entry: (hue_shift_deg, sat_scale, val_scale).
      - When sat_divs > 1, s=0 is the achromatic neutral axis (S=0), so chromatic
        hue-sector averages exclude s=0.
    """
    hue_divs, sat_divs, val_divs = dims
    expected_len = hue_divs * sat_divs * val_divs * 3
    if hue_divs <= 0 or sat_divs <= 0 or val_divs <= 0:
        raise DCPParseError(f"Invalid ProfileLookTableDims: {dims}")
    if len(table_data) != expected_len:
        raise DCPParseError(
            f"ProfileLookTableData length mismatch: got {len(table_data)}, expected {expected_len} for dims {dims}"
        )

    s_start = 1 if sat_divs > 1 else 0
    accum: dict[str, list[tuple[float, float, float]]] = {name: [] for name, _ in HUE_SECTORS}

    for v in range(val_divs):
        for h in range(hue_divs):
            hue_deg = (h * 360.0) / float(hue_divs)
            sector = _assign_hue_sector(hue_deg)
            for s in range(s_start, sat_divs):
                base = ((v * hue_divs + h) * sat_divs + s) * 3
                accum[sector].append(
                    (float(table_data[base]), float(table_data[base + 1]), float(table_data[base + 2]))
                )

    sectors: dict[str, SectorHSV] = {}
    for name, _ in HUE_SECTORS:
        entries = accum[name]
        if entries:
            n = float(len(entries))
            sectors[name] = SectorHSV(
                hue_deg=sum(e[0] for e in entries) / n,
                sat_scale=sum(e[1] for e in entries) / n,
                val_scale=sum(e[2] for e in entries) / n,
            )
        else:
            sectors[name] = SectorHSV(hue_deg=0.0, sat_scale=1.0, val_scale=1.0)

    n_sec = float(len(HUE_SECTORS))
    global_hsv = SectorHSV(
        hue_deg=sum(sectors[name].hue_deg for name, _ in HUE_SECTORS) / n_sec,
        sat_scale=sum(sectors[name].sat_scale for name, _ in HUE_SECTORS) / n_sec,
        val_scale=sum(sectors[name].val_scale for name, _ in HUE_SECTORS) / n_sec,
    )
    return sectors, global_hsv


def parse_dcp_bytes(data: bytes, path: str = "<memory>") -> ParsedDCP:
    """Parse a single .dcp binary payload into structured tone and HSV metrics."""
    byte_order, tags = read_tiff_ifds(data)

    profile_name = str(tags.get(TAG_PROFILE_NAME, "") or "")
    camera_model = str(tags.get(TAG_UNIQUE_CAMERA_MODEL, "") or "")
    look_code = detect_look_code(profile_name, path)

    raw_curve = tags.get(TAG_PROFILE_TONE_CURVE)
    if raw_curve is not None:
        if len(raw_curve) < 4 or len(raw_curve) % 2 != 0:
            raise DCPParseError(
                f"Invalid ProfileToneCurve length {len(raw_curve)} in {path} (expected even >= 4)"
            )
        curve_points = sorted(
            [(float(raw_curve[i]), float(raw_curve[i + 1])) for i in range(0, len(raw_curve), 2)],
            key=lambda p: p[0],
        )
        has_tone_curve = True
    else:
        curve_points = [(0.0, 0.0), (1.0, 1.0)]
        has_tone_curve = False

    tone_metrics = compute_tone_metrics(curve_points)

    raw_dims = tags.get(TAG_PROFILE_LOOK_TABLE_DIMS)
    raw_table = tags.get(TAG_PROFILE_LOOK_TABLE_DATA)
    raw_enc = tags.get(TAG_PROFILE_LOOK_TABLE_ENCODING)
    look_table_encoding = int(raw_enc[0]) if isinstance(raw_enc, list) and raw_enc else None

    if raw_table is not None:
        if not raw_dims or len(raw_dims) != 3:
            raise DCPParseError(
                f"ProfileLookTableData (0xC726) present without valid ProfileLookTableDims (0xC725) in {path}"
            )
        dims = (int(raw_dims[0]), int(raw_dims[1]), int(raw_dims[2]))
        hue_sectors, global_hsv = compute_hue_sector_averages(dims, raw_table)
        has_look_table = True
    else:
        dims = None
        hue_sectors = {
            name: SectorHSV(hue_deg=0.0, sat_scale=1.0, val_scale=1.0) for name, _ in HUE_SECTORS
        }
        global_hsv = SectorHSV(hue_deg=0.0, sat_scale=1.0, val_scale=1.0)
        has_look_table = False

    return ParsedDCP(
        path=str(path),
        look_code=look_code,
        profile_name=profile_name,
        camera_model=camera_model,
        byte_order=byte_order,
        has_tone_curve=has_tone_curve,
        tone_curve_points=curve_points,
        tone_metrics=tone_metrics,
        has_look_table=has_look_table,
        look_table_dims=dims,
        look_table_encoding=look_table_encoding,
        hue_sectors=hue_sectors,
        global_hsv=global_hsv,
    )


def parse_dcp_file(path: Path | str) -> ParsedDCP:
    p = Path(path)
    return parse_dcp_bytes(p.read_bytes(), path=str(p))


def build_comparison_report(
    parsed_items: Sequence[ParsedDCP],
    baseline_code: str = "st",
) -> dict[str, Any]:
    """Compute relative deltas of every parsed Creative Look against the baseline look (default: ST)."""
    baseline_key = baseline_code.lower()
    by_code: dict[str, ParsedDCP] = {}
    for item in parsed_items:
        if item.look_code is not None:
            by_code[item.look_code.lower()] = item

    if baseline_key not in by_code:
        available = sorted(by_code.keys())
        raise DCPParseError(
            f"Baseline look '{baseline_key}' not found among parsed DCPs (available: {available})"
        )

    base = by_code[baseline_key]
    camera_models = sorted({item.camera_model for item in by_code.values() if item.camera_model})

    ordered_codes = [c for c in TARGET_LOOKS if c in by_code] + [
        c for c in sorted(by_code.keys()) if c not in TARGET_LOOKS
    ]

    looks_out: dict[str, Any] = {}
    for code in ordered_codes:
        item = by_code[code]
        tm = item.tone_metrics
        btm = base.tone_metrics

        tone_delta = {
            "black_delta": round(tm.black_y - btm.black_y, 6),
            "toe_delta": round(tm.toe_y - btm.toe_y, 6),
            "shadow_delta": round(tm.shadow_y - btm.shadow_y, 6),
            "midtone_delta": round(tm.midtone_y - btm.midtone_y, 6),
            "highlight_delta": round(tm.highlight_y - btm.highlight_y, 6),
            "contrast_slope_delta": round(tm.contrast_slope - btm.contrast_slope, 6),
        }

        sector_deltas: dict[str, dict[str, float]] = {}
        for name, _ in HUE_SECTORS:
            cur = item.hue_sectors[name]
            ref = base.hue_sectors[name]
            sector_deltas[name] = {
                "hue_delta_deg": round(cur.hue_deg - ref.hue_deg, 4),
                "sat_delta": round(cur.sat_scale - ref.sat_scale, 6),
                "val_delta": round(cur.val_scale - ref.val_scale, 6),
            }

        global_delta = {
            "hue_delta_deg": round(item.global_hsv.hue_deg - base.global_hsv.hue_deg, 4),
            "sat_delta": round(item.global_hsv.sat_scale - base.global_hsv.sat_scale, 6),
            "val_delta": round(item.global_hsv.val_scale - base.global_hsv.val_scale, 6),
        }

        looks_out[code] = {
            "look_code": code,
            "profile_name": item.profile_name,
            "camera_model": item.camera_model,
            "source_file": Path(item.path).name,
            "byte_order": item.byte_order,
            "has_tone_curve": item.has_tone_curve,
            "tone_curve_point_count": len(item.tone_curve_points),
            "has_look_table": item.has_look_table,
            "look_table_dims": list(item.look_table_dims) if item.look_table_dims else None,
            "look_table_encoding": item.look_table_encoding,
            "tone_absolute": {k: round(v, 6) for k, v in asdict(tm).items()},
            "tone_delta_vs_baseline": tone_delta,
            "hue_sectors_absolute": {
                name: {k: round(v, 6) for k, v in asdict(item.hue_sectors[name]).items()}
                for name, _ in HUE_SECTORS
            },
            "hue_sectors_delta_vs_baseline": sector_deltas,
            "global_hsv_absolute": {k: round(v, 6) for k, v in asdict(item.global_hsv).items()},
            "global_hsv_delta_vs_baseline": global_delta,
        }

    return {
        "schema_version": 1,
        "baseline_look": baseline_key,
        "camera_models": camera_models,
        "look_count": len(looks_out),
        "missing_target_looks": [c for c in TARGET_LOOKS if c not in looks_out],
        "looks": looks_out,
    }


def render_markdown_report(report: dict[str, Any]) -> str:
    """Render a concise, human-readable Markdown report from a comparison report dict."""
    baseline = str(report["baseline_look"]).upper()
    cameras = ", ".join(report.get("camera_models") or ["(unspecified)"])
    lines: list[str] = [
        f"# Sony Creative Look DCP 客观量化报告（基准：{baseline}）",
        "",
        f"- **相机型号**: {cameras}",
        f"- **已解析外观数**: {report['look_count']}",
    ]
    missing = report.get("missing_target_looks") or []
    if missing:
        lines.append(f"- **缺失目标外观**: {', '.join(c.upper() for c in missing)}")

    lines.extend(
        [
            "",
            f"## 1. 影调曲线偏移（相对 {baseline}）",
            "",
            "| Look | ProfileName | Black Δ | Toe Δ | Shadow Δ | Midtone Δ | Highlight Δ | Contrast Slope Δ | Global Sat Δ | Global Hue Δ (°) |",
            "|------|-------------|--------:|------:|---------:|----------:|------------:|-----------------:|-------------:|-----------------:|",
        ]
    )

    for code, entry in report["looks"].items():
        td = entry["tone_delta_vs_baseline"]
        gd = entry["global_hsv_delta_vs_baseline"]
        lines.append(
            f"| `{code.upper()}` | {entry['profile_name'] or '-'} "
            f"| {td['black_delta']:+.4f} | {td['toe_delta']:+.4f} "
            f"| {td['shadow_delta']:+.4f} | {td['midtone_delta']:+.4f} "
            f"| {td['highlight_delta']:+.4f} | {td['contrast_slope_delta']:+.4f} "
            f"| {gd['sat_delta']:+.4f} | {gd['hue_delta_deg']:+.2f} |"
        )

    lines.extend(
        [
            "",
            f"## 2. 六大色相区平均 HSV 偏移（相对 {baseline}）",
            "",
            "| Look | R (H° / S / V) | Y (H° / S / V) | G (H° / S / V) | C (H° / S / V) | B (H° / S / V) | M (H° / S / V) |",
            "|------|----------------|----------------|----------------|----------------|----------------|----------------|",
        ]
    )

    for code, entry in report["looks"].items():
        sd = entry["hue_sectors_delta_vs_baseline"]
        cells = []
        for sec, _ in HUE_SECTORS:
            s = sd[sec]
            cells.append(f"{s['hue_delta_deg']:+.1f}° / {s['sat_delta']:+.3f} / {s['val_delta']:+.3f}")
        lines.append(f"| `{code.upper()}` | " + " | ".join(cells) + " |")

    lines.append("")
    return "\n".join(lines)


def discover_dcp_files(
    input_dir: Path | None,
    files: Sequence[Path],
    camera_filter: str | None = None,
) -> list[Path]:
    found: list[Path] = []
    if input_dir is not None:
        if not input_dir.is_dir():
            raise FileNotFoundError(f"Input directory not found: {input_dir}")
        for p in sorted(input_dir.rglob("*")):
            if p.is_file() and p.suffix.lower() == ".dcp":
                if camera_filter and camera_filter.lower() not in str(p).lower():
                    continue
                found.append(p)
    for f in files:
        if not f.is_file():
            raise FileNotFoundError(f"DCP file not found: {f}")
        found.append(f)
    # Deduplicate preserving order
    unique: list[Path] = []
    seen: set[Path] = set()
    for p in found:
        rp = p.resolve()
        if rp not in seen:
            seen.add(rp)
            unique.append(p)
    return unique


def parse_dcp_directory(
    input_dir: Path | str,
    camera_filter: str | None = None,
    baseline_code: str = "st",
) -> dict[str, Any]:
    """Parse all target Creative Look .dcp files in a directory and return the comparison report."""
    paths = discover_dcp_files(Path(input_dir), [], camera_filter=camera_filter)
    if not paths:
        raise DCPParseError(f"No .dcp files found in {input_dir}")
    parsed = [parse_dcp_file(p) for p in paths]
    if camera_filter:
        # Also allow filtering by embedded UniqueCameraModel when filename doesn't contain it
        filtered = [
            item
            for item in parsed
            if camera_filter.lower() in item.camera_model.lower()
            or camera_filter.lower() in Path(item.path).name.lower()
        ]
        if filtered:
            parsed = filtered
    return build_comparison_report(parsed, baseline_code=baseline_code)


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Parse Sony Gen 5 Creative Look .dcp files and export JSON/Markdown reports."
    )
    parser.add_argument(
        "files",
        nargs="*",
        type=Path,
        help="Optional explicit .dcp file paths to parse.",
    )
    parser.add_argument(
        "--input-dir",
        type=Path,
        default=None,
        help="Directory containing Sony Creative Look .dcp files (searched recursively).",
    )
    parser.add_argument(
        "--camera",
        type=str,
        default=None,
        help="Optional camera model substring filter (e.g. 'ZV-1M2' or 'ILCE-7M4').",
    )
    parser.add_argument(
        "--baseline",
        type=str,
        default="st",
        help="Baseline look code for relative deltas (default: st).",
    )
    parser.add_argument(
        "--json-out",
        type=Path,
        default=None,
        help="Path to write structured JSON report.",
    )
    parser.add_argument(
        "--md-out",
        type=Path,
        default=None,
        help="Path to write Markdown comparison report.",
    )
    args = parser.parse_args(argv)

    if args.input_dir is None and not args.files:
        parser.error("Provide --input-dir or at least one .dcp file path.")

    dcp_paths = discover_dcp_files(args.input_dir, args.files, camera_filter=args.camera)
    if not dcp_paths:
        print("Error: no matching .dcp files found.", file=sys.stderr)
        return 1

    parsed = [parse_dcp_file(p) for p in dcp_paths]
    report = build_comparison_report(parsed, baseline_code=args.baseline)
    md_text = render_markdown_report(report)

    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    if args.md_out is not None:
        args.md_out.parent.mkdir(parents=True, exist_ok=True)
        args.md_out.write_text(md_text, encoding="utf-8")

    if args.json_out is None and args.md_out is None:
        print(md_text)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
