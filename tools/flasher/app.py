#!/usr/bin/env python3
# /// script
# dependencies = ["pyusb>=1.2.1", "libusb-package>=1.0.26.2", "pyserial>=3.5", "pycryptodome>=3.20.0", "pyelftools>=0.31"]
# ///
"""ZV-E10 Astra Flasher — CLI & Desktop App-Mode Launcher.

Starts the localhost-only HTTP/SSE server and opens the Hardware Flasher UI
in a native-feel Chromium/Edge `--app` window (falling back to default browser).
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import webbrowser

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))


def _start_server(service, preferred: int):
    """直接绑定，避免检查空闲端口后被其他程序抢占。"""
    import errno
    from tools.flasher.server import create_server

    candidates = range(preferred, min(65536, preferred + 20)) if preferred else ()
    for port in (*candidates, 0):
        try:
            return create_server("127.0.0.1", port, service=service)
        except OSError as exc:
            if port == 0 or exc.errno != errno.EADDRINUSE:
                raise


def _find_chromium_app_browser() -> str | None:
    candidates: list[str] = []
    if sys.platform == "win32":
        program_files = [
            os.environ.get("PROGRAMFILES", r"C:\Program Files"),
            os.environ.get("PROGRAMFILES(X86)", r"C:\Program Files (x86)"),
            os.environ.get("LOCALAPPDATA", ""),
        ]
        rel_bins = [
            r"Microsoft\Edge\Application\msedge.exe",
            r"Google\Chrome\Application\chrome.exe",
            r"Chromium\Application\chrome.exe",
        ]
        for root in program_files:
            if not root:
                continue
            for rel in rel_bins:
                candidates.append(str(Path(root) / rel))
    elif sys.platform == "darwin":
        candidates.extend(
            [
                "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
                "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
                "/Applications/Chromium.app/Contents/MacOS/Chromium",
            ]
        )
    else:
        for name in ("google-chrome", "chromium", "chromium-browser", "microsoft-edge"):
            found = shutil.which(name)
            if found:
                candidates.append(found)

    for path in candidates:
        if path and Path(path).is_file():
            return path
    return None


def launch_ui(url: str, *, app_mode: bool = True) -> None:
    if app_mode:
        browser_bin = _find_chromium_app_browser()
        if browser_bin:
            try:
                subprocess.Popen(
                    [browser_bin, f"--app={url}", "--window-size=1380,900"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
                return
            except OSError:
                pass
    webbrowser.open(url)


def main(argv: list[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")

    parser = argparse.ArgumentParser(description="ZV-E10 Astra Flasher — 有线/Wi-Fi 镜像刷写工具", allow_abbrev=False)
    parser.add_argument("--host", default="127.0.0.1", choices=("127.0.0.1", "localhost"), help="仅本机访问")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--offline", dest="hardware", action="store_false", help="仅离线镜像体检、比较和预演（默认）")
    mode.add_argument("--hardware", action="store_true", help="启用硬件访问，实际刷写仍须确认")
    parser.set_defaults(hardware=False)
    parser.add_argument("--port", type=int, default=8765, help="监听端口（默认 8765，占用时自动顺延）")
    parser.add_argument("--repo-root", default=str(REPO_ROOT), help="ZVE10-AppFw 仓库根目录")
    parser.add_argument("--no-browser", action="store_true", help="仅启动服务，不自动打开界面")
    parser.add_argument("--browser-tab", action="store_true", help="使用默认浏览器标签页打开（而非独立应用窗口）")
    args = parser.parse_args(argv)

    if not 0 <= args.port <= 65535:
        parser.error("端口应为 0–65535（0 表示自动选择）")

    from tools.flasher.server import FlasherService

    service = FlasherService(repo_root=Path(args.repo_root), offline=not args.hardware)
    httpd = _start_server(service, args.port)
    url = f"http://127.0.0.1:{httpd.server_port}"

    print("=" * 70)
    print("  ZV-E10 ASTRA FLASHER  |  有线 Fastboot / USB / Wi-Fi 镜像刷写台")
    print("=" * 70)
    print(f"  本地地址 : {url}")
    print(f"  仓库目录 : {service.repo_root}")
    if service.offline:
        print("  离线模式 : 已禁用 USB、串口、网络探测及全部硬件操作")
    else:
        print("  安全红线 : 常规刷写仅限 nflasha15 (/usr) · WBI1 仅允许独立确认恢复")
    print("  按 Ctrl+C 停止服务")
    print("=" * 70, flush=True)

    if not args.no_browser:
        threading.Timer(0.45, launch_ui, args=(url,), kwargs={"app_mode": not args.browser_tab}).start()

    try:
        httpd.serve_forever(poll_interval=0.5)
    except KeyboardInterrupt:
        print("\n[*] 正在关闭 Astra Flasher 服务...", flush=True)
    finally:
        httpd.shutdown()
        httpd.server_close()
        active = service.job_manager.active_job()
        if active:
            print("[*] 等待当前任务结束，请保持相机供电和连接。", flush=True)
            service.job_manager.wait_job(active.job_id)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
