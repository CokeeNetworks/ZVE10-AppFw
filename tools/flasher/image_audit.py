"""离线镜像审计：扫描 / ext2 超级块 / 内部 ELF / zip + SHA256SUMS / 差分预览。

全部使用标准库实现；只有真正需要解析 ext2 目录树时才延迟导入仓库里已有的
``tools/flash/ext2_read.py``（它本身也只依赖标准库）。
"""

from __future__ import annotations

import hashlib
import os
import re
import shutil
import struct
import sys
import tempfile
import zipfile
from pathlib import Path

try:  # pragma: no cover - 包导入
    from . import safety
    from .models import (
        DiffPreviewResult,
        ImageAuditResult,
        ImageFileCheck,
        SuperblockInfo,
    )
except ImportError:  # pragma: no cover - tools/flasher 直接进 sys.path
    import safety  # type: ignore
    from models import (  # type: ignore
        DiffPreviewResult,
        ImageAuditResult,
        ImageFileCheck,
        SuperblockInfo,
    )

# ---------------------------------------------------------------------------
# 常量
# ---------------------------------------------------------------------------

EXT2_MAGIC = 0xEF53
SUPERBLOCK_OFFSET = 1024
SUPERBLOCK_HEAD_BYTES = 4096
#: 与 toolkit_session.MAX_RAW_BYTES_PER_SLICE 保持一致（255 * 4096）。
SPARSE_SLICE_BYTES = 1_044_480
#: 单次 sparse 分片写入的保守耗时估计（USB 2.0 + stage2）。
FASTBOOT_MBPS = 4.0
#: Wi-Fi 7777 实测吞吐保守值。
WIFI_MBPS = 2.5
FASTBOOT_SLICE_OVERHEAD_SEC = 0.45
WIFI_CHUNK_OVERHEAD_SEC = 0.02

#: 审计关注的镜像内部路径（SPEC §1.4 + §3）。
AUDIT_INTERNAL_PATHS = (
    "/lib/appFwBoot.so",
    "/tool/LeakTracer.so",
    "/lib/libObj.so",
    "/lib/appFw.so",
    "/bin/im.elf",
)
REQUIRED_INTERNAL_PATHS = ("/lib/appFwBoot.so", "/lib/libObj.so")

_SHA256_HEX_RE = re.compile(r"^([0-9a-fA-F]{64})\s+\*?(.+?)\s*$")
_ZIP_BIN_CANDIDATE_RE = re.compile(r"nflasha15(?!\d)[^/\\]*\.bin$", re.IGNORECASE)
_SUMS_NAME = re.compile(r"SHA256SUMS(?:[_-][\w.-]+)?(?:\.txt)?$", re.IGNORECASE)
_MAX_SUMS_BYTES = 1024 * 1024

_EXT2_MODULE = None


# ---------------------------------------------------------------------------
# 小工具
# ---------------------------------------------------------------------------


def _u16(buf: bytes, offset: int) -> int:
    return struct.unpack_from("<H", buf, offset)[0]


def _u32(buf: bytes, offset: int) -> int:
    return struct.unpack_from("<I", buf, offset)[0]


def sha256_file(path: str | Path, chunk_size: int = 1024 * 1024) -> str:
    """流式计算文件 SHA-256。"""

    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        while True:
            block = handle.read(chunk_size)
            if not block:
                break
            digest.update(block)
    return digest.hexdigest()


#: 兼容别名（内部测试 / 其他模块使用）。
_sha256_file = sha256_file


def human_size(size_bytes: int) -> str:
    """1536 -> ``1.5 KiB``。"""

    value = float(max(0, int(size_bytes)))
    for unit in ("B", "KiB", "MiB", "GiB", "TiB"):
        if value < 1024.0 or unit == "TiB":
            if unit == "B":
                return f"{int(value)} B"
            return f"{value:.1f} {unit}"
        value /= 1024.0
    return f"{value:.1f} TiB"  # pragma: no cover


def _default_cache_dir() -> Path:
    return Path(__file__).resolve().parents[2] / "build_out" / ".flasher_cache"


def _safe_name(name: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9_.-]+", "_", name).strip("._")
    return cleaned or "image.bin"


# ---------------------------------------------------------------------------
# ext2 超级块
# ---------------------------------------------------------------------------


def parse_ext2_superblock(buf_4k: bytes) -> SuperblockInfo:
    """解析镜像头 4 KiB（超级块位于偏移 1024，magic 在 +0x38）。

    输入过短 / 非 ext2 时返回 ``valid_ext2=False`` 的 :class:`SuperblockInfo`，
    不抛异常，方便上层直接把结果塞进 HTTP 响应。
    """

    info = SuperblockInfo()
    buf = bytes(buf_4k or b"")
    base = SUPERBLOCK_OFFSET
    if len(buf) < base + 0x3C:
        return info

    info.magic = _u16(buf, base + 0x38)
    info.state = _u16(buf, base + 0x3A)
    if len(buf) < base + 0x88:
        info.valid_ext2 = False
        return info

    info.inodes_count = _u32(buf, base + 0x00)
    info.blocks_count = _u32(buf, base + 0x04)
    info.free_blocks = _u32(buf, base + 0x0C)
    info.free_inodes = _u32(buf, base + 0x10)
    log_block_size = _u32(buf, base + 0x18)
    if log_block_size <= 6:
        info.block_size = 1024 << log_block_size
    else:
        info.block_size = 0

    label_raw = buf[base + 0x78 : base + 0x88]
    info.label = label_raw.split(b"\x00", 1)[0].decode("latin-1", "replace").strip()

    info.valid_ext2 = (
        info.magic == EXT2_MAGIC
        and info.inodes_count > 0
        and info.blocks_count > 0
        and info.block_size >= 1024
        and info.block_size <= 65536
        and info.blocks_count * info.block_size >= 2048
    )
    return info


# ---------------------------------------------------------------------------
# 本地镜像扫描
# ---------------------------------------------------------------------------


def _walk_images(base: Path, max_depth: int):
    """深度受限、容忍权限错误的 ``.bin`` / ``.zip`` 遍历。"""

    stack = [(base, 0)]
    while stack:
        current, depth = stack.pop()
        try:
            entries = sorted(current.iterdir(), key=lambda p: p.name)
        except OSError:
            continue
        for entry in entries:
            name = entry.name
            if name.startswith(".") or entry.is_symlink():
                continue
            try:
                if entry.is_dir():
                    if depth < max_depth:
                        stack.append((entry, depth + 1))
                    continue
            except OSError:
                continue
            if entry.suffix.lower() in (".bin", ".zip"):
                yield entry


def scan_local_images(repo_root: Path) -> list[dict]:
    """扫描仓库内可能的 nflasha15 镜像，按修改时间倒序返回。

    搜索位置（深度 <= 2）：

    * ``<repo>/build_out``
    * ``<repo>/release_builds``
    * ``<repo 的父目录>/release_builds``
    * ``<repo>/firmware/backup``
    """

    root = Path(repo_root).resolve()
    search_dirs = [
        ("build_out", root / "build_out"),
        ("release_builds", root / "release_builds"),
        ("release_builds", root.parent / "release_builds"),
        ("firmware/backup", root / "firmware" / "backup"),
    ]

    found: list[dict] = []
    seen: set[str] = set()
    for category, base in search_dirs:
        if base.is_symlink() or not base.is_dir():
            continue
        for path in _walk_images(base, max_depth=2):
            try:
                resolved = str(path.resolve())
                stat = path.stat()
            except OSError:
                continue
            if resolved in seen:
                continue
            seen.add(resolved)
            # 跳过 build_out 中极小的非分区二进制（如 7 KB hook blob），避免污染刷机镜像列表
            is_zip = path.suffix.lower() == ".zip"
            if not is_zip and path.name.lower().startswith("nflasha") and not _ZIP_BIN_CANDIDATE_RE.fullmatch(path.name):
                continue  # a5 等备份不可当作常规刷写候选项。
            if (
                category == "build_out"
                and not is_zip
                and stat.st_size < 1024 * 1024
                and "nflasha" not in path.name.lower()
            ):
                continue
            found.append(
                {
                    "path": resolved,
                    "name": path.name,
                    "size_bytes": int(stat.st_size),
                    "mtime": float(stat.st_mtime),
                    "category": category,
                    "is_zip": is_zip,
                }
            )

    found.sort(key=lambda item: item["mtime"], reverse=True)
    return found


# ---------------------------------------------------------------------------
# zip 解包
# ---------------------------------------------------------------------------


def _member_name(name: str) -> str:
    return name.replace("\\", "/").rsplit("/", 1)[-1]


def zip_sha256sums_text(zip_path: str | Path) -> str | None:
    """读取 zip 内的 ``SHA256SUMS.txt``（不存在返回 ``None``）。"""

    with zipfile.ZipFile(zip_path) as archive:
        sums = [i for i in archive.infolist() if _SUMS_NAME.fullmatch(_member_name(i.filename))]
        if not sums:
            return None
        if sum(i.file_size for i in sums) > _MAX_SUMS_BYTES:
            raise ValueError("SHA256SUMS 清单过大")
        return "\n".join(archive.read(i).decode("utf-8-sig") for i in sums)


def parse_sha256sums(text: str | None) -> dict[str, str]:
    """解析 ``<hex>  <name>`` 行，返回 ``{小写文件名: 小写sha256}``。"""

    entries: dict[str, str] = {}
    for line in (text or "").splitlines():
        line = line.lstrip("\ufeff").strip()
        if not line or line.startswith("#"):
            continue
        match = _SHA256_HEX_RE.match(line)
        if match is None:
            continue
        name = _member_name(match.group(2)).lower()
        digest = match.group(1).lower()
        if entries.setdefault(name, digest) != digest:
            raise ValueError(f"SHA256SUMS 对 {name} 给出了不同摘要")
    return entries


def _pick_zip_member(names) -> str | None:
    candidates = [name for name in names if _ZIP_BIN_CANDIDATE_RE.fullmatch(_member_name(name))]
    if not candidates:
        return None
    if len(candidates) != 1:
        raise ValueError("ZIP 包含多个 nflasha15 镜像，请解压后明确选择一个 .bin")
    return candidates[0]


def extract_zip_image_if_needed(
    path: str | Path,
    cache_dir: str | Path | None = None,
) -> tuple[Path, bool, str | None]:
    """若 ``path`` 是 zip 则解出 ``nflasha15*.bin``。

    :returns: ``(bin_path, extracted, note)``；失败时 ``note`` 为错误文本，
        ``bin_path`` 仍返回原始路径方便调用方记录。
    """

    source = Path(path)
    if source.suffix.lower() != ".zip":
        return source, False, None
    if not source.is_file():
        return source, False, f"zip 文件不存在: {source}"

    try:
        with zipfile.ZipFile(source) as archive:
            names = archive.namelist()
            member = _pick_zip_member(names)
            if member is None:
                return (
                    source,
                    False,
                    f"zip 内未找到 nflasha15*.bin（共 {len(names)} 个条目）",
                )
            info = archive.getinfo(member)
            if info.file_size > safety.EXPECTED_A15_SIZE:
                raise ValueError("ZIP 内镜像尺寸超过 300 MiB")
            # 相同文件名的不同版本必须能同时作为目标和基准；不依赖 mtime。
            cache_root = (Path(cache_dir) if cache_dir else _default_cache_dir()) / sha256_file(source)
            cache_root.mkdir(parents=True, exist_ok=True)
            destination = cache_root / f"{_safe_name(source.stem)}_{_safe_name(_member_name(member))}"
            if destination.is_file() and destination.stat().st_size == info.file_size:
                crc = 0
                with destination.open("rb") as cached:
                    for block in iter(lambda: cached.read(1024 * 1024), b""):
                        crc = zipfile.crc32(block, crc)
                if crc == info.CRC:
                    return destination, True, None

            with tempfile.TemporaryDirectory(dir=cache_root) as tmp:
                temporary = Path(tmp) / "image.part"
                with archive.open(info) as reader, temporary.open("wb") as writer:
                    shutil.copyfileobj(reader, writer, length=4 * 1024 * 1024)
                os.replace(temporary, destination)
            return destination, True, None
    except (OSError, ValueError, RuntimeError, zipfile.BadZipFile) as exc:
        return source, False, f"zip 解析失败: {type(exc).__name__}: {exc}"


# ---------------------------------------------------------------------------
# ext2 内部文件
# ---------------------------------------------------------------------------


def _ext2_module():
    global _EXT2_MODULE
    if _EXT2_MODULE is not None:
        return _EXT2_MODULE
    flash_dir = Path(__file__).resolve().parents[1] / "flash"
    if str(flash_dir) not in sys.path:
        sys.path.append(str(flash_dir))
    import importlib

    _EXT2_MODULE = importlib.import_module("ext2_read")
    return _EXT2_MODULE


def _audit_internal_files(bin_path: Path, result: ImageAuditResult) -> None:
    try:
        reader = _ext2_module().Ext2Reader(str(bin_path))
    except Exception as exc:  # noqa: BLE001 - 审计不抛异常
        result.errors.append(f"无法打开 ext2 镜像: {type(exc).__name__}: {exc}")
        return

    try:
        checks: dict[str, ImageFileCheck] = {}
        for remote_path in AUDIT_INTERNAL_PATHS:
            try:
                inode_number = reader.lookup(remote_path)
            except Exception as exc:  # noqa: BLE001
                result.errors.append(f"解析 {remote_path} 失败: {type(exc).__name__}: {exc}")
                checks[remote_path] = ImageFileCheck(path=remote_path, exists=False)
                continue
            if not inode_number:
                checks[remote_path] = ImageFileCheck(path=remote_path, exists=False)
                continue
            try:
                info = reader.inode(inode_number)
                if not 0 < info["size"] <= result.size_bytes:
                    raise ValueError("内部文件大小无效")
                data = reader.read_file(inode_number, verify=False)
            except Exception as exc:  # noqa: BLE001
                result.errors.append(f"读取 {remote_path} 失败: {type(exc).__name__}: {exc}")
                checks[remote_path] = ImageFileCheck(path=remote_path, exists=False)
                continue
            declared_size = int(info.get("size", len(data)))
            checks[remote_path] = ImageFileCheck(
                path=remote_path,
                exists=True,
                size=declared_size,
                sha256=hashlib.sha256(data).hexdigest(),
            )
            if len(data) < declared_size:
                result.errors.append(
                    f"{remote_path} 数据不完整: 读到 {len(data):,} B < inode {declared_size:,} B"
                )

        result.internal_files = [checks[p] for p in AUDIT_INTERNAL_PATHS]

        boot = checks.get("/lib/appFwBoot.so")
        tracer = checks.get("/tool/LeakTracer.so")
        libobj = checks.get("/lib/libObj.so")
        if boot and tracer and boot.exists and tracer.exists:
            same = bool(boot.sha256) and boot.sha256 == tracer.sha256
            result.appfwboot_matches_leaktracer = same
            if not same:
                result.warnings.append(
                    "appFwBoot.so 与 LeakTracer.so 内容不一致（ASTRA 移植链路通常要求二者相同）"
                )
        if libobj and libobj.exists:
            same = libobj.sha256 == safety.STOCK_LIBOBJ_SHA256
            result.libobj_matches_stock = same
            if not same:
                result.warnings.append(
                    "libObj.so 与原厂版本不同（自定义移植镜像属正常，请确认理解影响）"
                )

        for required in REQUIRED_INTERNAL_PATHS:
            check = checks.get(required)
            if check is None or not check.exists:
                result.errors.append(f"镜像缺少必需文件: {required}")
        for optional in AUDIT_INTERNAL_PATHS:
            if optional in REQUIRED_INTERNAL_PATHS:
                continue
            check = checks.get(optional)
            if check is None or not check.exists:
                result.warnings.append(f"镜像缺少可选文件: {optional}")
    finally:
        try:
            reader.close()
        except Exception:  # pragma: no cover
            pass


# ---------------------------------------------------------------------------
# 审计主入口
# ---------------------------------------------------------------------------


def audit_image(
    path: str | Path,
    compute_sha256: bool = True,
    cache_dir: str | Path | None = None,
) -> ImageAuditResult:
    """完整预检一个镜像（raw ``.bin`` 或 ``.zip``）。

    检查项：存在性 / 尺寸 / 4 KiB 对齐 / SHA-256 / ``SHA256SUMS.txt`` /
    ext2 超级块 / 内部 ELF / 是否原厂镜像。
    """

    source = Path(path)
    result = ImageAuditResult(
        path=str(source),
        resolved_bin_path=str(source),
        is_zip=source.suffix.lower() == ".zip",
        size_bytes=0,
        size_ok=False,
        aligned_4k=False,
        sha256="",
        sha256sums_match=None,
        superblock=None,
        is_factory_image=False,
        internal_files=[],
        appfwboot_matches_leaktracer=None,
        libobj_matches_stock=None,
        warnings=[],
        errors=[],
        ready_to_flash=False,
    )

    if not source.is_file():
        result.errors.append(f"镜像不存在: {source}")
        return result
    if source.suffix.lower() not in (".zip", ".bin"):
        result.errors.append("请选择 .bin 镜像或 .zip 发布包")
        return result

    try:
        bin_path, _extracted, note = extract_zip_image_if_needed(source, cache_dir=cache_dir)
    except Exception as exc:  # noqa: BLE001 - 审计必须可恢复
        result.errors.append(f"zip 处理失败: {type(exc).__name__}: {exc}")
        return result

    if note:
        result.errors.append(note)
        return result

    result.resolved_bin_path = str(bin_path)
    try:
        stat = bin_path.stat()
    except OSError as exc:
        result.errors.append(f"无法读取镜像: {exc}")
        return result

    size = int(stat.st_size)
    result.size_bytes = size
    result.size_ok = size == safety.EXPECTED_A15_SIZE
    result.aligned_4k = size % safety.SPARSE_BLK == 0
    if not result.size_ok:
        result.errors.append(
            f"镜像尺寸 {size:,} B != nflasha15 期望 {safety.EXPECTED_A15_SIZE:,} B"
        )
    if not result.aligned_4k:
        result.errors.append(f"镜像尺寸 {size:,} B 未按 {safety.SPARSE_BLK} B 对齐")

    if compute_sha256:
        try:
            result.sha256 = sha256_file(bin_path)
        except OSError as exc:
            result.errors.append(f"SHA-256 计算失败: {exc}")
        if result.sha256:
            result.is_factory_image = result.sha256 in safety.FACTORY_A15_SHA256_SET
    else:
        result.warnings.append("未计算 SHA-256（compute_sha256=False）")

    # 清单使用原始成员名，不能用加过缓存前缀的文件名去查。
    try:
        if result.is_zip:
            with zipfile.ZipFile(source) as archive:
                name = _member_name(_pick_zip_member(archive.namelist()) or "")
            sums_text = zip_sha256sums_text(source)
        else:
            name = source.name
            sidecars = [p for p in source.parent.iterdir() if _SUMS_NAME.fullmatch(p.name) and p.is_file()]
            if sum(p.stat().st_size for p in sidecars) > _MAX_SUMS_BYTES:
                raise ValueError("SHA256SUMS 清单过大")
            sums_text = "\n".join(p.read_text("utf-8-sig") for p in sidecars) if sidecars else None
        if sums_text is not None:
            entries = parse_sha256sums(sums_text)
            expected = entries.get(name.lower()) or entries.get(source.name.lower())
            if expected is None:
                (result.errors if result.is_zip else result.warnings).append("SHA256SUMS 中未找到该镜像条目")
            elif result.sha256:
                result.sha256sums_match = expected == result.sha256
                if not result.sha256sums_match:
                    result.errors.append("SHA256SUMS.txt 校验失败（镜像可能被截断/篡改）")
    except (OSError, ValueError, RuntimeError, zipfile.BadZipFile) as exc:
        result.errors.append(f"读取 SHA256SUMS 失败: {exc}")

    # ---- ext2 超级块 ----
    try:
        with open(bin_path, "rb") as handle:
            head = handle.read(SUPERBLOCK_HEAD_BYTES)
    except OSError as exc:
        result.errors.append(f"读取镜像头失败: {exc}")
        head = b""

    result.superblock = parse_ext2_superblock(head)
    if not result.superblock.valid_ext2:
        result.errors.append(
            f"ext2 超级块无效（magic=0x{result.superblock.magic:04X}，期望 0x{EXT2_MAGIC:04X}）"
        )
    elif result.superblock.blocks_count * result.superblock.block_size != size:
        result.errors.append("ext2 超级块声明的容量与镜像尺寸不一致")
    elif result.superblock.state != 1:
        result.errors.append("ext2 文件系统状态异常，请先离线检查镜像")
    else:
        _audit_internal_files(bin_path, result)

    if result.sha256 and not result.is_factory_image:
        result.warnings.append("SHA-256 不在已知原厂集合内（自定义/移植镜像属正常）")
    if result.sha256 and result.is_factory_image:
        result.warnings.append("检测为原厂镜像（SHA-256 命中已知集合）")

    result.ready_to_flash = bool(result.sha256) and not result.errors
    return result


def require_image(path: Path, cache_dir: Path, expected_sha256: str = "") -> ImageAuditResult:
    """任务开始时重新体检原始文件（包括 ZIP 内的摘要），绑定用户看到的版本。"""
    audit = audit_image(path, cache_dir=cache_dir)
    if not audit.ready_to_flash:
        raise safety.SafetyViolationError(f"{path.name} 体检失败：{'；'.join(audit.errors)}")
    if expected_sha256 and audit.sha256 != expected_sha256.lower():
        raise safety.SafetyViolationError("镜像与体检时的 SHA-256 不一致，请重新体检")
    return audit


# ---------------------------------------------------------------------------
# 差分预览
# ---------------------------------------------------------------------------


def _changed_chunk_indices(image: Path, base: Path, chunk: int) -> list[int]:
    changed: list[int] = []
    with open(image, "rb") as left, open(base, "rb") as right:
        index = 0
        while True:
            left_block = left.read(chunk)
            if not left_block:
                break
            right_block = right.read(chunk)
            if left_block != right_block:
                changed.append(index)
            index += 1
    return changed


def _chunk_ranges(indices) -> list[tuple[int, int]]:
    ranges: list[tuple[int, int]] = []
    for index in sorted(indices):
        if ranges and index == ranges[-1][1] + 1:
            ranges[-1] = (ranges[-1][0], index)
        else:
            ranges.append((index, index))
    return ranges


def estimate_write_seconds(transport: str, byte_count: int, units: int) -> float:
    """预览与预演共用的传输估时，不含设备检查和回读。"""
    if transport == "fastboot":
        rate, overhead = FASTBOOT_MBPS, FASTBOOT_SLICE_OVERHEAD_SEC
    elif transport == "wifi":
        rate, overhead = WIFI_MBPS, WIFI_CHUNK_OVERHEAD_SEC
    else:
        raise ValueError(f"不支持的传输通道: {transport}")
    return round(byte_count / (rate * 1024 * 1024) + units * overhead, 2)


def compute_diff_preview(
    image_path: str | Path,
    base_path: str | Path,
    chunk_kb: int = 256,
) -> DiffPreviewResult:
    """对比 ``image_path`` 与 ``base_path``，估算两种传输的耗时。"""

    try:
        chunk = int(chunk_kb) * 1024
    except (TypeError, ValueError):
        raise ValueError(f"chunk_kb 非法: {chunk_kb!r}") from None
    if chunk <= 0:
        raise ValueError(f"chunk_kb 必须为正: {chunk_kb!r}")

    image = Path(image_path)
    base = Path(base_path)
    if not image.is_file():
        raise FileNotFoundError(f"镜像不存在: {image}")
    if not base.is_file():
        raise FileNotFoundError(f"基准镜像不存在: {base}")

    image_size = image.stat().st_size
    base_size = base.stat().st_size
    if image_size != base_size:
        raise ValueError(
            f"镜像尺寸不一致: {image_size:,} B vs 基准 {base_size:,} B（差分写入要求同尺寸）"
        )

    total_chunks = (image_size + chunk - 1) // chunk
    changed = _changed_chunk_indices(image, base, chunk)
    changed_bytes = sum(min(chunk, image_size - index * chunk) for index in changed)

    ranges = _chunk_ranges(changed)
    sparse_slices = 0
    for start_chunk, end_chunk in ranges:
        start = start_chunk * chunk
        end = min(image_size, (end_chunk + 1) * chunk)
        length = end - start
        sparse_slices += max(1, (length + SPARSE_SLICE_BYTES - 1) // SPARSE_SLICE_BYTES)

    est_fastboot = estimate_write_seconds("fastboot", changed_bytes, sparse_slices)
    est_wifi = estimate_write_seconds("wifi", changed_bytes, len(changed))

    return DiffPreviewResult(
        image_path=str(image),
        base_path=str(base),
        chunk_kb=int(chunk_kb),
        total_chunks=total_chunks,
        changed_chunks=len(changed),
        changed_bytes=changed_bytes,
        sparse_slices=sparse_slices,
        est_fastboot_sec=est_fastboot,
        est_wifi_sec=est_wifi,
    )
