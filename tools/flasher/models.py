"""冻结的数据模型（SPEC §2）。

所有 dataclass 都提供 ``to_dict()``，返回值直接可被 ``json.dumps`` 序列化
（本地 HTTP / SSE 服务直接使用）。
"""

from __future__ import annotations

from dataclasses import dataclass, field, fields

# ---------------------------------------------------------------------------
# 任务状态 / 区块状态（供 JobStatus 与前端共用）
# ---------------------------------------------------------------------------

ACTIVE_JOB_STATES = frozenset({"queued", "running"})
FINAL_JOB_STATES = frozenset({"succeeded", "failed", "cancelled"})
JOB_STATES = ACTIVE_JOB_STATES | FINAL_JOB_STATES

BLOCK_STATE_SKIP = 0      # 未变更 / 跳过
BLOCK_STATE_PENDING = 1   # 待写入
BLOCK_STATE_ACTIVE = 2    # 正在写入
BLOCK_STATE_WRITTEN = 3   # 已写入（尚未校验）
BLOCK_STATE_VERIFIED = 4  # 回读校验通过
BLOCK_STATE_ERROR = 5     # 写入 / 校验失败

BLOCK_STATE_NAMES = {
    BLOCK_STATE_SKIP: "skip",
    BLOCK_STATE_PENDING: "pending",
    BLOCK_STATE_ACTIVE: "active",
    BLOCK_STATE_WRITTEN: "written",
    BLOCK_STATE_VERIFIED: "verified",
    BLOCK_STATE_ERROR: "error",
}

#: 前端进度网格最多 300 格。
MAX_BLOCK_CELLS = 300


def _jsonable(value):
    """把嵌套容器 / dataclass 递归转成 JSON 友好结构。"""

    if isinstance(value, _Serializable):
        return value.to_dict()
    if isinstance(value, (list, tuple, set, frozenset)):
        return [_jsonable(item) for item in value]
    if isinstance(value, dict):
        return {str(key): _jsonable(item) for key, item in value.items()}
    if isinstance(value, (str, int, float, bool)) or value is None:
        return value
    return str(value)


class _Serializable:
    """dataclass -> dict（按字段声明顺序，值可嵌套）。"""

    def to_dict(self) -> dict:
        return {f.name: _jsonable(getattr(self, f.name)) for f in fields(self)}


def downsample_block_states(
    states,
    max_cells: int = MAX_BLOCK_CELLS,
) -> list[int]:
    """把任意长度的区块状态压到 ``<= max_cells`` 格（取桶内最坏状态）。"""

    if max_cells <= 0:
        return []
    values = [int(state) for state in states]
    if not values:
        return []
    if len(values) <= max_cells:
        return values

    total = len(values)
    out: list[int] = []
    for index in range(max_cells):
        start = index * total // max_cells
        end = max(start + 1, (index + 1) * total // max_cells)
        pool = values[start:end]
        # 同一格包含多块时，不能因为其中一块已校验就把整格染绿。
        priority = (5, 2, 1, 3, 4)
        out.append(next((state for state in priority if state in pool), BLOCK_STATE_SKIP))
    return out


# ---------------------------------------------------------------------------
# 数据结构
# ---------------------------------------------------------------------------


@dataclass
class SuperblockInfo(_Serializable):
    """ext2 超级块摘要（镜像审计 / 设备探测共用）。"""

    valid_ext2: bool = False
    magic: int = 0
    inodes_count: int = 0
    blocks_count: int = 0
    free_blocks: int = 0
    free_inodes: int = 0
    block_size: int = 0
    state: int = 0
    label: str = ""


@dataclass
class WbiStatus(_Serializable):
    """WBI1 引导头状态。"""

    present: bool = False
    magic_ascii: str = ""
    head_hex: str = ""
    nonzero_bytes: int = 0
    matches_factory: bool | None = None


@dataclass
class ImageFileCheck(_Serializable):
    """镜像内部单个文件的检查结果。"""

    path: str
    exists: bool
    size: int = 0
    sha256: str | None = None


@dataclass
class ImageAuditResult(_Serializable):
    """镜像预检结果（SPEC §1.4）。"""

    path: str
    resolved_bin_path: str
    is_zip: bool
    size_bytes: int
    size_ok: bool
    aligned_4k: bool
    sha256: str
    sha256sums_match: bool | None = None
    superblock: SuperblockInfo | None = None
    is_factory_image: bool = False
    internal_files: list[ImageFileCheck] = field(default_factory=list)
    appfwboot_matches_leaktracer: bool | None = None
    libobj_matches_stock: bool | None = None
    warnings: list[str] = field(default_factory=list)
    errors: list[str] = field(default_factory=list)
    ready_to_flash: bool = False


@dataclass
class DiffPreviewResult(_Serializable):
    """``--diff-from`` 差分预览。"""

    image_path: str
    base_path: str
    chunk_kb: int
    total_chunks: int
    changed_chunks: int
    changed_bytes: int
    sparse_slices: int
    est_fastboot_sec: float
    est_wifi_sec: float


@dataclass
class DeviceProbeResult(_Serializable):
    """设备探测结果（三种传输共用）。"""

    transport: str
    connected: bool
    identity: str = ""
    address: str = ""
    partitions: dict = field(default_factory=dict)
    superblock: SuperblockInfo | None = None
    wbi: WbiStatus | None = None
    fail_v2: str | None = None
    notes: list[str] = field(default_factory=list)
    error: str | None = None


@dataclass
class JobStatus(_Serializable):
    """单个刷写/备份任务的状态快照。"""

    job_id: str
    kind: str
    transport: str
    state: str = "queued"
    phase: str = ""
    message: str = ""
    progress_pct: float = 0.0
    done_units: int = 0
    total_units: int = 0
    bytes_done: int = 0
    bytes_total: int = 0
    speed_mbps: float = 0.0
    eta_sec: float = 0.0
    started_at: float = 0.0
    updated_at: float = 0.0
    finished_at: float | None = None
    result: dict | None = None
    error: str | None = None
    logs: list[str] = field(default_factory=list)
    block_states: list[int] | None = None
    dry_run: bool = False
    cancel_requested: bool = False

    @property
    def is_active(self) -> bool:
        return self.state in ACTIVE_JOB_STATES

    @property
    def is_final(self) -> bool:
        return self.state in FINAL_JOB_STATES
