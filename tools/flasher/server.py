#!/usr/bin/env python3
"""ZV-E10 Astra Flasher — Local HTTP + SSE control server.

Security & safety principles:
- Binds strictly to 127.0.0.1 and starts offline unless hardware access is explicit.
- Enforces local Host/Origin checks on both GET and POST.
- Delegates partition checks and single-job locking to the flasher engine.
- Zero external web-framework dependencies (Python stdlib ThreadingHTTPServer).
"""
from __future__ import annotations

from dataclasses import asdict, is_dataclass
from functools import wraps
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import json
import mimetypes
import queue
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any, Callable
from urllib.parse import parse_qs, urlparse

REPO_ROOT = Path(__file__).resolve().parents[2]
WEB_DIR = Path(__file__).resolve().parent / "web"

if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.flasher import __version__ as APP_VERSION, safety
from tools.flasher.image_audit import parse_ext2_superblock, require_image, sha256_file
from tools.flasher.job_manager import JobConflictError


def _serialize(obj: Any) -> Any:
    if hasattr(obj, "to_dict") and callable(obj.to_dict):
        return obj.to_dict()
    if is_dataclass(obj):
        return asdict(obj)
    if isinstance(obj, Path):
        return str(obj)
    if isinstance(obj, dict):
        return {k: _serialize(v) for k, v in obj.items()}
    if isinstance(obj, (list, tuple)):
        return [_serialize(v) for v in obj]
    return obj


def _has_module(name: str) -> bool:
    try:
        return importlib.util.find_spec(name) is not None
    except Exception:
        return False


def _flag(params: dict, key: str, default: bool = False) -> bool:
    value = params.get(key, default)
    if not isinstance(value, bool):
        raise ValueError(f"{key} 必须是 JSON 布尔值")
    return value


def _chunk_kb(params: dict) -> int:
    chunk = params.get("chunk_kb", 256)
    if type(chunk) is not int or not 4 <= chunk <= 8192 or chunk % 4:
        raise ValueError("chunk_kb 必须为 4–8192 之间的 4 的整数倍")
    safety.assert_valid_image_size(safety.EXPECTED_A15_SIZE, chunk * 1024)
    return chunk


def _use_transport(adapter, method: str, *args, **kwargs):
    """每个请求独占临时连接，异常、取消和成功均释放。"""
    try:
        return getattr(adapter, method)(*args, **kwargs)
    finally:
        close = getattr(adapter, "close", None)
        if callable(close):
            close()


def _exclusive_dispatch(method):
    """探测设备和提交任务共用一把锁，交给 JobManager 后由 active_job 继续互斥。"""
    @wraps(method)
    def guarded(self, *args, **kwargs):
        if not self._dispatch_lock.acquire(blocking=False):
            raise JobConflictError("正在探测或启动任务，请稍后再试")
        try:
            if self.job_manager.active_job() is not None:
                raise JobConflictError("已有任务运行中，请等待完成")
            return method(self, *args, **kwargs)
        finally:
            self._dispatch_lock.release()
    return guarded


def _backup_status(path: Path, *, check_factory: bool = False) -> dict:
    # 格式合格和原厂摘要命中是两个独立的结论。
    info = {"exists": path.is_file(), "path": str(path), "size_bytes": 0, "valid": False}
    if info["exists"]:
        try:
            size = info["size_bytes"] = path.stat().st_size
            with path.open("rb") as f:
                head = f.read(4096)
            if path.name == "nflasha15.bin":
                sb = parse_ext2_superblock(head)
                info["valid"] = sb.valid_ext2 and size == safety.EXPECTED_A15_SIZE == sb.block_size * sb.blocks_count
                if check_factory and info["valid"]:
                    info["known_factory"] = sha256_file(path) in safety.FACTORY_A15_SHA256_SET
            else:
                info["valid"] = size == 60 * 1024 * 1024 and head.startswith(b"WBI1")
        except OSError as exc:
            info["error"] = str(exc)
    return info


class FlasherService:
    """Facade bridging HTTP routes to the core engine and transport adapters."""

    def __init__(
        self,
        repo_root: Path | None = None,
        *,
        offline: bool = True,
        job_manager: Any | None = None,
        fastboot_factory: Callable[..., Any] | None = None,
        usb_factory: Callable[..., Any] | None = None,
        wifi_factory: Callable[..., Any] | None = None,
        wifi_scanner: Callable[..., list[dict]] | None = None,
        pico_injector: Callable[..., dict] | None = None,
        serial_lister: Callable[[], list[dict]] | None = None,
        fastboot_usb_prober: Callable[[], dict] | None = None,
        usb_msc_prober: Callable[[], dict] | None = None,
    ) -> None:
        from tools.flasher.job_manager import JobManager

        self.repo_root = Path(repo_root or REPO_ROOT).resolve()
        self.offline = offline
        self.cache_dir = self.repo_root / "build_out" / ".flasher_cache"
        self.backup_dir = self.repo_root / "firmware" / "backup"
        self.logs_dir = self.repo_root / "build_out" / "flasher_logs"
        self.job_manager = job_manager or JobManager()
        self._dispatch_lock = threading.Lock()

        self._fastboot_factory = fastboot_factory
        self._usb_factory = usb_factory
        self._wifi_factory = wifi_factory
        self._wifi_scanner = wifi_scanner
        self._pico_injector = pico_injector
        self._serial_lister = serial_lister
        self._fastboot_usb_prober = fastboot_usb_prober
        self._usb_msc_prober = usb_msc_prober

    def _make_fastboot(self) -> Any:
        if self._fastboot_factory is not None:
            return self._fastboot_factory(repo_root=self.repo_root)
        from tools.flasher.transports.fastboot_transport import FastbootTransport

        return FastbootTransport(repo_root=self.repo_root)

    def _make_usb(self) -> Any:
        if self._usb_factory is not None:
            return self._usb_factory(repo_root=self.repo_root)
        from tools.flasher.transports.usb_jiritsu_transport import UsbJiritsuTransport

        return UsbJiritsuTransport(repo_root=self.repo_root)

    def _make_wifi(self, ip: str, port: int = 7777, timeout: float = 20.0) -> Any:
        if not ip or not isinstance(ip, str):
            raise ValueError("Wi-Fi 模式需要提供相机 IP 地址")
        if self._wifi_factory is not None:
            return self._wifi_factory(
                ip=ip.strip(),
                port=int(port),
                timeout=float(timeout),
                repo_root=self.repo_root,
            )
        from tools.flasher.transports.wifi_transport import WifiFlashTransport

        return WifiFlashTransport(
            ip=ip.strip(),
            port=int(port),
            timeout=float(timeout),
            repo_root=self.repo_root,
        )

    def health(self) -> dict[str, Any]:
        active = self.job_manager.active_job()
        return {
            "ok": True,
            "version": APP_VERSION,
            "offline": self.offline,
            "repo_root": str(self.repo_root),
            "active_job_id": active.job_id if active else None,
            "capabilities": {
                "pyusb": _has_module("usb"),
                "libusb_package": _has_module("libusb_package"),
                "pyserial": _has_module("serial"),
                "pycryptodome": _has_module("Crypto"),
                "pyelftools": _has_module("elftools"),
            },
        }

    def _require_hardware(self) -> None:
        if self.offline:
            raise safety.SafetyViolationError("当前为离线模式，只允许本地镜像检查、差量比较与预演")

    def _hardware_status(self) -> tuple[dict, dict, list]:
        if self._fastboot_usb_prober is not None:
            usb_fb = self._fastboot_usb_prober()
        else:
            from tools.flasher.transports.fastboot_transport import probe_fastboot_usb_present

            usb_fb = probe_fastboot_usb_present()

        if self._usb_msc_prober is not None:
            usb_msc = self._usb_msc_prober()
        else:
            from tools.flasher.transports.usb_jiritsu_transport import probe_usb_msc_present

            usb_msc = probe_usb_msc_present()

        if self._serial_lister is not None:
            ports = self._serial_lister()
        else:
            from tools.flasher.transports.fastboot_transport import list_serial_ports

            ports = list_serial_ports()
        return usb_fb, usb_msc, ports

    def system_status(self) -> dict[str, Any]:
        # 刷写期间重新打开页面也不应并发枚举 USB/串口。
        usb_fb, usb_msc, ports = {}, {}, []
        deferred = not self.offline
        if not self.offline and self._dispatch_lock.acquire(blocking=False):
            try:
                if self.job_manager.active_job() is None:
                    usb_fb, usb_msc, ports = self._hardware_status()
                    deferred = False
            finally:
                self._dispatch_lock.release()
        a15_path = self.backup_dir / "nflasha15.bin"
        a5_path = self.backup_dir / "nflasha5.bin"
        return {
            "ok": True,
            "usb_fastboot": usb_fb,
            "hardware_deferred": deferred,
            "usb_msc": usb_msc,
            "serial_ports": ports,
            "backup_status": {
                "backup_dir": str(self.backup_dir),
                "nflasha15": _backup_status(a15_path, check_factory=True),
                "nflasha5": _backup_status(a5_path),
            },
        }

    def scan_images(self) -> dict[str, Any]:
        from tools.flasher.image_audit import scan_local_images

        images = scan_local_images(self.repo_root)
        return {"ok": True, "images": _serialize(images)}

    def audit_image(self, payload: dict[str, Any]) -> dict[str, Any]:
        from tools.flasher.image_audit import audit_image

        raw_path = str(payload.get("path", "")).strip()
        if not raw_path:
            raise ValueError("缺少镜像文件路径 path")
        target = Path(raw_path)
        if not target.is_absolute():
            target = (self.repo_root / target).resolve()
        if not target.exists():
            raise FileNotFoundError(f"镜像文件不存在: {target}")
        compute_sha = _flag(payload, "compute_sha256", True)
        res = audit_image(target, compute_sha256=compute_sha, cache_dir=self.cache_dir)
        return {"ok": True, "audit": _serialize(res)}

    def diff_images(self, payload: dict[str, Any]) -> dict[str, Any]:
        from tools.flasher.image_audit import compute_diff_preview

        img_raw = str(payload.get("image_path", "")).strip()
        base_raw = str(payload.get("base_path", "")).strip()
        if not img_raw or not base_raw:
            raise ValueError("需要同时提供 image_path 与 base_path")
        img_p = Path(img_raw)
        base_p = Path(base_raw)
        if not img_p.is_absolute():
            img_p = (self.repo_root / img_p).resolve()
        if not base_p.is_absolute():
            base_p = (self.repo_root / base_p).resolve()
        if not img_p.exists():
            raise FileNotFoundError(f"目标镜像不存在: {img_p}")
        if not base_p.exists():
            raise FileNotFoundError(f"基准镜像不存在: {base_p}")

        chunk_kb = _chunk_kb(payload)
        target = require_image(img_p, self.cache_dir, str(payload.get("expected_sha256", "")))
        base = require_image(base_p, self.cache_dir)
        diff = compute_diff_preview(target.resolved_bin_path, base.resolved_bin_path, chunk_kb=chunk_kb)
        return {"ok": True, "diff": {**diff.to_dict(), "base_sha256": base.sha256, "image_sha256": target.sha256}}

    @_exclusive_dispatch
    def scan_wifi(self, subnets: list[str] | None = None, port: int = 7777) -> dict[str, Any]:
        self._require_hardware()
        if self._wifi_scanner is not None:
            devices = self._wifi_scanner(subnets=subnets, port=port)
        else:
            from tools.flasher.transports.wifi_transport import scan_wifi_agents

            devices = scan_wifi_agents(subnets=subnets, port=port)
        return {"ok": True, "devices": _serialize(devices)}

    @_exclusive_dispatch
    def probe_device(self, payload: dict[str, Any]) -> dict[str, Any]:
        self._require_hardware()
        transport = str(payload.get("transport", "fastboot")).strip().lower()
        if transport == "fastboot":
            timeout = float(payload.get("timeout", 15.0))
            res = _use_transport(self._make_fastboot(), "probe", timeout=timeout)
        elif transport == "usb_jiritsu":
            res = _use_transport(self._make_usb(), "probe")
        elif transport == "wifi":
            ip = str(payload.get("ip", "")).strip()
            port = int(payload.get("port", 7777))
            timeout = float(payload.get("timeout", 10.0))
            res = _use_transport(self._make_wifi(ip=ip, port=port, timeout=timeout), "probe")
        else:
            raise ValueError(f"不支持的连接通道: {transport}")
        return {"ok": True, "probe": _serialize(res)}

    def _resolve_path(self, raw: str, default: Path | None = None) -> Path:
        val = (raw or "").strip()
        if not val:
            if default is None:
                raise ValueError("缺少必要的文件路径参数")
            return default
        p = Path(val)
        return p if p.is_absolute() else (self.repo_root / p).resolve()

    @_exclusive_dispatch
    def start_job(self, payload: dict[str, Any]) -> dict[str, Any]:
        from tools.flasher.safety import validate_safety_ack

        kind = str(payload.get("kind", "")).strip().lower()
        transport = str(payload.get("transport", "fastboot")).strip().lower()
        params = payload.get("params", {})
        safety_ack = payload.get("safety_ack")

        if not isinstance(params, dict):
            raise ValueError("params 必须为 JSON 对象")
        # 仅接受明确的 JSON true；不可用字符串、其他任务或客户端参数切换运行模式。
        if kind != "flash" or params.get("dry_run") is not True:
            self._require_hardware()
        allowed = {
            "flash": ("fastboot", "wifi"), "backup": ("fastboot", "wifi", "usb_jiritsu"),
            "pico_inject": ("fastboot",), "restore_factory": ("fastboot",), "restore_wbi": ("fastboot",),
            "usb_doctor": ("usb_jiritsu",), "deploy_wifi_agent": ("usb_jiritsu",),
            "reset_fuse": ("usb_jiritsu", "wifi"), "extract_logs": ("fastboot", "wifi"),
            "reboot_camera": ("wifi",),
        }
        if transport not in allowed.get(kind, ()):
            raise ValueError(f"不支持的任务与通道组合: {kind} / {transport}")
        if transport == "wifi":
            port = params.get("port", 7777)
            if type(port) is not int or not 1 <= port <= 65535:
                raise ValueError("Wi-Fi 端口必须为 1–65535 的整数")
            if not isinstance(params.get("ip", ""), str):
                raise ValueError("Wi-Fi 地址必须为字符串")

        if kind == "flash":
            dry_run = _flag(params, "dry_run")
            if not dry_run:
                validate_safety_ack(safety_ack, require_wbi_ack=False)

            img_path = self._resolve_path(str(params.get("image_path", "")))
            if not img_path.is_file():
                raise FileNotFoundError(f"目标镜像不存在: {img_path}")
            diff_raw = str(params.get("diff_from", "")).strip()
            mode = params.get("mode", "diff" if diff_raw else "full")
            if mode not in ("full", "diff") or (mode == "diff") != bool(diff_raw):
                raise ValueError("差量模式必须指定基准镜像，全量模式不能指定基准")
            diff_path = self._resolve_path(diff_raw) if diff_raw else None
            if diff_path is not None and not diff_path.is_file():
                raise FileNotFoundError(f"差分基准镜像不存在: {diff_path}")

            chunk_kb = _chunk_kb(params)
            verify = _flag(params, "verify", True)
            reset_progress = _flag(params, "reset_progress")
            auto_reset_fuse = _flag(params, "auto_reset_fuse", True)
            wifi_ip = str(params.get("ip", "")).strip()
            wifi_port = int(params.get("port", 7777))
            if transport == "wifi" and not dry_run and not wifi_ip:
                raise ValueError("Wi-Fi 刷写需要提供相机 IP 地址")

            def _run_flash(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                reporter.update(phase="audit", message="正在复核原始镜像和校验清单…")
                target = require_image(img_path, self.cache_dir, str(params.get("expected_sha256", "")))
                reporter.log(f"[+] {img_path.name} · SHA-256 {target.sha256}")
                reporter.check_cancelled()
                resolved_diff = None
                if diff_path is not None:
                    base = require_image(diff_path, self.cache_dir, str(params.get("base_sha256", "")))
                    resolved_diff = Path(base.resolved_bin_path)
                    reporter.check_cancelled()
                extra = {"auto_reset_fuse": auto_reset_fuse} if transport == "wifi" else {}
                adapter = (self._make_fastboot() if transport == "fastboot"
                           else self._make_wifi(ip=wifi_ip or "offline.invalid", port=wifi_port))
                result = _use_transport(
                    adapter, "flash_image", Path(target.resolved_bin_path), diff_from=resolved_diff,
                    expected_sha256=target.sha256, chunk_kb=chunk_kb, verify=verify, dry_run=dry_run,
                    reset_progress=reset_progress, reporter=reporter, cancel_event=cancel_event, **extra,
                )
                if dry_run:
                    reporter.check_cancelled()
                return result

            job = self.job_manager.start_job("flash", transport, _run_flash, dry_run=dry_run)
            return {"ok": True, "job": _serialize(job)}

        if kind == "pico_inject":
            port = str(params.get("port", "")).strip()
            if not port:
                raise ValueError("Pico 串口注入需要指定串口号（如 COM7）")
            duration = int(params.get("duration", 15))
            record_gap = float(params.get("record_gap", 0.002))
            no_reset = _flag(params, "no_reset")
            stage1_raw = str(params.get("stage1_path", "")).strip()
            stage1_path = self._resolve_path(stage1_raw) if stage1_raw else None

            def _run_pico(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                if self._pico_injector is not None:
                    return self._pico_injector(
                        port=port,
                        duration=duration,
                        record_gap=record_gap,
                        no_reset=no_reset,
                        stage1_path=stage1_path,
                        reporter=reporter,
                        cancel_event=cancel_event,
                    )
                from tools.flasher.transports.fastboot_transport import run_pico_inject

                return run_pico_inject(
                    port=port,
                    duration=duration,
                    record_gap=record_gap,
                    no_reset=no_reset,
                    stage1_path=stage1_path,
                    reporter=reporter,
                    cancel_event=cancel_event,
                )

            job = self.job_manager.start_job("pico_inject", "fastboot", _run_pico)
            return {"ok": True, "job": _serialize(job)}

        if kind == "backup":
            out_dir = self._resolve_path(str(params.get("output_dir", "")), default=self.backup_dir)
            include_wbi = _flag(params, "include_wbi", True)
            wifi_ip = str(params.get("ip", "")).strip()
            wifi_port = int(params.get("port", 7777))
            if transport == "wifi" and not wifi_ip:
                raise ValueError("Wi-Fi 备份需要提供相机 IP 地址")

            def _run_backup(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                out_dir.mkdir(parents=True, exist_ok=True)
                dest = out_dir
                if any((out_dir / name).exists() for name in ("nflasha15.bin", "nflasha5.bin", "backup_metadata.json")):
                    dest = Path(tempfile.mkdtemp(dir=out_dir, prefix=time.strftime("snapshot-%Y%m%d-%H%M%S-")))
                    reporter.log(f"保留已有备份，本次另存至 {dest}")
                parts = ["nflasha15", "nflasha5"] if include_wbi else ["nflasha15"]
                if transport == "usb_jiritsu":
                    adapter = self._make_usb()
                    options = {"partitions": parts}
                else:
                    adapter = self._make_fastboot() if transport == "fastboot" else self._make_wifi(wifi_ip, wifi_port)
                    options = {"include_wbi": include_wbi}
                result = _use_transport(adapter, "backup_partitions", dest, reporter=reporter,
                                        cancel_event=cancel_event, **options)
                reporter.check_cancelled()
                errors = list(result.get("errors", []))
                for part in parts:
                    if not _backup_status(dest / f"{part}.bin")["valid"]:
                        errors.append(f"{part} 缺失、尺寸或文件头异常")
                if errors:
                    raise RuntimeError(f"备份不完整（{dest}）：{'；'.join(errors)}")
                return result

            job = self.job_manager.start_job("backup", transport, _run_backup)
            return {"ok": True, "job": _serialize(job)}

        if kind == "restore_factory":
            if _flag(params, "write_wbi"):
                raise safety.SafetyViolationError("恢复原厂 /usr 不允许联写 WBI1")
            validate_safety_ack(safety_ack)
            factory_img = self._resolve_path(
                str(params.get("factory_image", "")),
                default=self.backup_dir / "nflasha15.bin",
            )
            if not factory_img.is_file():
                raise FileNotFoundError(f"原厂 nflasha15.bin 备份不存在: {factory_img}")

            def _run_restore(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                return _use_transport(
                    self._make_fastboot(), "restore_factory", factory_img,
                    write_wbi=False, verify=True, fresh=True,
                    reporter=reporter,
                    cancel_event=cancel_event,
                )

            job = self.job_manager.start_job("restore_factory", "fastboot", _run_restore)
            return {"ok": True, "job": _serialize(job)}

        if kind == "restore_wbi":
            validate_safety_ack(safety_ack, require_wbi_ack=True)
            factory_a5 = self._resolve_path(
                str(params.get("factory_a5", "")),
                default=self.backup_dir / "nflasha5.bin",
            )
            if not factory_a5.is_file():
                raise FileNotFoundError(f"原厂 nflasha5.bin 备份不存在: {factory_a5}")

            def _run_wbi(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                return _use_transport(
                    self._make_fastboot(), "restore_wbi", factory_a5,
                    reporter=reporter,
                    cancel_event=cancel_event,
                )

            job = self.job_manager.start_job("restore_wbi", "fastboot", _run_wbi)
            return {"ok": True, "job": _serialize(job)}

        if kind == "extract_logs":
            out_dir = self._resolve_path(str(params.get("output_dir", "")), default=self.logs_dir)
            wifi_ip = str(params.get("ip", "")).strip()
            wifi_port = int(params.get("port", 7777))
            if transport == "wifi" and not wifi_ip:
                raise ValueError("Wi-Fi 日志提取需要提供相机 IP 地址")

            def _run_logs(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                out_dir.mkdir(parents=True, exist_ok=True)
                if transport == "fastboot":
                    return _use_transport(
                        self._make_fastboot(), "extract_fat_logs", out_dir,
                        reporter=reporter,
                        cancel_event=cancel_event,
                    )
                if transport == "wifi":
                    return _use_transport(
                        self._make_wifi(ip=wifi_ip, port=wifi_port), "pull_and_analyze_boot_log", out_dir,
                        reporter=reporter,
                    )
                raise ValueError(f"不支持的日志提取通道: {transport}")

            job = self.job_manager.start_job("extract_logs", transport, _run_logs)
            return {"ok": True, "job": _serialize(job)}

        if kind == "reset_fuse":
            wifi_ip = str(params.get("ip", "")).strip()
            wifi_port = int(params.get("port", 7777))
            if transport == "wifi" and not wifi_ip:
                raise ValueError("Wi-Fi 重置熔断需要提供相机 IP 地址")

            def _run_reset_fuse(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                if transport == "wifi":
                    return _use_transport(self._make_wifi(wifi_ip, wifi_port), "reset_astra_fuse", reporter=reporter)
                if transport == "usb_jiritsu":
                    return _use_transport(self._make_usb(), "reset_astra_fuse", reporter=reporter)
                raise ValueError("reset_fuse 仅支持 wifi 或 usb_jiritsu 通道")

            job = self.job_manager.start_job("reset_fuse", transport, _run_reset_fuse)
            return {"ok": True, "job": _serialize(job)}

        if kind == "deploy_wifi_agent":
            enable_preload = _flag(params, "enable_preload")
            if enable_preload:
                validate_safety_ack(safety_ack, require_wbi_ack=False)
            so_raw = str(params.get("agent_so_path", "")).strip()
            so_path = self._resolve_path(so_raw) if so_raw else None

            def _run_deploy(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                return _use_transport(self._make_usb(), "deploy_wifi_agent",
                    agent_so_path=so_path,
                    enable_preload=enable_preload,
                    reporter=reporter,
                )

            job = self.job_manager.start_job("deploy_wifi_agent", "usb_jiritsu", _run_deploy)
            return {"ok": True, "job": _serialize(job)}

        if kind == "reboot_camera":
            wifi_ip = str(params.get("ip", "")).strip()
            wifi_port = int(params.get("port", 7777))
            if not wifi_ip:
                raise ValueError("Wi-Fi 重启需要提供相机 IP 地址")

            def _run_reboot(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                return _use_transport(self._make_wifi(wifi_ip, wifi_port), "reboot_camera", reporter=reporter)

            job = self.job_manager.start_job("reboot_camera", "wifi", _run_reboot)
            return {"ok": True, "job": _serialize(job)}

        if kind == "usb_doctor":
            def _run_doctor(reporter: Any, cancel_event: threading.Event) -> dict[str, Any]:
                reporter.update(phase="doctor", message="正在运行 USB Jiritsu 在线自检...")
                res = _use_transport(self._make_usb(), "doctor")
                if not res.get("ok"):
                    if res.get("output"):
                        reporter.log(res["output"])
                    raise RuntimeError(res.get("error") or f"USB 自检失败，退出码 {res.get('exit_code')}")
                reporter.log("[+] USB Jiritsu 自检完成")
                return res

            job = self.job_manager.start_job("usb_doctor", "usb_jiritsu", _run_doctor)
            return {"ok": True, "job": _serialize(job)}

        raise ValueError(f"未知任务类型: {kind}")

    def list_jobs(self) -> dict[str, Any]:
        active = self.job_manager.active_job()
        return {
            "ok": True,
            "active_job_id": active.job_id if active else None,
            "jobs": _serialize(self.job_manager.list_jobs()),
        }

    def get_job(self, job_id: str) -> dict[str, Any]:
        job = self.job_manager.get_job(job_id)
        if job is None:
            raise KeyError(f"任务不存在: {job_id}")
        return {"ok": True, "job": _serialize(job)}

    def cancel_job(self, job_id: str) -> dict[str, Any]:
        cancelled = self.job_manager.cancel_job(job_id)
        return {"ok": True, "cancelled": bool(cancelled)}


def create_server(
    host: str = "127.0.0.1",
    port: int = 8765,
    *,
    service: FlasherService | None = None,
    web_dir: Path | None = None,
) -> ThreadingHTTPServer:
    """Create a configured ThreadingHTTPServer for Astra Flasher."""
    if host not in ("127.0.0.1", "localhost"):
        raise ValueError("刷机服务只允许监听 127.0.0.1")
    svc = service or FlasherService()
    static_dir = Path(web_dir or WEB_DIR).resolve()

    class FlasherRequestHandler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def handle(self) -> None:
            try:
                super().handle()
            except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
                return

        def log_message(self, format: str, *args: Any) -> None:
            return

        def _send_json(self, status: int, body: dict[str, Any]) -> None:
            raw = json.dumps(body, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(raw)

        def _read_json_body(self) -> dict[str, Any]:
            length_hdr = self.headers.get("Content-Length", "0")
            try:
                length = int(length_hdr)
            except ValueError as exc:
                raise ValueError("无效的 Content-Length") from exc
            if length < 0 or length > 2 * 1024 * 1024:
                raise ValueError("请求体超过 2 MiB 限制")
            if length == 0:
                return {}
            raw = self.rfile.read(length)
            try:
                data = json.loads(raw.decode("utf-8"))
            except Exception as exc:
                raise ValueError(f"JSON 解析失败: {exc}") from exc
            if not isinstance(data, dict):
                raise ValueError("请求 JSON 根节点必须为对象")
            return data

        def _check_csrf_origin(self) -> bool:
            origin = self.headers.get("Origin")
            host = self.headers.get("Host", "").lower()
            port = self.server.server_port
            hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
            if port == 80:
                hosts.update({"127.0.0.1", "localhost"})
            if host not in hosts or (origin is not None and origin != f"http://{host}"):
                self.close_connection = True
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"ok": False, "code": "CSRF_FORBIDDEN", "error": "仅允许刷机台本机同源请求"},
                )
                return False
            return True

        def _handle_error(self, exc: Exception) -> None:
            from tools.flasher.job_manager import JobConflictError
            from tools.flasher.safety import SafetyViolationError

            if isinstance(exc, SafetyViolationError):
                self._send_json(
                    HTTPStatus.BAD_REQUEST,
                    {"ok": False, "code": "SAFETY_VIOLATION", "error": str(exc)},
                )
            elif isinstance(exc, JobConflictError):
                self._send_json(
                    HTTPStatus.CONFLICT,
                    {"ok": False, "code": "JOB_CONFLICT", "error": str(exc)},
                )
            elif isinstance(exc, (FileNotFoundError, KeyError)):
                self._send_json(
                    HTTPStatus.NOT_FOUND,
                    {"ok": False, "code": "NOT_FOUND", "error": str(exc)},
                )
            elif isinstance(exc, ValueError):
                self._send_json(
                    HTTPStatus.BAD_REQUEST,
                    {"ok": False, "code": "INVALID_REQUEST", "error": str(exc)},
                )
            else:
                self._send_json(
                    HTTPStatus.INTERNAL_SERVER_ERROR,
                    {"ok": False, "code": "INTERNAL_ERROR", "error": f"{type(exc).__name__}: {exc}"},
                )

        def _serve_static(self, rel_path: str) -> None:
            clean = rel_path.lstrip("/") or "index.html"
            if clean.startswith("web/"):
                clean = clean[4:]
            target = (static_dir / clean).resolve()
            try:
                target.relative_to(static_dir)
            except ValueError:
                self._send_json(HTTPStatus.FORBIDDEN, {"ok": False, "code": "FORBIDDEN", "error": "非法路径"})
                return
            if not target.is_file():
                self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "code": "NOT_FOUND", "error": f"文件不存在: {clean}"})
                return
            mime, _ = mimetypes.guess_type(str(target))
            data = target.read_bytes()
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", f"{mime or 'application/octet-stream'}; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-cache")
            self.send_header("X-Frame-Options", "DENY")
            self.send_header("Content-Security-Policy", "default-src 'self'; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'")
            self.end_headers()
            self.wfile.write(data)

        def _serve_sse(self) -> None:
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "keep-alive")
            self.send_header("X-Accel-Buffering", "no")
            self.end_headers()

            sub = svc.job_manager.subscribe()
            try:
                recent = svc.job_manager.list_jobs(limit=1)
                latest = recent[0] if recent else None
                init_payload = {
                    "type": "snapshot",
                    "active_job": latest if latest and latest["state"] in ("running", "queued") else None,
                    "latest_job": latest,
                    "ts": time.time(),
                }
                self.wfile.write(f"data: {json.dumps(init_payload, ensure_ascii=False)}\n\n".encode("utf-8"))
                self.wfile.flush()

                while True:
                    try:
                        event = sub.get(timeout=15.0)
                        line = f"data: {json.dumps(_serialize(event), ensure_ascii=False)}\n\n"
                        self.wfile.write(line.encode("utf-8"))
                        self.wfile.flush()
                    except queue.Empty:
                        hb = f"data: {json.dumps({'type': 'heartbeat', 'ts': time.time()})}\n\n"
                        self.wfile.write(hb.encode("utf-8"))
                        self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
                return
            finally:
                svc.job_manager.unsubscribe(sub)

        def do_GET(self) -> None:
            if not self._check_csrf_origin():
                return
            parsed = urlparse(self.path)
            path = parsed.path
            qs = parse_qs(parsed.query)
            try:
                if path == "/api/health":
                    self._send_json(HTTPStatus.OK, svc.health())
                elif path == "/api/system/status":
                    self._send_json(HTTPStatus.OK, svc.system_status())
                elif path == "/api/images/scan":
                    self._send_json(HTTPStatus.OK, svc.scan_images())
                elif path == "/api/wifi/scan":
                    subnets_raw = qs.get("subnets", [""])[0].strip()
                    subnets = [s.strip() for s in subnets_raw.split(",") if s.strip()] if subnets_raw else None
                    port_val = int(qs.get("port", ["7777"])[0])
                    self._send_json(HTTPStatus.OK, svc.scan_wifi(subnets=subnets, port=port_val))
                elif path == "/api/jobs":
                    self._send_json(HTTPStatus.OK, svc.list_jobs())
                elif path.startswith("/api/jobs/"):
                    job_id = path[len("/api/jobs/") :].strip("/")
                    self._send_json(HTTPStatus.OK, svc.get_job(job_id))
                elif path == "/api/events":
                    self._serve_sse()
                elif path.startswith("/api/"):
                    self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "code": "NOT_FOUND", "error": f"未知接口: {path}"})
                else:
                    self._serve_static(path)
            except Exception as exc:
                self._handle_error(exc)

        def do_POST(self) -> None:
            if not self._check_csrf_origin():
                return
            if self.headers.get_content_type() != "application/json":
                self.close_connection = True
                self._send_json(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, {"ok": False, "code": "INVALID_REQUEST", "error": "需要 application/json"})
                return
            parsed = urlparse(self.path)
            path = parsed.path
            try:
                body = self._read_json_body()
                if path == "/api/images/audit":
                    self._send_json(HTTPStatus.OK, svc.audit_image(body))
                elif path == "/api/images/diff":
                    self._send_json(HTTPStatus.OK, svc.diff_images(body))
                elif path == "/api/device/probe":
                    self._send_json(HTTPStatus.OK, svc.probe_device(body))
                elif path == "/api/jobs/start":
                    self._send_json(HTTPStatus.ACCEPTED, svc.start_job(body))
                elif path.startswith("/api/jobs/") and path.endswith("/cancel"):
                    job_id = path[len("/api/jobs/") : -len("/cancel")].strip("/")
                    self._send_json(HTTPStatus.OK, svc.cancel_job(job_id))
                else:
                    self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "code": "NOT_FOUND", "error": f"未知接口: {path}"})
            except Exception as exc:
                self._handle_error(exc)

    class _ReusableThreadingHTTPServer(ThreadingHTTPServer):
        allow_reuse_address = True
        daemon_threads = True

    server = _ReusableThreadingHTTPServer(("127.0.0.1", port), FlasherRequestHandler)
    server.flasher_service = svc  # type: ignore[attr-defined]
    return server
