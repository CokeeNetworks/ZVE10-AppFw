"""Smoke and red-line tests for Phase 3 modules and cn_wIcon font builder."""

import importlib.util
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
SRC_DIR = ROOT / "src"


def _strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//.*", "", text)
    return text


def test_appfwboot_line_count_under_red_line():
    lines = (SRC_DIR / "appFwBoot_g4host.c").read_text(encoding="utf-8").splitlines()
    assert len(lines) < 5500, f"appFwBoot_g4host.c exceeded 5500 lines: {len(lines)}"


def test_phase3_red_lines():
    for hdr in (
        "g4host_bridge_lcd_cal.h",
        "g4host_bridge_lang.h",
        "g4host_bridge_batt.h",
        "g4host_bridge_extras.h",
        "g4host_bridge_isp_liro_packs.h",
    ):
        stripped = _strip_c_comments((SRC_DIR / hdr).read_text(encoding="utf-8"))
        assert "__thread" not in stripped, f"__thread forbidden in {hdr}"
        assert "RTLD_DEFAULT" not in stripped, f"RTLD_DEFAULT forbidden in {hdr}"

    cal_src = _strip_c_comments((SRC_DIR / "g4host_bridge_lcd_cal.h").read_text(encoding="utf-8"))
    assert "math.h" not in cal_src, "g4host_bridge_lcd_cal.h must not depend on libm/math.h"


def test_phase3_wiring_present():
    boot = (SRC_DIR / "appFwBoot_g4host.c").read_text(encoding="utf-8")
    assert '#include "g4host_bridge_extras.h"' in boot
    assert "g4extras_install_hooks" in boot

    real = (SRC_DIR / "g4host_target_real.h").read_text(encoding="utf-8")
    assert "g4cal_poll_frame_tick" in real
    assert "g4batt_set_enabled" in real

    pwrsave = (SRC_DIR / "g4host_bridge_pwrsave.h").read_text(encoding="utf-8")
    assert "0x028d0f48u" in pwrsave

    cfg = (SRC_DIR / "g4host_astra_config.h").read_text(encoding="utf-8")
    for key in ("battery_pct", "lcd_cal_preset", "lcd_cal_temp", "ASTRA_SAFE", "ASTRA_RESET"):
        assert key in cfg

    extras = (SRC_DIR / "g4host_bridge_extras.h").read_text(encoding="utf-8")
    assert "g4menu_patch_iso_ui_masks" in extras
    assert "g4menu_install_fl23_look_ui" in extras

    batt = (SRC_DIR / "g4host_bridge_batt.h").read_text(encoding="utf-8")
    assert "g4batt_extract_upm_pct" in batt


def test_cn_font_wicon_tool_smoke():
    tool_path = ROOT / "tools" / "build" / "build_cn_font_wicon.py"
    assert tool_path.is_file()
    spec = importlib.util.spec_from_file_location("build_cn_font_wicon", tool_path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    assert mod.pad4(b"abc") == b"abc\x00"
    assert mod.pad4(b"abcd") == b"abcd"
    assert mod.ttf_checksum(b"\x00\x00\x00\x01\x00\x00\x00\x02") == 3
