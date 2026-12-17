#!/usr/bin/env python3
"""Fit Sony Gen 4 Picture Profile (PID 0x4066) .ini recipes from parsed DCP metrics.

Grounded strictly in the objective tone-curve and 3D HSV LUT deltas produced by
tools/looks/parse_dcp_creative_looks.py (never hardcoding look-specific tones),
this tool generates the 8 SD-card recipe files expected by src/g4host_bridge_isp.h:

    ASTRA/looks/{fl,vv2,in,sh,st,pt,nt,vv}.ini

All emitted `color_mode` (pp[0x08]) and `gamma` (pp[0x1a]) values strictly use
the verified Sony Gen 4 PID 0x4066 wire enums (never 0/1/2, which Gen 4 BIONZ X
rejects):
  - color_mode in {3, 4, 5, 6, 7, 8, 9, 10, 11, 21, 22}
  - gamma in {3..16}

It also provides a `validate` subcommand that checks .ini files against the exact
key names, legal Gen 4 wire enums, integer clamp ranges, and C buffer limits.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any, Mapping, Sequence

# Exact 8 Creative Look slots loaded by g4isp_load_custom_look_recipes_from_sd()
LOOK_NAMES: tuple[str, ...] = ("fl", "vv2", "in", "sh", "st", "pt", "nt", "vv")

# Verified Sony Gen 4 PID 0x4066 pp[0x08] PP_COLOR_MODE exact wire values
# (0=SCHROME is Gen 5 only; 1 and 2 are invalid on Gen 4 BIONZ X)
G4_COLOR_MODE_NAMES: dict[str, int] = {
    "PRO": 3,
    "ITU709_MATRIX": 4,
    "MOVIE": 5,
    "STILL": 6,
    "CINEMA": 7,
    "BW": 8,
    "SGAMUT": 9,
    "SGAMUT3": 10,
    "SGAMUT3_CINE": 11,
    "709": 21,
    "BT2020": 22,
}
G4_COLOR_MODE_BY_ID: dict[int, str] = {v: k for k, v in G4_COLOR_MODE_NAMES.items()}
VALID_G4_COLOR_MODES: frozenset[int] = frozenset(G4_COLOR_MODE_BY_ID.keys())

# Verified Sony Gen 4 PID 0x4066 pp[0x1a] PP_GAMMA_TYPE exact wire values
# (0=SCHROME is Gen 5 only; 1 and 2 are invalid on Gen 4 BIONZ X)
G4_GAMMA_NAMES: dict[str, int] = {
    "ITU709": 3,
    "MOVIE": 4,
    "STILL": 5,
    "CINE1": 6,
    "CINE2": 7,
    "CINE3": 8,
    "CINE4": 9,
    "SLOG2": 10,
    "ITU709_800": 11,
    "SLOG3": 12,
    "HLG1": 13,
    "HLG2": 14,
    "HLG3": 15,
    "HLG": 16,
}
G4_GAMMA_BY_ID: dict[int, str] = {v: k for k, v in G4_GAMMA_NAMES.items()}
VALID_G4_GAMMAS: frozenset[int] = frozenset(G4_GAMMA_BY_ID.keys())

# Exact 20 keys and inclusive [min, max] ranges aligned with Gen 4 PID 0x4066
# and g4isp_parse_pp_recipe_buf() in src/g4host_bridge_isp.h.
PP_FIELD_RANGES: dict[str, tuple[int, int]] = {
    "color_mode": (3, 22),
    "depth_r": (-7, 7),
    "depth_g": (-7, 7),
    "depth_b": (-7, 7),
    "depth_c": (-7, 7),
    "depth_m": (-7, 7),
    "depth_y": (-7, 7),
    "saturation": (-32, 32),
    "color_phase": (-7, 7),
    "black_level": (-15, 15),
    "black_gamma_range": (0, 2),
    "black_gamma_level": (-7, 7),
    "gamma": (3, 16),
    "knee_mode": (0, 1),
    "knee_auto_point": (0, 4),
    "knee_auto_sens": (0, 2),
    "knee_manual_point": (0, 12),
    "knee_manual_slope": (-5, 5),
    "detail_mode": (0, 1),
    "detail_level": (-7, 7),
}

# C parser buffer limits in src/g4host_bridge_isp.h:
#   char buf[4096];   (g4isp_load_custom_look_recipes_from_sd)
#   char line[256];   (g4isp_parse_pp_recipe_buf, NUL-terminated -> max 255 bytes)
MAX_INI_FILE_BYTES = 4096
MAX_INI_LINE_BYTES = 255

# Mapping from DCP 6-sector names to PP Color Depth keys
SECTOR_TO_DEPTH_KEY: tuple[tuple[str, str], ...] = (
    ("R", "depth_r"),
    ("G", "depth_g"),
    ("B", "depth_b"),
    ("C", "depth_c"),
    ("M", "depth_m"),
    ("Y", "depth_y"),
)


def _clamp_int(val: float, key: str) -> int:
    lo, hi = PP_FIELD_RANGES[key]
    iv = int(round(val))
    if iv < lo:
        return lo
    if iv > hi:
        return hi
    return iv


def fit_recipe_from_look_data(look_entry: Mapping[str, Any]) -> dict[str, int]:
    """Derive a 20-key Gen 4 Picture Profile recipe strictly from objective DCP deltas.

    All outputs are computed solely from `tone_delta_vs_baseline`,
    `hue_sectors_delta_vs_baseline`, and `global_hsv_delta_vs_baseline` relative to
    the baseline look (ST). When all deltas are zero (e.g. ST itself), the fitted
    recipe yields neutral offsets with valid Gen 4 wire codes:
      color_mode = 6 (STILL), gamma = 5 (STILL), all depths/saturation/color_phase/
      black_level/black_gamma_level/detail_level = 0.
    """
    td = look_entry["tone_delta_vs_baseline"]
    sd = look_entry["hue_sectors_delta_vs_baseline"]
    gd = look_entry["global_hsv_delta_vs_baseline"]

    black_delta = float(td.get("black_delta", 0.0))
    toe_delta = float(td.get("toe_delta", 0.0))
    shadow_delta = float(td.get("shadow_delta", 0.0))
    midtone_delta = float(td.get("midtone_delta", 0.0))
    highlight_delta = float(td.get("highlight_delta", 0.0))
    contrast_slope_delta = float(td.get("contrast_slope_delta", 0.0))

    global_hue_delta = float(gd.get("hue_delta_deg", 0.0))
    global_sat_delta = float(gd.get("sat_delta", 0.0))

    # 1. Global Saturation (-32..+32): +0.10 (+10% sat) ~= +4 steps
    saturation = _clamp_int(global_sat_delta * 40.0, "saturation")

    # 2. Global Color Phase (-7..+7): ~2.5 deg hue rotation per step
    color_phase = _clamp_int(global_hue_delta / 2.5, "color_phase")

    # 3. 6-Axis Color Depth (-7..+7):
    #    In Sony PP, positive Color Depth darkens/deepens a hue (negative val_delta)
    #    and reinforces per-hue residual chroma relative to global saturation.
    depths: dict[str, int] = {}
    for sector, depth_key in SECTOR_TO_DEPTH_KEY:
        sec_data = sd[sector]
        sec_val_delta = float(sec_data.get("val_delta", 0.0))
        sec_sat_delta = float(sec_data.get("sat_delta", 0.0))
        residual_sat = sec_sat_delta - global_sat_delta
        depths[depth_key] = _clamp_int(-sec_val_delta * 25.0 + residual_sat * 12.0, depth_key)

    # 4. Black Level (-15..+15): driven by curve black lift (x=0.0) and toe (x=0.02..0.05)
    black_level = _clamp_int(black_delta * 80.0 + toe_delta * 40.0, "black_level")

    # 5. Black Gamma Level (-7..+7) & Range (0=WIDE, 1=MIDDLE, 2=NARROW)
    black_gamma_level = _clamp_int(shadow_delta * 45.0, "black_gamma_level")
    if abs(shadow_delta) >= 0.04 or (
        abs(midtone_delta) >= 0.03 and (shadow_delta * midtone_delta > 0.0)
    ):
        black_gamma_range = 0  # WIDE
    elif abs(shadow_delta) >= 0.03 and abs(midtone_delta) < 0.015:
        black_gamma_range = 2  # NARROW
    else:
        black_gamma_range = 1  # MIDDLE

    # 6. Gamma (verified Gen 4 wire codes in 3..16; never 0/1/2):
    #    4=MOVIE (punchy), 5=STILL (neutral), 6=CINE1 (smooth roll-off),
    #    7=CINE2 (lifted midtones), 8=CINE3 (soft high-key).
    if contrast_slope_delta >= 0.12:
        gamma = G4_GAMMA_NAMES["MOVIE"]  # 4
    elif contrast_slope_delta <= -0.10 and midtone_delta >= 0.03:
        gamma = G4_GAMMA_NAMES["CINE3"]  # 8
    elif contrast_slope_delta <= -0.06 or highlight_delta <= -0.03:
        gamma = G4_GAMMA_NAMES["CINE1"]  # 6
    elif midtone_delta >= 0.025:
        gamma = G4_GAMMA_NAMES["CINE2"]  # 7
    else:
        gamma = G4_GAMMA_NAMES["STILL"]  # 5

    # 7. Color Mode (verified Gen 4 wire codes in {3..11, 21, 22}; never 0/1/2):
    #    3=PRO, 4=ITU709_MATRIX, 5=MOVIE, 6=STILL, 7=CINEMA
    if global_sat_delta <= -0.05 and abs(global_hue_delta) >= 2.0:
        color_mode = (
            G4_COLOR_MODE_NAMES["PRO"] if contrast_slope_delta >= 0.05 else G4_COLOR_MODE_NAMES["CINEMA"]
        )
    elif contrast_slope_delta >= 0.10 and global_sat_delta >= 0.05:
        color_mode = G4_COLOR_MODE_NAMES["MOVIE"]  # 5
    elif global_sat_delta <= -0.06 and contrast_slope_delta <= -0.05 and abs(global_hue_delta) < 2.0:
        color_mode = G4_COLOR_MODE_NAMES["ITU709_MATRIX"]  # 4
    else:
        color_mode = G4_COLOR_MODE_NAMES["STILL"]  # 6

    # 8. Knee (highlight roll-off): switch to MANUAL only when DCP highlight delta is significant
    knee_auto_point = 4
    knee_auto_sens = 1
    if abs(highlight_delta) >= 0.025:
        knee_mode = 1  # MANUAL
        knee_manual_point = _clamp_int(8.0 + highlight_delta * 35.0, "knee_manual_point")
        knee_manual_slope = _clamp_int(highlight_delta * 25.0, "knee_manual_slope")
    else:
        knee_mode = 0  # AUTO
        knee_manual_point = 8
        knee_manual_slope = 0

    # 9. Detail: Adobe DCP profiles do not encode spatial sharpening/acutance,
    #    so keep detail_level neutral (0) rather than inventing ungrounded sharpening.
    detail_mode = 1
    detail_level = 0

    return {
        "color_mode": color_mode,
        "depth_r": depths["depth_r"],
        "depth_g": depths["depth_g"],
        "depth_b": depths["depth_b"],
        "depth_c": depths["depth_c"],
        "depth_m": depths["depth_m"],
        "depth_y": depths["depth_y"],
        "saturation": saturation,
        "color_phase": color_phase,
        "black_level": black_level,
        "black_gamma_range": black_gamma_range,
        "black_gamma_level": black_gamma_level,
        "gamma": gamma,
        "knee_mode": knee_mode,
        "knee_auto_point": knee_auto_point,
        "knee_auto_sens": knee_auto_sens,
        "knee_manual_point": knee_manual_point,
        "knee_manual_slope": knee_manual_slope,
        "detail_mode": detail_mode,
        "detail_level": detail_level,
    }


def format_recipe_ini(
    look_code: str,
    recipe: Mapping[str, int],
    look_entry: Mapping[str, Any] | None = None,
) -> str:
    """Serialize a 20-key PP recipe to an SD-card ready ASTRA/looks/<look>.ini string."""
    cm_val = int(recipe["color_mode"])
    gm_val = int(recipe["gamma"])
    cm_name = G4_COLOR_MODE_BY_ID.get(cm_val, str(cm_val))
    gm_name = G4_GAMMA_BY_ID.get(gm_val, str(gm_val))

    lines: list[str] = [
        f"# ASTRA Gen 4 ISP Picture Profile recipe for Creative Look: {look_code.upper()}",
        "# Generated by tools/looks/fit_pp_recipes.py from Adobe DCP calibration data.",
        f"# Gen 4 PID 0x4066 wire enums: color_mode={cm_val} ({cm_name}), gamma={gm_val} ({gm_name})",
    ]
    if look_entry is not None:
        cam = look_entry.get("camera_model") or "unknown"
        pname = look_entry.get("profile_name") or look_code.upper()
        td = look_entry.get("tone_delta_vs_baseline", {})
        gd = look_entry.get("global_hsv_delta_vs_baseline", {})
        lines.append(f"# Source: {cam} / {pname}")
        lines.append(
            "# Tone dST: "
            f"blk={td.get('black_delta', 0.0):+.4f} "
            f"shd={td.get('shadow_delta', 0.0):+.4f} "
            f"mid={td.get('midtone_delta', 0.0):+.4f} "
            f"hi={td.get('highlight_delta', 0.0):+.4f} "
            f"slope={td.get('contrast_slope_delta', 0.0):+.4f}"
        )
        lines.append(
            "# Global HSV dST: "
            f"hue={gd.get('hue_delta_deg', 0.0):+.2f}deg "
            f"sat={gd.get('sat_delta', 0.0):+.4f} "
            f"val={gd.get('val_delta', 0.0):+.4f}"
        )
    lines.append("# Note: detail_level stays 0 (DCP profiles do not encode spatial sharpening).")
    lines.append("")

    for key in PP_FIELD_RANGES:
        lines.append(f"{key} = {int(recipe[key])}")

    lines.append("")
    return "\n".join(lines)


def _parse_field_value(key: str, val_str: str) -> tuple[int | None, str | None]:
    """Parse an INI field value, supporting symbolic Gen 4 names for color_mode and gamma."""
    upper = val_str.upper()
    if key == "color_mode" and upper in G4_COLOR_MODE_NAMES:
        return G4_COLOR_MODE_NAMES[upper], None
    if key == "gamma" and upper in G4_GAMMA_NAMES:
        return G4_GAMMA_NAMES[upper], None

    try:
        iv = int(val_str, 10)
    except ValueError:
        return None, f"key {key!r} value {val_str!r} is not a base-10 integer"

    if key == "color_mode":
        if iv not in VALID_G4_COLOR_MODES:
            allowed = sorted(VALID_G4_COLOR_MODES)
            return None, f"key 'color_mode' value {iv} is not a valid Gen 4 wire code (allowed: {allowed})"
        return iv, None

    if key == "gamma":
        if iv not in VALID_G4_GAMMAS:
            return None, f"key 'gamma' value {iv} is not a valid Gen 4 wire code (allowed: 3..16)"
        return iv, None

    lo, hi = PP_FIELD_RANGES[key]
    if iv < lo or iv > hi:
        return None, f"key {key!r} value {iv} out of allowed range [{lo}, {hi}]"
    return iv, None


def validate_ini_text(text: str, source_name: str = "<memory>") -> tuple[dict[str, int], list[str]]:
    """Validate an .ini text against Gen 4 PID 0x4066 and g4isp_parse_pp_recipe_buf() rules.

    Returns (parsed_values, errors). Empty `errors` means the file is valid.
    """
    errors: list[str] = []
    raw_bytes = text.encode("utf-8")
    if len(raw_bytes) > MAX_INI_FILE_BYTES:
        errors.append(
            f"{source_name}: file size {len(raw_bytes)} bytes exceeds C buffer limit {MAX_INI_FILE_BYTES}"
        )

    cleaned = text[1:] if text.startswith("\ufeff") else text
    parsed: dict[str, int] = {}

    for lineno, raw_line in enumerate(cleaned.splitlines(), start=1):
        line_bytes = len(raw_line.encode("utf-8"))
        if line_bytes > MAX_INI_LINE_BYTES:
            errors.append(
                f"{source_name}:{lineno}: line length {line_bytes} bytes exceeds C line buffer ({MAX_INI_LINE_BYTES})"
            )

        # Strip inline comments starting with '#' or ';' (matches C parser)
        stripped = raw_line
        for marker in ("#", ";"):
            idx = stripped.find(marker)
            if idx != -1:
                stripped = stripped[:idx]
        stripped = stripped.strip()
        if not stripped:
            continue

        if "=" not in stripped:
            errors.append(f"{source_name}:{lineno}: expected 'key = value', got {stripped!r}")
            continue

        raw_key, raw_val = stripped.split("=", 1)
        key = raw_key.strip().lower()
        val_str = raw_val.strip()

        if not key or not val_str:
            errors.append(f"{source_name}:{lineno}: empty key or value in {stripped!r}")
            continue

        if key not in PP_FIELD_RANGES:
            errors.append(f"{source_name}:{lineno}: unknown key {key!r}")
            continue

        if key in parsed:
            errors.append(f"{source_name}:{lineno}: duplicate key {key!r}")
            continue

        iv, err = _parse_field_value(key, val_str)
        if err is not None:
            errors.append(f"{source_name}:{lineno}: {err}")
            continue
        assert iv is not None
        parsed[key] = iv

    return parsed, errors


def validate_ini_file(path: Path | str) -> tuple[dict[str, int], list[str]]:
    p = Path(path)
    if not p.is_file():
        return {}, [f"{p}: file not found"]
    raw = p.read_bytes()
    if len(raw) > MAX_INI_FILE_BYTES:
        return {}, [f"{p}: file size {len(raw)} bytes exceeds C buffer limit {MAX_INI_FILE_BYTES}"]
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        return {}, [f"{p}: invalid UTF-8 encoding ({exc})"]
    return validate_ini_text(text, source_name=str(p))


def validate_targets(
    targets: Sequence[Path],
    require_all_8: bool = False,
) -> tuple[int, list[str]]:
    """Validate one or more .ini files or directories. Returns (files_checked, errors)."""
    errors: list[str] = []
    ini_files: list[Path] = []

    for target in targets:
        if target.is_dir():
            if require_all_8:
                for name in LOOK_NAMES:
                    expected = target / f"{name}.ini"
                    if not expected.is_file():
                        errors.append(f"{target}: missing required recipe file '{name}.ini'")
                    else:
                        ini_files.append(expected)
            else:
                found = sorted(p for p in target.iterdir() if p.is_file() and p.suffix.lower() == ".ini")
                if not found:
                    errors.append(f"{target}: no .ini files found in directory")
                ini_files.extend(found)
        elif target.is_file():
            ini_files.append(target)
        else:
            errors.append(f"{target}: path does not exist")

    for ini_path in ini_files:
        _, file_errors = validate_ini_file(ini_path)
        errors.extend(file_errors)

    return len(ini_files), errors


def fit_and_write_recipes(
    report: Mapping[str, Any],
    out_dir: Path | str,
    require_all_8: bool = False,
) -> dict[str, dict[str, int]]:
    """Fit recipes for all looks in `report` and write `<look>.ini` files into `out_dir`."""
    looks = report.get("looks") or {}
    if require_all_8:
        missing = [name for name in LOOK_NAMES if name not in looks]
        if missing:
            raise ValueError(f"Missing required looks in DCP report: {', '.join(missing)}")

    out_path = Path(out_dir)
    out_path.mkdir(parents=True, exist_ok=True)

    fitted_all: dict[str, dict[str, int]] = {}
    for code in LOOK_NAMES:
        if code not in looks:
            continue
        entry = looks[code]
        recipe = fit_recipe_from_look_data(entry)
        ini_text = format_recipe_ini(code, recipe, look_entry=entry)
        _, errs = validate_ini_text(ini_text, source_name=f"{code}.ini")
        if errs:
            raise ValueError("Internal validation failed: " + "; ".join(errs))
        (out_path / f"{code}.ini").write_text(ini_text, encoding="utf-8", newline="\n")
        fitted_all[code] = recipe

    return fitted_all


def _load_report_from_dcp_dir(dcp_dir: Path, camera: str | None, baseline: str) -> dict[str, Any]:
    tools_dir = Path(__file__).resolve().parent
    if str(tools_dir) not in sys.path:
        sys.path.insert(0, str(tools_dir))
    import parse_dcp_creative_looks as dcp_parser

    return dcp_parser.parse_dcp_directory(dcp_dir, camera_filter=camera, baseline_code=baseline)


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Fit and validate ASTRA/looks/*.ini Picture Profile recipes from DCP data."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_fit = sub.add_parser("fit", help="Fit .ini recipes from parsed DCP JSON or a .dcp directory.")
    src_group = p_fit.add_mutually_exclusive_group(required=True)
    src_group.add_argument(
        "--dcp-json",
        type=Path,
        help="Path to JSON output from parse_dcp_creative_looks.py.",
    )
    src_group.add_argument(
        "--dcp-dir",
        type=Path,
        help="Directory of Adobe .dcp files (parsed directly before fitting).",
    )
    p_fit.add_argument(
        "--camera",
        type=str,
        default=None,
        help="Optional camera filter when using --dcp-dir (e.g. 'ZV-1M2' or 'ILCE-7M4').",
    )
    p_fit.add_argument(
        "--baseline",
        type=str,
        default="st",
        help="Baseline look code when using --dcp-dir (default: st).",
    )
    p_fit.add_argument(
        "--out-dir",
        type=Path,
        required=True,
        help="Output directory to write ASTRA/looks/*.ini files.",
    )
    p_fit.add_argument(
        "--require-all-8",
        action="store_true",
        help="Fail if any of the 8 target looks (fl/vv2/in/sh/st/pt/nt/vv) is missing.",
    )
    p_fit.add_argument(
        "--summary-json",
        type=Path,
        default=None,
        help="Optional path to write fitted recipes summary JSON.",
    )

    p_val = sub.add_parser("validate", help="Validate .ini recipe file(s) or a looks directory.")
    p_val.add_argument(
        "targets",
        nargs="+",
        type=Path,
        help="One or more .ini files or directories containing .ini files.",
    )
    p_val.add_argument(
        "--require-all-8",
        action="store_true",
        help="Require all 8 target files (fl/vv2/in/sh/st/pt/nt/vv.ini) in directory targets.",
    )

    args = parser.parse_args(argv)

    if args.command == "fit":
        if args.dcp_json is not None:
            report = json.loads(args.dcp_json.read_text(encoding="utf-8"))
        else:
            report = _load_report_from_dcp_dir(args.dcp_dir, args.camera, args.baseline)

        fitted = fit_and_write_recipes(report, args.out_dir, require_all_8=args.require_all_8)
        if args.summary_json is not None:
            args.summary_json.parent.mkdir(parents=True, exist_ok=True)
            args.summary_json.write_text(
                json.dumps(
                    {
                        "camera_models": report.get("camera_models", []),
                        "baseline_look": report.get("baseline_look", "st"),
                        "recipes": fitted,
                    },
                    indent=2,
                    ensure_ascii=False,
                )
                + "\n",
                encoding="utf-8",
            )
        print(f"Generated {len(fitted)} recipe(s) in {args.out_dir}: {', '.join(f'{k}.ini' for k in fitted)}")
        return 0

    if args.command == "validate":
        count, errors = validate_targets(args.targets, require_all_8=args.require_all_8)
        if errors:
            for err in errors:
                print(f"ERROR: {err}", file=sys.stderr)
            return 1
        print(f"OK: validated {count} recipe file(s) with 0 errors.")
        return 0

    return 1


if __name__ == "__main__":
    raise SystemExit(main())
