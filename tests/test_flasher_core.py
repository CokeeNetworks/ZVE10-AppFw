"""ZVE10-Astra Flasher（Track A 后端引擎）核心单元测试。

覆盖范围：

* ``safety``：铁律护栏（禁止分区 / WBI1 扇区 / Wi-Fi 白名单 / 镜像尺寸 / 确认书）。
* ``image_audit``：合成 ext2 镜像审计、zip + ``SHA256SUMS.txt``、差分预览。
* ``WifiAgentClient`` / ``WifiFlashTransport`` / ``scan_wifi_agents``：
  在 ``127.0.0.1`` 上起一个真实的内存 TCP 模拟 ``zve10_agent``（协议与
  ``tools/cam_agent/agent.c`` 一致），端到端跑通探测、全量/差分刷写、
  校验失败回滚、备份、日志拉取、重启与自动扫描。
* ``FastbootTransport``：用 mock ``ToolkitFastbootClient`` 验证探测、
  Sparse 全量/差分刷写、断点续传、校验失败回滚、WBI1 保护与恢复、取消。
* ``JobManager``：单任务并发拦截、SSE 推送、任务取消。

全部用例只依赖 Python 标准库；不访问真实 USB / 串口 / 相机。
"""

from __future__ import annotations

import hashlib
import json
import math
import queue
import re
import socket
import struct
import sys
import threading
import time
import types
import zipfile
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.flasher import image_audit, job_manager, models, safety  # noqa: E402
from tools.flasher.transports import fastboot_transport as fb  # noqa: E402
from tools.flasher.transports import usb_jiritsu_transport as usbj  # noqa: E402
from tools.flasher.transports import wifi_transport as wifi  # noqa: E402

MB = 1024 * 1024
A15_SIZE = safety.EXPECTED_A15_SIZE
DEFAULT_CHUNK = 256 * 1024


# ---------------------------------------------------------------------------
# 合成 ext2 镜像
# ---------------------------------------------------------------------------


def _inode_bytes(mode: int, size: int, first_block: int, inode_size: int = 128) -> bytes:
    inode = bytearray(inode_size)
    struct.pack_into("<H", inode, 0, mode)
    struct.pack_into("<I", inode, 4, size)
    struct.pack_into("<I", inode, 32, 0)  # i_flags
    struct.pack_into("<15I", inode, 40, first_block, *([0] * 14))
    return bytes(inode)


def _dir_block(entries: list[tuple[str, int, int]], block_size: int = 4096) -> bytes:
    block = bytearray(block_size)
    pos = 0
    for name, ino, file_type in entries:
        raw = name.encode("utf-8")
        rec_len = (8 + len(raw) + 3) & ~3
        struct.pack_into("<IHBB", block, pos, ino, rec_len, len(raw), file_type)
        block[pos + 8 : pos + 8 + len(raw)] = raw
        pos += rec_len
    return bytes(block)


def _write_ext2_image(
    path: Path,
    size: int = A15_SIZE,
    label: bytes = b"ZVE10-TEST",
) -> Path:
    """写一个可被 ``tools/flash/ext2_read.py`` 解析的最小 ext2 镜像。

    布局（4096 B 块）：块 1 = GDT、块 2 = 块位图、块 3 = inode 位图、
    块 4 = inode 表、块 5-8 = 目录、块 9+ = 文件数据。只使用直接块指针，
    文件均小于一个块，因此 ``Ext2Reader.read_file(verify=False)`` 可读。
    """

    block_size = 4096
    if size % block_size:
        raise ValueError(f"size 必须按 {block_size} 对齐: {size}")
    blocks = size // block_size
    inodes = 32
    inode_size = 128
    inodes_per_group = 32
    blocks_per_group = 32768

    payloads: dict[int, bytes] = {
        6: b"BUILD:ASTRA-BOOTLOADER\n" * 4,
        7: b"BUILD:ASTRA-BOOTLOADER\n" * 4,  # 必须与 appFwBoot 一致
        8: b"STOCK-LIBOBJ-PLACEHOLDER\n" * 2,
        9: b"APPFW:A15\n",
        10: b"\x7fELF" + b"\x00" * 60,
    }
    dirs: dict[int, list[tuple[str, int, int]]] = {
        2: [(".", 2, 2), ("..", 2, 2), ("lib", 3, 2), ("tool", 4, 2), ("bin", 5, 2)],
        3: [
            (".", 3, 2),
            ("..", 2, 2),
            ("appFwBoot.so", 6, 1),
            ("libObj.so", 8, 1),
            ("appFw.so", 9, 1),
        ],
        4: [(".", 4, 2), ("..", 2, 2), ("LeakTracer.so", 7, 1)],
        5: [(".", 5, 2), ("..", 2, 2), ("im.elf", 10, 1)],
    }

    sb = bytearray(1024)
    struct.pack_into("<I", sb, 0, inodes)
    struct.pack_into("<I", sb, 4, blocks)
    struct.pack_into("<I", sb, 12, 0)
    struct.pack_into("<I", sb, 16, 0)
    struct.pack_into("<I", sb, 20, 0)  # first_data_block
    struct.pack_into("<I", sb, 24, 2)  # 1024 << 2 == 4096
    struct.pack_into("<I", sb, 32, blocks_per_group)
    struct.pack_into("<I", sb, 40, inodes_per_group)
    struct.pack_into("<H", sb, 56, 0xEF53)
    struct.pack_into("<H", sb, 58, 1)
    struct.pack_into("<I", sb, 76, 1)  # rev
    struct.pack_into("<H", sb, 88, inode_size)
    sb[120:136] = label.ljust(16, b"\x00")[:16]

    inode_table_block = 4
    gdt = struct.pack("<III", 2, 3, 4).ljust(32, b"\x00")

    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as handle:
        handle.truncate(size)
        handle.seek(1024)
        handle.write(bytes(sb))
        handle.seek(block_size * 1)
        handle.write(gdt)

        data_block = 9
        for ino, payload in payloads.items():
            handle.seek(data_block * block_size)
            handle.write(payload)
            handle.seek(inode_table_block * block_size + (ino - 1) * inode_size)
            handle.write(_inode_bytes(0o100644, len(payload), data_block, inode_size))
            data_block += 1

        for ino, entries in dirs.items():
            block_index = {2: 5, 3: 6, 4: 7, 5: 8}[ino]
            handle.seek(block_index * block_size)
            handle.write(_dir_block(entries))
            handle.seek(inode_table_block * block_size + (ino - 1) * inode_size)
            handle.write(_inode_bytes(0o40755, block_size, block_index, inode_size))

    return path


@pytest.fixture(scope="module")
def a15_image(tmp_path_factory: pytest.TempPathFactory) -> Path:
    root = tmp_path_factory.mktemp("flasher-images")
    return _write_ext2_image(root / "nflasha15.bin", A15_SIZE, label=b"ZVE10-A15-TEST")


@pytest.fixture(scope="module")
def a15_sha(a15_image: Path) -> str:
    return image_audit.sha256_file(a15_image)


# ---------------------------------------------------------------------------
# safety：铁律护栏
# ---------------------------------------------------------------------------


def test_forbidden_partitions_raise() -> None:
    for name in ("nflasha5", "nflasha3", "nflasha7"):
        with pytest.raises(safety.SafetyViolationError):
            safety.assert_partition_writable(name)
        with pytest.raises(safety.SafetyViolationError):
            safety.assert_partition_writable(f"/dev/{name}", start_lba=safety.FORBIDDEN_SECTOR_WBI)


def test_normal_partition_requires_expected_lba() -> None:
    safety.assert_partition_writable("nflasha15", start_lba=safety.PARTITION_A15_START_LBA)
    safety.assert_partition_writable("/dev/nflasha15")
    with pytest.raises(safety.SafetyViolationError):
        safety.assert_partition_writable("nflasha15", start_lba=safety.FORBIDDEN_SECTOR_WBI)
    with pytest.raises(safety.SafetyViolationError):
        safety.assert_partition_writable("nflasha1", start_lba=0x1000)
    with pytest.raises(safety.SafetyViolationError):
        safety.assert_partition_writable("nflasha15", start_lba=-1)


def test_wbi_partition_only_with_explicit_allow() -> None:
    with pytest.raises(safety.SafetyViolationError):
        safety.assert_partition_writable("nflasha5", start_lba=safety.FORBIDDEN_SECTOR_WBI)
    safety.assert_partition_writable(
        "nflasha5", start_lba=safety.FORBIDDEN_SECTOR_WBI, allow_wbi=True
    )
    with pytest.raises(safety.SafetyViolationError):
        safety.assert_partition_writable("nflasha15", start_lba=0x1000, allow_wbi=True)


def test_wifi_target_whitelist() -> None:
    safety.assert_wifi_target_device("/dev/nflasha15")
    for bad in ("/dev/nflasha5", "/dev/nflasha3", "/dev/nflasha7", "/tmp/x", ""):
        with pytest.raises(safety.SafetyViolationError):
            safety.assert_wifi_target_device(bad)


def test_forbidden_path_backup_bin() -> None:
    safety.assert_path_not_forbidden("/log/astra/boot.log")
    for bad in ("/setting/BACKUP.BIN", "\\setting\\BACKUP.BIN", "/SETTING/backup.bin"):
        with pytest.raises(safety.SafetyViolationError):
            safety.assert_path_not_forbidden(bad)


def test_image_size_validation() -> None:
    safety.assert_valid_image_size(A15_SIZE)
    for bad in (0, -1, A15_SIZE + 4096, A15_SIZE - 4096, True):
        with pytest.raises(safety.SafetyViolationError):
            safety.assert_valid_image_size(bad)
    with pytest.raises(safety.SafetyViolationError):
        safety.assert_valid_image_size(A15_SIZE, chunk_size=7 * 1024)


def test_safety_ack_validation() -> None:
    with pytest.raises(safety.SafetyViolationError):
        safety.validate_safety_ack(None)
    with pytest.raises(safety.SafetyViolationError):
        safety.validate_safety_ack({"has_backup": True})
    with pytest.raises(safety.SafetyViolationError):
        safety.validate_safety_ack({"has_backup": "yes", "understands_risk": True})
    safety.validate_safety_ack({"has_backup": True, "understands_risk": True})
    with pytest.raises(safety.SafetyViolationError):
        safety.validate_safety_ack(
            {"has_backup": True, "understands_risk": True}, require_wbi_ack=True
        )
    safety.validate_safety_ack(
        {"has_backup": True, "understands_risk": True, "confirm_wbi_write": True},
        require_wbi_ack=True,
    )


def test_guardrail_summary_and_constants() -> None:
    summary = safety.guardrail_summary()
    assert summary["flash_partition"] == "nflasha15"
    assert summary["expected_size"] == A15_SIZE
    assert summary["partition_start_lba"] == 0x16C000
    assert summary["wbi_sector"] == 0x2C000
    assert set(summary["forbidden_partitions"]) == {"nflasha5", "nflasha3", "nflasha7"}
    assert summary["wifi_allowed_devices"] == ["/dev/nflasha15"] or set(
        summary["wifi_allowed_devices"]
    ) == {"/dev/nflasha15"}
    assert safety.EXPECTED_A15_SIZE == 314_572_800
    assert safety.FORBIDDEN_SECTOR_WBI * safety.SECTOR_SIZE == 0x2C000 * 512


def test_block_state_downsample() -> None:
    states = [i % 6 for i in range(1000)]
    cells = models.downsample_block_states(states)
    assert len(cells) == models.MAX_BLOCK_CELLS
    assert all(0 <= value <= 5 for value in cells)
    assert models.downsample_block_states([1, 2, 3]) == [1, 2, 3]
    assert models.downsample_block_states([4, 2, 4, 1, 5, 4], 3) == [2, 1, 5]


# ---------------------------------------------------------------------------
# image_audit
# ---------------------------------------------------------------------------


def test_audit_full_size_synthetic_ext2(a15_image: Path, tmp_path: Path) -> None:
    result = image_audit.audit_image(
        a15_image, compute_sha256=True, cache_dir=tmp_path / "cache"
    )
    assert result.ready_to_flash is True, result.errors
    assert result.size_ok is True
    assert result.aligned_4k is True
    assert result.size_bytes == A15_SIZE
    assert len(result.sha256) == 64
    assert result.is_factory_image is False
    assert result.sha256sums_match is None

    assert result.superblock is not None
    assert result.superblock.valid_ext2 is True
    assert result.superblock.magic == 0xEF53
    assert result.superblock.block_size == 4096
    assert result.superblock.inodes_count == 32
    wire = json.loads(json.dumps(result.to_dict()))
    assert wire["superblock"]["valid_ext2"] is True
    assert wire["internal_files"][0]["path"] == "/lib/appFwBoot.so"

    checks = {item.path: item for item in result.internal_files}
    assert set(checks) == set(image_audit.AUDIT_INTERNAL_PATHS)
    assert checks["/lib/appFwBoot.so"].exists is True
    assert checks["/lib/appFwBoot.so"].sha256 == checks["/tool/LeakTracer.so"].sha256
    assert checks["/lib/libObj.so"].exists is True
    assert result.appfwboot_matches_leaktracer is True
    # 合成镜像不是原厂 libObj → 仅告警，不阻断
    assert result.libobj_matches_stock is False
    assert any("libObj.so" in item for item in result.warnings)


def test_audit_zip_with_sha256sums(tmp_path: Path) -> None:
    inner = _write_ext2_image(tmp_path / "inner.bin", 4 * MB, label=b"ZVE10-ZIP")
    inner_sha = image_audit.sha256_file(inner)
    archive = tmp_path / "nflasha15.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as handle:
        handle.write(inner, "nflasha15.bin")
        handle.writestr("SHA256SUMS.txt", f"{inner_sha}  {archive.name}\n")

    result = image_audit.audit_image(archive, cache_dir=tmp_path / "cache")
    assert result.is_zip is True
    assert Path(result.resolved_bin_path).name == "nflasha15_nflasha15.bin"
    assert result.sha256sums_match is True
    assert result.superblock is not None and result.superblock.valid_ext2 is True
    # 尺寸不是 314,572,800 B → 拒绝刷写
    assert result.size_ok is False
    assert result.ready_to_flash is False
    assert any("尺寸" in error for error in result.errors)


def test_audit_zip_sha256sums_mismatch(tmp_path: Path) -> None:
    inner = _write_ext2_image(tmp_path / "inner2.bin", 4 * MB, label=b"ZVE10-ZIP2")
    archive = tmp_path / "astra.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as handle:
        handle.write(inner, "nflasha15.bin")
        handle.writestr("SHA256SUMS.txt", f"{'0' * 64}  {archive.name}\n")

    result = image_audit.audit_image(archive, cache_dir=tmp_path / "cache")
    assert result.sha256sums_match is False
    assert any("SHA256SUMS" in error for error in result.errors)


def test_audit_missing_and_truncated(tmp_path: Path) -> None:
    missing = image_audit.audit_image(tmp_path / "nope.bin")
    assert missing.ready_to_flash is False
    assert any("不存在" in error for error in missing.errors)

    truncated = _write_ext2_image(tmp_path / "small.bin", 4 * MB)
    result = image_audit.audit_image(truncated)
    assert result.size_ok is False
    assert result.ready_to_flash is False


def test_release_zip_member_checksum_and_cache_isolation(tmp_path: Path) -> None:
    cache = tmp_path / "cache"
    paths = []
    for version in ("alpha", "bravo"):
        directory = tmp_path / version
        directory.mkdir()
        archive = directory / "same.zip"
        data = version.encode() * 1024
        digest = hashlib.sha256(data).hexdigest()
        with zipfile.ZipFile(archive, "w") as zf:
            zf.writestr("release/nflasha15_build.bin", data)
            zf.writestr("release/SHA256SUMS.txt", f"\ufeff{digest}  *./nflasha15_build.bin\n")
        audit = image_audit.audit_image(archive, cache_dir=cache)
        assert audit.sha256sums_match and audit.sha256 == digest
        paths.append(Path(audit.resolved_bin_path))
    assert paths[0] != paths[1]
    assert paths[0].read_bytes() == b"alpha" * 1024
    paths[1].write_bytes(b"error" * 1024)
    assert image_audit.audit_image(archive, cache_dir=cache).sha256sums_match
    assert paths[1].read_bytes() == b"bravo" * 1024


def test_reject_ambiguous_and_unlisted_zip(tmp_path: Path) -> None:
    archive = tmp_path / "images.zip"
    with zipfile.ZipFile(archive, "w") as zf:
        zf.writestr("nflasha15.bin", b"one")
        zf.writestr("SHA256SUMS.txt", "0" * 64 + "  other.bin")
    audit = image_audit.audit_image(archive, cache_dir=tmp_path)
    assert any("未找到该镜像条目" in msg for msg in audit.errors)
    with zipfile.ZipFile(archive, "a") as zf:
        zf.writestr("old/nflasha15.bin", b"two")
    assert any("多个" in msg for msg in image_audit.audit_image(archive, cache_dir=tmp_path).errors)
    with pytest.raises(ValueError, match="不同摘要"):
        image_audit.parse_sha256sums("a" * 64 + "  file.bin\n" + "b" * 64 + "  file.bin")


def test_audit_requires_full_hash_and_matches_user_selection(tmp_path: Path, a15_image: Path) -> None:
    assert not image_audit.audit_image(a15_image, compute_sha256=False).ready_to_flash
    with pytest.raises(safety.SafetyViolationError, match="体检时"):
        image_audit.require_image(a15_image, tmp_path, "0" * 64)


def test_diff_preview(a15_image: Path, tmp_path: Path) -> None:
    base = _write_ext2_image(tmp_path / "base.bin", A15_SIZE, label=b"ZVE10-BASE-XX")
    preview = image_audit.compute_diff_preview(a15_image, base, chunk_kb=256)
    assert preview.total_chunks == A15_SIZE // DEFAULT_CHUNK
    assert preview.changed_chunks == 1
    assert preview.changed_bytes == DEFAULT_CHUNK
    assert preview.sparse_slices == 1
    assert preview.est_fastboot_sec >= 0
    assert preview.est_wifi_sec >= 0

    same = image_audit.compute_diff_preview(a15_image, a15_image, chunk_kb=256)
    assert same.changed_chunks == 0
    assert same.sparse_slices == 0

    with pytest.raises(ValueError):
        image_audit.compute_diff_preview(a15_image, base, chunk_kb=0)


# ---------------------------------------------------------------------------
# 内存版 zve10_agent（TCP，协议对齐 tools/cam_agent/agent.c）
# ---------------------------------------------------------------------------


class _SparseDevice:
    """稀疏块设备：只保存写过的块，未写区域读作 0。"""

    def __init__(self, size: int, prefix: bytes = b"") -> None:
        self.size = int(size)
        self.prefix = bytes(prefix)
        self.chunks: dict[int, bytes] = {}

    def read(self, offset: int, length: int) -> bytes:
        offset = max(0, int(offset))
        length = max(0, min(int(length), self.size - offset))
        buf = bytearray(length)
        if offset < len(self.prefix):
            end = min(offset + length, len(self.prefix))
            buf[: end - offset] = self.prefix[offset:end]
        for chunk_offset, data in list(self.chunks.items()):
            start = max(chunk_offset, offset)
            end = min(chunk_offset + len(data), offset + length)
            if start < end:
                buf[start - offset : end - offset] = data[start - chunk_offset : end - chunk_offset]
        return bytes(buf)

    def write(self, offset: int, data: bytes) -> None:
        self.chunks[int(offset)] = bytes(data)


def _read_exact(reader, size: int) -> bytes:
    buf = b""
    while len(buf) < size:
        piece = reader.read(size - len(buf))
        if not piece:
            raise ConnectionError("客户端提前断开")
        buf += piece
    return buf


def _read_cstring(reader) -> bytes:
    out = bytearray()
    while True:
        byte = reader.read(1)
        if not byte:
            raise ConnectionError("客户端提前断开")
        if byte == b"\x00":
            return bytes(out)
        out += byte


class FakeAgent:
    """单进程多线程的 TCP zve10_agent 模拟器（真实 socket、真实协议）。"""

    def __init__(self, *, files: dict[str, bytes] | None = None,
                 devices: dict[str, _SparseDevice] | None = None) -> None:
        self.files: dict[str, bytearray] = {
            name: bytearray(data) for name, data in (files or {}).items()
        }
        self.devices: dict[str, _SparseDevice] = dict(devices or {})
        self.commands: list[str] = []
        self.writes: list[tuple[str, int, int]] = []
        self.synced = 0
        self.corrupt_writes = False
        self._stop = threading.Event()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind(("127.0.0.1", 0))
        self._sock.listen(16)
        self.port = int(self._sock.getsockname()[1])
        self._thread = threading.Thread(target=self._serve, name="fake-agent", daemon=True)
        self._thread.start()

    # -- 生命周期 --------------------------------------------------------
    def __enter__(self) -> "FakeAgent":
        return self

    def __exit__(self, *exc_info) -> bool:
        self.close()
        return False

    def close(self) -> None:
        self._stop.set()
        # Linux 上仅 close() 不能可靠唤醒另一个线程中阻塞的 accept()。
        try:
            self._sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self._sock.close()
        self._thread.join(timeout=1)

    # -- 服务端 ----------------------------------------------------------
    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _addr = self._sock.accept()
            except OSError:
                return
            threading.Thread(target=self._handle, args=(conn,), daemon=True).start()

    def _handle(self, conn: socket.socket) -> None:
        try:
            conn.settimeout(15.0)
            reader = conn.makefile("rb")
            while True:
                line = reader.readline()
                if not line:
                    return
                text = line.decode("latin-1").strip()
                if text:
                    self.commands.append(text)
                if text == "PING":
                    conn.sendall(b"PONG\n")
                elif text == "SYNC":
                    self.synced += 1
                    conn.sendall(b"OK\n")
                elif text.startswith("SIZE "):
                    remote = text[5:].strip()
                    try:
                        size = self._size(remote)
                    except KeyError:
                        conn.sendall(b"ERR stat\n")
                        continue
                    conn.sendall(b"SIZE %d\n" % size)
                elif text.startswith("GET "):
                    parts = text.split(" ", 3)
                    offset, length, remote = int(parts[1]), int(parts[2]), parts[3]
                    try:
                        blob = self._read(remote, offset, length)
                    except KeyError:
                        conn.sendall(b"ERR open\n")
                        continue
                    conn.sendall(b"DATA %d\n" % len(blob))
                    conn.sendall(blob)
                elif text.startswith("WR "):
                    parts = text.split()
                    offset, length = int(parts[1]), int(parts[2])
                    remote = _read_cstring(reader).decode("latin-1")
                    data = _read_exact(reader, length)
                    self.writes.append((remote, offset, length))
                    if not self._write(remote, offset, data):
                        conn.sendall(b"ERR open\n")
                        continue
                    conn.sendall(b"OK\n")
                elif text.startswith("PUT "):
                    total = int(text[4:])
                    payload = _read_exact(reader, total)
                    remote, data = payload.split(b"\x00", 1)
                    self.files[remote.decode("latin-1")] = bytearray(data)
                    conn.sendall(b"OK\n")
                elif text.startswith("RUN "):
                    count = int(text[4:])
                    command = _read_exact(reader, count).decode("utf-8", "replace")
                    self.commands.append(command)
                    output = self._run(command)
                    conn.sendall(b"OUT %d\n" % len(output))
                    conn.sendall(output)
                else:
                    conn.sendall(b"ERR proto\n")
        except (OSError, ValueError):
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    # -- 设备模型 --------------------------------------------------------
    def _size(self, remote: str) -> int:
        device = self.devices.get(remote)
        if device is not None:
            return device.size
        return len(self.files[remote])

    def _read(self, remote: str, offset: int, length: int) -> bytes:
        device = self.devices.get(remote)
        if device is not None:
            return device.read(offset, length)
        data = self.files[remote]
        return bytes(data[offset : offset + length])

    def _write(self, remote: str, offset: int, data: bytes) -> bool:
        if self.corrupt_writes and data:
            data = bytes([data[0] ^ 0xFF]) + data[1:]
        device = self.devices.get(remote)
        if device is not None:
            device.write(offset, data)
            return True
        buf = self.files.get(remote)
        if buf is None:
            return False
        end = offset + len(data)
        if len(buf) < end:
            buf.extend(b"\x00" * (end - len(buf)))
        buf[offset:end] = data
        return True

    def _run(self, command: str) -> bytes:
        if "fail_v2" in command and "echo" in command:
            self.files["/setting/astra/fail_v2"] = bytearray(b"0\n")
            return b""
        match = re.search(r"cat\s+(\S+)", command)
        if match:
            remote = match.group(1)
            if remote in self.files:
                return bytes(self.files[remote])
            if remote in self.devices:
                return self.devices[remote].read(0, 4096)
            return b""
        return b""


def _wifi_transport(tmp_path: Path, agent: FakeAgent, **kwargs) -> wifi.WifiFlashTransport:
    return wifi.WifiFlashTransport(
        "127.0.0.1", port=agent.port, timeout=10.0, repo_root=tmp_path, **kwargs
    )


def _flash_agent(device_size: int = A15_SIZE, *, wbi_prefix: bytes = b"WBI1\x00\x01") -> FakeAgent:
    return FakeAgent(
        files={
            "/version.txt": b"ZVE10 2.03 ASTRA\n",
            "/setting/astra/fail_v2": b"0\n",
        },
        devices={
            "/dev/nflasha15": _SparseDevice(device_size),
            "/dev/nflasha5": _SparseDevice(512, prefix=wbi_prefix),
        },
    )


# ---------------------------------------------------------------------------
# WifiAgentClient 协议
# ---------------------------------------------------------------------------


def test_wifi_agent_client_protocol() -> None:
    with FakeAgent(files={"/version.txt": b"ZVE10 2.03\n"}) as agent:
        with wifi.WifiAgentClient("127.0.0.1", agent.port, timeout=5.0) as client:
            assert client.ping() is True
            client.sync()
            assert agent.synced == 1
            assert client.size("/version.txt") == len(b"ZVE10 2.03\n")
            assert client.get_chunk("/version.txt", 0, 4) == b"ZVE1"
            assert "ZVE10" in client.run("cat /version.txt")
            client.put_bytes("/tmp/hello.bin", b"hello-flasher")
            assert client.size("/tmp/hello.bin") == len(b"hello-flasher")
            assert client.get_chunk("/tmp/hello.bin", 0, 64) == b"hello-flasher"
            assert client.exists("/tmp/hello.bin") is True
            assert client.exists("/tmp/none.bin") is False
            with pytest.raises(wifi.WifiAgentError):
                client.size("/tmp/none.bin")


def test_wifi_agent_write_whitelist() -> None:
    with FakeAgent(devices={"/dev/nflasha15": _SparseDevice(8192)}) as agent:
        with wifi.WifiAgentClient("127.0.0.1", agent.port, timeout=5.0) as client:
            client.wr_chunk("/dev/nflasha15", 0, b"ABCD")
            assert client.get_chunk("/dev/nflasha15", 0, 4) == b"ABCD"
            for bad in ("/dev/nflasha5", "/dev/nflasha3", "/dev/nflasha7", "/tmp/x"):
                with pytest.raises(safety.SafetyViolationError):
                    client.wr_chunk(bad, 0, b"XX")
            with pytest.raises(safety.SafetyViolationError):
                client.put_bytes("/setting/BACKUP.BIN", b"evil")
            with pytest.raises(ValueError):
                client.get_chunk("/dev/nflasha15", 0, wifi.MAX_REMOTE_READ + 1)
        assert all(remote == "/dev/nflasha15" for remote, _o, _n in agent.writes)


def test_scan_wifi_agents_detects_pong() -> None:
    with FakeAgent() as agent:
        found = wifi.scan_wifi_agents(
            subnets=["127.0.0.1/32"], port=agent.port, timeout=0.5, max_hosts=4
        )
        assert len(found) == 1
        entry = found[0]
        assert entry["ip"] == "127.0.0.1"
        assert entry["port"] == agent.port
        assert entry["latency_ms"] >= 0
        assert "loopback" in entry["source"] or "subnet" in entry["source"]


def test_scan_wifi_agents_requires_pong(tmp_path: Path) -> None:
    # 端口上没有 Agent：必须返回空列表，不能把“能连上”当成相机。
    with FakeAgent() as agent:
        port = agent.port
    assert wifi.scan_wifi_agents(subnets=["127.0.0.1/32"], port=port, timeout=0.2) == []


# ---------------------------------------------------------------------------
# WifiFlashTransport 端到端
# ---------------------------------------------------------------------------


def test_wifi_probe(tmp_path: Path) -> None:
    small = _write_ext2_image(tmp_path / "small_ext2.bin", 4 * MB)
    with FakeAgent(
        files={"/version.txt": b"ZVE10 2.03\n", "/setting/astra/fail_v2": b"2\n"},
        devices={
            "/dev/nflasha15": _SparseDevice(4 * MB, prefix=small.read_bytes()),
            "/dev/nflasha5": _SparseDevice(512, prefix=b"WBI1" + b"\x01" * 4),
        },
    ) as agent:
        transport = _wifi_transport(tmp_path, agent)
        try:
            result = transport.probe()
        finally:
            transport.close()
    assert result.transport == "wifi"
    assert result.connected is True
    assert result.address == f"127.0.0.1:{agent.port}"
    assert result.error is None
    assert result.partitions["nflasha15"]["size_bytes"] == 4 * MB
    assert result.superblock is not None and result.superblock.valid_ext2 is True
    assert result.wbi is not None and result.wbi.present is True
    assert result.wbi.magic_ascii == "WBI1"
    assert result.fail_v2 == "2"


def test_wifi_probe_unreachable(tmp_path: Path) -> None:
    with FakeAgent() as agent:
        port = agent.port
    transport = wifi.WifiFlashTransport(
        "127.0.0.1", port=port, timeout=0.5, repo_root=tmp_path
    )
    result = transport.probe()
    assert result.connected is False
    assert result.error
    assert any("Agent" in note for note in result.notes)


def test_wifi_full_flash_and_verify(tmp_path: Path, a15_image: Path, a15_sha: str) -> None:
    with _flash_agent() as agent:
        device = agent.devices["/dev/nflasha15"]
        transport = _wifi_transport(tmp_path, agent)
        try:
            result = transport.flash_image(a15_image, chunk_kb=4096)
        finally:
            transport.close()

        assert result["transport"] == "wifi"
        assert result["mode"] == "full"
        assert result["device"] == "/dev/nflasha15"
        assert result["image_sha256"] == a15_sha
        assert result["size_bytes"] == A15_SIZE
        assert result["chunk_bytes"] == 4 * MB
        assert result["chunks_total"] == A15_SIZE // (4 * MB)
        assert result["chunks_written"] == result["chunks_total"]
        assert result["verified_chunks"] == result["chunks_written"]
        assert result["mismatches"] == []
        assert result["verify"] is True
        assert agent.synced >= 1
        assert all(remote == "/dev/nflasha15" for remote, _o, _n in agent.writes)
        assert all(_o % (4 * MB) == 0 for _r, _o, _n in agent.writes)
        # 进度断点在成功后清除
        assert not transport._progress_path(a15_sha).exists()
        # 设备内容与镜像逐块一致（抽查首块与末块）
        assert device.read(0, 4096) == a15_image.read_bytes()[:4096]
        tail = A15_SIZE - 4 * MB
        assert device.read(tail, 4096) == b"\x00" * 4096


def test_wifi_diff_flash(tmp_path: Path, a15_image: Path) -> None:
    base = _write_ext2_image(tmp_path / "base.bin", A15_SIZE, label=b"ZVE10-WIFI-BASE")
    with _flash_agent() as agent:
        transport = _wifi_transport(tmp_path, agent)
        try:
            result = transport.flash_image(a15_image, diff_from=base, chunk_kb=4096)
        finally:
            transport.close()
        assert result["mode"] == "diff"
        assert result["chunks_total"] == 1
        assert result["chunks_written"] == 1
        assert result["verified_chunks"] == 1
        assert agent.writes == [("/dev/nflasha15", 0, 4 * MB)]
        assert agent.devices["/dev/nflasha15"].read(0, 4 * MB) == a15_image.read_bytes()[: 4 * MB]


def test_wifi_dry_run_and_resume(tmp_path: Path, a15_image: Path, a15_sha: str) -> None:
    transport = wifi.WifiFlashTransport(
        "127.0.0.1", port=9, timeout=1.0, repo_root=tmp_path
    )
    dry = transport.flash_image(a15_image, chunk_kb=4096, dry_run=True)
    assert dry["dry_run"] is True
    assert dry["pending_chunks"] == A15_SIZE // (4 * MB)
    assert dry["resumed_chunks"] == 0
    assert Path(dry["progress_file"]) == transport._progress_path(a15_sha)

    # 续传：把首块标记为已完成 → 只写剩余块
    progress = transport._progress_path(a15_sha)
    progress.parent.mkdir(parents=True, exist_ok=True)
    progress.write_text(json.dumps({"completed_offsets": [0]}), encoding="utf-8")
    with _flash_agent() as agent:
        with a15_image.open("rb") as f:
            agent.devices["/dev/nflasha15"].write(0, f.read(4 * MB))
        transport = _wifi_transport(tmp_path, agent)
        try:
            result = transport.flash_image(a15_image, chunk_kb=4096)
        finally:
            transport.close()
        assert result["resumed"] is True
        assert result["chunks_resumed"] == 1
        assert result["chunks_written"] == result["chunks_total"] - 1
        assert 0 not in [offset for _r, offset, _n in agent.writes]
        assert not transport._progress_path(a15_sha).exists()


def test_wifi_verify_failure_rolls_back_checkpoint(
    tmp_path: Path, a15_image: Path
) -> None:
    base = _write_ext2_image(tmp_path / "base_fail.bin", A15_SIZE, label=b"ZVE10-FAIL")
    with _flash_agent() as agent:
        agent.corrupt_writes = True
        transport = _wifi_transport(tmp_path, agent)
        try:
            with pytest.raises(RuntimeError, match="写后校验失败"):
                transport.flash_image(a15_image, diff_from=base, chunk_kb=4096)
        finally:
            transport.close()
        progress = transport._progress_path(image_audit.sha256_file(a15_image))
        assert progress.exists()
        payload = json.loads(progress.read_text(encoding="utf-8"))
        assert payload["completed_offsets"] == []  # 失败块已回滚


def test_wifi_stale_checkpoint_refuses_before_write(tmp_path: Path, a15_image: Path, a15_sha: str) -> None:
    with _flash_agent() as agent:
        transport = _wifi_transport(tmp_path, agent)
        progress = transport._progress_path(a15_sha)
        progress.parent.mkdir(parents=True)
        progress.write_text('{"completed_offsets": [0]}', encoding="utf-8")
        try:
            with pytest.raises(safety.SafetyViolationError, match="待跳过区间"):
                transport.flash_image(a15_image, chunk_kb=4096)
        finally:
            transport.close()
        assert agent.writes == [] and progress.exists()


def test_wifi_cancel_flushes_written_blocks(tmp_path: Path, a15_image: Path, a15_sha: str, monkeypatch) -> None:
    cancel = threading.Event()
    written = []
    calls = []

    def write(device, offset, blob):
        written.append((device, offset, len(blob)))
        cancel.set()

    adapter = wifi.WifiFlashTransport("127.0.0.1", repo_root=tmp_path)
    client = types.SimpleNamespace(size=lambda _: A15_SIZE, wr_chunk=write, sync=lambda: calls.append("sync"))
    monkeypatch.setattr(adapter, "_connect", lambda: client)
    with pytest.raises(job_manager.JobCancelled):
        adapter.flash_image(a15_image, cancel_event=cancel, auto_reset_fuse=False)
    assert calls == ["sync"] and written == [("/dev/nflasha15", 0, DEFAULT_CHUNK)]
    assert json.loads(adapter._progress_path(a15_sha).read_text())["completed_offsets"] == [0]


def test_wifi_backup_partitions(tmp_path: Path) -> None:
    content = b"BACKUP-CONTENT-" * 64  # 960 B
    with FakeAgent(
        devices={
            "/dev/nflasha15": _SparseDevice(2 * MB, prefix=content),
            "/dev/nflasha5": _SparseDevice(512, prefix=b"WBI1" + b"\x02" * 8),
        }
    ) as agent:
        transport = _wifi_transport(tmp_path, agent)
        out = tmp_path / "backup"
        try:
            manifest = transport.backup_partitions(out)
        finally:
            transport.close()
    assert manifest["transport"] == "wifi"
    assert manifest["errors"] == []
    assert manifest["include_wbi"] is True
    assert {item["partition"] for item in manifest["partitions"]} == {
        "nflasha15",
        "nflasha5",
    }
    a15 = out / "nflasha15.bin"
    wbi = out / "nflasha5.bin"
    assert a15.stat().st_size == 2 * MB
    assert a15.read_bytes()[: len(content)] == content
    assert wbi.stat().st_size == 512
    assert wbi.read_bytes()[:4] == b"WBI1"
    metadata = json.loads((out / "backup_metadata.json").read_text(encoding="utf-8"))
    assert metadata["partitions"][0]["sha256"] == image_audit.sha256_file(a15)
    assert metadata["partitions"][1]["sha256"] == image_audit.sha256_file(wbi)


def test_wifi_boot_log_and_reboot(tmp_path: Path) -> None:
    boot_log = b"[    0.000000] Booting Linux\n[    0.12] astra: fail_v2=0\n"
    with FakeAgent(
        files={"/log/astra/boot.log": boot_log, "/version.txt": b"ZVE10 2.03\n"}
    ) as agent:
        transport = _wifi_transport(tmp_path, agent)
        try:
            summary = transport.pull_and_analyze_boot_log(tmp_path / "logs")
            assert len(summary["files"]) == 1
            local = Path(summary["files"][0]["path"])
            assert local.read_bytes() == boot_log
            assert (tmp_path / "logs" / "boot_log_manifest.json").is_file()

            reboot = transport.reboot_camera()
            assert reboot["transport"] == "wifi"
            assert reboot["rebooted"] is True
        finally:
            transport.close()


def test_wifi_reset_fuse(tmp_path: Path) -> None:
    with FakeAgent(files={"/setting/astra/fail_v2": b"3\n"}) as agent:
        transport = _wifi_transport(tmp_path, agent)
        try:
            result = transport.reset_astra_fuse()
        finally:
            transport.close()
        assert result["command"] == wifi.RESET_FUSE_COMMAND
        assert result["fail_v2"] == "0"
        assert agent.synced >= 1
        assert any("fail_v2" in command for command in agent.commands)


# ---------------------------------------------------------------------------
# FastbootTransport（mock ToolkitFastbootClient）
# ---------------------------------------------------------------------------


class FakeFastbootClient:
    def __init__(
        self,
        *,
        content_path: Path | None = None,
        device_sha: str | None = None,
        corrupt_sha: bool = False,
        partitions: dict[str, tuple[int, int, int]] | None = None,
        wbi_prefix: bytes = b"",
    ) -> None:
        self.identity = b"ZVE10-TEST"
        self.partitions = dict(
            partitions
            or {
                "nflasha15": (
                    safety.PARTITION_A15_START_LBA * safety.SECTOR_SIZE,
                    A15_SIZE,
                    0x01,
                ),
                "nflasha5": (safety.FORBIDDEN_SECTOR_WBI * safety.SECTOR_SIZE, 62914560, 0x02),
            }
        )
        self.content_path = Path(content_path) if content_path else None
        self.device_sha = device_sha
        self.corrupt_sha = corrupt_sha
        self.wbi = bytearray(512)
        if wbi_prefix:
            self.wbi[: len(wbi_prefix)] = wbi_prefix
        self.flashed: list[tuple[str, int, int]] = []
        self.raw_writes: list[tuple[str, int]] = []
        self.fetch_sha_calls = 0
        self.rebooted = False
        self.closed = False
        self.connected = False

    # -- 连接 ------------------------------------------------------------
    def connect(self, timeout: float = 60.0, allow_writer: bool = True, verbose: bool = True):
        self.connected = True
        return self

    def close(self) -> None:
        self.closed = True

    # -- 查询 ------------------------------------------------------------
    def get_partitions(self) -> dict[str, tuple[int, int, int]]:
        return dict(self.partitions)

    def get_partition_size(self, partition: str) -> int:
        return self.partitions[partition][1]

    def getvar(self, name: str, _dev=None):
        return {
            "product": "ZVE10",
            "version": "0.5",
            "max-download-size": "0x100000",
        }.get(name)

    # -- 刷写 / 读取 -----------------------------------------------------
    def flash_sparse_slices(self, partition, partition_size, slices, progress_cb=None) -> None:
        for offset, blob in slices:
            self.flashed.append((partition, int(offset), len(blob)))

    def flash_raw(self, partition: str, blob: bytes) -> None:
        self.raw_writes.append((partition, len(blob)))
        if partition == "nflasha5":
            self.wbi[:] = bytes(blob)[:512]

    def fetch_exact(self, partition: str, offset: int, size: int, timeout: int = 15000) -> bytes:
        if partition == "nflasha5":
            return bytes(self.wbi[offset : offset + size])
        if self.content_path is not None:
            with open(self.content_path, "rb") as handle:
                handle.seek(offset)
                return handle.read(size)
        return b"\x00" * size

    def fetch_sha256(self, partition, total_size, batch_bytes=None, progress_cb=None) -> str:
        self.fetch_sha_calls += 1
        if progress_cb:
            progress_cb(total_size // 2, total_size)
            progress_cb(total_size, total_size)
        if self.corrupt_sha:
            return "0" * 64
        return self.device_sha or ("0" * 64)

    def reboot(self) -> bool:
        self.rebooted = True
        return True


def _fastboot_transport(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, client: FakeFastbootClient
) -> fb.FastbootTransport:
    monkeypatch.setattr(fb, "_max_slice_bytes", lambda: 16 * MB)
    return fb.FastbootTransport(
        repo_root=tmp_path, client_factory=lambda repo_root=None: client
    )


def test_fastboot_probe(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    small = _write_ext2_image(tmp_path / "probe_ext2.bin", 4 * MB)
    client = FakeFastbootClient(
        content_path=small,
        wbi_prefix=b"WBI1" + b"\x00" * 20,
    )
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    result = transport.probe()
    assert result.transport == "fastboot"
    assert result.connected is True
    assert result.identity == "ZVE10-TEST"
    assert result.partitions["nflasha15"]["size_bytes"] == A15_SIZE
    assert result.partitions["nflasha15"]["start_lba"] == safety.PARTITION_A15_START_LBA
    assert result.superblock is not None and result.superblock.valid_ext2 is True
    assert result.wbi is not None and result.wbi.present is True
    assert result.error is None
    assert any("fail_v2" in note for note in result.notes)


def test_fastboot_probe_unavailable(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    def broken(repo_root=None):
        raise OSError("no fastboot device")

    monkeypatch.setattr(fb, "_max_slice_bytes", lambda: 16 * MB)
    transport = fb.FastbootTransport(repo_root=tmp_path, client_factory=broken)
    result = transport.probe()
    assert result.connected is False
    assert result.error
    assert any("Fastboot" in note for note in result.notes)


def test_fastboot_full_flash_verify(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    client = FakeFastbootClient(device_sha=a15_sha)
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    messages = []
    reporter = types.SimpleNamespace(update=lambda **fields: messages.append(fields.get("message", "")))
    result = transport.flash_image(a15_image, reporter=reporter)
    assert "回读校验 150.0 MiB / 300.0 MiB" in messages

    slices = math.ceil(A15_SIZE / (16 * MB))
    assert result["mode"] == "full"
    assert result["verify"] is True
    assert result["verified_sha256"] == a15_sha
    assert result["slices_total"] == slices
    assert result["slices_written"] == slices
    assert result["slices_resumed"] == 0
    assert result["bytes_written"] == A15_SIZE
    assert result["block_states"] == [models.BLOCK_STATE_VERIFIED] * slices
    assert [item[0] for item in client.flashed] == ["nflasha15"] * slices
    assert client.raw_writes == []  # 常规刷写绝不触碰 nflasha5
    assert client.fetch_sha_calls == 1
    assert not transport._progress_path(a15_sha).exists()


def test_fastboot_diff_flash(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    base = _write_ext2_image(tmp_path / "base.bin", A15_SIZE, label=b"ZVE10-FB-BASE")
    client = FakeFastbootClient(device_sha=a15_sha)
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    result = transport.flash_image(a15_image, diff_from=base)

    assert result["mode"] == "diff"
    assert result["slices_total"] == 1
    assert result["slices_written"] == 1
    assert result["bytes_written"] == DEFAULT_CHUNK
    assert client.flashed == [("nflasha15", 0, DEFAULT_CHUNK)]
    assert client.raw_writes == []
    assert not transport._progress_path(a15_sha).exists()


def test_fastboot_resume_progress(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    client = FakeFastbootClient(device_sha=a15_sha, content_path=a15_image)
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    progress = transport._progress_path(a15_sha)
    progress.parent.mkdir(parents=True, exist_ok=True)
    progress.write_text(json.dumps({"completed_offsets": [0, 16 * MB]}), encoding="utf-8")

    result = transport.flash_image(a15_image)
    slices = math.ceil(A15_SIZE / (16 * MB))
    assert result["resumed"] is True
    assert result["slices_resumed"] == 2
    assert result["slices_written"] == slices - 2
    assert result["bytes_written"] == A15_SIZE - 32 * MB
    assert all(offset != 0 for _p, offset, _n in client.flashed)
    assert not progress.exists()


@pytest.mark.parametrize("channel", ["fastboot", "wifi"])
def test_dry_run_no_connection_or_checkpoint_change(
    channel: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    if channel == "fastboot":
        transport = fb.FastbootTransport(repo_root=tmp_path)
        monkeypatch.setattr(transport, "_get_client", lambda: pytest.fail("不应连接设备"))
    else:
        transport = wifi.WifiFlashTransport("127.0.0.1", repo_root=tmp_path)
        monkeypatch.setattr(transport, "_connect", lambda: pytest.fail("不应连接设备"))
    progress = transport._progress_path(a15_sha)
    progress.parent.mkdir(parents=True)
    old = b'{"completed_offsets": [0]}'
    progress.write_bytes(old)
    result = transport.flash_image(a15_image, dry_run=True, reset_progress=True)
    assert result["pending_bytes"] == A15_SIZE and progress.read_bytes() == old
    progress.write_text(json.dumps({"completed_offsets": [0], "image_sha256": "0" * 64}))
    assert transport.flash_image(a15_image, dry_run=True)["pending_bytes"] == A15_SIZE


def test_fastboot_stale_checkpoint_and_missing_partition_block_writes(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    client = FakeFastbootClient(device_sha=a15_sha)
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    progress = transport._progress_path(a15_sha)
    progress.parent.mkdir(parents=True)
    progress.write_bytes(b'{"completed_offsets":[0]}')
    with pytest.raises(safety.SafetyViolationError, match="待跳过区间"):
        transport.flash_image(a15_image, verify=False)
    client.partitions.clear()
    with pytest.raises(safety.SafetyViolationError, match="起始 LBA"):
        transport.flash_image(a15_image, reset_progress=True)
    assert not client.flashed and not client.raw_writes


def test_factory_restore_only_accepts_known_factory_digest(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    client = FakeFastbootClient(device_sha=a15_sha)
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    with pytest.raises(safety.SafetyViolationError, match="原厂 SHA-256"):
        transport.restore_factory(a15_image)
    assert not client.connected
    monkeypatch.setattr(safety, "FACTORY_A15_SHA256_SET", frozenset([a15_sha]))
    result = transport.restore_factory(a15_image, verify=False, fresh=False)
    assert result["flash"]["verified_sha256"] == a15_sha
    assert client.rebooted and not client.raw_writes


def test_fastboot_verify_failure_rolls_back(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    client = FakeFastbootClient(corrupt_sha=True)
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    with pytest.raises(RuntimeError, match="写后回读校验失败"):
        transport.flash_image(a15_image)
    assert not transport._progress_path(a15_sha).exists()  # 断点被回滚
    assert client.fetch_sha_calls == 1


def test_fastboot_wbi_write_blocked_in_normal_path(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path, a15_sha: str
) -> None:
    client = FakeFastbootClient(device_sha=a15_sha)
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    transport.flash_image(a15_image)
    assert client.raw_writes == []
    assert client.wbi[:4] == b"\x00\x00\x00\x00"
    with pytest.raises(safety.SafetyViolationError):
        safety.assert_partition_writable("nflasha5", start_lba=safety.FORBIDDEN_SECTOR_WBI)


def test_fastboot_restore_wbi(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    header = b"WBI1" + bytes(i % 256 for i in range(1, 509))
    factory = tmp_path / "nflasha5.bin"
    factory.write_bytes(header)

    client = FakeFastbootClient()
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    result = transport.restore_wbi(factory)
    assert result["verified"] is True
    assert result["partition"] == "nflasha5"
    assert result["start_lba"] == safety.FORBIDDEN_SECTOR_WBI
    assert bytes(client.wbi) == header
    assert client.rebooted is True
    assert client.raw_writes == [("nflasha5", 512)]


def test_fastboot_restore_wbi_rejects_wrong_lba(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    factory = tmp_path / "nflasha5.bin"
    factory.write_bytes(b"WBI1" + b"\x05" * 508)
    client = FakeFastbootClient(
        partitions={
            "nflasha15": (
                safety.PARTITION_A15_START_LBA * safety.SECTOR_SIZE,
                A15_SIZE,
                1,
            ),
            "nflasha5": (0x2C001 * safety.SECTOR_SIZE, 62914560, 2),
        }
    )
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    with pytest.raises(safety.SafetyViolationError):
        transport.restore_wbi(factory)
    assert client.raw_writes == []


def test_wbi_check_cancel_before_write_and_keep_verified_result(tmp_path: Path, monkeypatch) -> None:
    header = tmp_path / "nflasha5.bin"
    header.write_bytes(b"WBI1" + bytes(508))
    cancel = threading.Event()
    client = FakeFastbootClient()
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    original = client.get_partitions

    def cancel_at_partitions():
        cancel.set()
        return original()

    monkeypatch.setattr(client, "get_partitions", cancel_at_partitions)
    with pytest.raises(job_manager.JobCancelled):
        transport.restore_wbi(header, cancel_event=cancel)
    assert not client.raw_writes
    monkeypatch.setattr(client, "get_partitions", original)
    cancel.clear()
    readback = client.fetch_exact

    def cancel_at_readback(*args):
        cancel.set()
        return readback(*args)

    monkeypatch.setattr(client, "fetch_exact", cancel_at_readback)
    result = transport.restore_wbi(header, cancel_event=cancel)
    assert result["verified"] and not client.rebooted and "跳过自动重启" in result["notes"][0]


def test_fastboot_restore_wbi_rejects_bad_magic(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    factory = tmp_path / "bad_wbi.bin"
    factory.write_bytes(b"XXXX" + b"\x00" * 508)
    transport = _fastboot_transport(tmp_path, monkeypatch, FakeFastbootClient())
    with pytest.raises(RuntimeError, match="magic"):
        transport.restore_wbi(factory)


def test_fastboot_restore_factory_requires_wbi_source(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path
) -> None:
    client = FakeFastbootClient()
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    with pytest.raises(safety.SafetyViolationError):
        transport.restore_factory(a15_image, write_wbi=True, factory_a5=None)
    assert client.flashed == []


def test_fastboot_cancel(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, a15_image: Path
) -> None:
    client = FakeFastbootClient()
    transport = _fastboot_transport(tmp_path, monkeypatch, client)
    event = threading.Event()
    event.set()
    with pytest.raises(job_manager.JobCancelled):
        transport.flash_image(a15_image, cancel_event=event)
    assert client.flashed == []


# ---------------------------------------------------------------------------
# Pico 注入（mock 串口链路）
# ---------------------------------------------------------------------------


class FakePicoLink:
    def __init__(self, *, cancel_after: int | None = None, event: threading.Event | None = None):
        self.version = fb.PICO_DEFAULT_VERSION
        self.commands: list[int] = []
        self.records = 0
        self.released = False
        self.closed = False
        self.cancel_after = cancel_after
        self.event = event

    def exchange(self, command: int, data: bytes = b"") -> bytes:
        self.commands.append(command)
        if command == 1:
            return self.version
        if command == 3:
            if data == b"\x00":
                self.released = True
            return b""
        if command == 4:
            self.records += 1
            if self.cancel_after is not None and self.event is not None:
                if self.records >= self.cancel_after:
                    self.event.set()
            return b""
        return b""

    def status(self) -> dict:
        return {
            "mode": 0,
            "gpio_function": 5,
            "level": 0,
            "pull_up": 0,
            "pull_down": 0,
            "push_pull_build": 0,
            "blob_pending": 0,
        }

    def close(self) -> None:
        self.closed = True


def _pico_stub() -> types.SimpleNamespace:
    return types.SimpleNamespace(
        VERSION=fb.PICO_DEFAULT_VERSION,
        make_records=lambda payload: [b"REC-1", b"REC-2"],
        idle=lambda status: int(status.get("mode", 1)) == 0,
    )


def test_pico_inject_success(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    stage1 = tmp_path / "stage1.bin"
    stage1.write_bytes(b"\xAA" * 64)
    link = FakePicoLink()
    monkeypatch.setattr(fb, "_inject_module", _pico_stub)
    monkeypatch.setattr(fb, "_make_pico_link", lambda port: link)

    result = fb.run_pico_inject(
        port="COM_TEST",
        duration=1,
        record_gap=0.01,
        stage1_path=stage1,
    )
    assert result["transport"] == "fastboot"
    assert result["mode"] == "pico_inject"
    assert result["records_sent"] >= 1
    assert result["passes"] >= 1
    assert result["released"] is True
    assert link.released is True
    assert link.closed is True
    assert 1 in link.commands and 3 in link.commands and 4 in link.commands


def test_pico_inject_cancel_releases_pico(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    stage1 = tmp_path / "stage1.bin"
    stage1.write_bytes(b"\xBB" * 64)
    event = threading.Event()
    link = FakePicoLink(cancel_after=3, event=event)
    monkeypatch.setattr(fb, "_inject_module", _pico_stub)
    monkeypatch.setattr(fb, "_make_pico_link", lambda port: link)

    with pytest.raises(job_manager.JobCancelled):
        fb.run_pico_inject(
            port="COM_TEST",
            duration=30,
            record_gap=0.01,
            stage1_path=stage1,
            cancel_event=event,
        )
    assert link.released is True  # 退出时必须把 Pico 释放回空闲态
    assert link.closed is True


# ---------------------------------------------------------------------------
# JobManager
# ---------------------------------------------------------------------------


def _drain(events: queue.Queue) -> list[dict]:
    collected: list[dict] = []
    while True:
        try:
            collected.append(events.get_nowait())
        except queue.Empty:
            return collected


def test_job_conflict_and_sse_events() -> None:
    manager = job_manager.JobManager()
    events = manager.subscribe()
    release = threading.Event()
    started = threading.Event()

    def runner(reporter, cancel_event):
        reporter.update(
            phase="flash",
            message="刷写中",
            done_units=1,
            total_units=4,
            bytes_done=10,
            bytes_total=40,
            block_states=[1, 2, 3, 4, 5, 0],
        )
        reporter.log("hello-job")
        started.set()
        release.wait(5)
        return {"ok": True}

    status = manager.start_job("flash", "fastboot", runner)
    assert status.state in ("queued", "running")
    assert started.wait(5) is True

    active = manager.active_job()
    assert active is not None and active.job_id == status.job_id
    with pytest.raises(job_manager.JobConflictError):
        manager.start_job("flash", "wifi", lambda reporter, cancel_event: {})

    release.set()
    final = manager.wait_job(status.job_id, timeout=5)
    assert final is not None
    assert final.state == "succeeded"
    assert final.progress_pct == 100.0
    assert final.result == {"ok": True}
    assert any("hello-job" in line for line in final.logs)
    assert manager.active_job() is None

    collected = _drain(events)
    updates = [item["job"] for item in collected if item.get("type") == "job_update"]
    assert updates and updates[-1]["state"] == "succeeded"
    assert any(job["block_states"] == [1, 2, 3, 4, 5, 0] for job in updates)
    assert any(
        item.get("type") == "job_log" and "hello-job" in item.get("line", "")
        for item in collected
    )

    # 任务结束后可以再起新任务
    idle = manager.start_job("backup", "wifi", lambda reporter, cancel_event: {"n": 1})
    manager.wait_job(idle.job_id, timeout=5)
    assert manager.get_job(idle.job_id).state == "succeeded"
    manager.shutdown(timeout=1)


def test_job_cancel() -> None:
    manager = job_manager.JobManager()
    started = threading.Event()

    def runner(reporter, cancel_event):
        reporter.update(phase="flash", message="长任务", total_units=100)
        started.set()
        while True:
            reporter.check_cancelled()
            time.sleep(0.01)

    status = manager.start_job("flash", "wifi", runner)
    assert started.wait(5) is True
    assert manager.cancel_job(status.job_id) is True
    final = manager.wait_job(status.job_id, timeout=5)
    assert final is not None
    assert final.state == "cancelled"
    assert final.finished_at is not None
    assert manager.cancel_job("does-not-exist") is False
    manager.shutdown(timeout=1)


def test_completed_job_is_not_cancelled_by_late_request() -> None:
    manager = job_manager.JobManager()
    started, finish = threading.Event(), threading.Event()

    def runner(reporter, cancel_event):
        started.set()
        assert finish.wait(3)
        return {"verified": True}

    job = manager.start_job("restore_wbi", "fastboot", runner)
    assert started.wait(3)
    assert manager.cancel_job(job.job_id)
    assert manager.active_job().cancel_requested
    finish.set()
    final = manager.wait_job(job.job_id, timeout=5)
    assert final.state == "succeeded" and final.result == {"verified": True}
    assert "中止请求未生效" in final.message


def test_cli_failure_is_reported_as_a_failed_job() -> None:
    manager = job_manager.JobManager()
    job = manager.start_job("backup", "usb_jiritsu", lambda *_: sys.exit(2))
    final = manager.wait_job(job.job_id, timeout=5)
    assert final.state == "failed" and "SystemExit" in final.error


def test_job_list_and_lookup() -> None:
    manager = job_manager.JobManager()
    first = manager.start_job("probe", "fastboot", lambda reporter, cancel_event: {})
    manager.wait_job(first.job_id, timeout=5)
    listed = manager.list_jobs(limit=5)
    assert isinstance(listed, list) and listed
    assert isinstance(listed[0], dict)
    assert listed[0]["job_id"] == first.job_id
    assert manager.get_job("missing") is None
    events = manager.subscribe()
    manager.unsubscribe(events)
    manager.shutdown(timeout=1)


def test_usb_jiritsu_probe_smoke(monkeypatch: pytest.MonkeyPatch) -> None:
    # 无 USB 硬件 / 无 PMCA 依赖时必须安全降级，返回结构化 dict。
    def unavailable():
        raise ImportError("模拟无 USB 驱动")

    monkeypatch.setattr(usbj, "_import_jiritsu_lib", unavailable)
    monkeypatch.setattr(usbj, "_pyusb_pids", unavailable)
    info = usbj.probe_usb_msc_present()
    assert info["present"] is False and info["pids"] == [] and info["error"]


def test_usb_backup_uses_requested_directory(tmp_path: Path) -> None:
    original = tmp_path / "firmware" / "backup" / "nflasha15.bin"
    original.parent.mkdir(parents=True)
    original.write_bytes(b"original")

    def backup(names, *, output_dir):
        assert names == ["nflasha15"]
        (output_dir / "nflasha15.bin").write_bytes(b"copy")

    module = types.SimpleNamespace(cmd_backup=backup, PARTS={"nflasha15": (4, "test")})
    adapter = usbj.UsbJiritsuTransport(repo_root=tmp_path, cam_factory=lambda: module)
    result = adapter.backup_partitions(tmp_path / "snapshot", partitions=["nflasha15"])
    assert not result["errors"] and result["partitions"][0]["size_ok"]
    assert original.read_bytes() == b"original"
    with pytest.raises(FileExistsError):
        adapter.backup_partitions(original.parent, partitions=["nflasha15"])
