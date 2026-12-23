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

    # Incomplete poweroff + hung IM callback + legacy mpr::PowerOff banner (without [1/4])
    stalled = abl.analyze_lines([
        "[R00000003-154 +227.221] POWEROFF_STAGE: 跳过五代 mpr::PowerOff 死等(0x1024) -> 交回原生 UPM 关机握手",
        "[R00000003-154 +227.230] POWEROFF_IM_SUS: ENTER 'stuck_driver_sus' (flag=0)",
    ])
    assert stalled["wbi"]["poweroff_triggered"] is True
    stall_names = {s["name"] for s in stalled["wbi"]["stalls"]}
    assert "stuck_driver_sus" in stall_names
    assert "write_power_state_not_reached" in stall_names


def test_wbi_write_power_state_orig_eff_warm_format():
    lines = [
        "[R00000005-200 +50.000] POWEROFF_STAGE: [1/4] 拦截 mpr::PowerOff (0x02b1bce4): kv_flush=0 + sync() 完成",
        "[R00000005-200 +50.800] POWEROFF_STAGE: [4/4] im.elf::write_power_state(0x9548) ENTER orig_warm=0 eff_warm=1 im_factor=0x0 im_mode=0 bootmode=cold kv_flush=0 -> /sys/power/state='warm'",
        "[R00000005-200 +65.800] POWEROFF_STAGE: [4/4] im.elf::write_power_state(0x9548) EXIT (唤醒返回或失败) -> rc=0 bootmode=warm",
    ]
    res = abl.analyze_lines(lines)
    wbi = res["wbi"]
    assert wbi["poweroff_triggered"] is True
    assert wbi["write_power_state_reached"] is True
    assert wbi["poweroff_total_ms"] == 800.0
    assert wbi["sleep_to_wake_ms"] == 15000.0
    assert wbi["stalls"] == []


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


def test_movie_recording_pipeline_healthy_and_errors(tmp_path: Path, capsys):
    lines = [
        # Session 1: healthy recording with real-device rc=1 AVBBC_RX, mid=0x4e0 callbacks, and 0x210 multi-line dump
        "[R00000003-100 +29.900] G4_MEDIA_MPR: EnterRec ENTER(param=0x900 p0=0x66 p4=0x0)",
        "[R00000003-100 +29.950] G4_MEDIA_MPR: EnterRec EXIT -> rc=0",
        "[R00000003-100 +30.000] G4_MEDIA_MOV: mpr::PrepareRecStart ENTER(param=0x1000 p0=0x1)",
        "[R00000003-100 +30.020] G4_MEDIA_MOV: mpr::PrepareRecStart EXIT -> rc=0 out0=0x2",
        "[R00000003-100 +30.100] G4_MEDIA_MOV: mpr::RecStart ENTER(param=0x1000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000003-100 +30.110] G4_MEDIA_AVBBC_TX: msg=0x210 cmd=0x0 codec=0x20 fmt=0x5 sz=0x5c->0x5c phys=0x1000 virt=0x2000 tr=0 v0..7=[0x1 0x2 0x3 0x4 0x5 0x6 0x7 0x8]",
        "[R00000003-100 +30.110] G4_MEDIA_AVBBC_TX[0x210 cmd=0x0 +0x20 n=8]: [0x0 0x0 0x0 0x0 0x0 0x0 0x0 0x0]",
        "[R00000003-100 +30.112] G4_MEDIA_AVBBC_RX: msg=0x210 cmd=0x0 -> rc=1 rep=[0x10000 0x0]",
        "[R00000003-100 +30.115] G4_MEDIA_AVBBC_CB #1: 转发四代 0x00c70047 回执 (msg=0x2000 mid=0x4e0 cid=0x0 reg_rc=0) -> 五代 cb=0x3000 arg=0x4000",
        "[R00000003-100 +30.120] G4_MEDIA_AVBBC_TX: msg=0x210 cmd=0x1 codec=0x20 fmt=0x5 sz=0x80->0x80 phys=0x1100 virt=0x2100 tr=0",
        "[R00000003-100 +30.121] G4_MEDIA_AVBBC_TX[0x210 cmd=0x1 +0x20 n=8]: [0x1 0x2 0x3 0x4 0x5 0x6 0x7 0x8]",
        "[R00000003-100 +30.122] G4_MEDIA_AVBBC_RX: msg=0x210 cmd=0x1 -> rc=1 rep=[0x30000 0x0]",
        "[R00000003-100 +30.125] G4_MEDIA_AVBBC_CB #2: 转发四代 0x00c70047 回执 (msg=0x2100 mid=0x4e0 cid=0x3 reg_rc=0) -> 五代 cb=0x3000 arg=0x4000",
        "[R00000003-100 +30.130] G4_MEDIA_MOV: mpr::RecStart EXIT -> rc=0",
        "[R00000003-100 +30.200] G4_MEDIA_AI_ADAPT: stream=0 wp=2 cnt=64 copied=64 AI[1]=[w0=0x10 pts=0x1234 addr=0x80000000 len=0x400]",
        "[R00000003-100 +30.250] G4_MEDIA_AI_ADAPT: stream=1 wp=1 cnt=1 copied=1",
        "[R00000003-100 +30.300] G4_MEDIA_DMAC: XdmacLib::Transfer #1 (self=0x5000) -> rc=0",
        "[R00000003-100 +30.310] G4_MEDIA_DMAC: XdmacLib::Transfer #2 (self=0x5000) -> rc=0",
        "[R00000003-100 +31.000] G4_MEDIA_REC_EVT: CallbackPointForMovieWriter(p0=0x1, evt=0x40000001, p2=0, p4=1024)",
        "[R00000003-100 +35.100] G4_MEDIA_MOV: mpr::RecStop ENTER(param=0x1000 p0=0x1)",
        "[R00000003-100 +35.110] G4_MEDIA_AVBBC_TX: msg=0x210 cmd=0x2 codec=0x20 fmt=0x5 sz=0x20->0x20 phys=0x1200 virt=0x2200 tr=0",
        "[R00000003-100 +35.112] G4_MEDIA_AVBBC_RX: msg=0x210 cmd=0x2 -> rc=0 rep=[0x0 0x0]",
        "[R00000003-100 +35.200] G4_MEDIA_CFYS: Fsys_Combine('/M4ROOT/CLIP/C0001.MP4', '/M4ROOT/CLIP/C0001.TMP') -> pf_rc=0 errnum=0",
        "[R00000003-100 +35.210] G4_MEDIA_CFYS: Fsys_Combine('/M4ROOT/CLIP/C0001.XML', '/M4ROOT/CLIP/C0001.XTMP') -> 0 (compat)",
        "[R00000003-100 +35.250] G4_MEDIA_MOV: mpr::RecStop EXIT -> rc=0",
        "[R00000003-100 +36.000] G4_MEDIA_MPR: ExitRec ENTER(param=0x900 p0=0x68)",
        "[R00000003-100 +36.010] G4_MEDIA_MPR: ExitRec EXIT -> rc=0",
        # Session 2: errors (DMAC ERR, XAVCS_BLOG warnings after 0xee0e info logs, NotifyMovieRecError, async Fsys_Combine fail)
        "[R00000003-100 +40.000] G4_MEDIA_MOV: mpr::RecStart ENTER(param=0x1000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000003-100 +40.010] G4_MEDIA_MOV: mpr::RecStart EXIT -> rc=0",
        "[R00000003-100 +40.200] G4_MEDIA_DMAC: XdmacLib::Transfer #15 (self=0x5000) -> rc=-1 (ERR)",
        "[R00000003-100 +40.210] G4_MEDIA_XAVCS_BLOG: sub=0xee0e sz=24 w=[0x10 0x20 0x30 0x40]",
        "[R00000003-100 +40.250] G4_MEDIA_XAVCS_BLOG: sub=0xeb04 sz=16 w=[0x1 0x2 0x3 0x4]",
        "[R00000003-100 +40.260] G4_MEDIA_XAVCS_BLOG: sub=0xeb0a sz=16 w=[0x5 0x6 0x0 0x0]",
        "[R00000003-100 +40.270] G4_MEDIA_XAVCS_BLOG: sub=0xeb10 sz=16 w=[0x7 0x8 0x0 0x0]",
        "[R00000003-100 +40.280] G4_MEDIA_XAVCS_BLOG: sub=0xeb14 sz=16 w=[0x9 0xa 0x0 0x0]",
        "[R00000003-100 +40.300] G4_MEDIA_REC_ERR: mpr::NotifyMovieRecError(id=0x1, err=0x80000030)",
        "[R00000003-100 +40.500] G4_MEDIA_MOV: mpr::RecStop ENTER(param=0x1000 p0=0x1)",
        "[R00000003-100 +40.520] G4_MEDIA_MOV: mpr::RecStop EXIT -> rc=-5",
        "[R00000003-100 +40.600] G4_MEDIA_CFYS: Fsys_Combine('/M4ROOT/CLIP/C0002.MP4', '/M4ROOT/CLIP/C0002.TMP') -> pf_rc=-1 errnum=28",
        "[R00000003-100 +40.610] G4_MEDIA_CFYS: Fsys_Combine('/M4ROOT/CLIP/C0003.MP4', '/M4ROOT/CLIP/C0003.TMP') get_drive_info_from_path failed rc=0x80000030",
        # Session 3: real-device auto-abort via NotifyMovieRecError(err=0xb) without mpr::RecStop
        "[R00000003-100 +50.000] G4_MEDIA_MOV: mpr::PrepareRecStart ENTER(param=0x1000 p0=0x6a)",
        "[R00000003-100 +50.001] G4_MEDIA_MOV: mpr::PrepareRecStart EXIT -> rc=0 out0=0x6b",
        "[R00000003-100 +50.005] G4_MEDIA_MOV: mpr::RecStart ENTER(param=0x1000 p0..7=[0x6 0x0 0x1 0x1000 0xffffffff 0x0 0x0 0x0])",
        "[R00000003-100 +50.025] G4_MEDIA_MOV: mpr::RecStart EXIT -> rc=0",
        "[R00000003-100 +52.950] G4_MEDIA_XAVCS_BLOG: sub=0xeb14 sz=16 w=[0x0 0x5dc00 0x0 0x0]",
        "[R00000003-100 +52.950] G4_MEDIA_REC_ERR: mpr::NotifyMovieRecError(id=0x0, err=0xb)",
        "[R00000003-100 +52.955] G4_MEDIA_AVBBC_TX: msg=0x210 cmd=0x3 codec=0x20 fmt=0x5 sz=0x10->0x10 phys=0x1000 virt=0x2000 tr=0",
        "[R00000003-100 +53.200] G4_MEDIA_AVBBC_RX: msg=0x210 cmd=0x3 -> rc=1 rep=[0x70000 0x0]",
        "[R00000003-100 +53.400] G4_MEDIA_CFYS: Fsys_Combine('/M4ROOT/CLIP/C0096.MP4', '/M4ROOT/CLIP/C0096.RSV') -> pf_rc=0 errnum=0",
    ]
    res = abl.analyze_lines(lines)
    rec = res["recording"]

    assert rec["prepare_rec_start_count"] == 2
    assert rec["rec_start_count"] == 3
    assert rec["rec_stop_count"] == 2
    assert len(rec["rec_nonzero_rc"]) == 1
    assert rec["rec_nonzero_rc"][0]["fn"] == "mpr::RecStop"
    assert rec["rec_nonzero_rc"][0]["rc"] == -5

    assert len(rec["sessions"]) == 3
    assert rec["sessions"][0]["status"] == "completed"
    assert rec["sessions"][0]["duration_ms"] == 5000.0
    assert rec["sessions"][0]["avbbc_0x210_cmds"] == ["0x0", "0x1", "0x2"]
    assert rec["sessions"][0]["writer_cb_count"] == 1
    assert rec["sessions"][0]["fsys_combine_ok"] == 1

    assert rec["sessions"][1]["status"] == "error"
    assert rec["sessions"][1]["duration_ms"] == 500.0
    assert rec["sessions"][1]["notify_rec_errors"] == 1
    assert rec["sessions"][1]["fsys_combine_fail"] == 2
    assert rec["sessions"][1]["xavcs_blog_warnings"] == 4

    assert rec["sessions"][2]["status"] == "error"
    assert rec["sessions"][2]["duration_ms"] == 2945.0
    assert rec["sessions"][2]["stop_rc"] is None
    assert rec["sessions"][2]["fsys_combine_ok"] == 1

    a210 = rec["avbbc_0x210"]
    assert a210["tx_by_cmd"] == {"0x0": 1, "0x1": 1, "0x2": 1, "0x3": 1}
    assert a210["rx_by_cmd"] == {"0x0": 1, "0x1": 1, "0x2": 1, "0x3": 1}
    assert a210["cb_by_cmd"] == {"0x0": 1, "0x3": 1}
    assert a210["unmatched_tx"] == 0
    assert a210["nonzero_rc"] == []

    assert rec["ai_adapt"]["count"] == 2
    assert rec["ai_adapt"]["total_copied"] == 65
    assert rec["ai_adapt"]["streams"] == [0, 1]
    assert rec["ai_adapt"]["samples"][0]["ai1_pts"] == "0x1234"
    assert rec["ai_adapt"]["samples"][1]["ai1_pts"] is None

    assert rec["dmac"]["logged_count"] == 3
    assert rec["dmac"]["max_seq"] == 15
    assert rec["dmac"]["ok_count"] == 2
    assert rec["dmac"]["error_count"] == 1
    assert rec["dmac"]["errors"][0]["rc"] == -1

    assert rec["movie_writer_cb"]["count"] == 1
    assert rec["movie_writer_cb"]["by_evt"] == {"0x40000001": 1}

    assert rec["fsys_combine"]["total"] == 5
    assert rec["fsys_combine"]["ok_count"] == 2
    assert rec["fsys_combine"]["fail_count"] == 2
    assert rec["fsys_combine"]["compat_count"] == 1

    assert len(rec["notify_rec_errors"]) == 2
    assert rec["notify_rec_errors"][0]["err"] == "0x80000030"
    assert rec["notify_rec_errors"][1]["err"] == "0xb"

    xb = rec["xavcs_blog"]
    assert xb["total"] == 6
    assert xb["warning_count"] == 5
    assert xb["warning_subs"] == ["0xeb04", "0xeb0a", "0xeb10", "0xeb14"]
    assert xb["by_sub"]["0xee0e"] == 1

    # Verify CLI text output and --fail-on-issue exit code 2
    log_path = tmp_path / "rec.log"
    log_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    rc = abl.main([str(log_path), "--fail-on-issue"])
    assert rc == 2
    text = capsys.readouterr().out
    assert "[6] Movie Recording Pipeline" in text
    assert "sub=0xeb04" in text and "sub=0xeb14" in text
    assert "Fsys_Combine FAIL" in text
    assert "REC_ERR" in text


def test_movie_playback_pipeline_healthy_missing_receipt_and_freeze_frame():
    # Healthy sessions:
    # 1) Rapid PbStart->PbPause->PbPauseRelease->PbStop with real-device rc=1 & mid=0x4e0 callbacks
    # 2) Poster PbStart->PbPause->PbPauseRelease->PbStop when CB log is throttled (>64)
    # 3) Long normal playback (7.5s) followed by user manual PbPause (0x220 cmd=0x2) and PbStop (0x220 cmd=0x5)
    healthy_lines = [
        "[R00000004-10 +10.000] G4_MEDIA_PB: SetPlaybackParam ENTER(p0..3=[0x0 0x1 0x2 0x3])",
        "[R00000004-10 +10.002] G4_MEDIA_PB: SetPlaybackParam(p0..3=[0x0 0x1 0x2 0x3]) -> rc=0",
        "[R00000004-10 +10.100] G4_MEDIA_PB: mpr::PbStart ENTER(param=0x2000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000004-10 +10.105] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x0 codec=0x20 fmt=0x5 sz=0x60->0x60 phys=0x1000 virt=0x2000 tr=0",
        "[R00000004-10 +10.106] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x0 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +10.110] G4_MEDIA_AVBBC_CB #1: 转发四代 0x00c70047 回执 (msg=0x2000 mid=0x4e0 cid=0xc reg_rc=0) -> 五代 cb=0x3000 arg=0x4000",
        "[R00000004-10 +10.115] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x1 codec=0x20 fmt=0x5 sz=0x40->0x40 phys=0x1100 virt=0x2100 tr=0",
        "[R00000004-10 +10.116] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x1 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +10.120] G4_MEDIA_AVBBC_CB #2: 转发四代 0x00c70047 回执 (msg=0x2100 mid=0x4e0 cid=0xe reg_rc=0) -> 五代 cb=0x3000 arg=0x4000",
        "[R00000004-10 +10.125] G4_MEDIA_PB: mpr::PbStart EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +12.000] G4_MEDIA_PB: mpr::PbPause ENTER(param=0x2000 p0=0x1)",
        "[R00000004-10 +12.005] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x2 codec=0x20 fmt=0x5 sz=0x20->0x20 phys=0x1200 virt=0x2200 tr=0",
        "[R00000004-10 +12.006] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x2 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +12.010] G4_MEDIA_PB: mpr::PbPause EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +13.000] G4_MEDIA_PB: mpr::PbPauseRelease ENTER(param=0x2000 p0=0x1)",
        "[R00000004-10 +13.010] G4_MEDIA_PB: mpr::PbPauseRelease EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +15.100] G4_MEDIA_PB: mpr::PbStop ENTER(param=0x2000 p0=0x1)",
        "[R00000004-10 +15.105] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x5 codec=0x20 fmt=0x5 sz=0x0->0x0 phys=0x1400 virt=0x2400 tr=0",
        "[R00000004-10 +15.106] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x5 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +15.110] G4_MEDIA_PB: mpr::PbStop EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +15.120] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x4 codec=0x20 fmt=0x5 sz=0x10->0x10 phys=0x1400 virt=0x2400 tr=0",
        "[R00000004-10 +15.121] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x4 -> rc=1 rep=[0x0 0x0]",
        # Session 2: poster PbStart->PbPause->PbPauseRelease->PbStop when CB log is throttled (>64)
        "[R00000004-10 +16.000] G4_MEDIA_PB: mpr::PbStart ENTER(param=0x2000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000004-10 +16.005] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x0 codec=0x20 fmt=0x5 sz=0x60->0x60 phys=0x1000 virt=0x2000 tr=0",
        "[R00000004-10 +16.006] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x0 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +16.010] G4_MEDIA_PB: mpr::PbStart EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +16.050] G4_MEDIA_PB: mpr::PbPause ENTER(param=0x2000 p0=0x1)",
        "[R00000004-10 +16.055] G4_MEDIA_PB: mpr::PbPause EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +16.500] G4_MEDIA_PB: mpr::PbPauseRelease ENTER(param=0x2000 p0=0x1)",
        "[R00000004-10 +16.505] G4_MEDIA_PB: mpr::PbPauseRelease EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +19.000] G4_MEDIA_PB: mpr::PbStop ENTER(param=0x2000 p0=0x1)",
        "[R00000004-10 +19.010] G4_MEDIA_PB: mpr::PbStop EXIT(param=0x2000) -> rc=0",
        # Session 3: normal 7.5s playback followed by user manual pause & stop (NOT a freeze-frame)
        "[R00000004-10 +30.000] G4_MEDIA_PB: mpr::PbStart ENTER(param=0x2000 p0..7=[0x2c 0x0 0x1000 0x0 0x0 0x2026f 0x0 0x0])",
        "[R00000004-10 +30.010] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x0 codec=0x20 fmt=0x5 sz=0x60->0x60 phys=0x1000 virt=0x2000 tr=0",
        "[R00000004-10 +30.012] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x0 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +30.015] G4_MEDIA_PB: mpr::PbStart EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +30.200] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x1 codec=0x20 fmt=0x5 sz=0x40->0x40 phys=0x1000 virt=0x2000 tr=0",
        "[R00000004-10 +30.210] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x1 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +37.500] G4_MEDIA_PB: mpr::PbPause ENTER(param=0x2000 p0=0x30)",
        "[R00000004-10 +37.502] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x2 codec=0x20 fmt=0x5 sz=0x20->0x20 phys=0x1000 virt=0x2000 tr=0",
        "[R00000004-10 +37.504] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x2 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +37.505] G4_MEDIA_PB: mpr::PbPause EXIT(param=0x2000) -> rc=0",
        "[R00000004-10 +39.000] G4_MEDIA_PB: mpr::PbStop ENTER(param=0x2000 p0=0x2e)",
        "[R00000004-10 +39.002] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x5 codec=0x20 fmt=0x5 sz=0x0->0x0 phys=0x1000 virt=0x2000 tr=0",
        "[R00000004-10 +39.004] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x5 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-10 +39.005] G4_MEDIA_PB: mpr::PbStop EXIT(param=0x2000) -> rc=0",
    ]
    res_ok = abl.analyze_lines(healthy_lines)
    pb_ok = res_ok["playback"]
    assert pb_ok["set_playback_param_count"] == 1
    assert pb_ok["pb_start_count"] == 3
    assert pb_ok["pb_pause_count"] == 3
    assert pb_ok["pb_pause_release_count"] == 2
    assert pb_ok["pb_stop_count"] == 3
    assert pb_ok["avbbc_0x220"]["tx_by_cmd"] == {"0x0": 3, "0x1": 2, "0x2": 2, "0x4": 1, "0x5": 2}
    assert pb_ok["avbbc_0x220"]["rx_by_cmd"] == {"0x0": 3, "0x1": 2, "0x2": 2, "0x4": 1, "0x5": 2}
    assert pb_ok["avbbc_0x220"]["cb_by_cmd"] == {"0xc": 1, "0xe": 1}
    assert pb_ok["sessions"][0]["duration_ms"] == 5000.0
    assert pb_ok["sessions"][1]["duration_ms"] == 3000.0
    assert pb_ok["sessions"][2]["duration_ms"] == 9000.0
    assert pb_ok["sessions"][2]["immediate_pause_after_start"] is False
    assert pb_ok["sessions"][2]["freeze_frame"] is False
    assert pb_ok["missing_avbbc_receipt_sessions"] == 0
    assert pb_ok["pbstart_to_pbpause_count"] == 2
    assert pb_ok["freeze_frame_sessions"] == 0
    assert pb_ok["freeze_frame_suspected"] is False

    # Abnormal sessions:
    # 1) Unforwarded CB + rapid PbStart->PbPause freeze-frame
    # 2) Unmatched 0x220 TX + consecutive rapid PbStart->PbPause freeze-frame
    # 3) Real-device stuck_frame signature: PbStart(p6=1,p7=1) -> 0x220 cmd=0,1 -> PbPause(609ms) without 0x220 cmd=2 & no PbStop
    stall_lines = [
        "[R00000004-11 +20.000] G4_MEDIA_PB: SetPlaybackParam ENTER(p0..3=[0x0 0x1 0x2 0x3])",
        "[R00000004-11 +20.001] G4_MEDIA_PB: SetPlaybackParam(p0..3=[0x0 0x1 0x2 0x3]) -> rc=0",
        "[R00000004-11 +20.100] G4_MEDIA_PB: mpr::PbStart ENTER(param=0x2000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000004-11 +20.105] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x0 codec=0x1 fmt=0x2 sz=0x60->0x60 phys=0x1000 virt=0x2000 tr=0",
        "[R00000004-11 +20.106] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x0 -> rc=0 rep=[0x0 0x0]",
        "[R00000004-11 +20.110] G4_MEDIA_AVBBC_CB #1: 五代 cb 尚未捕获，透传四代 (msg=0x2000 mid=0x4e0 cid=0xc)",
        "[R00000004-11 +20.120] G4_MEDIA_PB: mpr::PbStart EXIT(param=0x2000) -> rc=0",
        "[R00000004-11 +20.350] G4_MEDIA_PB: mpr::PbPause ENTER(param=0x2000 p0=0x1)",
        "[R00000004-11 +20.360] G4_MEDIA_PB: mpr::PbPause EXIT(param=0x2000) -> rc=0",
        "[R00000004-11 +21.100] G4_MEDIA_PB: mpr::PbStop ENTER(param=0x2000 p0=0x1)",
        "[R00000004-11 +21.110] G4_MEDIA_PB: mpr::PbStop EXIT(param=0x2000) -> rc=0",
        # Second consecutive PbStart -> PbPause with unmatched 0x220 TX
        "[R00000004-11 +25.000] G4_MEDIA_PB: mpr::PbStart ENTER(param=0x2000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000004-11 +25.005] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x1 codec=0x1 fmt=0x2 sz=0x40->0x40 phys=0x1100 virt=0x2100 tr=0",
        "[R00000004-11 +25.015] G4_MEDIA_PB: mpr::PbStart EXIT(param=0x2000) -> rc=0",
        "[R00000004-11 +25.200] G4_MEDIA_PB: mpr::PbPause ENTER(param=0x2000 p0=0x1)",
        "[R00000004-11 +25.210] G4_MEDIA_PB: mpr::PbPause EXIT(param=0x2000) -> rc=0",
        "[R00000004-11 +26.500] G4_MEDIA_PB: mpr::PbStop ENTER(param=0x2000 p0=0x1)",
        "[R00000004-11 +26.510] G4_MEDIA_PB: mpr::PbStop EXIT(param=0x2000) -> rc=0",
        # Third consecutive: real-device stuck_frame incomplete session (PbPause lacks 0x220 cmd=2 & hangs)
        "[R00000004-11 +447.779] G4_MEDIA_PB: mpr::PbStart ENTER(param=0x292c2e60 p0..7=[0x2c 0x0 0x1000 0x0 0x0 0x20271 0x1 0x1])",
        "[R00000004-11 +447.799] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x0 codec=0x20 fmt=0x5 sz=0x60->0x60 phys=0x20098000 virt=0xec44000 tr=0",
        "[R00000004-11 +447.801] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x0 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-11 +447.802] G4_MEDIA_PB: mpr::PbStart EXIT(param=0x292c2e60) -> rc=0",
        "[R00000004-11 +448.083] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x1 codec=0x20 fmt=0x5 sz=0x40->0x40 phys=0x20098000 virt=0xec44000 tr=0",
        "[R00000004-11 +448.086] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x1 -> rc=1 rep=[0x0 0x0]",
        "[R00000004-11 +448.388] G4_MEDIA_PB: mpr::PbPause ENTER(param=0x292c5c90 p0=0x30)",
        "[R00000004-11 +448.389] G4_MEDIA_PB: mpr::PbPause EXIT(param=0x292c5c90) -> rc=0",
    ]
    res_bad = abl.analyze_lines(stall_lines)
    pb_bad = res_bad["playback"]
    assert len(pb_bad["sessions"]) == 3
    assert pb_bad["sessions"][0]["duration_ms"] == 1000.0
    assert pb_bad["sessions"][0]["missing_avbbc_receipt"] is True
    assert pb_bad["sessions"][0]["missing_avbbc_cb"] is True
    assert pb_bad["sessions"][0]["immediate_pause_after_start"] is True
    assert pb_bad["sessions"][0]["freeze_frame"] is True
    assert pb_bad["sessions"][0]["pbstart_to_pbpause_ms"] == 250.0
    assert pb_bad["sessions"][1]["duration_ms"] == 1500.0
    assert pb_bad["sessions"][1]["missing_avbbc_rx"] is True
    assert pb_bad["sessions"][1]["missing_avbbc_receipt"] is True
    assert pb_bad["sessions"][1]["freeze_frame"] is True
    assert pb_bad["sessions"][2]["status"] == "incomplete"
    assert pb_bad["sessions"][2]["pause_without_avbbc"] is True
    assert pb_bad["sessions"][2]["missing_avbbc_receipt"] is True
    assert pb_bad["sessions"][2]["freeze_frame"] is True
    assert pb_bad["sessions"][2]["pbstart_to_pbpause_ms"] == 609.0
    assert pb_bad["avg_duration_ms"] == 1250.0
    assert pb_bad["missing_avbbc_receipt_sessions"] == 3
    assert pb_bad["avbbc_0x220"]["cb_unforwarded_count"] == 1
    assert pb_bad["avbbc_0x220"]["unmatched_tx"] == 1
    assert pb_bad["pbstart_to_pbpause_count"] == 3
    assert pb_bad["freeze_frame_sessions"] == 3
    assert pb_bad["max_consecutive_pbstart_pbpause"] == 3
    assert pb_bad["freeze_frame_suspected"] is True

    report_text = abl.format_report(res_bad)
    assert "[7] Movie Playback Pipeline" in report_text
    assert "MISSING_AVBBC_RECEIPT" in report_text
    assert "PBSTART->PBPAUSE_FREEZE(609.0ms)" in report_text


def test_backup_kv_health_metrics_legacy_and_multiboot():
    lines = [
        # Boot 1: legacy mount/overlay/write(flush=1) formats
        "[R00000005-19 +1.000] ==== appFwBoot(g4host) v0.5 REAL-DEVICE ====",
        "[R00000005-19 +1.010] G4_BACKUP: 五代 0x02cf KV 持久化覆写层挂载完成 (app=0x1000 mp5=0x2000 store='/setting/astra/g5_backup.kv' loaded=128)",
        "[R00000005-19 +1.500] G4_BACKUP: nread_multi #1 n=2000 hits=128 vhits=2 schema=2000 -> rc=2000 (full snapshot)",
        "[R00000005-19 +1.600] G4_BACKUP: applied 128/2000 persisted save keys over factory defaults",
        "[R00000005-19 +50.000] G4_BACKUP: 已原子落盘 128 条设置 -> '/setting/astra/g5_backup.kv' (4000 B)",
        "[R00000005-19 +50.000] G4_BACKUP: write #1 subsys=0x02cf id=0x02cf0007 sz=4 ptr=0x100 val=[02 60 1c 6c] -> rc=0 flush=1",
        # Boot 2: reboot boundary (timestamps reset, cross-boot delta must NOT be mixed into intervals)
        "[R00000005-20 +1.000] ==== appFwBoot(g4host) ASTRA [REAL-DEVICE] ====",
        "[R00000005-20 +1.000] G4_BACKUP: 已从 '/setting/astra/g5_backup.kv' 加载 128 条持久化设置",
        # 0x02cf reads: 3 hits / 4 reads = 0.75
        "[R00000005-20 +2.000] G4_BACKUP: nread #1 id=0x02cf02df sz=1 hit=1",
        "[R00000005-20 +2.010] G4_BACKUP: read #2 id=0x02cf0cb0 sz=1 hit=1",
        "[R00000005-20 +2.020] G4_BACKUP: read_4Byte #3 id=0x02cf049a sz=4 hit=1",
        "[R00000005-20 +2.030] G4_BACKUP: nread_setting_attr #4 id=0x02cf9999 sz=4 hit=0",
        # 0x02f9 reads: 2 hits / 3 reads = 0.6667
        "[R00000005-20 +3.000] G4_BACKUP: mpr_02f9 nread #1 id=0x02f90014 sz=1 hit=1",
        "[R00000005-20 +3.010] G4_BACKUP: mpr_02f9 nread #2 id=0x02f9001a sz=2 hit=1",
        "[R00000005-20 +3.020] G4_BACKUP: mpr_02f9 nread #3 id=0x02f90025 sz=4 hit=0",
        # Boot 2 writes at +4.000, +4.500, +5.500 -> intervals 500ms, 1000ms -> avg 750ms, min 500ms
        # Note write_vsize uses subsys=0x0001 with id=0x02f9001a -> must classify by BKID high16 as 0x02f9
        "[R00000005-20 +4.000] G4_BACKUP: write #1 subsys=0x02cf id=0x02cf02df sz=1 ptr=0x100 val=[00 00 00 00] -> rc=0 sync=0 deb=1",
        "[R00000005-20 +4.500] G4_BACKUP: write_vsize #2 subsys=0x0001 id=0x02f9001a sz=2 ptr=0x200 val=[01 00 00 00] -> rc=0 sync=0 deb=1",
        "[R00000005-20 +5.500] G4_BACKUP: write_setting_attr #3 attr=1 subsys=0x02cf id=0x02cf049a sz=1 ptr=0x300 val=[01 00 00 00] -> rc=-1 sync=1 deb=0",
        # Boot 2 flushes at +5.000, +7.000, +10.000 -> intervals 2000ms, 3000ms -> avg 2500ms, min 2000ms
        "[R00000005-20 +5.000] G4_BACKUP: 已原子落盘 129 条设置 -> '/setting/astra/g5_backup.kv' (4096 B)",
        "[R00000005-20 +7.000] G4_BACKUP: 已原子落盘 130 条设置 -> '/setting/astra/g5_backup.kv' (4120 B)",
        "[R00000005-20 +10.000] G4_BACKUP: 已原子落盘 130 条设置 -> '/setting/astra/g5_backup.kv' (4120 B)",
        "[R00000005-20 +10.500] G4_BACKUP_WARN: fsync('/setting/astra/g5_backup.kv.tmp') 失败 errno=5",
    ]
    res = abl.analyze_lines(lines)
    assert res["meta"]["boot_count"] == 2
    assert res["meta"]["span_sec"] == 58.5

    kv = res["backup_kv"]
    assert kv["store_path"] == "/setting/astra/g5_backup.kv"
    assert kv["loaded_entries"] == 128
    assert kv["flush_count"] == 4
    assert kv["last_flush_entries"] == 130
    assert kv["last_flush_bytes"] == 4120
    assert kv["avg_flush_interval_ms"] == 2500.0
    assert kv["min_flush_interval_ms"] == 2000.0
    assert kv["avg_write_interval_ms"] == 750.0
    assert kv["min_write_interval_ms"] == 500.0

    cf = kv["subsystems"]["0x02cf"]
    assert cf["reads"] == 4
    assert cf["read_hits"] == 3
    assert cf["read_misses"] == 1
    assert cf["read_hit_rate"] == 0.75
    assert cf["writes"] == 3
    assert cf["write_ok"] == 2
    assert cf["write_errors"] == 1
    assert cf["write_hit_rate"] == 0.6667
    assert cf["rw_total"] == 7
    assert cf["rw_hits"] == 5
    assert cf["rw_hit_rate"] == 0.7143

    f9 = kv["subsystems"]["0x02f9"]
    assert f9["reads"] == 3
    assert f9["read_hits"] == 2
    assert f9["read_misses"] == 1
    assert f9["read_hit_rate"] == 0.6667
    assert f9["writes"] == 1
    assert f9["write_ok"] == 1
    assert f9["write_errors"] == 0
    assert f9["write_hit_rate"] == 1.0
    assert f9["rw_total"] == 4
    assert f9["rw_hits"] == 3
    assert f9["rw_hit_rate"] == 0.75

    assert kv["nread_multi"]["calls"] == 1
    assert kv["nread_multi"]["total_keys"] == 2000
    assert kv["nread_multi"]["total_hits"] == 128
    assert kv["nread_multi"]["total_vhits"] == 2
    assert kv["overlay"] == {"applied": 128, "total": 2000, "skipped_oob": 0}
    assert kv["write_errors"] == 1
    assert len(kv["warnings"]) == 1

    report_text = abl.format_report(res)
    assert "[8] Backup KV Health" in report_text
    assert "Loaded: 128 entries" in report_text
    assert "Flushes: 4" in report_text
    assert "0x02cf: read_hit=3/4 (75.0%)" in report_text
    assert "0x02f9: read_hit=2/3 (66.7%)" in report_text
    assert "overlay=128/2000" in report_text

    # Early BK_READ / BK_WRITE pre-G4_BACKUP probe format (as in cap.log)
    legacy_bk = abl.analyze_lines([
        "[R00000003-154 +11.830] BK_READ #1: id=0x02cf0044 rc=-1 out=[00 00 00 00 | 00 00 00 00]",
        "[R00000003-154 +11.840] BK_READ #2: id=0x003e0005 rc=16 out=[5a 56 2d 45 | 31 30 00 00]",
        "[R00000003-154 +11.848] BK_WRITE #1: id=0x00000107 -> rc=1",
        "[R00000003-154 +11.850] BK_WRITE #2: id=0x000002cf -> rc=-1",
    ])
    assert legacy_bk["backup_kv"]["subsystems"]["0x02cf"]["reads"] == 1
    assert legacy_bk["backup_kv"]["subsystems"]["0x02cf"]["read_hits"] == 0
    assert legacy_bk["backup_kv"]["subsystems"]["0x02cf"]["writes"] == 1
    assert legacy_bk["backup_kv"]["subsystems"]["0x02cf"]["write_errors"] == 1
    assert legacy_bk["backup_kv"]["subsystems"]["0x003e"]["read_hits"] == 1
    assert legacy_bk["backup_kv"]["subsystems"]["0x0107"]["write_ok"] == 1

    # Mount line format with trailing boot_present=%d from feat(oobe)
    oobe_mount = abl.analyze_lines([
        "[R00000006-10 +1.010] G4_BACKUP: 五代 0x02cf/0x02f9 KV 持久化覆写层挂载完成 (app=0x1000 mp5=0x2000 store='/setting/astra/g5_backup.kv' loaded=42 boot_present=1)",
    ])
    assert oobe_mount["backup_kv"]["loaded_entries"] == 42
    assert oobe_mount["backup_kv"]["store_path"] == "/setting/astra/g5_backup.kv"


def test_cli_clean_log_fail_on_issue_returns_zero(tmp_path: Path, capsys):
    lines = [
        "[R00000006-1 +1.000] G4_BACKUP: 已从 '/setting/astra/g5_backup.kv' 加载 42 条持久化设置",
        "[R00000006-1 +2.000] G4_BACKUP: nread #1 id=0x02cf02df sz=1 hit=1",
        "[R00000006-1 +2.500] G4_BACKUP: 已原子落盘 42 条设置 -> '/setting/astra/g5_backup.kv' (1024 B)",
        "[R00000006-1 +5.000] G4_MEDIA_MOV: mpr::RecStart ENTER(param=0x1000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000006-1 +5.010] G4_MEDIA_MOV: mpr::RecStart EXIT -> rc=0",
        "[R00000006-1 +8.000] G4_MEDIA_CFYS: Fsys_Combine('/M4ROOT/CLIP/C0001.MP4', '/M4ROOT/CLIP/C0001.TMP') -> pf_rc=0 errnum=0",
        "[R00000006-1 +8.050] G4_MEDIA_MOV: mpr::RecStop ENTER(param=0x1000 p0=0x1)",
        "[R00000006-1 +8.060] G4_MEDIA_MOV: mpr::RecStop EXIT -> rc=0",
        "[R00000006-1 +10.000] G4_MEDIA_PB: mpr::PbStart ENTER(param=0x2000 p0..7=[0x1 0x0 0x0 0x0 0x0 0x0 0x0 0x0])",
        "[R00000006-1 +10.005] G4_MEDIA_AVBBC_TX: msg=0x220 cmd=0x0 codec=0x1 fmt=0x2 sz=0x60->0x60 phys=0x1000 virt=0x2000 tr=0",
        "[R00000006-1 +10.006] G4_MEDIA_AVBBC_RX: msg=0x220 cmd=0x0 -> rc=1 rep=[0x0 0x0]",
        "[R00000006-1 +10.010] G4_MEDIA_AVBBC_CB #1: 转发四代 0x00c70047 回执 (msg=0x2000 mid=0x4e0 cid=0xc reg_rc=0) -> 五代 cb=0x3000 arg=0x4000",
        "[R00000006-1 +10.020] G4_MEDIA_PB: mpr::PbStart EXIT(param=0x2000) -> rc=0",
        "[R00000006-1 +12.000] G4_MEDIA_PB: mpr::PbStop ENTER(param=0x2000 p0=0x1)",
        "[R00000006-1 +12.010] G4_MEDIA_PB: mpr::PbStop EXIT(param=0x2000) -> rc=0",
    ]
    log_path = tmp_path / "clean.log"
    log_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    rc = abl.main([str(log_path), "--json", "--fail-on-issue"])
    assert rc == 0
    data = json.loads(capsys.readouterr().out)
    assert set(data.keys()) >= {
        "meta", "wbi", "sdf", "mpr_avbbc", "touch", "crashes",
        "recording", "playback", "backup_kv",
        "oobe", "creative_look", "menu_sdgate", "net_bridge", "ntsc_pal",
    }


def test_oobe_wizard_parsing_and_report():
    lines = [
        "[R00000007-1 +1.010] G4_BACKUP: 默认覆写 BKID 0x02cf0b92 (oobe_date_time_not_set) -> 0x2 (KV 无用户记录)",
        "[R00000007-1 +1.020] BOOT_OOBE: 启动时 g5_backup.kv 不存在且 oobe_on_fresh_kv=1，本次进入五代开机向导 (OOBE) 模式（放行向导屏，禁用 BOOT_BYPASS / BOOT_MENU_FALLBACK / WIZARD_BYPASS）",
        "[R00000007-1 +2.100] BOOT_OOBE: scr0039_open 放行五代开机向导 scr=0x10023，不触发 BOOT_BYPASS (reason: fresh_kv && oobe_on_fresh_kv=1, boot_mode=0, dt_status=2)",
        "[R00000007-1 +2.150] BOOT_OOBE: pcm_open_screen 放行向导屏 0x10023，不触发 BOOT_MENU_FALLBACK (reason: fresh_kv && oobe_on_fresh_kv=1)",
        "[R00000007-1 +2.200] G5_OOBE_SCR0039: scr=0x10023 dt_status=2",
        "[R00000007-1 +2.250] BOOT_OOBE_DIAG: fresh_kv=1 仍直接进入 rep_boot(0x10001) (dt_status@0x3a81234=0)",
    ]
    res = abl.analyze_lines(lines)
    oobe = res["oobe"]
    assert oobe["boot_oobe_count"] == 4
    assert oobe["mode_entered"] is True
    assert oobe["pcm_open_allowed_screens"] == ["0x10023"]
    assert oobe["scr0039_count"] == 3
    assert oobe["scr0039_dt_statuses"] == [2, 2, 0]
    assert oobe["last_dt_status"] == 0
    assert oobe["date_time_not_set_count"] == 1
    assert oobe["date_time_not_set_applied"] is True

    text = abl.format_report(res)
    assert "[9] OOBE Wizard" in text
    assert "BOOT_OOBE=4 (mode_entered=True)" in text
    assert "dt_status=[2, 2, 0]" in text
    assert "oobe_date_time_not_set=1" in text


def test_creative_look_pp_parsing_and_report():
    lines = [
        "[R00000007-2 +5.000] G5_CAM_TX_LOOK_PP #1: reason=live_slider_g5 look=0x03 active=1 cm=2 gamma=4 sat=3 bl=-2 detail=1 rc=0",
        "[R00000007-2 +5.100] G5_CAM_TX_LOOK_PP #2: reason=boot_sync look=0x03 active=1 cm=2 gamma=4 sat=3 bl=-2 detail=1 rc=-1",
        "[R00000007-2 +5.500] G5_CAM_TX_LOOK_PP #50: reason=live_slider_g5 look=0x0b active=1 cm=5 gamma=7 sat=-4 bl=6 detail=-3 rc=0",
    ]
    res = abl.analyze_lines(lines)
    clook = res["creative_look"]
    assert clook["inject_count"] == 3
    assert clook["max_seq"] == 50
    assert clook["ok_count"] == 2
    assert clook["fail_count"] == 1
    assert len(clook["failures"]) == 1
    assert clook["failures"][0]["seq"] == 2
    assert clook["failures"][0]["rc"] == -1
    assert clook["last"]["seq"] == 50
    assert clook["last"]["look"] == "0x0b"
    assert clook["last"]["active"] == 1
    assert clook["last"]["sat"] == -4
    assert clook["last"]["bl"] == 6
    assert clook["last"]["detail"] == -3
    assert clook["last"]["rc"] == 0

    text = abl.format_report(res)
    assert "[10] Creative Look PP" in text
    assert "Injections: 3 (max_seq=#50) | ok=2 | fail(rc!=0)=1" in text
    assert "look=0x0b active=1 sat=-4 bl=6 detail=-3 rc=0" in text
    assert "FAIL #2" in text


def test_cokee_menu_and_sdgate_parsing_and_report():
    lines = [
        "[R00000007-3 +0.500] ASTRA_SDGATE: 安全模式（SD 开关未开）忽略历史失败计数=2，复位计数继续启动五代",
        "[R00000007-3 +1.000] ASTRA_SDGATE: 安全模式：跳过 Cokee 菜单标题钩子（SD 开关未开），待心跳期 SD 可读时再试",
        "[R00000007-3 +11.000] G4_MENU: Cokee 自定义菜单标题钩子挂载完成 (app=0x1000 ob5=0x2000 fmt=0x1 setId=0x2 setStr=0x3 setDict=0x4)",
        "[R00000007-3 +11.100] G4_MENU: MyMenu 第 1 页标题覆写 -> 'Cokee' (setString #1)",
        "[R00000007-3 +12.000] G4_MENU: 解锁 Cokee/快门菜单项可见性 (silent=1 shutter:0->1 efcs:0->1)",
        "[R00000007-3 +12.500] G5_MENU_EFCS_WR: bkid=0x02cf00f8 val=2 -> 0x4099=1",
        "[R00000007-3 +12.600] G5_MENU_SHUTTER_TYPE_WR: bkid=0x02cf014d val=1 -> 0x4105=1",
        "[R00000007-3 +12.700] G4_MENU_WARN: mprotect GOT appFw.so (0x1234) 失败 errno=13",
    ]
    res = abl.analyze_lines(lines)
    msd = res["menu_sdgate"]
    assert msd["sdgate_count"] == 2
    assert msd["sdgate_safe_mode"] is True
    assert msd["g4_menu_hook_ready"] is True
    assert msd["g4_menu_title_overrides"] == ["Cokee"]
    assert msd["g4_menu_shutter_unlock_count"] == 1
    assert msd["g4_menu_shutter_unlocks"][0]["silent"] == 1
    assert msd["g4_menu_shutter_unlocks"][0]["shutter_from"] == 0
    assert msd["g4_menu_shutter_unlocks"][0]["shutter_to"] == 1
    assert msd["g4_menu_shutter_unlocks"][0]["efcs_to"] == 1
    assert msd["efcs_write_count"] == 1
    assert msd["efcs_writes"][0]["bkid"] == "0x02cf00f8"
    assert msd["efcs_writes"][0]["pid_0x4099"] == 1
    assert msd["shutter_type_write_count"] == 1
    assert msd["shutter_type_writes"][0]["bkid"] == "0x02cf014d"
    assert msd["shutter_type_writes"][0]["pid_0x4105"] == 1
    assert len(msd["g4_menu_warnings"]) == 1

    text = abl.format_report(res)
    assert "[11] Cokee Menu & SD Gate" in text
    assert "ASTRA_SDGATE: 2 (safe_mode=True)" in text
    assert "shutter_unlock=1" in text
    assert "EFCS=1 | ShutterType=1" in text
    assert "EFCS_WR" in text
    assert "SHUTTER_TYPE_WR" in text

    # Stage 3 lines (custom cloned items, RWL/AF unlocks and writes)
    stage3_lines = [
        "[R00000008-1 +10.000] G4_MENU: Cokee 自定义菜单标题钩子挂载完成 (app=0x1000 ob5=0x2000 fmt=0x1 setId=0x2 setStr=0x3 setDict=0x4)",
        "[R00000008-1 +10.010] G4_MENU: Cokee 阶段3 自定义克隆菜单项就绪 (cloned=2/2 liro=0x0116 hiplus=0x0123)",
        "[R00000008-1 +10.200] G4_MENU_VIS_WAIT: silent_vis=0 @ app+0x74359d8 (shutter=0 efcs=0 rwl=0 af=0 #1)",
        "[R00000008-1 +11.000] G4_MENU: 解锁 Cokee/快门菜单项可见性 (silent=2 shutter:0->2 efcs:0->2 rwl:0->2 af:0->2)",
        "[R00000008-1 +12.000] G5_MENU_RWL_WR: bkid=0x02cf02df val=0",
        "[R00000008-1 +12.100] G5_MENU_AF_WR: bkid=0x02cf02e3 val=1 -> 0x4116=1",
        "[R00000008-1 +12.200] G4_MENU_COKEE_WR: item=0x0116 (liro) opt=0x35e -> enabled=0",
    ]
    res3 = abl.analyze_lines(stage3_lines)
    msd3 = res3["menu_sdgate"]
    assert msd3["g4_menu_custom_cloned_count"] == 2
    assert msd3["vis_wait_count"] == 1
    assert "silent_vis=0" in (msd3["vis_wait_last"] or "")
    assert msd3["g4_menu_shutter_unlocks"][0]["rwl_to"] == 2
    assert msd3["g4_menu_shutter_unlocks"][0]["af_to"] == 2
    assert msd3["rwl_write_count"] == 1
    assert msd3["af_write_count"] == 1
    assert msd3["af_writes"][0]["pid_0x4116"] == 1
    assert msd3["cokee_custom_write_count"] == 1
    assert msd3["cokee_custom_writes"][0]["item"] == "0x0116"
    assert msd3["cokee_custom_writes"][0]["enabled"] == 0
    txt3 = abl.format_report(res3)
    assert "cloned=2/2" in txt3
    assert "VIS_WAIT: count=1" in txt3
    assert "COKEE_WR" in txt3


def test_creators_app_net_bridge_resolved_and_fallback():
    resolved_lines = [
        "[R00000007-4 +3.000] G4_NET: Creators' App / GOConnectionManager MAC+BSSID 桥接就绪 (app=0x1000 ifname_fn=0x5555)",
        "[R00000007-4 +15.000] G4_NET: GOConnectionManager::GetMacAddress -> 'AA:BB:CC:DD:EE:FF' (len=18 #1)",
        "[R00000007-4 +15.010] G4_NET: GOConnectionManager::GetBSSID -> 'AA:BB:CC:DD:EE:FF' (#1)",
    ]
    res_ok = abl.analyze_lines(resolved_lines)
    net_ok = res_ok["net_bridge"]
    assert net_ok["bridge_ready"] is True
    assert net_ok["ifname_fn"] == "0x5555"
    assert net_ok["status"] == "resolved"
    assert net_ok["used_fallback_mac"] is False
    assert net_ok["get_mac_resolved_count"] == 1
    assert net_ok["get_mac_fallback_count"] == 0
    assert net_ok["get_bssid_resolved_count"] == 1
    assert net_ok["get_bssid_fallback_count"] == 0
    assert net_ok["resolved_macs"] == ["AA:BB:CC:DD:EE:FF"]

    fallback_lines = [
        "[R00000007-5 +3.000] G4_NET: Creators' App / GOConnectionManager MAC+BSSID 桥接就绪 (app=0x1000 ifname_fn=(nil))",
        "[R00000007-5 +15.000] G4_NET: GOConnectionManager::GetMacAddress -> '02:00:00:00:00:00' (len=18 #1)",
        "[R00000007-5 +15.010] G4_NET: GOConnectionManager::GetBSSID -> '02:00:00:00:00:00' (#1)",
        "[R00000007-5 +15.020] G4_NET_WARN: mprotect GOT appFw.so (0x9999) 失败 errno=13",
    ]
    res_fb = abl.analyze_lines(fallback_lines)
    net_fb = res_fb["net_bridge"]
    assert net_fb["status"] == "fallback_only"
    assert net_fb["used_fallback_mac"] is True
    assert net_fb["get_mac_fallback_count"] == 1
    assert net_fb["get_bssid_fallback_count"] == 1
    assert net_fb["resolved_macs"] == []
    assert len(net_fb["warnings"]) == 1

    text = abl.format_report(res_fb)
    assert "[12] Creators' App Net Bridge" in text
    assert "Status: fallback_only | fallback_used=True" in text
    assert "NET_WARN" in text

    spoof_lines = [
        "[R00000007-8 +3.000] G4USB_PTP_SPOOF: 已挂钩 libOnDemandLoader.so GOT[dlopen] (base=0x4107000)",
        "[R00000007-8 +12.000] G4USB_PTP_SPOOF: 已挂载 libInfraRemote.so (base=0x7100000)",
        "[R00000007-8 +12.010] G4USB_PTP_SPOOF: ptp_put_str 'ZV-E10' -> 'ZV-1M2' (#1)",
        "[R00000007-8 +12.020] G4USB_PTP_SPOOF: MrpwDeviceManager::ReadBackup(0x003e0005) -> 'ZV-1M2' (#2)",
        "[R00000007-8 +14.000] G4BLE_ADV_SPOOF: 已挂载 libInfraBluetoothLowEnergy.so (base=0x7200000, pair_sym=1)",
        "[R00000007-8 +14.010] G4BLE_ADV_SPOOF: pvtCoreDmSetConfigAdvData len=22->22 model=5432->U0 tag2=1(0x00->0xc0) pair_en=1 (#1)",
    ]
    res_sp = abl.analyze_lines(spoof_lines)
    net_sp = res_sp["net_bridge"]
    assert net_sp["ptp_spoof_hooks"] == ["libOnDemandLoader.so", "libInfraRemote.so"]
    assert net_sp["ptp_spoof_hits"] == 2
    assert net_sp["ble_spoof_hooks"] == ["libInfraBluetoothLowEnergy.so"]
    assert net_sp["ble_spoof_hits"] == 1
    txt_sp = abl.format_report(res_sp)
    assert "USB PTP/MTP Spoof (ZV-1M2): hooks=[libOnDemandLoader.so, libInfraRemote.so] | hits=2" in txt_sp
    assert "BLE 0x012D Adv Spoof (U0): hooks=[libInfraBluetoothLowEnergy.so] | hits=1" in txt_sp


def test_ntsc_pal_selector_parsing_and_report():
    lines = [
        "[R00000007-6 +1.050] G4_BACKUP: 默认覆写 BKID 0x02cf0004 (ntsc_pal_selector_dst) -> 0x1 (KV 无用户记录)",
    ]
    res = abl.analyze_lines(lines)
    ntsc = res["ntsc_pal"]
    assert ntsc["applied"] is True
    assert ntsc["count"] == 1
    assert ntsc["last_bkid"] == "0x02cf0004"
    assert ntsc["last_val"] == "0x1"

    text = abl.format_report(res)
    assert "[13] NTSC/PAL Selector" in text
    assert "Applied: True (count=1, bkid=0x02cf0004, val=0x1)" in text


def test_creative_look_liro_parsing_and_report():
    lines = [
        "[R00000007-7 +1.100] G4ISP: 成功挂钩 set_color_mode_i (0x45b464c4) -> 放行 FL2(10->0x13) / FL3(11->0x14)",
        "[R00000007-7 +1.200] G4LIRO: 从 SD 包 '/mnt/sd/ASTRA/looks/02-sony-creative-11.bin' (ZVLOOK01) 覆写 9 档五代创意外观预设",
        "[R00000007-7 +2.100] G4LIRO: installed Thumb-2 LIRO (7240B @0x64724000, SHM @0x64720000, VTableA=7, VTableB=17)",
        "[R00000007-7 +2.110] G4LIRO: apply #1 reason=4074 look=FL(0x0f) bank=1 gen=1 ch=0xf flg=0xe sliders=[c=0 h=0 s=0 f=0 sat=0]",
        "[R00000007-7 +5.400] G4LIRO: mode=BYPASS #1 reason=live_4066 look=FL(0x0f) pp=1",
        "[R00000007-7 +10.200] G4_MENU: FL2/FL3 创意外观扩展已挂载 (got=3 bounds=1 wid=1 boxes=2)",
    ]
    res = abl.analyze_lines(lines)
    clook = res["creative_look"]
    assert clook["fl23_set_cm_hooked"] is True
    liro = clook["liro"]
    assert liro["installed"] is True
    assert liro["apply_count"] == 1
    assert liro["bypass_count"] == 1
    assert liro["sd_override_count"] == 9
    assert liro["last_look"] == "FL(0x0f)"
    assert liro["last_mode"] == "BYPASS"
    assert liro["last_gen"] == 1
    assert res["menu_sdgate"]["fl23_menu_ui_ready"] is True
    assert res["menu_sdgate"]["fl23_menu_ui_detail"] == {"got": 3, "bounds": 1, "wid": 1, "boxes": 2}
    text = abl.format_report(res)
    assert "FL2/FL3 Wire Hook: set_color_mode_i hooked" in text
    assert "fl23_ui=True" in text
    assert liro["fallback_reason"] is None

    text = abl.format_report(res)
    assert "[10] Creative Look PP" in text
    assert "LIRO: installed=True | apply=1 | bypass=1 | sd_override=9 | last_mode=BYPASS look=FL(0x0f) gen=1" in text
