"""USB Jiritsu 传输（camtool 通道）。

封装 ``tools/flash/camtool/cam.py``：

* 自检 ``doctor``
* 复位 ASTRA ``fail_v2`` 熔断计数
* 备份关键分区（nflasha15 / nflasha5 / nflasha2，只读）
* 安全部署 ``tools/cam_agent/prebuilt/zve10_agent.so``（先本地/远端 SHA-256 校验，
  仅在确认字节完全一致后才按需写 ``/etc/ld.so.preload``）

``cam.py`` / ``jiritsu_lib.py`` 会 ``import usb.core`` 并依赖 Sony-PMCA-RE，
导入失败时甚至直接 ``sys.exit``。因此这里全部做**延迟导入**，无 USB 驱动 / 无硬件
的环境下本模块仍可安全导入，并在 :meth:`UsbJiritsuTransport.probe` 中给出可读错误。
"""

from __future__ import annotations

import contextlib
import hashlib
import importlib
import importlib.util
import io
import os
import re
import sys
import threading
import time
from pathlib import Path
from typing import Any

try:  # pragma: no cover - 包导入
    from .. import safety
    from ..image_audit import human_size, parse_ext2_superblock, sha256_file
    from ..models import DeviceProbeResult, WbiStatus
    from . import (
        atomic_write_json,
        check_cancel,
        report,
        report_log,
    )
except ImportError:  # pragma: no cover - tools/flasher 直接进 sys.path
    import safety  # type: ignore
    from image_audit import human_size, parse_ext2_superblock, sha256_file  # type: ignore
    from models import DeviceProbeResult, WbiStatus  # type: ignore
    from transports import (  # type: ignore
        atomic_write_json,
        check_cancel,
        report,
        report_log,
    )

_REPO_ROOT_DEFAULT = Path(__file__).resolve().parents[3]

SONY_VID = 0x054C
MSC_PID = 0x0D95
SVC_PID = 0x0336

RESET_FUSE_COMMAND = (
    "echo 0 > /setting/astra/fail_v2; "
    "rm -rf /tmp/astra*; "
    "rm -rf /setting/astra/disable"
)

BACKUP_PARTITIONS = ("nflasha15", "nflasha5", "nflasha2")
AGENT_REMOTE_PATH = "/log/zve10_agent.so"
PRELOAD_PATH = "/etc/ld.so.preload"
PRELOAD_LIBEFENCE = "/usr/tool/libefence.so"

STAGE_DIR = "/log/camtool"


class UsbJiritsuError(RuntimeError):
    """USB Jiritsu 通道不可用或命令失败。"""


# ---------------------------------------------------------------------------
# 延迟导入
# ---------------------------------------------------------------------------

_CAM_MODULE: Any | None = None
_CAM_LOCK = threading.Lock()


def _camtool_dir() -> Path:
    return _REPO_ROOT_DEFAULT / "tools" / "flash" / "camtool"


def _describe_exception(exc: BaseException) -> str:
    if isinstance(exc, SystemExit):
        return str(exc.code) if exc.code not in (None, 0) else "SystemExit"
    return f"{type(exc).__name__}: {exc}"


def _import_camtool() -> Any:
    """导入 camtool 的 ``cam`` 模块；失败时抛 :class:`UsbJiritsuError`。"""

    global _CAM_MODULE
    with _CAM_LOCK:
        if _CAM_MODULE is not None:
            return _CAM_MODULE
        cam_dir = _camtool_dir()
        cam_path = cam_dir / "cam.py"
        if not cam_path.is_file():
            raise UsbJiritsuError(f"未找到 camtool: {cam_path}")
        if str(cam_dir) not in sys.path:
            sys.path.insert(0, str(cam_dir))
        try:
            # 用唯一模块名按路径加载，避免与 tools/cam_agent/client/cam.py 撞名
            spec = importlib.util.spec_from_file_location("zve10_camtool_cam", cam_path)
            if spec is None or spec.loader is None:
                raise UsbJiritsuError(f"无法加载 camtool: {cam_path}")
            module = importlib.util.module_from_spec(spec)
            sys.modules["zve10_camtool_cam"] = module
            spec.loader.exec_module(module)
        except UsbJiritsuError:
            raise
        except BaseException as exc:  # noqa: BLE001 - jiritsu_lib 会 sys.exit
            sys.modules.pop("zve10_camtool_cam", None)
            raise UsbJiritsuError(
                "camtool 不可用（需要 pyusb + Sony-PMCA-RE，且相机需绑定 libusb 驱动）: "
                + _describe_exception(exc)
            ) from exc
        _CAM_MODULE = module
        return module


def _import_jiritsu_lib() -> Any:
    cam_dir = _camtool_dir()
    if str(cam_dir) not in sys.path:
        sys.path.insert(0, str(cam_dir))
    cached = sys.modules.get("jiritsu_lib")
    if cached is not None:
        return cached
    return importlib.import_module("jiritsu_lib")


def _pyusb_pids() -> list[int]:
    try:
        import usb.backend.libusb1
        import usb.core
    except Exception as exc:  # noqa: BLE001
        raise UsbJiritsuError(f"pyusb 不可用: {_describe_exception(exc)}") from exc
    backend = None
    try:  # libusb-package 自带的 libusb-1.0.dll
        import libusb_package

        backend = usb.backend.libusb1.get_backend(
            find_library=libusb_package.find_library
        )
    except Exception:  # noqa: BLE001
        backend = None
    devices = list(usb.core.find(find_all=True, idVendor=SONY_VID, backend=backend))
    return sorted({int(device.idProduct) for device in devices})


# ---------------------------------------------------------------------------
# 只读探测（模块级，供 HTTP /probe 使用）
# ---------------------------------------------------------------------------


def probe_usb_msc_present() -> dict:
    """探测 Sony 相机的 MSC / SVC 模式，任何情况下都不抛异常。"""

    info: dict[str, Any] = {
        "present": False,
        "msc_present": False,
        "svc_present": False,
        "service_present": False,
        "pids": [],
        "mode_hint": "",
        "error": None,
    }
    try:
        module = _import_jiritsu_lib()
        pids = [int(pid) for pid in (module.present() or [])]
        info["pids"] = pids
        info["msc_present"] = MSC_PID in pids
        info["svc_present"] = SVC_PID in pids
        info["service_present"] = SVC_PID in pids
        info["present"] = bool(pids)
        hint = getattr(module, "mode_hint", None)
        if callable(hint):
            try:
                info["mode_hint"] = str(hint(pids))
            except Exception:  # noqa: BLE001
                info["mode_hint"] = ""
        return info
    except BaseException as exc:  # noqa: BLE001 - SystemExit 也要吞掉
        info["error"] = _describe_exception(exc)

    # 回退：直接用 pyusb 枚举 054C 设备
    try:
        pids = _pyusb_pids()
    except BaseException as exc:  # noqa: BLE001
        message = _describe_exception(exc)
        info["error"] = f"{info['error']} | {message}" if info["error"] else message
        return info
    info["pids"] = pids
    info["msc_present"] = MSC_PID in pids
    info["svc_present"] = SVC_PID in pids
    info["service_present"] = SVC_PID in pids
    info["present"] = bool(pids)
    if pids and not (MSC_PID in pids or SVC_PID in pids):
        info["mode_hint"] = "相机已连接但不在 MSC/SVC 模式"
    return info


# ---------------------------------------------------------------------------
# 传输
# ---------------------------------------------------------------------------


class UsbJiritsuTransport:
    """camtool USB 通道封装。"""

    transport = "usb_jiritsu"

    def __init__(
        self,
        repo_root: str | Path | None = None,
        cam_factory: Any = None,
    ) -> None:
        self.repo_root = (
            Path(repo_root).resolve() if repo_root else _REPO_ROOT_DEFAULT.resolve()
        )
        self.cache_dir = self.repo_root / "build_out" / ".flasher_cache"
        self.backup_dir = self.repo_root / "firmware" / "backup"
        self._cam_factory = cam_factory
        self._module_obj: Any | None = None
        self._lock = threading.RLock()

    # -- 基础设施 --------------------------------------------------------
    @property
    def address(self) -> str:
        return f"usb:054C:{MSC_PID:04X}/{SVC_PID:04X}"

    def _module(self) -> Any:
        with self._lock:
            if self._module_obj is not None:
                return self._module_obj
            if self._cam_factory is not None:
                module = self._cam_factory()
            else:
                module = _import_camtool()
            self._module_obj = module
            return module

    def _read_remote(self, remote: str) -> bytes:
        module = self._module()
        response, data = module.read(remote)
        if response != 1:
            raise UsbJiritsuError(f"读取 {remote} 失败（resp={response}）")
        return bytes(data)

    def _write_remote(self, remote: str, data: bytes) -> None:
        module = self._module()
        response, _out = module.write(remote, bytes(data))
        if response != 1:
            raise UsbJiritsuError(f"写入 {remote} 失败（resp={response}）")

    def _read_text(self, remote: str, default: str = "") -> str:
        try:
            return self._read_remote(remote).decode("latin-1", "replace")
        except UsbJiritsuError:
            return default

    def _run(self, command: str, timeout: float = 25.0) -> tuple[int, str]:
        module = self._module()
        return module.sh(command, timeout=timeout)

    def _slice_bytes(self, partition: str, offset: int, length: int) -> bytes:
        """用 ``dd`` 只取分区的一小段，避免整块读 300 MB。"""

        if offset < 0 or length <= 0:
            raise ValueError("offset/length 非法")
        if os.name == "nt":  # pragma: no cover - 仅提示
            pass
        sectors = (offset % 512 + length + 511) // 512
        skip = offset // 512
        stage = f"{STAGE_DIR}/flasher_probe.bin"
        self._run(f"mkdir -p {STAGE_DIR} 2>/dev/null", timeout=10.0)
        code, output = self._run(
            f"dd if=/dev/{partition} of={stage} bs=512 skip={skip} count={sectors} 2>/dev/null",
            timeout=30.0,
        )
        if code != 0:
            raise UsbJiritsuError(f"read /dev/{partition}@0x{offset:X} 失败: {output.strip()}")
        try:
            blob = self._read_remote(stage)
        finally:
            try:
                self._run(f"rm -f {stage}", timeout=10.0)
            except Exception:  # noqa: BLE001
                pass
        lead = offset % 512
        return blob[lead : lead + length]

    def close(self) -> None:
        with self._lock:
            module, self._module_obj = self._module_obj, None
        if module is None:
            return
        conn = getattr(module, "C", None)
        if callable(conn):
            try:
                conn().stop()
            except Exception:  # noqa: BLE001
                pass

    # -- 自检 ------------------------------------------------------------
    def doctor(self) -> dict:
        module = self._module()
        buffer = io.StringIO()
        exit_code = 1
        error: str | None = None
        try:
            with contextlib.redirect_stdout(buffer):
                exit_code = int(module.cmd_doctor() or 0)
        except SystemExit as exc:
            exit_code = int(exc.code) if isinstance(exc.code, int) else 1
            error = _describe_exception(exc)
        except Exception as exc:  # noqa: BLE001
            error = _describe_exception(exc)
        output = buffer.getvalue()
        sections = [
            match.group(1).strip()
            for match in re.finditer(r"^==\s*(.+?)\s*==\s*$", output, re.MULTILINE)
        ]
        return {
            "transport": self.transport,
            "ok": exit_code == 0 and error is None,
            "exit_code": exit_code,
            "output": output,
            "sections": sections,
            "error": error,
        }

    def probe(self) -> DeviceProbeResult:
        result = DeviceProbeResult(
            transport=self.transport, connected=False, address=self.address
        )
        try:
            module = self._module()
            module.C()
        except BaseException as exc:  # noqa: BLE001 - SystemExit 也要变成可读错误
            result.error = _describe_exception(exc)
            result.notes.append(
                "USB Jiritsu 通道不可用：请确认相机处于 MSC/SVC 模式，"
                "并用 Zadig 将 054C:0D95 绑定到 WinUSB/libusbK"
            )
            return result

        result.connected = True
        notes: list[str] = []

        try:
            version = self._run("cat /version.txt 2>/dev/null", timeout=15.0)[1].strip()
            if version:
                result.identity = version
                notes.append(f"相机版本: {version}")
        except Exception as exc:  # noqa: BLE001
            notes.append(f"读取 /version.txt 失败: {_describe_exception(exc)}")

        parts = getattr(module, "PARTS", {}) or {}
        partitions: dict[str, dict] = {}
        for name, spec in parts.items():
            try:
                if isinstance(spec, dict):
                    size = int(spec.get("size") or 0)
                    mount = str(spec.get("mount") or "")
                else:
                    size = int(spec[0])
                    mount = str(spec[1]) if len(spec) > 1 else ""
            except (TypeError, ValueError, IndexError):
                continue
            partitions[str(name)] = {
                "path": f"/dev/{name}",
                "size_bytes": size,
                "mount": mount,
            }
        result.partitions = partitions
        if safety.FLASH_PARTITION in partitions:
            size = partitions[safety.FLASH_PARTITION]["size_bytes"]
            if size == safety.EXPECTED_A15_SIZE:
                notes.append(f"nflasha15 尺寸正常（{human_size(size)}）")
            else:
                notes.append(
                    f"nflasha15 尺寸异常: {size:,} B"
                    f"（期望 {safety.EXPECTED_A15_SIZE:,} B）"
                )

        try:
            head = self._slice_bytes(safety.FLASH_PARTITION, 0, 4096)
            result.superblock = parse_ext2_superblock(head)
            if result.superblock.valid_ext2:
                notes.append(
                    f"ext2 超级块有效：{result.superblock.blocks_count:,} 块 × "
                    f"{result.superblock.block_size} B"
                )
            else:
                notes.append(f"ext2 超级块无效（magic=0x{result.superblock.magic:04X}）")
        except Exception as exc:  # noqa: BLE001
            notes.append(f"读取 ext2 超级块失败: {_describe_exception(exc)}")

        try:
            head = self._slice_bytes(safety.WBI_PARTITION, 0, safety.WBI_HEADER_SIZE)
            result.wbi = WbiStatus(
                present=len(head) == safety.WBI_HEADER_SIZE and head.startswith(b"WBI1"),
                magic_ascii=head[:4].decode("latin-1", "replace"),
                head_hex=head[:64].hex(),
                nonzero_bytes=sum(1 for byte in head if byte),
                matches_factory=self._match_factory_wbi(head),
            )
            if result.wbi.present:
                notes.append(f"WBI1 存在（magic={result.wbi.magic_ascii!r}）")
        except Exception as exc:  # noqa: BLE001
            notes.append(f"读取 WBI1 失败: {_describe_exception(exc)}")

        try:
            fail_v2 = self._run("cat /setting/astra/fail_v2 2>/dev/null", timeout=15.0)[1]
            result.fail_v2 = fail_v2.strip() or "0"
            notes.append(f"ASTRA fail_v2 = {result.fail_v2}")
        except Exception as exc:  # noqa: BLE001
            notes.append(f"读取 fail_v2 失败: {_describe_exception(exc)}")

        result.notes = notes
        return result

    def _match_factory_wbi(self, head: bytes) -> bool | None:
        candidate = self.backup_dir / "nflasha5.bin"
        try:
            if candidate.is_file():
                with open(candidate, "rb") as handle:
                    return handle.read(safety.WBI_HEADER_SIZE) == head
        except OSError:
            return None
        return None

    # -- 熔断复位 --------------------------------------------------------
    def reset_astra_fuse(self, reporter: Any = None) -> dict:
        module = self._module()
        report(reporter, phase="reset_fuse", message="复位 ASTRA fail_v2 熔断计数 ...")
        report_log(reporter, f"[*] 执行: {RESET_FUSE_COMMAND}")
        code, output = module.sh(RESET_FUSE_COMMAND, timeout=25.0)
        fail_v2 = ""
        try:
            fail_v2 = module.sh(
                f"cat /setting/astra/fail_v2 2>/dev/null", timeout=15.0
            )[1].strip()
        except Exception:  # noqa: BLE001
            fail_v2 = ""
        report_log(reporter, f"[+] fail_v2 -> {fail_v2 or '0'}")
        return {
            "transport": self.transport,
            "command": RESET_FUSE_COMMAND,
            "exit_code": int(code),
            "output": output,
            "fail_v2": fail_v2 or "0",
        }

    # -- 部署 Wi-Fi Agent ------------------------------------------------
    def deploy_wifi_agent(
        self,
        agent_so_path: str | Path | None = None,
        *,
        enable_preload: bool = False,
        reporter: Any = None,
    ) -> dict:
        module = self._module()
        source = (
            Path(agent_so_path)
            if agent_so_path
            else self.repo_root / "tools" / "cam_agent" / "prebuilt" / "zve10_agent.so"
        )
        if not source.is_file():
            raise FileNotFoundError(f"Agent 本地文件不存在: {source}")
        blob = source.read_bytes()
        local_sha = hashlib.sha256(blob).hexdigest()
        report(
            reporter,
            phase="deploy",
            message=f"部署 {source.name}（{human_size(len(blob))}）...",
        )

        remote_sha: str | None = None
        reused = False
        try:
            remote_sha = hashlib.sha256(self._read_remote(AGENT_REMOTE_PATH)).hexdigest()
        except UsbJiritsuError:
            remote_sha = None

        if remote_sha == local_sha:
            reused = True
            report_log(reporter, f"[=] 远端 {AGENT_REMOTE_PATH} SHA-256 已一致，跳过写入")
        else:
            staging = AGENT_REMOTE_PATH + ".tmp"
            report_log(reporter, f"[*] 上传 → {staging}（{human_size(len(blob))}）")
            self._write_remote(staging, blob)
            back = self._read_remote(staging)
            staging_sha = hashlib.sha256(back).hexdigest()
            if staging_sha != local_sha:
                raise UsbJiritsuError(
                    f"Agent 写入后校验失败: 本地 {local_sha} != 远端 {staging_sha}"
                )
            code, output = module.sh(
                f"mv -f {staging} {AGENT_REMOTE_PATH}", timeout=15.0
            )
            if code != 0:
                raise UsbJiritsuError(f"重命名 Agent 失败: {output.strip()}")
            remote_sha = staging_sha

        # 最终回读确认（SHA-256 完全一致才允许进入 preload 步骤）
        verified_blob = self._read_remote(AGENT_REMOTE_PATH)
        verified_sha = hashlib.sha256(verified_blob).hexdigest()
        if verified_sha != local_sha:
            raise UsbJiritsuError(
                f"Agent 远端校验失败: 本地 {local_sha} != 远端 {verified_sha}，已中止"
            )
        report_log(reporter, f"[+] Agent SHA-256 校验通过: {local_sha[:16]}…")

        preload_written = False
        preload_text = ""
        if enable_preload:
            preload_text = self._enable_preload(reporter)
            preload_written = True

        report(reporter, phase="done", message="Wi-Fi Agent 部署完成", progress_pct=100.0)
        return {
            "transport": self.transport,
            "source": str(source),
            "remote": AGENT_REMOTE_PATH,
            "size_bytes": len(blob),
            "local_sha256": local_sha,
            "remote_sha256": remote_sha,
            "verified_sha256": verified_sha,
            "reused": reused,
            "preload_enabled": bool(enable_preload),
            "preload_path": PRELOAD_PATH if preload_written else None,
            "preload_content": preload_text or None,
        }

    def _enable_preload(self, reporter: Any = None) -> str:
        """所有 SHA-256 校验通过后，才允许把 Agent 加入 ``/etc/ld.so.preload``。"""

        safety.assert_path_not_forbidden(PRELOAD_PATH)
        current = self._read_text(PRELOAD_PATH, default="")
        lines = [line.strip() for line in current.splitlines() if line.strip()]
        if AGENT_REMOTE_PATH not in lines:
            lines = [line for line in lines if line != AGENT_REMOTE_PATH]
            # libefence 必须排在 Agent 之前（与仓库既有部署顺序一致）
            if lines and lines[0] != PRELOAD_LIBEFENCE:
                lines.insert(0, PRELOAD_LIBEFENCE)
            lines.append(AGENT_REMOTE_PATH)
            payload = ("\n".join(lines) + "\n").encode("utf-8")
            self._write_remote(PRELOAD_PATH, payload)
            back = self._read_text(PRELOAD_PATH)
            if AGENT_REMOTE_PATH not in back:
                raise UsbJiritsuError("写入 /etc/ld.so.preload 后回读校验失败")
        report_log(reporter, f"[*] /etc/ld.so.preload 已包含 {AGENT_REMOTE_PATH}")
        return "\n".join(lines) + "\n"

    # -- 备份 ------------------------------------------------------------
    def _normalize_partitions(self, partitions: Any) -> list[str]:
        if partitions is None:
            return list(BACKUP_PARTITIONS)
        if isinstance(partitions, str):
            raw = [item for item in re.split(r"[,;\s]+", partitions) if item]
        else:
            raw = [str(item) for item in partitions if str(item).strip()]
        names: list[str] = []
        for item in raw:
            name = item.strip()
            if name.startswith("/dev/"):
                name = name[len("/dev/") :]
            if not name:
                continue
            if name not in BACKUP_PARTITIONS:
                raise UsbJiritsuError(
                    f"不支持备份分区 {name!r}（允许: {', '.join(BACKUP_PARTITIONS)}）"
                )
            if name not in names:
                names.append(name)
        if not names:
            raise UsbJiritsuError("backup_partitions 未指定任何分区")
        return names

    def backup_partitions(
        self,
        output_dir: str | Path,
        *,
        partitions: Any = None,
        reporter: Any = None,
        cancel_event: Any = None,
    ) -> dict:
        module = self._module()
        names = self._normalize_partitions(partitions)
        out = Path(output_dir)
        out.mkdir(parents=True, exist_ok=True)

        parts = getattr(module, "PARTS", {}) or {}

        dumped: list[dict] = []
        errors: list[str] = []
        for name in names:
            check_cancel(cancel_event, reporter)
            expected = 0
            spec = parts.get(name)
            try:
                if isinstance(spec, dict):
                    expected = int(spec.get("size") or 0)
                elif spec:
                    expected = int(spec[0])
            except (TypeError, ValueError, IndexError):
                expected = 0

            report_log(
                reporter,
                f"[*] 备份 {name}（{human_size(expected) if expected else '尺寸未知'}）",
            )
            target = out / f"{name}.bin"
            if target.exists():
                raise FileExistsError(f"拒绝覆盖已有备份: {target}")
            try:
                module.cmd_backup([name], output_dir=out)
            except SystemExit as exc:
                errors.append(f"{name}: {_describe_exception(exc)}")
                continue
            except Exception as exc:  # noqa: BLE001
                errors.append(f"{name}: {_describe_exception(exc)}")
                continue

            if not target.is_file():
                errors.append(f"{name}: camtool 未生成 {target}")
                continue
            try:
                size = target.stat().st_size
                digest = sha256_file(target)
            except OSError as exc:
                errors.append(f"{name}: {exc}")
                continue
            dumped.append(
                {
                    "partition": name,
                    "path": str(target),
                    "size_bytes": size,
                    "sha256": digest,
                    "expected_bytes": expected,
                    "size_ok": (expected == 0 or expected == size),
                    "source": str(target),
                }
            )
            if expected and size != expected:
                errors.append(f"{name}: 尺寸 {size:,} B != 期望 {expected:,} B")

        manifest = {
            "transport": self.transport,
            "created_at": time.time(),
            "output_dir": str(out),
            "requested": names,
            "partitions": dumped,
            "errors": errors,
        }
        atomic_write_json(out / "backup_metadata.json", manifest)
        report(reporter, phase="done", message="USB 备份完成", progress_pct=100.0)
        return manifest
