//! 离线镜像扫描、ZIP 校验与隔离解包、ext2 内部 ELF 审计、差量预览与原厂备份核查。

use crate::builder::extract_astra_stamp_from_elf;
use crate::ext2::{parse_ext2_superblock, Ext2Reader, EXT2_MAGIC, SUPERBLOCK_HEAD_BYTES};
use crate::models::{
    BackupFileStatus, BackupOverview, DiffPreviewResult, ImageAuditResult, ImageFileCheck,
    LocalImageEntry,
};
use crate::payloads::sha256_hex;
use crate::safety::{
    self, is_factory_a15_sha256, SafetyViolationError, EXPECTED_A15_SIZE, SPARSE_BLK,
    STOCK_LIBOBJ_SHA256, WBI_HEADER_SIZE,
};
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::UNIX_EPOCH;
use zip::ZipArchive;

/// 与 toolkit_session.MAX_RAW_BYTES_PER_SLICE 一致（255 * 4096）。
pub const SPARSE_SLICE_BYTES: u64 = 1_044_480;
pub const FASTBOOT_MBPS: f64 = 4.0;
pub const WIFI_MBPS: f64 = 2.5;
pub const FASTBOOT_SLICE_OVERHEAD_SEC: f64 = 0.45;
pub const WIFI_CHUNK_OVERHEAD_SEC: f64 = 0.02;

pub const AUDIT_INTERNAL_PATHS: &[&str] = &[
    "/lib/appFwBoot.so",
    "/tool/LeakTracer.so",
    "/lib/libObj.so",
    "/lib/appFw.so",
    "/bin/im.elf",
];
pub const REQUIRED_INTERNAL_PATHS: &[&str] = &["/lib/appFwBoot.so", "/lib/libObj.so"];

const MAX_SUMS_BYTES: u64 = 1024 * 1024;
pub const EXPECTED_A5_SIZE: u64 = 62_914_560; // 60 MiB

pub fn sha256_file(path: &Path) -> io::Result<String> {
    let mut file = File::open(path)?;
    let mut hasher = Sha256::new();
    let mut buf = vec![0u8; 4 * 1024 * 1024];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    let digest = hasher.finalize();
    let mut out = String::with_capacity(64);
    for b in digest {
        use std::fmt::Write;
        let _ = write!(&mut out, "{b:02x}");
    }
    Ok(out)
}

pub fn default_cache_dir(work_root: &Path) -> PathBuf {
    work_root.join("build_out").join(".flasher_cache")
}

/// 自动定位工作根（优先识别 ZVE10-Astra-Public 仓库根，否则回退当前可执行文件或工作目录）。
pub fn detect_work_root() -> PathBuf {
    let mut candidates = Vec::new();
    if let Ok(cwd) = std::env::current_dir() {
        candidates.push(cwd.clone());
        candidates.push(cwd.join("ZVE10-Astra-Public"));
        for anc in cwd.ancestors().take(4) {
            candidates.push(anc.to_path_buf());
        }
    }
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.to_path_buf());
            candidates.push(dir.join("ZVE10-Astra-Public"));
            for anc in dir.ancestors().take(5) {
                candidates.push(anc.to_path_buf());
            }
        }
    }
    for cand in &candidates {
        if cand.join("tools").join("flash").is_dir() || cand.join("firmware").is_dir() {
            return cand.clone();
        }
    }
    std::env::current_exe()
        .ok()
        .and_then(|p| p.parent().map(|d| d.to_path_buf()))
        .or_else(|| std::env::current_dir().ok())
        .unwrap_or_else(|| PathBuf::from("."))
}

fn member_basename(name: &str) -> &str {
    let normalized = name.rsplit('/').next().unwrap_or(name);
    normalized.rsplit('\\').next().unwrap_or(normalized)
}

fn is_a15_bin_name(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    if !lower.ends_with(".bin") {
        return false;
    }
    if let Some(rest) = lower.strip_prefix("nflasha15") {
        return !rest.chars().next().is_some_and(|c| c.is_ascii_digit());
    }
    false
}

fn is_sha256sums_name(name: &str) -> bool {
    let upper = name.to_ascii_uppercase();
    if !upper.starts_with("SHA256SUMS") {
        return false;
    }
    let rest = &upper["SHA256SUMS".len()..];
    rest.is_empty()
        || rest == ".TXT"
        || ((rest.starts_with('_') || rest.starts_with('-'))
            && rest
                .trim_end_matches(".TXT")
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-' | b'.')))
}

fn safe_filename(name: &str) -> String {
    let cleaned: String = name
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || matches!(c, '_' | '.' | '-') {
                c
            } else {
                '_'
            }
        })
        .collect();
    let trimmed = cleaned.trim_matches(|c| c == '.' || c == '_');
    if trimmed.is_empty() {
        "image.bin".into()
    } else {
        trimmed.into()
    }
}

fn walk_images(base: &Path, max_depth: usize, out: &mut Vec<PathBuf>) {
    let mut stack = vec![(base.to_path_buf(), 0usize)];
    while let Some((dir, depth)) = stack.pop() {
        let Ok(read_dir) = fs::read_dir(&dir) else {
            continue;
        };
        let mut entries: Vec<PathBuf> = read_dir.filter_map(|e| e.ok().map(|x| x.path())).collect();
        entries.sort();
        for entry in entries {
            let Some(name) = entry.file_name().and_then(|n| n.to_str()) else {
                continue;
            };
            if name.starts_with('.') {
                continue;
            }
            let Ok(meta) = fs::symlink_metadata(&entry) else {
                continue;
            };
            if meta.file_type().is_symlink() {
                continue;
            }
            if meta.is_dir() {
                if depth < max_depth {
                    stack.push((entry, depth + 1));
                }
                continue;
            }
            let ext = entry
                .extension()
                .and_then(|e| e.to_str())
                .map(|s| s.to_ascii_lowercase());
            if matches!(ext.as_deref(), Some("bin") | Some("zip")) {
                out.push(entry);
            }
        }
    }
}

/// 扫描本地常见镜像目录，按修改时间倒序排列。
pub fn scan_local_images(work_root: &Path) -> Vec<LocalImageEntry> {
    let root = work_root.canonicalize().unwrap_or_else(|_| work_root.to_path_buf());
    let mut search_dirs: Vec<(&str, PathBuf)> = vec![
        ("build_out", root.join("build_out")),
        ("release_builds", root.join("release_builds")),
        ("firmware/backup", root.join("firmware").join("backup")),
    ];
    if let Some(parent) = root.parent() {
        search_dirs.push(("release_builds", parent.join("release_builds")));
    }

    let mut seen = HashSet::new();
    let mut found = Vec::new();
    for (category, base) in search_dirs {
        if !base.is_dir() {
            continue;
        }
        let mut files = Vec::new();
        walk_images(&base, 2, &mut files);
        for path in files {
            let resolved = path.canonicalize().unwrap_or(path);
            let key = resolved.to_string_lossy().to_ascii_lowercase();
            if !seen.insert(key) {
                continue;
            }
            let Ok(meta) = fs::metadata(&resolved) else {
                continue;
            };
            let name = resolved
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or("")
                .to_string();
            let is_zip = name.to_ascii_lowercase().ends_with(".zip");
            if !is_zip
                && name.to_ascii_lowercase().starts_with("nflasha")
                && !is_a15_bin_name(&name)
            {
                continue;
            }
            if category == "build_out"
                && !is_zip
                && meta.len() < 1024 * 1024
                && !name.to_ascii_lowercase().contains("nflasha")
            {
                continue;
            }
            let mtime_secs = meta
                .modified()
                .ok()
                .and_then(|t| t.duration_since(UNIX_EPOCH).ok())
                .map(|d| d.as_secs())
                .unwrap_or(0);
            found.push(LocalImageEntry {
                path: resolved,
                name,
                size_bytes: meta.len(),
                mtime_secs,
                category: category.into(),
                is_zip,
            });
        }
    }
    found.sort_by(|a, b| b.mtime_secs.cmp(&a.mtime_secs).then_with(|| a.name.cmp(&b.name)));
    found
}

pub fn parse_sha256sums(text: &str) -> Result<HashMap<String, String>, String> {
    let mut entries = HashMap::new();
    for raw_line in text.lines() {
        let line = raw_line.trim_start_matches('\u{feff}').trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let mut parts = line.splitn(2, char::is_whitespace);
        let Some(hex_part) = parts.next() else {
            continue;
        };
        let Some(rest) = parts.next() else {
            continue;
        };
        if hex_part.len() != 64 || !hex_part.bytes().all(|b| b.is_ascii_hexdigit()) {
            continue;
        }
        let name_raw = rest.trim().trim_start_matches('*');
        if name_raw.is_empty() {
            continue;
        }
        let key = member_basename(name_raw).to_ascii_lowercase();
        let digest = hex_part.to_ascii_lowercase();
        if let Some(prev) = entries.insert(key.clone(), digest.clone()) {
            if prev != digest {
                return Err(format!("SHA256SUMS 对 {key} 给出了不同的摘要"));
            }
        }
    }
    Ok(entries)
}

fn pick_zip_member(archive: &mut ZipArchive<File>) -> Result<(String, u64, u32), String> {
    let mut matches = Vec::new();
    for i in 0..archive.len() {
        let file = archive.by_index(i).map_err(|e| e.to_string())?;
        let name = file.name().to_string();
        if is_a15_bin_name(member_basename(&name)) {
            matches.push((name, file.size(), file.crc32()));
        }
    }
    match matches.len() {
        0 => Err(format!(
            "ZIP 内未找到 nflasha15*.bin（共 {} 个条目）",
            archive.len()
        )),
        1 => Ok(matches.remove(0)),
        _ => Err("ZIP 包含多个 nflasha15 镜像，请解压后明确选择一个 .bin".into()),
    }
}

fn read_zip_sha256sums(zip_path: &Path) -> Result<Option<String>, String> {
    let file = File::open(zip_path).map_err(|e| e.to_string())?;
    let mut archive = ZipArchive::new(file).map_err(|e| e.to_string())?;
    let mut total_size = 0u64;
    let mut texts = Vec::new();
    for i in 0..archive.len() {
        let mut entry = archive.by_index(i).map_err(|e| e.to_string())?;
        if is_sha256sums_name(member_basename(entry.name())) {
            total_size = total_size.saturating_add(entry.size());
            if total_size > MAX_SUMS_BYTES {
                return Err("SHA256SUMS 清单过大".into());
            }
            let mut buf = Vec::new();
            entry.read_to_end(&mut buf).map_err(|e| e.to_string())?;
            let text = String::from_utf8_lossy(&buf)
                .trim_start_matches('\u{feff}')
                .to_string();
            texts.push(text);
        }
    }
    if texts.is_empty() {
        Ok(None)
    } else {
        Ok(Some(texts.join("\n")))
    }
}

fn file_crc32(path: &Path) -> io::Result<u32> {
    let mut file = File::open(path)?;
    let mut hasher = crc32fast::Hasher::new();
    let mut buf = vec![0u8; 4 * 1024 * 1024];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(hasher.finalize())
}

/// 若输入是 ZIP，按 ZIP SHA-256 隔离缓存并解出其中的唯一 `nflasha15*.bin`。
pub fn extract_zip_image_if_needed(
    source: &Path,
    cache_dir: &Path,
) -> Result<(PathBuf, Option<String>), String> {
    let is_zip = source
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|s| s.eq_ignore_ascii_case("zip"));
    if !is_zip {
        return Ok((source.to_path_buf(), None));
    }
    if !source.is_file() {
        return Err(format!("ZIP 文件不存在: {}", source.display()));
    }

    let file = File::open(source).map_err(|e| format!("无法打开 ZIP: {e}"))?;
    let mut archive = ZipArchive::new(file).map_err(|e| format!("ZIP 格式无效: {e}"))?;
    let (member_name, file_size, expected_crc) = pick_zip_member(&mut archive)?;
    if file_size > EXPECTED_A15_SIZE {
        return Err("ZIP 内镜像尺寸超过 300 MiB".into());
    }
    let original_member = member_basename(&member_name).to_string();

    let zip_sha = sha256_file(source).map_err(|e| format!("计算 ZIP SHA-256 失败: {e}"))?;
    let cache_root = cache_dir.join(&zip_sha);
    fs::create_dir_all(&cache_root).map_err(|e| format!("创建缓存目录失败: {e}"))?;

    let stem = source.file_stem().and_then(|s| s.to_str()).unwrap_or("zip");
    let dest = cache_root.join(format!(
        "{}_{}",
        safe_filename(stem),
        safe_filename(&original_member)
    ));

    if dest.is_file() {
        if let Ok(meta) = fs::metadata(&dest) {
            if meta.len() == file_size {
                if let Ok(crc) = file_crc32(&dest) {
                    if crc == expected_crc {
                        return Ok((dest, Some(original_member)));
                    }
                }
            }
        }
    }

    let tmp_path = cache_root.join(format!(
        "extract_{}.part",
        std::process::id()
    ));
    {
        let mut reader = archive
            .by_name(&member_name)
            .map_err(|e| format!("读取 ZIP 条目失败: {e}"))?;
        let mut writer = File::create(&tmp_path).map_err(|e| format!("创建临时解包文件失败: {e}"))?;
        io::copy(&mut reader, &mut writer).map_err(|e| format!("解包镜像失败: {e}"))?;
        writer.flush().map_err(|e| format!("刷新临时解包文件失败: {e}"))?;
    }
    if dest.exists() {
        let _ = fs::remove_file(&dest);
    }
    fs::rename(&tmp_path, &dest).map_err(|e| format!("保存解包镜像失败: {e}"))?;
    Ok((dest, Some(original_member)))
}

fn audit_internal_files(bin_path: &Path, result: &mut ImageAuditResult) {
    let mut reader = match Ext2Reader::open(bin_path) {
        Ok(r) => r,
        Err(e) => {
            result.errors.push(format!("无法打开 ext2 镜像: {e}"));
            return;
        }
    };

    let mut map: HashMap<&str, ImageFileCheck> = HashMap::new();
    for &remote_path in AUDIT_INTERNAL_PATHS {
        match reader.lookup(remote_path) {
            Ok(Some(ino)) => match reader.read_file(ino, result.size_bytes) {
                Ok((meta, data)) => {
                    let digest = sha256_hex(&data);
                    if remote_path == "/lib/appFwBoot.so" {
                        let stamp = extract_astra_stamp_from_elf(&data);
                        if let Some(ref s) = stamp {
                            if let Some(ref tgt) = s.target {
                                if tgt != "REAL-DEVICE" {
                                    result.warnings.push(format!(
                                        "检测到 appFwBoot.so 编译目标为 {tgt}（真机刷写应为 REAL-DEVICE），请仔细核实"
                                    ));
                                }
                            }
                        }
                        result.astra_stamp = stamp;
                    }
                    if (data.len() as u64) < meta.size {
                        result.errors.push(format!(
                            "{remote_path} 数据不完整: 读到 {} B < inode {} B",
                            data.len(),
                            meta.size
                        ));
                    }
                    map.insert(
                        remote_path,
                        ImageFileCheck {
                            path: remote_path.into(),
                            exists: true,
                            size: meta.size,
                            sha256: Some(digest),
                        },
                    );
                }
                Err(e) => {
                    result.errors.push(format!("读取 {remote_path} 失败: {e}"));
                    map.insert(
                        remote_path,
                        ImageFileCheck {
                            path: remote_path.into(),
                            exists: false,
                            size: 0,
                            sha256: None,
                        },
                    );
                }
            },
            Ok(None) => {
                map.insert(
                    remote_path,
                    ImageFileCheck {
                        path: remote_path.into(),
                        exists: false,
                        size: 0,
                        sha256: None,
                    },
                );
            }
            Err(e) => {
                result.errors.push(format!("解析 {remote_path} 失败: {e}"));
                map.insert(
                    remote_path,
                    ImageFileCheck {
                        path: remote_path.into(),
                        exists: false,
                        size: 0,
                        sha256: None,
                    },
                );
            }
        }
    }

    if let (Some(boot), Some(tracer)) = (map.get("/lib/appFwBoot.so"), map.get("/tool/LeakTracer.so"))
    {
        if boot.exists && tracer.exists {
            let same = boot.sha256.is_some() && boot.sha256 == tracer.sha256;
            result.appfwboot_matches_leaktracer = Some(same);
            if !same {
                result.warnings.push(
                    "appFwBoot.so 与 LeakTracer.so 内容不一致（ASTRA 移植链路通常要求二者相同）"
                        .into(),
                );
            }
        }
    }

    if let Some(libobj) = map.get("/lib/libObj.so") {
        if libobj.exists {
            let same = libobj.sha256.as_deref() == Some(STOCK_LIBOBJ_SHA256);
            result.libobj_matches_stock = Some(same);
            if !same {
                result.warnings.push(
                    "libObj.so 与原厂版本不同（自定义移植镜像属正常，请确认理解影响）".into(),
                );
            }
        }
    }

    for &req in REQUIRED_INTERNAL_PATHS {
        if !map.get(req).is_some_and(|c| c.exists) {
            result.errors.push(format!("镜像缺少必需文件: {req}"));
        }
    }
    for &opt in AUDIT_INTERNAL_PATHS {
        if !REQUIRED_INTERNAL_PATHS.contains(&opt) && !map.get(opt).is_some_and(|c| c.exists) {
            result.warnings.push(format!("镜像缺少可选文件: {opt}"));
        }
    }

    result.internal_files = AUDIT_INTERNAL_PATHS
        .iter()
        .filter_map(|p| map.remove(p))
        .collect();
}

/// 完整离线体检一个镜像（`.bin` 或发布 `.zip`）。
pub fn audit_image(path: &Path, cache_dir: &Path) -> ImageAuditResult {
    let is_zip = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|s| s.eq_ignore_ascii_case("zip"));
    let mut result = ImageAuditResult {
        path: path.to_path_buf(),
        resolved_bin_path: path.to_path_buf(),
        is_zip,
        ..Default::default()
    };

    if !path.is_file() {
        result
            .errors
            .push(format!("镜像不存在: {}", path.display()));
        return result;
    }
    let ext_ok = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|s| s.eq_ignore_ascii_case("bin") || s.eq_ignore_ascii_case("zip"));
    if !ext_ok {
        result
            .errors
            .push("请选择 .bin 镜像或 .zip 发布包".into());
        return result;
    }

    let (bin_path, zip_member_name) = match extract_zip_image_if_needed(path, cache_dir) {
        Ok(pair) => pair,
        Err(msg) => {
            result.errors.push(msg);
            return result;
        }
    };
    result.resolved_bin_path = bin_path.clone();

    let size = match fs::metadata(&bin_path) {
        Ok(m) => m.len(),
        Err(e) => {
            result.errors.push(format!("无法读取镜像大小: {e}"));
            return result;
        }
    };
    result.size_bytes = size;
    result.size_ok = size == EXPECTED_A15_SIZE;
    result.aligned_4k = size % SPARSE_BLK == 0;
    if !result.size_ok {
        result.errors.push(format!(
            "镜像尺寸 {size} B != nflasha15 期望 {EXPECTED_A15_SIZE} B"
        ));
    }
    if !result.aligned_4k {
        result
            .errors
            .push(format!("镜像尺寸 {size} B 未按 {SPARSE_BLK} B 对齐"));
    }

    match sha256_file(&bin_path) {
        Ok(digest) => {
            result.is_factory_image = is_factory_a15_sha256(&digest);
            result.sha256 = digest;
        }
        Err(e) => {
            result.errors.push(format!("SHA-256 计算失败: {e}"));
        }
    }

    // 核对 SHA256SUMS 清单（ZIP 内或同目录伴随清单）
    let sums_res: Result<(Option<String>, String), String> = if is_zip {
        let name = zip_member_name.unwrap_or_default();
        read_zip_sha256sums(path).map(|t| (t, name))
    } else {
        let name = path
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("")
            .to_string();
        let mut texts = Vec::new();
        let mut total_size = 0u64;
        if let Some(parent) = path.parent() {
            if let Ok(rd) = fs::read_dir(parent) {
                for entry in rd.flatten() {
                    let p = entry.path();
                    if !p.is_file() {
                        continue;
                    }
                    let fname = p.file_name().and_then(|n| n.to_str()).unwrap_or("");
                    if is_sha256sums_name(fname) {
                        if let Ok(m) = fs::metadata(&p) {
                            total_size = total_size.saturating_add(m.len());
                            if total_size > MAX_SUMS_BYTES {
                                result.errors.push("SHA256SUMS 清单过大".into());
                                break;
                            }
                            if let Ok(content) = fs::read_to_string(&p) {
                                texts.push(content);
                            }
                        }
                    }
                }
            }
        }
        Ok((
            if texts.is_empty() {
                None
            } else {
                Some(texts.join("\n"))
            },
            name,
        ))
    };

    match sums_res {
        Ok((Some(text), target_name)) => match parse_sha256sums(&text) {
            Ok(entries) => {
                let source_name = path
                    .file_name()
                    .and_then(|n| n.to_str())
                    .unwrap_or("")
                    .to_ascii_lowercase();
                let expected = entries
                    .get(&target_name.to_ascii_lowercase())
                    .or_else(|| entries.get(&source_name));
                match expected {
                    None => {
                        if is_zip {
                            result
                                .errors
                                .push("ZIP 内 SHA256SUMS 未找到该镜像条目".into());
                        } else {
                            result
                                .warnings
                                .push("同目录 SHA256SUMS 中未找到该镜像条目".into());
                        }
                    }
                    Some(exp) if !result.sha256.is_empty() => {
                        let matched = exp == &result.sha256;
                        result.sha256sums_match = Some(matched);
                        if !matched {
                            result.errors.push(
                                "SHA256SUMS 摘要校验失败（镜像可能被截断或篡改）".into(),
                            );
                        }
                    }
                    _ => {}
                }
            }
            Err(e) => result.errors.push(format!("解析 SHA256SUMS 失败: {e}")),
        },
        Ok((None, _)) => {}
        Err(e) => result.errors.push(format!("读取 SHA256SUMS 失败: {e}")),
    }

    // ext2 超级块与内部文件检查
    let mut head = vec![0u8; SUPERBLOCK_HEAD_BYTES];
    match File::open(&bin_path).and_then(|mut f| {
        let mut total = 0;
        while total < head.len() {
            let n = f.read(&mut head[total..])?;
            if n == 0 {
                break;
            }
            total += n;
        }
        head.truncate(total);
        Ok(())
    }) {
        Ok(()) => {
            let sb = parse_ext2_superblock(&head);
            if !sb.valid_ext2 {
                result.errors.push(format!(
                    "ext2 超级块无效（magic=0x{:04X}，期望 0x{EXT2_MAGIC:04X}）",
                    sb.magic
                ));
            } else if (sb.blocks_count as u64) * (sb.block_size as u64) != size {
                result
                    .errors
                    .push("ext2 超级块声明的容量与镜像尺寸不一致".into());
            } else if sb.state != 1 {
                result
                    .errors
                    .push("ext2 文件系统状态异常（非 clean），请先离线检查镜像".into());
            } else {
                audit_internal_files(&bin_path, &mut result);
            }
            result.superblock = Some(sb);
        }
        Err(e) => result.errors.push(format!("读取镜像头失败: {e}")),
    }

    if !result.sha256.is_empty() {
        if result.is_factory_image {
            result
                .warnings
                .push("检测为原厂镜像（SHA-256 命中已知官方集合）".into());
        } else {
            result
                .warnings
                .push("SHA-256 不在已知原厂集合内（自编译 / Astra 移植镜像属正常）".into());
        }
    }

    result.ready_to_flash = !result.sha256.is_empty() && result.errors.is_empty();
    result
}

/// 任务开始前复核原始镜像并绑定用户看到的 SHA-256。
pub fn require_image(
    path: &Path,
    cache_dir: &Path,
    expected_sha256: &str,
) -> Result<ImageAuditResult, SafetyViolationError> {
    let audit = audit_image(path, cache_dir);
    if !audit.ready_to_flash {
        return Err(SafetyViolationError(format!(
            "{} 体检失败：{}",
            path.file_name().and_then(|n| n.to_str()).unwrap_or("镜像"),
            audit.errors.join("；")
        )));
    }
    if !expected_sha256.trim().is_empty()
        && audit.sha256 != expected_sha256.trim().to_ascii_lowercase()
    {
        return Err(SafetyViolationError(
            "镜像与体检时的 SHA-256 不一致，请重新体检后再操作".into(),
        ));
    }
    Ok(audit)
}

pub fn estimate_write_seconds(transport: &str, byte_count: u64, units: usize) -> f64 {
    let (rate, overhead) = match transport {
        "fastboot" => (FASTBOOT_MBPS, FASTBOOT_SLICE_OVERHEAD_SEC),
        _ => (WIFI_MBPS, WIFI_CHUNK_OVERHEAD_SEC),
    };
    let raw = (byte_count as f64) / (rate * 1024.0 * 1024.0) + (units as f64) * overhead;
    (raw * 100.0).round() / 100.0
}

pub fn changed_chunk_indices(image: &Path, base: &Path, chunk_bytes: usize) -> io::Result<Vec<usize>> {
    let mut left = File::open(image)?;
    let mut right = File::open(base)?;
    let mut lbuf = vec![0u8; chunk_bytes];
    let mut rbuf = vec![0u8; chunk_bytes];
    let mut changed = Vec::new();
    let mut idx = 0usize;
    loop {
        let ln = read_full_or_eof(&mut left, &mut lbuf)?;
        if ln == 0 {
            break;
        }
        let rn = read_full_or_eof(&mut right, &mut rbuf)?;
        if ln != rn || lbuf[..ln] != rbuf[..rn] {
            changed.push(idx);
        }
        idx += 1;
    }
    Ok(changed)
}

fn read_full_or_eof(file: &mut File, buf: &mut [u8]) -> io::Result<usize> {
    let mut total = 0;
    while total < buf.len() {
        let n = file.read(&mut buf[total..])?;
        if n == 0 {
            break;
        }
        total += n;
    }
    Ok(total)
}

pub fn merge_chunk_ranges(indices: &[usize]) -> Vec<(usize, usize)> {
    let mut sorted = indices.to_vec();
    sorted.sort_unstable();
    let mut ranges: Vec<(usize, usize)> = Vec::new();
    for idx in sorted {
        if let Some(last) = ranges.last_mut() {
            if idx == last.1 + 1 {
                last.1 = idx;
                continue;
            }
        }
        ranges.push((idx, idx));
    }
    ranges
}

pub fn compute_diff_preview(
    image_path: &Path,
    base_path: &Path,
    chunk_kb: u32,
    cache_dir: &Path,
) -> Result<DiffPreviewResult, String> {
    if chunk_kb == 0 || (chunk_kb as u64 * 1024) % SPARSE_BLK != 0 {
        return Err(format!("chunk_kb 非法: {chunk_kb}（必须为 4 的正整数倍）"));
    }
    let img_audit = audit_image(image_path, cache_dir);
    if !img_audit.ready_to_flash {
        return Err(format!("目标镜像体检未通过：{}", img_audit.errors.join("；")));
    }
    let base_audit = audit_image(base_path, cache_dir);
    if !base_audit.ready_to_flash {
        return Err(format!("基准镜像体检未通过：{}", base_audit.errors.join("；")));
    }
    let chunk_bytes = (chunk_kb as usize) * 1024;
    safety::assert_valid_image_size(img_audit.size_bytes, chunk_bytes as u64)
        .map_err(|e| e.to_string())?;
    if img_audit.size_bytes != base_audit.size_bytes {
        return Err("目标镜像与基准镜像尺寸不一致".into());
    }

    let changed = changed_chunk_indices(
        &img_audit.resolved_bin_path,
        &base_audit.resolved_bin_path,
        chunk_bytes,
    )
    .map_err(|e| format!("差量比对失败: {e}"))?;

    let image_size = img_audit.size_bytes;
    let total_chunks = ((image_size + chunk_bytes as u64 - 1) / chunk_bytes as u64) as usize;
    let changed_bytes: u64 = changed
        .iter()
        .map(|&i| {
            let off = (i as u64) * (chunk_bytes as u64);
            (chunk_bytes as u64).min(image_size.saturating_sub(off))
        })
        .sum();

    let ranges = merge_chunk_ranges(&changed);
    let mut sparse_slices = 0usize;
    for (s, e) in ranges {
        let start = (s as u64) * (chunk_bytes as u64);
        let end = ((e as u64 + 1) * (chunk_bytes as u64)).min(image_size);
        let len = end - start;
        sparse_slices += ((len + SPARSE_SLICE_BYTES - 1) / SPARSE_SLICE_BYTES).max(1) as usize;
    }

    Ok(DiffPreviewResult {
        image_path: image_path.to_path_buf(),
        base_path: base_path.to_path_buf(),
        image_sha256: img_audit.sha256,
        base_sha256: base_audit.sha256,
        chunk_kb,
        total_chunks,
        changed_chunks: changed.len(),
        changed_bytes,
        sparse_slices,
        est_fastboot_sec: estimate_write_seconds("fastboot", changed_bytes, sparse_slices),
        est_wifi_sec: estimate_write_seconds("wifi", changed_bytes, changed.len()),
    })
}

/// 核查默认 `firmware/backup/` 目录下的原厂救砖备份完整性（只读）。
pub fn inspect_local_backups(work_root: &Path) -> BackupOverview {
    let backup_dir = work_root.join("firmware").join("backup");
    let a15_path = backup_dir.join("nflasha15.bin");
    let a5_path = backup_dir.join("nflasha5.bin");

    let nflasha15 = if a15_path.is_file() {
        let size = fs::metadata(&a15_path).map(|m| m.len()).unwrap_or(0);
        let mut head = vec![0u8; SUPERBLOCK_HEAD_BYTES];
        let head_ok = File::open(&a15_path)
            .and_then(|mut f| f.read_exact(&mut head))
            .is_ok();
        let sb = if head_ok {
            parse_ext2_superblock(&head)
        } else {
            Default::default()
        };
        if size == EXPECTED_A15_SIZE && sb.valid_ext2 {
            let sha = sha256_file(&a15_path).unwrap_or_default();
            let is_factory = is_factory_a15_sha256(&sha);
            BackupFileStatus {
                exists: true,
                valid: is_factory,
                path: a15_path,
                size_bytes: size,
                detail: if is_factory {
                    format!("已确认已知原厂备份 ({}…)", &sha[..12.min(sha.len())])
                } else {
                    format!("300 MiB ext2 存在，但 SHA-256 不在已知原厂集合内 ({}…)", &sha[..12.min(sha.len())])
                },
            }
        } else {
            BackupFileStatus {
                exists: true,
                valid: false,
                path: a15_path,
                size_bytes: size,
                detail: format!("格式或尺寸异常（{size} B）"),
            }
        }
    } else {
        BackupFileStatus {
            exists: false,
            valid: false,
            path: a15_path,
            size_bytes: 0,
            detail: "默认目录未发现 nflasha15.bin".into(),
        }
    };

    let nflasha5 = if a5_path.is_file() {
        let size = fs::metadata(&a5_path).map(|m| m.len()).unwrap_or(0);
        let mut head = [0u8; WBI_HEADER_SIZE];
        let head_ok = File::open(&a5_path)
            .and_then(|mut f| f.read_exact(&mut head))
            .is_ok();
        let has_wbi1 = head_ok && &head[..4] == b"WBI1";
        let valid = size == EXPECTED_A5_SIZE && has_wbi1;
        BackupFileStatus {
            exists: true,
            valid,
            path: a5_path,
            size_bytes: size,
            detail: if valid {
                "60 MiB 完整 WBI1 备份有效".into()
            } else if has_wbi1 {
                format!("含 WBI1 头，但尺寸 {size} B != 60 MiB（仅头部不算完整备份）")
            } else {
                format!("未检测到 WBI1 文件头（{size} B）")
            },
        }
    } else {
        BackupFileStatus {
            exists: false,
            valid: false,
            path: a5_path,
            size_bytes: 0,
            detail: "默认目录未发现 nflasha5.bin".into(),
        }
    };

    let complete_factory_ready = nflasha15.valid && nflasha5.valid;
    BackupOverview {
        backup_dir,
        nflasha15,
        nflasha5,
        complete_factory_ready,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_sha256sums_correctly() {
        let h = "a".repeat(64);
        let text = format!("# comment\n{h} *nflasha15_astra_prod.bin\n");
        let map = parse_sha256sums(&text).unwrap();
        assert_eq!(
            map.get("nflasha15_astra_prod.bin").map(String::as_str),
            Some(h.as_str())
        );
    }

    #[test]
    fn rejects_conflicting_sha256sums() {
        let h1 = "a".repeat(64);
        let h2 = "b".repeat(64);
        let text = format!("{h1}  nflasha15.bin\n{h2}  nflasha15.bin\n");
        assert!(parse_sha256sums(&text).is_err());
    }

    #[test]
    fn estimates_write_seconds_sensibly() {
        let fb = estimate_write_seconds("fastboot", EXPECTED_A15_SIZE, 302);
        let wf = estimate_write_seconds("wifi", EXPECTED_A15_SIZE, 1200);
        assert!(fb > 100.0 && fb < 300.0);
        assert!(wf > 100.0 && wf < 300.0);
    }
}
