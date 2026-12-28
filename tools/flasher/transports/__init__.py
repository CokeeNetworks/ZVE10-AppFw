"""传输通道（Fastboot / USB Jiritsu / Wi-Fi）公共工具。

本包的所有模块都对 USB / 串口依赖做惰性导入，因此在没有驱动的环境里
（CI、离线镜像审计）也能正常 import。
"""

from __future__ import annotations

import json
import os
import time
from pathlib import Path
from typing import Any

try:  # pragma: no cover - 包导入
    from ..safety import SafetyViolationError
    from ..models import MAX_BLOCK_CELLS, downsample_block_states
except ImportError:  # pragma: no cover - tools/flasher 直接进 sys.path
    from safety import SafetyViolationError  # type: ignore
    from models import MAX_BLOCK_CELLS, downsample_block_states  # type: ignore

__all__ = [
    "BLOCK_SKIP",
    "BLOCK_PENDING",
    "BLOCK_ACTIVE",
    "BLOCK_WRITTEN",
    "BLOCK_VERIFIED",
    "BLOCK_ERROR",
    "atomic_write_json",
    "block_cells",
    "check_cancel",
    "estimate_speed",
    "fmt_mbps",
    "read_json",
    "resume_offsets",
    "report",
    "report_log",
    "verify_skipped_ranges",
]

BLOCK_SKIP = 0
BLOCK_PENDING = 1
BLOCK_ACTIVE = 2
BLOCK_WRITTEN = 3
BLOCK_VERIFIED = 4
BLOCK_ERROR = 5


# ---------------------------------------------------------------------------
# 取消 / 进度
# ---------------------------------------------------------------------------


def _job_cancelled() -> Exception:
    try:
        from ..job_manager import JobCancelled
    except ImportError:  # pragma: no cover
        from job_manager import JobCancelled  # type: ignore

    return JobCancelled("任务已取消")


def check_cancel(cancel_event, reporter: Any = None) -> None:
    """取消检查：优先走 reporter，其次看 ``cancel_event``。"""

    if reporter is not None:
        checker = getattr(reporter, "check_cancelled", None)
        if callable(checker):
            checker()
    if cancel_event is not None and getattr(cancel_event, "is_set", None) and cancel_event.is_set():
        raise _job_cancelled()


def report(reporter: Any, **fields: Any) -> None:
    """安全地推送一次进度（reporter 缺失时静默）。"""

    if reporter is None:
        return
    updater = getattr(reporter, "update", None)
    if not callable(updater):
        return
    try:
        updater(**fields)
    except TypeError:  # pragma: no cover - 兼容更旧的 reporter
        filtered = {
            key: value
            for key, value in fields.items()
            if key
            in (
                "phase",
                "message",
                "done_units",
                "total_units",
                "bytes_done",
                "bytes_total",
                "speed_mbps",
                "eta_sec",
                "block_states",
            )
        }
        updater(**filtered)


def report_log(reporter: Any, line: str) -> None:
    if reporter is None:
        return
    logger = getattr(reporter, "log", None)
    if callable(logger):
        logger(line)


def verify_skipped_ranges(image: Path, pending, read_device, reporter, cancel_event) -> None:
    """先核实未计划写入的字节。旧断点和用户指定的基准均不能代表当前相机。"""
    size = image.stat().st_size
    cursor = 0
    checked = 0
    with image.open("rb") as local:
        for offset, length in [*pending, (size, 0)]:
            if not cursor <= offset <= offset + length <= size:
                raise SafetyViolationError("刷写计划存在重叠或越界区间")
            while cursor < offset:
                check_cancel(cancel_event, reporter)
                count = min(4 * 1024 * 1024, offset - cursor)
                local.seek(cursor)
                expected = local.read(count)
                if len(expected) != count or read_device(cursor, count) != expected:
                    raise SafetyViolationError(
                        f"待跳过区间与目标不符（起点 0x{cursor:08X}），尚未写入。"
                        "请核对差量基准和相机，或忽略旧断点后重新预演。"
                    )
                cursor += count
                checked += count
                report(reporter, phase="preflight", message=f"已核对待跳过区间 {checked / 1048576:.1f} MiB")
            cursor = offset + length
    check_cancel(cancel_event, reporter)


# ---------------------------------------------------------------------------
# 进度条格子
# ---------------------------------------------------------------------------


def block_cells(states, max_cells: int = MAX_BLOCK_CELLS) -> list[int]:
    """把逐块状态压缩成 <= max_cells 个格子（0=未变 1=待写 ... 5=错误）。"""

    try:
        return downsample_block_states(list(states), max_cells=max_cells)
    except Exception:  # pragma: no cover - 永不阻断传输
        return []


# ---------------------------------------------------------------------------
# 速率
# ---------------------------------------------------------------------------


def fmt_mbps(mbps: float) -> str:
    return f"{mbps:.2f} MiB/s" if mbps >= 0.1 else f"{mbps * 1024:.0f} KiB/s"


def estimate_speed(bytes_done: int, elapsed: float) -> float:
    """MiB/s。"""

    if elapsed <= 0:
        return 0.0
    return (float(bytes_done) / (1024.0 * 1024.0)) / elapsed


# ---------------------------------------------------------------------------
# 原子 JSON
# ---------------------------------------------------------------------------


def atomic_write_json(path: str | Path, payload: Any) -> None:
    """原子写 JSON（先写 ``.tmp`` 再 ``os.replace``，失败时重试）。"""

    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True)
    temporary = target.with_name(target.name + ".tmp")
    last_error: Exception | None = None
    for attempt in range(6):
        try:
            temporary.write_text(text, encoding="utf-8")
            os.replace(temporary, target)
            return
        except (OSError, PermissionError) as exc:  # Windows 上杀软/索引可能占用
            last_error = exc
            time.sleep(0.05 * (attempt + 1))
    # 最后兜底：直接覆盖（宁可非原子也不能丢进度）
    try:
        target.write_text(text, encoding="utf-8")
    except OSError as exc:  # pragma: no cover
        raise RuntimeError(f"写入进度文件失败: {target}: {exc}") from last_error or exc


def read_json(path: str | Path, default: Any = None) -> Any:
    try:
        return json.loads(Path(path).read_text("utf-8"))
    except (OSError, ValueError):
        return default


def resume_offsets(path: Path, **expected) -> set[int]:
    """损坏或属于别的计划的断点不参与预估。旧格式仍须在设备上逐段核对。"""
    data = read_json(path)
    if not isinstance(data, dict) or any(data.get(k, v) != v for k, v in expected.items()):
        return set()
    offsets = data.get("completed_offsets")
    if not isinstance(offsets, list):
        return set()
    return {x for x in offsets if type(x) is int and x >= 0}
