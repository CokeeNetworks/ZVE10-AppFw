"""铁律安全护栏（SPEC §1）。

所有刷写路径（Fastboot / Wi-Fi / USB Jiritsu）都必须在真正触碰硬件之前调用本
模块；任何一条规则被违反都抛 :class:`SafetyViolationError`，由上层转成
HTTP 400 / 任务失败。

红线（不可配置、不可绕过）：

1. 常规刷写**只允许**写 ``nflasha15``（``/usr``，精确 314 572 800 B，起始
   LBA ``0x16C000``）。
2. ``nflasha5``（WBI1 引导头，绝对扇区 ``0x2C000``）、``nflasha3``（内核）、
   ``nflasha7``（rootfs）在常规路径**绝对禁止**写入；只有
   :meth:`tools.flasher.transports.fastboot_transport.FastbootTransport.restore_wbi`
   （双重确认）可以写 WBI1 的 512 字节头。
3. Wi-Fi 原始 ``WR`` 写入目标强制白名单 ``/dev/nflasha15``。
4. ``/setting/BACKUP.BIN`` 严禁触碰。
"""

from __future__ import annotations

import re

# ---------------------------------------------------------------------------
# 冻结常量（SPEC §1 / §2，禁止修改数值）
# ---------------------------------------------------------------------------

#: nflasha15 (/usr) 的精确字节数。
EXPECTED_A15_SIZE = 314_572_800
#: ext2 / sparse 逻辑块大小。
SPARSE_BLK = 4096
#: nflasha15 分区在 eMMC 上的起始 LBA（512 B 扇区）。
PARTITION_A15_START_LBA = 0x16C000
#: WBI1 引导头所在的绝对扇区。
FORBIDDEN_SECTOR_WBI = 0x2C000
#: 常规刷写路径绝对禁止写入的分区（WBI1 / 内核 / rootfs）。
FORBIDDEN_PARTITIONS = frozenset({"nflasha5", "nflasha3", "nflasha7"})
#: Wi-Fi 原始 WR 唯一允许的目标设备。
ALLOWED_WIFI_FLASH_DEVICES = frozenset({"/dev/nflasha15"})

#: 原厂 libObj.so 的 SHA-256（审计用，不作为刷写门槛）。
STOCK_LIBOBJ_SHA256 = "bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea"

#: 已知原厂 nflasha15 镜像 SHA-256（FW 2.03 / 2.00-2.01 备份）。
FACTORY_A15_SHA256_SET = frozenset(
    {
        "d9ad99548522727adf140437cc66bbac8e0111bb43eeab4440b8f9370fce4821",
        "cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60",
    }
)

#: 常规刷写目标分区名。
FLASH_PARTITION = "nflasha15"
#: WBI1 所在分区名。
WBI_PARTITION = "nflasha5"
#: eMMC 扇区大小。
SECTOR_SIZE = 512
#: WBI1 头长度。
WBI_HEADER_SIZE = 512
#: 严禁触碰的远端路径（归一化后比较）。
FORBIDDEN_PATHS = frozenset({"/setting/BACKUP.BIN"})
#: 默认分块大小（256 KiB）。
DEFAULT_CHUNK_SIZE = 256 * 1024

_PARTITION_RE = re.compile(r"^(?:/dev/)?([A-Za-z0-9_]+)$")
_SLASHES_RE = re.compile(r"/+")

_FORBIDDEN_REASONS = {
    "nflasha5": "WBI1 引导头（绝对扇区 0x2C000），写坏会导致相机无法开机",
    "nflasha3": "内核分区（/system）",
    "nflasha7": "rootfs 分区（/）",
}


class SafetyViolationError(RuntimeError):
    """违反刷写安全红线。上层应将其映射为 HTTP 400。"""


# ---------------------------------------------------------------------------
# 内部工具
# ---------------------------------------------------------------------------


def _normalize_partition(partition: str) -> str:
    """``/dev/nflasha15`` / ``nflasha15`` -> ``nflasha15``；非法名字直接拒绝。"""

    if not isinstance(partition, str) or not partition.strip():
        raise SafetyViolationError(f"非法分区名: {partition!r}")
    raw = partition.strip()
    match = _PARTITION_RE.match(raw)
    if match is None:
        raise SafetyViolationError(f"非法分区名: {partition!r}（只接受 [A-Za-z0-9_]）")
    return match.group(1)


def _normalize_remote_path(path: str) -> str:
    if not isinstance(path, str) or not path.strip():
        raise SafetyViolationError(f"非法远端路径: {path!r}")
    target = path.strip().replace("\\", "/")
    return _SLASHES_RE.sub("/", target)


# ---------------------------------------------------------------------------
# 公开护栏
# ---------------------------------------------------------------------------


def assert_partition_writable(
    partition: str,
    start_lba: int | None = None,
    allow_wbi: bool = False,
) -> None:
    """常规刷写分区白名单 + WBI1 扇区拦截。

    :param partition: 分区名，例如 ``"nflasha15"``（也接受 ``/dev/nflasha15``）。
    :param start_lba: 目标分区起始 LBA（可选，用于额外校验）。
    :param allow_wbi: **只有** :meth:`restore_wbi` 可以传 ``True``。
    :raises SafetyViolationError: 目标不在白名单、或命中 WBI1 / 受保护分区。
    """

    name = _normalize_partition(partition)

    if name in FORBIDDEN_PARTITIONS:
        if not (allow_wbi and name == WBI_PARTITION):
            reason = _FORBIDDEN_REASONS.get(name, "受保护分区")
            raise SafetyViolationError(
                f"分区 {name} 受硬锁保护（{reason}），常规刷写路径绝对禁止写入；"
                f"WBI1 只能由 FastbootTransport.restore_wbi()（双重确认）恢复"
            )
    elif name != FLASH_PARTITION:
        raise SafetyViolationError(
            f"分区 {name} 不在常规刷写白名单内；只允许写入 {FLASH_PARTITION}（/usr）"
        )

    if start_lba is None:
        return

    try:
        lba = int(start_lba)
    except (TypeError, ValueError):
        raise SafetyViolationError(f"start_lba 非法: {start_lba!r}") from None
    if lba < 0:
        raise SafetyViolationError(f"start_lba 不能为负数: {lba}")

    if not allow_wbi:
        if lba == FORBIDDEN_SECTOR_WBI:
            raise SafetyViolationError(
                "目标起始扇区 0x2C000 是 WBI1 引导头，常规刷写路径禁止写入"
            )
        if name == FLASH_PARTITION and lba != PARTITION_A15_START_LBA:
            raise SafetyViolationError(
                f"{FLASH_PARTITION} 起始 LBA 异常: 0x{lba:x}（期望 0x{PARTITION_A15_START_LBA:x}）"
            )
    elif name != WBI_PARTITION:
        raise SafetyViolationError(
            f"allow_wbi 只允许用于 {WBI_PARTITION}（WBI1 恢复），收到 {name}"
        )


def assert_wifi_target_device(device_path: str) -> None:
    """Wi-Fi 原始 ``WR`` 目标白名单：只允许 ``/dev/nflasha15``。"""

    if not isinstance(device_path, str):
        raise SafetyViolationError(
            f"Wi-Fi 写入目标必须是字符串路径，收到 {type(device_path).__name__}"
        )
    target = device_path.strip()
    if target not in ALLOWED_WIFI_FLASH_DEVICES:
        raise SafetyViolationError(
            f"Wi-Fi 写入目标 {target or device_path!r} 不在白名单 "
            f"{sorted(ALLOWED_WIFI_FLASH_DEVICES)} 内；Wi-Fi 通道只允许写 "
            "/dev/nflasha15（/usr）。WBI1 必须走 Fastboot 双重确认恢复"
        )


def assert_path_not_forbidden(path: str) -> None:
    """拦截 ``/setting/BACKUP.BIN``（含大小写 / 多余斜杠变体）。"""

    normalized = _normalize_remote_path(path)
    upper = normalized.upper()
    if upper in {p.upper() for p in FORBIDDEN_PATHS} or "/SETTING/BACKUP.BIN" in upper:
        raise SafetyViolationError(
            f"路径 {path!r} 命中严禁触碰名单（/setting/BACKUP.BIN 是相机出厂备份，禁止读写）"
        )


def assert_valid_image_size(
    size_bytes: int,
    chunk_size: int = DEFAULT_CHUNK_SIZE,
) -> None:
    """镜像尺寸必须精确等于 nflasha15 容量，且能被分块大小整除。"""

    if isinstance(size_bytes, bool) or not isinstance(size_bytes, int):
        raise SafetyViolationError(
            f"镜像尺寸必须是整数，收到 {type(size_bytes).__name__}"
        )
    if size_bytes <= 0:
        raise SafetyViolationError(f"镜像尺寸必须为正数，收到 {size_bytes}")
    if size_bytes != EXPECTED_A15_SIZE:
        raise SafetyViolationError(
            f"镜像尺寸 {size_bytes:,} B != nflasha15 期望 {EXPECTED_A15_SIZE:,} B，拒绝写入"
        )
    if size_bytes % SPARSE_BLK != 0:  # pragma: no cover - 由精确尺寸蕴含
        raise SafetyViolationError(f"镜像尺寸 {size_bytes:,} B 未按 4 KiB 对齐")

    if isinstance(chunk_size, bool) or not isinstance(chunk_size, int) or chunk_size <= 0:
        raise SafetyViolationError(f"chunk_size 非法: {chunk_size!r}")
    if size_bytes % chunk_size != 0:
        raise SafetyViolationError(
            f"镜像尺寸 {size_bytes:,} B 无法按 {chunk_size:,} B 整除（分块不完整）"
        )


def validate_safety_ack(
    ack: dict | None,
    require_wbi_ack: bool = False,
) -> None:
    """校验前端提交的「我已经知道风险」确认。

    必须包含 ``has_backup`` 与 ``understands_risk`` 且均为 ``True``；
    WBI1 恢复额外要求 ``confirm_wbi_write`` 为 ``True``（双重确认）。
    """

    if not isinstance(ack, dict):
        raise SafetyViolationError(
            "缺少安全确认 dict（safety_ack = {has_backup: true, understands_risk: true}），"
            "拒绝执行硬件操作"
        )
    missing = [
        key for key in ("has_backup", "understands_risk") if ack.get(key) is not True
    ]
    if missing:
        raise SafetyViolationError(
            "安全确认不完整，必须显式为 True: " + ", ".join(missing)
        )
    if require_wbi_ack and ack.get("confirm_wbi_write") is not True:
        raise SafetyViolationError(
            "WBI1 写入需要额外确认 confirm_wbi_write=True（双重确认），拒绝执行"
        )


def guardrail_summary() -> dict:
    """返回给前端展示的红线摘要（只读，方便 /api/system/status 直接引用）。"""

    return {
        "flash_partition": FLASH_PARTITION,
        "expected_size": EXPECTED_A15_SIZE,
        "partition_start_lba": PARTITION_A15_START_LBA,
        "forbidden_partitions": sorted(FORBIDDEN_PARTITIONS),
        "wbi_sector": FORBIDDEN_SECTOR_WBI,
        "wifi_allowed_devices": sorted(ALLOWED_WIFI_FLASH_DEVICES),
        "forbidden_paths": sorted(FORBIDDEN_PATHS),
        "stock_libobj_sha256": STOCK_LIBOBJ_SHA256,
        "factory_sha256_count": len(FACTORY_A15_SHA256_SET),
    }
