# ZV-E10 Astra Flasher — Architecture & Contract Specification

> **Purpose**: Provide a safe, cross-platform local desktop/web flashing utility for `ZVE10-AppFw` (`ZVE10-Astra-Public`) so users can inspect and flash **their own self-compiled `nflasha15` images** (300 MiB ext2 `.bin` or release `.zip`) over **Wired USB** (Fastboot `18D1:4EE0` with optional Pico UART injector, plus booted USB Jiritsu `054C:0D95`/`054C:0336`) or **Wi-Fi** (`zve10_agent.so` TCP 7777).

## 1. Non-Negotiable Safety Guardrails

1. **Zero Proprietary Distribution**: Never bundle or distribute any Sony firmware, `.bin`, `.so` (other than the open-source `tools/cam_agent/prebuilt/zve10_agent.so` and `tools/flash/` loaders already in the repo). Users supply their own compiled images.
2. **Partition Hard Lock**:
   - Normal flashing ONLY targets `nflasha15` (`/usr`, exact size `314,572,800 B`, start LBA `0x16C000`).
   - `nflasha5` (`0x2C000` `WBI1`), `nflasha3` (kernel), and `nflasha7` (rootfs) are **hard-blocked** in all normal flash paths (`SafetyViolationError`).
   - Only the dedicated, double-confirmed `restore_wbi` action (Fastboot only) may write the 512-byte `WBI1` header to `nflasha5`.
   - Wi-Fi raw writes (`WR`) are strictly whitelisted to `/dev/nflasha15` only.
3. **Never Touch `/setting/BACKUP.BIN`**: No code path may open, modify, or delete `/setting/BACKUP.BIN`.
4. **Pre-Flight Image Audit**: Before any byte is written, verify size == `314,572,800 B`, 4 KiB aligned, valid ext2 superblock (`0xEF53`), and surface internal ELF checks (`/lib/appFwBoot.so`, `/tool/LeakTracer.so`, `/lib/libObj.so`).
5. **Readback**: Always compare skipped ranges against the target before any differential or resumed write. Post-write verification defaults to on (Fastboot: full partition SHA-256; Wi-Fi: `SYNC` then `GET` on written chunks). Ordinary flashes may disable it with a warning. Verification mismatch invalidates checkpoint data; previously written bytes remain on the device.
6. **Localhost and offline defaults**: Bind only to `127.0.0.1`. Offline mode forbids hardware enumeration, network discovery, probes and all hardware jobs. Only `--hardware` (PowerShell: `-Hardware`) enables device access at launch.
7. **Single active job per service**: Probes and job submission are mutually exclusive. During a job, system status defers device enumeration.
8. **Backups and recovery**: Preserve existing backups in place and save new captures in `snapshot-*` subdirectories. Warn when default backups cannot be confirmed, allowing users to acknowledge copies held elsewhere. Factory `/usr` recovery requires a known factory digest, full write and readback regardless of options. WBI1 recovery is separate.

---

## 2. Responsibility Split (Disjoint File Ownership)

### Track A — `@DeepSeek Harness` (`dsh`): Core Backend, Transports, Guardrails & Core Tests
Owns ONLY:
- `tools/flasher/__init__.py`
- `tools/flasher/safety.py`
- `tools/flasher/models.py`
- `tools/flasher/image_audit.py`
- `tools/flasher/job_manager.py`
- `tools/flasher/transports/__init__.py`
- `tools/flasher/transports/fastboot_transport.py`
- `tools/flasher/transports/usb_jiritsu_transport.py`
- `tools/flasher/transports/wifi_transport.py`
- `tests/test_flasher_core.py`

### Track B — `@Antigravity`: HTTP/SSE Server, Launcher, Frontend Studio UI, Server Tests & Docs
Owns ONLY:
- `tools/flasher/SPEC.md`
- `tools/flasher/server.py`
- `tools/flasher/app.py`
- `tools/flasher/web/index.html`
- `tools/flasher/web/styles.css`
- `tools/flasher/web/app.js`
- `tools/flasher/start-astra-flasher.ps1`
- `tools/flasher/start-astra-flasher.sh`
- `tests/test_flasher_server.py`
- `tests/test_flasher_web.cjs`
- `docs/astra-flasher-guide.md`

---

## 3. Frozen Python Module Contracts (Track A exports → Track B consumes)

All modules MUST work on Python 3.10+ using only stdlib + existing `pyproject.toml` deps (`pyusb`, `libusb-package`, `pyserial`, `pycryptodome`, `pyelftools`). USB/serial imports MUST degrade gracefully if unavailable in a minimal test environment.

### 3.1 `tools/flasher/safety.py`
```python
EXPECTED_A15_SIZE = 314_572_800
SPARSE_BLK = 4096
PARTITION_A15_START_LBA = 0x16C000
FORBIDDEN_SECTOR_WBI = 0x2C000
FORBIDDEN_PARTITIONS = frozenset({"nflasha5", "nflasha3", "nflasha7"})
ALLOWED_WIFI_FLASH_DEVICES = frozenset({"/dev/nflasha15"})
STOCK_LIBOBJ_SHA256 = "bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea"
FACTORY_A15_SHA256_SET = frozenset({
    "d9ad99548522727adf140437cc66bbac8e0111bb43eeab4440b8f9370fce4821",
    "cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60",
})

class SafetyViolationError(RuntimeError): ...

def assert_partition_writable(partition: str, start_lba: int | None = None, allow_wbi: bool = False) -> None: ...
def assert_wifi_target_device(device_path: str) -> None: ...
def assert_valid_image_size(size_bytes: int, chunk_size: int = 256 * 1024) -> None: ...
def validate_safety_ack(ack: dict | None, require_wbi_ack: bool = False) -> None: ...
```
- `validate_safety_ack(ack, require_wbi_ack=False)` requires `ack` to be a dict with `has_backup is True` and `understands_risk is True` (and when `require_wbi_ack=True`, also `confirm_wbi_write is True`). Otherwise raises `SafetyViolationError`.

### 3.2 `tools/flasher/models.py`
Dataclasses (every class implements `.to_dict() -> dict`):
- `SuperblockInfo(valid_ext2: bool, magic: int, inodes_count: int, blocks_count: int, free_blocks: int, free_inodes: int, block_size: int, state: int, label: str)`
- `WbiStatus(present: bool, magic_ascii: str, head_hex: str, nonzero_bytes: int, matches_factory: bool | None)`
- `ImageFileCheck(path: str, exists: bool, size: int, sha256: str | None)`
- `ImageAuditResult(path: str, resolved_bin_path: str, is_zip: bool, size_bytes: int, size_ok: bool, aligned_4k: bool, sha256: str, sha256sums_match: bool | None, superblock: SuperblockInfo | None, is_factory_image: bool, internal_files: list[ImageFileCheck], appfwboot_matches_leaktracer: bool | None, libobj_matches_stock: bool | None, warnings: list[str], errors: list[str], ready_to_flash: bool)`
- `DiffPreviewResult(image_path: str, base_path: str, chunk_kb: int, total_chunks: int, changed_chunks: int, changed_bytes: int, sparse_slices: int, est_fastboot_sec: float, est_wifi_sec: float)`
- `DeviceProbeResult(transport: str, connected: bool, identity: str, address: str, partitions: dict[str, dict], superblock: SuperblockInfo | None, wbi: WbiStatus | None, fail_v2: str | None, notes: list[str], error: str | None)`
- `JobStatus(job_id: str, kind: str, transport: str, state: str, phase: str, message: str, progress_pct: float, done_units: int, total_units: int, bytes_done: int, bytes_total: int, speed_mbps: float, eta_sec: float, started_at: float, updated_at: float, finished_at: float | None, result: dict | None, error: str | None, logs: list[str], block_states: list[int] | None)`
  - `state` values: `"queued" | "running" | "succeeded" | "failed" | "cancelled"`
  - `dry_run` and `cancel_requested` are booleans included in every snapshot, starting with `queued`. A cancellation request alone does not determine the final state.
  - `block_states` cell codes: `0=skip/unchanged, 1=pending, 2=active, 3=written, 4=verified, 5=error` (downsampled to `<= 300` cells).

### 3.3 `tools/flasher/image_audit.py`
```python
def parse_ext2_superblock(buf_4k: bytes) -> SuperblockInfo: ...
def scan_local_images(repo_root: Path) -> list[dict]: ...
def extract_zip_image_if_needed(path: str | Path, cache_dir: Path | None = None) -> tuple[Path, bool, str | None]: ...
def audit_image(path: str | Path, compute_sha256: bool = True, cache_dir: Path | None = None) -> ImageAuditResult: ...
def require_image(path: Path, cache_dir: Path, expected_sha256: str = "") -> ImageAuditResult: ...
def compute_diff_preview(image_path: str | Path, base_path: str | Path, chunk_kb: int = 256) -> DiffPreviewResult: ...
```
- `scan_local_images(repo_root)` searches `repo_root/build_out`, `repo_root/release_builds`, `repo_root.parent/release_builds`, `repo_root/firmware/backup` (depth <= 2) for `.bin` and `.zip` files and returns dicts `{path, name, size_bytes, mtime, category, is_zip}` sorted by `mtime` descending.
- `audit_image()` supports raw `.bin` and `.zip` (extracts `nflasha15*.bin` to cache dir, checks `SHA256SUMS.txt` if present). Uses `tools/flash/ext2_read.py` (`Ext2Reader`) to inspect `/lib/appFwBoot.so`, `/tool/LeakTracer.so`, `/lib/libObj.so`, `/lib/appFw.so`, `/bin/im.elf`.
- ZIPs must have one matching image. Cache directories are keyed by archive SHA-256; manifests are matched using the original member name. `ready_to_flash` requires a computed digest and no errors. `require_image` repeats the audit and compares the digest if supplied.

### 3.4 `tools/flasher/job_manager.py`
```python
class JobConflictError(RuntimeError): ...

class ProgressReporter:
    def update(
        self,
        *,
        phase: str | None = None,
        message: str | None = None,
        progress_pct: float | None = None,
        done_units: int | None = None,
        total_units: int | None = None,
        bytes_done: int | None = None,
        bytes_total: int | None = None,
        speed_mbps: float | None = None,
        eta_sec: float | None = None,
        block_states: list[int] | None = None,
    ) -> None: ...
    def log(self, line: str) -> None: ...

class JobManager:
    def active_job(self) -> JobStatus | None: ...
    def start_job(self, kind: str, transport: str, runner: Callable[[ProgressReporter, threading.Event], dict], *, dry_run: bool = False) -> JobStatus: ...
    def get_job(self, job_id: str) -> JobStatus | None: ...
    def list_jobs(self, limit: int = 20) -> list[dict]: ...
    def cancel_job(self, job_id: str) -> bool: ...
    def subscribe(self) -> queue.Queue: ...
    def unsubscribe(self, q: queue.Queue) -> None: ...
```
- Emits event dicts to subscribers: `{"type": "job_update", "job": status.to_dict()}` and `{"type": "job_log", "job_id": ..., "line": ...}`.

### 3.5 `tools/flasher/transports/fastboot_transport.py`
```python
def list_serial_ports() -> list[dict]: ...
def probe_fastboot_usb_present() -> dict: ...
def run_pico_inject(
    port: str,
    duration: int = 15,
    record_gap: float = 0.002,
    no_reset: bool = False,
    stage1_path: Path | None = None,
    reporter: ProgressReporter | None = None,
    cancel_event: threading.Event | None = None,
) -> dict: ...

class FastbootTransport:
    def __init__(self, repo_root: Path | None = None, client_factory: Callable | None = None): ...
    def probe(self, timeout: float = 15.0) -> DeviceProbeResult: ...
    def flash_image(
        self,
        image_path: Path,
        *,
        diff_from: Path | None = None,
        chunk_kb: int = 256,
        verify: bool = True,
        dry_run: bool = False,
        reset_progress: bool = False,
        expected_sha256: str = "",
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
    def backup_partitions(
        self,
        output_dir: Path,
        *,
        include_wbi: bool = True,
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
    def restore_factory(
        self,
        factory_image: Path,
        *,
        write_wbi: bool = False,
        factory_a5: Path | None = None,
        verify: bool = True,
        fresh: bool = True,
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
    def restore_wbi(
        self,
        factory_a5: Path,
        *,
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
    def extract_fat_logs(
        self,
        output_dir: Path,
        *,
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
```

### 3.6 `tools/flasher/transports/usb_jiritsu_transport.py`
```python
def probe_usb_msc_present() -> dict: ...

class UsbJiritsuTransport:
    def __init__(self, repo_root: Path | None = None): ...
    def doctor(self) -> dict: ...
    def probe(self) -> DeviceProbeResult: ...
    def reset_astra_fuse(self, reporter: ProgressReporter | None = None) -> dict: ...
    def deploy_wifi_agent(
        self,
        agent_so_path: Path | None = None,
        *,
        enable_preload: bool = False,
        reporter: ProgressReporter | None = None,
    ) -> dict: ...
    def backup_partitions(
        self,
        output_dir: Path,
        *,
        partitions: list[str] | None = None,
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
```

### 3.7 `tools/flasher/transports/wifi_transport.py`
```python
class WifiAgentClient:
    def __init__(self, ip: str, port: int = 7777, timeout: float = 20.0): ...
    def __enter__(self) -> "WifiAgentClient": ...
    def __exit__(self, *exc) -> None: ...
    def close(self) -> None: ...
    def ping(self) -> bool: ...
    def run(self, cmd: str) -> str: ...
    def size(self, remote_path: str) -> int: ...
    def get_chunk(self, remote_path: str, offset: int, length: int) -> bytes: ...
    def put_bytes(self, remote_path: str, data: bytes) -> None: ...
    def wr_chunk(self, remote_path: str, offset: int, data: bytes) -> None: ...
    def sync(self) -> None: ...

def scan_wifi_agents(
    subnets: list[str] | None = None,
    port: int = 7777,
    timeout: float = 0.35,
    max_hosts: int = 254,
) -> list[dict]: ...

class WifiFlashTransport:
    def __init__(self, ip: str, port: int = 7777, timeout: float = 20.0, repo_root: Path | None = None): ...
    def probe(self) -> DeviceProbeResult: ...
    def reset_astra_fuse(self, reporter: ProgressReporter | None = None) -> dict: ...
    def flash_image(
        self,
        image_path: Path,
        *,
        diff_from: Path | None = None,
        chunk_kb: int = 256,
        verify: bool = True,
        dry_run: bool = False,
        reset_progress: bool = False,
        expected_sha256: str = "",
        auto_reset_fuse: bool = True,
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
    def backup_partitions(
        self,
        output_dir: Path,
        *,
        include_wbi: bool = True,
        reporter: ProgressReporter | None = None,
        cancel_event: threading.Event | None = None,
    ) -> dict: ...
    def pull_and_analyze_boot_log(
        self,
        output_dir: Path,
        *,
        reporter: ProgressReporter | None = None,
    ) -> dict: ...
    def reboot_camera(self, reporter: ProgressReporter | None = None) -> dict: ...
```

---

## 4. HTTP / SSE API Contract (`server.py` ↔ `web/app.js`)

Base URL: `http://127.0.0.1:<port>` (default `8765`). All JSON responses use `{"ok": true, ...}` or `{"ok": false, "error": "...", "code": "..."}`.

Use a local Host, matching Origin (if present), and `application/json` on POST. `POST /api/jobs/start` returns 202 on acceptance; use the job state for completion. Concurrent device operations return 409. Safety violations return 400 before submission or `failed` if detected by the worker.

- `GET /api/health` → `{ok, version, offline, repo_root, active_job_id, capabilities: {pyusb, libusb_package, pyserial, pycryptodome, pyelftools}}`
- `GET /api/system/status` → `{ok, hardware_deferred, usb_fastboot, usb_msc, serial_ports, backup_status: {nflasha15, nflasha5, backup_dir}}`
- `GET /api/images/scan` → `{ok, images: [...]}`
- `POST /api/images/audit` `{path, compute_sha256?}` → `{ok, audit: ImageAuditResult}`
- `POST /api/images/diff` `{image_path, base_path, chunk_kb?, expected_sha256?}` → `{ok, diff: DiffPreviewResult & {image_sha256, base_sha256}}`
- `GET /api/wifi/scan?subnets=...&port=7777` → `{ok, devices: [{ip, port, latency_ms, source}]}`
- `POST /api/device/probe` `{transport: "fastboot"|"usb_jiritsu"|"wifi", ip?, port?, timeout?}` → `{ok, probe: DeviceProbeResult}`
- `GET /api/jobs` → `{ok, active_job_id, jobs: [...]}`
- `GET /api/jobs/<job_id>` → `{ok, job: JobStatus}`
- `POST /api/jobs/<job_id>/cancel` → `{ok, cancelled: bool}` (request accepted; wait for the final state). The UI asks for confirmation before cancelling a real flash or recovery.
- `POST /api/jobs/start` `{kind, transport, params, safety_ack?}` → `{ok, job: JobStatus}`
  - Offline job submissions require `kind="flash"` and JSON `params.dry_run=true`. A preview leaves progress files unchanged. Use the original `image_path` and `expected_sha256` from the audit. For `mode="diff"` also send `diff_from` and the preview's `base_sha256`. `chunk_kb` defaults to 256, must be a multiple of 4 in [4, 8192] and divide the partition exactly. `verify`, `dry_run` and `reset_progress` are booleans.
  - Supported `kind`:
    - `"flash"` (`transport`: `"fastboot"` | `"wifi"`)
    - `"pico_inject"` (`transport`: `"fastboot"`)
    - `"backup"` (`transport`: `"fastboot"` | `"usb_jiritsu"` | `"wifi"`)
    - `"restore_factory"` (`transport`: `"fastboot"`)
    - `"restore_wbi"` (`transport`: `"fastboot"`)
    - `"extract_logs"` (`transport`: `"fastboot"` | `"wifi"`)
    - `"reset_fuse"` (`transport`: `"usb_jiritsu"` | `"wifi"`)
    - `"deploy_wifi_agent"` (`transport`: `"usb_jiritsu"`)
    - `"reboot_camera"` (`transport`: `"wifi"`)
    - `"usb_doctor"` (`transport`: `"usb_jiritsu"`)
- `GET /api/events` → `text/event-stream` starting with `{type: "snapshot", active_job, latest_job, ts}`, followed by `job_update`, `job_log` and `heartbeat` events. The UI reconnects without resubmitting the operation.

## 5. Local regression tests

Use a separate Python 3.10+ environment with pytest and a writable temporary directory. The tests use synthetic images, fake hardware and loopback servers. Allow several GiB of temporary space. For the DOM tests, make jsdom 26 available to Node.js 18+ in a separate test environment.

```sh
python -IB -m pytest -q -s -p no:cacheprovider tests/test_flasher_core.py tests/test_flasher_server.py
node --test tests/test_flasher_web.cjs
```
