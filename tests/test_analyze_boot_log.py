"""Unit tests for tools/diag/analyze_boot_log.py."""
from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DIAG_DIR = ROOT / "tools" / "diag"
sys.path.insert(0, str(DIAG_DIR))

import analyze_boot_log as abl  # noqa: E402


def test_wbi_suspend_wake_and_stall_detection():
    lines = [
        "[R00000002-154 +100.000] POWEROFF_STAGE: [1/4] 拦截 mpr::PowerOff (0x02b1bce4): kv_flush=0 + sync() 完成",
        "[R00000002-154 +100.010] POWEROFF_STAGE: upm_cmp_off_ok ENTER (发 0x00920144)",
        "[R00000002-154 +100.012] POWEROFF_IM_SUS: ENTER 'InfraAvbbc_Sus' (flag=0)",
        "[R00000002-154 +100.027] POWEROFF_IM_SUS: EXIT 'InfraAvbbc_Sus' -> rc=0 (15 ms)",
        "[R00000002-154 +100.028] POWEROFF_IM_SUS: SKIP 已退役四代符号 'infra_tp_sus' -> 0",
        "[R00000002-154 +100.030] POWEROFF_IM_SUS: ENTER 'backup_user_suspend' (flag=0)",
        "[R00000002-154 +100.032] POWEROFF_IM_SUS: EXIT 'backup_user_suspend' -> rc=-2 (2 ms)",
        "[R00000002-154 +100.510] POWEROFF_STAGE: upm_cmp_off_ok EXIT (收到 0x00920147) -> err=0x0",
        "[R00000002-154 +101.000] POWEROFF_STAGE: [4/4] im.elf::write_power_state(0x9548) ENTER is_warm=0 kv_flush=0 -> /sys/power/state='mem'",
        "[R00000002-154 +121.500] POWEROFF_STAGE: [4/4] im.elf::write_power_state(0x9548) EXIT (唤醒返回或失败) -> rc=0",
        "[R00000002-154 +121.520] WBI_WAKE: upm_cmp_on_ok(0x02b1e8d0) ENTER (发 0x00920146 给 upm.ko)",
        "[R00000002-154 +121.535] WBI_WAKE: upm_cmp_on_ok EXIT -> err=0x0",
        "[R00000002-154 +121.540] WBI_WAKE: sequence_power_on::run(0x02aab07c) ENTER self=0x1234",
        "[R00000002-154 +121.990] WBI_WAKE: sequence_power_on::run(0x02aab07c) EXIT (450 ms)",
    ]
    res = abl.analyze_lines(lines)
    wbi = res["wbi"]
    assert wbi["poweroff_triggered"] is True
    assert wbi["write_power_state_reached"] is True
    assert wbi["poweroff_total_ms"] == 1000.0
    assert wbi["sleep_to_wake_ms"] == 20500.0
    assert wbi["im_callbacks_completed"] == 2
    assert wbi["im_callbacks_skipped"] == ["infra_tp_sus"]
    assert len(wbi["im_nonzero_rc"]) == 1
    assert wbi["im_nonzero_rc"][0]["symbol"] == "backup_user_suspend"
    assert wbi["stalls"] == []
    assert len(wbi["wake_events"]) == 2
    assert wbi["wake_events"][1]["duration_ms"] == 450.0

    # Incomplete poweroff + hung IM callback
    stalled = abl.analyze_lines([
        "[R00000002-154 +50.000] POWEROFF_STAGE: [1/4] 拦截 mpr::PowerOff (0x02b1bce4): kv_flush=0",
        "[R00000002-154 +50.010] POWEROFF_IM_SUS: ENTER 'stuck_driver_sus' (flag=0)",
    ])
    stall_names = {s["name"] for s in stalled["wbi"]["stalls"]}
    assert "stuck_driver_sus" in stall_names
    assert "write_power_state_not_reached" in stall_names


def test_sdf_tx_rx_pairing_errors_and_dmm():
    lines = [
        "[R00000002-154 +174.370] APPFW_SEQ: dmm alloc_core ERROR!(ret_code = 0xFFFFFFFD(-3) ",
        "[R00000002-154 +174.412] G5_SDF_IPC_TX #1: dst=0x0056000f reply=0x01cf60b5 sz=0x58 flag=0 rc=0 w0..7=[00052000 00000058 60b50007 60b560b5 60b560b5 00000000 000001ea 0000186e] w8..16=[00000000 00000000 0005322c 00000000 0005322c 04380650 00000000 00000000 04380650]",
        "[R00000002-154 +174.412] G5_SDF_IPC_RX #1: reply=0x01cf60b5 sz=0x10 rc=0 w0..5=[0x60b560b5 0x60b50010 0x00000000 0x00000001 0x00000000 0x00000000]",
        "[R00000002-154 +174.435] G5_SDF_IPC_RX #2: reply=0x01cf60b5 sz=0x18 rc=0 w0..5=[0x60b560b5 0x60b50018 0x00000000 0x000e0b00 0x01cf1875 0x00000000]",
        "[R00000002-154 +174.464] G5_SDF_IPC_TX #2: dst=0x0056000f reply=0x01cf60b5 sz=0x44 flag=0 rc=0 w0..7=[00032000 00000044 60b50007 60b560b5 60b560b5 00000000 000e0b00 0000185f] w8..16=[00000000 00000100 00000000 00000000 80000100 00000080 000e0b00 00001868 00000000]",
        "[R00000002-154 +174.464] G5_SDF_IPC_RX #3: reply=0x01cf60b5 sz=0x10 rc=0 w0..5=[0x60b560b5 0x60b50010 0x00000000 0x00000002 0x00000000 0x00000000]",
        "[R00000002-154 +174.465] G5_SDF_IPC_RX #4: reply=0x01cf60b5 sz=0x18 rc=0 w0..5=[0x60b560b5 0x60b50018 0x00000005 0xffffffff 0x01cfffff 0x00000000]",
        "[R00000002-154 +174.466] APPFW_SEQ: SDF Error: [0x00000005]",
        "[R00000002-154 +174.500] G5_SDF_IPC_TX #3: dst=0x0056000f reply=0x01cf60b6 sz=0x44 flag=0 rc=0 w0..7=[00032000 00000044 0 0 0 0 000e0b00 00001860] w8..16=[0 0 0 0 0 0 000e0b00 00001869 0]",
    ]
    res = abl.analyze_lines(lines)
    sdf = res["sdf"]
    assert sdf["tx_total"] == 3
    assert sdf["ok_count"] == 1
    assert sdf["error_count"] == 1
    assert sdf["unmatched_tx_count"] == 1
    assert sdf["dmm_alloc_core_errors"] == 1
    assert sdf["appfw_sdf_error_lines"] == {"0x00000005": 1}
    assert sdf["failed_transactions"][0]["op"] == "ApiResizeRotate(cmd=3)"
    assert sdf["failed_transactions"][0]["err_code"] == "0x00000005"
    assert sdf["failed_transactions"][0]["dst_unit_type"] == "0x000e0b00"


def test_mpr_avbbc_hangs_and_setplaybackparam_pairing():
    lines = [
        "[R00000002-154 +9.134] G4_MEDIA_MPR: mpr::Load ENTER(slot=16384)",
        "[R00000002-154 +9.136] G4_MEDIA_MPR: mpr::Load EXIT(slot=16384) -> rc=0",
        "[R00000002-154 +174.364] G4_MEDIA_PB: SetPlaybackParam ENTER(p0..3=[0x0 0x1 0x2 0x3])",
        "[R00000002-154 +174.364] G4_MEDIA_PB: SetPlaybackParam(p0..3=[0x0 0x1 0x2 0x3]) -> rc=0",
        "[R00000002-154 +180.000] G4_MEDIA_MOV: mpr::RecStart ENTER(param=0x1234)",
        "[R00000002-154 +180.005] G4_MEDIA_AVBBC_TX: msg=0x1500 cmd=0x1 codec=0x0 fmt=0x0 sz=0x40->0x40 phys=0x1000 virt=0x2000 tr=0",
    ]
    res = abl.analyze_lines(lines)
    ma = res["mpr_avbbc"]
    assert ma["mpr_completed_pairs"] == 2
    assert len(ma["mpr_hangs"]) == 1
    assert ma["mpr_hangs"][0]["fn"] == "mpr::RecStart"
    assert len(ma["avbbc_hangs"]) == 1
    assert ma["avbbc_hangs"][0]["msg"] == "0x1500"


def test_touch_oob_and_both_crash_formats(tmp_path: Path, capsys):
    lines = [
        "[R00000002-154 +3.654] REAL_INPUT: libOb5 InfraTp=0x77550 初始状态: sus=0 dir=(1,1) ev_sw=1 raw=0 mode=0 settings=(0,0,0) max=(640,480) keys=3",
        "[R00000002-154 +10.000] G5_IN_ALL_RAW[#1 ch=1]: code=0x00000001 st=1 prev=0x0 ex=0x0 rep=0 tp=(320,240)",
        "[R00000002-154 +10.100] G5_KEY_TRACE[cb=1 ch=1 #2 slot=0]: code=0x00000001 st=1 prev=0x0 ex=0x0 rep=0 tp=(700,240)",
        "[R00000002-154 +10.200] G5_IN_ALL_RAW[#3 ch=1]: code=0x00000001 st=0 prev=0x0 ex=0x0 rep=0 tp=(-5,10)",
        "[R00000002-154 +20.018] CRASH sig=11 tid=435 fault=0x14b1c000 pc=0x4d9f2e8(memcpy+0x602e8 //lib/libc.so.6) lr=0xffffffff(?+0xffffffff ?) sp=0x2748fc34",
        "[CRASH] sig=8 tid=399 fault=0x9a pc=0x40e2146 lr=0x40e1499 sp=0x1786e8",
        "[REG] R0=0x1 R1=0x2 R2=0x3",
        "[CRASH] IMMUNITY: Sub-thread crashed, terminating thread only",
    ]
    log_path = tmp_path / "sample_boot.log"
    log_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    rc = abl.main([str(log_path), "--json", "--fail-on-issue"])
    assert rc == 2
    data = json.loads(capsys.readouterr().out)
    assert data["touch"]["detected_max"] == [640, 480]
    assert data["touch"]["oob_count"] == 2
    assert data["crashes"]["count"] == 2
    assert data["crashes"]["events"][0]["sig"] == 11
    assert data["crashes"]["events"][1]["sig"] == 8
    assert data["crashes"]["events"][1]["regs"] == "R0=0x1 R1=0x2 R2=0x3"
    assert "Sub-thread crashed" in data["crashes"]["events"][1]["note"]
