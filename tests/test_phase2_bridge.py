"""Smoke and red-line tests for Phase 2 bridge modules."""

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


def test_phase2_zero_tls_and_rtld_default_guards():
    for hdr in (
        "g4host_bridge_wireless.h",
        "g4host_bridge_pwrsave.h",
        "g4host_bridge_optics.h",
        "g4host_bridge_menu.h",
        "g4host_bridge_usb.h",
    ):
        stripped = _strip_c_comments((SRC_DIR / hdr).read_text(encoding="utf-8"))
        assert "__thread" not in stripped, f"__thread forbidden in {hdr}"

    for hdr in (
        "g4host_bridge_wireless.h",
        "g4host_bridge_menu.h",
        "g4host_bridge_usb.h",
        "g4host_bridge_net.h",
    ):
        stripped = _strip_c_comments((SRC_DIR / hdr).read_text(encoding="utf-8"))
        assert "RTLD_DEFAULT" not in stripped, f"RTLD_DEFAULT forbidden in {hdr}"


def test_phase2_wireless_preserves_creators_app_and_ptp_spoof():
    wls = (SRC_DIR / "g4host_bridge_wireless.h").read_text(encoding="utf-8")
    for forbidden in (
        "0x02fd489c",
        "libInfraPtpControl",
    ):
        assert forbidden not in wls, f"Creators' App blocker '{forbidden}' must not appear in wireless bridge"
    # Ensure StartRemoconAndAvoidAdvertise is NOT redirected to StartRemocon (would force IEM SSDP mode)
    assert "return g4wls_orig_start_rem_av ?" in wls

    for required in (
        "0x00a5000bu",
        "0x00a5000cu",
        "0x013e8402u",
        "0x01a00581u",
        "0x02bb6244u",
        "0x0377ae1cu",
        "0x0377b5e4u",
        "0x0377b62cu",
        "0x0377b578u",
        "0x01690472u",
        "g4wls_orig_bk_write",
        "G4WLS_MAX_BK_VAL_SZ",
        "g4hook_find_module_base_live",
        "g4wls_log_remocon_req",
    ):
        assert required in wls
    wls_code = _strip_c_comments(wls)
    for bad_override in ("0x013e0012u", "0x013e0013u", "0x003e0005u"):
        assert bad_override not in wls_code, f"wireless bridge must not override Gen4 key {bad_override}"
    assert "G4WLS_CCPF_INIT_FLAG_OFF" not in wls_code, "must not force CCPF init flag 0x082fa9c0=1"
    assert "g4wls_fixup_remocon_if_mac" not in wls_code, "must not mutate StartRemocon struct pointer fields"


def test_phase2_optics_and_menu_iso_unlock():
    optics = (SRC_DIR / "g4host_bridge_optics.h").read_text(encoding="utf-8")
    assert "0x01f4b3ccu" in optics
    assert "0x07460aa0u" in optics
    assert "g4optics_hook_still_iso_range_max" in optics

    menu = (SRC_DIR / "g4host_bridge_menu.h").read_text(encoding="utf-8")
    assert "0x038dcf34u" in menu
    assert "0x039379a8u" in menu
    assert "g4menu_patch_iso_ui_masks" in menu


def test_phase2_config_and_boot_wiring():
    cfg = (SRC_DIR / "g4host_astra_config.h").read_text(encoding="utf-8")
    assert "wifi_5ghz_unlock" in cfg
    assert "wake_orient_fix" in cfg

    boot = (SRC_DIR / "appFwBoot_g4host.c").read_text(encoding="utf-8")
    assert '#include "g4host_bridge_wireless.h"' in boot
    assert "g4wls_try_handle_osal_snd_msg" in boot
    assert "g4wls_install_hooks" in boot
    assert "g4pwr_check_wake_fallback_tick" in boot


def test_menu_inhibit_fix_and_no_duplicate_upm_hook():
    pwrsave = _strip_c_comments((SRC_DIR / "g4host_bridge_pwrsave.h").read_text(encoding="utf-8"))
    assert "0x02b1e450" not in pwrsave, "pwrsave.h must not duplicate usb.h hook at 0x02b1e450"
    assert "m1 == 4u || lv == 0u || lv >= 4u" not in pwrsave, (
        "pwrsave.h must not clamp legal m1==4 / lv==4 down to disp_only"
    )
    assert "g4pwr_set_poweroff_active" in pwrsave
    assert "g4pwr_sanitize_cb_pwrsave_msg" in pwrsave

    menu = (SRC_DIR / "g4host_bridge_menu.h").read_text(encoding="utf-8")
    for tok in (
        "g4menu_hw_apply_all",
        "g4menu_hw_target_vis",
        "g4menu_patch_desc_and_opts_inhibit",
        "0x03902b44u",
        "0x02ff2000u",
    ):
        assert tok in menu
