from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
SRC_DIR = ROOT / "src"
sys.path.insert(0, str(ROOT / "tools" / "build"))

import apply_theme_overlay as overlay  # noqa: E402


def _write_overlay_pkg(
    overlay_dir: Path,
    files: list[dict[str, str]],
    payloads: dict[str, bytes],
    ini_overrides: dict[str, object] | None = None,
    name: str = "sample-theme",
    version: str = "1.0.0",
) -> Path:
    overlay_dir.mkdir(parents=True, exist_ok=True)
    for rel, content in payloads.items():
        p = overlay_dir / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(content)
    manifest: dict[str, object] = {
        "name": name,
        "version": version,
        "files": files,
    }
    if ini_overrides is not None:
        manifest["astra_ini_overrides"] = ini_overrides
    (overlay_dir / "theme.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return overlay_dir


def test_overlay_dry_run_no_mutation(tmp_path: Path) -> None:
    ov_dir = _write_overlay_pkg(
        tmp_path / "overlay",
        files=[{"src": "sounds/shutter.wav", "dst": "usr/share/avsystemsound/shutter.wav"}],
        payloads={"sounds/shutter.wav": b"RIFF_NEW_SHUTTER"},
        ini_overrides={"efcs": 1, "creative_look_pp": 0},
    )
    staging = tmp_path / "staging"
    orig_file = staging / "usr" / "share" / "avsystemsound" / "shutter.wav"
    orig_file.parent.mkdir(parents=True)
    orig_file.write_bytes(b"ORIG_SHUTTER")

    plan = overlay.apply_overlay(ov_dir, staging, dry_run=True)
    assert plan["dry_run"] is True
    assert orig_file.read_bytes() == b"ORIG_SHUTTER"
    assert not (staging / overlay.BACKUP_DIR_NAME).exists()
    assert not (staging / overlay.RECEIPT_FILE_NAME).exists()
    assert not (staging / "ASTRA" / "astra.ini").exists()


def test_overlay_apply_reapply_and_revert_lossless(tmp_path: Path) -> None:
    staging = tmp_path / "staging"
    existing_sound = staging / "usr" / "share" / "avsystemsound" / "beep.wav"
    existing_sound.parent.mkdir(parents=True)
    existing_sound.write_bytes(b"ORIG_BEEP_BYTES")
    orig_sound_sha = hashlib.sha256(b"ORIG_BEEP_BYTES").hexdigest()

    ini_path = staging / "ASTRA" / "astra.ini"
    ini_path.parent.mkdir(parents=True)
    orig_ini_text = "# ASTRA user config\nefcs = 0\nverbose_diag = 1 # keep comment\n"
    ini_path.write_bytes(orig_ini_text.encode("utf-8"))
    orig_ini_sha = hashlib.sha256(orig_ini_text.encode("utf-8")).hexdigest()

    ov1 = _write_overlay_pkg(
        tmp_path / "ov1",
        files=[
            {"src": "beep.wav", "dst": "usr/share/avsystemsound/beep.wav"},
            {"src": "boot.png", "dst": "ASTRA/theme/boot.png"},
        ],
        payloads={"beep.wav": b"THEME_BEEP_V1", "boot.png": b"PNG_V1"},
        ini_overrides={"efcs": 1, "creative_look_pp": 1},
        version="1.0.0",
    )
    res1 = overlay.apply_overlay(ov1, staging)
    assert res1["dry_run"] is False
    assert existing_sound.read_bytes() == b"THEME_BEEP_V1"
    assert (staging / "ASTRA" / "theme" / "boot.png").read_bytes() == b"PNG_V1"

    merged_ini = ini_path.read_text(encoding="utf-8")
    assert "# ASTRA user config" in merged_ini
    assert "efcs = 1" in merged_ini
    assert "verbose_diag = 1 # keep comment" in merged_ini
    assert "creative_look_pp = 1" in merged_ini

    receipt = json.loads((staging / overlay.RECEIPT_FILE_NAME).read_text(encoding="utf-8"))
    overwritten_by_dst = {item["dst"]: item for item in receipt["overwritten"]}
    created_by_dst = {item["dst"]: item for item in receipt["created"]}
    assert overwritten_by_dst["usr/share/avsystemsound/beep.wav"]["orig_sha256"] == orig_sound_sha
    assert overwritten_by_dst["ASTRA/astra.ini"]["orig_sha256"] == orig_ini_sha
    assert "ASTRA/theme/boot.png" in created_by_dst

    # Re-applying v2 must NOT overwrite original pre-overlay backup bytes/hash.
    ov2 = _write_overlay_pkg(
        tmp_path / "ov2",
        files=[
            {"src": "beep.wav", "dst": "usr/share/avsystemsound/beep.wav"},
            {"src": "boot.png", "dst": "ASTRA/theme/boot.png"},
        ],
        payloads={"beep.wav": b"THEME_BEEP_V2", "boot.png": b"PNG_V2"},
        ini_overrides={"efcs": 0},
        version="2.0.0",
    )
    overlay.apply_overlay(ov2, staging)
    assert existing_sound.read_bytes() == b"THEME_BEEP_V2"
    backup_sound = staging / overlay.BACKUP_DIR_NAME / "usr" / "share" / "avsystemsound" / "beep.wav"
    assert backup_sound.read_bytes() == b"ORIG_BEEP_BYTES"

    # CLI --revert restores original files cleanly and deletes created artifacts + receipt.
    rc = overlay.main(["--revert", "--staging-root", str(staging)])
    assert rc == 0
    assert existing_sound.read_bytes() == b"ORIG_BEEP_BYTES"
    assert ini_path.read_bytes().decode("utf-8") == orig_ini_text
    assert not (staging / "ASTRA" / "theme" / "boot.png").exists()
    assert not (staging / overlay.BACKUP_DIR_NAME).exists()
    assert not (staging / overlay.RECEIPT_FILE_NAME).exists()


@pytest.mark.parametrize(
    "bad_src,bad_dst",
    [
        ("../escape.txt", "ASTRA/ok.txt"),
        ("ok.txt", "../escape.txt"),
        ("ok.txt", "setting/BACKUP.BIN"),
        ("ok.txt", "/setting/BACKUP.BIN"),
        ("ok.txt", "dev/nflasha5"),
        ("ok.txt", "/dev/nflasha5"),
    ],
)
def test_overlay_rejects_traversal_and_sensitive_targets(tmp_path: Path, bad_src: str, bad_dst: str) -> None:
    staging = tmp_path / "staging"
    staging.mkdir()
    ov_dir = tmp_path / "bad_ov"
    ov_dir.mkdir()
    (tmp_path / "escape.txt").write_bytes(b"OUTSIDE")
    (ov_dir / "ok.txt").write_bytes(b"OK")
    (ov_dir / "theme.json").write_text(
        json.dumps({"name": "bad", "version": "0.1", "files": [{"src": bad_src, "dst": bad_dst}]}),
        encoding="utf-8",
    )

    with pytest.raises(ValueError):
        overlay.apply_overlay(ov_dir, staging)
    assert overlay.main(["--overlay-dir", str(ov_dir), "--staging-root", str(staging)]) == 1
    assert not (staging / overlay.RECEIPT_FILE_NAME).exists()


def _strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    return text


def test_smoke_astra_config_keys_and_template_budget() -> None:
    cfg_src = (SRC_DIR / "g4host_astra_config.h").read_text(encoding="utf-8")
    m = re.search(r"char\s+txt\[(\d+)\]\s*;", cfg_src)
    assert m is not None and int(m.group(1)) >= 3584

    expected_keys = [
        "efcs",
        "silent_shutter",
        "cont_hi_plus",
        "force_photo",
        "no_fallback",
        "auto_export_logs",
        "kv_debounce_ms",
        "enter_rec_synth_on_err",
        "usb_conflict_wait_ms",
        "boot_still_guard",
        "disp_histogram",
        "vlog_hw_keys",
        "mode_key_code",
        "selfie_osd_xor",
        "selfie_tp_xor",
        "unlock_emount",
        "lens_comp_auto",
        "model_wait_ms",
        "allow_in_camera_format",
        "creative_look_pp",
        "creative_look_liro",
        "anti_flicker",
        "uvc_streaming",
        "usb_spoof_zv1m2",
        "ble_spoof_u0",
        "bt_debug",
        "hdmi_clean_output",
        "hide_iem_nag",
        "oobe_on_fresh_kv",
        "verbose_diag",
    ]
    for key in expected_keys:
        assert key in cfg_src, f"Missing config key {key} in g4host_astra_config.h"


def test_smoke_critical_bridge_offsets_and_guards() -> None:
    media_src = (SRC_DIR / "g4host_bridge_media.h").read_text(encoding="utf-8")
    fsys_src = (SRC_DIR / "g4host_bridge_fsys.h").read_text(encoding="utf-8")
    for sub_hdr in ("g4host_bridge_fsys.h", "g4host_bridge_dmm.h", "g4host_bridge_avbbc.h"):
        assert (SRC_DIR / sub_hdr).is_file(), f"Missing split submodule {sub_hdr}"
        assert f'#include "{sub_hdr}"' in media_src

    media_fsys = media_src + "\n" + fsys_src
    for tok in (
        "0x0377b038u",
        "0x0377ac44u",
        "0x0377b3a0u",
        "0x0377ad24u",
        "0x0377b128u",
        "0x0377b5acu",
        "0x0377ac7cu",
        "g4media_allow_in_camera_format",
    ):
        assert tok in media_fsys

    usb_src = (SRC_DIR / "g4host_bridge_usb.h").read_text(encoding="utf-8")
    usb_stripped = _strip_c_comments(usb_src)
    assert "__thread" not in usb_stripped
    assert "RTLD_DEFAULT" not in usb_stripped
    for tok in (
        "0x02b1f430u", "0x02b1f4c0u", "0x02b1f508u", "0x020f0008u", "0x08010001u",
        "0x00011560u", "0x0084a250u", "0x0084f854u", "0x00028ddcu", "0x00028e6cu", "0x0001b38cu",
        "0x00042394u",
        "g4usb_hook_ptp_put_str", "g4usb_hook_mrpw_read_backup",
        "g4usb_hook_mtp_read_backup", "g4usb_hook_ptpctrl_backup_read",
        "g4usb_hook_ble_set_adv_data", "g4usb_try_install_ble_adv_spoof_hook",
    ):
        assert tok in usb_src

    optics_src = (SRC_DIR / "g4host_bridge_optics.h").read_text(encoding="utf-8")
    for tok in ("0x00b5ded4u", "0x0054e204u", "0x037e39ecu", "0x02ceb2e0u"):
        assert tok in optics_src

    isp_src = (SRC_DIR / "g4host_bridge_isp.h").read_text(encoding="utf-8")
    assert re.search(r"G4ISP_PP_MSG_SIZE\s+54u", isp_src)
    for tok in ("0x4066u", "0x17cu", "0x24eu", "pp_msg[0x35u] != 0u", "g4host_bridge_isp_liro.h", "0x02b464c4u"):
        assert tok in isp_src

    liro_shm = (SRC_DIR / "liro" / "g4isp_liro_shm.h").read_text(encoding="utf-8")
    for tok in (
        "0x64720000U",
        "0x64724000U",
        "0x645F0864U",
        "0x645F0884U",
        "0x645F5C28U",
        "0x63B024B5U",
        "0x6448E5CCU",
        "0x6448E528U",
    ):
        assert tok in liro_shm

    backup_src = (SRC_DIR / "g4host_bridge_backup.h").read_text(encoding="utf-8")
    for tok in (
        "0x02cf02dfu",
        "0x02cf0004u",
        "0x02cf0cb0u",
        "0x02cf049au",
        "0x02cf0b71u",
        "0x02cf0b8au",
        "0x02cf0cd4u",
        "0x02cf0cd6u",
        "g4backup_was_store_present_at_boot",
    ):
        assert tok in backup_src

    ipc_src = (SRC_DIR / "g4host_bridge_ipc.h").read_text(encoding="utf-8")
    for tok in (
        "g5_sanitize_pid_401b_cap_mode_inplace",
        "g5_apply_pid_400e_cont_hi_plus_inplace",
        "g5_apply_pid_4074_cont_hi_plus_inplace",
    ):
        assert tok in ipc_src

    assert not (SRC_DIR / "g4host_bridge_sched.h").exists()
    input_src = (SRC_DIR / "g4host_bridge_input.h").read_text(encoding="utf-8")
    for tok in ("g4sched_on_frame_drawn", "g4input_touch_wake_should_fire"):
        assert tok in input_src

    host_lines = (SRC_DIR / "appFwBoot_g4host.c").read_text(encoding="utf-8").splitlines()
    host_src = "\n".join(host_lines)
    for target_hdr in ("g4host_target_qemu.h", "g4host_target_real.h"):
        assert (SRC_DIR / target_hdr).is_file(), f"Missing target adapter {target_hdr}"
        assert f'#include "{target_hdr}"' in host_src
    for tok in (
        "g5_should_allow_fresh_kv_oobe",
        "g4astra_cfg_get_oobe_on_fresh_kv",
        "g4backup_was_store_present_at_boot",
        "BOOT_OOBE",
    ):
        assert tok in host_src
    assert len(host_lines) < 5500, f"appFwBoot_g4host.c too large: {len(host_lines)} lines"

    build_py = (ROOT / "tools" / "build" / "build_appfwboot.py").read_text(encoding="utf-8")
    assert "-Wno-unused-function" not in build_py
    assert "PT_TLS" in build_py
    assert "__tls_get_addr" in build_py

    menu_src = (SRC_DIR / "g4host_bridge_menu.h").read_text(encoding="utf-8")
    menu_stripped = _strip_c_comments(menu_src)
    assert "__thread" not in menu_stripped
    assert "RTLD_DEFAULT" not in menu_stripped
    for tok in (
        "_ZN2ux6gfxeng10TextSprite9setStringEPLB",
        "_ZN2ux6gfxeng10TextSprite9setStringFI",
        "0x074359d8u",
        "0x07435a48u",
        "0x07435a68u",
        "0x07435a78u",
        "0x07435a98u",
        "G4MENU_ITEM_COKEE_LIRO_ID",
        "G4MENU_ITEM_COKEE_HIPLUS_ID",
        "g4menu_install_custom_items",
        "g4menu_sync_emount_shutter_visibility",
        "0x037dba70u",
        "0x037bdefcu",
        "0x037ad878u",
        "0x0197db0cu",
        "0x0200ffe8u",
        "0x0200ffe9u",
        "g4menu_apply_ui60fps",
        "0x4b0u",
        "_ZN2ux6wgtsys12WidgetSystem15sys_getInstanceFU",
    ):
        assert tok in menu_src

    net_src = (SRC_DIR / "g4host_bridge_net.h").read_text(encoding="utf-8")
    net_stripped = _strip_c_comments(net_src)
    assert "__thread" not in net_stripped
    assert "RTLD_DEFAULT" not in net_stripped
    for tok in (
        "0x0377ac88u",
        "0x0377ae48u",
        "g4net_hook_gcm_get_mac_address",
        "g4net_hook_gcm_get_bssid",
        "g4net_install_hooks",
    ):
        assert tok in net_src
    assert '#include "g4host_bridge_net.h"' in host_src


def test_smoke_zero_flash_or_backup_bin_writes_in_c_sources() -> None:
    # Ensure no C/H source writes to or unlinks /setting/BACKUP.BIN or /dev/nflasha*.
    danger_stmt = re.compile(
        r"\b(?:fopen|freopen|open|creat|rename|unlink|remove)\s*\([^;]*(?:BACKUP\.BIN|/dev/nflasha)",
        re.IGNORECASE,
    )
    for path in list(SRC_DIR.glob("*.c")) + list(SRC_DIR.glob("*.h")):
        stripped = _strip_c_comments(path.read_text(encoding="utf-8"))
        assert not danger_stmt.search(stripped), f"Dangerous flash/BACKUP.BIN file op found in {path.name}"
