//! ZV-E10 Astra Flasher — 纯 Rust 零依赖原生桌面刷机程序入口。
//!
//! 双击直接打开桌面窗口（Release 模式下隐藏黑框控制台），同时支持 CLI 离线自检与验收：
//! - `--self-check`：核对内嵌开源 payload 摘要与安全护栏
//! - `--audit <path>`：离线体检 .bin / .zip 并输出 JSON 报告
//! - `--diff <image> <base> [chunk_kb]`：计算两份镜像差量与预估耗时
//! - `--dry-run <image> [--base <base>] [--transport fastboot|wifi]`：执行零写入离线预演

#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod builder;
mod driver_helper;
mod ext2;
mod image_audit;
mod job_runner;
mod log_export;
mod models;
mod payloads;
mod safety;
mod transports;
mod ui;

use crate::image_audit::{audit_image, compute_diff_preview, default_cache_dir, detect_work_root};
use crate::models::{JobSnapshot, APP_VERSION, BUILD_CHANNEL, BUILD_CHANNEL_LABEL};
use crate::payloads::verify_embedded_payloads;
use crate::transports::fastboot::{FastbootFlashParams, FastbootTransport};
use crate::transports::wifi::{WifiFlashParams, WifiFlashTransport, DEFAULT_WIFI_PORT};
use crate::transports::ProgressSink;
use std::path::PathBuf;
use std::sync::atomic::AtomicBool;
use std::sync::{Arc, Mutex};

fn run_cli(args: &[String]) -> Option<i32> {
    if args.is_empty() {
        return None;
    }
    let work_root = detect_work_root();
    let cache_dir = default_cache_dir(&work_root);

    match args[0].as_str() {
        "--version" | "-V" => {
            println!("ZV-E10 Astra Flasher v{APP_VERSION} ({BUILD_CHANNEL} {BUILD_CHANNEL_LABEL})");
            Some(0)
        }
        "--self-check" => match verify_embedded_payloads() {
            Ok(()) => {
                println!(
                    "SELF_CHECK_OK version={APP_VERSION} channel={BUILD_CHANNEL} work_root={}",
                    work_root.display()
                );
                Some(0)
            }
            Err(e) => {
                eprintln!("SELF_CHECK_FAIL: {e}");
                Some(1)
            }
        },
        "--audit" => {
            let Some(path) = args.get(1) else {
                eprintln!("用法: astra-flasher --audit <path>");
                return Some(2);
            };
            let res = audit_image(&PathBuf::from(path), &cache_dir);
            println!("{}", serde_json::to_string_pretty(&res).unwrap_or_default());
            Some(if res.ready_to_flash { 0 } else { 1 })
        }
        "--diff" => {
            let (Some(img), Some(base)) = (args.get(1), args.get(2)) else {
                eprintln!("用法: astra-flasher --diff <image> <base> [chunk_kb]");
                return Some(2);
            };
            let chunk_kb = args.get(3).and_then(|s| s.parse::<u32>().ok()).unwrap_or(256);
            match compute_diff_preview(&PathBuf::from(img), &PathBuf::from(base), chunk_kb, &cache_dir) {
                Ok(res) => {
                    println!("{}", serde_json::to_string_pretty(&res).unwrap_or_default());
                    Some(0)
                }
                Err(e) => {
                    eprintln!("DIFF_FAIL: {e}");
                    Some(1)
                }
            }
        }
        "--env-check" => {
            let sink = ProgressSink::new(
                Arc::new(Mutex::new(JobSnapshot::default())),
                Arc::new(AtomicBool::new(false)),
            );
            let report = crate::builder::run_build_env_self_check(&work_root, &sink);
            println!(
                "{}",
                serde_json::to_string_pretty(&report).unwrap_or_default()
            );
            Some(if report.can_build_firmware { 0 } else { 1 })
        }
        "--build-test" => {
            let Some(source) = args.get(1) else {
                eprintln!("用法: astra-flasher --build-test <source> [--base <base.bin>]");
                return Some(2);
            };
            let mut base_img = PathBuf::new();
            let mut i = 2;
            while i < args.len() {
                if args[i] == "--base" {
                    if let Some(v) = args.get(i + 1) {
                        base_img = PathBuf::from(v);
                        i += 2;
                        continue;
                    }
                }
                i += 1;
            }
            let mode = if base_img.as_os_str().is_empty() {
                crate::builder::BuildMode::BootSoOnly
            } else {
                crate::builder::BuildMode::IncrementalInject
            };
            let sink = ProgressSink::new(
                Arc::new(Mutex::new(JobSnapshot::default())),
                Arc::new(AtomicBool::new(false)),
            );
            let params = crate::builder::BuildParams {
                source: source.clone(),
                work_root: work_root.clone(),
                branch: "dev".into(),
                pull_before_build: false,
                mode,
                inject_backend: crate::builder::InjectBackend::BuiltinRust,
                base_image_path: base_img,
            };
            match crate::builder::build_firmware(&params, &sink) {
                Ok(out) => {
                    println!(
                        "BUILD_TEST_OK git={} so={} so_sha256={} stamp={:?} img={:?} ready={:?}",
                        out.git_sha,
                        out.so_path.display(),
                        out.so_sha256,
                        out.so_stamp.as_ref().map(|s| s.display_short()),
                        out.image_path.as_ref().map(|p| p.display().to_string()),
                        out.image_audit.as_ref().map(|a| a.ready_to_flash),
                    );
                    Some(0)
                }
                Err(e) => {
                    eprintln!("BUILD_TEST_FAIL: {e}");
                    Some(1)
                }
            }
        }
        "--pico-inject" => {
            let mut port_name = String::new();
            let mut duration: u32 = 15;
            let mut no_reset = false;
            let mut i = 1;
            while i < args.len() {
                match args[i].as_str() {
                    "--duration" | "-d" => {
                        if let Some(v) = args.get(i + 1).and_then(|s| s.parse::<u32>().ok()) {
                            duration = v;
                            i += 2;
                            continue;
                        }
                    }
                    "--no-reset" => {
                        no_reset = true;
                    }
                    s if !s.starts_with('-') && port_name.is_empty() => {
                        port_name = s.to_string();
                    }
                    _ => {}
                }
                i += 1;
            }
            if port_name.is_empty() {
                let ports = crate::transports::fastboot::list_serial_ports();
                if let Some(p) = ports
                    .iter()
                    .find(|p| p.is_pico_candidate)
                    .or_else(|| ports.first())
                {
                    port_name = p.port.clone();
                    println!("[*] 自动选用 Pico 串口: {} ({})", p.port, p.description);
                } else {
                    eprintln!("未检测到可用串口，请指定串口名（如 --pico-inject COM7 或 /dev/cu.usbmodem*）");
                    return Some(1);
                }
            }
            let sink = ProgressSink::new(
                Arc::new(Mutex::new(JobSnapshot::default())),
                Arc::new(AtomicBool::new(false)),
            );
            match crate::transports::fastboot::run_pico_inject(&port_name, duration, no_reset, &sink)
            {
                Ok(lines) => {
                    println!("PICO_INJECT_OK");
                    for l in lines {
                        println!("  {l}");
                    }
                    Some(0)
                }
                Err(e) => {
                    eprintln!("PICO_INJECT_FAIL: {e}");
                    Some(1)
                }
            }
        }
        "--backup-all" => {
            let mut transport = "fastboot".to_string();
            let mut ip = "192.168.122.1".to_string();
            let mut port = DEFAULT_WIFI_PORT;
            let mut out_dir = work_root.join("firmware").join("backup");
            let mut i = 1;
            while i < args.len() {
                match args[i].as_str() {
                    "--transport" | "-t" => {
                        if let Some(v) = args.get(i + 1) {
                            transport = v.to_ascii_lowercase();
                            i += 2;
                            continue;
                        }
                    }
                    "--ip" => {
                        if let Some(v) = args.get(i + 1) {
                            ip = v.clone();
                            i += 2;
                            continue;
                        }
                    }
                    "--port" => {
                        if let Some(v) = args.get(i + 1).and_then(|s| s.parse::<u16>().ok()) {
                            port = v;
                            i += 2;
                            continue;
                        }
                    }
                    "--output" | "-o" => {
                        if let Some(v) = args.get(i + 1) {
                            out_dir = PathBuf::from(v);
                            i += 2;
                            continue;
                        }
                    }
                    _ => {}
                }
                i += 1;
            }
            let sink = ProgressSink::new(
                Arc::new(Mutex::new(JobSnapshot::default())),
                Arc::new(AtomicBool::new(false)),
            );
            let res = match transport.as_str() {
                "fastboot" | "fb" => {
                    FastbootTransport::new(work_root).backup_all_partitions(&out_dir, &sink)
                }
                "wifi" => WifiFlashTransport::new(work_root)
                    .backup_all_partitions(&ip, port, &out_dir, &sink),
                "usb" | "usb_jiritsu" | "jiritsu" => {
                    crate::transports::usb_jiritsu::UsbJiritsuTransport::new(work_root)
                        .backup_all_partitions(&out_dir, &sink)
                }
                other => Err(format!("不支持的通道 {other}，可选: fastboot | wifi | usb")),
            };
            match res {
                Ok(lines) => {
                    println!("BACKUP_ALL_OK");
                    for l in lines {
                        println!("  {l}");
                    }
                    Some(0)
                }
                Err(e) => {
                    eprintln!("BACKUP_ALL_FAIL: {e}");
                    Some(1)
                }
            }
        }
        "--driver-status" => {
            let entries = crate::driver_helper::inspect_camera_usb_drivers();
            println!("{}", serde_json::to_string_pretty(&entries).unwrap_or_default());
            Some(0)
        }
        "--install-driver" => {
            let force = args.iter().any(|a| a == "--update" || a == "--force");
            let sink = ProgressSink::new(
                Arc::new(Mutex::new(JobSnapshot::default())),
                Arc::new(AtomicBool::new(false)),
            );
            match crate::driver_helper::download_and_launch_driver_tool(&work_root, force, &sink) {
                Ok(lines) => {
                    println!("DRIVER_TOOL_OK");
                    for l in lines {
                        println!("  {l}");
                    }
                    Some(0)
                }
                Err(e) => {
                    eprintln!("DRIVER_TOOL_FAIL: {e}");
                    Some(1)
                }
            }
        }
        "--jiritsu-workspace" => {
            let mode = args.get(1).map(|s| s.as_str()).unwrap_or("inspect");
            let do_reset = match mode {
                "inspect" => false,
                "reset" => {
                    if !args.iter().any(|a| a == "--confirm-cold-boot") {
                        eprintln!("拒绝清理：请先拔掉 USB 线并取下电池至少 5 秒，再加 --confirm-cold-boot 重试");
                        return Some(2);
                    }
                    true
                }
                _ => {
                    eprintln!("用法: astra-flasher --jiritsu-workspace inspect | reset --confirm-cold-boot");
                    return Some(2);
                }
            };
            let sink = ProgressSink::new(
                Arc::new(Mutex::new(JobSnapshot::default())),
                Arc::new(AtomicBool::new(false)),
            );
            match crate::transports::usb_jiritsu::UsbJiritsuTransport::new(work_root)
                .inspect_or_reset_workspace(do_reset, &sink)
            {
                Ok(lines) => {
                    println!("JIRITSU_WORKSPACE_OK");
                    for l in lines {
                        println!("  {l}");
                    }
                    Some(0)
                }
                Err(e) => {
                    eprintln!("JIRITSU_WORKSPACE_FAIL: {e}");
                    Some(1)
                }
            }
        }
        "--dry-run" => {
            let Some(img) = args.get(1) else {
                eprintln!("用法: astra-flasher --dry-run <image> [--base <base>] [--transport fastboot|wifi]");
                return Some(2);
            };
            let mut base: Option<PathBuf> = None;
            let mut transport = "fastboot".to_string();
            let mut i = 2;
            while i < args.len() {
                if args[i] == "--base" {
                    if let Some(v) = args.get(i + 1) {
                        base = Some(PathBuf::from(v));
                        i += 2;
                        continue;
                    }
                } else if args[i] == "--transport" {
                    if let Some(v) = args.get(i + 1) {
                        transport = v.clone();
                        i += 2;
                        continue;
                    }
                }
                i += 1;
            }
            let sink = ProgressSink::new(
                Arc::new(Mutex::new(JobSnapshot::default())),
                Arc::new(AtomicBool::new(false)),
            );
            let outcome = if transport == "wifi" {
                let params = WifiFlashParams {
                    ip: "127.0.0.1".into(),
                    port: DEFAULT_WIFI_PORT,
                    image_path: PathBuf::from(img),
                    diff_from: base,
                    chunk_kb: 256,
                    preview_plan: None,
                    dry_run: true,
                    reset_progress: false,
                    expected_sha256: String::new(),
                    auto_reset_fuse: true,
                };
                WifiFlashTransport::new(work_root).flash_image(&params, &sink)
            } else {
                let params = FastbootFlashParams {
                    image_path: PathBuf::from(img),
                    diff_from: base,
                    chunk_kb: 256,
                    preview_plan: None,
                    dry_run: true,
                    reset_progress: false,
                    expected_sha256: String::new(),
                };
                FastbootTransport::new(work_root).flash_with_client(&params, None, &sink)
            };
            match outcome {
                Ok(lines) => {
                    for l in lines {
                        println!("{l}");
                    }
                    Some(0)
                }
                Err(e) => {
                    eprintln!("DRY_RUN_FAIL: {e}");
                    Some(1)
                }
            }
        }
        _ => None,
    }
}

fn main() -> eframe::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if let Some(code) = run_cli(&args) {
        std::process::exit(code);
    }

    let title = format!(
        "ZV-E10 Astra Flasher v{APP_VERSION} [{BUILD_CHANNEL_LABEL}]"
    );
    let native_options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_title(title)
            .with_inner_size([960.0, 700.0])
            .with_min_inner_size([820.0, 580.0])
            .with_drag_and_drop(true)
            .with_icon(Arc::new(ui::theme::build_app_icon())),
        ..Default::default()
    };

    eframe::run_native(
        "astra_flasher",
        native_options,
        Box::new(|cc| Ok(Box::new(ui::app::AstraFlasherApp::new(cc)))),
    )
}
