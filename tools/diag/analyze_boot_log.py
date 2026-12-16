#!/usr/bin/env python3
"""Zero-dependency automated diagnostic analyzer for ZVE10-Astra boot.log files.

Parses real-device boot logs and extracts structured health reports for:
  1. WBI suspend / wake latency, stage progression, and stall points
  2. SDF IPC TX/RX pairing, error codes (e.g. 0x5), and DMM alloc_core errors
  3. MPR / AVBBC ENTER-without-EXIT hangs
  4. Touch coordinate out-of-bounds checks (against auto-detected or CLI max=(W,H))
  5. [CRASH] / legacy CRASH signal summaries and register dumps

Usage:
  python3 tools/diag/analyze_boot_log.py path/to/boot.log
  python3 tools/diag/analyze_boot_log.py path/to/boot.log --json
  python3 tools/diag/analyze_boot_log.py path/to/boot.log --touch-max 640x480
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from collections import Counter, defaultdict, deque
from pathlib import Path
from typing import Any

# Line prefix: [R00000002-154 +174.412] <body...>
RE_PREFIX = re.compile(r"^\[(?P<run>R[0-9A-Za-z-]+)\s+\+(?P<ts>\d+(?:\.\d+)?)\]\s*(?P<body>.*)$")

# WBI / PowerOff / Wake patterns
RE_POWEROFF_MPR = re.compile(r"POWEROFF_STAGE:\s*\[1/4\].*mpr::PowerOff")
RE_POWEROFF_WRITE_ENTER = re.compile(
    r"POWEROFF_STAGE:\s*\[4/4\]\s*im\.elf::write_power_state\([^)]*\)\s*ENTER\s+"
    r"is_warm=(?P<warm>\d+)\s+kv_flush=(?P<kv>\d+)\s*->\s*/sys/power/state='(?P<state>[^']*)'"
)
RE_POWEROFF_WRITE_EXIT = re.compile(
    r"POWEROFF_STAGE:\s*\[4/4\]\s*im\.elf::write_power_state\([^)]*\)\s*EXIT.*->\s*rc=(?P<rc>-?\d+)"
)
RE_POWEROFF_STAGE_PAIR = re.compile(
    r"POWEROFF_STAGE:\s*(?P<name>upm_cmp_[a-zA-Z0-9_]+(?:\s+#\d+)?)\s+(?P<dir>ENTER|EXIT)(?P<rest>.*)"
)
RE_POWEROFF_IM_PAIR = re.compile(
    r"(?P<tag>POWEROFF_IM_(?:SUS|RES)):\s*(?P<dir>ENTER|EXIT)\s+'(?P<sym>[^']+)'"
    r"(?:.*->\s*rc=(?P<rc>-?\d+)(?:\s*\((?P<ms>\d+)\s*ms\))?)?"
)
RE_POWEROFF_IM_SKIP = re.compile(r"POWEROFF_IM_(?:SUS|RES):\s*SKIP.*'(?P<sym>[^']+)'")
RE_WBI_WAKE_PAIR = re.compile(
    r"WBI_WAKE:\s*(?P<name>upm_cmp_on_ok|sequence_power_on::run)(?:\([^)]*\))?\s+(?P<dir>ENTER|EXIT)"
    r"(?:.*?(?:\((?P<ms>\d+)\s*ms\)|err=(?P<err>0x[0-9a-fA-F]+)))?"
)
RE_WBI_WAKE_MPR = re.compile(r"WBI_WAKE:.*mpr::PowerOn")
RE_POWEROFF_TIMEOUT = re.compile(r"POWEROFF_STAGE:\s*g_in_poweroff_seq\s+超过\s+(?P<ms>\d+)\s*ms")

# SDF IPC & DMM patterns
RE_SDF_TX = re.compile(
    r"G5_SDF_IPC_TX\s+#(?P<seq>\d+):\s*dst=(?P<dst>0x[0-9a-fA-F]+)\s+"
    r"reply=(?P<reply>0x[0-9a-fA-F]+)\s+sz=(?P<sz>0x[0-9a-fA-F]+)\s+"
    r"flag=(?P<flag>\d+)\s+rc=(?P<rc>-?\d+)\s+w0\.\.7=\[(?P<w07>[^\]]+)\]"
    r"(?:\s+w8\.\.16=\[(?P<w816>[^\]]+)\])?"
)
RE_SDF_RX = re.compile(
    r"G5_SDF_IPC_RX\s+#(?P<seq>\d+):\s*reply=(?P<reply>0x[0-9a-fA-F]+)\s+"
    r"sz=(?P<sz>0x[0-9a-fA-F]+)\s+rc=(?P<rc>-?\d+)\s+w0\.\.5=\[(?P<w05>[^\]]+)\]"
)
RE_SDF_ERR_LINE = re.compile(r"SDF Error:\s*\[(?P<code>0x[0-9a-fA-F]+)\]")
RE_DMM_ALLOC_ERR = re.compile(r"dmm\s+alloc_core\s+ERROR!\(ret_code\s*=\s*(?P<code>0x[0-9a-fA-F]+)\((?P<dec>-?\d+)\)")

# MPR / AVBBC ENTER/EXIT patterns
RE_MEDIA_ENTER_EXIT = re.compile(
    r"(?P<tag>G4_MEDIA_(?:MPR|STILL|MOV|PB|AVBBC)):\s*"
    r"(?P<fn>[A-Za-z0-9_:]+)\s+(?P<dir>ENTER|EXIT)\b(?P<rest>.*)"
)
RE_SET_PB_PARAM_RET = re.compile(
    r"G4_MEDIA_PB:\s*SetPlaybackParam\([^)]*\)\s*->\s*rc=(?P<rc>-?\d+)"
)
RE_AVBBC_TX = re.compile(
    r"G4_MEDIA_AVBBC_TX:\s*msg=(?P<msg>0x[0-9a-fA-F]+)\s+cmd=(?P<cmd>0x[0-9a-fA-F]+)"
)
RE_AVBBC_RX = re.compile(
    r"G4_MEDIA_AVBBC_RX:\s*msg=(?P<msg>0x[0-9a-fA-F]+)\s+cmd=(?P<cmd>0x[0-9a-fA-F]+)\s*->\s*rc=(?P<rc>-?\d+)"
)

# Touch patterns
RE_TP_MAX = re.compile(r"REAL_INPUT:.*InfraTp=.*max=\((?P<w>\d+),(?P<h>\d+)\)")
RE_TP_COORD = re.compile(
    r"(?P<tag>G5_KEY_TRACE|G5_IN_ALL_RAW)\b.*?(?:code=(?P<code>0x[0-9a-fA-F]+)).*?tp=\((?P<x>-?\d+),(?P<y>-?\d+)\)"
)
RE_TP_RECV = re.compile(r"G5_TP_RECV\s+#(?P<seq>\d+):.*msg0=(?P<msg0>0x[0-9a-fA-F]+)")
RE_TP_HB = re.compile(r"REAL_TP_HB\s+\[[^\]]+\]:.*vt4=(?P<vt4>\d+)")

# Crash patterns (supports both legacy `CRASH sig=` and async-signal-safe `[CRASH] sig=`)
RE_CRASH_LINE = re.compile(
    r"(?:\[CRASH\]|(?<![A-Z_])CRASH)\s+sig=(?P<sig>\d+)\s+tid=(?P<tid>-?\d+)\s+"
    r"fault=(?P<fault>0x[0-9a-fA-F]+)(?:\s+pc=(?P<pc>0x[0-9a-fA-F]+(?:\([^)]*\))?))?"
    r"(?:\s+lr=(?P<lr>0x[0-9a-fA-F]+(?:\([^)]*\))?))?(?:\s+sp=(?P<sp>0x[0-9a-fA-F]+))?"
)
RE_CRASH_REG = re.compile(r"\[REG\]\s*(?P<regs>R0=.*)")
RE_CRASH_IMMUNITY = re.compile(r"\[CRASH\]\s+(?P<note>(?:IMMUNITY|ASTRA_SIGTRAP_BYPASSED):.*)")


def _sdf_op_name(w0: int) -> str:
    cmd = (w0 >> 16) & 0xFFFF
    if cmd == 0x0003:
        return "ApiResizeRotate(cmd=3)"
    if cmd == 0x0005:
        return "ApiJpegDecode(cmd=5)"
    return f"cmd=0x{cmd:04x}"


def _parse_hex_words(raw: str) -> list[int]:
    out: list[int] = []
    for tok in raw.strip().split():
        try:
            out.append(int(tok, 16))
        except ValueError:
            pass
    return out


def analyze_lines(
    lines: list[str],
    touch_max_override: tuple[int, int] | None = None,
) -> dict[str, Any]:
    """Analyze boot.log lines and return a structured diagnostic dictionary."""
    total_lines = len(lines)
    first_ts: float | None = None
    last_ts: float | None = None
    runs_seen: list[str] = []
    runs_set: set[str] = set()

    # 1. WBI / PowerOff / Wake state
    wbi_poweroff_start_ts: float | None = None
    wbi_poweroff_start_line: int | None = None
    wbi_write_state_enter_ts: float | None = None
    wbi_write_state_enter_line: int | None = None
    wbi_write_state_exit_ts: float | None = None
    wbi_write_state_exit_rc: int | None = None
    wbi_write_state_target: str | None = None
    wbi_stage_open: dict[str, tuple[int, float | None]] = {}
    wbi_stage_durations: list[dict[str, Any]] = []
    wbi_im_open: dict[tuple[str, str], tuple[int, float | None]] = {}
    wbi_im_completed: list[dict[str, Any]] = []
    wbi_im_skipped: list[str] = []
    wbi_im_nonzero_rc: list[dict[str, Any]] = []
    wbi_wake_open: dict[str, tuple[int, float | None]] = {}
    wbi_wake_events: list[dict[str, Any]] = []
    wbi_poweroff_timeouts: list[dict[str, Any]] = []

    # 2. SDF TX/RX & DMM alloc_core state
    sdf_pending_by_reply: dict[str, deque[dict[str, Any]]] = defaultdict(deque)
    sdf_transactions: list[dict[str, Any]] = []
    sdf_err_counts: Counter[str] = Counter()
    dmm_alloc_errors: list[dict[str, Any]] = []

    # 3. MPR / AVBBC ENTER/EXIT state
    media_open: dict[tuple[str, str], deque[dict[str, Any]]] = defaultdict(deque)
    media_completed_count = 0
    avbbc_open: dict[tuple[str, str], deque[dict[str, Any]]] = defaultdict(deque)
    avbbc_tx_count = 0
    avbbc_rx_count = 0
    avbbc_nonzero_rc: list[dict[str, Any]] = []

    # 4. Touch state
    detected_touch_max: tuple[int, int] | None = None
    touch_samples: list[dict[str, Any]] = []
    tp_recv_count = 0
    tp_hb_max_vt4 = 0

    # 5. Crash state
    crashes: list[dict[str, Any]] = []

    for lineno, raw_line in enumerate(lines, 1):
        line = raw_line.rstrip("\r\n")
        ts: float | None = None
        body = line
        m_pre = RE_PREFIX.match(line)
        if m_pre:
            run_id = m_pre.group("run")
            if run_id not in runs_set:
                runs_set.add(run_id)
                runs_seen.append(run_id)
            ts = float(m_pre.group("ts"))
            if first_ts is None:
                first_ts = ts
            last_ts = ts
            body = m_pre.group("body")

        # --- 1. WBI / PowerOff / Wake ---
        if RE_POWEROFF_MPR.search(body):
            wbi_poweroff_start_ts = ts
            wbi_poweroff_start_line = lineno
            continue

        m = RE_POWEROFF_WRITE_ENTER.search(body)
        if m:
            wbi_write_state_enter_ts = ts
            wbi_write_state_enter_line = lineno
            wbi_write_state_target = m.group("state")
            continue

        m = RE_POWEROFF_WRITE_EXIT.search(body)
        if m:
            wbi_write_state_exit_ts = ts
            wbi_write_state_exit_rc = int(m.group("rc"))
            continue

        m = RE_POWEROFF_TIMEOUT.search(body)
        if m:
            wbi_poweroff_timeouts.append({"line": lineno, "ts": ts, "timeout_ms": int(m.group("ms"))})
            continue

        m = RE_POWEROFF_STAGE_PAIR.search(body)
        if m:
            name, direction = m.group("name"), m.group("dir")
            if direction == "ENTER":
                wbi_stage_open[name] = (lineno, ts)
            else:
                start = wbi_stage_open.pop(name, None)
                dur_ms = round((ts - start[1]) * 1000.0, 1) if (start and ts is not None and start[1] is not None) else None
                wbi_stage_durations.append({
                    "stage": name,
                    "enter_line": start[0] if start else None,
                    "exit_line": lineno,
                    "duration_ms": dur_ms,
                })
            continue

        m = RE_POWEROFF_IM_PAIR.search(body)
        if m:
            tag, direction, sym = m.group("tag"), m.group("dir"), m.group("sym")
            key = (tag, sym)
            if direction == "ENTER":
                wbi_im_open[key] = (lineno, ts)
            else:
                start = wbi_im_open.pop(key, None)
                rc_val = int(m.group("rc")) if m.group("rc") is not None else None
                ms_val = float(m.group("ms")) if m.group("ms") is not None else (
                    round((ts - start[1]) * 1000.0, 1) if (start and ts is not None and start[1] is not None) else None
                )
                rec = {
                    "phase": "resume" if tag.endswith("_RES") else "suspend",
                    "symbol": sym,
                    "enter_line": start[0] if start else None,
                    "exit_line": lineno,
                    "rc": rc_val,
                    "duration_ms": ms_val,
                }
                wbi_im_completed.append(rec)
                if rc_val is not None and rc_val != 0:
                    wbi_im_nonzero_rc.append(rec)
            continue

        m = RE_POWEROFF_IM_SKIP.search(body)
        if m:
            wbi_im_skipped.append(m.group("sym"))
            continue

        m = RE_WBI_WAKE_PAIR.search(body)
        if m:
            name, direction = m.group("name"), m.group("dir")
            if direction == "ENTER":
                wbi_wake_open[name] = (lineno, ts)
            else:
                start = wbi_wake_open.pop(name, None)
                ms_val = float(m.group("ms")) if m.group("ms") is not None else (
                    round((ts - start[1]) * 1000.0, 1) if (start and ts is not None and start[1] is not None) else None
                )
                wbi_wake_events.append({
                    "event": name,
                    "enter_line": start[0] if start else None,
                    "exit_line": lineno,
                    "duration_ms": ms_val,
                    "err": m.group("err"),
                })
            continue

        if RE_WBI_WAKE_MPR.search(body):
            wbi_wake_events.append({"event": "mpr::PowerOn", "enter_line": lineno, "exit_line": lineno, "duration_ms": 0.0, "err": None})
            continue

        # --- 2. SDF IPC & DMM ---
        m = RE_SDF_TX.search(body)
        if m:
            w07 = _parse_hex_words(m.group("w07"))
            w816 = _parse_hex_words(m.group("w816")) if m.group("w816") else []
            w0 = w07[0] if w07 else 0
            rec = {
                "tx_seq": int(m.group("seq")),
                "tx_line": lineno,
                "tx_ts": ts,
                "dst": m.group("dst").lower(),
                "reply": m.group("reply").lower(),
                "sz": int(m.group("sz"), 16),
                "tx_rc": int(m.group("rc")),
                "w0": f"0x{w0:08x}",
                "op": _sdf_op_name(w0),
                "src_unit_type": f"0x{w07[6]:08x}" if len(w07) > 6 else None,
                "src_handle": f"0x{w07[7]:08x}" if len(w07) > 7 else None,
                "dst_unit_type": f"0x{w816[6]:08x}" if len(w816) > 6 else None,
                "dst_handle": f"0x{w816[7]:08x}" if len(w816) > 7 else None,
                "ack_rx": None,
                "comp_rx": None,
                "status": "pending",
                "err_code": None,
                "latency_ms": None,
            }
            sdf_transactions.append(rec)
            sdf_pending_by_reply[rec["reply"]].append(rec)
            continue

        m = RE_SDF_RX.search(body)
        if m:
            reply = m.group("reply").lower()
            rx_sz = int(m.group("sz"), 16)
            w05 = _parse_hex_words(m.group("w05"))
            rx_info = {
                "rx_seq": int(m.group("seq")),
                "rx_line": lineno,
                "rx_ts": ts,
                "sz": rx_sz,
                "rx_rc": int(m.group("rc")),
                "w2_err": f"0x{w05[2]:08x}" if len(w05) > 2 else None,
                "w3_unit": f"0x{w05[3]:08x}" if len(w05) > 3 else None,
                "w4_handle": f"0x{w05[4]:08x}" if len(w05) > 4 else None,
            }
            q = sdf_pending_by_reply.get(reply)
            if q:
                cur = q[0]
                if rx_sz == 0x10 and cur["ack_rx"] is None:
                    cur["ack_rx"] = rx_info
                else:
                    cur["comp_rx"] = rx_info
                    err_val = w05[2] if len(w05) > 2 else 0
                    cur["err_code"] = f"0x{err_val:08x}"
                    cur["status"] = "ok" if (err_val == 0 and rx_info["rx_rc"] == 0) else "error"
                    if ts is not None and cur["tx_ts"] is not None:
                        cur["latency_ms"] = round((ts - cur["tx_ts"]) * 1000.0, 1)
                    q.popleft()
            continue

        m = RE_SDF_ERR_LINE.search(body)
        if m:
            sdf_err_counts[m.group("code").lower()] += 1
            continue

        m = RE_DMM_ALLOC_ERR.search(body)
        if m:
            dmm_alloc_errors.append({
                "line": lineno,
                "ts": ts,
                "ret_hex": m.group("code").lower(),
                "ret_dec": int(m.group("dec")),
            })
            continue

        # --- 3. MPR / AVBBC ENTER/EXIT ---
        m = RE_MEDIA_ENTER_EXIT.search(body)
        if m:
            tag, fn, direction = m.group("tag"), m.group("fn"), m.group("dir")
            key = (tag, fn)
            if direction == "ENTER":
                media_open[key].append({"tag": tag, "fn": fn, "line": lineno, "ts": ts, "raw": body[:160]})
            else:
                if media_open[key]:
                    media_open[key].popleft()
                    media_completed_count += 1
            continue

        m = RE_SET_PB_PARAM_RET.search(body)
        if m:
            key = ("G4_MEDIA_PB", "SetPlaybackParam")
            if media_open[key]:
                media_open[key].popleft()
                media_completed_count += 1
            continue

        m = RE_AVBBC_TX.search(body)
        if m:
            avbbc_tx_count += 1
            key = (m.group("msg").lower(), m.group("cmd").lower())
            avbbc_open[key].append({"msg": key[0], "cmd": key[1], "line": lineno, "ts": ts, "raw": body[:160]})
            continue

        m = RE_AVBBC_RX.search(body)
        if m:
            avbbc_rx_count += 1
            key = (m.group("msg").lower(), m.group("cmd").lower())
            rc_val = int(m.group("rc"))
            if avbbc_open[key]:
                avbbc_open[key].popleft()
            if rc_val != 0:
                avbbc_nonzero_rc.append({"msg": key[0], "cmd": key[1], "rc": rc_val, "line": lineno, "ts": ts})
            continue

        # --- 4. Touch ---
        m = RE_TP_MAX.search(body)
        if m:
            detected_touch_max = (int(m.group("w")), int(m.group("h")))
            continue

        m = RE_TP_COORD.search(body)
        if m:
            x, y = int(m.group("x")), int(m.group("y"))
            touch_samples.append({
                "line": lineno,
                "ts": ts,
                "tag": m.group("tag"),
                "code": m.group("code").lower(),
                "x": x,
                "y": y,
            })
            continue

        if RE_TP_RECV.search(body):
            tp_recv_count += 1
            continue

        m = RE_TP_HB.search(body)
        if m:
            vt4 = int(m.group("vt4"))
            if vt4 > tp_hb_max_vt4:
                tp_hb_max_vt4 = vt4
            continue

        # --- 5. Crash ---
        m = RE_CRASH_LINE.search(body)
        if m:
            crashes.append({
                "line": lineno,
                "ts": ts,
                "sig": int(m.group("sig")),
                "tid": int(m.group("tid")),
                "fault": m.group("fault").lower(),
                "pc": m.group("pc"),
                "lr": m.group("lr"),
                "sp": m.group("sp"),
                "regs": None,
                "note": None,
            })
            continue

        m = RE_CRASH_REG.search(body)
        if m and crashes and crashes[-1]["regs"] is None:
            crashes[-1]["regs"] = m.group("regs")
            continue

        m = RE_CRASH_IMMUNITY.search(body)
        if m and crashes and crashes[-1]["note"] is None:
            crashes[-1]["note"] = m.group("note")
            continue

    # Finalize WBI summary
    wbi_stalls: list[dict[str, Any]] = []
    for stage_name, (ln, st_ts) in wbi_stage_open.items():
        wbi_stalls.append({"type": "poweroff_stage", "name": stage_name, "enter_line": ln, "enter_ts": st_ts})
    for (tag, sym), (ln, st_ts) in wbi_im_open.items():
        wbi_stalls.append({"type": tag.lower(), "name": sym, "enter_line": ln, "enter_ts": st_ts})
    for wake_name, (ln, st_ts) in wbi_wake_open.items():
        wbi_stalls.append({"type": "wbi_wake", "name": wake_name, "enter_line": ln, "enter_ts": st_ts})
    if wbi_poweroff_start_ts is not None and wbi_write_state_enter_ts is None:
        wbi_stalls.append({
            "type": "incomplete_poweroff",
            "name": "write_power_state_not_reached",
            "enter_line": wbi_poweroff_start_line,
            "enter_ts": wbi_poweroff_start_ts,
        })

    poweroff_total_ms: float | None = None
    if wbi_poweroff_start_ts is not None and wbi_write_state_enter_ts is not None:
        poweroff_total_ms = round((wbi_write_state_enter_ts - wbi_poweroff_start_ts) * 1000.0, 1)

    sleep_to_wake_ms: float | None = None
    if wbi_write_state_enter_ts is not None and wbi_write_state_exit_ts is not None:
        sleep_to_wake_ms = round((wbi_write_state_exit_ts - wbi_write_state_enter_ts) * 1000.0, 1)

    slowest_im = sorted(
        [x for x in wbi_im_completed if x["duration_ms"] is not None],
        key=lambda x: x["duration_ms"],
        reverse=True,
    )[:5]

    # Finalize SDF summary
    sdf_errors = [t for t in sdf_transactions if t["status"] == "error"]
    sdf_pending = [t for t in sdf_transactions if t["status"] == "pending"]
    sdf_ok = [t for t in sdf_transactions if t["status"] == "ok"]

    # Finalize MPR / AVBBC hangs
    mpr_hangs: list[dict[str, Any]] = []
    for (_tag, _fn), dq in media_open.items():
        mpr_hangs.extend(list(dq))
    avbbc_hangs: list[dict[str, Any]] = []
    for (_msg, _cmd), dq in avbbc_open.items():
        avbbc_hangs.extend(list(dq))

    # Finalize Touch OOB
    eff_touch_max = touch_max_override or detected_touch_max or (640, 480)
    max_x, max_y = eff_touch_max
    touch_oob: list[dict[str, Any]] = []
    touch_nonzero = 0
    for s in touch_samples:
        x, y = s["x"], s["y"]
        if (x, y) == (0, 0) or (x, y) == (-1, -1):
            continue
        touch_nonzero += 1
        if x < 0 or y < 0 or x > max_x or y > max_y:
            touch_oob.append({**s, "limit": [max_x, max_y]})

    return {
        "meta": {
            "total_lines": total_lines,
            "runs": runs_seen,
            "first_ts": first_ts,
            "last_ts": last_ts,
            "span_sec": round(last_ts - first_ts, 3) if (first_ts is not None and last_ts is not None) else None,
        },
        "wbi": {
            "poweroff_triggered": wbi_poweroff_start_ts is not None,
            "poweroff_start_line": wbi_poweroff_start_line,
            "poweroff_start_ts": wbi_poweroff_start_ts,
            "write_power_state_reached": wbi_write_state_enter_ts is not None,
            "write_power_state_target": wbi_write_state_target,
            "write_power_state_enter_line": wbi_write_state_enter_line,
            "write_power_state_exit_rc": wbi_write_state_exit_rc,
            "poweroff_total_ms": poweroff_total_ms,
            "sleep_to_wake_ms": sleep_to_wake_ms,
            "stage_durations": wbi_stage_durations,
            "im_callbacks_completed": len(wbi_im_completed),
            "im_callbacks_skipped": wbi_im_skipped,
            "im_nonzero_rc": wbi_im_nonzero_rc,
            "im_slowest_top5": slowest_im,
            "wake_events": wbi_wake_events,
            "poweroff_timeouts": wbi_poweroff_timeouts,
            "stalls": wbi_stalls,
        },
        "sdf": {
            "tx_total": len(sdf_transactions),
            "ok_count": len(sdf_ok),
            "error_count": len(sdf_errors),
            "unmatched_tx_count": len(sdf_pending),
            "appfw_sdf_error_lines": dict(sdf_err_counts),
            "dmm_alloc_core_errors": len(dmm_alloc_errors),
            "dmm_alloc_core_error_samples": dmm_alloc_errors[:10],
            "failed_transactions": sdf_errors,
            "unmatched_transactions": sdf_pending,
        },
        "mpr_avbbc": {
            "mpr_completed_pairs": media_completed_count,
            "mpr_hangs": mpr_hangs,
            "avbbc_tx_count": avbbc_tx_count,
            "avbbc_rx_count": avbbc_rx_count,
            "avbbc_hangs": avbbc_hangs,
            "avbbc_nonzero_rc": avbbc_nonzero_rc,
        },
        "touch": {
            "detected_max": list(detected_touch_max) if detected_touch_max else None,
            "effective_max": [max_x, max_y],
            "tp_recv_count": tp_recv_count,
            "tp_hb_max_vt4": tp_hb_max_vt4,
            "coord_samples_total": len(touch_samples),
            "coord_samples_nonzero": touch_nonzero,
            "oob_count": len(touch_oob),
            "oob_samples": touch_oob[:20],
        },
        "crashes": {
            "count": len(crashes),
            "events": crashes,
        },
    }


def analyze_file(path: str | Path, touch_max_override: tuple[int, int] | None = None) -> dict[str, Any]:
    p = Path(path)
    lines = p.read_text(encoding="utf-8", errors="replace").splitlines()
    result = analyze_lines(lines, touch_max_override=touch_max_override)
    result["meta"]["file"] = str(p.name)
    return result


def format_report(report: dict[str, Any]) -> str:
    meta = report["meta"]
    wbi = report["wbi"]
    sdf = report["sdf"]
    ma = report["mpr_avbbc"]
    tp = report["touch"]
    cr = report["crashes"]

    out: list[str] = []
    out.append(f"=== Boot Log Diagnostic Report: {meta.get('file', '<stdin>')} ===")
    out.append(
        f"Lines: {meta['total_lines']} | Runs: {', '.join(meta['runs']) or 'none'} | "
        f"Time span: +{meta['first_ts']}s .. +{meta['last_ts']}s ({meta['span_sec']}s)"
    )

    # 1. WBI
    out.append("\n[1] WBI PowerOff / Wake")
    if not wbi["poweroff_triggered"] and not wbi["wake_events"]:
        out.append("  No WBI poweroff/wake sequence observed.")
    else:
        out.append(
            f"  PowerOff triggered: {wbi['poweroff_triggered']} (L{wbi['poweroff_start_line']}) | "
            f"write_power_state reached: {wbi['write_power_state_reached']} "
            f"(target={wbi['write_power_state_target']!r}) | total={wbi['poweroff_total_ms']} ms"
        )
        if wbi["sleep_to_wake_ms"] is not None:
            out.append(
                f"  Wake return: write_power_state EXIT rc={wbi['write_power_state_exit_rc']} "
                f"(sleep->wake={wbi['sleep_to_wake_ms']} ms)"
            )
        if wbi["stage_durations"]:
            stages_str = ", ".join(f"{s['stage']}={s['duration_ms']}ms" for s in wbi["stage_durations"])
            out.append(f"  Stages: {stages_str}")
        out.append(
            f"  IM callbacks: {wbi['im_callbacks_completed']} completed, "
            f"{len(wbi['im_callbacks_skipped'])} skipped, {len(wbi['im_nonzero_rc'])} non-zero rc"
        )
        if wbi["im_slowest_top5"]:
            top_str = ", ".join(f"{x['symbol']}({x['duration_ms']}ms, rc={x['rc']})" for x in wbi["im_slowest_top5"])
            out.append(f"  Slowest IM callbacks: {top_str}")
        if wbi["wake_events"]:
            wk_str = ", ".join(f"{e['event']}({e['duration_ms']}ms)" for e in wbi["wake_events"])
            out.append(f"  Wake events: {wk_str}")
        if wbi["stalls"]:
            out.append(f"  STALLS ({len(wbi['stalls'])}):")
            for st in wbi["stalls"]:
                out.append(f"    - [{st['type']}] {st['name']} (entered @ L{st['enter_line']}, +{st['enter_ts']}s)")

    # 2. SDF
    out.append("\n[2] SDF IPC & DMM")
    out.append(
        f"  TX total: {sdf['tx_total']} | OK: {sdf['ok_count']} | "
        f"Error: {sdf['error_count']} | Unmatched TX: {sdf['unmatched_tx_count']}"
    )
    out.append(
        f"  APPFW SDF Error lines: {sdf['appfw_sdf_error_lines'] or 'none'} | "
        f"dmm alloc_core ERRORs: {sdf['dmm_alloc_core_errors']}"
    )
    for t in sdf["failed_transactions"][:10]:
        out.append(
            f"    - TX #{t['tx_seq']} L{t['tx_line']} {t['op']} src=({t['src_unit_type']},{t['src_handle']}) "
            f"dst=({t['dst_unit_type']},{t['dst_handle']}) -> err={t['err_code']} ({t['latency_ms']} ms)"
        )
    for t in sdf["unmatched_transactions"][:10]:
        out.append(f"    - UNMATCHED TX #{t['tx_seq']} L{t['tx_line']} {t['op']} reply={t['reply']}")

    # 3. MPR / AVBBC
    out.append("\n[3] MPR / AVBBC Hangs")
    out.append(
        f"  MPR completed pairs: {ma['mpr_completed_pairs']} | MPR hangs (ENTER w/o EXIT): {len(ma['mpr_hangs'])} | "
        f"AVBBC TX/RX: {ma['avbbc_tx_count']}/{ma['avbbc_rx_count']} | AVBBC hangs: {len(ma['avbbc_hangs'])}"
    )
    for h in ma["mpr_hangs"][:10]:
        out.append(f"    - HANG {h['tag']}:{h['fn']} @ L{h['line']} (+{h['ts']}s)")
    for h in ma["avbbc_hangs"][:10]:
        out.append(f"    - HANG AVBBC msg={h['msg']} cmd={h['cmd']} @ L{h['line']} (+{h['ts']}s)")

    # 4. Touch
    out.append("\n[4] Touch Coordinates")
    out.append(
        f"  Bounds: {tp['effective_max'][0]}x{tp['effective_max'][1]} "
        f"(detected={tp['detected_max']}) | G5_TP_RECV={tp['tp_recv_count']} | max_vt4={tp['tp_hb_max_vt4']}"
    )
    out.append(
        f"  Coord samples: {tp['coord_samples_total']} total, "
        f"{tp['coord_samples_nonzero']} non-zero, {tp['oob_count']} OOB"
    )
    for o in tp["oob_samples"][:10]:
        out.append(
            f"    - OOB L{o['line']} (+{o['ts']}s) {o['tag']} code={o['code']} "
            f"tp=({o['x']},{o['y']}) > {o['limit'][0]}x{o['limit'][1]}"
        )

    # 5. Crashes
    out.append("\n[5] Crashes")
    if cr["count"] == 0:
        out.append("  No crashes detected.")
    else:
        out.append(f"  Total crashes: {cr['count']}")
        for c in cr["events"]:
            out.append(
                f"    - L{c['line']} (+{c['ts']}s) sig={c['sig']} tid={c['tid']} "
                f"fault={c['fault']} pc={c['pc']} lr={c['lr']} sp={c['sp']}"
            )
            if c["note"]:
                out.append(f"      note: {c['note']}")

    return "\n".join(out)


def _parse_touch_max(val: str) -> tuple[int, int]:
    m = re.match(r"^(\d+)[xX,](\d+)$", val.strip())
    if not m:
        raise argparse.ArgumentTypeError("touch-max must be WxH (e.g. 640x480)")
    return int(m.group(1)), int(m.group(2))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Analyze ZVE10-Astra boot.log diagnostics.")
    parser.add_argument("log_file", help="Path to boot.log")
    parser.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")
    parser.add_argument(
        "--touch-max",
        type=_parse_touch_max,
        default=None,
        help="Override touch coordinate bounds WxH (default: auto-detect or 640x480)",
    )
    parser.add_argument(
        "--fail-on-issue",
        action="store_true",
        help="Exit with code 2 if crashes, hangs, stalls, SDF errors, or touch OOB are found",
    )
    args = parser.parse_args(argv)

    p = Path(args.log_file)
    if not p.is_file():
        print(f"error: file not found: {p}", file=sys.stderr)
        return 1

    report = analyze_file(p, touch_max_override=args.touch_max)
    if args.as_json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    else:
        print(format_report(report))

    if args.fail_on_issue:
        has_issue = (
            report["crashes"]["count"] > 0
            or len(report["wbi"]["stalls"]) > 0
            or report["sdf"]["error_count"] > 0
            or report["sdf"]["unmatched_tx_count"] > 0
            or len(report["mpr_avbbc"]["mpr_hangs"]) > 0
            or len(report["mpr_avbbc"]["avbbc_hangs"]) > 0
            or report["touch"]["oob_count"] > 0
        )
        return 2 if has_issue else 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
