"""Unit tests for tools/looks/parse_dcp_creative_looks.py and tools/looks/fit_pp_recipes.py."""

from __future__ import annotations

import json
import struct
import sys
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[1]
LOOKS_TOOLS_DIR = REPO_ROOT / "tools" / "looks"
if str(LOOKS_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(LOOKS_TOOLS_DIR))

import fit_pp_recipes as fitter
import parse_dcp_creative_looks as parser


def build_synthetic_dcp(
    *,
    profile_name: str,
    camera_model: str = "Sony ZV-1M2",
    tone_curve: list[tuple[float, float]] | None = None,
    look_dims: tuple[int, int, int] = (6, 2, 2),
    sector_hsv: dict[str, tuple[float, float, float]] | None = None,
    byte_order: str = "little",
    magic: int = 0x4352,
    include_look_table: bool = True,
) -> bytes:
    """Synthesize a minimal valid TIFF/DCP binary containing standard DNG profile tags.

    When `look_dims` has `hue_divs=6`, hue indices 0..5 map directly to R, Y, G, C, B, M.
    For `sat_divs > 1`, `s=0` is filled with a sentinel (99.0, 0.1, 0.1) so tests verify
    that the achromatic neutral axis is excluded from chromatic hue-sector averages.
    """
    endian = "<" if byte_order == "little" else ">"
    bom = b"II" if byte_order == "little" else b"MM"

    entries: list[tuple[int, int, int, bytes]] = []

    def add_ascii(tag: int, text: str) -> None:
        raw = text.encode("utf-8") + b"\x00"
        entries.append((tag, 2, len(raw), raw))

    def add_longs(tag: int, vals: list[int]) -> None:
        raw = struct.pack(endian + f"{len(vals)}I", *vals)
        entries.append((tag, 4, len(vals), raw))

    def add_floats(tag: int, vals: list[float]) -> None:
        raw = struct.pack(endian + f"{len(vals)}f", *vals)
        entries.append((tag, 11, len(vals), raw))

    add_ascii(parser.TAG_UNIQUE_CAMERA_MODEL, camera_model)
    add_ascii(parser.TAG_PROFILE_NAME, profile_name)

    if tone_curve is not None:
        flat_curve: list[float] = []
        for x, y in tone_curve:
            flat_curve.extend([float(x), float(y)])
        add_floats(parser.TAG_PROFILE_TONE_CURVE, flat_curve)

    if include_look_table:
        hue_divs, sat_divs, val_divs = look_dims
        add_longs(parser.TAG_PROFILE_LOOK_TABLE_DIMS, [hue_divs, sat_divs, val_divs])
        add_longs(parser.TAG_PROFILE_LOOK_TABLE_ENCODING, [1])

        sec_map = sector_hsv or {}
        lut: list[float] = []
        for _v in range(val_divs):
            for h in range(hue_divs):
                hue_deg = (h * 360.0) / float(hue_divs)
                sec_name = parser._assign_hue_sector(hue_deg)
                target = sec_map.get(sec_name, (0.0, 1.0, 1.0))
                for s in range(sat_divs):
                    if sat_divs > 1 and s == 0:
                        lut.extend([99.0, 0.1, 0.1])
                    else:
                        lut.extend([float(target[0]), float(target[1]), float(target[2])])
        add_floats(parser.TAG_PROFILE_LOOK_TABLE_DATA, lut)

    entries.sort(key=lambda e: e[0])

    ifd_offset = 8
    header = bom + struct.pack(endian + "HI", magic, ifd_offset)
    ifd_size = 2 + len(entries) * 12 + 4
    data_offset = ifd_offset + ifd_size

    ifd_body = bytearray(struct.pack(endian + "H", len(entries)))
    payload = bytearray()

    for tag, ftype, count, raw in entries:
        if len(raw) <= 4:
            val_field = raw.ljust(4, b"\x00")
        else:
            offset = data_offset + len(payload)
            val_field = struct.pack(endian + "I", offset)
            payload.extend(raw)
            if len(payload) % 2 == 1:
                payload.append(0)
        ifd_body.extend(struct.pack(endian + "HHI", tag, ftype, count))
        ifd_body.extend(val_field)

    ifd_body.extend(struct.pack(endian + "I", 0))  # next_ifd_offset = 0
    return header + bytes(ifd_body) + bytes(payload)


def _create_full_8_dcp_dir(root: Path, camera_model: str = "Sony ZV-1M2") -> Path:
    """Create a complete 8-file synthetic Creative Look DCP directory for end-to-end tests."""
    st_curve = [(0.0, 0.0), (0.25, 0.25), (0.50, 0.50), (0.75, 0.75), (1.0, 1.0)]
    specs = {
        "ST": (st_curve, {}),
        "FL": (
            [(0.0, 0.0), (0.05, 0.03), (0.25, 0.21), (0.50, 0.49), (0.75, 0.78), (1.0, 1.0)],
            {
                "R": (-3.0, 0.90, 0.92),
                "Y": (-2.0, 0.94, 0.98),
                "G": (-4.0, 0.88, 0.94),
                "C": (-2.0, 0.92, 0.92),
                "B": (-3.0, 0.90, 0.88),
                "M": (-2.0, 0.90, 1.02),
            },
        ),
        "VV2": (
            [(0.0, 0.02), (0.05, 0.07), (0.25, 0.30), (0.50, 0.54), (0.75, 0.79), (1.0, 1.0)],
            {
                "R": (-2.0, 1.15, 0.96),
                "Y": (-1.0, 1.18, 0.95),
                "G": (-3.0, 1.25, 0.90),
                "C": (-4.0, 1.24, 0.90),
                "B": (-5.0, 1.28, 0.86),
                "M": (-2.0, 1.12, 1.00),
            },
        ),
        "IN": (
            [(0.0, 0.05), (0.05, 0.09), (0.25, 0.30), (0.50, 0.51), (0.75, 0.71), (1.0, 0.96)],
            {
                "R": (5.0, 0.80, 1.04),
                "Y": (6.0, 0.85, 0.96),
                "G": (5.0, 0.84, 0.94),
                "C": (4.0, 0.86, 0.94),
                "B": (5.0, 0.78, 1.06),
                "M": (5.0, 0.82, 1.04),
            },
        ),
        "SH": (
            [(0.0, 0.06), (0.05, 0.12), (0.25, 0.35), (0.50, 0.58), (0.75, 0.78), (1.0, 1.0)],
            {
                "R": (-2.0, 0.85, 1.04),
                "Y": (-1.0, 0.86, 1.04),
                "G": (-1.0, 0.88, 1.02),
                "C": (-2.0, 0.84, 1.04),
                "B": (-2.0, 0.82, 1.08),
                "M": (-1.0, 0.88, 0.98),
            },
        ),
        "PT": (
            [(0.0, 0.01), (0.05, 0.06), (0.25, 0.27), (0.50, 0.51), (0.75, 0.73), (1.0, 1.0)],
            {
                "R": (-2.0, 1.02, 0.97),
                "Y": (-2.0, 0.96, 1.03),
                "G": (0.0, 1.00, 1.00),
                "C": (0.0, 1.00, 1.00),
                "B": (-1.0, 1.00, 1.00),
                "M": (-2.0, 1.03, 0.97),
            },
        ),
        "NT": (
            [(0.0, 0.02), (0.05, 0.07), (0.25, 0.29), (0.50, 0.50), (0.75, 0.71), (1.0, 1.0)],
            {
                "R": (0.0, 0.86, 1.00),
                "Y": (0.0, 0.86, 1.00),
                "G": (0.0, 0.86, 1.00),
                "C": (0.0, 0.86, 1.00),
                "B": (0.0, 0.86, 1.00),
                "M": (0.0, 0.86, 1.00),
            },
        ),
        "VV": (
            [(0.0, 0.0), (0.05, 0.02), (0.25, 0.20), (0.50, 0.50), (0.75, 0.82), (1.0, 1.0)],
            {
                "R": (3.0, 1.22, 0.90),
                "Y": (2.0, 1.18, 0.96),
                "G": (1.0, 1.16, 0.96),
                "C": (2.0, 1.14, 0.98),
                "B": (3.0, 1.20, 0.92),
                "M": (3.0, 1.22, 0.92),
            },
        ),
    }

    root.mkdir(parents=True, exist_ok=True)
    for code, (curve, hsv) in specs.items():
        raw = build_synthetic_dcp(
            profile_name=f"Camera {code}",
            camera_model=camera_model,
            tone_curve=curve,
            sector_hsv=hsv,
        )
        (root / f"{camera_model} Camera {code}.dcp").write_bytes(raw)
    return root


def test_parse_dcp_little_and_big_endian_and_magic() -> None:
    curve = [(0.0, 0.04), (0.5, 0.55), (1.0, 1.0)]
    hsv = {
        "R": (4.0, 1.20, 0.90),
        "Y": (-2.0, 0.95, 1.05),
        "G": (1.0, 1.10, 0.98),
        "C": (-5.0, 1.05, 0.92),
        "B": (-6.0, 1.30, 0.85),
        "M": (2.0, 0.90, 1.00),
    }

    for bo, magic in [("little", 0x4352), ("big", 0x4352), ("little", 0x002A), ("big", 0x002A)]:
        raw = build_synthetic_dcp(
            profile_name="Camera VV2",
            camera_model="Sony ILCE-7M4",
            tone_curve=curve,
            sector_hsv=hsv,
            byte_order=bo,
            magic=magic,
        )
        parsed = parser.parse_dcp_bytes(raw, path="Sony ILCE-7M4 Camera VV2.dcp")
        assert parsed.byte_order == bo
        assert parsed.look_code == "vv2"
        assert parsed.profile_name == "Camera VV2"
        assert parsed.camera_model == "Sony ILCE-7M4"
        assert parsed.has_tone_curve is True
        assert parsed.has_look_table is True
        assert parsed.look_table_dims == (6, 2, 2)
        assert parsed.tone_metrics.black_y == pytest.approx(0.04, abs=1e-5)
        assert parsed.tone_metrics.midtone_y == pytest.approx(0.5464, abs=1e-5)
        assert parsed.hue_sectors["R"].hue_deg == pytest.approx(4.0, abs=1e-4)
        assert parsed.hue_sectors["R"].sat_scale == pytest.approx(1.20, abs=1e-4)
        assert parsed.hue_sectors["B"].val_scale == pytest.approx(0.85, abs=1e-4)


def test_detect_look_code_distinguishes_vv2_and_vv() -> None:
    assert parser.detect_look_code("Camera VV2", "") == "vv2"
    assert parser.detect_look_code("Camera VV", "") == "vv"
    assert parser.detect_look_code("", "Sony ZV-1M2 Camera FL.dcp") == "fl"
    assert parser.detect_look_code("", "in.dcp") == "in"
    assert parser.detect_look_code("Camera Unknown", "foo.dcp") is None


def test_parse_cli_exports_json_and_markdown(tmp_path: Path) -> None:
    dcp_dir = _create_full_8_dcp_dir(tmp_path / "dcps")
    json_out = tmp_path / "out" / "metrics.json"
    md_out = tmp_path / "out" / "report.md"

    rc = parser.main(
        [
            "--input-dir",
            str(dcp_dir),
            "--camera",
            "ZV-1M2",
            "--baseline",
            "st",
            "--json-out",
            str(json_out),
            "--md-out",
            str(md_out),
        ]
    )
    assert rc == 0
    assert json_out.is_file()
    assert md_out.is_file()

    report = json.loads(json_out.read_text(encoding="utf-8"))
    assert report["look_count"] == 8
    assert report["missing_target_looks"] == []
    assert report["baseline_look"] == "st"

    st_td = report["looks"]["st"]["tone_delta_vs_baseline"]
    assert all(v == pytest.approx(0.0, abs=1e-6) for v in st_td.values())
    st_gd = report["looks"]["st"]["global_hsv_delta_vs_baseline"]
    assert all(v == pytest.approx(0.0, abs=1e-6) for v in st_gd.values())

    assert report["looks"]["sh"]["tone_delta_vs_baseline"]["black_delta"] == pytest.approx(0.06, abs=1e-5)
    assert report["looks"]["vv"]["tone_delta_vs_baseline"]["contrast_slope_delta"] > 0.15
    assert report["looks"]["vv2"]["hue_sectors_delta_vs_baseline"]["B"]["sat_delta"] == pytest.approx(
        0.28, abs=1e-4
    )

    md_text = md_out.read_text(encoding="utf-8")
    assert "Sony Creative Look DCP 客观量化报告" in md_text
    assert "`VV2`" in md_text
    assert "`FL`" in md_text


def test_fit_recipes_objective_behavior_and_valid_g4_wire_codes(tmp_path: Path) -> None:
    dcp_dir = _create_full_8_dcp_dir(tmp_path / "dcps")
    looks_out = tmp_path / "ASTRA" / "looks"
    summary_json = tmp_path / "summary.json"

    rc = fitter.main(
        [
            "fit",
            "--dcp-dir",
            str(dcp_dir),
            "--camera",
            "ZV-1M2",
            "--out-dir",
            str(looks_out),
            "--require-all-8",
            "--summary-json",
            str(summary_json),
        ]
    )
    assert rc == 0

    rc_val = fitter.main(["validate", str(looks_out), "--require-all-8"])
    assert rc_val == 0

    summary = json.loads(summary_json.read_text(encoding="utf-8"))
    recipes = summary["recipes"]
    assert set(recipes.keys()) == set(fitter.LOOK_NAMES)

    # ST baseline: neutral offsets + valid Gen 4 STILL wire codes (6 / 5)
    st = recipes["st"]
    assert st["color_mode"] == 6  # STILL
    assert st["gamma"] == 5  # STILL
    assert st["saturation"] == 0
    assert st["color_phase"] == 0
    assert st["black_level"] == 0
    assert st["black_gamma_level"] == 0
    assert st["detail_level"] == 0
    for k in ("depth_r", "depth_g", "depth_b", "depth_c", "depth_m", "depth_y"):
        assert st[k] == 0

    # SH (lifted black/shadow, desaturated) -> positive black_level & black_gamma_level, negative saturation
    sh = recipes["sh"]
    assert sh["black_level"] > 0
    assert sh["black_gamma_level"] > 0
    assert sh["saturation"] < 0

    # VV2 (strong blue sat boost + darkened blue val) -> positive saturation & positive depth_b
    vv2 = recipes["vv2"]
    assert vv2["saturation"] > 0
    assert vv2["depth_b"] > 0

    # IN (highlight rolled down) -> MANUAL knee with lowered point & negative slope
    inst = recipes["in"]
    assert inst["knee_mode"] == 1
    assert inst["knee_manual_point"] < 8
    assert inst["knee_manual_slope"] < 0

    # Every generated .ini must strictly use verified Gen 4 wire codes (never 0/1/2)
    for name in fitter.LOOK_NAMES:
        ini_path = looks_out / f"{name}.ini"
        assert ini_path.is_file()
        parsed_vals, errs = fitter.validate_ini_file(ini_path)
        assert errs == []
        assert set(parsed_vals.keys()) == set(fitter.PP_FIELD_RANGES.keys())
        assert parsed_vals["color_mode"] in fitter.VALID_G4_COLOR_MODES
        assert parsed_vals["gamma"] in fitter.VALID_G4_GAMMAS
        assert parsed_vals["color_mode"] not in (0, 1, 2)
        assert parsed_vals["gamma"] not in (0, 1, 2)
        for k, (lo, hi) in fitter.PP_FIELD_RANGES.items():
            assert lo <= parsed_vals[k] <= hi


def test_validate_enforces_g4_wire_enums_and_accepts_symbolic_names(tmp_path: Path) -> None:
    # Reject invalid Gen 4 color_mode (0, 1, 2, 12) and gamma (0, 1, 2, 17)
    for bad_cm in (0, 1, 2, 12, 20, 23):
        _, errs = fitter.validate_ini_text(f"color_mode = {bad_cm}\n", source_name="cm.ini")
        assert len(errs) == 1
        assert "color_mode" in errs[0]

    for bad_gm in (0, 1, 2, 17):
        _, errs = fitter.validate_ini_text(f"gamma = {bad_gm}\n", source_name="gm.ini")
        assert len(errs) == 1
        assert "gamma" in errs[0]

    # Accept symbolic names (case-insensitive) for color_mode and gamma
    parsed_sym, errs_sym = fitter.validate_ini_text(
        "color_mode = STILL\ngamma = cine1\n",
        source_name="symbolic.ini",
    )
    assert errs_sym == []
    assert parsed_sym == {"color_mode": 6, "gamma": 6}


def test_validate_catches_range_key_syntax_missing_and_buffer_errors(tmp_path: Path) -> None:
    # 1. Out-of-range values
    bad_range = tmp_path / "bad_range.ini"
    bad_range.write_text("saturation = 33\nblack_level = -16\ndepth_r = 8\ngamma = 17\n", encoding="utf-8")
    _, errs = fitter.validate_ini_file(bad_range)
    assert len(errs) == 4
    assert any("saturation" in e for e in errs)
    assert any("black_level" in e for e in errs)
    assert any("depth_r" in e for e in errs)
    assert any("gamma" in e for e in errs)

    # 2. Unknown key & non-integer value & duplicate key
    bad_keys = tmp_path / "bad_keys.ini"
    bad_keys.write_text(
        "unknown_param = 1\nsaturation = 1.5\ncolor_mode = 5\ncolor_mode = 6\n",
        encoding="utf-8",
    )
    _, errs2 = fitter.validate_ini_file(bad_keys)
    assert len(errs2) == 3
    assert any("unknown key" in e for e in errs2)
    assert any("not a base-10 integer" in e for e in errs2)
    assert any("duplicate key" in e for e in errs2)

    # 3. Oversized line (>= 256 bytes) and oversized file (> 4096 bytes)
    long_comment = "# " + ("a" * 260) + "\nsaturation = 0\n"
    _, errs_line = fitter.validate_ini_text(long_comment, source_name="long_line.ini")
    assert any("line length" in e for e in errs_line)

    big_text = ("# padding comment line\n" * 220) + "saturation = 0\n"
    assert len(big_text.encode("utf-8")) > 4096
    _, errs_size = fitter.validate_ini_text(big_text, source_name="big.ini")
    assert any("file size" in e for e in errs_size)

    # 4. Missing required files when --require-all-8 is passed
    partial_dir = tmp_path / "partial_looks"
    partial_dir.mkdir()
    (partial_dir / "st.ini").write_text("color_mode = 6\ngamma = 5\n", encoding="utf-8")
    rc = fitter.main(["validate", str(partial_dir), "--require-all-8"])
    assert rc == 1
