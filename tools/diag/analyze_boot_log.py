#!/usr/bin/env python3
"""Zero-dependency automated diagnostic analyzer for ZVE10-Astra boot.log files.

Parses real-device boot and runtime logs and extracts structured health reports for:
  1. WBI suspend / wake latency, stage progression, and stall points
  2. SDF IPC TX/RX pairing, error codes (e.g. 0x5), and DMM alloc_core errors
  3. MPR / AVBBC ENTER-without-EXIT hangs
  4. Touch coordinate out-of-bounds checks (against auto-detected or CLI max=(W,H))
  5. [CRASH] / legacy CRASH signal summaries and register dumps
  6. Movie recording pipeline (RecStart/RecStop, AVBBC 0x210, AI_ADAPT, DMAC,
     CallbackPointForMovieWriter, Fsys_Combine, NotifyMovieRecError, XAVCS_BLOG)
  7. Movie playback pipeline (SetPlaybackParam, PbStart/PbPause/PbStop, AVBBC 0x220,
     session duration, missing AVBBC receipt, rapid PbStart->PbPause freeze frames)
  8. Backup KV health (loaded entries, flush count & write/flush intervals,
     0x02f9 / 0x02cf read/write hit rates, warnings)
  9. OOBE wizard (BOOT_OOBE, G5_OOBE_SCR0039 dt_status, oobe_date_time_not_set)
 10. Gen5 Creative Look PP (G5_CAM_TX_LOOK_PP inject/fail counts & latest params)
 11. Cokee menu & SD gate (ASTRA_SDGATE, G4_MENU shutter unlock, EFCS/shutter-type writes)
 12. Creators' App net bridge (G4_NET GetMacAddress/GetBSSID resolved vs fallback MAC)
 13. NTSC/PAL selector (ntsc_pal_selector_dst virtual default override)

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
RE_BOOT_BANNER = re.compile(r"====\s*appFwBoot\(g4host\)")

# WBI / PowerOff / Wake patterns
RE_POWEROFF_MPR = re.compile(r"POWEROFF_STAGE:\s*(?:\[1/4\]\s*)?.*mpr::PowerOff")
RE_POWEROFF_WRITE_ENTER = re.compile(
    r"POWEROFF_STAGE:\s*\[4/4\]\s*im\.elf::write_power_state\([^)]*\)\s*ENTER\s+"
    r"(?:is_warm=(?P<warm>\d+)|orig_warm=(?P<orig_warm>\d+)\s+eff_warm=(?P<eff_warm>\d+).*?)\s+"
    r"kv_flush=(?P<kv>\d+)\s*->\s*/sys/power/state='(?P<state>[^']*)'"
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
RE_EXIT_RC = re.compile(r"->\s*rc=(?P<rc>-?\d+)")
RE_SET_PB_PARAM_RET = re.compile(
    r"G4_MEDIA_PB:\s*SetPlaybackParam\([^)]*\)\s*->\s*rc=(?P<rc>-?\d+)"
)
RE_AVBBC_TX = re.compile(
    r"G4_MEDIA_AVBBC_TX:\s*msg=(?P<msg>0x[0-9a-fA-F]+)\s+cmd=(?P<cmd>0x[0-9a-fA-F]+)"
    r"(?:\s+codec=(?P<codec>0x[0-9a-fA-F]+)\s+fmt=(?P<fmt>0x[0-9a-fA-F]+)"
    r"\s+sz=(?P<orig_sz>0x[0-9a-fA-F]+)->(?P<new_sz>0x[0-9a-fA-F]+))?"
    r"(?:.*?\btr=(?P<tr>-?\d+))?"
)
RE_AVBBC_RX = re.compile(
    r"G4_MEDIA_AVBBC_RX:\s*msg=(?P<msg>0x[0-9a-fA-F]+)\s+cmd=(?P<cmd>0x[0-9a-fA-F]+)\s*->\s*rc=(?P<rc>-?\d+)"
    r"(?:\s+rep=\[(?P<rep>[^\]]+)\])?"
)
RE_AVBBC_CB = re.compile(
    r"G4_MEDIA_AVBBC_CB\s+#(?P<seq>\d+):\s*(?P<desc>.*?)\(msg=(?P<msg>0x[0-9a-fA-F]+|\(nil\)|0)\s+"
    r"mid=(?P<mid>0x[0-9a-fA-F]+)\s+cid=(?P<cid>0x[0-9a-fA-F]+)(?:\s+reg_rc=(?P<reg_rc>-?\d+))?\)"
)

# Movie recording pipeline patterns
RE_AI_ADAPT = re.compile(
    r"G4_MEDIA_AI_ADAPT:\s*stream=(?P<stream>\d+)\s+wp=(?P<wp>\d+)\s+cnt=(?P<cnt>\d+)\s+copied=(?P<copied>\d+)"
    r"(?:\s+AI\[1\]=\[w0=(?P<w0>0x[0-9a-fA-F]+)\s+pts=(?P<pts>0x[0-9a-fA-F]+)\s+"
    r"addr=(?P<addr>0x[0-9a-fA-F]+)\s+len=(?P<len>0x[0-9a-fA-F]+)\])?"
)
RE_DMAC_TRANSFER = re.compile(
    r"G4_MEDIA_DMAC:\s*XdmacLib::Transfer\s+#(?P<seq>\d+)\s+\(self=(?P<self>[^)]+)\)\s*->\s*rc=(?P<rc>-?\d+)"
)
RE_MOVIE_WRITER_CB = re.compile(
    r"G4_MEDIA_REC_EVT:\s*CallbackPointForMovieWriter\(p0=(?P<p0>0x[0-9a-fA-F]+),\s*"
    r"evt=(?P<evt>0x[0-9a-fA-F]+),\s*p2=(?P<p2>-?\d+),\s*p4=(?P<p4>\d+)\)"
)
RE_FSYS_COMBINE_PF = re.compile(
    r"G4_MEDIA_CFYS:\s*Fsys_Combine\('(?P<dst>[^']*)',\s*'(?P<src>[^']*)'\)\s*->\s*"
    r"pf_rc=(?P<pf_rc>-?\d+)\s+errnum=(?P<errnum>-?\d+)"
)
RE_FSYS_COMBINE_COMPAT = re.compile(
    r"G4_MEDIA_CFYS:\s*Fsys_Combine\('(?P<dst>[^']*)',\s*'(?P<src>[^']*)'\)\s*->\s*0\s+\(compat\)"
)
RE_FSYS_COMBINE_STAGE_FAIL = re.compile(
    r"G4_MEDIA_CFYS:\s*Fsys_Combine\('(?P<dst>[^']*)',\s*'(?P<src>[^']*)'\)\s+"
    r"(?P<stage>get_drive_info_from_path|get_device_mutex_id)\s+failed\s+rc=(?P<rc>0x[0-9a-fA-F]+|-?\d+)"
)
RE_NOTIFY_REC_ERR = re.compile(
    r"G4_MEDIA_REC_ERR:\s*mpr::NotifyMovieRecError\(id=(?P<id>0x[0-9a-fA-F]+),\s*err=(?P<err>0x[0-9a-fA-F]+)\)"
)
RE_XAVCS_BLOG = re.compile(
    r"G4_MEDIA_XAVCS_BLOG:\s*sub=(?P<sub>0x[0-9a-fA-F]+)\s+sz=(?P<sz>\d+)\s+w=\[(?P<w>[^\]]+)\]"
)

# Backup KV patterns (supports G4_BACKUP sync/deb, legacy flush=0/1, and early BK_READ/BK_WRITE probes)
RE_BACKUP_LOAD = re.compile(
    r"G4_BACKUP:\s*已从\s+'(?P<path>[^']+)'\s+加载\s+(?P<count>\d+)\s+条持久化设置"
)
RE_BACKUP_MOUNT = re.compile(
    r"G4_BACKUP:\s*五代\s+0x02cf(?:/0x02f9)?\s+KV\s+持久化覆写层挂载完成\s*"
    r"\([^)]*store='(?P<path>[^']+)'\s+loaded=(?P<count>\d+)(?:\s+boot_present=(?P<boot_present>[01]))?[^)]*\)"
)
RE_BACKUP_FLUSH = re.compile(
    r"G4_BACKUP:\s*已原子落盘\s+(?P<count>\d+)\s+条设置\s*->\s*'(?P<path>[^']+)'\s*\((?P<bytes>\d+)\s*B\)"
)
RE_BACKUP_READ = re.compile(
    r"G4_BACKUP:\s*(?P<mpr>mpr_02f9\s+)?(?P<fn>[A-Za-z0-9_]+)\s+#(?P<seq>\d+)\s+"
    r"id=(?P<id>0x[0-9a-fA-F]+)\s+sz=(?P<sz>\d+)\s+hit=(?P<hit>-?\d+)"
)
RE_BACKUP_NREAD_MULTI = re.compile(
    r"G4_BACKUP:\s*nread_multi\s+#(?P<seq>\d+)\s+n=(?P<n>\d+)\s+hits=(?P<hits>\d+)"
    r"(?:\s+vhits=(?P<vhits>\d+))?\s+schema=(?P<schema>\d+)\s*->\s*rc=(?P<rc>-?\d+)"
)
RE_BACKUP_WRITE = re.compile(
    r"G4_BACKUP:\s*(?P<fn>write(?:_vsize|_setting_attr)?)\s+#(?P<seq>\d+)"
    r"(?:\s+attr=(?P<attr>\d+))?\s+subsys=(?P<subsys>0x[0-9a-fA-F]+)\s+"
    r"id=(?P<id>0x[0-9a-fA-F]+)\s+sz=(?P<sz>\d+).*?->\s*rc=(?P<rc>-?\d+)"
    r"(?:(?:\s+sync=(?P<sync>\d+)\s+deb=(?P<deb>\d+))|(?:\s+flush=(?P<flush>\d+)))?"
)
RE_BACKUP_OVERLAY = re.compile(
    r"G4_BACKUP:\s*applied\s+(?P<applied>\d+)/(?P<total>\d+)\s+persisted save keys over factory defaults"
    r"(?:\s+\(skipped_oob=(?P<skipped>\d+)\))?"
)
RE_BACKUP_WARN = re.compile(r"G4_BACKUP_WARN:\s*(?P<msg>.+)")
RE_LEGACY_BK_READ = re.compile(
    r"(?<![A-Z0-9_])BK_READ\s+#(?P<seq>\d+):\s*id=(?P<id>0x[0-9a-fA-F]+)\s+rc=(?P<rc>-?\d+)"
)
RE_LEGACY_BK_WRITE = re.compile(
    r"(?<![A-Z0-9_])BK_WRITE\s+#(?P<seq>\d+):\s*id=(?P<id>0x[0-9a-fA-F]+)\s*->\s*rc=(?P<rc>-?\d+)"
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

# 9. OOBE wizard & virtual default patterns
RE_BOOT_OOBE = re.compile(r"(?P<tag>BOOT_OOBE(?:_DIAG)?):\s*(?P<msg>.+)")
RE_G5_OOBE_SCR0039 = re.compile(r"G5_OOBE_SCR0039\b[:\s]*(?P<msg>.*)")
RE_OOBE_DT_STATUS = re.compile(r"dt_status(?:@0x[0-9a-fA-F]+)?=(?P<dt_status>\d+)")
RE_OOBE_SCR = re.compile(r"(?:scr=|放行向导屏\s+|rep_boot\()(?P<scr>0x[0-9a-fA-F]+)")
RE_BACKUP_VIRTUAL_DEFAULT = re.compile(
    r"G4_BACKUP:\s*默认覆写\s+BKID\s+(?P<bkid>0x[0-9a-fA-F]+)\s+"
    r"\((?P<vname>[A-Za-z0-9_]+)\)\s*->\s*(?P<val>0x[0-9a-fA-F]+|\d+)"
)
RE_OOBE_DT_NOT_SET = re.compile(r"\boobe_date_time_not_set\b")
RE_NTSC_PAL_MENTION = re.compile(r"\bntsc_pal_selector_dst\b")

# 10. Gen5 Creative Look PP & BIONZ X LIRO patterns
RE_LOOK_PP = re.compile(
    r"G5_CAM_TX_LOOK_PP\s+#(?P<seq>\d+):\s*reason=(?P<reason>\S+)\s+"
    r"look=(?P<look>0x[0-9a-fA-F]+)\s+active=(?P<active>\d+)"
    r"(?:\s+cm=(?P<cm>\d+))?(?:\s+gamma=(?P<gamma>\d+))?"
    r"\s+sat=(?P<sat>-?\d+)\s+bl=(?P<bl>-?\d+)\s+detail=(?P<detail>-?\d+)\s+rc=(?P<rc>-?\d+)"
)
RE_G4LIRO_LINE = re.compile(r"G4LIRO:\s*(?P<msg>.+)")
RE_G4LIRO_INSTALLED = re.compile(r"^(?:installed|reattached)\b")
RE_G4LIRO_APPLY = re.compile(
    r"^apply\s+#(?P<seq>\d+)\s+reason=(?P<reason>\S+)\s+look=(?P<look>\S+)\s+"
    r"bank=(?P<bank>\d+)\s+gen=(?P<gen>\d+)\s+ch=(?P<ch>0x[0-9a-fA-F]+)\s+"
    r"flg=(?P<flg>0x[0-9a-fA-F]+)"
)
RE_G4LIRO_BYPASS = re.compile(
    r"^mode=BYPASS\s+#(?P<seq>\d+)\s+reason=(?P<reason>\S+)\s+look=(?P<look>\S+)\s+pp=(?P<pp>-?\d+)"
)
RE_G4LIRO_SD_OVR = re.compile(r"覆写\s+(?P<cnt>\d+)\s+档")
RE_G4ISP_SET_CM_HOOK = re.compile(r"G4ISP:\s*成功挂钩\s*set_color_mode_i\b")
RE_G4_MENU_FL23_READY = re.compile(
    r"G4_MENU:\s*FL2/FL3\s*创意外观扩展已挂载\s*\(got=(?P<got>\d+)\s+bounds=(?P<bounds>\d+)\s+wid=(?P<wid>\d+)\s+boxes=(?P<boxes>\d+)\)"
)

# 11. Cokee menu & SD gate patterns
RE_SDGATE = re.compile(r"ASTRA_SDGATE:\s*(?P<msg>.+)")
RE_G4_MENU_UNLOCK_SHUTTER = re.compile(
    r"G4_MENU:\s*解锁\s*Cokee/快门菜单项可见性\s*"
    r"\(silent=(?P<silent>\d+)\s+shutter:(?P<shutter_from>\d+)->(?P<shutter_to>\d+)\s+"
    r"efcs:(?P<efcs_from>\d+)->(?P<efcs_to>\d+)"
    r"(?:\s+rwl:(?P<rwl_from>\d+)->(?P<rwl_to>\d+)\s+af:(?P<af_from>\d+)->(?P<af_to>\d+))?\)"
)
RE_G4_MENU_VIS_WAIT = re.compile(r"G4_MENU_VIS_WAIT:\s*(?P<msg>.+)")
RE_G4_MENU_HOOK_READY = re.compile(r"G4_MENU:\s*Cokee\s*自定义菜单标题钩子挂载完成")
RE_G4_MENU_TITLE_OVERRIDE = re.compile(r"G4_MENU:\s*MyMenu\s*第\s*1\s*页标题覆写\s*->\s*'(?P<title>[^']*)'")
RE_G4_MENU_CUSTOM_READY = re.compile(
    r"G4_MENU:\s*Cokee\s*阶段3\s*自定义克隆菜单项就绪\s*\(cloned=(?P<cloned>\d+)/2\b"
)
RE_G4_MENU_COKEE_WR = re.compile(
    r"G4_MENU_COKEE_WR:\s*item=(?P<item>0x[0-9a-fA-F]+)\s+\((?P<name>[^)]+)\)\s+"
    r"opt=(?P<opt>0x[0-9a-fA-F]+)\s*->\s*enabled=(?P<enabled>\d+)"
)
RE_G4_MENU_WARN = re.compile(r"G4_MENU_WARN:\s*(?P<msg>.+)")
RE_MENU_EFCS_WR = re.compile(
    r"G5_MENU_EFCS_WR:\s*bkid=(?P<bkid>0x[0-9a-fA-F]+)\s+val=(?P<val>\d+)\s*->\s*0x4099=(?P<target>\d+)"
)
RE_MENU_SHUTTER_TYPE_WR = re.compile(
    r"G5_MENU_SHUTTER_TYPE_WR:\s*bkid=(?P<bkid>0x[0-9a-fA-F]+)\s+val=(?P<val>\d+)\s*->\s*0x4105=(?P<target>\d+)"
)
RE_MENU_RWL_WR = re.compile(
    r"G5_MENU_RWL_WR:\s*bkid=(?P<bkid>0x[0-9a-fA-F]+)\s+val=(?P<val>\d+)"
)
RE_MENU_AF_WR = re.compile(
    r"G5_MENU_AF_WR:\s*bkid=(?P<bkid>0x[0-9a-fA-F]+)\s+val=(?P<val>\d+)\s*->\s*0x4116=(?P<target>\d+)"
)

# 12. Creators' App / GOConnectionManager net bridge patterns
G4NET_FALLBACK_MAC = "02:00:00:00:00:00"
RE_G4_NET_READY = re.compile(
    r"G4_NET:\s*Creators'\s*App\s*/\s*GOConnectionManager\s+MAC\+BSSID\s+桥接就绪"
    r"(?:\s*\(app=(?P<app>\S+)\s+ifname_fn=(?P<ifname_fn>[^)]+)\))?"
)
RE_G4_NET_GET_MAC = re.compile(
    r"G4_NET:\s*GOConnectionManager::GetMacAddress\s*->\s*'(?P<mac>[^']*)'"
    r"(?:\s*\(len=(?P<len>\d+)\s+#(?P<seq>\d+)\))?"
)
RE_G4_NET_GET_BSSID = re.compile(
    r"G4_NET:\s*GOConnectionManager::GetBSSID\s*->\s*'(?P<mac>[^']*)'"
    r"(?:\s*\(#(?P<seq>\d+)\))?"
)
RE_G4_NET_WARN = re.compile(r"G4_NET_WARN:\s*(?P<msg>.+)")
RE_G4USB_PTP_SPOOF_MOUNT = re.compile(
    r"G4USB_PTP_SPOOF:\s*已(?:挂载|挂钩)\s*(?P<lib>lib\S+\.so)\b"
)
RE_G4USB_PTP_SPOOF_HIT = re.compile(
    r"G4USB_PTP_SPOOF:\s*(?P<api>[^'\s]+).*?->\s*'(?P<dst>[^']+)'"
)
RE_G4BLE_ADV_SPOOF_MOUNT = re.compile(
    r"G4BLE_ADV_SPOOF:\s*已(?:挂载|挂钩)\s*(?P<lib>lib\S+\.so)\b"
)
RE_G4BLE_ADV_SPOOF_HIT = re.compile(
    r"G4BLE_ADV_SPOOF:\s*pvtCoreDmSetConfigAdvData\b.*?model=(?P<orig>[0-9a-fA-F]{4})->U0"
)

# Real-device AVBBC 0x210 (video encoder) & 0x220 (video decoder) command maps
AVBBC_0X210_CMD_NAMES: dict[int, str] = {
    0: "EncOpen",
    1: "EncStart",
    2: "EncPause",
    3: "EncStop",
    4: "EncClose",
}

AVBBC_0X220_CMD_NAMES: dict[int, str] = {
    0: "DecOpen",
    1: "DecStart",
    2: "DecPause",
    3: "DecResume",
    4: "DecClose",
    5: "DecStop",
}

# Rapid PbStart -> PbPause stop-frame window (ms); longer playbacks before PbPause are normal user pauses
PB_FREEZE_PAUSE_WINDOW_MS = 2000.0

XAVCS_BLOG_KNOWN_WARNING_SUBS: dict[int, str] = {
    0xEB04: "xavcs_warn_0xeb04",
    0xEB0A: "xavcs_warn_0xeb0a",
    0xEB10: "xavcs_warn_0xeb10",
    0xEB14: "xavcs_warn_0xeb14",
}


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


def _norm_hex(val: str) -> str:
    return f"0x{int(val, 16):x}"


def _is_avbbc_rx_ok(rc_val: int) -> bool:
    """Sony mpr::Codec::SendMsgToAvbbc returns 1 (BOOL TRUE) on real hardware and 0 in synthetic stubs."""
    return rc_val in (0, 1)


def _classify_avbbc_cb_target(mid_int: int, cid_int: int) -> int | None:
    """Map queue 0x00c70047 callback (mid, cid) to 0x210 (encoder) or 0x220 (decoder).

    On real Gen4 hardware, InfraAvbbc replies on 0x00c70047 carry mid=0x4e0 and partition
    events by cid: 0x0..0xb and 0x48 belong to 0x210 (movie encoder), while 0xc..0x3f
    belong to 0x220 (movie decoder). Direct mid=0x210 / mid=0x220 synthetic logs are also supported.
    """
    if mid_int == 0x210:
        return 0x210
    if mid_int == 0x220:
        return 0x220
    if mid_int == 0x4E0:
        if (0x0 <= cid_int <= 0xB) or cid_int == 0x48:
            return 0x210
        if 0xC <= cid_int <= 0x3F:
            return 0x220
    return None


def _xavcs_blog_meta(sub_int: int) -> tuple[str, str]:
    """Return (level, label) for an XAVCS_BLOG sub-code."""
    if sub_int in XAVCS_BLOG_KNOWN_WARNING_SUBS:
        return "warning", XAVCS_BLOG_KNOWN_WARNING_SUBS[sub_int]
    if 0xEB00 <= sub_int <= 0xECFF:
        return "warning", f"xavcs_warn_0x{sub_int:04x}"
    if sub_int == 0xEE0E:
        return "info", "xavcs_info_0xee0e"
    return "info", f"xavcs_sub_0x{sub_int:04x}"


def _avg_min_interval_ms(epoch_timestamps: list[tuple[int, float]]) -> tuple[float | None, float | None]:
    """Compute (average, minimum) delta in ms across consecutive events within the same boot epoch."""
    if len(epoch_timestamps) < 2:
        return None, None
    deltas = [
        (epoch_timestamps[i][1] - epoch_timestamps[i - 1][1]) * 1000.0
        for i in range(1, len(epoch_timestamps))
        if epoch_timestamps[i][0] == epoch_timestamps[i - 1][0]
        and epoch_timestamps[i][1] >= epoch_timestamps[i - 1][1]
    ]
    if not deltas:
        return None, None
    return round(sum(deltas) / len(deltas), 1), round(min(deltas), 1)


def _new_subsys_stats() -> dict[str, int]:
    return {
        "reads": 0,
        "read_hits": 0,
        "read_misses": 0,
        "writes": 0,
        "write_ok": 0,
        "write_errors": 0,
    }


def _finalize_subsys_stats(raw: dict[str, int]) -> dict[str, Any]:
    reads = raw["reads"]
    writes = raw["writes"]
    rw_total = reads + writes
    rw_hits = raw["read_hits"] + raw["write_ok"]
    write_rate = round(raw["write_ok"] / writes, 4) if writes > 0 else None
    return {
        "reads": reads,
        "read_hits": raw["read_hits"],
        "read_misses": raw["read_misses"],
        "read_hit_rate": round(raw["read_hits"] / reads, 4) if reads > 0 else None,
        "writes": writes,
        "write_ok": raw["write_ok"],
        "write_errors": raw["write_errors"],
        "write_hit_rate": write_rate,
        "write_success_rate": write_rate,
        "rw_total": rw_total,
        "rw_hits": rw_hits,
        "rw_hit_rate": round(rw_hits / rw_total, 4) if rw_total > 0 else None,
    }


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
    boot_epoch = 0
    prev_run_id: str | None = None
    prev_ts: float | None = None
    epoch_bounds: dict[int, list[float]] = {}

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
    avbbc_cb_count = 0
    avbbc_cb_unforwarded_count = 0
    avbbc_nonzero_rc: list[dict[str, Any]] = []

    # 4. Touch state
    detected_touch_max: tuple[int, int] | None = None
    touch_samples: list[dict[str, Any]] = []
    tp_recv_count = 0
    tp_hb_max_vt4 = 0

    # 5. Crash state
    crashes: list[dict[str, Any]] = []

    # 6. Movie recording pipeline state
    rec_prepare_count = 0
    rec_start_count = 0
    rec_stop_count = 0
    rec_nonzero_rc: list[dict[str, Any]] = []
    rec_sessions: list[dict[str, Any]] = []
    active_rec_session: dict[str, Any] | None = None

    avbbc_210_tx_by_cmd: Counter[str] = Counter()
    avbbc_210_rx_by_cmd: Counter[str] = Counter()
    avbbc_210_cb_by_cmd: Counter[str] = Counter()
    avbbc_210_open_by_cmd: dict[str, deque[dict[str, Any]]] = defaultdict(deque)
    avbbc_210_nonzero_rc: list[dict[str, Any]] = []

    ai_adapt_count = 0
    ai_adapt_total_copied = 0
    ai_adapt_streams: set[int] = set()
    ai_adapt_samples: list[dict[str, Any]] = []

    dmac_logged_count = 0
    dmac_max_seq = 0
    dmac_ok_count = 0
    dmac_errors: list[dict[str, Any]] = []

    movie_writer_cb_by_evt: Counter[str] = Counter()
    movie_writer_cb_events: list[dict[str, Any]] = []

    fsys_combine_ok = 0
    fsys_combine_fail = 0
    fsys_combine_compat = 0
    fsys_combine_events: list[dict[str, Any]] = []

    notify_rec_errors: list[dict[str, Any]] = []

    xavcs_blog_by_sub: Counter[str] = Counter()
    xavcs_blog_warning_subs: set[str] = set()
    xavcs_blog_warning_count = 0
    xavcs_blog_events: list[dict[str, Any]] = []

    # 7. Movie playback pipeline state
    set_pb_param_count = 0
    set_pb_param_nonzero_rc: list[dict[str, Any]] = []
    pending_set_pb_param = False
    pb_start_count = 0
    pb_pause_count = 0
    pb_pause_release_count = 0
    pb_stop_count = 0
    pb_nonzero_rc: list[dict[str, Any]] = []
    pb_sessions: list[dict[str, Any]] = []
    active_pb_session: dict[str, Any] | None = None
    in_pb_pause_call = False
    pb_pause_saw_avbbc_tx = False

    avbbc_220_tx_by_cmd: Counter[str] = Counter()
    avbbc_220_rx_by_cmd: Counter[str] = Counter()
    avbbc_220_cb_by_cmd: Counter[str] = Counter()
    avbbc_220_cb_unforwarded = 0
    avbbc_220_open_by_cmd: dict[str, deque[dict[str, Any]]] = defaultdict(deque)
    avbbc_220_nonzero_rc: list[dict[str, Any]] = []

    # 8. Backup KV health state
    kv_store_path: str | None = None
    kv_loaded_entries: int | None = None
    kv_flush_count = 0
    kv_flush_timestamps: list[tuple[int, float]] = []
    kv_last_flush_entries: int | None = None
    kv_last_flush_bytes: int | None = None
    kv_write_timestamps: list[tuple[int, float]] = []
    kv_subsys_stats: dict[str, dict[str, int]] = {
        "0x02cf": _new_subsys_stats(),
        "0x02f9": _new_subsys_stats(),
    }
    kv_other_subsys_stats: dict[str, dict[str, int]] = defaultdict(_new_subsys_stats)
    kv_nread_multi_calls = 0
    kv_nread_multi_total_keys = 0
    kv_nread_multi_total_hits = 0
    kv_nread_multi_total_vhits = 0
    kv_overlay_info: dict[str, int] | None = None
    kv_warnings: list[dict[str, Any]] = []

    # 9. OOBE wizard state
    oobe_boot_count = 0
    oobe_mode_entered = False
    oobe_pcm_allowed_screens: list[str] = []
    oobe_scr0039_count = 0
    oobe_scr0039_dt_statuses: list[int] = []
    oobe_last_dt_status: int | None = None
    oobe_dt_not_set_count = 0
    oobe_events: list[dict[str, Any]] = []

    # 10. Gen5 Creative Look PP & LIRO state
    look_pp_inject_count = 0
    look_pp_max_seq = 0
    look_pp_ok_count = 0
    look_pp_fail_count = 0
    look_pp_failures: list[dict[str, Any]] = []
    look_pp_last: dict[str, Any] | None = None
    liro_installed = False
    liro_apply_count = 0
    liro_bypass_count = 0
    liro_sd_override_count = 0
    liro_fallback_reason: str | None = None
    liro_last_look: str | None = None
    liro_last_mode: str | None = None
    liro_last_gen: int | None = None
    fl23_set_cm_hooked = False
    fl23_menu_ui_ready = False
    fl23_menu_ui_detail: dict[str, int] | None = None

    # 11. Cokee menu & SD gate state
    sdgate_events: list[dict[str, Any]] = []
    sdgate_safe_mode = False
    g4_menu_hook_ready = False
    g4_menu_custom_cloned_count = 0
    g4_menu_title_overrides: list[str] = []
    g4_menu_shutter_unlocks: list[dict[str, Any]] = []
    g4_menu_warnings: list[dict[str, Any]] = []
    vis_wait_count = 0
    vis_wait_last: str | None = None
    efcs_writes: list[dict[str, Any]] = []
    shutter_type_writes: list[dict[str, Any]] = []
    rwl_writes: list[dict[str, Any]] = []
    af_writes: list[dict[str, Any]] = []
    cokee_custom_writes: list[dict[str, Any]] = []

    # 12. Creators' App net bridge state
    net_bridge_ready = False
    net_ifname_fn: str | None = None
    net_get_mac_count = 0
    net_get_mac_resolved_count = 0
    net_get_mac_fallback_count = 0
    net_get_mac_last: str | None = None
    net_get_bssid_count = 0
    net_get_bssid_resolved_count = 0
    net_get_bssid_fallback_count = 0
    net_get_bssid_last: str | None = None
    net_resolved_macs: list[str] = []
    net_resolved_macs_set: set[str] = set()
    net_warnings: list[dict[str, Any]] = []
    net_events: list[dict[str, Any]] = []
    ptp_spoof_hooks: list[str] = []
    ptp_spoof_hooks_set: set[str] = set()
    ptp_spoof_hits = 0
    ble_spoof_hooks: list[str] = []
    ble_spoof_hooks_set: set[str] = set()
    ble_spoof_hits = 0

    # 13. NTSC/PAL selector state
    ntsc_pal_count = 0
    ntsc_pal_last_bkid: str | None = None
    ntsc_pal_last_val: str | None = None
    ntsc_pal_events: list[dict[str, Any]] = []

    def _start_rec_session(line_no: int, cur_ts: float | None) -> dict[str, Any]:
        nonlocal active_rec_session
        if active_rec_session is not None and active_rec_session["status"] == "in_progress":
            active_rec_session["status"] = "incomplete"
        sess = {
            "index": len(rec_sessions) + 1,
            "start_line": line_no,
            "start_ts": cur_ts,
            "start_rc": None,
            "stop_line": None,
            "stop_ts": None,
            "stop_rc": None,
            "rec_stop_called": False,
            "duration_ms": None,
            "avbbc_0x210_cmds": [],
            "writer_cb_count": 0,
            "fsys_combine_ok": 0,
            "fsys_combine_fail": 0,
            "notify_rec_errors": 0,
            "xavcs_blog_warnings": 0,
            "status": "in_progress",
        }
        rec_sessions.append(sess)
        active_rec_session = sess
        return sess

    def _start_pb_session(line_no: int, cur_ts: float | None) -> dict[str, Any]:
        nonlocal active_pb_session, pending_set_pb_param, in_pb_pause_call, pb_pause_saw_avbbc_tx
        in_pb_pause_call = False
        pb_pause_saw_avbbc_tx = False
        sess = {
            "index": len(pb_sessions) + 1,
            "start_line": line_no,
            "start_ts": cur_ts,
            "start_rc": None,
            "stop_line": None,
            "stop_ts": None,
            "stop_rc": None,
            "duration_ms": None,
            "set_pb_param_seen": pending_set_pb_param,
            "pause_count": 0,
            "pause_release_count": 0,
            "pause_without_avbbc": False,
            "ops": ["PbStart"],
            "immediate_pause_after_start": False,
            "freeze_frame": False,
            "pbstart_to_pbpause_ms": None,
            "pbstart_to_pbpause_line": None,
            "avbbc_0x220_tx_cmds": [],
            "avbbc_0x220_rx_cmds": [],
            "avbbc_0x220_cb_cmds": [],
            "avbbc_0x220_cb_unforwarded": 0,
            "avbbc_0x220_nonzero_rc": 0,
            "status": "in_progress",
        }
        pending_set_pb_param = False
        pb_sessions.append(sess)
        active_pb_session = sess
        return sess

    def _on_reboot_boundary() -> None:
        nonlocal active_rec_session, active_pb_session, pending_set_pb_param, in_pb_pause_call
        if active_rec_session is not None:
            if active_rec_session["status"] == "in_progress":
                active_rec_session["status"] = "incomplete"
            active_rec_session = None
        if active_pb_session is not None:
            if active_pb_session["status"] == "in_progress":
                active_pb_session["status"] = "incomplete"
            active_pb_session = None
        pending_set_pb_param = False
        in_pb_pause_call = False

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
            body = m_pre.group("body")
            is_new_boot = (
                (prev_ts is not None and RE_BOOT_BANNER.search(body) is not None)
                or (prev_run_id is not None and run_id != prev_run_id)
                or (prev_ts is not None and ts < prev_ts - 1.0)
            )
            if is_new_boot:
                boot_epoch += 1
                _on_reboot_boundary()
            prev_run_id = run_id
            prev_ts = ts
            if boot_epoch not in epoch_bounds:
                epoch_bounds[boot_epoch] = [ts, ts]
            else:
                if ts < epoch_bounds[boot_epoch][0]:
                    epoch_bounds[boot_epoch][0] = ts
                if ts > epoch_bounds[boot_epoch][1]:
                    epoch_bounds[boot_epoch][1] = ts
            if first_ts is None:
                first_ts = ts
            last_ts = ts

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

        # --- 3. MPR / AVBBC ENTER/EXIT (+ Movie Recording & Playback session tracking) ---
        m = RE_MEDIA_ENTER_EXIT.search(body)
        if m:
            tag, fn, direction, rest = m.group("tag"), m.group("fn"), m.group("dir"), m.group("rest")
            key = (tag, fn)
            if direction == "ENTER":
                media_open[key].append({"tag": tag, "fn": fn, "line": lineno, "ts": ts, "raw": body[:160]})
            else:
                if media_open[key]:
                    media_open[key].popleft()
                    media_completed_count += 1

            m_rc = RE_EXIT_RC.search(rest) if direction == "EXIT" else None
            rc_val = int(m_rc.group("rc")) if m_rc else None

            if tag == "G4_MEDIA_MPR" and fn in ("EnterRec", "ExitRec") and direction == "ENTER":
                if active_rec_session is not None and active_rec_session["status"] != "in_progress":
                    active_rec_session = None

            # Recording MPR lifecycle
            elif tag == "G4_MEDIA_MOV":
                if fn == "mpr::PrepareRecStart":
                    if direction == "ENTER":
                        rec_prepare_count += 1
                        if active_rec_session is not None and active_rec_session["status"] != "in_progress":
                            active_rec_session = None
                    elif rc_val is not None and rc_val != 0:
                        rec_nonzero_rc.append({"fn": fn, "rc": rc_val, "line": lineno, "ts": ts})
                elif fn == "mpr::RecStart":
                    if direction == "ENTER":
                        rec_start_count += 1
                        _start_rec_session(lineno, ts)
                    elif direction == "EXIT":
                        if active_rec_session is not None:
                            active_rec_session["start_rc"] = rc_val
                        if rc_val is not None and rc_val != 0:
                            rec_nonzero_rc.append({"fn": fn, "rc": rc_val, "line": lineno, "ts": ts})
                            if active_rec_session is not None:
                                active_rec_session["status"] = "error"
                elif fn == "mpr::RecStop":
                    if direction == "ENTER":
                        rec_stop_count += 1
                        if active_rec_session is not None:
                            active_rec_session["rec_stop_called"] = True
                            active_rec_session["stop_line"] = lineno
                            active_rec_session["stop_ts"] = ts
                            if ts is not None and active_rec_session["start_ts"] is not None:
                                active_rec_session["duration_ms"] = round((ts - active_rec_session["start_ts"]) * 1000.0, 1)
                    elif direction == "EXIT":
                        if active_rec_session is not None:
                            active_rec_session["stop_rc"] = rc_val
                            if not active_rec_session["rec_stop_called"] or active_rec_session["stop_line"] is None:
                                active_rec_session["stop_line"] = lineno
                                active_rec_session["stop_ts"] = ts
                                if ts is not None and active_rec_session["start_ts"] is not None:
                                    active_rec_session["duration_ms"] = round((ts - active_rec_session["start_ts"]) * 1000.0, 1)
                            if (
                                (rc_val is not None and rc_val != 0)
                                or active_rec_session["notify_rec_errors"] > 0
                                or active_rec_session["fsys_combine_fail"] > 0
                                or active_rec_session["status"] == "error"
                            ):
                                active_rec_session["status"] = "error"
                            else:
                                active_rec_session["status"] = "completed"
                        if rc_val is not None and rc_val != 0:
                            rec_nonzero_rc.append({"fn": fn, "rc": rc_val, "line": lineno, "ts": ts})

            # Playback MPR lifecycle
            elif tag == "G4_MEDIA_PB":
                if active_rec_session is not None and active_rec_session["status"] != "in_progress":
                    active_rec_session = None
                if fn == "SetPlaybackParam" and direction == "ENTER":
                    set_pb_param_count += 1
                    pending_set_pb_param = True
                    if active_pb_session is not None and active_pb_session["status"] != "in_progress":
                        active_pb_session = None
                elif fn == "mpr::PbStart":
                    if direction == "ENTER":
                        pb_start_count += 1
                        if active_pb_session is not None and active_pb_session["status"] == "in_progress":
                            active_pb_session["status"] = "incomplete"
                        _start_pb_session(lineno, ts)
                    elif direction == "EXIT":
                        if active_pb_session is not None:
                            active_pb_session["start_rc"] = rc_val
                        if rc_val is not None and rc_val != 0:
                            pb_nonzero_rc.append({"fn": fn, "rc": rc_val, "line": lineno, "ts": ts})
                            if active_pb_session is not None:
                                active_pb_session["status"] = "error"
                elif fn == "mpr::PbPause":
                    if direction == "ENTER":
                        pb_pause_count += 1
                        in_pb_pause_call = True
                        pb_pause_saw_avbbc_tx = False
                        if active_pb_session is not None:
                            if active_pb_session["ops"] and active_pb_session["ops"][-1] == "PbStart":
                                delta_ms: float | None = None
                                if ts is not None and active_pb_session["start_ts"] is not None:
                                    delta_ms = round((ts - active_pb_session["start_ts"]) * 1000.0, 1)
                                if delta_ms is None or delta_ms <= PB_FREEZE_PAUSE_WINDOW_MS:
                                    active_pb_session["immediate_pause_after_start"] = True
                                    active_pb_session["pbstart_to_pbpause_line"] = lineno
                                    active_pb_session["pbstart_to_pbpause_ms"] = delta_ms
                            active_pb_session["pause_count"] += 1
                            active_pb_session["ops"].append("PbPause")
                    elif direction == "EXIT":
                        if in_pb_pause_call and active_pb_session is not None:
                            if len(active_pb_session["avbbc_0x220_tx_cmds"]) > 0 and not pb_pause_saw_avbbc_tx:
                                active_pb_session["pause_without_avbbc"] = True
                        in_pb_pause_call = False
                        if rc_val is not None and rc_val != 0:
                            pb_nonzero_rc.append({"fn": fn, "rc": rc_val, "line": lineno, "ts": ts})
                elif fn == "mpr::PbPauseRelease":
                    if direction == "ENTER":
                        pb_pause_release_count += 1
                        if active_pb_session is not None:
                            active_pb_session["pause_release_count"] += 1
                            active_pb_session["ops"].append("PbPauseRelease")
                    elif direction == "EXIT" and rc_val is not None and rc_val != 0:
                        pb_nonzero_rc.append({"fn": fn, "rc": rc_val, "line": lineno, "ts": ts})
                elif fn == "mpr::PbStop":
                    if direction == "ENTER":
                        pb_stop_count += 1
                        if active_pb_session is not None:
                            active_pb_session["stop_line"] = lineno
                            active_pb_session["stop_ts"] = ts
                            active_pb_session["ops"].append("PbStop")
                            if ts is not None and active_pb_session["start_ts"] is not None:
                                active_pb_session["duration_ms"] = round((ts - active_pb_session["start_ts"]) * 1000.0, 1)
                    elif direction == "EXIT":
                        if active_pb_session is not None:
                            active_pb_session["stop_rc"] = rc_val
                            if active_pb_session["stop_line"] is None:
                                active_pb_session["stop_line"] = lineno
                                active_pb_session["stop_ts"] = ts
                                if ts is not None and active_pb_session["start_ts"] is not None:
                                    active_pb_session["duration_ms"] = round((ts - active_pb_session["start_ts"]) * 1000.0, 1)
                            if rc_val is not None and rc_val != 0:
                                active_pb_session["status"] = "error"
                            elif active_pb_session["status"] == "in_progress":
                                active_pb_session["status"] = "completed"
                        if rc_val is not None and rc_val != 0:
                            pb_nonzero_rc.append({"fn": fn, "rc": rc_val, "line": lineno, "ts": ts})
            continue

        m = RE_SET_PB_PARAM_RET.search(body)
        if m:
            if active_rec_session is not None and active_rec_session["status"] != "in_progress":
                active_rec_session = None
            key = ("G4_MEDIA_PB", "SetPlaybackParam")
            if media_open[key]:
                media_open[key].popleft()
                media_completed_count += 1
            else:
                set_pb_param_count += 1
                pending_set_pb_param = True
                if active_pb_session is not None and active_pb_session["status"] != "in_progress":
                    active_pb_session = None
            rc_val = int(m.group("rc"))
            if rc_val != 0:
                set_pb_param_nonzero_rc.append({"rc": rc_val, "line": lineno, "ts": ts})
                pb_nonzero_rc.append({"fn": "SetPlaybackParam", "rc": rc_val, "line": lineno, "ts": ts})
            continue

        m = RE_AVBBC_TX.search(body)
        if m:
            avbbc_tx_count += 1
            msg_norm = _norm_hex(m.group("msg"))
            cmd_norm = _norm_hex(m.group("cmd"))
            key = (msg_norm, cmd_norm)
            tx_rec = {"msg": msg_norm, "cmd": cmd_norm, "line": lineno, "ts": ts, "raw": body[:160]}
            avbbc_open[key].append(tx_rec)
            msg_int = int(msg_norm, 16)
            if msg_int == 0x210:
                avbbc_210_tx_by_cmd[cmd_norm] += 1
                avbbc_210_open_by_cmd[cmd_norm].append(tx_rec)
                if active_rec_session is not None:
                    active_rec_session["avbbc_0x210_cmds"].append(cmd_norm)
            elif msg_int == 0x220:
                avbbc_220_tx_by_cmd[cmd_norm] += 1
                avbbc_220_open_by_cmd[cmd_norm].append(tx_rec)
                if in_pb_pause_call:
                    pb_pause_saw_avbbc_tx = True
                if active_pb_session is not None:
                    active_pb_session["avbbc_0x220_tx_cmds"].append(cmd_norm)
            continue

        m = RE_AVBBC_RX.search(body)
        if m:
            avbbc_rx_count += 1
            msg_norm = _norm_hex(m.group("msg"))
            cmd_norm = _norm_hex(m.group("cmd"))
            key = (msg_norm, cmd_norm)
            rc_val = int(m.group("rc"))
            rep_str = m.group("rep")
            is_err_rc = not _is_avbbc_rx_ok(rc_val)
            if avbbc_open[key]:
                avbbc_open[key].popleft()
            if is_err_rc:
                avbbc_nonzero_rc.append({"msg": msg_norm, "cmd": cmd_norm, "rc": rc_val, "line": lineno, "ts": ts})
            msg_int = int(msg_norm, 16)
            if msg_int == 0x210:
                avbbc_210_rx_by_cmd[cmd_norm] += 1
                if avbbc_210_open_by_cmd[cmd_norm]:
                    avbbc_210_open_by_cmd[cmd_norm].popleft()
                if is_err_rc:
                    avbbc_210_nonzero_rc.append({
                        "cmd": cmd_norm,
                        "rc": rc_val,
                        "rep": rep_str,
                        "line": lineno,
                        "ts": ts,
                    })
                    if active_rec_session is not None:
                        active_rec_session["status"] = "error"
            elif msg_int == 0x220:
                avbbc_220_rx_by_cmd[cmd_norm] += 1
                if avbbc_220_open_by_cmd[cmd_norm]:
                    avbbc_220_open_by_cmd[cmd_norm].popleft()
                if active_pb_session is not None:
                    active_pb_session["avbbc_0x220_rx_cmds"].append(cmd_norm)
                    if is_err_rc:
                        active_pb_session["avbbc_0x220_nonzero_rc"] += 1
                if is_err_rc:
                    avbbc_220_nonzero_rc.append({
                        "cmd": cmd_norm,
                        "rc": rc_val,
                        "rep": rep_str,
                        "line": lineno,
                        "ts": ts,
                    })
            continue

        m = RE_AVBBC_CB.search(body)
        if m:
            avbbc_cb_count += 1
            mid_int = int(m.group("mid"), 16)
            cid_int = int(m.group("cid"), 16)
            cid_norm = f"0x{cid_int:x}"
            unforwarded = "尚未捕获" in m.group("desc")
            if unforwarded:
                avbbc_cb_unforwarded_count += 1
            target = _classify_avbbc_cb_target(mid_int, cid_int)
            if target == 0x210 and not unforwarded:
                avbbc_210_cb_by_cmd[cid_norm] += 1
            elif target == 0x220:
                if unforwarded:
                    avbbc_220_cb_unforwarded += 1
                    if active_pb_session is not None:
                        active_pb_session["avbbc_0x220_cb_unforwarded"] += 1
                else:
                    avbbc_220_cb_by_cmd[cid_norm] += 1
                    if active_pb_session is not None:
                        active_pb_session["avbbc_0x220_cb_cmds"].append(cid_norm)
            continue

        # --- 6. Movie Recording Pipeline ---
        m = RE_AI_ADAPT.search(body)
        if m:
            ai_adapt_count += 1
            stream_id = int(m.group("stream"))
            copied = int(m.group("copied"))
            ai_adapt_streams.add(stream_id)
            ai_adapt_total_copied += copied
            if len(ai_adapt_samples) < 20:
                ai_adapt_samples.append({
                    "line": lineno,
                    "ts": ts,
                    "stream": stream_id,
                    "wp": int(m.group("wp")),
                    "cnt": int(m.group("cnt")),
                    "copied": copied,
                    "ai1_pts": m.group("pts").lower() if m.group("pts") else None,
                    "ai1_len": m.group("len").lower() if m.group("len") else None,
                })
            continue

        m = RE_DMAC_TRANSFER.search(body)
        if m:
            dmac_logged_count += 1
            seq = int(m.group("seq"))
            rc_val = int(m.group("rc"))
            if seq > dmac_max_seq:
                dmac_max_seq = seq
            if rc_val == 0:
                dmac_ok_count += 1
            else:
                dmac_errors.append({
                    "seq": seq,
                    "self": m.group("self"),
                    "rc": rc_val,
                    "line": lineno,
                    "ts": ts,
                })
            continue

        m = RE_MOVIE_WRITER_CB.search(body)
        if m:
            evt_norm = _norm_hex(m.group("evt"))
            movie_writer_cb_by_evt[evt_norm] += 1
            movie_writer_cb_events.append({
                "p0": _norm_hex(m.group("p0")),
                "evt": evt_norm,
                "p2": int(m.group("p2")),
                "p4": int(m.group("p4")),
                "line": lineno,
                "ts": ts,
            })
            if active_rec_session is not None:
                active_rec_session["writer_cb_count"] += 1
            continue

        m = RE_FSYS_COMBINE_PF.search(body)
        if m:
            pf_rc = int(m.group("pf_rc"))
            errnum = int(m.group("errnum"))
            status = "ok" if pf_rc == 0 else "fail"
            if pf_rc == 0:
                fsys_combine_ok += 1
                if active_rec_session is not None:
                    active_rec_session["fsys_combine_ok"] += 1
            else:
                fsys_combine_fail += 1
                if active_rec_session is not None:
                    active_rec_session["fsys_combine_fail"] += 1
                    active_rec_session["status"] = "error"
            fsys_combine_events.append({
                "dst": m.group("dst"),
                "src": m.group("src"),
                "status": status,
                "pf_rc": pf_rc,
                "errnum": errnum,
                "failed_stage": None,
                "rc": None,
                "line": lineno,
                "ts": ts,
            })
            continue

        m = RE_FSYS_COMBINE_COMPAT.search(body)
        if m:
            fsys_combine_compat += 1
            fsys_combine_events.append({
                "dst": m.group("dst"),
                "src": m.group("src"),
                "status": "compat",
                "pf_rc": 0,
                "errnum": 0,
                "failed_stage": None,
                "rc": None,
                "line": lineno,
                "ts": ts,
            })
            continue

        m = RE_FSYS_COMBINE_STAGE_FAIL.search(body)
        if m:
            fsys_combine_fail += 1
            if active_rec_session is not None:
                active_rec_session["fsys_combine_fail"] += 1
                active_rec_session["status"] = "error"
            fsys_combine_events.append({
                "dst": m.group("dst"),
                "src": m.group("src"),
                "status": "fail",
                "pf_rc": None,
                "errnum": None,
                "failed_stage": m.group("stage"),
                "rc": m.group("rc").lower(),
                "line": lineno,
                "ts": ts,
            })
            continue

        m = RE_NOTIFY_REC_ERR.search(body)
        if m:
            notify_rec_errors.append({
                "id": _norm_hex(m.group("id")),
                "err": _norm_hex(m.group("err")),
                "line": lineno,
                "ts": ts,
            })
            if active_rec_session is not None:
                active_rec_session["notify_rec_errors"] += 1
                active_rec_session["status"] = "error"
                if not active_rec_session["rec_stop_called"] and active_rec_session["stop_line"] is None:
                    active_rec_session["stop_line"] = lineno
                    active_rec_session["stop_ts"] = ts
                    if ts is not None and active_rec_session["start_ts"] is not None:
                        active_rec_session["duration_ms"] = round((ts - active_rec_session["start_ts"]) * 1000.0, 1)
            continue

        m = RE_XAVCS_BLOG.search(body)
        if m:
            sub_int = int(m.group("sub"), 16)
            sub_hex = f"0x{sub_int:04x}"
            level, label = _xavcs_blog_meta(sub_int)
            xavcs_blog_by_sub[sub_hex] += 1
            if level == "warning":
                xavcs_blog_warning_count += 1
                xavcs_blog_warning_subs.add(sub_hex)
                if active_rec_session is not None:
                    active_rec_session["xavcs_blog_warnings"] += 1
            xavcs_blog_events.append({
                "sub": sub_hex,
                "level": level,
                "label": label,
                "sz": int(m.group("sz")),
                "words": [f"0x{w:x}" for w in _parse_hex_words(m.group("w"))],
                "line": lineno,
                "ts": ts,
            })
            continue

        # --- 8. Backup KV Health ---
        m = RE_BACKUP_LOAD.search(body)
        if m:
            kv_store_path = m.group("path")
            kv_loaded_entries = int(m.group("count"))
            continue

        m = RE_BACKUP_MOUNT.search(body)
        if m:
            kv_store_path = m.group("path")
            if kv_loaded_entries is None:
                kv_loaded_entries = int(m.group("count"))
            continue

        m = RE_BACKUP_FLUSH.search(body)
        if m:
            kv_flush_count += 1
            kv_last_flush_entries = int(m.group("count"))
            kv_last_flush_bytes = int(m.group("bytes"))
            if kv_store_path is None:
                kv_store_path = m.group("path")
            if ts is not None:
                kv_flush_timestamps.append((boot_epoch, ts))
            continue

        m = RE_BACKUP_READ.search(body)
        if m:
            bkid = int(m.group("id"), 16)
            subsys_key = f"0x{(bkid >> 16):04x}"
            hit = int(m.group("hit")) != 0
            bucket = kv_subsys_stats[subsys_key] if subsys_key in kv_subsys_stats else kv_other_subsys_stats[subsys_key]
            bucket["reads"] += 1
            if hit:
                bucket["read_hits"] += 1
            else:
                bucket["read_misses"] += 1
            continue

        m = RE_BACKUP_NREAD_MULTI.search(body)
        if m:
            kv_nread_multi_calls += 1
            kv_nread_multi_total_keys += int(m.group("n"))
            kv_nread_multi_total_hits += int(m.group("hits"))
            if m.group("vhits") is not None:
                kv_nread_multi_total_vhits += int(m.group("vhits"))
            continue

        m = RE_BACKUP_WRITE.search(body)
        if m:
            subsys_int = int(m.group("subsys"), 16)
            bkid = int(m.group("id"), 16)
            id_subsys = (bkid >> 16) & 0xFFFF
            eff_subsys = id_subsys if id_subsys != 0 else subsys_int
            subsys_key = f"0x{eff_subsys:04x}"
            rc_val = int(m.group("rc"))
            bucket = kv_subsys_stats[subsys_key] if subsys_key in kv_subsys_stats else kv_other_subsys_stats[subsys_key]
            bucket["writes"] += 1
            if rc_val == 0:
                bucket["write_ok"] += 1
            else:
                bucket["write_errors"] += 1
            if ts is not None:
                kv_write_timestamps.append((boot_epoch, ts))
            continue

        m = RE_BACKUP_OVERLAY.search(body)
        if m:
            kv_overlay_info = {
                "applied": int(m.group("applied")),
                "total": int(m.group("total")),
                "skipped_oob": int(m.group("skipped")) if m.group("skipped") is not None else 0,
            }
            continue

        m = RE_BACKUP_WARN.search(body)
        if m:
            kv_warnings.append({"line": lineno, "ts": ts, "message": m.group("msg").strip()})
            continue

        m = RE_LEGACY_BK_READ.search(body)
        if m:
            bkid = int(m.group("id"), 16)
            sub_val = ((bkid >> 16) & 0xFFFF) if ((bkid >> 16) != 0) else (bkid & 0xFFFF)
            subsys_key = f"0x{sub_val:04x}"
            hit = int(m.group("rc")) >= 0
            bucket = kv_subsys_stats[subsys_key] if subsys_key in kv_subsys_stats else kv_other_subsys_stats[subsys_key]
            bucket["reads"] += 1
            if hit:
                bucket["read_hits"] += 1
            else:
                bucket["read_misses"] += 1
            continue

        m = RE_LEGACY_BK_WRITE.search(body)
        if m:
            bkid = int(m.group("id"), 16)
            sub_val = ((bkid >> 16) & 0xFFFF) if ((bkid >> 16) != 0) else (bkid & 0xFFFF)
            subsys_key = f"0x{sub_val:04x}"
            ok = int(m.group("rc")) >= 0
            bucket = kv_subsys_stats[subsys_key] if subsys_key in kv_subsys_stats else kv_other_subsys_stats[subsys_key]
            bucket["writes"] += 1
            if ok:
                bucket["write_ok"] += 1
            else:
                bucket["write_errors"] += 1
            if ts is not None:
                kv_write_timestamps.append((boot_epoch, ts))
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

        # --- 9. OOBE Wizard & 13. NTSC/PAL Selector ---
        m = RE_BOOT_OOBE.search(body)
        if m:
            tag = m.group("tag")
            msg = m.group("msg").strip()
            oobe_boot_count += 1
            if tag == "BOOT_OOBE" and ("进入五代开机向导" in msg or "放行" in msg):
                oobe_mode_entered = True
            m_scr = RE_OOBE_SCR.search(msg)
            scr_val = m_scr.group("scr").lower() if m_scr else None
            if "pcm_open_screen" in msg and scr_val:
                oobe_pcm_allowed_screens.append(scr_val)
            m_dt = RE_OOBE_DT_STATUS.search(msg)
            dt_val = int(m_dt.group("dt_status")) if m_dt else None
            if dt_val is not None:
                oobe_scr0039_dt_statuses.append(dt_val)
                oobe_last_dt_status = dt_val
            if "scr0039" in msg.lower() or tag == "BOOT_OOBE_DIAG":
                oobe_scr0039_count += 1
            oobe_events.append({
                "line": lineno,
                "ts": ts,
                "kind": tag,
                "dt_status": dt_val,
                "scr": scr_val,
                "message": msg,
            })
            continue

        m = RE_G5_OOBE_SCR0039.search(body)
        if m:
            msg = m.group("msg").strip()
            oobe_scr0039_count += 1
            m_dt = RE_OOBE_DT_STATUS.search(msg)
            dt_val = int(m_dt.group("dt_status")) if m_dt else None
            if dt_val is not None:
                oobe_scr0039_dt_statuses.append(dt_val)
                oobe_last_dt_status = dt_val
            m_scr = RE_OOBE_SCR.search(msg)
            scr_val = m_scr.group("scr").lower() if m_scr else None
            oobe_events.append({
                "line": lineno,
                "ts": ts,
                "kind": "G5_OOBE_SCR0039",
                "dt_status": dt_val,
                "scr": scr_val,
                "message": msg,
            })
            continue

        m = RE_BACKUP_VIRTUAL_DEFAULT.search(body)
        if m:
            vname = m.group("vname")
            bkid = m.group("bkid").lower()
            val = m.group("val").lower()
            if vname == "oobe_date_time_not_set":
                oobe_dt_not_set_count += 1
                oobe_events.append({
                    "line": lineno,
                    "ts": ts,
                    "kind": "oobe_date_time_not_set",
                    "bkid": bkid,
                    "val": val,
                    "dt_status": None,
                    "scr": None,
                    "message": body.strip(),
                })
            elif vname == "ntsc_pal_selector_dst":
                ntsc_pal_count += 1
                ntsc_pal_last_bkid = bkid
                ntsc_pal_last_val = val
                ntsc_pal_events.append({
                    "line": lineno,
                    "ts": ts,
                    "bkid": bkid,
                    "val": val,
                    "message": body.strip(),
                })
            continue

        if RE_OOBE_DT_NOT_SET.search(body):
            oobe_dt_not_set_count += 1
            oobe_events.append({
                "line": lineno,
                "ts": ts,
                "kind": "oobe_date_time_not_set",
                "bkid": None,
                "val": None,
                "dt_status": None,
                "scr": None,
                "message": body.strip(),
            })
            continue

        if RE_NTSC_PAL_MENTION.search(body):
            ntsc_pal_count += 1
            ntsc_pal_events.append({
                "line": lineno,
                "ts": ts,
                "bkid": None,
                "val": None,
                "message": body.strip(),
            })
            continue

        # --- 10. Gen5 Creative Look PP & LIRO ---
        m = RE_G4LIRO_LINE.search(body)
        if m:
            msg = m.group("msg").strip()
            if RE_G4LIRO_INSTALLED.search(msg):
                liro_installed = True
            elif (am := RE_G4LIRO_APPLY.search(msg)):
                liro_installed = True
                liro_apply_count += 1
                liro_last_look = am.group("look")
                liro_last_mode = "ACTIVE"
                liro_last_gen = int(am.group("gen"))
            elif (bm := RE_G4LIRO_BYPASS.search(msg)):
                liro_bypass_count += 1
                liro_last_look = bm.group("look")
                liro_last_mode = "BYPASS"
            elif (sm := RE_G4LIRO_SD_OVR.search(msg)):
                liro_sd_override_count += int(sm.group("cnt"))
            elif "-> safe bypass" in msg:
                liro_fallback_reason = msg.split("-> safe bypass", 1)[0].strip()
            continue

        if RE_G4ISP_SET_CM_HOOK.search(body):
            fl23_set_cm_hooked = True
            continue

        m = RE_LOOK_PP.search(body)
        if m:
            seq = int(m.group("seq"))
            rc_val = int(m.group("rc"))
            look_pp_inject_count += 1
            if seq > look_pp_max_seq:
                look_pp_max_seq = seq
            rec = {
                "seq": seq,
                "reason": m.group("reason"),
                "look": m.group("look").lower(),
                "active": int(m.group("active")),
                "cm": int(m.group("cm")) if m.group("cm") is not None else None,
                "gamma": int(m.group("gamma")) if m.group("gamma") is not None else None,
                "sat": int(m.group("sat")),
                "bl": int(m.group("bl")),
                "detail": int(m.group("detail")),
                "rc": rc_val,
                "line": lineno,
                "ts": ts,
            }
            look_pp_last = rec
            if rc_val == 0:
                look_pp_ok_count += 1
            else:
                look_pp_fail_count += 1
                look_pp_failures.append(rec)
            continue

        # --- 11. Cokee Menu & SD Gate ---
        m = RE_SDGATE.search(body)
        if m:
            msg = m.group("msg").strip()
            is_safe = "安全模式" in msg
            if is_safe:
                sdgate_safe_mode = True
            sdgate_events.append({
                "line": lineno,
                "ts": ts,
                "safe_mode": is_safe,
                "message": msg,
            })
            continue

        m = RE_G4_MENU_UNLOCK_SHUTTER.search(body)
        if m:
            rec_u: dict[str, Any] = {
                "line": lineno,
                "ts": ts,
                "silent": int(m.group("silent")),
                "shutter_from": int(m.group("shutter_from")),
                "shutter_to": int(m.group("shutter_to")),
                "efcs_from": int(m.group("efcs_from")),
                "efcs_to": int(m.group("efcs_to")),
            }
            if m.group("rwl_from") is not None:
                rec_u["rwl_from"] = int(m.group("rwl_from"))
                rec_u["rwl_to"] = int(m.group("rwl_to"))
            if m.group("af_from") is not None:
                rec_u["af_from"] = int(m.group("af_from"))
                rec_u["af_to"] = int(m.group("af_to"))
            g4_menu_shutter_unlocks.append(rec_u)
            continue

        if RE_G4_MENU_HOOK_READY.search(body):
            g4_menu_hook_ready = True
            continue

        m = RE_G4_MENU_CUSTOM_READY.search(body)
        if m:
            g4_menu_custom_cloned_count = max(g4_menu_custom_cloned_count, int(m.group("cloned")))
            continue

        m = RE_G4_MENU_FL23_READY.search(body)
        if m:
            fl23_menu_ui_ready = True
            fl23_menu_ui_detail = {
                "got": int(m.group("got")),
                "bounds": int(m.group("bounds")),
                "wid": int(m.group("wid")),
                "boxes": int(m.group("boxes")),
            }
            continue

        m = RE_G4_MENU_COKEE_WR.search(body)
        if m:
            cokee_custom_writes.append({
                "line": lineno,
                "ts": ts,
                "item": m.group("item").lower(),
                "name": m.group("name"),
                "opt": m.group("opt").lower(),
                "enabled": int(m.group("enabled")),
            })
            continue

        m = RE_G4_MENU_TITLE_OVERRIDE.search(body)
        if m:
            g4_menu_title_overrides.append(m.group("title"))
            continue

        m = RE_G4_MENU_WARN.search(body)
        if m:
            g4_menu_warnings.append({"line": lineno, "ts": ts, "message": m.group("msg").strip()})
            continue

        m = RE_G4_MENU_VIS_WAIT.search(body)
        if m:
            vis_wait_count += 1
            vis_wait_last = m.group("msg").strip()
            continue

        m = RE_MENU_EFCS_WR.search(body)
        if m:
            efcs_writes.append({
                "line": lineno,
                "ts": ts,
                "bkid": m.group("bkid").lower(),
                "val": int(m.group("val")),
                "pid_0x4099": int(m.group("target")),
            })
            continue

        m = RE_MENU_SHUTTER_TYPE_WR.search(body)
        if m:
            shutter_type_writes.append({
                "line": lineno,
                "ts": ts,
                "bkid": m.group("bkid").lower(),
                "val": int(m.group("val")),
                "pid_0x4105": int(m.group("target")),
            })
            continue

        m = RE_MENU_RWL_WR.search(body)
        if m:
            rwl_writes.append({
                "line": lineno,
                "ts": ts,
                "bkid": m.group("bkid").lower(),
                "val": int(m.group("val")),
            })
            continue

        m = RE_MENU_AF_WR.search(body)
        if m:
            af_writes.append({
                "line": lineno,
                "ts": ts,
                "bkid": m.group("bkid").lower(),
                "val": int(m.group("val")),
                "pid_0x4116": int(m.group("target")),
            })
            continue

        # --- 12. Creators' App Net Bridge ---
        m = RE_G4_NET_READY.search(body)
        if m:
            net_bridge_ready = True
            if m.group("ifname_fn") is not None:
                net_ifname_fn = m.group("ifname_fn").strip()
            continue

        m = RE_G4_NET_GET_MAC.search(body)
        if m:
            mac = m.group("mac").strip()
            is_fb = mac.lower() == G4NET_FALLBACK_MAC
            net_get_mac_count += 1
            net_get_mac_last = mac
            if is_fb:
                net_get_mac_fallback_count += 1
            elif mac:
                net_get_mac_resolved_count += 1
                if mac not in net_resolved_macs_set:
                    net_resolved_macs_set.add(mac)
                    net_resolved_macs.append(mac)
            net_events.append({
                "line": lineno,
                "ts": ts,
                "api": "GetMacAddress",
                "mac": mac,
                "fallback": is_fb,
            })
            continue

        m = RE_G4_NET_GET_BSSID.search(body)
        if m:
            mac = m.group("mac").strip()
            is_fb = mac.lower() == G4NET_FALLBACK_MAC
            net_get_bssid_count += 1
            net_get_bssid_last = mac
            if is_fb:
                net_get_bssid_fallback_count += 1
            elif mac:
                net_get_bssid_resolved_count += 1
                if mac not in net_resolved_macs_set:
                    net_resolved_macs_set.add(mac)
                    net_resolved_macs.append(mac)
            net_events.append({
                "line": lineno,
                "ts": ts,
                "api": "GetBSSID",
                "mac": mac,
                "fallback": is_fb,
            })
            continue

        m = RE_G4_NET_WARN.search(body)
        if m:
            net_warnings.append({"line": lineno, "ts": ts, "message": m.group("msg").strip()})
            continue

        m = RE_G4USB_PTP_SPOOF_MOUNT.search(body)
        if m:
            lib = m.group("lib")
            if lib not in ptp_spoof_hooks_set:
                ptp_spoof_hooks_set.add(lib)
                ptp_spoof_hooks.append(lib)
            continue

        if RE_G4USB_PTP_SPOOF_HIT.search(body):
            ptp_spoof_hits += 1
            continue

        m = RE_G4BLE_ADV_SPOOF_MOUNT.search(body)
        if m:
            lib = m.group("lib")
            if lib not in ble_spoof_hooks_set:
                ble_spoof_hooks_set.add(lib)
                ble_spoof_hooks.append(lib)
            continue

        if RE_G4BLE_ADV_SPOOF_HIT.search(body):
            ble_spoof_hits += 1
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

    # Finalize Movie Recording summary
    for rs in rec_sessions:
        if rs["status"] == "in_progress":
            rs["status"] = "incomplete"
    avbbc_210_unmatched_tx = sum(len(dq) for dq in avbbc_210_open_by_cmd.values())

    # Finalize Movie Playback summary
    avbbc_220_unmatched_tx = sum(len(dq) for dq in avbbc_220_open_by_cmd.values())
    pb_missing_receipt_sessions = 0
    pbstart_to_pbpause_count = 0
    pb_freeze_frame_sessions = 0
    max_consecutive_pbstart_pbpause = 0
    cur_pbstart_pbpause_streak = 0
    pb_freeze_frame_suspected = False
    pb_durations: list[float] = []

    for sess in pb_sessions:
        if sess["status"] == "in_progress":
            sess["status"] = "incomplete"

        no_avbbc_seen = (
            len(sess["avbbc_0x220_tx_cmds"]) == 0
            and len(sess["avbbc_0x220_rx_cmds"]) == 0
            and len(sess["avbbc_0x220_cb_cmds"]) == 0
        )
        missing_rx = len(sess["avbbc_0x220_rx_cmds"]) < len(sess["avbbc_0x220_tx_cmds"])
        unforwarded_cb = sess["avbbc_0x220_cb_unforwarded"] > 0
        rx_err = sess["avbbc_0x220_nonzero_rc"] > 0
        stalled_pause_no_avbbc = (
            sess["pause_without_avbbc"]
            and sess["pause_release_count"] == 0
            and sess["status"] != "completed"
        )

        sess["missing_avbbc_rx"] = missing_rx
        sess["missing_avbbc_cb"] = (
            unforwarded_cb
            or stalled_pause_no_avbbc
            or (no_avbbc_seen and len(sess["avbbc_0x220_cb_cmds"]) == 0)
        )
        sess["missing_avbbc_receipt"] = (
            no_avbbc_seen or missing_rx or unforwarded_cb or rx_err or stalled_pause_no_avbbc
        )
        if sess["missing_avbbc_receipt"]:
            pb_missing_receipt_sessions += 1

        resumed = sess["pause_release_count"] > 0 or ("0x3" in sess["avbbc_0x220_tx_cmds"])
        if sess["immediate_pause_after_start"]:
            pbstart_to_pbpause_count += 1
        if sess["immediate_pause_after_start"] and not resumed:
            sess["freeze_frame"] = True
            pb_freeze_frame_sessions += 1
            pb_freeze_frame_suspected = True
            cur_pbstart_pbpause_streak += 1
            if cur_pbstart_pbpause_streak > max_consecutive_pbstart_pbpause:
                max_consecutive_pbstart_pbpause = cur_pbstart_pbpause_streak
        else:
            cur_pbstart_pbpause_streak = 0

        if sess["duration_ms"] is not None:
            pb_durations.append(sess["duration_ms"])

    pb_total_duration_ms = round(sum(pb_durations), 1) if pb_durations else None
    pb_avg_duration_ms = round(sum(pb_durations) / len(pb_durations), 1) if pb_durations else None

    # Finalize Backup KV summary
    avg_flush_interval_ms, min_flush_interval_ms = _avg_min_interval_ms(kv_flush_timestamps)
    avg_write_interval_ms, min_write_interval_ms = _avg_min_interval_ms(kv_write_timestamps)
    kv_subsys_final: dict[str, Any] = {
        "0x02cf": _finalize_subsys_stats(kv_subsys_stats["0x02cf"]),
        "0x02f9": _finalize_subsys_stats(kv_subsys_stats["0x02f9"]),
    }
    for sub_k, raw_v in sorted(kv_other_subsys_stats.items()):
        kv_subsys_final[sub_k] = _finalize_subsys_stats(raw_v)
    kv_total_write_errors = sum(v["write_errors"] for v in kv_subsys_final.values())
    nread_multi_hit_rate = (
        round(kv_nread_multi_total_hits / kv_nread_multi_total_keys, 4)
        if kv_nread_multi_total_keys > 0
        else None
    )

    boot_count = len(epoch_bounds) if epoch_bounds else (1 if total_lines > 0 else 0)
    if len(epoch_bounds) > 1:
        span_sec: float | None = round(sum(b[1] - b[0] for b in epoch_bounds.values()), 3)
    elif first_ts is not None and last_ts is not None:
        span_sec = round(last_ts - first_ts, 3)
    else:
        span_sec = None

    return {
        "meta": {
            "total_lines": total_lines,
            "runs": runs_seen,
            "boot_count": boot_count,
            "first_ts": first_ts,
            "last_ts": last_ts,
            "span_sec": span_sec,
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
            "avbbc_cb_count": avbbc_cb_count,
            "avbbc_cb_unforwarded_count": avbbc_cb_unforwarded_count,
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
        "recording": {
            "prepare_rec_start_count": rec_prepare_count,
            "rec_start_count": rec_start_count,
            "rec_stop_count": rec_stop_count,
            "rec_nonzero_rc": rec_nonzero_rc,
            "sessions": rec_sessions,
            "avbbc_0x210": {
                "tx_by_cmd": dict(sorted(avbbc_210_tx_by_cmd.items())),
                "rx_by_cmd": dict(sorted(avbbc_210_rx_by_cmd.items())),
                "cb_by_cmd": dict(sorted(avbbc_210_cb_by_cmd.items())),
                "unmatched_tx": avbbc_210_unmatched_tx,
                "nonzero_rc": avbbc_210_nonzero_rc,
            },
            "ai_adapt": {
                "count": ai_adapt_count,
                "total_copied": ai_adapt_total_copied,
                "streams": sorted(ai_adapt_streams),
                "samples": ai_adapt_samples,
            },
            "dmac": {
                "logged_count": dmac_logged_count,
                "max_seq": dmac_max_seq,
                "ok_count": dmac_ok_count,
                "error_count": len(dmac_errors),
                "errors": dmac_errors,
            },
            "movie_writer_cb": {
                "count": len(movie_writer_cb_events),
                "by_evt": dict(sorted(movie_writer_cb_by_evt.items())),
                "events": movie_writer_cb_events,
            },
            "fsys_combine": {
                "total": fsys_combine_ok + fsys_combine_fail + fsys_combine_compat,
                "ok_count": fsys_combine_ok,
                "fail_count": fsys_combine_fail,
                "compat_count": fsys_combine_compat,
                "events": fsys_combine_events,
            },
            "notify_rec_errors": notify_rec_errors,
            "xavcs_blog": {
                "total": len(xavcs_blog_events),
                "warning_count": xavcs_blog_warning_count,
                "by_sub": dict(sorted(xavcs_blog_by_sub.items())),
                "warning_subs": sorted(xavcs_blog_warning_subs),
                "events": xavcs_blog_events,
            },
        },
        "playback": {
            "set_playback_param_count": set_pb_param_count,
            "set_playback_param_nonzero_rc": set_pb_param_nonzero_rc,
            "pb_start_count": pb_start_count,
            "pb_pause_count": pb_pause_count,
            "pb_pause_release_count": pb_pause_release_count,
            "pb_stop_count": pb_stop_count,
            "pb_nonzero_rc": pb_nonzero_rc,
            "avbbc_0x220": {
                "tx_by_cmd": dict(sorted(avbbc_220_tx_by_cmd.items())),
                "rx_by_cmd": dict(sorted(avbbc_220_rx_by_cmd.items())),
                "cb_by_cmd": dict(sorted(avbbc_220_cb_by_cmd.items())),
                "cb_unforwarded_count": avbbc_220_cb_unforwarded,
                "unmatched_tx": avbbc_220_unmatched_tx,
                "nonzero_rc": avbbc_220_nonzero_rc,
            },
            "sessions": pb_sessions,
            "total_duration_ms": pb_total_duration_ms,
            "avg_duration_ms": pb_avg_duration_ms,
            "missing_avbbc_receipt_sessions": pb_missing_receipt_sessions,
            "pbstart_to_pbpause_count": pbstart_to_pbpause_count,
            "freeze_frame_sessions": pb_freeze_frame_sessions,
            "max_consecutive_pbstart_pbpause": max_consecutive_pbstart_pbpause,
            "freeze_frame_suspected": pb_freeze_frame_suspected,
        },
        "backup_kv": {
            "store_path": kv_store_path,
            "loaded_entries": kv_loaded_entries,
            "flush_count": kv_flush_count,
            "last_flush_entries": kv_last_flush_entries,
            "last_flush_bytes": kv_last_flush_bytes,
            "avg_flush_interval_ms": avg_flush_interval_ms,
            "min_flush_interval_ms": min_flush_interval_ms,
            "avg_write_interval_ms": avg_write_interval_ms,
            "min_write_interval_ms": min_write_interval_ms,
            "subsystems": kv_subsys_final,
            "nread_multi": {
                "calls": kv_nread_multi_calls,
                "total_keys": kv_nread_multi_total_keys,
                "total_hits": kv_nread_multi_total_hits,
                "total_vhits": kv_nread_multi_total_vhits,
                "hit_rate": nread_multi_hit_rate,
            },
            "overlay": kv_overlay_info,
            "write_errors": kv_total_write_errors,
            "warnings": kv_warnings,
        },
        "oobe": {
            "boot_oobe_count": oobe_boot_count,
            "mode_entered": oobe_mode_entered,
            "pcm_open_allowed_screens": oobe_pcm_allowed_screens,
            "scr0039_count": oobe_scr0039_count,
            "scr0039_dt_statuses": oobe_scr0039_dt_statuses,
            "last_dt_status": oobe_last_dt_status,
            "date_time_not_set_count": oobe_dt_not_set_count,
            "date_time_not_set_applied": oobe_dt_not_set_count > 0,
            "events": oobe_events,
        },
        "creative_look": {
            "inject_count": look_pp_inject_count,
            "max_seq": look_pp_max_seq,
            "ok_count": look_pp_ok_count,
            "fail_count": look_pp_fail_count,
            "failures": look_pp_failures,
            "last": look_pp_last,
            "fl23_set_cm_hooked": fl23_set_cm_hooked,
            "liro": {
                "installed": liro_installed,
                "apply_count": liro_apply_count,
                "bypass_count": liro_bypass_count,
                "sd_override_count": liro_sd_override_count,
                "fallback_reason": liro_fallback_reason,
                "last_look": liro_last_look,
                "last_mode": liro_last_mode,
                "last_gen": liro_last_gen,
            },
        },
        "menu_sdgate": {
            "sdgate_count": len(sdgate_events),
            "sdgate_safe_mode": sdgate_safe_mode,
            "sdgate_events": sdgate_events,
            "g4_menu_hook_ready": g4_menu_hook_ready,
            "g4_menu_custom_cloned_count": g4_menu_custom_cloned_count,
            "fl23_menu_ui_ready": fl23_menu_ui_ready,
            "fl23_menu_ui_detail": fl23_menu_ui_detail,
            "g4_menu_title_overrides": g4_menu_title_overrides,
            "g4_menu_shutter_unlock_count": len(g4_menu_shutter_unlocks),
            "g4_menu_shutter_unlocks": g4_menu_shutter_unlocks,
            "g4_menu_warnings": g4_menu_warnings,
            "vis_wait_count": vis_wait_count,
            "vis_wait_last": vis_wait_last,
            "efcs_write_count": len(efcs_writes),
            "efcs_writes": efcs_writes,
            "shutter_type_write_count": len(shutter_type_writes),
            "shutter_type_writes": shutter_type_writes,
            "rwl_write_count": len(rwl_writes),
            "rwl_writes": rwl_writes,
            "af_write_count": len(af_writes),
            "af_writes": af_writes,
            "cokee_custom_write_count": len(cokee_custom_writes),
            "cokee_custom_writes": cokee_custom_writes,
        },
        "net_bridge": {
            "bridge_ready": net_bridge_ready,
            "ifname_fn": net_ifname_fn,
            "get_mac_count": net_get_mac_count,
            "get_mac_resolved_count": net_get_mac_resolved_count,
            "get_mac_fallback_count": net_get_mac_fallback_count,
            "get_mac_last": net_get_mac_last,
            "get_bssid_count": net_get_bssid_count,
            "get_bssid_resolved_count": net_get_bssid_resolved_count,
            "get_bssid_fallback_count": net_get_bssid_fallback_count,
            "get_bssid_last": net_get_bssid_last,
            "resolved_macs": net_resolved_macs,
            "used_fallback_mac": (net_get_mac_fallback_count + net_get_bssid_fallback_count) > 0,
            "status": (
                "resolved" if (net_get_mac_resolved_count + net_get_bssid_resolved_count) > 0
                and (net_get_mac_fallback_count + net_get_bssid_fallback_count) == 0
                else "fallback_only" if (net_get_mac_fallback_count + net_get_bssid_fallback_count) > 0
                and (net_get_mac_resolved_count + net_get_bssid_resolved_count) == 0
                else "mixed" if (net_get_mac_resolved_count + net_get_bssid_resolved_count) > 0
                and (net_get_mac_fallback_count + net_get_bssid_fallback_count) > 0
                else "ready_idle" if net_bridge_ready
                else "none"
            ),
            "warnings": net_warnings,
            "events": net_events,
            "ptp_spoof_hooks": ptp_spoof_hooks,
            "ptp_spoof_hits": ptp_spoof_hits,
            "ble_spoof_hooks": ble_spoof_hooks,
            "ble_spoof_hits": ble_spoof_hits,
        },
        "ntsc_pal": {
            "count": ntsc_pal_count,
            "applied": ntsc_pal_count > 0,
            "last_bkid": ntsc_pal_last_bkid,
            "last_val": ntsc_pal_last_val,
            "events": ntsc_pal_events,
        },
    }


def analyze_file(path: str | Path, touch_max_override: tuple[int, int] | None = None) -> dict[str, Any]:
    p = Path(path)
    lines = p.read_text(encoding="utf-8", errors="replace").splitlines()
    result = analyze_lines(lines, touch_max_override=touch_max_override)
    result["meta"]["file"] = str(p.name)
    return result


def _fmt_cmd_counts(counts: dict[str, int], names: dict[int, str] | None = None) -> str:
    if not counts:
        return "none"
    parts: list[str] = []
    for k, v in counts.items():
        cmd_i = int(k, 16)
        nm = names.get(cmd_i) if names else None
        parts.append(f"{k}({nm})={v}" if nm else f"{k}={v}")
    return ", ".join(parts)


def _fmt_rate(rate: float | None) -> str:
    return f"{rate * 100.0:.1f}%" if rate is not None else "n/a"


def _fmt_ms(val: float | None) -> str:
    return f"{val}ms" if val is not None else "n/a"


def format_report(report: dict[str, Any]) -> str:
    meta = report["meta"]
    wbi = report["wbi"]
    sdf = report["sdf"]
    ma = report["mpr_avbbc"]
    tp = report["touch"]
    cr = report["crashes"]
    rec = report["recording"]
    pb = report["playback"]
    kv = report["backup_kv"]
    oobe = report["oobe"]
    clook = report["creative_look"]
    msd = report["menu_sdgate"]
    net = report["net_bridge"]
    ntsc = report["ntsc_pal"]

    out: list[str] = []
    out.append(f"=== Boot Log Diagnostic Report: {meta.get('file', '<stdin>')} ===")
    boots_note = f" | Boots: {meta['boot_count']}" if meta.get("boot_count", 1) > 1 else ""
    out.append(
        f"Lines: {meta['total_lines']} | Runs: {', '.join(meta['runs']) or 'none'}{boots_note} | "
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
        f"AVBBC TX/RX/CB: {ma['avbbc_tx_count']}/{ma['avbbc_rx_count']}/{ma['avbbc_cb_count']} | "
        f"AVBBC hangs: {len(ma['avbbc_hangs'])}"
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

    # 6. Movie Recording Pipeline
    out.append("\n[6] Movie Recording Pipeline")
    has_rec = (
        rec["prepare_rec_start_count"] > 0
        or rec["rec_start_count"] > 0
        or rec["rec_stop_count"] > 0
        or bool(rec["avbbc_0x210"]["tx_by_cmd"])
        or rec["ai_adapt"]["count"] > 0
        or rec["dmac"]["logged_count"] > 0
        or rec["movie_writer_cb"]["count"] > 0
        or rec["fsys_combine"]["total"] > 0
        or bool(rec["notify_rec_errors"])
        or rec["xavcs_blog"]["total"] > 0
    )
    if not has_rec:
        out.append("  No movie recording events observed.")
    else:
        a210 = rec["avbbc_0x210"]
        ai = rec["ai_adapt"]
        dm = rec["dmac"]
        mw = rec["movie_writer_cb"]
        fc = rec["fsys_combine"]
        xb = rec["xavcs_blog"]
        out.append(
            f"  MPR RecStart/RecStop: {rec['rec_start_count']}/{rec['rec_stop_count']} "
            f"(PrepareRecStart={rec['prepare_rec_start_count']}, non-zero rc={len(rec['rec_nonzero_rc'])})"
        )
        out.append(
            f"  AVBBC 0x210 TX: {_fmt_cmd_counts(a210['tx_by_cmd'], AVBBC_0X210_CMD_NAMES)} | "
            f"RX: {_fmt_cmd_counts(a210['rx_by_cmd'], AVBBC_0X210_CMD_NAMES)} | "
            f"CB: {_fmt_cmd_counts(a210['cb_by_cmd'])} | "
            f"unmatched_tx={a210['unmatched_tx']}"
        )
        out.append(
            f"  AI_ADAPT: {ai['count']} logs (copied={ai['total_copied']}, streams={ai['streams'] or 'none'}) | "
            f"DMAC: logged={dm['logged_count']} max_seq=#{dm['max_seq']} ok={dm['ok_count']} err={dm['error_count']}"
        )
        out.append(
            f"  MovieWriter CB: {mw['count']} (by evt={mw['by_evt'] or 'none'}) | "
            f"Fsys_Combine: total={fc['total']} ok(pf_rc==0)={fc['ok_count']} fail={fc['fail_count']} compat={fc['compat_count']}"
        )
        out.append(
            f"  NotifyMovieRecError: {len(rec['notify_rec_errors'])} | "
            f"XAVCS_BLOG: total={xb['total']} warnings={xb['warning_count']} "
            f"(subs={xb['by_sub'] or 'none'})"
        )
        for s in rec["sessions"][:10]:
            out.append(
                f"    - Session #{s['index']} [{s['status']}] L{s['start_line']}..L{s['stop_line']} "
                f"dur={_fmt_ms(s['duration_ms'])} start_rc={s['start_rc']} stop_rc={s['stop_rc']} "
                f"writer_cb={s['writer_cb_count']} combine(ok/fail)={s['fsys_combine_ok']}/{s['fsys_combine_fail']}"
            )
        for err in rec["notify_rec_errors"][:10]:
            out.append(f"    - REC_ERR L{err['line']} (+{err['ts']}s) id={err['id']} err={err['err']}")
        for ev in [e for e in fc["events"] if e["status"] == "fail"][:10]:
            out.append(
                f"    - Fsys_Combine FAIL L{ev['line']} (+{ev['ts']}s) '{ev['dst']}' <- '{ev['src']}' "
                f"pf_rc={ev['pf_rc']} errnum={ev['errnum']} stage={ev['failed_stage']} rc={ev['rc']}"
            )
        for ev in dm["errors"][:10]:
            out.append(f"    - DMAC ERR #{ev['seq']} L{ev['line']} (+{ev['ts']}s) rc={ev['rc']}")
        for ev in [e for e in xb["events"] if e["level"] == "warning"][:10]:
            out.append(
                f"    - XAVCS_BLOG WARN L{ev['line']} (+{ev['ts']}s) sub={ev['sub']} ({ev['label']}) "
                f"sz={ev['sz']} w={ev['words']}"
            )

    # 7. Movie Playback Pipeline
    out.append("\n[7] Movie Playback Pipeline")
    has_pb = (
        pb["set_playback_param_count"] > 0
        or pb["pb_start_count"] > 0
        or pb["pb_pause_count"] > 0
        or pb["pb_stop_count"] > 0
        or bool(pb["avbbc_0x220"]["tx_by_cmd"])
        or bool(pb["avbbc_0x220"]["cb_by_cmd"])
    )
    if not has_pb:
        out.append("  No movie playback events observed.")
    else:
        a220 = pb["avbbc_0x220"]
        out.append(
            f"  SetPlaybackParam={pb['set_playback_param_count']} | "
            f"PbStart/PbPause/PbPauseRelease/PbStop: "
            f"{pb['pb_start_count']}/{pb['pb_pause_count']}/{pb['pb_pause_release_count']}/{pb['pb_stop_count']} | "
            f"non-zero rc={len(pb['pb_nonzero_rc'])}"
        )
        out.append(
            f"  AVBBC 0x220 TX: {_fmt_cmd_counts(a220['tx_by_cmd'], AVBBC_0X220_CMD_NAMES)} | "
            f"RX: {_fmt_cmd_counts(a220['rx_by_cmd'], AVBBC_0X220_CMD_NAMES)} | "
            f"CB: {_fmt_cmd_counts(a220['cb_by_cmd'])} | "
            f"unmatched_tx={a220['unmatched_tx']} unforwarded_cb={a220['cb_unforwarded_count']}"
        )
        out.append(
            f"  Sessions: {len(pb['sessions'])} | avg_dur={_fmt_ms(pb['avg_duration_ms'])} | "
            f"missing_avbbc_receipt={pb['missing_avbbc_receipt_sessions']} | "
            f"PbStart->PbPause={pb['pbstart_to_pbpause_count']} "
            f"(freeze_sessions={pb['freeze_frame_sessions']}, "
            f"max_streak={pb['max_consecutive_pbstart_pbpause']}, "
            f"freeze_suspected={pb['freeze_frame_suspected']})"
        )
        for s in pb["sessions"][:10]:
            flags: list[str] = []
            if s["missing_avbbc_receipt"]:
                flags.append("MISSING_AVBBC_RECEIPT")
            if s["freeze_frame"]:
                flags.append(f"PBSTART->PBPAUSE_FREEZE({_fmt_ms(s['pbstart_to_pbpause_ms'])})")
            elif s["immediate_pause_after_start"]:
                flags.append(f"PBSTART->PBPAUSE_RESUMED({_fmt_ms(s['pbstart_to_pbpause_ms'])})")
            flag_str = f" [{' | '.join(flags)}]" if flags else ""
            out.append(
                f"    - Session #{s['index']} [{s['status']}] L{s['start_line']}..L{s['stop_line']} "
                f"dur={_fmt_ms(s['duration_ms'])} 0x220(tx/rx/cb)="
                f"{len(s['avbbc_0x220_tx_cmds'])}/{len(s['avbbc_0x220_rx_cmds'])}/{len(s['avbbc_0x220_cb_cmds'])}"
                f"{flag_str}"
            )

    # 8. Backup KV Health
    out.append("\n[8] Backup KV Health")
    s_cf = kv["subsystems"]["0x02cf"]
    s_f9 = kv["subsystems"]["0x02f9"]
    has_kv = (
        kv["loaded_entries"] is not None
        or kv["flush_count"] > 0
        or s_cf["reads"] > 0
        or s_cf["writes"] > 0
        or s_f9["reads"] > 0
        or s_f9["writes"] > 0
        or kv["nread_multi"]["calls"] > 0
        or kv["overlay"] is not None
        or bool(kv["warnings"])
    )
    if not has_kv:
        out.append("  No Backup KV events observed.")
    else:
        out.append(
            f"  Loaded: {kv['loaded_entries']} entries (store={kv['store_path']!r}) | "
            f"Flushes: {kv['flush_count']} (last={kv['last_flush_entries']} entries, {kv['last_flush_bytes']} B)"
        )
        out.append(
            f"  Intervals: avg_flush={_fmt_ms(kv['avg_flush_interval_ms'])} "
            f"(min={_fmt_ms(kv['min_flush_interval_ms'])}) | "
            f"avg_write={_fmt_ms(kv['avg_write_interval_ms'])} "
            f"(min={_fmt_ms(kv['min_write_interval_ms'])})"
        )
        out.append(
            f"  0x02cf: read_hit={s_cf['read_hits']}/{s_cf['reads']} ({_fmt_rate(s_cf['read_hit_rate'])}) | "
            f"write_ok={s_cf['write_ok']}/{s_cf['writes']} ({_fmt_rate(s_cf['write_hit_rate'])}) | "
            f"rw_hit={s_cf['rw_hits']}/{s_cf['rw_total']} ({_fmt_rate(s_cf['rw_hit_rate'])})"
        )
        out.append(
            f"  0x02f9: read_hit={s_f9['read_hits']}/{s_f9['reads']} ({_fmt_rate(s_f9['read_hit_rate'])}) | "
            f"write_ok={s_f9['write_ok']}/{s_f9['writes']} ({_fmt_rate(s_f9['write_hit_rate'])}) | "
            f"rw_hit={s_f9['rw_hits']}/{s_f9['rw_total']} ({_fmt_rate(s_f9['rw_hit_rate'])})"
        )
        if kv["nread_multi"]["calls"] > 0 or kv["overlay"] is not None:
            nm = kv["nread_multi"]
            ov_str = ""
            if kv["overlay"] is not None:
                ov = kv["overlay"]
                ov_str = f" | overlay={ov['applied']}/{ov['total']} (skipped_oob={ov['skipped_oob']})"
            out.append(
                f"  nread_multi: calls={nm['calls']} hits={nm['total_hits']}/{nm['total_keys']} "
                f"({_fmt_rate(nm['hit_rate'])}, vhits={nm['total_vhits']}){ov_str}"
            )
        for w in kv["warnings"][:10]:
            out.append(f"    - WARN L{w['line']} (+{w['ts']}s) {w['message']}")

    # 9. OOBE Wizard
    out.append("\n[9] OOBE Wizard")
    has_oobe = (
        oobe["boot_oobe_count"] > 0
        or oobe["scr0039_count"] > 0
        or oobe["date_time_not_set_count"] > 0
    )
    if not has_oobe:
        out.append("  No OOBE wizard events observed.")
    else:
        out.append(
            f"  BOOT_OOBE={oobe['boot_oobe_count']} (mode_entered={oobe['mode_entered']}) | "
            f"SCR0039={oobe['scr0039_count']} (dt_status={oobe['scr0039_dt_statuses'] or 'none'}, "
            f"last={oobe['last_dt_status']}) | "
            f"oobe_date_time_not_set={oobe['date_time_not_set_count']}"
        )
        if oobe["pcm_open_allowed_screens"]:
            out.append(f"  Allowed OOBE screens: {', '.join(oobe['pcm_open_allowed_screens'])}")

    # 10. Creative Look PP
    out.append("\n[10] Creative Look PP")
    liro = clook.get("liro", {})
    has_liro = bool(
        liro.get("installed")
        or liro.get("apply_count", 0) > 0
        or liro.get("bypass_count", 0) > 0
        or liro.get("sd_override_count", 0) > 0
        or liro.get("fallback_reason")
    )
    if clook["inject_count"] == 0 and not has_liro and not clook.get("fl23_set_cm_hooked"):
        out.append("  No G5_CAM_TX_LOOK_PP injections observed.")
    else:
        if clook["inject_count"] > 0:
            last = clook["last"]
            out.append(
                f"  Injections: {clook['inject_count']} (max_seq=#{clook['max_seq']}) | "
                f"ok={clook['ok_count']} | fail(rc!=0)={clook['fail_count']}"
            )
            if last is not None:
                out.append(
                    f"  Last (#{last['seq']} {last['reason']}): look={last['look']} "
                    f"active={last['active']} sat={last['sat']} bl={last['bl']} "
                    f"detail={last['detail']} rc={last['rc']}"
                )
            for ev in clook["failures"][:10]:
                out.append(
                    f"    - FAIL #{ev['seq']} L{ev['line']} (+{ev['ts']}s) "
                    f"reason={ev['reason']} look={ev['look']} active={ev['active']} rc={ev['rc']}"
                )
        if has_liro:
            out.append(
                f"  LIRO: installed={liro['installed']} | apply={liro['apply_count']} | "
                f"bypass={liro['bypass_count']} | sd_override={liro['sd_override_count']} | "
                f"last_mode={liro['last_mode']} look={liro['last_look']} gen={liro['last_gen']}"
            )
            if liro.get("fallback_reason"):
                out.append(f"  LIRO Fallback: {liro['fallback_reason']}")
        if clook.get("fl23_set_cm_hooked"):
            out.append("  FL2/FL3 Wire Hook: set_color_mode_i hooked (10->0x13, 11->0x14)")

    # 11. Cokee Menu & SD Gate
    out.append("\n[11] Cokee Menu & SD Gate")
    has_menu_sd = (
        msd["sdgate_count"] > 0
        or msd["g4_menu_hook_ready"]
        or msd["g4_menu_custom_cloned_count"] > 0
        or msd.get("fl23_menu_ui_ready", False)
        or bool(msd["g4_menu_title_overrides"])
        or msd["g4_menu_shutter_unlock_count"] > 0
        or bool(msd["g4_menu_warnings"])
        or msd.get("vis_wait_count", 0) > 0
        or msd["efcs_write_count"] > 0
        or msd["shutter_type_write_count"] > 0
        or msd["rwl_write_count"] > 0
        or msd["af_write_count"] > 0
        or msd["cokee_custom_write_count"] > 0
    )
    if not has_menu_sd:
        out.append("  No Cokee menu or SD gate events observed.")
    else:
        out.append(
            f"  ASTRA_SDGATE: {msd['sdgate_count']} (safe_mode={msd['sdgate_safe_mode']}) | "
            f"G4_MENU hook_ready={msd['g4_menu_hook_ready']} "
            f"cloned={msd['g4_menu_custom_cloned_count']}/2 "
            f"fl23_ui={msd.get('fl23_menu_ui_ready', False)} "
            f"shutter_unlock={msd['g4_menu_shutter_unlock_count']} "
            f"warnings={len(msd['g4_menu_warnings'])}"
        )
        out.append(
            f"  Shutter writes: EFCS={msd['efcs_write_count']} | "
            f"ShutterType={msd['shutter_type_write_count']} | "
            f"RWL={msd['rwl_write_count']} | AF={msd['af_write_count']} | "
            f"CokeeCustom={msd['cokee_custom_write_count']}"
        )
        if msd.get("vis_wait_count", 0) > 0:
            out.append(
                f"  VIS_WAIT: count={msd['vis_wait_count']} last={msd.get('vis_wait_last') or ''}"
            )
        for u in msd["g4_menu_shutter_unlocks"][:5]:
            extra = (
                f" rwl:{u['rwl_from']}->{u['rwl_to']} af:{u['af_from']}->{u['af_to']}"
                if "rwl_from" in u else ""
            )
            out.append(
                f"    - UNLOCK L{u['line']} (+{u['ts']}s) silent={u['silent']} "
                f"shutter:{u['shutter_from']}->{u['shutter_to']} "
                f"efcs:{u['efcs_from']}->{u['efcs_to']}{extra}"
            )
        for e in msd["efcs_writes"][:5]:
            out.append(
                f"    - EFCS_WR L{e['line']} (+{e['ts']}s) bkid={e['bkid']} "
                f"val={e['val']} -> 0x4099={e['pid_0x4099']}"
            )
        for s in msd["shutter_type_writes"][:5]:
            out.append(
                f"    - SHUTTER_TYPE_WR L{s['line']} (+{s['ts']}s) bkid={s['bkid']} "
                f"val={s['val']} -> 0x4105={s['pid_0x4105']}"
            )
        for c in msd["cokee_custom_writes"][:5]:
            out.append(
                f"    - COKEE_WR L{c['line']} (+{c['ts']}s) item={c['item']} ({c['name']}) "
                f"opt={c['opt']} -> enabled={c['enabled']}"
            )
        for w in msd["g4_menu_warnings"][:5]:
            out.append(f"    - MENU_WARN L{w['line']} (+{w['ts']}s) {w['message']}")

    # 12. Creators' App Net Bridge
    out.append("\n[12] Creators' App Net Bridge")
    has_net = (
        net["bridge_ready"]
        or net["get_mac_count"] > 0
        or net["get_bssid_count"] > 0
        or bool(net["ptp_spoof_hooks"])
        or net["ptp_spoof_hits"] > 0
        or bool(net["ble_spoof_hooks"])
        or net["ble_spoof_hits"] > 0
        or bool(net["warnings"])
    )
    if not has_net:
        out.append("  No Creators' App net bridge events observed.")
    else:
        out.append(
            f"  Bridge ready: {net['bridge_ready']} (ifname_fn={net['ifname_fn']}) | "
            f"Status: {net['status']} | fallback_used={net['used_fallback_mac']}"
        )
        out.append(
            f"  GetMacAddress: {net['get_mac_count']} (resolved={net['get_mac_resolved_count']}, "
            f"fallback={net['get_mac_fallback_count']}, last={net['get_mac_last']!r}) | "
            f"GetBSSID: {net['get_bssid_count']} (resolved={net['get_bssid_resolved_count']}, "
            f"fallback={net['get_bssid_fallback_count']}, last={net['get_bssid_last']!r})"
        )
        if net["ptp_spoof_hooks"] or net["ptp_spoof_hits"] > 0:
            hooks_txt = ", ".join(net["ptp_spoof_hooks"]) if net["ptp_spoof_hooks"] else "none"
            out.append(
                f"  USB PTP/MTP Spoof (ZV-1M2): hooks=[{hooks_txt}] | hits={net['ptp_spoof_hits']}"
            )
        if net["ble_spoof_hooks"] or net["ble_spoof_hits"] > 0:
            bhooks_txt = ", ".join(net["ble_spoof_hooks"]) if net["ble_spoof_hooks"] else "none"
            out.append(
                f"  BLE 0x012D Adv Spoof (U0): hooks=[{bhooks_txt}] | hits={net['ble_spoof_hits']}"
            )
        if net["resolved_macs"]:
            out.append(f"  Resolved MACs: {', '.join(net['resolved_macs'])}")
        for w in net["warnings"][:5]:
            out.append(f"    - NET_WARN L{w['line']} (+{w['ts']}s) {w['message']}")

    # 13. NTSC/PAL Selector
    out.append("\n[13] NTSC/PAL Selector")
    if not ntsc["applied"]:
        out.append("  No ntsc_pal_selector_dst override observed.")
    else:
        out.append(
            f"  Applied: {ntsc['applied']} (count={ntsc['count']}, "
            f"bkid={ntsc['last_bkid']}, val={ntsc['last_val']})"
        )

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
        help=(
            "Exit with code 2 if crashes, hangs, stalls, SDF errors, touch OOB, "
            "recording/playback errors, or Backup KV warnings are found"
        ),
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
        rec = report["recording"]
        pb = report["playback"]
        kv = report["backup_kv"]
        has_issue = (
            report["crashes"]["count"] > 0
            or len(report["wbi"]["stalls"]) > 0
            or report["sdf"]["error_count"] > 0
            or report["sdf"]["unmatched_tx_count"] > 0
            or len(report["mpr_avbbc"]["mpr_hangs"]) > 0
            or len(report["mpr_avbbc"]["avbbc_hangs"]) > 0
            or report["touch"]["oob_count"] > 0
            or len(rec["notify_rec_errors"]) > 0
            or rec["fsys_combine"]["fail_count"] > 0
            or rec["dmac"]["error_count"] > 0
            or rec["xavcs_blog"]["warning_count"] > 0
            or rec["avbbc_0x210"]["unmatched_tx"] > 0
            or len(rec["avbbc_0x210"]["nonzero_rc"]) > 0
            or len(rec["rec_nonzero_rc"]) > 0
            or pb["missing_avbbc_receipt_sessions"] > 0
            or pb["freeze_frame_suspected"]
            or pb["avbbc_0x220"]["unmatched_tx"] > 0
            or len(pb["avbbc_0x220"]["nonzero_rc"]) > 0
            or len(pb["pb_nonzero_rc"]) > 0
            or kv["write_errors"] > 0
            or len(kv["warnings"]) > 0
        )
        return 2 if has_issue else 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
