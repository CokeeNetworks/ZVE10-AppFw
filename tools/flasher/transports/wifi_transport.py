"""Wi-Fi（TCP 7777 ``zve10_agent``）传输。

协议实现参考 ``tools/cam_agent/agent.c``：

* ``PING`` → ``PONG``
* ``RUN <n>`` + n 字节命令 → ``OUT <m>`` + m 字节输出
* ``SIZE <path>`` → ``SIZE <n>``
* ``GET <off> <len> <path>`` → ``DATA <n>`` + n 字节
* ``PUT <total>`` + ``path\\0`` + 数据 → ``OK``
* ``WR <off> <len>`` + ``path\\0`` + len 字节 → ``OK``
* ``SYNC`` → ``OK``

刷写只允许 ``/dev/nflasha15``（白名单），写后必须 ``SYNC`` + ``GET`` 回读核验。
"""

from __future__ import annotations

import hashlib
import ipaddress
import os
import re
import socket
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Any

try:  # pragma: no cover - 包导入
    from .. import safety
    from ..image_audit import estimate_write_seconds, human_size, parse_ext2_superblock, require_image
    from ..job_manager import JobCancelled
    from ..models import DeviceProbeResult, WbiStatus
    from . import (
        BLOCK_ACTIVE,
        BLOCK_ERROR,
        BLOCK_PENDING,
        BLOCK_SKIP,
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
    from image_audit import estimate_write_seconds, human_size, parse_ext2_superblock, require_image  # type: ignore
    from job_manager import JobCancelled  # type: ignore
    from models import DeviceProbeResult, WbiStatus  # type: ignore
    from transports import (  # type: ignore
        BLOCK_ACTIVE,
        BLOCK_ERROR,
        BLOCK_PENDING,
        BLOCK_SKIP,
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
_REPO_ROOT_DEFAULT = Path(__file__).resolve().parents[3]

DEFAULT_PORT = 7777
WIFI_FLASH_DEVICE = "/dev/nflasha15"
WIFI_WBI_DEVICE = "/dev/nflasha5"
WIFI_AGENT_VERSION_PATH = "/version.txt"
WIFI_FAIL_V2_PATH = "/setting/astra/fail_v2"

#: 熔断计数复位（与 README / docs/hardware-flashing-and-recovery.md 一致）。
RESET_FUSE_COMMAND = (
    "echo 0 > /setting/astra/fail_v2; "
    "rm -rf /tmp/astra*; "
    "rm -rf /setting/astra/disable"
)

BOOT_LOG_PATHS = (
    "/log/astra/boot.log",
    "/log/boot.log",
    "/log/kernel.log",
    "/log/syslog.log",
    "/log/messages",
    "/tmp/astra_boot.log",
)
MAX_REMOTE_READ = 8 * 1024 * 1024
MAX_BOOT_LOG_BYTES = 8 * 1024 * 1024


class WifiAgentError(RuntimeError):
    """相机 Agent 返回 ``ERR ...``。"""

    def __init__(self, message: str):
        super().__init__(message)
        self.code = message.split()[0] if message else "ERR"


# ---------------------------------------------------------------------------
# 客户端
# ---------------------------------------------------------------------------


class WifiAgentClient:
    """同步阻塞的 TCP 7777 客户端（线程安全：每个实例独占一条连接）。"""

    def __init__(self, ip: str, port: int = DEFAULT_PORT, timeout: float = 20.0):
        self.ip = str(ip).strip()
        self.port = int(port)
        self.timeout = float(timeout)
        self._sock: socket.socket | None = None
        self._reader = None
        self._lock = threading.RLock()

    # -- 连接管理 --------------------------------------------------------
    def connect(self, timeout: float | None = None) -> "WifiAgentClient":
        with self._lock:
            if self._sock is not None:
                return self
            effective = self.timeout if timeout is None else max(0.05, float(timeout))
            sock = socket.create_connection((self.ip, self.port), timeout=effective)
            sock.settimeout(effective)
            try:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            except OSError:  # pragma: no cover
                pass
            self._sock = sock
            self._reader = sock.makefile("rb")
            return self

    def close(self) -> None:
        with self._lock:
            reader, self._reader = self._reader, None
            sock, self._sock = self._sock, None
        if reader is not None:
            try:
                reader.close()
            except OSError:  # pragma: no cover
                pass
        if sock is not None:
            try:
                sock.close()
            except OSError:  # pragma: no cover
                pass

    def __enter__(self) -> "WifiAgentClient":
        return self.connect()

    def __exit__(self, exc_type, exc, tb) -> bool:
        self.close()
        return False

    def _ensure(self) -> None:
        if self._sock is None:
            self.connect()

    # -- 低层 IO ---------------------------------------------------------
    def _send(self, data: bytes) -> None:
        self._ensure()
        assert self._sock is not None
        self._sock.sendall(data)

    def _read_line(self) -> str:
        self._ensure()
        assert self._reader is not None
        raw = self._reader.readline()
        if not raw:
            raise ConnectionError(f"Wi-Fi Agent {self.ip}:{self.port} 连接已关闭")
        return raw.decode("utf-8", "replace").rstrip("\r\n")

    def _read_exact(self, size: int) -> bytes:
        if size <= 0:
            return b""
        assert self._reader is not None
        chunks: list[bytes] = []
        remaining = int(size)
        while remaining > 0:
            blob = self._reader.read(remaining)
            if not blob:
                raise ConnectionError(f"Wi-Fi Agent {self.ip}:{self.port} 数据流中断")
            chunks.append(blob)
            remaining -= len(blob)
        return b"".join(chunks)

    @staticmethod
    def _raise_error(line: str) -> None:
        raise WifiAgentError(line[3:].strip() or line)

    def _check_ok(self) -> None:
        line = self._read_line()
        if line.startswith("ERR"):
            self._raise_error(line)
        if line.strip() != "OK":
            raise RuntimeError(f"Wi-Fi Agent 响应异常: {line!r}")

    # -- 协议 ------------------------------------------------------------
    def ping(self) -> bool:
        self._send(b"PING\n")
        return self._read_line().strip().startswith("PONG")

    def run(self, cmd: str | bytes) -> str:
        payload = cmd.encode("utf-8") if isinstance(cmd, str) else bytes(cmd)
        if len(payload) > 16 * 1024 * 1024:
            raise ValueError("RUN 命令过长（> 16 MiB）")
        self._send(b"RUN " + str(len(payload)).encode("ascii") + b"\n")
        self._send(payload)
        line = self._read_line()
        if line.startswith("ERR"):
            self._raise_error(line)
        if not line.startswith("OUT "):
            raise RuntimeError(f"RUN 响应异常: {line!r}")
        size = int(line.split()[1])
        return self._read_exact(size).decode("utf-8", "replace")

    def size(self, remote_path: str) -> int:
        remote = str(remote_path).encode("utf-8")
        self._send(b"SIZE " + remote + b"\n")
        line = self._read_line()
        if line.startswith("ERR"):
            self._raise_error(line)
        if not line.startswith("SIZE "):
            raise RuntimeError(f"SIZE 响应异常: {line!r}")
        return int(line.split()[1])

    def exists(self, remote_path: str) -> bool:
        try:
            self.size(remote_path)
            return True
        except WifiAgentError:
            return False

    def get_chunk(self, remote_path: str, offset: int, length: int) -> bytes:
        if length <= 0:
            return b""
        if length > MAX_REMOTE_READ:
            raise ValueError(f"单次 GET 过大: {length} B（上限 {MAX_REMOTE_READ} B）")
        remote = str(remote_path).encode("utf-8")
        self._send(
            b"GET "
            + str(int(offset)).encode("ascii")
            + b" "
            + str(int(length)).encode("ascii")
            + b" "
            + remote
            + b"\n"
        )
        line = self._read_line()
        if line.startswith("ERR"):
            self._raise_error(line)
        if not line.startswith("DATA "):
            raise RuntimeError(f"GET 响应异常: {line!r}")
        return self._read_exact(int(line.split()[1]))

    def put_bytes(self, remote_path: str, data: bytes) -> None:
        safety.assert_path_not_forbidden(remote_path)
        remote = str(remote_path).encode("utf-8")
        blob = bytes(data)
        total = len(remote) + 1 + len(blob)
        self._send(b"PUT " + str(total).encode("ascii") + b"\n")
        self._send(remote + b"\x00")
        for offset in range(0, len(blob), 1024 * 1024):
            self._send(blob[offset : offset + 1024 * 1024])
        self._check_ok()

    def wr_chunk(self, remote_path: str, offset: int, data: bytes) -> None:
        # 铁律：Wi-Fi 原始写入只允许 /dev/nflasha15
        safety.assert_wifi_target_device(remote_path)
        safety.assert_path_not_forbidden(remote_path)
        remote = str(remote_path).encode("utf-8")
        blob = bytes(data)
        self._send(
            b"WR "
            + str(int(offset)).encode("ascii")
            + b" "
            + str(len(blob)).encode("ascii")
            + b"\n"
        )
        self._send(remote + b"\x00")
        self._send(blob)
        self._check_ok()

    def sync(self) -> None:
        self._send(b"SYNC\n")
        self._check_ok()


# ---------------------------------------------------------------------------
# 自动扫描
# ---------------------------------------------------------------------------


def _normalize_network(value: str):
    text = str(value or "").strip()
    if not text:
        return None
    for candidate in (text, text + "/24"):
        try:
            return ipaddress.IPv4Network(candidate, strict=False)
        except ValueError:
            continue
    return None


def _network_hosts(network, max_hosts: int) -> list[str]:
    if network is None:
        return []
    if network.prefixlen >= 32:
        return [str(network.network_address)]
    if network.prefixlen == 31:
        return [str(network.network_address), str(network.broadcast_address)]
    hosts: list[str] = []
    for address in network.hosts():
        hosts.append(str(address))
        if len(hosts) >= max_hosts:
            break
    return hosts


def _local_ipv4_addresses() -> set[str]:
    addresses: set[str] = set()
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            candidate = info[4][0]
            if not candidate.startswith("127."):
                addresses.add(candidate)
    except OSError:
        pass
    try:
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            probe.connect(("8.8.8.8", 80))
            candidate = probe.getsockname()[0]
            if not candidate.startswith("127."):
                addresses.add(candidate)
        except OSError:
            pass
        finally:
            probe.close()
    except OSError:  # pragma: no cover
        pass
    return addresses


def _local_networks() -> list:
    networks = []
    for address in sorted(_local_ipv4_addresses()):
        network = _normalize_network(f"{address}/24")
        if network is not None and network not in networks:
            networks.append(network)
    return networks


def _arp_hosts() -> set[str]:
    hosts: set[str] = set()
    if os.name == "nt":
        try:
            completed = subprocess.run(
                ["arp", "-a"], capture_output=True, text=True, timeout=5
            )
        except (OSError, subprocess.SubprocessError):  # pragma: no cover
            return hosts
        for match in re.finditer(
            r"(\d{1,3}(?:\.\d{1,3}){3})\s+([0-9a-fA-F]{2}(?:[-:][0-9a-fA-F]{2}){5})",
            completed.stdout or "",
        ):
            mac = re.sub(r"[-:]", "", match.group(2)).lower()
            if mac not in ("000000000000", "ffffffffffff"):
                hosts.add(match.group(1))
        return hosts
    try:
        lines = Path("/proc/net/arp").read_text("utf-8", "replace").splitlines()[1:]
    except OSError:  # pragma: no cover
        return hosts
    for line in lines:
        parts = line.split()
        if len(parts) >= 4 and parts[3] != "00:00:00:00:00:00":
            hosts.add(parts[0])
    return hosts


def _probe_wifi_agent(ip: str, port: int, timeout: float, sources: set[str]) -> dict | None:
    started = time.monotonic()
    client = WifiAgentClient(ip, port, timeout=timeout)
    try:
        client.connect(timeout=timeout)
        if not client.ping():
            return None
        latency = (time.monotonic() - started) * 1000.0
    except (OSError, ConnectionError, RuntimeError, ValueError):
        return None
    finally:
        client.close()
    return {
        "ip": ip,
        "port": int(port),
        "latency_ms": round(latency, 1),
        "source": "+".join(sorted(sources)) if sources else "subnet",
    }


def scan_wifi_agents(
    subnets: list[str] | None = None,
    port: int = DEFAULT_PORT,
    timeout: float = 0.35,
    max_hosts: int = 254,
) -> list[dict]:
    """并发探测 TCP 7777，并用 ``PING`` → ``PONG`` 确认是真正的相机 Agent。"""

    port = int(port)
    timeout = max(0.05, float(timeout))
    max_hosts = max(1, int(max_hosts))

    targets: dict[str, set[str]] = {}
    explicit = [str(item).strip() for item in (subnets or []) if str(item).strip()]
    if explicit:
        for item in explicit:
            network = _normalize_network(item)
            if network is None:
                continue
            for host in _network_hosts(network, max_hosts):
                targets.setdefault(host, set()).add("subnet")
    else:
        for network in _local_networks():
            for host in _network_hosts(network, max_hosts):
                targets.setdefault(host, set()).add("subnet")
        for host in _arp_hosts():
            targets.setdefault(host, set()).add("arp")
    # 本机回环永远探测一次（模拟 Agent / 自测用）
    targets.setdefault("127.0.0.1", set()).add("loopback")

    if not targets:
        return []

    results: list[dict] = []
    workers = min(128, len(targets))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        futures = {
            pool.submit(_probe_wifi_agent, host, port, timeout, sources): host
            for host, sources in targets.items()
        }
        for future in as_completed(futures):
            try:
                found = future.result()
            except Exception:  # pragma: no cover - 单个探测异常不影响整体
                found = None
            if found:
                results.append(found)
    results.sort(key=lambda item: (item["latency_ms"], item["ip"]))
    return results


# ---------------------------------------------------------------------------
# 刷写通道
# ---------------------------------------------------------------------------


def _diff_chunk_indices(image: Path, base: Path, chunk: int) -> list[int]:
    indices: list[int] = []
    with open(image, "rb") as left, open(base, "rb") as right:
        index = 0
        while True:
            left_block = left.read(chunk)
            if not left_block:
                break
            right_block = right.read(chunk)
            if left_block != right_block:
                indices.append(index)
            index += 1
    return indices


class WifiFlashTransport:
    """通过相机内置 Agent 刷写 ``nflasha15``。"""

    transport = "wifi"

    def __init__(
        self,
        ip: str,
        port: int = DEFAULT_PORT,
        timeout: float = 20.0,
        repo_root: str | Path | None = None,
    ) -> None:
        self.ip = str(ip or "").strip()
        if not self.ip:
            raise ValueError("Wi-Fi 传输需要相机 IP 地址")
        self.port = int(port)
        self.timeout = float(timeout)
        self.repo_root = (
            Path(repo_root).resolve() if repo_root else _REPO_ROOT_DEFAULT.resolve()
        )
        self.cache_dir = self.repo_root / "build_out" / ".flasher_cache"
        self.progress_dir = self.cache_dir / "progress"
        self.backup_dir = self.repo_root / "firmware" / "backup"
        self._client: WifiAgentClient | None = None
        self._lock = threading.RLock()

    # -- 连接 ------------------------------------------------------------
    @property
    def address(self) -> str:
        return f"{self.ip}:{self.port}"

    def _connect(self) -> WifiAgentClient:
        with self._lock:
            if self._client is not None:
                return self._client
            client = WifiAgentClient(self.ip, self.port, self.timeout)
            client.connect()
            try:
                if not client.ping():
                    raise RuntimeError("相机未响应 PING（Agent 可能未启动）")
            except Exception:
                client.close()
                raise
            self._client = client
            return client

    def close(self) -> None:
        with self._lock:
            client, self._client = self._client, None
        if client is not None:
            client.close()

    # -- 探测 ------------------------------------------------------------
    def probe(self) -> DeviceProbeResult:
        result = DeviceProbeResult(
            transport="wifi", connected=False, address=self.address, identity="zve10_agent"
        )
        try:
            client = self._connect()
        except Exception as exc:  # noqa: BLE001 - 探测失败要可读
            result.error = f"{type(exc).__name__}: {exc}"
            result.notes.append(
                "请确认相机已启动 Wi-Fi Agent（可用 USB Jiritsu 通道 deploy_wifi_agent 部署）"
            )
            return result

        result.connected = True
        notes: list[str] = []

        try:
            size = client.size(WIFI_FLASH_DEVICE)
            result.partitions = {
                safety.FLASH_PARTITION: {
                    "path": WIFI_FLASH_DEVICE,
                    "size_bytes": size,
                    "start_bytes": None,
                }
            }
            if size == safety.EXPECTED_A15_SIZE:
                notes.append(f"{WIFI_FLASH_DEVICE} 尺寸正常（{size:,} B）")
            else:
                notes.append(
                    f"{WIFI_FLASH_DEVICE} 尺寸异常: {size:,} B"
                    f"（期望 {safety.EXPECTED_A15_SIZE:,} B）"
                )
        except WifiAgentError as exc:
            notes.append(f"{WIFI_FLASH_DEVICE} 不可读: {exc}")

        try:
            head = client.get_chunk(WIFI_FLASH_DEVICE, 0, 4096)
            result.superblock = parse_ext2_superblock(head)
            if result.superblock.valid_ext2:
                notes.append(
                    f"ext2 超级块有效：{result.superblock.blocks_count:,} 块 × "
                    f"{result.superblock.block_size} B"
                )
            else:
                notes.append(f"ext2 超级块无效（magic=0x{result.superblock.magic:04X}）")
        except (WifiAgentError, OSError) as exc:
            notes.append(f"读取 ext2 超级块失败: {exc}")

        try:
            head = client.get_chunk(WIFI_WBI_DEVICE, 0, safety.WBI_HEADER_SIZE)
            result.wbi = WbiStatus(
                present=len(head) == safety.WBI_HEADER_SIZE and head.startswith(b"WBI1"),
                magic_ascii=head[:4].decode("latin-1", "replace"),
                head_hex=head[:64].hex(),
                nonzero_bytes=sum(1 for byte in head if byte),
                matches_factory=None,
            )
            if result.wbi.present:
                notes.append(
                    f"WBI1 存在（magic={result.wbi.magic_ascii!r}，"
                    f"非零 {result.wbi.nonzero_bytes}/512 B）"
                )
        except WifiAgentError as exc:
            notes.append(f"读取 WBI1 失败: {exc}")

        try:
            result.fail_v2 = client.run(f"cat {WIFI_FAIL_V2_PATH} 2>/dev/null").strip() or "0"
            notes.append(f"ASTRA fail_v2 = {result.fail_v2}")
        except (WifiAgentError, OSError) as exc:
            notes.append(f"读取 fail_v2 失败: {exc}")

        try:
            version = client.run(f"cat {WIFI_AGENT_VERSION_PATH} 2>/dev/null").strip()
            if version:
                notes.append(f"相机版本: {version}")
        except (WifiAgentError, OSError):
            pass

        result.notes = notes
        return result

    # -- 熔断复位 --------------------------------------------------------
    def reset_astra_fuse(self, reporter: Any = None) -> dict:
        client = self._connect()
        report(reporter, phase="reset_fuse", message="复位 ASTRA fail_v2 熔断计数 ...")
        report_log(reporter, f"[*] 执行: {RESET_FUSE_COMMAND}")
        output = client.run(RESET_FUSE_COMMAND)
        client.sync()
        fail_v2 = ""
        try:
            fail_v2 = client.run(f"cat {WIFI_FAIL_V2_PATH} 2>/dev/null").strip()
        except (WifiAgentError, OSError):
            fail_v2 = ""
        report_log(reporter, f"[+] fail_v2 -> {fail_v2 or '0'}")
        return {
            "transport": "wifi",
            "ip": self.ip,
            "port": self.port,
            "command": RESET_FUSE_COMMAND,
            "output": output,
            "fail_v2": fail_v2 or "0",
        }

    # -- 刷写 ------------------------------------------------------------
    def _progress_path(self, image_sha: str) -> Path:
        return self.progress_dir / f"wifi_{safety.FLASH_PARTITION}_{image_sha[:16]}.json"

    def _save_progress(
        self,
        path: Path,
        image: Path,
        image_sha: str,
        size: int,
        completed: set[int],
        chunk: int,
    ) -> None:
        atomic_write_json(
            path,
            {
                "engine": "wifi_wr",
                "chunk_bytes": chunk,
                "partition": safety.FLASH_PARTITION,
                "device": WIFI_FLASH_DEVICE,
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
        auto_reset_fuse: bool = True,
        reporter: Any = None,
        cancel_event: threading.Event | None = None,
    ) -> dict:
        image = Path(image_path)
        if not image.is_file():
            raise FileNotFoundError(f"镜像不存在: {image}")

        chunk = int(chunk_kb) * 1024
        if chunk <= 0 or chunk % safety.SPARSE_BLK != 0:
            raise ValueError(f"chunk_kb 必须是 {safety.SPARSE_BLK // 1024} KiB 的整数倍: {chunk_kb}")
        if chunk > MAX_REMOTE_READ:
            raise ValueError(f"chunk_kb 过大（单块上限 {MAX_REMOTE_READ // 1024} KiB）")
        size = image.stat().st_size
        safety.assert_valid_image_size(size, chunk_size=chunk)
        safety.assert_wifi_target_device(WIFI_FLASH_DEVICE)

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
            indices = _diff_chunk_indices(image, base, chunk)
            mode = "diff"
        else:
            indices = list(range(size // chunk))
            mode = "full"
        offsets = [index * chunk for index in indices]
        total_units = len(offsets)
        diff_bytes = len(offsets) * chunk

        progress_path = self._progress_path(image_sha)
        completed = set() if reset_progress else resume_offsets(
            progress_path, engine="wifi_wr", partition=safety.FLASH_PARTITION,
            device=WIFI_FLASH_DEVICE, image_sha256=image_sha, size_bytes=size, chunk_bytes=chunk,
        )
        completed.intersection_update(offsets)
        pending = [offset for offset in offsets if offset not in completed]
        pending_bytes = len(pending) * chunk

        if dry_run:
            return {
                "transport": "wifi",
                "mode": mode,
                "dry_run": True,
                "ip": self.ip,
                "port": self.port,
                "device": WIFI_FLASH_DEVICE,
                "image": str(image),
                "image_sha256": image_sha,
                "size_bytes": size,
                "chunk_bytes": chunk,
                "total_chunks": total_units,
                "pending_chunks": len(pending),
                "changed_bytes": diff_bytes,
                "pending_bytes": pending_bytes,
                "resumed_chunks": total_units - len(pending),
                "progress_file": str(progress_path),
                "estimate_sec": estimate_write_seconds("wifi", pending_bytes, len(pending)),
            }

        if not offsets:
            raise safety.SafetyViolationError("目标和基准没有差异，无需刷写")
        check_cancel(cancel_event, reporter)
        client = self._connect()

        # 目标设备尺寸必须与镜像一致，否则说明挂载/设备不对
        try:
            remote_size = client.size(WIFI_FLASH_DEVICE)
        except WifiAgentError as exc:
            raise safety.SafetyViolationError(
                f"无法读取 {WIFI_FLASH_DEVICE} 尺寸，拒绝写入: {exc}"
            ) from exc
        if remote_size != size:
            raise safety.SafetyViolationError(
                f"{WIFI_FLASH_DEVICE} 尺寸 {remote_size:,} B 与镜像 {size:,} B 不一致，拒绝写入"
            )

        verify_skipped_ranges(
            image, ((offset, chunk) for offset in pending),
            lambda pos, n: client.get_chunk(WIFI_FLASH_DEVICE, pos, n), reporter, cancel_event,
        )
        if auto_reset_fuse and pending:
            try:
                self.reset_astra_fuse(reporter=reporter)
            except (WifiAgentError, OSError) as exc:
                report_log(reporter, f"[!] 复位 fail_v2 失败（继续）: {exc}")

        report_log(
            reporter,
            f"[*] Wi-Fi {mode} 刷写 {image.name} → {WIFI_FLASH_DEVICE}，"
            f"{total_units} 块 × {chunk // 1024} KiB（{human_size(diff_bytes)}）",
        )
        if completed:
            report_log(
                reporter,
                f"[*] 断点续传：已完成 {total_units - len(pending)}/{total_units} 块",
            )

        states: list[int] = [BLOCK_SKIP if offset in completed else BLOCK_PENDING for offset in offsets]
        started = time.monotonic()
        written_bytes = 0
        done_units = total_units - len(pending)
        verified_chunks = 0
        mismatches: list[dict] = []

        for index, offset in enumerate(offsets):
            if offset in completed:
                states[index] = BLOCK_VERIFIED if verify else BLOCK_WRITTEN
                continue
            try:
                check_cancel(cancel_event, reporter)
            except JobCancelled:
                if written_bytes:
                    report_log(reporter, "已停止发送新块，正在同步已写入的数据，请勿断电")
                    client.sync()
                raise
            states[index] = BLOCK_ACTIVE
            report(
                reporter,
                phase="flash",
                message=f"写入块 {done_units + 1}/{total_units} @ 0x{offset:08X}",
                done_units=done_units,
                total_units=total_units,
                bytes_done=written_bytes,
                bytes_total=pending_bytes,
                block_states=block_cells(states),
            )
            blob = _read_local(image, offset, chunk)
            client.wr_chunk(WIFI_FLASH_DEVICE, offset, blob)

            written_bytes += chunk
            done_units += 1
            states[index] = BLOCK_WRITTEN
            completed.add(offset)
            self._save_progress(progress_path, image, image_sha, size, completed, chunk)

            elapsed = max(1e-6, time.monotonic() - started)
            speed = estimate_speed(written_bytes, elapsed)
            eta = (pending_bytes - written_bytes) / (speed * 1024 * 1024) if speed > 0 else 0.0
            report(
                reporter,
                phase="flash",
                message=(
                    f"已写入 {human_size(written_bytes)} / {human_size(pending_bytes)}"
                    f"（{fmt_mbps(speed)}，剩余约 {eta:.0f}s）"
                ),
                done_units=done_units,
                total_units=total_units,
                bytes_done=written_bytes,
                bytes_total=pending_bytes,
                speed_mbps=round(speed, 3),
                eta_sec=round(max(0.0, eta), 1),
                block_states=block_cells(states),
            )

        report(reporter, phase="sync", message="SYNC（刷盘）...")
        client.sync()
        report_log(reporter, "[+] SYNC 完成")

        if verify:
            check_cancel(cancel_event, reporter)
            pending_set = set(pending)
            report(
                reporter,
                phase="verify",
                message=f"回读校验 {len(pending)} 个块 ...",
            )
            for index, offset in enumerate(offsets):
                if offset not in pending_set:
                    continue
                check_cancel(cancel_event, reporter)
                remote = client.get_chunk(WIFI_FLASH_DEVICE, offset, chunk)
                local = _read_local(image, offset, chunk)
                if remote != local:
                    mismatches.append({"offset": offset, "chunk_bytes": chunk})
                    states[index] = BLOCK_ERROR
                    completed.discard(offset)
                    self._save_progress(progress_path, image, image_sha, size, completed, chunk)
                    report(
                        reporter,
                        phase="verify",
                        message=f"校验失败 @ 0x{offset:08X}，已回滚该块断点",
                        block_states=block_cells(states),
                    )
                    raise RuntimeError(
                        f"Wi-Fi 写后校验失败 @ 0x{offset:08X}（远端数据与镜像不一致）；"
                        "已回滚该块进度断点，请重新刷写"
                    )
                verified_chunks += 1
                states[index] = BLOCK_VERIFIED
                report(
                    reporter,
                    phase="verify",
                    message=f"校验 {verified_chunks}/{len(pending)} 块通过",
                    done_units=done_units,
                    total_units=total_units,
                    block_states=block_cells(states),
                )
            try:
                if progress_path.exists():
                    progress_path.unlink()
            except OSError:  # pragma: no cover
                pass
        else:
            report_log(reporter, "[!] 已跳过写后回读校验")

        elapsed_total = time.monotonic() - started
        report(reporter, phase="done", message="Wi-Fi 刷写完成", progress_pct=100.0)
        return {
            "transport": "wifi",
            "mode": mode,
            "ip": self.ip,
            "port": self.port,
            "device": WIFI_FLASH_DEVICE,
            "image": str(image),
            "image_sha256": image_sha,
            "verify": bool(verify),
            "size_bytes": size,
            "chunk_bytes": chunk,
            "bytes_written": written_bytes,
            "chunks_total": total_units,
            "chunks_written": len(pending),
            "chunks_resumed": total_units - len(pending),
            "verified_chunks": verified_chunks,
            "mismatches": mismatches,
            "speed_mbps": round(estimate_speed(written_bytes, elapsed_total), 3),
            "duration_sec": round(elapsed_total, 1),
            "resumed": (total_units - len(pending)) > 0,
            "block_states": block_cells(states),
        }

    # -- 备份 ------------------------------------------------------------
    def _backup_specs(self) -> list[dict]:
        return [
            {"name": safety.FLASH_PARTITION, "path": WIFI_FLASH_DEVICE, "size": None},
            {"name": safety.WBI_PARTITION, "path": WIFI_WBI_DEVICE, "size": None},
        ]

    def _download_remote(
        self,
        client: WifiAgentClient,
        remote: str,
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
                blob = client.get_chunk(remote, offset, length)
                if len(blob) != length:
                    raise RuntimeError(f"{remote}: 0x{offset:X} 读取长度异常 {len(blob)} != {length}")
                handle.write(blob)
                digest.update(blob)
                offset += len(blob)
                done += len(blob)
                elapsed = max(1e-6, time.monotonic() - started)
                speed = estimate_speed(done, elapsed)
                report(
                    reporter,
                    phase="backup",
                    message=f"下载 {remote}: {human_size(done)} / {human_size(size)}",
                    bytes_done=done,
                    bytes_total=size,
                    speed_mbps=round(speed, 3),
                )
        os.replace(temporary, target)
        return {
            "partition": remote.rsplit("/", 1)[-1],
            "remote": remote,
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
        client = self._connect()
        out = Path(output_dir)
        out.mkdir(parents=True, exist_ok=True)

        specs = list(self._backup_specs())
        if not include_wbi:
            specs = [spec for spec in specs if spec["name"] != safety.WBI_PARTITION]

        dumped: list[dict] = []
        errors: list[str] = []
        for spec in specs:
            check_cancel(cancel_event, reporter)
            try:
                size = int(spec["size"]) if spec.get("size") else client.size(spec["path"])
            except (WifiAgentError, OSError) as exc:
                errors.append(f"{spec['path']}: 无法读取尺寸（{exc}）")
                continue
            target = out / f"{spec['name']}.bin"
            report_log(
                reporter,
                f"[*] 备份 {spec['name']}（{spec['path']}，{human_size(size)}）",
            )
            try:
                dumped.append(
                    self._download_remote(
                        client, spec["path"], target, size, reporter, cancel_event
                    )
                )
            except JobCancelled:
                raise
            except Exception as exc:  # noqa: BLE001 - 单分区失败不拖垮整体
                errors.append(f"{spec['path']}: {type(exc).__name__}: {exc}")

        manifest = {
            "transport": "wifi",
            "created_at": time.time(),
            "ip": self.ip,
            "port": self.port,
            "output_dir": str(out),
            "partitions": dumped,
            "include_wbi": bool(include_wbi),
            "errors": errors,
        }
        atomic_write_json(out / "backup_metadata.json", manifest)
        report(reporter, phase="done", message="Wi-Fi 备份完成", progress_pct=100.0)
        return manifest

    # -- 日志 ------------------------------------------------------------
    def pull_and_analyze_boot_log(
        self,
        output_dir: str | Path,
        *,
        reporter: Any = None,
    ) -> dict:
        client = self._connect()
        out = Path(output_dir)
        out.mkdir(parents=True, exist_ok=True)

        pulled: list[dict] = []
        errors: list[str] = []
        analyses: list[dict] = []
        for remote in BOOT_LOG_PATHS:
            try:
                size = client.size(remote)
            except (WifiAgentError, OSError):
                continue
            if size <= 0:
                continue
            if size > MAX_BOOT_LOG_BYTES:
                errors.append(f"{remote}: 过大（{size:,} B），已跳过")
                continue
            report(reporter, phase="log", message=f"拉取 {remote}（{human_size(size)}）...")
            target = out / re.sub(r"[^A-Za-z0-9_.-]+", "_", remote.strip("/"))
            try:
                record = self._download_remote(client, remote, target, size, reporter)
            except (WifiAgentError, OSError, RuntimeError) as exc:
                errors.append(f"{remote}: {type(exc).__name__}: {exc}")
                continue
            pulled.append(record)
            analysis = _analyze_boot_log_file(target)
            if analysis is not None:
                analyses.append({"path": remote, "local": str(target), "result": analysis})
                text = analysis.get("text")
                if text:
                    target.with_name(target.name + ".analysis.txt").write_text(text, encoding="utf-8")

        summary = {
            "transport": "wifi",
            "ip": self.ip,
            "port": self.port,
            "output_dir": str(out),
            "files": pulled,
            "analyses": analyses,
            "errors": errors,
        }
        atomic_write_json(out / "boot_log_manifest.json", summary)
        report(reporter, phase="done", message="Boot 日志拉取完成", progress_pct=100.0)
        return summary

    # -- 重启 ------------------------------------------------------------
    def reboot_camera(self, reporter: Any = None) -> dict:
        client = self._connect()
        report(reporter, phase="reboot", message="重启相机 ...")
        try:
            output = client.run("sync; reboot")
            return {"transport": "wifi", "ip": self.ip, "rebooted": True, "output": output}
        except (ConnectionError, OSError) as exc:
            # reboot 会立即断开连接，属于预期
            return {
                "transport": "wifi",
                "ip": self.ip,
                "rebooted": True,
                "output": "",
                "note": f"连接在重启时断开（预期）: {exc}",
            }
        except WifiAgentError as exc:
            return {
                "transport": "wifi",
                "ip": self.ip,
                "rebooted": True,
                "output": "",
                "note": f"Agent 在重启前返回错误（通常仍已重启）: {exc}",
            }
        finally:
            self.close()


# ---------------------------------------------------------------------------
# 辅助
# ---------------------------------------------------------------------------


def _read_local(path: Path, offset: int, length: int) -> bytes:
    with open(path, "rb") as handle:
        handle.seek(offset)
        data = handle.read(length)
    if len(data) != length:
        raise RuntimeError(
            f"读取镜像失败: {path} @ 0x{offset:X} 期望 {length:,} B，实际 {len(data):,} B"
        )
    return data


def _analyze_boot_log_file(path: Path) -> dict | None:
    try:
        diag_dir = _TOOLS_DIR / "diag"
        if str(diag_dir) not in sys.path:
            sys.path.insert(0, str(diag_dir))
        import importlib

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
    except Exception as exc:  # noqa: BLE001
        return {"error": f"{type(exc).__name__}: {exc}"}
