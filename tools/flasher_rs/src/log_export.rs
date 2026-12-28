//! 软件日志与相机日志一键导出并打包 `.zip` 引擎。
//!
//! 支持：
//! 1. 指定导出目录（自动命名 `AstraLogs_YYYYMMDD_HHMMSS.zip`）或直接另存为指定 `.zip` 文件；
//! 2. 打包软件全会话运行日志 + 当前任务日志 + 脱敏诊断快照 (`diagnostics.json`)；
//! 3. 打包指定相机日志目录（默认 `build_out/flasher_logs`，可切换任意目录，递归收集）与用户手选的任意日志文件；
//! 4. 硬件模式下可选在导出前实时从相机拉取最新日志（Wi-Fi 或 Fastboot），拉取失败时保留错误信息继续打包软件日志。

use crate::image_audit::sha256_file;
use crate::models::{human_size, JobSnapshot, APP_VERSION, BUILD_CHANNEL, BUILD_CHANNEL_LABEL};
use crate::payloads::sha256_hex;
use crate::transports::fastboot::FastbootTransport;
use crate::transports::wifi::WifiFlashTransport;
use crate::transports::ProgressSink;
use chrono::Local;
use serde::Serialize;
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io::Write;
use std::path::{Path, PathBuf};
use zip::write::SimpleFileOptions;
use zip::{CompressionMethod, ZipWriter};

/// 单文件打包上限（64 MiB），防止误选整个 300 MiB 分区镜像导致卡死或压缩包过大。
const MAX_SINGLE_LOG_FILE_BYTES: u64 = 64 * 1024 * 1024;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum CameraPullSource {
    None,
    Wifi { ip: String, port: u16 },
    Fastboot,
}

#[derive(Debug, Clone)]
pub enum LogOutputTarget {
    /// 导出到指定目录，自动生成 `AstraLogs_YYYYMMDD_HHMMSS.zip`
    Directory(PathBuf),
    /// 直接另存为指定 `.zip` 路径
    ZipFile(PathBuf),
}

#[derive(Debug, Clone)]
pub struct LogExportParams {
    pub work_root: PathBuf,
    pub output_target: LogOutputTarget,
    pub include_app_logs: bool,
    pub app_session_log: String,
    pub current_job_snapshot: JobSnapshot,
    pub diagnostics_json: String,
    pub include_camera_dir: bool,
    pub camera_log_dir: PathBuf,
    pub selected_files: Vec<PathBuf>,
    pub camera_pull: CameraPullSource,
}

#[derive(Debug, Clone)]
pub struct LogExportResult {
    pub zip_path: PathBuf,
    pub zip_size: u64,
    pub zip_sha256: String,
    pub total_files: usize,
    pub app_files: usize,
    pub camera_files: usize,
    pub selected_files: usize,
    pub skipped_notes: Vec<String>,
    pub camera_pull_note: Option<String>,
}

#[derive(Debug, Serialize)]
struct ManifestEntry {
    archive_path: String,
    category: String,
    size_bytes: u64,
    sha256: String,
    source_path: Option<String>,
}

#[derive(Debug, Serialize)]
struct ExportManifest {
    exported_at: String,
    app_version: String,
    build_channel: String,
    camera_pull_note: Option<String>,
    total_files: usize,
    app_files: usize,
    camera_files: usize,
    selected_files: usize,
    skipped_notes: Vec<String>,
    entries: Vec<ManifestEntry>,
}

fn collect_dir_files_recursive(
    root: &Path,
    cur: &Path,
    out: &mut Vec<(String, PathBuf)>,
) -> Result<(), String> {
    let rd = fs::read_dir(cur).map_err(|e| format!("读取目录 {} 失败: {e}", cur.display()))?;
    let mut entries: Vec<_> = rd.flatten().collect();
    entries.sort_by_key(|e| e.file_name());
    for ent in entries {
        let p = ent.path();
        if p.is_dir() {
            collect_dir_files_recursive(root, &p, out)?;
        } else if p.is_file() {
            // 跳过压缩包自身，避免把历史导出的 AstraLogs_*.zip 递归套娃
            let is_zip = p
                .extension()
                .and_then(|e| e.to_str())
                .is_some_and(|ext| ext.eq_ignore_ascii_case("zip"));
            if is_zip {
                continue;
            }
            if let Ok(rel) = p.strip_prefix(root) {
                let rel_norm = rel
                    .components()
                    .map(|c| c.as_os_str().to_string_lossy().to_string())
                    .collect::<Vec<_>>()
                    .join("/");
                if !rel_norm.is_empty() {
                    out.push((rel_norm, p));
                }
            }
        }
    }
    Ok(())
}

fn write_zip_bytes(
    zw: &mut ZipWriter<File>,
    opts: SimpleFileOptions,
    archive_path: &str,
    category: &str,
    source_path: Option<String>,
    bytes: &[u8],
    manifest_entries: &mut Vec<ManifestEntry>,
) -> Result<(), String> {
    zw.start_file(archive_path, opts)
        .map_err(|e| format!("写入 zip 条目 {archive_path} 失败: {e}"))?;
    zw.write_all(bytes)
        .map_err(|e| format!("写入 zip 内容 {archive_path} 失败: {e}"))?;
    manifest_entries.push(ManifestEntry {
        archive_path: archive_path.to_string(),
        category: category.to_string(),
        size_bytes: bytes.len() as u64,
        sha256: sha256_hex(bytes),
        source_path,
    });
    Ok(())
}

/// 一键收集软件日志 + 相机日志 + 用户手选日志并打包为 `.zip`。
pub fn export_logs_zip(
    params: &LogExportParams,
    sink: &ProgressSink,
) -> Result<LogExportResult, String> {
    let ts = Local::now().format("%Y%m%d_%H%M%S").to_string();
    let final_zip_path = match &params.output_target {
        LogOutputTarget::Directory(dir) => {
            fs::create_dir_all(dir)
                .map_err(|e| format!("创建导出目录 {} 失败: {e}", dir.display()))?;
            dir.join(format!("AstraLogs_{ts}.zip"))
        }
        LogOutputTarget::ZipFile(path) => {
            let p = if path
                .extension()
                .and_then(|e| e.to_str())
                .is_some_and(|e| e.eq_ignore_ascii_case("zip"))
            {
                path.clone()
            } else {
                path.with_extension("zip")
            };
            if let Some(parent) = p.parent() {
                if !parent.as_os_str().is_empty() {
                    fs::create_dir_all(parent)
                        .map_err(|e| format!("创建导出目录 {} 失败: {e}", parent.display()))?;
                }
            }
            p
        }
    };

    let mut camera_pull_note: Option<String> = None;
    let mut live_pull_dir: Option<PathBuf> = None;
    let mut pull_error_text: Option<String> = None;

    // 1. 如用户开启导出前同步拉取相机日志，先拉取到独立时间戳子目录
    match &params.camera_pull {
        CameraPullSource::None => {}
        CameraPullSource::Wifi { ip, port } => {
            sink.set_percent("pull_camera", format!("导出前正在通过 Wi-Fi ({ip}:{port}) 拉取相机日志..."), 15.0);
            let pull_out = params
                .work_root
                .join("build_out")
                .join("flasher_logs")
                .join(format!("live_wifi_{ts}"));
            match WifiFlashTransport::new(params.work_root.clone())
                .pull_boot_logs(ip, *port, &pull_out, sink)
            {
                Ok(lines) => {
                    camera_pull_note = Some(format!(
                        "已实时通过 Wi-Fi ({ip}:{port}) 拉取 {} 项相机日志",
                        lines.len()
                    ));
                    live_pull_dir = Some(pull_out);
                }
                Err(e) => {
                    sink.log(format!("[!] Wi-Fi 拉取相机日志失败（仍将继续打包软件与本地日志）: {e}"));
                    camera_pull_note = Some(format!("Wi-Fi 实时拉取失败（已记录错误并继续打包）: {e}"));
                    pull_error_text = Some(format!("Wi-Fi ({ip}:{port}) pull failed at {ts}:\n{e}\n"));
                }
            }
        }
        CameraPullSource::Fastboot => {
            sink.set_percent("pull_camera", "导出前正在通过 Fastboot 提取相机 FAT 日志...", 15.0);
            let pull_out = params
                .work_root
                .join("build_out")
                .join("flasher_logs")
                .join(format!("live_fastboot_{ts}"));
            match FastbootTransport::new(params.work_root.clone()).extract_fat_logs(&pull_out, sink) {
                Ok(lines) => {
                    camera_pull_note = Some(format!(
                        "已实时通过 Fastboot 提取 {} 项相机 FAT 日志",
                        lines.len()
                    ));
                    live_pull_dir = Some(pull_out);
                }
                Err(e) => {
                    sink.log(format!("[!] Fastboot 提取相机日志失败（仍将继续打包软件与本地日志）: {e}"));
                    camera_pull_note = Some(format!("Fastboot 实时提取失败（已记录错误并继续打包）: {e}"));
                    pull_error_text = Some(format!("Fastboot FAT log extract failed at {ts}:\n{e}\n"));
                }
            }
        }
    }

    sink.check_cancel()?;
    sink.set_percent("zip", "正在汇总并压缩软件与相机日志...", 55.0);

    let tmp_zip_path = final_zip_path.with_extension("zip.tmp");
    let zip_file = File::create(&tmp_zip_path)
        .map_err(|e| format!("创建临时压缩包 {} 失败: {e}", tmp_zip_path.display()))?;
    let mut zw = ZipWriter::new(zip_file);
    let opts = SimpleFileOptions::default().compression_method(CompressionMethod::Deflated);

    let mut manifest_entries = Vec::new();
    let mut skipped_notes = Vec::new();
    let mut seen_paths = BTreeSet::<PathBuf>::new();
    let mut used_archive_names = BTreeSet::<String>::new();
    let mut app_files = 0usize;
    let mut camera_files = 0usize;
    let mut selected_files = 0usize;

    // 2. 软件日志与诊断快照
    if params.include_app_logs {
        let session_text = if params.app_session_log.trim().is_empty() {
            format!("[{ts}] 本次会话尚无运行日志记录。\n")
        } else {
            params.app_session_log.clone()
        };
        write_zip_bytes(
            &mut zw,
            opts,
            "app/app_session.log",
            "app",
            None,
            session_text.as_bytes(),
            &mut manifest_entries,
        )?;
        used_archive_names.insert("app/app_session.log".into());
        app_files += 1;

        let mut cur_job = String::new();
        cur_job.push_str(&format!(
            "job_id: {}\nkind: {}\ntransport: {}\ndry_run: {}\nstate: {:?}\nphase: {}\nmessage: {}\n",
            params.current_job_snapshot.job_id,
            params.current_job_snapshot.kind,
            params.current_job_snapshot.transport,
            params.current_job_snapshot.dry_run,
            params.current_job_snapshot.state,
            params.current_job_snapshot.phase,
            params.current_job_snapshot.message
        ));
        if let Some(err) = &params.current_job_snapshot.error {
            cur_job.push_str(&format!("error: {err}\n"));
        }
        if !params.current_job_snapshot.summary_lines.is_empty() {
            cur_job.push_str("\n--- summary ---\n");
            for s in &params.current_job_snapshot.summary_lines {
                cur_job.push_str(s);
                cur_job.push('\n');
            }
        }
        if !params.current_job_snapshot.logs.is_empty() {
            cur_job.push_str("\n--- logs ---\n");
            for l in &params.current_job_snapshot.logs {
                cur_job.push_str(l);
                cur_job.push('\n');
            }
        }
        write_zip_bytes(
            &mut zw,
            opts,
            "app/current_job.log",
            "app",
            None,
            cur_job.as_bytes(),
            &mut manifest_entries,
        )?;
        used_archive_names.insert("app/current_job.log".into());
        app_files += 1;

        if !params.diagnostics_json.trim().is_empty() {
            write_zip_bytes(
                &mut zw,
                opts,
                "app/diagnostics.json",
                "app",
                None,
                params.diagnostics_json.as_bytes(),
                &mut manifest_entries,
            )?;
            used_archive_names.insert("app/diagnostics.json".into());
            app_files += 1;
        }
    }

    if let Some(err_txt) = pull_error_text {
        write_zip_bytes(
            &mut zw,
            opts,
            "camera/pull_error.txt",
            "camera",
            None,
            err_txt.as_bytes(),
            &mut manifest_entries,
        )?;
        used_archive_names.insert("camera/pull_error.txt".into());
        camera_files += 1;
    }

    // 3. 相机日志目录（本地指定目录 + 本次实时拉取目录）
    let mut cam_dirs: Vec<(String, PathBuf)> = Vec::new();
    if let Some(live_dir) = live_pull_dir {
        if live_dir.is_dir() {
            cam_dirs.push(("camera/live_pull".into(), live_dir));
        }
    }
    if params.include_camera_dir && params.camera_log_dir.is_dir() {
        cam_dirs.push(("camera".into(), params.camera_log_dir.clone()));
    } else if params.include_camera_dir && !params.camera_log_dir.as_os_str().is_empty() {
        skipped_notes.push(format!(
            "相机日志目录尚不存在，已跳过: {}",
            params.camera_log_dir.display()
        ));
    }

    for (prefix, dir) in cam_dirs {
        let mut files = Vec::new();
        collect_dir_files_recursive(&dir, &dir, &mut files)?;
        for (rel, path) in files {
            sink.check_cancel()?;
            let canon = path.canonicalize().unwrap_or_else(|_| path.clone());
            if !seen_paths.insert(canon) {
                continue;
            }
            let sz = fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
            if sz > MAX_SINGLE_LOG_FILE_BYTES {
                skipped_notes.push(format!(
                    "跳过超大文件 ({} > 64 MiB): {}",
                    human_size(sz),
                    path.display()
                ));
                continue;
            }
            let bytes = fs::read(&path)
                .map_err(|e| format!("读取日志文件 {} 失败: {e}", path.display()))?;
            let mut archive_name = format!("{prefix}/{rel}");
            if used_archive_names.contains(&archive_name) {
                archive_name = format!("{prefix}/dup_{camera_files}_{rel}");
            }
            used_archive_names.insert(archive_name.clone());
            write_zip_bytes(
                &mut zw,
                opts,
                &archive_name,
                "camera",
                Some(path.to_string_lossy().to_string()),
                &bytes,
                &mut manifest_entries,
            )?;
            camera_files += 1;
        }
    }

    // 4. 用户手动选择的单独日志文件
    for path in &params.selected_files {
        sink.check_cancel()?;
        if !path.is_file() {
            skipped_notes.push(format!("手选文件不存在，已跳过: {}", path.display()));
            continue;
        }
        let canon = path.canonicalize().unwrap_or_else(|_| path.clone());
        if !seen_paths.insert(canon) {
            continue;
        }
        let sz = fs::metadata(path).map(|m| m.len()).unwrap_or(0);
        if sz > MAX_SINGLE_LOG_FILE_BYTES {
            skipped_notes.push(format!(
                "跳过超大文件 ({} > 64 MiB): {}",
                human_size(sz),
                path.display()
            ));
            continue;
        }
        let fname = path
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("selected.log");
        let mut archive_name = format!("selected/{fname}");
        if used_archive_names.contains(&archive_name) {
            archive_name = format!("selected/{selected_files}_{fname}");
        }
        used_archive_names.insert(archive_name.clone());
        let bytes = fs::read(path)
            .map_err(|e| format!("读取手选日志 {} 失败: {e}", path.display()))?;
        write_zip_bytes(
            &mut zw,
            opts,
            &archive_name,
            "selected",
            Some(path.to_string_lossy().to_string()),
            &bytes,
            &mut manifest_entries,
        )?;
        selected_files += 1;
    }

    let total_files = app_files + camera_files + selected_files;
    if total_files == 0 {
        let _ = fs::remove_file(&tmp_zip_path);
        return Err("没有可导出的日志文件：请至少勾选软件日志、指定包含文件的日志目录，或添加单个日志文件".into());
    }

    // 5. 写入清单 manifest.json
    let manifest = ExportManifest {
        exported_at: Local::now().to_rfc3339(),
        app_version: format!("{APP_VERSION} ({BUILD_CHANNEL} {BUILD_CHANNEL_LABEL})"),
        build_channel: BUILD_CHANNEL.into(),
        camera_pull_note: camera_pull_note.clone(),
        total_files,
        app_files,
        camera_files,
        selected_files,
        skipped_notes: skipped_notes.clone(),
        entries: manifest_entries,
    };
    let manifest_json = serde_json::to_string_pretty(&manifest)
        .map_err(|e| format!("序列化 manifest.json 失败: {e}"))?;
    zw.start_file("manifest.json", opts)
        .map_err(|e| format!("写入 manifest.json 失败: {e}"))?;
    zw.write_all(manifest_json.as_bytes())
        .map_err(|e| format!("写入 manifest.json 内容失败: {e}"))?;

    zw.finish().map_err(|e| format!("完成压缩包写入失败: {e}"))?;
    fs::rename(&tmp_zip_path, &final_zip_path)
        .map_err(|e| format!("保存最终压缩包 {} 失败: {e}", final_zip_path.display()))?;

    let zip_size = fs::metadata(&final_zip_path).map(|m| m.len()).unwrap_or(0);
    let zip_sha256 = sha256_file(&final_zip_path).unwrap_or_default();
    sink.log(format!(
        "[+] 日志压缩包导出完成: {} ({}, 共 {} 个文件, sha256={})",
        final_zip_path.display(),
        human_size(zip_size),
        total_files,
        zip_sha256
    ));
    sink.set_percent("done", "日志压缩包导出完成", 100.0);

    Ok(LogExportResult {
        zip_path: final_zip_path,
        zip_size,
        zip_sha256,
        total_files,
        app_files,
        camera_files,
        selected_files,
        skipped_notes,
        camera_pull_note,
    })
}

/// 在系统文件管理器中打开已导出 `.zip` 所在目录（Windows 经 `cmd /C start` 避免直接 CreateProcess explorer.exe 触发 0xc0000142）。
pub fn reveal_in_file_manager(path: &Path) {
    #[cfg(target_os = "windows")]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        let target = path.parent().unwrap_or(path);
        let _ = std::process::Command::new("cmd")
            .args(["/C", "start", ""])
            .arg(target)
            .creation_flags(CREATE_NO_WINDOW)
            .spawn();
    }
    #[cfg(target_os = "macos")]
    {
        let _ = std::process::Command::new("open")
            .args(["-R"])
            .arg(path)
            .spawn();
    }
    #[cfg(all(not(target_os = "windows"), not(target_os = "macos")))]
    {
        if let Some(dir) = path.parent() {
            let _ = std::process::Command::new("xdg-open").arg(dir).spawn();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicBool;
    use std::sync::{Arc, Mutex};

    #[test]
    fn bundles_app_camera_and_selected_logs_into_valid_zip() {
        let root = std::env::temp_dir().join(format!("astra_log_export_test_{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        let cam_dir = root.join("cam_logs");
        let sub_dir = cam_dir.join("nested");
        let out_dir = root.join("out");
        fs::create_dir_all(&sub_dir).unwrap();
        fs::write(cam_dir.join("boot.log"), b"camera boot ok\n").unwrap();
        fs::write(sub_dir.join("astra.txt"), b"git=acb8dfa\n").unwrap();
        // 放一个已有 zip，验证不会被递归套娃
        fs::write(cam_dir.join("old.zip"), b"PK\x03\x04dummy").unwrap();

        let extra_file = root.join("custom_note.log");
        fs::write(&extra_file, b"manual user log\n").unwrap();

        let sink = ProgressSink::new(
            Arc::new(Mutex::new(JobSnapshot::default())),
            Arc::new(AtomicBool::new(false)),
        );
        let params = LogExportParams {
            work_root: root.clone(),
            output_target: LogOutputTarget::Directory(out_dir.clone()),
            include_app_logs: true,
            app_session_log: "[21:30:00] app started\n".into(),
            current_job_snapshot: JobSnapshot::default(),
            diagnostics_json: r#"{"ok":true}"#.into(),
            include_camera_dir: true,
            camera_log_dir: cam_dir.clone(),
            selected_files: vec![extra_file.clone(), cam_dir.join("boot.log")], // 包含重复文件，测试自动去重
            camera_pull: CameraPullSource::None,
        };

        let res = export_logs_zip(&params, &sink).expect("export zip must succeed");
        assert!(res.zip_path.is_file());
        assert_eq!(res.app_files, 3);
        assert_eq!(res.camera_files, 2);
        assert_eq!(res.selected_files, 1); // 重复的 boot.log 被自动去重
        assert_eq!(res.total_files, 6);

        let f = File::open(&res.zip_path).unwrap();
        let mut archive = zip::ZipArchive::new(f).unwrap();
        let mut names = BTreeSet::new();
        for i in 0..archive.len() {
            names.insert(archive.by_index(i).unwrap().name().to_string());
        }
        assert!(names.contains("manifest.json"));
        assert!(names.contains("app/app_session.log"));
        assert!(names.contains("app/current_job.log"));
        assert!(names.contains("app/diagnostics.json"));
        assert!(names.contains("camera/boot.log"));
        assert!(names.contains("camera/nested/astra.txt"));
        assert!(names.contains("selected/custom_note.log"));
        assert!(!names.contains("camera/old.zip"));

        let _ = fs::remove_dir_all(&root);
    }
}
