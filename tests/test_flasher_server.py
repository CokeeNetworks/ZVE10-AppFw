from __future__ import annotations

import http.client
import json
import struct
import sys
import threading
import time
from types import SimpleNamespace
from pathlib import Path
from typing import Any

import pytest

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.flasher.models import DeviceProbeResult, SuperblockInfo, WbiStatus
from tools.flasher.safety import EXPECTED_A15_SIZE, SafetyViolationError
from tools.flasher.server import FlasherService, create_server


def _make_fake_ext2_file(path: Path, size: int = 4096) -> Path:
    buf = bytearray(size)
    # Minimal ext2 superblock at offset 1024
    struct.pack_into("<I", buf, 1024 + 0, 16384)   # inodes
    struct.pack_into("<I", buf, 1024 + 4, 307200)  # blocks (300 MiB @ 1KB)
    struct.pack_into("<I", buf, 1024 + 12, 12345)  # free_blocks
    struct.pack_into("<I", buf, 1024 + 16, 4000)   # free_inodes
    struct.pack_into("<I", buf, 1024 + 24, 0)      # log_block_size -> 1024
    struct.pack_into("<H", buf, 1024 + 56, 0xEF53) # magic
    struct.pack_into("<H", buf, 1024 + 58, 1)      # state clean
    path.write_bytes(bytes(buf))
    return path


class _FakeFastboot:
    def __init__(self, repo_root: Path | None = None) -> None:
        self.calls: list[tuple[str, dict[str, Any]]] = []

    def probe(self, timeout: float = 15.0) -> DeviceProbeResult:
        return DeviceProbeResult(
            transport="fastboot",
            connected=True,
            identity="stage2-flash-mock",
            address="18D1:4EE0",
            partitions={"nflasha15": {"start": 0x16C000 * 512, "size": EXPECTED_A15_SIZE}},
            superblock=SuperblockInfo(True, 0xEF53, 16384, 307200, 12000, 4000, 1024, 1, "ASTRA 300MB"),
            wbi=WbiStatus(True, "WBI1", "57424931", 512, True),
            fail_v2=None,
            notes=["mock fastboot ok"],
            error=None,
        )

    def flash_image(self, image_path: Path, **kwargs: Any) -> dict[str, Any]:
        reporter = kwargs.get("reporter")
        if reporter is not None:
            reporter.update(
                phase="writing",
                message="mock fastboot flashing",
                done_units=1,
                total_units=2,
                bytes_done=262144,
                bytes_total=524288,
                speed_mbps=7.5,
                eta_sec=1.0,
                block_states=[4, 2, 1],
            )
            reporter.log("[mock] flash slice ok")
        return {"ok": True, "transport": "fastboot", "dry_run": bool(kwargs.get("dry_run")), "image": str(image_path)}

    def restore_wbi(self, factory_a5: Path, **kwargs: Any) -> dict[str, Any]:
        return {"ok": True, "restored_wbi_from": str(factory_a5)}


class _FakeWifi:
    def __init__(self, ip: str, port: int = 7777, timeout: float = 20.0, repo_root: Path | None = None) -> None:
        self.ip = ip
        self.port = port

    def probe(self) -> DeviceProbeResult:
        return DeviceProbeResult(
            transport="wifi",
            connected=True,
            identity=f"zve10_agent@{self.ip}:{self.port}",
            address=f"{self.ip}:{self.port}",
            partitions={"nflasha15": {"size": EXPECTED_A15_SIZE}},
            superblock=SuperblockInfo(True, 0xEF53, 16384, 307200, 11111, 4000, 1024, 1, "ASTRA 300MB"),
            wbi=WbiStatus(True, "WBI1", "57424931", 512, None),
            fail_v2="0",
            notes=["mock wifi ok"],
            error=None,
        )

    def flash_image(self, image_path: Path, **kwargs: Any) -> dict[str, Any]:
        reporter = kwargs.get("reporter")
        if reporter is not None:
            reporter.update(phase="verify", message="mock wifi verified", done_units=2, total_units=2, block_states=[4, 4])
            reporter.log("[mock] wifi flash complete")
        return {"ok": True, "transport": "wifi", "ip": self.ip, "image": str(image_path)}


@pytest.fixture()
def flasher_http_server(tmp_path: Path):
    (tmp_path / "firmware" / "backup").mkdir(parents=True)
    (tmp_path / "build_out").mkdir(parents=True)
    _make_fake_ext2_file(tmp_path / "build_out" / "sample_small.bin", size=4096)
    (tmp_path / "firmware" / "backup" / "nflasha5.bin").write_bytes(b"WBI1" + b"\x00" * 508)

    service = FlasherService(
        repo_root=tmp_path,
        offline=False,  # 仅使用此处注入的模拟设备。
        fastboot_factory=lambda **kw: _FakeFastboot(**kw),
        wifi_factory=lambda **kw: _FakeWifi(**kw),
        wifi_scanner=lambda **kw: [{"ip": "192.168.122.1", "port": 7777, "latency_ms": 2.4, "source": "mock"}],
        serial_lister=lambda: [{"port": "COM7", "description": "Raspberry Pi Pico", "hwid": "USB VID:PID=2E8A", "is_pico_candidate": True}],
        fastboot_usb_prober=lambda: {"present": True, "vid": "18d1", "pid": "4ee0", "backend_ok": True, "error": None},
        usb_msc_prober=lambda: {"msc_present": False, "service_present": False, "error": None},
    )
    server = create_server("127.0.0.1", 0, service=service)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
    thread.start()
    try:
        yield port, tmp_path, service
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2.0)


def _req(port: int, method: str, path: str, body: dict | None = None, headers: dict | None = None) -> tuple[int, dict]:
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    hdrs = {"Content-Type": "application/json"}
    if headers:
        hdrs.update(headers)
    payload = json.dumps(body).encode("utf-8") if body is not None else None
    conn.request(method, path, body=payload, headers=hdrs)
    resp = conn.getresponse()
    raw = resp.read().decode("utf-8")
    conn.close()
    return resp.status, json.loads(raw)


def test_health_system_status_and_static_ui(flasher_http_server):
    port, _, _ = flasher_http_server
    st, data = _req(port, "GET", "/api/health")
    assert st == 200 and data["ok"] is True

    st, sys_data = _req(port, "GET", "/api/system/status")
    assert st == 200
    assert sys_data["usb_fastboot"]["present"] is True
    assert sys_data["serial_ports"][0]["port"] == "COM7"
    assert sys_data["backup_status"]["nflasha5"]["exists"] is True
    assert not sys_data["backup_status"]["nflasha5"]["valid"]  # 512 B 的头不等于完整备份
    assert data["offline"] is False

    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    conn.request("GET", "/")
    resp = conn.getresponse()
    html = resp.read().decode("utf-8")
    conn.close()
    assert resp.status == 200
    assert "ASTRA" in html and "nflasha15" in html


def test_default_offline_rejects_all_hardware_even_when_acknowledged(tmp_path: Path):
    def unexpected(*args, **kwargs):
        pytest.fail("离线服务不应调用任何设备接口")

    svc = FlasherService(
        repo_root=tmp_path, fastboot_factory=unexpected, wifi_factory=unexpected,
        usb_factory=unexpected, fastboot_usb_prober=unexpected, serial_lister=unexpected,
        wifi_scanner=unexpected, usb_msc_prober=unexpected, pico_injector=unexpected,
    )
    assert svc.health()["offline"] and svc.system_status()["serial_ports"] == []
    with pytest.raises(SafetyViolationError):
        svc.scan_wifi()
    with pytest.raises(SafetyViolationError):
        svc.probe_device({"transport": "fastboot"})
    for kind, transport in (
        ("flash", "wifi"), ("flash", "fastboot"), ("backup", "usb_jiritsu"),
        ("restore_factory", "fastboot"), ("restore_wbi", "fastboot"), ("pico_inject", "fastboot"),
        ("extract_logs", "wifi"), ("reset_fuse", "wifi"), ("usb_doctor", "usb_jiritsu"),
        ("deploy_wifi_agent", "usb_jiritsu"), ("reboot_camera", "wifi"),
    ):
        with pytest.raises(SafetyViolationError, match="离线模式"):
            svc.start_job({"kind": kind, "transport": transport,
                           "params": {"dry_run": kind != "flash", "offline": False},
                           "safety_ack": {"has_backup": True, "understands_risk": True, "confirm_wbi_write": True}})
    assert svc.list_jobs()["jobs"] == []


def test_launcher_defaults_and_host_guard(tmp_path: Path, monkeypatch):
    from tools.flasher import app

    modes = []

    def stub(service, port):
        modes.append(service.offline)
        return SimpleNamespace(server_port=port, serve_forever=lambda **kw: None,
                               shutdown=lambda: None, server_close=lambda: None)

    monkeypatch.setattr(app, "_start_server", stub)
    for flags in ([], ["--offline"], ["--hardware"]):
        assert app.main(["--no-browser", "--repo-root", str(tmp_path), *flags]) == 0
    assert modes == [True, True, False]
    with pytest.raises(ValueError, match="127.0.0.1"):
        create_server("0.0.0.0", 0)


def test_same_origin_and_json_required(flasher_http_server):
    port, _, _ = flasher_http_server
    assert _req(port, "GET", "/api/health", headers={"Host": "other.example"})[0] == 403
    assert _req(port, "GET", "/api/health", headers={"Origin": "http://127.0.0.1:1"})[0] == 403
    assert _req(port, "GET", "/api/health", headers={"Origin": f"http://127.0.0.1:{port}"})[0] == 200
    assert _req(port, "POST", "/api/jobs/start", {}, {"Content-Type": "text/plain"})[0] == 415


@pytest.mark.parametrize("options", [
    {"dry_run": "false"}, {"mode": "diff", "diff_from": "  "},
    {"mode": "full", "diff_from": "build_out/sample_small.bin"}, {"verify": "no"},
    {"chunk_kb": 7}, {"chunk_kb": 8192}, {"chunk_kb": True}, {"chunk_kb": 0},
])
def test_reject_unusable_flash_parameters(flasher_http_server, options):
    port, _, service = flasher_http_server
    params = {"image_path": "build_out/sample_small.bin", "dry_run": True, **options}
    status, data = _req(port, "POST", "/api/jobs/start", {"kind": "flash", "params": params})
    assert status == 400 and data["error"]
    assert not service.list_jobs()["jobs"]


def test_failed_audit_never_constructs_transport_and_sse_recovers_final_state(flasher_http_server):
    port, _, service = flasher_http_server
    clients = []
    service._fastboot_factory = lambda **kw: clients.append(kw)
    status, data = _req(port, "POST", "/api/jobs/start", {
        "kind": "flash", "params": {"image_path": "build_out/sample_small.bin"},
        "safety_ack": {"has_backup": True, "understands_risk": True},
    })
    assert status == 202
    final = service.job_manager.wait_job(data["job"]["job_id"], timeout=5)
    assert final.state == "failed" and "体检失败" in final.error and not clients
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    try:
        conn.request("GET", "/api/events")
        with conn.getresponse() as stream:
            snapshot = json.loads(stream.readline().decode().removeprefix("data: "))
            assert snapshot["active_job"] is None
            assert snapshot["latest_job"]["job_id"] == final.job_id
            assert snapshot["latest_job"]["error"] == final.error
    finally:
        conn.close()


def test_probe_and_jobs_are_mutually_exclusive(flasher_http_server):
    port, _, service = flasher_http_server
    done = threading.Event()
    job = service.job_manager.start_job("backup", "fastboot", lambda *_: done.wait(timeout=5))
    try:
        assert _req(port, "POST", "/api/device/probe", {"transport": "fastboot"})[0] == 409
        assert _req(port, "POST", "/api/jobs/start", {"kind": "backup"})[0] == 409
        st, status = _req(port, "GET", "/api/system/status")
        assert st == 200 and status["hardware_deferred"] and not status["usb_fastboot"]
    finally:
        done.set()
        service.job_manager.wait_job(job.job_id, timeout=5)


def test_preview_already_identified_at_queue_time(flasher_http_server, monkeypatch):
    _, root, service = flasher_http_server
    image = root / "build_out/sample_small.bin"
    monkeypatch.setattr("tools.flasher.server.require_image", lambda *args: SimpleNamespace(
        resolved_bin_path=image, sha256="a" * 64,
    ))
    start = service.start_job({"kind": "flash", "params": {"image_path": str(image), "dry_run": True}})
    job = start["job"]
    assert job["dry_run"] and not job["cancel_requested"]
    result = service.job_manager.wait_job(job["job_id"], timeout=5)
    assert result.state == "succeeded" and result.dry_run and result.result["dry_run"]


@pytest.mark.parametrize("complete", [True, False])
def test_backup_snapshot_and_incomplete_failure(flasher_http_server, complete):
    _, root, service = flasher_http_server
    existing = root / "firmware/backup/nflasha15.bin"
    existing.write_bytes(b"keep this backup")
    closed = []

    def backup(destination, **options):
        assert destination != existing.parent and options["partitions"] == ["nflasha15"]
        new = _make_fake_ext2_file(destination / "nflasha15.bin")
        if complete:
            with new.open("r+b") as f:
                f.truncate(EXPECTED_A15_SIZE)
        return {"output_dir": str(destination)}

    service._usb_factory = lambda **kw: SimpleNamespace(backup_partitions=backup, close=lambda: closed.append(True))
    started = service.start_job({"kind": "backup", "transport": "usb_jiritsu", "params": {"include_wbi": False}})
    final = service.job_manager.wait_job(started["job"]["job_id"], timeout=5)
    assert existing.read_bytes() == b"keep this backup" and closed == [True]
    if complete:
        assert final.state == "succeeded", final.error
        assert Path(final.result["output_dir"]).name.startswith("snapshot-")
    else:
        assert final.state == "failed" and "备份不完整" in final.error


def test_csrf_rejects_non_loopback_origin(flasher_http_server):
    port, _, _ = flasher_http_server
    st, data = _req(
        port,
        "POST",
        "/api/device/probe",
        body={"transport": "fastboot"},
        headers={"Origin": "https://evil.example.com"},
    )
    assert st == 403
    assert data["code"] == "CSRF_FORBIDDEN"


def test_probe_wifi_scan_and_safety_interlock_enforcement(flasher_http_server):
    port, tmp_path, _ = flasher_http_server

    st, wifi_list = _req(port, "GET", "/api/wifi/scan")
    assert st == 200
    assert wifi_list["devices"][0]["ip"] == "192.168.122.1"

    st, probe_fb = _req(port, "POST", "/api/device/probe", body={"transport": "fastboot"})
    assert st == 200 and probe_fb["probe"]["connected"] is True
    assert probe_fb["probe"]["superblock"]["valid_ext2"] is True
    assert probe_fb["probe"]["wbi"]["present"] is True

    st, probe_wifi = _req(port, "POST", "/api/device/probe", body={"transport": "wifi", "ip": "192.168.122.1"})
    assert st == 200 and probe_wifi["probe"]["fail_v2"] == "0"

    sample_bin = str(tmp_path / "build_out" / "sample_small.bin")
    # Real flash without safety_ack MUST be rejected
    st, err = _req(
        port,
        "POST",
        "/api/jobs/start",
        body={"kind": "flash", "transport": "fastboot", "params": {"image_path": sample_bin, "dry_run": False}},
    )
    assert st == 400 and err["code"] == "SAFETY_VIOLATION"

    # WBI restore without confirm_wbi_write MUST be rejected
    st, err = _req(
        port,
        "POST",
        "/api/jobs/start",
        body={
            "kind": "restore_wbi",
            "transport": "fastboot",
            "params": {},
            "safety_ack": {"has_backup": True, "understands_risk": True, "confirm_wbi_write": False},
        },
    )
    assert st == 400 and err["code"] == "SAFETY_VIOLATION"


def test_flash_job_lifecycle_and_sse_stream(flasher_http_server, monkeypatch):
    port, tmp_path, _ = flasher_http_server
    sample_bin = str(tmp_path / "build_out" / "sample_small.bin")
    # 此用例只测 SSE 时序；4 KiB 的模拟文件不能通过真实镜像体检。
    monkeypatch.setattr("tools.flasher.server.require_image", lambda *args: SimpleNamespace(
        resolved_bin_path=sample_bin, sha256="a" * 64,
    ))

    # Open SSE stream before starting job
    sse_events: list[dict] = []
    sse_ready = threading.Event()

    def _listen_sse() -> None:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        conn.request("GET", "/api/events")
        resp = conn.getresponse()
        sse_ready.set()
        while len(sse_events) < 3:
            line = resp.readline().decode("utf-8", errors="replace").strip()
            if line.startswith("data: "):
                sse_events.append(json.loads(line[6:]))
                if sse_events[-1].get("type") == "job_update" and sse_events[-1]["job"]["state"] == "succeeded":
                    break
        conn.close()

    t = threading.Thread(target=_listen_sse, daemon=True)
    t.start()
    assert sse_ready.wait(timeout=3.0)

    st, started = _req(
        port,
        "POST",
        "/api/jobs/start",
        body={
            "kind": "flash",
            "transport": "wifi",
            "params": {"image_path": sample_bin, "ip": "192.168.122.1", "dry_run": False},
            "safety_ack": {"has_backup": True, "understands_risk": True},
        },
    )
    assert st == 202
    job_id = started["job"]["job_id"]

    # Wait for job completion
    final_job = None
    for _ in range(50):
        st, got = _req(port, "GET", f"/api/jobs/{job_id}")
        assert st == 200
        if got["job"]["state"] in ("succeeded", "failed"):
            final_job = got["job"]
            break
        time.sleep(0.05)

    assert final_job is not None
    assert final_job["state"] == "succeeded"
    assert final_job["result"]["transport"] == "wifi"

    t.join(timeout=3.0)
    assert any(ev.get("type") == "snapshot" for ev in sse_events)
    assert any(ev.get("type") == "job_update" for ev in sse_events)
