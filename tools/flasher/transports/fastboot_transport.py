"""有线 Fastboot 传输：复用 ``tools/flash/toolkit_session.py`` 的客户端。

设计要点：

* 对 ``toolkit_session`` / ``usb`` / ``serial`` 全部惰性导入，导入本模块本身
  不需要驱动或硬件。
* 常规刷写只允许 ``nflasha15``；``nflasha5``（0x2C000 / WBI1）只允许通过
  :meth:`FastbootTransport.restore_wbi` 或
  :meth:`FastbootTransport.restore_factory(..., write_wbi=True)` 写入 512 B 头。
* 写后默认回读校验（``fetch:`` + SHA-256），失败时回滚进度断点。
* 支持可注入的 ``client_factory``，便于离线单测。
"""

from __future__ import annotations

import hashlib
import importlib
import json
import os
import re
import struct
import sys
import threading
import time
from pathlib import Path
from typing import Any

try:  # pragma: no cover - 包导入
    from .. import safety
    from ..image_audit import SPARSE_SLICE_BYTES, estimate_write_seconds, human_size, parse_ext2_superblock, require_image
    from ..models import DeviceProbeResult, WbiStatus
    from . import (
        BLOCK_ACTIVE,
        BLOCK_PENDING,
        BLOCK_VERIFIED,
        BLOCK_WRITTEN,
        atomic_write_json,
        block_cells,
        check_cancel,
        estimate_speed,
        fmt_mbps,
        resume_offsets,
        report,
        report_log,
        verify_skipped_ranges,
    )
except ImportError:  # pragma: no cover - tools/flasher 直接进 sys.path
    import safety  # type: ignore
    from image_audit import SPARSE_SLICE_BYTES, estimate_write_seconds, human_size, parse_ext2_superblock, require_image  # type: ignore
    from models import DeviceProbeResult, WbiStatus  # type: ignore
    from transports import (  # type: ignore
        BLOCK_ACTIVE,
        BLOCK_PENDING,
        BLOCK_VERIFIED,
        BLOCK_WRITTEN,
        atomic_write_json,
        block_cells,
        check_cancel,
        estimate_speed,
        fmt_mbps,
        resume_offsets,
        report,
        report_log,
        verify_skipped_ranges,
    )

_TOOLS_DIR = Path(__file__).resolve().parents[2]
_FLASH_DIR = _TOOLS_DIR / "flash"
_REPO_ROOT_DEFAULT = Path(__file__).resolve().parents[3]

_TOOLKIT = None
_INJECT = None

FASTBOOT_PARTITION = safety.FLASH_PARTITION
WBI_PARTITION = safety.WBI_PARTITION

#: Sony / Fastboot / 通用 USB VID。
FASTBOOT_VIDS = {0x0FCE: "Sony", 0x18D1: "Google", 0x0483: "STMicro"}
_FASTBOOT_PRODUCT_HINTS = ("fastboot", "android")

#: Pico 串口固件（``zve10_uart_od``）协议。
PICO_VID = 0x2E8A
PICO_DEFAULT_VERSION = b"zve10_uart_od 15"
PICO_PROTOCOL_VERSION = 0x8CB102DC
PICO_LOAD_ADDR = 0xFE020000
PICO_ENTRY_ADDR = 0xFE020001
PICO_RECORD_CHUNK = 4084
PICO_CMD_VERSION = 1
PICO_CMD_RESET = 2
PICO_CMD_DRIVE = 3
PICO_CMD_RECORD = 4
PICO_CMD_STATUS = 9
PICO_RECORD_GAP_DEFAULT = 0.002
PICO_RESET_SETTLE_SEC = 0.10

#: FAT 卷（相机 rootfs）布局，参考 ``tools/flash/extract_fat_logs.py``。
FAT_LOG_PARTITIONS = (
    {"partition": "nflasha11", "mount": "/log", "lba_start": 0x5C000},
    {"partition": "nflasha2", "mount": "/setting", "lba_start": 0x04000},
    {"partition": "nflasha10", "mount": "/tmp", "lba_start": 0x56000},
)
MAX_FAT_FILES = 200
MAX_FAT_FILE_BYTES = 32 * 1024 * 1024
MAX_FAT_DEPTH = 3


# ---------------------------------------------------------------------------
# 惰性导入
# ---------------------------------------------------------------------------


def _toolkit():
    """延迟导入 ``toolkit_session``（其模块级 import 需要 pyusb）。"""

    global _TOOLKIT
    if _TOOLKIT is not None:
        return _TOOLKIT
    if str(_FLASH_DIR) not in sys.path:
        sys.path.insert(0, str(_FLASH_DIR))
    _TOOLKIT = importlib.import_module("toolkit_session")
    return _TOOLKIT


def _inject_module():
    global _INJECT
    if _INJECT is not None:
        return _INJECT
    hardware = _FLASH_DIR / "hardware"
    if str(hardware) not in sys.path:
        sys.path.insert(0, str(hardware))
    _INJECT = importlib.import_module("inject_payload")
    return _INJECT


def _max_slice_bytes() -> int:
    try:
        return int(getattr(_toolkit(), "MAX_RAW_BYTES_PER_SLICE", 255 * 4096))
    except Exception:  # pragma: no cover - 无 SDK 时退化为保守值
        return 255 * 4096


# ---------------------------------------------------------------------------
# 通用小工具
# ---------------------------------------------------------------------------


def _u16(buf: bytes, offset: int) -> int:
    return struct.unpack_from("<H", buf, offset)[0]


def _u32(buf: bytes, offset: int) -> int:
    return struct.unpack_from("<I", buf, offset)[0]


def _safe_int(value: Any, default: int = 0) -> int:
    try:
        return int(value)
    except (TypeError, ValueError):
        return default


def _read_at(path: Path, offset: int, length: int) -> bytes:
    with open(path, "rb") as handle:
        handle.seek(offset)
        data = handle.read(length)
    if len(data) != length:
        raise RuntimeError(
            f"读取镜像失败: {path} @ 0x{offset:X} 期望 {length:,} B，实际 {len(data):,} B"
        )
    return data


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


# ---------------------------------------------------------------------------
# USB / 串口探测
# ---------------------------------------------------------------------------


def list_serial_ports() -> list[dict]:
    """列出串口（Pico 用）。无 ``pyserial`` 时返回空列表。"""

    try:
        from serial.tools import list_ports  # type: ignore
    except Exception:
        return []

    ports: list[dict] = []
    try:
        infos = list_ports.comports()
    except Exception:  # pragma: no cover - 驱动异常不能拖垮服务
        return ports
    for info in infos:
        description = str(getattr(info, "description", "") or "")
        hwid = str(getattr(info, "hwid", "") or "")
        vid = _safe_int(getattr(info, "vid", 0) or 0)
        pid = _safe_int(getattr(info, "pid", 0) or 0)
        lower = f"{description} {hwid}".lower()
        dev_name = str(getattr(info, "device", "") or "")
        is_pico = bool(vid == PICO_VID or "pico" in lower or "2e8a" in hwid.lower())
        ports.append(
            {
                "port": dev_name,
                "device": dev_name,
                "description": description,
                "hwid": hwid,
                "vid": vid or None,
                "pid": pid or None,
                "serial_number": getattr(info, "serial_number", None),
                "is_pico_candidate": is_pico,
                "is_pico": is_pico,
            }
        )
    return ports


def probe_fastboot_usb_present() -> dict:
    """是否存在处于 Fastboot 模式的 USB 设备（无 pyusb 时安全降级）。"""

    info: dict[str, Any] = {
        "present": False,
        "vid": None,
        "pid": None,
        "vendor": "",
        "product": "",
        "manufacturer": "",
        "serial": "",
        "backend_ok": False,
        "error": None,
    }
    try:
        import usb.core  # type: ignore
    except Exception as exc:
        info["error"] = f"pyusb 不可用: {type(exc).__name__}: {exc}"
        return info

    backend = None
    try:
        import libusb_package  # type: ignore

        backend = libusb_package.get_libusb1_backend()
    except Exception:
        backend = None

    try:
        devices = list(usb.core.find(find_all=True, backend=backend) or [])
        info["backend_ok"] = True
    except Exception as exc:
        info["error"] = f"USB 枚举失败: {type(exc).__name__}: {exc}"
        return info

    for device in devices:
        vid = _safe_int(getattr(device, "idVendor", 0))
        pid = _safe_int(getattr(device, "idProduct", 0))
        if not vid:
            continue
        try:
            product = str(getattr(device, "product", "") or "")
        except Exception:
            product = ""
        try:
            manufacturer = str(getattr(device, "manufacturer", "") or "")
        except Exception:
            manufacturer = ""
        lower_product = product.lower()
        is_fastboot = (vid == 0x18D1 and pid == 0x4EE0) or (
            vid in FASTBOOT_VIDS
            and (
                vid == 0x0FCE
                or any(hint in lower_product for hint in _FASTBOOT_PRODUCT_HINTS)
                or manufacturer.lower().startswith("sony")
            )
        )
        if not is_fastboot:
            continue
        try:
            serial = str(getattr(device, "serial_number", "") or "")
        except Exception:
            serial = ""
        info.update(
            {
                "present": True,
                "vid": vid,
                "pid": pid,
                "vendor": FASTBOOT_VIDS.get(vid, "Sony"),
                "product": product,
                "manufacturer": manufacturer,
                "serial": serial,
            }
        )
        break
    return info


# ---------------------------------------------------------------------------
# Pico 注入
# ---------------------------------------------------------------------------


def _crc32(data: bytes) -> int:
    import zlib

    return zlib.crc32(data) & 0xFFFFFFFF


def _pico_record(rtype: int, value: int, payload: bytes = b"") -> bytes:
    """单条记录：``<len><type><value>payload<crc32>``（全部小端）。"""

    body = struct.pack("<IHI", 10 + len(payload), rtype & 0xFFFFFFFF, value & 0xFFFFFFFF)
    if payload:
        body += payload
    return body + struct.pack("<I", _crc32(body))


def _pico_records(payload: bytes) -> list[bytes]:
    """生成完整注入序列（版本 → 分块写入 → 跳转 → 版本）。"""

    records = [_pico_record(0x0000, PICO_PROTOCOL_VERSION)]
    for offset in range(0, len(payload), PICO_RECORD_CHUNK):
        chunk = payload[offset : offset + PICO_RECORD_CHUNK]
        records.append(_pico_record(0x0001, PICO_LOAD_ADDR + offset, chunk))
    records.append(_pico_record(0xFFFF, PICO_ENTRY_ADDR))
    records.append(_pico_record(0x0000, PICO_PROTOCOL_VERSION))
    return records


def _pico_idle(status: dict) -> bool:
    return bool(
        status
        and _safe_int(status.get("mode"), -1) == 0
        and _safe_int(status.get("gpio_function"), -1) == 5
        and not status.get("pull_up")
        and not status.get("pull_down")
        and not status.get("push_pull_build")
        and not status.get("blob_pending")
    )


class _PicoLink:
    """``inspect_pico.Link`` 的等价实现（作为导入失败时的兜底）。"""

    def __init__(self, port: str, baud: int = 115200, timeout: float = 2.0):
        import serial  # type: ignore

        self.serial = serial.Serial(
            port, baud, timeout=timeout, write_timeout=timeout, exclusive=True
        )

    def _read_exact(self, size: int) -> bytes:
        data = b""
        while len(data) < size:
            chunk = self.serial.read(size - len(data))
            if not chunk:
                raise RuntimeError(f"Pico 串口读取超时（期望 {size} B，收到 {len(data)} B）")
            data += chunk
        return data

    def exchange(self, command: int, data: bytes = b"") -> bytes:
        if len(data) > 4096:
            raise RuntimeError(f"Pico 数据包过大: {len(data)} B")
        self.serial.write(bytes([command & 0xFF]) + struct.pack("<H", len(data)) + data)
        self.serial.flush()
        header = self._read_exact(3)
        status = header[0]
        size = struct.unpack_from("<H", header, 1)[0]
        payload = self._read_exact(size) if size else b""
        if status == 0x82:
            raise RuntimeError(f"Pico 返回错误: {payload.decode('utf-8', 'replace')}")
        if status != 0x81:
            raise RuntimeError(f"Pico 响应状态异常: 0x{status:02X}")
        return payload

    def status(self) -> dict:
        raw = self.exchange(PICO_CMD_STATUS)
        if len(raw) != 7:
            raise RuntimeError(f"Pico 状态长度异常: {len(raw)}")
        mode, gpio_function, level, pull_up, pull_down, push_pull, blob = struct.unpack(
            "<BBBBBBB", raw
        )
        return {
            "mode": mode,
            "gpio_function": gpio_function,
            "level": level,
            "pull_up": pull_up,
            "pull_down": pull_down,
            "push_pull_build": push_pull,
            "blob_pending": blob,
        }

    def close(self) -> None:
        try:
            self.serial.close()
        except Exception:  # pragma: no cover
            pass


def _make_pico_link(port: str):
    """优先复用仓库里经过验证的 ``inspect_pico.Link``。"""

    try:
        hardware = _FLASH_DIR / "hardware"
        if str(hardware) not in sys.path:
            sys.path.insert(0, str(hardware))
        module = importlib.import_module("inspect_pico")
        return module.Link(port)
    except ImportError:  # pragma: no cover - 极端裁剪环境
        return _PicoLink(port)


def _default_stage1() -> Path:
    candidates = (
        _FLASH_DIR / "hardware" / "stage1.bin",
        _FLASH_DIR / "toolkit_fastboot" / "prebuilt" / "stage1.bin",
    )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(
        "未找到 stage1.bin（期望 tools/flash/hardware/stage1.bin 或 toolkit_fastboot/prebuilt/stage1.bin）"
    )


def run_pico_inject(
    port: str,
    duration: int | float = 15,
    record_gap: float = PICO_RECORD_GAP_DEFAULT,
    no_reset: bool = False,
    stage1_path: str | Path | None = None,
    reporter: Any = None,
    cancel_event: threading.Event | None = None,
) -> dict:
    """通过 Pico（``zve10_uart_od 15`` 固件）向相机注入 stage1。

    ``duration`` 是总注入时间窗口（秒），期间循环重放记录序列；退出时
    **必须** 把 Pico 释放回空闲态（drive off + status 校验）。
    """

    port_name = str(port or "").strip()
    if not port_name:
        raise ValueError("必须指定 Pico 串口（例如 COM7 或 /dev/ttyACM0）")
    seconds = max(1.0, float(duration))
    gap = max(0.0, float(record_gap))

    stage1 = Path(stage1_path) if stage1_path else _default_stage1()
    if not stage1.is_file():
        raise FileNotFoundError(f"stage1 payload 不存在: {stage1}")
    payload = stage1.read_bytes()
    if not payload:
        raise RuntimeError(f"stage1 payload 为空: {stage1}")

    try:
        inject = _inject_module()
        version = getattr(inject, "VERSION", PICO_DEFAULT_VERSION)
        builder = getattr(inject, "make_records", None)
        records = builder(payload) if callable(builder) else _pico_records(payload)
    except Exception:  # pragma: no cover - 模块异常时使用本地实现
        version = PICO_DEFAULT_VERSION
        records = _pico_records(payload)
    records = [bytes(record) for record in records]

    report_log(
        reporter,
        f"[Pico] 串口 {port_name}，payload {stage1.name}（{human_size(len(payload))}），"
        f"窗口 {seconds:g}s",
    )
    report(reporter, phase="pico", message=f"打开 Pico 串口 {port_name} ...")

    link = _make_pico_link(port_name)
    started = time.monotonic()
    records_sent = 0
    passes = 0
    cancelled = False
    notes: list[str] = []
    firmware = b""

    try:
        firmware = bytes(link.exchange(PICO_CMD_VERSION))
        if firmware.strip() != bytes(version).strip():
            raise RuntimeError(
                "Pico 固件不匹配：需要 "
                f"{version!r}，实际 {firmware!r}（请先烧录 zve10_uart_od 固件）"
            )

        status = link.status()
        checker = getattr(inject, "idle", _pico_idle) if "inject" in locals() else _pico_idle
        try:
            is_idle = bool(checker(status))
        except Exception:  # pragma: no cover
            is_idle = _pico_idle(status)
        if not is_idle:
            raise RuntimeError(
                f"Pico 未处于空闲态（{status}），请断开相机 UART 后重新插拔 Pico"
            )

        link.exchange(PICO_CMD_DRIVE, b"\x01")
        report_log(reporter, "[Pico] 已接管 UART（drive on）")
        if not no_reset:
            link.exchange(PICO_CMD_RESET)
            report_log(reporter, "[Pico] 已发送 GP27 复位脉冲")
        time.sleep(PICO_RESET_SETTLE_SEC)

        deadline = time.monotonic() + seconds
        total_records_expected = len(records) * max(1, int(seconds / max(1e-3, len(records) * gap)))
        while time.monotonic() < deadline:
            pass_started = time.monotonic()
            for record in records:
                if cancel_event is not None and cancel_event.is_set():
                    cancelled = True
                    break
                if reporter is not None:
                    checker_fn = getattr(reporter, "check_cancelled", None)
                    if callable(checker_fn):
                        checker_fn()
                link.exchange(PICO_CMD_RECORD, record)
                records_sent += 1
                if gap > 0:
                    if cancel_event is not None:
                        if cancel_event.wait(gap):
                            cancelled = True
                            break
                    else:
                        time.sleep(gap)
            if cancelled:
                break
            passes += 1
            elapsed = time.monotonic() - started
            percent = min(99.9, elapsed / seconds * 100.0)
            report(
                reporter,
                phase="pico",
                message=f"注入中：{records_sent} 条记录 / {passes} 轮",
                progress_pct=percent,
                done_units=records_sent,
                total_units=max(records_sent, total_records_expected),
            )
            _ = pass_started
    finally:
        released = False
        try:
            link.exchange(PICO_CMD_DRIVE, b"\x00")
            released = True
        except Exception as exc:  # pragma: no cover - 硬件掉线
            notes.append(f"释放 Pico drive 失败: {type(exc).__name__}: {exc}")
        after: dict | None = None
        try:
            after = link.status()
            if not _pico_idle(after):
                notes.append(f"Pico 释放后状态非空闲: {after}")
        except Exception as exc:  # pragma: no cover
            notes.append(f"读取 Pico 释放后状态失败: {type(exc).__name__}: {exc}")
        try:
            closer = getattr(link, "close", None)
            if callable(closer):
                closer()
            else:  # pragma: no cover - inject_payload.Link 形态
                link.serial.close()
        except Exception:  # pragma: no cover
            pass

    elapsed_total = time.monotonic() - started
    if cancelled:
        report(reporter, phase="pico", message="已取消，Pico 已释放")
        raise _cancelled_error()

    report(reporter, phase="pico", message="注入完成", progress_pct=100.0)
    return {
        "transport": "fastboot",
        "mode": "pico_inject",
        "port": port_name,
        "duration": seconds,
        "record_gap": gap,
        "no_reset": bool(no_reset),
        "stage1": str(stage1),
        "payload_size": len(payload),
        "records_per_pass": len(records),
        "passes": passes,
        "records_sent": records_sent,
        "firmware": firmware.decode("latin-1", "replace"),
        "released": released,
        "after_status": after,
        "elapsed_sec": round(elapsed_total, 2),
        "notes": notes,
    }


def _cancelled_error() -> Exception:
    try:
        from ..job_manager import JobCancelled
    except ImportError:  # pragma: no cover
        from job_manager import JobCancelled  # type: ignore

    return JobCancelled("Pico 注入已取消（Pico 已释放回空闲态）")


# ---------------------------------------------------------------------------
# FAT 只读卷（日志提取）
# ---------------------------------------------------------------------------


def _is_log_candidate(name: str) -> bool:
    lower = name.lower()
    if not lower or lower.startswith("."):
        return False
    if lower.endswith((".log", ".txt")):
        return True
    return lower.startswith(("boot", "dmesg", "kernel", "astra", "syslog", "messages"))


def _sanitize_relative(path: str) -> Path:
    parts = []
    for raw in str(path).replace("\\", "/").split("/"):
        clean = re.sub(r'[<>:"|?*\x00-\x1f]', "_", raw).strip(". ")
        if not clean or clean in (".", ".."):
            continue
        parts.append(clean[:120])
    return Path(*parts) if parts else Path("unnamed")


class _FatVolume:
    """极简只读 FAT12/16 读取器（通过 ``fetch_exact`` 按需读取）。"""

    def __init__(self, client, partition: str, mount: str, lba_start: int):
        self.client = client
        self.partition = partition
        self.mount = mount
        self.lba_start = int(lba_start)
        self.boot_sector = bytes(client.fetch_exact(partition, 0, 512))
        if len(self.boot_sector) < 512:
            raise RuntimeError(f"{partition}: 引导扇区读取不完整")
        self.bps = _u16(self.boot_sector, 11)
        if self.bps not in (512, 1024, 2048, 4096):
            self.bps = 512
        self.spc = self.boot_sector[13] or 1
        reserved = _u16(self.boot_sector, 14) or 1
        nfats = self.boot_sector[16] or 1
        root_entries = _u16(self.boot_sector, 17)
        total16 = _u16(self.boot_sector, 19)
        fat16 = _u16(self.boot_sector, 22)
        total32 = _u32(self.boot_sector, 32)
        fat32 = _u32(self.boot_sector, 36)

        self.total_sectors = total16 or total32
        self.spf = fat16 or fat32
        if self.spf <= 0:
            raise RuntimeError(f"{partition}: 不是可识别的 FAT 卷（每 FAT 扇区数=0）")
        self.cluster_bytes = self.bps * self.spc
        self.root_dir_sectors = ((root_entries * 32) + self.bps - 1) // self.bps
        self.fat_offset = reserved * self.bps
        self.root_offset = (reserved + nfats * self.spf) * self.bps
        self.data_offset = self.root_offset + self.root_dir_sectors * self.bps
        self.fat_bytes = min(self.spf * self.bps, 8 * 1024 * 1024)

        data_sectors = max(0, self.total_sectors - (reserved + nfats * self.spf + self.root_dir_sectors))
        clusters = data_sectors // self.spc
        self.bits = 12 if clusters < 4085 else 16
        self._fat_data: bytes | None = None

    # -- FAT -------------------------------------------------------------
    def _fat(self) -> bytes:
        if self._fat_data is None:
            self._fat_data = bytes(
                self.client.fetch_exact(self.partition, self.fat_offset, self.fat_bytes)
            )
        return self._fat_data

    def next_cluster(self, cluster: int) -> int:
        fat = self._fat()
        if cluster < 2:
            return -1
        if self.bits == 12:
            index = cluster + (cluster >> 1)
            if index + 1 >= len(fat):
                return -1
            value = fat[index] | (fat[index + 1] << 8)
            value = (value >> 4) if (cluster & 1) else (value & 0x0FFF)
            return -1 if value >= 0x0FF8 else value
        index = cluster * 2
        if index + 1 >= len(fat):
            return -1
        value = _u16(fat, index)
        return -1 if value >= 0xFFF8 else value

    def chain(self, start: int, limit: int = 200_000) -> list[int]:
        clusters: list[int] = []
        seen: set[int] = set()
        cluster = int(start)
        while 2 <= cluster < 0xFFF0 and len(clusters) < limit and cluster not in seen:
            seen.add(cluster)
            clusters.append(cluster)
            cluster = self.next_cluster(cluster)
        return clusters

    def cluster_offset(self, cluster: int) -> int:
        return self.data_offset + (cluster - 2) * self.cluster_bytes

    def read_clusters(self, clusters: list[int], size: int) -> bytes:
        if size <= 0 or not clusters:
            return b""
        runs: list[list[int]] = []
        for cluster in clusters:
            if runs and cluster == runs[-1][1] + 1:
                runs[-1][1] = cluster
            else:
                runs.append([cluster, cluster])
        chunks: list[bytes] = []
        remaining = size
        for first, last in runs:
            if remaining <= 0:
                break
            want = (last - first + 1) * self.cluster_bytes
            take = min(want, remaining)
            blob = bytes(
                self.client.fetch_exact(self.partition, self.cluster_offset(first), take)
            )
            if len(blob) != take:
                raise RuntimeError(
                    f"{self.partition}: 簇 {first} 读取不完整（{len(blob)} != {take}）"
                )
            chunks.append(blob)
            remaining -= take
        return b"".join(chunks)

    # -- 目录 ------------------------------------------------------------
    def _read_dir_data(self, cluster: int | None) -> bytes:
        if cluster is None or cluster < 2:
            size = self.root_dir_sectors * self.bps
            if size <= 0:
                return b""
            return bytes(self.client.fetch_exact(self.partition, self.root_offset, size))
        chain = self.chain(cluster)
        if not chain:
            return b""
        return self.read_clusters(chain, len(chain) * self.cluster_bytes)

    @staticmethod
    def _lfn_text(entries) -> str:
        raw = b"".join(chunk for _, chunk in sorted(entries, key=lambda item: item[0]))
        return raw.decode("utf-16-le", "ignore").split("\x00")[0]

    def parse_entries(self, data: bytes) -> list[dict]:
        items: list[dict] = []
        lfns: list[tuple[int, bytes]] = []
        for offset in range(0, max(0, len(data) - 31), 32):
            entry = data[offset : offset + 32]
            first = entry[0]
            if first == 0x00:
                break
            if first == 0xE5:
                lfns = []
                continue
            attr = entry[11]
            if attr == 0x0F:
                lfns.append((entry[0] & 0x1F, entry[1:11] + entry[14:26] + entry[28:32]))
                continue
            short_name = entry[0:8].decode("latin-1", "replace").strip()
            short_ext = entry[8:11].decode("latin-1", "replace").strip()
            short = short_name + (f".{short_ext}" if short_ext else "")
            if short in (".", ".."):
                lfns = []
                continue
            long_name = self._lfn_text(lfns) if lfns else short
            lfns = []
            cluster = (_u16(entry, 20) << 16) | _u16(entry, 26)
            items.append(
                {
                    "name": long_name or short,
                    "cluster": cluster,
                    "size": _u32(entry, 28),
                    "attr": attr,
                    "dir": bool(attr & 0x10),
                }
            )
        return items

    def walk(self, max_files: int = MAX_FAT_FILES, max_depth: int = MAX_FAT_DEPTH) -> list[dict]:
        files: list[dict] = []
        queue: list[tuple[str, int | None, int]] = [("", None, 0)]
        visited: set[int] = set()
        while queue:
            rel, cluster, depth = queue.pop(0)
            if cluster is not None:
                if cluster in visited:
                    continue
                visited.add(cluster)
            try:
                data = self._read_dir_data(cluster)
            except Exception:
                continue
            for item in self.parse_entries(data):
                path = f"{rel}/{item['name']}" if rel else item["name"]
                if item["dir"]:
                    if depth < max_depth and item["cluster"] >= 2:
                        queue.append((path, item["cluster"], depth + 1))
                    continue
                files.append({**item, "path": path})
                if len(files) >= max_files:
                    return files
        return files

    def read_file(self, item: dict) -> bytes:
        size = _safe_int(item.get("size"))
        if size <= 0:
            return b""
        if size > MAX_FAT_FILE_BYTES:
            raise RuntimeError(f"{item.get('path')}: 文件过大（{size:,} B）")
        chain = self.chain(item.get("cluster", 0), limit=max(2, size // self.cluster_bytes + 2))
        if len(chain) * self.cluster_bytes < size:
            raise RuntimeError(f"{item.get('path')}: 簇链不完整（{len(chain)} 簇 < {size} B）")
        return self.read_clusters(chain, size)


def _analyze_boot_log(path: Path) -> dict | None:
    """调用 ``tools/diag/analyze_boot_log.py``（缺失时返回 None）。"""

    try:
        diag_dir = _TOOLS_DIR / "diag"
        if str(diag_dir) not in sys.path:
            sys.path.insert(0, str(diag_dir))
        module = importlib.import_module("analyze_boot_log")
        report_data = module.analyze_file(str(path))
        text = ""
        formatter = getattr(module, "format_report", None)
        if callable(formatter):
            try:
                text = str(formatter(report_data))
            except Exception:
                text = ""
        return {"report": report_data, "text": text}
    except Exception as exc:  # noqa: BLE001 - 分析失败不影响日志落盘
        return {"error": f"{type(exc).__name__}: {exc}"}


# ---------------------------------------------------------------------------
# FastbootTransport
# ---------------------------------------------------------------------------


class FastbootTransport:
    """基于 ``ToolkitFastbootClient`` 的刷写通道。"""

    transport = "fastboot"

    def __init__(
        self,
        repo_root: str | Path | None = None,
        client_factory: Any = None,
    ) -> None:
        self.repo_root = (
            Path(repo_root).resolve() if repo_root else _REPO_ROOT_DEFAULT.resolve()
        )
        self._client_factory = client_factory
        self._client = None
        self._lock = threading.RLock()
        self.cache_dir = self.repo_root / "build_out" / ".flasher_cache"
        self.progress_dir = self.cache_dir / "progress"
        self.backup_dir = self.repo_root / "firmware" / "backup"

    # -- 连接 ------------------------------------------------------------
    def _get_client(self, retries: int = 1, timeout: float = 60.0):
        with self._lock:
            if self._client is not None:
                return self._client
            last_error: Exception | None = None
            for attempt in range(max(1, retries)):
                try:
                    if self._client_factory is not None:
                        client = self._client_factory(repo_root=self.repo_root)
                    else:
                        client = _toolkit().ToolkitFastbootClient()
                    connector = getattr(client, "connect", None)
                    if callable(connector):
                        connector(timeout=timeout)
                    self._client = client
                    return client
                except Exception as exc:  # noqa: BLE001 - 连接失败需重试
                    last_error = exc
                    if attempt + 1 < retries:
                        time.sleep(1.0)
            raise RuntimeError(f"连接 Fastboot 失败: {type(last_error).__name__}: {last_error}")

    def close(self) -> None:
        with self._lock:
            client = self._client
            self._client = None
        if client is not None:
            closer = getattr(client, "close", None)
            if callable(closer):
                try:
                    closer()
                except Exception:  # pragma: no cover
                    pass

    # -- 分区 / 状态 ------------------------------------------------------
    def _partition_map(self, client) -> dict[str, dict]:
        getter = getattr(client, "get_partitions", None)
        if not callable(getter):
            return {}
        raw = getter()
        partitions: dict[str, dict] = {}
        for name, value in dict(raw or {}).items():
            if isinstance(value, (tuple, list)) and len(value) >= 2:
                start = _safe_int(value[0])
                size = _safe_int(value[1])
                dev = _safe_int(value[2]) if len(value) > 2 else None
                partitions[str(name)] = {
                    "start_bytes": start,
                    "start_lba": start // safety.SECTOR_SIZE,
                    "size_bytes": size,
                    "dev": dev,
                }
            elif isinstance(value, int):
                partitions[str(name)] = {
                    "start_bytes": None,
                    "start_lba": None,
                    "size_bytes": int(value),
                    "dev": None,
                }
        return partitions

    def _getvar(self, client, name: str, default: str = "") -> str:
        getter = getattr(client, "getvar", None)
        if not callable(getter):
            return default
        try:
            value = getter(name)
        except Exception:
            return default
        if value is None:
            return default
        if isinstance(value, bytes):
            return value.decode("utf-8", "replace")
        return str(value)

    def _factory_wbi_header(self) -> bytes | None:
        path = self.backup_dir / "nflasha5.bin"
        if not path.is_file():
            return None
        try:
            with open(path, "rb") as handle:
                return handle.read(safety.WBI_HEADER_SIZE)
        except OSError:
            return None

    def _read_wbi(self, client) -> WbiStatus:
        head = bytes(client.fetch_exact(WBI_PARTITION, 0, safety.WBI_HEADER_SIZE))
        factory = self._factory_wbi_header()
        magic = head[:4].decode("latin-1", "replace")
        return WbiStatus(
            present=len(head) == safety.WBI_HEADER_SIZE and magic == "WBI1",
            magic_ascii=magic,
            head_hex=head[:64].hex(),
            nonzero_bytes=sum(1 for byte in head if byte),
            matches_factory=(head == factory[: len(head)]) if factory else None,
        )

    def probe(self, timeout: float = 15.0) -> DeviceProbeResult:
        result = DeviceProbeResult(transport="fastboot", connected=False, address="usb")
        try:
            client = self._get_client(timeout=timeout)
        except Exception as exc:  # noqa: BLE001 - 探测失败要可读
            result.error = f"{type(exc).__name__}: {exc}"
            result.notes.append("请确认相机处于 Fastboot 模式，且已安装 libusb / WinUSB 驱动")
            return result

        result.connected = True
        identity = getattr(client, "identity", None)
        result.identity = (
            identity.decode("utf-8", "replace") if isinstance(identity, bytes) else str(identity or "fastboot")
        )
        notes: list[str] = []

        try:
            result.partitions = self._partition_map(client)
        except Exception as exc:
            notes.append(f"读取分区表失败: {type(exc).__name__}: {exc}")

        a15 = result.partitions.get(FASTBOOT_PARTITION)
        if a15:
            if a15.get("size_bytes") == safety.EXPECTED_A15_SIZE:
                notes.append("nflasha15 尺寸正常（314,572,800 B）")
            else:
                notes.append(
                    f"nflasha15 尺寸异常: {_safe_int(a15.get('size_bytes')):,} B"
                    f"（期望 {safety.EXPECTED_A15_SIZE:,} B）"
                )
            if a15.get("start_lba") == safety.PARTITION_A15_START_LBA:
                notes.append(f"nflasha15 起始 LBA 正确（0x{safety.PARTITION_A15_START_LBA:X}）")
            elif a15.get("start_lba") is not None:
                notes.append(f"nflasha15 起始 LBA 异常: 0x{a15['start_lba']:X}")
        else:
            notes.append("分区表中缺少 nflasha15")

        try:
            head = bytes(client.fetch_exact(FASTBOOT_PARTITION, 0, 4096))
            result.superblock = parse_ext2_superblock(head)
            if result.superblock.valid_ext2:
                notes.append(
                    f"ext2 超级块有效：{result.superblock.blocks_count:,} 块 × "
                    f"{result.superblock.block_size} B"
                )
            else:
                notes.append(f"ext2 超级块无效（magic=0x{result.superblock.magic:04X}）")
        except Exception as exc:
            notes.append(f"读取 ext2 超级块失败: {type(exc).__name__}: {exc}")

        try:
            result.wbi = self._read_wbi(client)
            if result.wbi.present:
                notes.append(
                    f"WBI1 存在（magic={result.wbi.magic_ascii!r}，非零 {result.wbi.nonzero_bytes}/512 B）"
                )
            else:
                notes.append(f"未识别到有效的 WBI1 头（非零 {result.wbi.nonzero_bytes}/512 B），请核实本机备份")
        except Exception as exc:
            notes.append(f"读取 WBI1 失败: {type(exc).__name__}: {exc}")

        product = self._getvar(client, "product")
        version = self._getvar(client, "version")
        if product or version:
            notes.append(f"Bootloader: product={product or '?'} version={version or '?'}")
        max_download = self._getvar(client, "max-download-size")
        if max_download:
            notes.append(f"max-download-size={max_download}")

        notes.append("fastboot 通道无法读取 /setting/astra/fail_v2，请改用 Wi-Fi 或 USB 通道确认")
        result.notes = notes
        return result

    # -- 刷写 ------------------------------------------------------------
    def _progress_path(self, image_sha: str) -> Path:
        return self.progress_dir / f"fastboot_{FASTBOOT_PARTITION}_{image_sha[:16]}.json"

    def _save_progress(
        self,
        path: Path,
        image: Path,
        image_sha: str,
        size: int,
        completed: set[int],
        plan_id: str,
    ) -> None:
        atomic_write_json(
            path,
            {
                "engine": "fastboot_sparse",
                "plan_id": plan_id,
                "partition": FASTBOOT_PARTITION,
                "image": str(image),
                "image_sha256": image_sha,
                "size_bytes": size,
                "completed_offsets": sorted(completed),
                "updated_at": time.time(),
            },
        )

    def flash_image(
        self,
        image_path: str | Path,
        *,
        diff_from: str | Path | None = None,
        chunk_kb: int = 256,
        verify: bool = True,
        dry_run: bool = False,
        reset_progress: bool = False,
        expected_sha256: str = "",
        reporter: Any = None,
        cancel_event: threading.Event | None = None,
    ) -> dict:
        image = Path(image_path)
        if not image.is_file():
            raise FileNotFoundError(f"镜像不存在: {image}")

        chunk = int(chunk_kb) * 1024
        if chunk <= 0 or chunk % safety.SPARSE_BLK != 0:
            raise ValueError(f"chunk_kb 必须是 {safety.SPARSE_BLK // 1024} KiB 的整数倍: {chunk_kb}")
        size = image.stat().st_size
        safety.assert_valid_image_size(size, chunk_size=chunk)

        check_cancel(cancel_event, reporter)
        report(reporter, phase="prepare", message="核对镜像与 SHA-256 ...")
        image_sha = require_image(image, self.cache_dir, expected_sha256).sha256

        base = Path(diff_from) if diff_from else None
        if base is not None:
            if not base.is_file():
                raise FileNotFoundError(f"差分基准镜像不存在: {base}")
            if base.stat().st_size != size:
                raise ValueError(
                    f"差分基准尺寸不一致: {base.stat().st_size:,} B != {size:,} B"
                )
            ranges = _diff_ranges(image, base, chunk)
            mode = "diff"
        else:
            ranges = [(0, size)]
            mode = "full"

        max_slice = SPARSE_SLICE_BYTES if dry_run else _max_slice_bytes()
        slices = _split_ranges(ranges, max_slice)
        plan_id = hashlib.sha256(json.dumps(slices).encode("ascii")).hexdigest()
        total_units = len(slices)
        total_bytes_all = sum(length for _, length in slices)

        progress_path = self._progress_path(image_sha)
        completed = set() if reset_progress else resume_offsets(
            progress_path, engine="fastboot_sparse", partition=FASTBOOT_PARTITION,
            image_sha256=image_sha, size_bytes=size, plan_id=plan_id,
        )
        completed.intersection_update(offset for offset, _ in slices)
        pending = [(offset, length) for offset, length in slices if offset not in completed]
        pending_bytes = sum(length for _, length in pending)

        if dry_run:
            return {
                "transport": "fastboot",
                "mode": mode,
                "dry_run": True,
                "partition": FASTBOOT_PARTITION,
                "image": str(image),
                "image_sha256": image_sha,
                "size_bytes": size,
                "chunk_bytes": chunk,
                "total_slices": total_units,
                "pending_slices": len(pending),
                "changed_bytes": total_bytes_all,
                "pending_bytes": pending_bytes,
                "progress_file": str(progress_path),
                "resumed_slices": total_units - len(pending),
                "estimate_sec": estimate_write_seconds("fastboot", pending_bytes, len(pending)),
            }

        if not slices:
            raise safety.SafetyViolationError("目标和基准没有差异，无需刷写")
        check_cancel(cancel_event, reporter)
        client = self._get_client()
        notes: list[str] = []
        try:
            partitions = self._partition_map(client)
        except Exception as exc:
            raise safety.SafetyViolationError(f"无法读取分区表，拒绝写入: {exc}") from exc
        info = partitions.get(FASTBOOT_PARTITION, {})
        if info.get("start_bytes") != safety.PARTITION_A15_START_LBA * safety.SECTOR_SIZE:
            raise safety.SafetyViolationError("无法确认 nflasha15 起始 LBA 为 0x16C000，拒绝写入")
        safety.assert_partition_writable(FASTBOOT_PARTITION, start_lba=info["start_lba"])
        if info.get("size_bytes") != size:
            raise safety.SafetyViolationError("nflasha15 分区尺寸与镜像不一致，拒绝写入")
        if verify and not callable(getattr(client, "fetch_sha256", None)):
            raise safety.SafetyViolationError("当前设备不支持写后回读校验，拒绝写入")
        verify_skipped_ranges(
            image, pending, lambda pos, n: client.fetch_exact(FASTBOOT_PARTITION, pos, n),
            reporter, cancel_event,
        )

        report_log(
            reporter,
            f"[*] Fastboot {mode} 刷写 {image.name} → {FASTBOOT_PARTITION}，"
            f"{total_units} 个 sparse 分片（{human_size(total_bytes_all)}）",
        )
        if completed:
            report_log(reporter, f"[*] 断点续传：已完成 {total_units - len(pending)}/{total_units} 个分片")

        states: list[int] = []
        for offset, _length in slices:
            if offset in completed:
                states.append(BLOCK_VERIFIED if verify else BLOCK_WRITTEN)
            else:
                states.append(BLOCK_PENDING)

        started = time.monotonic()
        written_bytes = 0
        done_units = total_units - len(pending)

        for index, (offset, length) in enumerate(slices):
            if offset in completed:
                continue
            check_cancel(cancel_event, reporter)
            states[index] = BLOCK_ACTIVE
            report(
                reporter,
                phase="flash",
                message=f"写入分片 {done_units + 1}/{total_units} @ 0x{offset:08X}",
                done_units=done_units,
                total_units=total_units,
                bytes_done=written_bytes,
                bytes_total=pending_bytes,
                block_states=block_cells(states),
            )
            blob = _read_at(image, offset, length)
            flash = getattr(client, "flash_sparse_slices", None)
            if not callable(flash):
                raise RuntimeError("Fastboot 客户端缺少 flash_sparse_slices()")
            flash(FASTBOOT_PARTITION, size, [(offset, blob)])

            written_bytes += length
            done_units += 1
            states[index] = BLOCK_WRITTEN
            completed.add(offset)
            self._save_progress(progress_path, image, image_sha, size, completed, plan_id)

            elapsed = max(1e-6, time.monotonic() - started)
            speed = estimate_speed(written_bytes, elapsed)
            eta = (pending_bytes - written_bytes) / (speed * 1024 * 1024) if speed > 0 else 0.0
            report(
                reporter,
                phase="flash",
                message=f"已写入 {human_size(written_bytes)} / {human_size(pending_bytes)}（{fmt_mbps(speed)}）",
                done_units=done_units,
                total_units=total_units,
                bytes_done=written_bytes,
                bytes_total=pending_bytes,
                speed_mbps=round(speed, 3),
                eta_sec=round(max(0.0, eta), 1),
                block_states=block_cells(states),
            )

        verified_sha: str | None = None
        if verify:
            check_cancel(cancel_event, reporter)
            report(reporter, phase="verify", message="回读校验 nflasha15（fetch: SHA-256）...")
            fetch_sha = getattr(client, "fetch_sha256", None)
            if not callable(fetch_sha):
                raise RuntimeError("Fastboot 客户端缺少 fetch_sha256()，无法执行写后校验")
            def on_readback(done: int, total: int) -> None:
                # fetch_sha256 在每次完整读取一个批次后回调；最后一批仍应完成摘要比对。
                if done < total:
                    check_cancel(cancel_event, reporter)
                report(reporter, phase="verify", message=f"回读校验 {human_size(done)} / {human_size(total)}")

            verified_sha = str(fetch_sha(FASTBOOT_PARTITION, size, progress_cb=on_readback)).strip().lower()
            if verified_sha != image_sha.lower():
                self._rollback_progress(progress_path)
                raise RuntimeError(
                    "写后回读校验失败: 远端 SHA-256 "
                    f"{verified_sha} != 镜像 {image_sha}；已回滚进度断点，"
                    "请重新执行全量刷写"
                )
            states = [BLOCK_VERIFIED] * len(states)
            report(reporter, phase="verify", message="回读校验通过", block_states=block_cells(states))
            # 校验通过后清除进度断点
            try:
                if progress_path.exists():
                    progress_path.unlink()
            except OSError:  # pragma: no cover
                pass
        else:
            notes.append("已按请求跳过写后回读校验（存在风险）")
            report_log(reporter, "[!] 已跳过写后校验")

        elapsed_total = time.monotonic() - started
        report(reporter, phase="done", message="刷写完成", progress_pct=100.0)
        return {
            "transport": "fastboot",
            "mode": mode,
            "partition": FASTBOOT_PARTITION,
            "image": str(image),
            "image_sha256": image_sha,
            "verified_sha256": verified_sha,
            "verify": bool(verify),
            "size_bytes": size,
            "bytes_written": written_bytes,
            "slices_total": total_units,
            "slices_written": len(pending),
            "slices_resumed": total_units - len(pending),
            "speed_mbps": round(estimate_speed(written_bytes, elapsed_total), 3),
            "duration_sec": round(elapsed_total, 1),
            "resumed": (total_units - len(pending)) > 0,
            "block_states": block_cells(states),
            "notes": notes,
        }

    def _rollback_progress(self, path: Path) -> int:
        """校验失败：删除断点，下一次全量重写。"""

        removed = 0
        if path.exists():
            try:
                removed = len(resume_offsets(path))
            except Exception:
                removed = 0
            try:
                path.unlink()
            except OSError:  # pragma: no cover
                pass
        return removed

    # -- 备份 ------------------------------------------------------------
    def _dump_partition(
        self,
        client,
        partition: str,
        target: Path,
        size: int,
        reporter: Any = None,
        cancel_event: threading.Event | None = None,
    ) -> dict:
        target.parent.mkdir(parents=True, exist_ok=True)
        temporary = target.with_name(target.name + ".part")
        digest = hashlib.sha256()
        done = 0
        started = time.monotonic()
        chunk = 4 * 1024 * 1024
        with open(temporary, "wb") as handle:
            offset = 0
            while offset < size:
                check_cancel(cancel_event, reporter)
                length = min(chunk, size - offset)
                blob = bytes(client.fetch_exact(partition, offset, length))
                if len(blob) != length:
                    raise RuntimeError(
                        f"{partition} 回读长度异常: {len(blob)} != {length} @ 0x{offset:X}"
                    )
                handle.write(blob)
                digest.update(blob)
                offset += length
                done += length
                elapsed = max(1e-6, time.monotonic() - started)
                speed = estimate_speed(done, elapsed)
                eta = (size - done) / (speed * 1024 * 1024) if speed > 0 else 0.0
                report(
                    reporter,
                    phase="backup",
                    message=f"备份 {partition}: {human_size(done)} / {human_size(size)}",
                    bytes_done=done,
                    bytes_total=size,
                    speed_mbps=round(speed, 3),
                    eta_sec=round(max(0.0, eta), 1),
                )
        os.replace(temporary, target)
        return {
            "partition": partition,
            "path": str(target),
            "size_bytes": done,
            "sha256": digest.hexdigest(),
        }

    def backup_partitions(
        self,
        output_dir: str | Path,
        *,
        include_wbi: bool = True,
        reporter: Any = None,
        cancel_event: threading.Event | None = None,
    ) -> dict:
        client = self._get_client()
        out = Path(output_dir)
        out.mkdir(parents=True, exist_ok=True)
        try:
            partitions = self._partition_map(client)
        except Exception:
            partitions = {}

        a15 = partitions.get(FASTBOOT_PARTITION) or {}
        size = _safe_int(a15.get("size_bytes")) or safety.EXPECTED_A15_SIZE
        if size != safety.EXPECTED_A15_SIZE:
            raise RuntimeError(
                f"nflasha15 分区尺寸异常: {size:,} B（期望 {safety.EXPECTED_A15_SIZE:,} B）"
            )

        report_log(reporter, f"[*] 备份 nflasha15（{human_size(size)}）→ {out}")
        dumped = [self._dump_partition(client, FASTBOOT_PARTITION, out / "nflasha15.bin", size, reporter, cancel_event)]

        if include_wbi:
            wbi = partitions.get(WBI_PARTITION) or {}
            wbi_start = wbi.get("start_lba")
            if wbi_start is not None and int(wbi_start) != safety.FORBIDDEN_SECTOR_WBI:
                raise RuntimeError(
                    f"nflasha5 起始 LBA 0x{int(wbi_start):X} 与 WBI1 扇区 "
                    f"0x{safety.FORBIDDEN_SECTOR_WBI:X} 不符，拒绝备份以免取错分区"
                )
            wbi_size = _safe_int(wbi.get("size_bytes")) or safety.WBI_HEADER_SIZE
            report_log(reporter, f"[*] 备份 nflasha5（WBI1，{human_size(wbi_size)}）")
            dumped.append(
                self._dump_partition(
                    client, WBI_PARTITION, out / "nflasha5.bin", wbi_size, reporter, cancel_event
                )
            )

        manifest = {
            "transport": "fastboot",
            "created_at": time.time(),
            "output_dir": str(out),
            "partitions": dumped,
            "include_wbi": bool(include_wbi),
        }
        atomic_write_json(out / "backup_metadata.json", manifest)
        report(reporter, phase="done", message="备份完成", progress_pct=100.0)
        return manifest

    # -- WBI1 / 原厂恢复 --------------------------------------------------
    def _read_wbi_header(self, path: Path) -> bytes:
        if not path.is_file():
            raise FileNotFoundError(f"WBI1 备份不存在: {path}")
        with open(path, "rb") as handle:
            header = handle.read(safety.WBI_HEADER_SIZE)
        if len(header) < safety.WBI_HEADER_SIZE:
            raise RuntimeError(f"WBI1 备份不足 512 B: {len(header)} B")
        if header[:4] != b"WBI1":
            raise RuntimeError(f"WBI1 备份 magic 异常: {header[:4]!r}（期望 b'WBI1'）")
        return header

    def _write_wbi(self, client, header: bytes, reporter: Any = None, cancel_event=None) -> dict:
        if len(header) != safety.WBI_HEADER_SIZE:
            raise RuntimeError(f"WBI1 头部必须为 512 B，实际 {len(header)} B")

        try:
            partitions = self._partition_map(client)
        except Exception:
            partitions = {}
        info = partitions.get(WBI_PARTITION) or {}
        start_lba = info.get("start_lba")
        if start_lba is None:
            raise safety.SafetyViolationError(
                "无法确认 nflasha5 起始 LBA，拒绝写入 WBI1（需要分区表验证 0x2C000）"
            )
        start_lba = int(start_lba)
        if (start_lba != safety.FORBIDDEN_SECTOR_WBI or
                info.get("start_bytes") != safety.FORBIDDEN_SECTOR_WBI * safety.SECTOR_SIZE):
            raise safety.SafetyViolationError(
                f"nflasha5 起始 LBA 0x{start_lba:X} != WBI1 扇区 "
                f"0x{safety.FORBIDDEN_SECTOR_WBI:X}，拒绝写入"
            )
        # 仅在此处放行 nflasha5
        safety.assert_partition_writable(WBI_PARTITION, start_lba=start_lba, allow_wbi=True)

        report(reporter, phase="wbi", message="写入 WBI1 头部（512 B）...")
        report_log(reporter, "[WBI] 正在写入 nflasha5:0x0000（512 B，WBI1 头）")
        flash = getattr(client, "flash_raw", None)
        if not callable(flash):
            raise RuntimeError("Fastboot 客户端缺少 flash_raw()，无法写入 WBI1")
        if not callable(getattr(client, "fetch_exact", None)):
            raise safety.SafetyViolationError("当前设备不支持 WBI1 回读校验，拒绝写入")
        check_cancel(cancel_event, reporter)
        flash(WBI_PARTITION, header)
        back = bytes(client.fetch_exact(WBI_PARTITION, 0, safety.WBI_HEADER_SIZE))
        if back != header:
            raise RuntimeError("WBI1 回读校验不一致（写入失败，请检查设备连接）")
        report_log(reporter, "[WBI] WBI1 写入并校验通过")
        return {
            "transport": "fastboot",
            "partition": WBI_PARTITION,
            "start_lba": start_lba,
            "written_bytes": len(header),
            "sha256": _sha256_bytes(header),
            "verified": True,
        }

    def restore_wbi(
        self,
        factory_a5: str | Path,
        *,
        reporter: Any = None,
        cancel_event: threading.Event | None = None,
    ) -> dict:
        header = self._read_wbi_header(Path(factory_a5))
        check_cancel(cancel_event, reporter)
        client = self._get_client()
        result = self._write_wbi(client, header, reporter, cancel_event)
        result["source"] = str(factory_a5)
        notes: list[str] = []
        try:
            reboot = getattr(client, "reboot", None)
            if cancel_event is not None and cancel_event.is_set():
                notes.append("已完成 WBI1 回读核验，收到中止请求，已跳过自动重启。")
            elif callable(reboot):
                reboot()
                result["rebooted"] = True
        except Exception as exc:
            notes.append(f"自动重启失败，请检查相机状态: {type(exc).__name__}: {exc}")
        result["notes"] = notes
        report(reporter, phase="done", message="WBI1 恢复完成", progress_pct=100.0)
        return result

    def restore_factory(
        self,
        factory_image: str | Path,
        *,
        write_wbi: bool = False,
        factory_a5: str | Path | None = None,
        verify: bool = True,
        fresh: bool = True,
        reporter: Any = None,
        cancel_event: threading.Event | None = None,
    ) -> dict:
        image = Path(factory_image)
        if write_wbi:
            raise safety.SafetyViolationError("原厂恢复禁止联写 WBI1，请使用独立的双重确认流程")
        audit = require_image(image, self.cache_dir)
        if not audit.is_factory_image:
            raise safety.SafetyViolationError("恢复镜像未命中已知原厂 SHA-256，拒绝作为原厂备份写入")

        flash_result = self.flash_image(
            Path(audit.resolved_bin_path),
            diff_from=None,
            expected_sha256=audit.sha256,
            chunk_kb=256,
            verify=True,
            dry_run=False,
            reset_progress=True,
            reporter=reporter,
            cancel_event=cancel_event,
        )

        result: dict[str, Any] = {
            "transport": "fastboot",
            "mode": "restore_factory",
            "image": str(image),
            "flash": flash_result,
            "wbi": None,
            "rebooted": False,
            "notes": [],
        }
        try:
            client = self._get_client()
            reboot = getattr(client, "reboot", None)
            if cancel_event is not None and cancel_event.is_set():
                result["notes"].append("已完成原厂镜像回读核验，收到中止请求，已跳过自动重启。")
            elif callable(reboot):
                reboot()
                result["rebooted"] = True
        except Exception as exc:
            result["notes"].append(f"自动重启失败，请手动重启相机: {type(exc).__name__}: {exc}")
        report(reporter, phase="done", message="原厂恢复完成", progress_pct=100.0)
        return result

    # -- 日志提取 --------------------------------------------------------
    def extract_fat_logs(
        self,
        output_dir: str | Path,
        *,
        reporter: Any = None,
        cancel_event: threading.Event | None = None,
    ) -> dict:
        client = self._get_client()
        out = Path(output_dir)
        out.mkdir(parents=True, exist_ok=True)

        partitions_report: list[dict] = []
        errors: list[str] = []
        for spec in FAT_LOG_PARTITIONS:
            check_cancel(cancel_event, reporter)
            report(
                reporter,
                phase="extract",
                message=f"读取 {spec['mount']}（{spec['partition']}）...",
            )
            entry: dict[str, Any] = {
                "partition": spec["partition"],
                "mount": spec["mount"],
                "files": 0,
                "extracted": [],
                "analysis": [],
                "errors": [],
            }
            try:
                volume = _FatVolume(client, spec["partition"], spec["mount"], spec["lba_start"])
                listing = volume.walk()
            except Exception as exc:
                message = f"{spec['mount']}: {type(exc).__name__}: {exc}"
                entry["errors"].append(message)
                errors.append(message)
                partitions_report.append(entry)
                continue

            candidates = [item for item in listing if _is_log_candidate(item["name"])]
            for item in candidates:
                check_cancel(cancel_event, reporter)
                if item["size"] <= 0 or item["size"] > MAX_FAT_FILE_BYTES:
                    entry["errors"].append(f"跳过 {item['path']}（{item['size']:,} B）")
                    continue
                try:
                    data = volume.read_file(item)
                except Exception as exc:
                    entry["errors"].append(f"{item['path']}: {type(exc).__name__}: {exc}")
                    continue
                local = out / spec["partition"] / _sanitize_relative(item["path"])
                local.parent.mkdir(parents=True, exist_ok=True)
                local.write_bytes(data)
                entry["extracted"].append(
                    {"path": item["path"], "local": str(local), "size_bytes": len(data)}
                )
                entry["files"] += 1
                if item["name"].lower().endswith(".log") or "boot" in item["name"].lower():
                    analysis = _analyze_boot_log(local)
                    if analysis is not None:
                        entry["analysis"].append({"path": item["path"], "result": analysis})
                        text = analysis.get("text")
                        if text:
                            local.with_name(local.name + ".analysis.txt").write_text(
                                text, encoding="utf-8"
                            )
            partitions_report.append(entry)

        summary = {
            "transport": "fastboot",
            "output_dir": str(out),
            "partitions": partitions_report,
            "extracted_count": sum(entry["files"] for entry in partitions_report),
            "errors": errors,
        }
        atomic_write_json(out / "logs_manifest.json", summary)
        report(reporter, phase="done", message="日志提取完成", progress_pct=100.0)
        return summary


# ---------------------------------------------------------------------------
# 分片工具
# ---------------------------------------------------------------------------


def _split_ranges(ranges, max_slice_bytes: int) -> list[tuple[int, int]]:
    slice_size = max(safety.SPARSE_BLK, int(max_slice_bytes) // safety.SPARSE_BLK * safety.SPARSE_BLK)
    slices: list[tuple[int, int]] = []
    for offset, length in ranges:
        position = int(offset)
        remaining = int(length)
        while remaining > 0:
            take = min(slice_size, remaining)
            slices.append((position, take))
            position += take
            remaining -= take
    return slices


def _diff_ranges(image: Path, base: Path, chunk: int) -> list[tuple[int, int]]:
    if chunk % safety.SPARSE_BLK != 0:
        raise ValueError(f"chunk_kb 必须是 {safety.SPARSE_BLK // 1024} KiB 的整数倍")
    ranges: list[tuple[int, int]] = []
    with open(image, "rb") as left, open(base, "rb") as right:
        offset = 0
        while True:
            left_block = left.read(chunk)
            if not left_block:
                break
            right_block = right.read(chunk)
            if left_block != right_block:
                if ranges and ranges[-1][0] + ranges[-1][1] == offset:
                    ranges[-1] = (ranges[-1][0], ranges[-1][1] + len(left_block))
                else:
                    ranges.append((offset, len(left_block)))
            offset += len(left_block)
    return ranges
