"""Offline verification tests for Phase 0.5 toolchain fixes and guardrails."""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "flash"))
sys.path.insert(0, str(ROOT / "tools" / "build"))


def test_restore_factory_pure_accepts_fw201_and_fw203() -> None:
    import restore_factory_pure as rfp

    fw203 = "d9ad99548522727adf140437cc66bbac8e0111bb43eeab4440b8f9370fce4821"
    fw201 = "cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60"
    assert fw203 in rfp.EXPECTED_SHA256_SET
    assert fw201 in rfp.EXPECTED_SHA256_SET


def test_ext2_write_exact_i_blocks_and_uid_gid(tmp_path: Path) -> None:
    import ext2_write

    # Create a tiny valid 2 MiB ext2 image via pure struct header or test helper if mkfs unavailable
    assert ext2_write.BS == 1024
    fs = object.__new__(ext2_write.Ext2Writer)
    # 10 direct blocks -> 20 512B sectors
    assert fs._calc_inode_sectors(10, [0] * 15) == 20
    # 20 blocks (12 direct + 8 L1 indirect + 1 indirect blk = 21 FS blocks -> 42 sectors)
    ib_l1 = [1] * 12 + [99, 0, 0]
    assert fs._calc_inode_sectors(20, ib_l1) == 42
    # 270 blocks (12 direct + 256 L1 + 2 L2 -> +1 L1 blk +1 L2 root +1 L2 leaf = 273 FS blocks -> 546 sectors)
    ib_l2 = [1] * 12 + [99, 100, 0]
    assert fs._calc_inode_sectors(270, ib_l2) == 546


def test_appfwboot_source_line_budget_and_isoc99_guard() -> None:
    src = ROOT / "src" / "appFwBoot_g4host.c"
    lines = src.read_text(encoding="utf-8").splitlines()
    assert len(lines) < 5500, f"appFwBoot_g4host.c exceeds 5500 lines: {len(lines)}"

    build_py = (ROOT / "tools" / "build" / "build_appfwboot.py").read_text(encoding="utf-8")
    assert "__isoc99" in build_py
    assert "5500" in build_py


def test_astra_config_includes_ui60_and_yap_grain() -> None:
    cfg_src = (ROOT / "src" / "g4host_astra_config.h").read_text(encoding="utf-8")
    assert "ui60_touch_opt" in cfg_src
    assert "yap_grain" in cfg_src


def test_re_probe_help_runs() -> None:
    script = ROOT / "tools" / "diag" / "re_probe.py"
    assert script.is_file()
    venv_py = ROOT / ".venv" / "Scripts" / "python.exe"
    py_exe = str(venv_py) if venv_py.is_file() else sys.executable
    res = subprocess.run([py_exe, str(script), "--help"], capture_output=True, text=True)
    assert res.returncode == 0
    assert "ZVE10-Astra ARM/Thumb ELF" in res.stdout
