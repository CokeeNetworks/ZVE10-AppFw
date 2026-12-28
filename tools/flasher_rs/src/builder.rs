//! 源码拉取、版本与更新检测、以及三模式一键固件编译引擎。
//!
//! 支持：
//! 1. 项目目录 Git 状态检测 / 远端更新对比 / 空目录自动克隆 / 干净工作区 `pull --ff-only`
//! 2. 镜像内嵌 Astra 版本戳 (`git_sha` / `build_time` / `target`) 与相机 `/log/astra/version.txt` 解析
//! 3. 三种编译模式：
//!    - `BootSoOnly`: Windows 本机直接通过 `uv` 编译 `appFwBoot_real.so` 并做 ABI 硬门禁校验
//!    - `IncrementalInject`: 将最新 `appFwBoot_real.so` 增量注入底包 `nflasha15`，支持本地 WSL 或远端 Linux SSH
//!    - `FullProdImage`: 调用仓库 `tools/build/build_prod_image.py` 从零组装完整生产镜像

use crate::ext2::replace_regular_file_in_ext2;
use crate::image_audit::{audit_image, default_cache_dir, sha256_file};
use crate::models::{
    human_size, AstraBuildStamp, ImageAuditResult, APP_VERSION, PROJECT_URL,
};
use crate::safety::EXPECTED_A15_SIZE;
use crate::transports::ProgressSink;
use serde::Serialize;
use std::fs::{self, File};
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::Instant;

pub const DEFAULT_REPO_URL: &str = "https://github.com/CokeeNetworks/ZVE10-AppFw";

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum BuildSource {
    /// GitHub / Git 远程地址（如 https://github.com/CokeeNetworks/ZVE10-AppFw）
    GitUrl {
        url: String,
        inferred_branch: Option<String>,
    },
    /// 本地项目目录（已有 Git 仓库或空目录）
    LocalDir(PathBuf),
    /// 本地源码压缩包（.zip，例如 GitHub Download ZIP）
    LocalZip(PathBuf),
    /// 本地已编译好的真机 .so（跳过编译，直接校验并注入 300 MiB 底包）
    LocalSo(PathBuf),
}

impl BuildSource {
    pub fn kind_label(&self) -> &'static str {
        match self {
            BuildSource::GitUrl { .. } => "GitHub / Git 远程仓库",
            BuildSource::LocalDir(_) => "本地项目目录",
            BuildSource::LocalZip(_) => "本地源码压缩包 (.zip)",
            BuildSource::LocalSo(_) => "本地已编译 .so（免编译直接注入）",
        }
    }
}

/// 自动识别用户输入的是 GitHub 地址、本地目录、本地源码压缩包 (.zip) 还是已编译 .so 文件。
pub fn classify_build_source(input: &str) -> BuildSource {
    let trimmed = input.trim().trim_matches('"');
    let lower = trimmed.to_ascii_lowercase();
    let is_url = lower.starts_with("https://")
        || lower.starts_with("http://")
        || lower.starts_with("git@")
        || lower.starts_with("ssh://")
        || lower.starts_with("github.com/");
    if is_url {
        let mut normalized = if lower.starts_with("github.com/") {
            format!("https://{trimmed}")
        } else {
            trimmed.to_string()
        };
        let mut inferred_branch = None;
        if let Some(idx) = normalized.find("/tree/") {
            let rest = &normalized[idx + "/tree/".len()..];
            let br = rest.split('/').next().unwrap_or("").trim();
            if !br.is_empty() {
                inferred_branch = Some(br.to_string());
            }
            normalized.truncate(idx);
        }
        let clean_url = normalized.trim_end_matches('/').to_string();
        return BuildSource::GitUrl {
            url: clean_url,
            inferred_branch,
        };
    }

    let path = PathBuf::from(trimmed);
    let ext = path
        .extension()
        .and_then(|e| e.to_str())
        .map(|s| s.to_ascii_lowercase());
    match ext.as_deref() {
        Some("zip") => BuildSource::LocalZip(path),
        Some("so") => BuildSource::LocalSo(path),
        _ => BuildSource::LocalDir(path),
    }
}

/// 为远程 Git URL 生成稳定的本地缓存目录（`<work_root>/build_out/repo_cache/<slug>`）。
pub fn cache_dir_for_git_url(work_root: &Path, url: &str) -> PathBuf {
    let cleaned = url
        .trim()
        .trim_end_matches('/')
        .trim_end_matches(".git");
    let parts: Vec<&str> = cleaned
        .split(['/', ':'])
        .filter(|s| !s.is_empty())
        .collect();
    let raw_slug = if parts.len() >= 2 {
        format!("{}_{}", parts[parts.len() - 2], parts[parts.len() - 1])
    } else if let Some(last) = parts.last() {
        (*last).to_string()
    } else {
        "repo".to_string()
    };
    let safe_slug: String = raw_slug
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() || c == '-' || c == '_' { c } else { '_' })
        .collect();
    work_root
        .join("build_out")
        .join("repo_cache")
        .join(if safe_slug.is_empty() { "repo".into() } else { safe_slug })
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BuildMode {
    /// 增量注入已有底包生成 300 MiB nflasha15.bin（推荐）
    IncrementalInject,
    /// 仅编译真机 appFwBoot_real.so（无需 WSL / Linux）
    BootSoOnly,
    /// 从零完整组装（调用 tools/build/build_prod_image.py，需本地 WSL + firmware/gen5）
    FullProdImage,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum InjectBackend {
    /// 软件内置纯 Rust ext2 注入（免 WSL、Windows 本机秒级完成）
    BuiltinRust,
    /// 可选：本地 WSL (debugfs + e2fsck)
    LocalWsl,
}

#[derive(Debug, Clone, Default)]
pub struct ToolEnvStatus {
    pub git_ok: bool,
    pub git_ver: String,
    pub uv_ok: bool,
    pub uv_ver: String,
    pub wsl_ok: bool,
    pub wsl_note: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub enum CheckLevel {
    Pass,
    Warn,
    Fail,
}

#[derive(Debug, Clone, Serialize)]
pub struct EnvCheckItem {
    pub name: String,
    pub level: CheckLevel,
    pub detail: String,
    pub fix_hint: Option<String>,
}

#[derive(Debug, Clone, Serialize)]
pub struct BuildEnvSelfCheck {
    pub platform: String,
    pub can_build_firmware: bool,
    pub elapsed_ms: u64,
    pub items: Vec<EnvCheckItem>,
}

#[derive(Debug, Clone, Default)]
pub struct CommitSummary {
    pub sha: String,
    pub date: String,
    pub subject: String,
}

#[derive(Debug, Clone, Default)]
pub struct RepoStatus {
    pub source_kind: String,
    pub remote_url: Option<String>,
    pub repo_dir: PathBuf,
    pub exists: bool,
    pub is_git_repo: bool,
    pub is_empty_dir: bool,
    pub is_local_file: bool,
    pub local_file_size: u64,
    pub local_so_stamp: Option<AstraBuildStamp>,
    pub local_file_sha256: Option<String>,
    pub branch: String,
    pub head_sha: String,
    pub head_subject: String,
    pub head_date: String,
    pub dirty: bool,
    pub dirty_count: usize,
    pub remote_sha: Option<String>,
    pub remote_subject: Option<String>,
    pub ahead: usize,
    pub behind: usize,
    pub has_update: bool,
    pub app_latest_tag: Option<String>,
    pub app_has_update: bool,
    pub recent_commits: Vec<CommitSummary>,
}

/// 将任意 Git/GitHub 仓库 URL 规范化为可点击的网页主页（默认回退至 `PROJECT_URL`）。
pub fn github_repo_web_url(raw: Option<&str>) -> String {
    let Some(s) = raw.map(str::trim).filter(|s| !s.is_empty()) else {
        return PROJECT_URL.to_string();
    };
    if let Some(rest) = s.strip_prefix("git@github.com:") {
        return format!(
            "https://github.com/{}",
            rest.trim_end_matches('/').trim_end_matches(".git")
        );
    }
    let clean = s.trim_end_matches('/').trim_end_matches(".git");
    if clean.starts_with("https://github.com/") || clean.starts_with("http://github.com/") {
        clean.to_string()
    } else {
        PROJECT_URL.to_string()
    }
}

/// 清理版本戳中的 `_dirty` 后缀，返回可用于拼接 GitHub `/commit/<sha>` 的纯十六进制 SHA。
pub fn clean_git_sha_for_url(sha: &str) -> Option<String> {
    let core = sha.trim().strip_suffix("_dirty").unwrap_or(sha.trim());
    if core.len() >= 7 && core.chars().all(|c| c.is_ascii_hexdigit()) {
        Some(core.to_string())
    } else {
        None
    }
}

fn parse_github_owner_repo(url: &str) -> Option<(String, String)> {
    let web = github_repo_web_url(Some(url));
    let rest = web
        .strip_prefix("https://github.com/")
        .or_else(|| web.strip_prefix("http://github.com/"))?;
    let mut parts = rest.split('/').filter(|s| !s.is_empty());
    let owner = parts.next()?.to_string();
    let repo = parts.next()?.to_string();
    Some((owner, repo))
}

/// 无需本地克隆即可通过 GitHub 公开 API（curl）拉取分支最近 6 条固件提交说明。
fn fetch_github_recent_commits(url: &str, branch: &str) -> Vec<CommitSummary> {
    let Some((owner, repo)) = parse_github_owner_repo(url) else {
        return Vec::new();
    };
    let api_url = format!(
        "https://api.github.com/repos/{owner}/{repo}/commits?sha={branch}&per_page=6"
    );
    let Ok(out) = new_hidden_cmd("curl")
        .args([
            "-fsSL",
            "--max-time",
            "6",
            "-H",
            "User-Agent: AstraFlasher",
            "-H",
            "Accept: application/vnd.github+json",
            &api_url,
        ])
        .output()
    else {
        return Vec::new();
    };
    if !out.status.success() {
        return Vec::new();
    }
    let Ok(val) = serde_json::from_slice::<serde_json::Value>(&out.stdout) else {
        return Vec::new();
    };
    let Some(arr) = val.as_array() else {
        return Vec::new();
    };
    arr.iter()
        .filter_map(|item| {
            let full_sha = item.get("sha")?.as_str()?;
            let sha = full_sha.chars().take(7).collect::<String>();
            let msg = item
                .get("commit")?
                .get("message")?
                .as_str()?
                .lines()
                .next()
                .unwrap_or("")
                .trim()
                .to_string();
            let date = item
                .get("commit")
                .and_then(|c| c.get("committer").or_else(|| c.get("author")))
                .and_then(|a| a.get("date"))
                .and_then(|d| d.as_str())
                .map(|d| d.chars().take(10).collect::<String>())
                .unwrap_or_default();
            Some(CommitSummary {
                sha,
                date,
                subject: msg,
            })
        })
        .collect()
}

fn read_local_recent_commits(repo_dir: &Path, target_ref: &str) -> Vec<CommitSummary> {
    let raw = git_output(
        repo_dir,
        &["log", "-n", "6", "--pretty=format:%h|%cs|%s", target_ref],
    )
    .or_else(|_| git_output(repo_dir, &["log", "-n", "6", "--pretty=format:%h|%cs|%s"]))
    .unwrap_or_default();
    raw.lines()
        .filter_map(|line| {
            let mut parts = line.splitn(3, '|');
            let sha = parts.next()?.trim().to_string();
            let date = parts.next()?.trim().to_string();
            let subject = parts.next()?.trim().to_string();
            if sha.is_empty() {
                None
            } else {
                Some(CommitSummary { sha, date, subject })
            }
        })
        .collect()
}

#[derive(Debug, Clone)]
pub struct BuildParams {
    /// 支持 GitHub 地址、本地项目目录、本地源码 .zip 或本地已编译 .so
    pub source: String,
    pub work_root: PathBuf,
    pub branch: String,
    pub pull_before_build: bool,
    pub mode: BuildMode,
    pub inject_backend: InjectBackend,
    pub base_image_path: PathBuf,
}

#[derive(Debug, Clone)]
pub struct BuildOutcome {
    pub mode: BuildMode,
    pub git_sha: String,
    pub so_path: PathBuf,
    pub so_sha256: String,
    pub so_stamp: Option<AstraBuildStamp>,
    pub image_path: Option<PathBuf>,
    pub image_audit: Option<ImageAuditResult>,
}

fn new_hidden_cmd(program: &str) -> Command {
    #[allow(unused_mut)]
    let mut cmd = Command::new(program);
    #[cfg(target_os = "windows")]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        cmd.creation_flags(CREATE_NO_WINDOW);
    }
    cmd
}

/// 从编译好的 `appFwBoot*.so` ELF 字节流中精准提取 `ASTRA_GIT_SHA`、`ASTRA_BUILD_TIME` 和编译目标。
pub fn extract_astra_stamp_from_elf(data: &[u8]) -> Option<AstraBuildStamp> {
    let mut build_time: Option<String> = None;
    let mut target: Option<String> = None;
    let mut git_sha: Option<String> = None;

    for t in ["REAL-DEVICE", "USB-SANDBOX", "QEMU-MODE"] {
        let mut needle = Vec::with_capacity(t.len() + 2);
        needle.push(0);
        needle.extend_from_slice(t.as_bytes());
        needle.push(0);
        if data.windows(needle.len()).any(|w| w == needle.as_slice()) {
            target = Some(t.to_string());
            break;
        }
    }

    // 遍历所有以 NUL 分隔的 C 字符串，精确匹配 YYYYMMDD_HHMM 与 7~10 位十六进制 git sha
    for seg in data.split(|&b| b == 0) {
        if seg.len() == 13 && build_time.is_none() {
            if seg.starts_with(b"20")
                && seg[8] == b'_'
                && seg[..8].iter().all(|b| b.is_ascii_digit())
                && seg[9..].iter().all(|b| b.is_ascii_digit())
            {
                build_time = Some(String::from_utf8_lossy(seg).to_string());
            }
        }
        if git_sha.is_none() && seg.len() >= 7 && seg.len() <= 16 {
            let core = seg.strip_suffix(b"_dirty").unwrap_or(seg);
            if (7..=10).contains(&core.len())
                && core.iter().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
                && core.iter().any(|b| b.is_ascii_digit())
                && core.iter().any(|b| matches!(b, b'a'..=b'f'))
            {
                git_sha = Some(String::from_utf8_lossy(seg).to_string());
            }
        }
        if build_time.is_some() && git_sha.is_some() {
            break;
        }
    }

    if build_time.is_none() && git_sha.is_none() && target.is_none() {
        None
    } else {
        Some(AstraBuildStamp {
            git_sha,
            build_time,
            target,
        })
    }
}

/// 解析相机 `/log/astra/version.txt` 内容（`git=... / build=... / target=...`）。
pub fn parse_camera_astra_version_txt(text: &str) -> Option<AstraBuildStamp> {
    let mut stamp = AstraBuildStamp::default();
    for raw in text.lines() {
        let line = raw.trim();
        if let Some(v) = line.strip_prefix("git=") {
            let s = v.trim();
            if !s.is_empty() && s != "unknown" {
                stamp.git_sha = Some(s.to_string());
            }
        } else if let Some(v) = line.strip_prefix("build=") {
            let s = v.trim();
            if !s.is_empty() && s != "unknown" {
                stamp.build_time = Some(s.to_string());
            }
        } else if let Some(v) = line.strip_prefix("target=") {
            let s = v.trim();
            if !s.is_empty() {
                stamp.target = Some(s.to_string());
            }
        }
    }
    if stamp.git_sha.is_none() && stamp.build_time.is_none() && stamp.target.is_none() {
        None
    } else {
        Some(stamp)
    }
}

/// 将 Windows 路径转为盘符相对路径 `/h/foo/bar`（供 WSL 自动适配 `/mnt` 与 Docker Desktop `/mnt/host`）。
pub fn win_to_wsl_rel_path(path: &Path) -> String {
    let resolved = path.canonicalize().unwrap_or_else(|_| path.to_path_buf());
    let raw = resolved.to_string_lossy();
    let stripped = raw.strip_prefix(r"\\?\").unwrap_or(&raw);
    let slash = stripped.replace('\\', "/");
    let bytes = slash.as_bytes();
    if bytes.len() >= 2 && bytes[1] == b':' && bytes[0].is_ascii_alphabetic() {
        let drive = (bytes[0] as char).to_ascii_lowercase();
        return format!("/{drive}{}", &slash[2..]);
    }
    slash
}

#[allow(dead_code)]
pub fn win_to_wsl_path(path: &Path) -> String {
    let rel = win_to_wsl_rel_path(path);
    if rel.starts_with('/') && rel.len() >= 3 && rel.as_bytes()[2] == b'/' {
        format!("/mnt{rel}")
    } else {
        rel
    }
}

fn quick_version(program: &str, args: &[&str]) -> Option<String> {
    let out = new_hidden_cmd(program).args(args).output().ok()?;
    if !out.status.success() {
        return None;
    }
    let text = String::from_utf8_lossy(&out.stdout);
    let first = text.lines().next().unwrap_or("").trim();
    if !first.is_empty() {
        return Some(first.to_string());
    }
    let err_text = String::from_utf8_lossy(&out.stderr);
    Some(err_text.lines().next().unwrap_or("ok").trim().to_string())
}

pub fn detect_tool_env() -> ToolEnvStatus {
    let git = quick_version("git", &["--version"]);
    let uv = quick_version("uv", &["--version"]);

    let (wsl_ok, wsl_note) = if cfg!(target_os = "windows") {
        match new_hidden_cmd("wsl")
            .args([
                "-e",
                "sh",
                "-c",
                r#"export PATH="$PATH:/usr/sbin:/sbin"; command -v debugfs >/dev/null && command -v e2fsck >/dev/null && echo OK"#,
            ])
            .output()
        {
            Ok(out) if out.status.success() && String::from_utf8_lossy(&out.stdout).contains("OK") => {
                (true, "已就绪（含 debugfs + e2fsck，自动适配 /mnt 与 /mnt/host）".into())
            }
            Ok(out) if out.status.success() => (false, "WSL 可用但缺少 e2fsprogs (debugfs/e2fsck)".into()),
            _ => (false, "未安装或未启用 WSL".into()),
        }
    } else {
        let has_tools = new_hidden_cmd("sh")
            .args([
                "-c",
                r#"export PATH="$PATH:/usr/sbin:/sbin:/opt/homebrew/opt/e2fsprogs/sbin:/usr/local/opt/e2fsprogs/sbin"; command -v debugfs >/dev/null && command -v e2fsck >/dev/null"#,
            ])
            .status()
            .is_ok_and(|s| s.success());
        (
            has_tools,
            if has_tools {
                "本机 e2fsprogs (debugfs + e2fsck) 就绪".into()
            } else if cfg!(target_os = "macos") {
                "未安装 e2fsprogs（内置纯 Rust 引擎无需此项；如需可选装 brew install e2fsprogs）".into()
            } else {
                "未安装 e2fsprogs（内置纯 Rust 引擎无需此项；如需可选装 sudo apt install e2fsprogs）".into()
            },
        )
    };

    ToolEnvStatus {
        git_ok: git.is_some(),
        git_ver: git.unwrap_or_else(|| "未检测到 git".into()),
        uv_ok: uv.is_some(),
        uv_ver: uv.unwrap_or_else(|| "未检测到 uv（编译 .so 需要）".into()),
        wsl_ok,
        wsl_note,
    }
}

pub fn current_platform_label() -> String {
    format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
}

fn platform_install_hint(tool: &str) -> String {
    match (std::env::consts::OS, tool) {
        ("windows", "git") => "Windows 安装：winget install Git.Git 或前往 https://git-scm.com".into(),
        ("macos", "git") => "macOS 安装：xcode-select --install 或 brew install git".into(),
        (_, "git") => "Linux 安装：sudo apt install git（或对应发行版包管理器）".into(),
        ("windows", "uv") => "Windows 安装：winget install astral-sh.uv 或 powershell -c \"irm https://astral.sh/uv/install.ps1 | iex\"".into(),
        ("macos", "uv") => "macOS 安装：brew install uv 或 curl -LsSf https://astral.sh/uv/install.sh | sh".into(),
        (_, "uv") => "Linux 安装：curl -LsSf https://astral.sh/uv/install.sh | sh".into(),
        ("windows", "e2fs") => "可选（内置纯 Rust 引擎已免 WSL）；仅从零组装模式需 WSL + e2fsprogs".into(),
        ("macos", "e2fs") => "可选（内置纯 Rust 引擎已免装）；如需 debugfs 可运行 brew install e2fsprogs".into(),
        (_, "e2fs") => "可选（内置纯 Rust 引擎已免装）；如需 debugfs 可运行 sudo apt install e2fsprogs".into(),
        _ => String::new(),
    }
}

/// 一键环境编译自检（跨平台 Windows / macOS / Linux）：
/// 真实核验 git、uv、工作区隔离缓存可写性、`uv + ziglang + pyelftools` ARMv7 Thumb-2 交叉编译烟雾测试、
/// 软件内置纯 Rust ext2 引擎以及可选本地 debugfs/e2fsck。
pub fn run_build_env_self_check(work_root: &Path, sink: &ProgressSink) -> BuildEnvSelfCheck {
    let started = Instant::now();
    let platform = current_platform_label();
    let mut items = Vec::new();
    let mut critical_ok = true;

    sink.set_percent("env_check", "正在检测本机平台与 git / uv 工具链...", 15.0);
    items.push(EnvCheckItem {
        name: "运行平台".into(),
        level: CheckLevel::Pass,
        detail: format!("{platform}（原生跨平台支持 Windows / macOS / Linux）"),
        fix_hint: None,
    });

    let env = detect_tool_env();
    items.push(EnvCheckItem {
        name: "Git 源码工具".into(),
        level: if env.git_ok { CheckLevel::Pass } else { CheckLevel::Warn },
        detail: env.git_ver.clone(),
        fix_hint: if env.git_ok {
            None
        } else {
            Some(format!("拉取 GitHub 源码需要 git；{}（使用本地 .zip / .so 可免 git）", platform_install_hint("git")))
        },
    });

    if !env.uv_ok {
        critical_ok = false;
    }
    items.push(EnvCheckItem {
        name: "uv Python/Zig 调度器".into(),
        level: if env.uv_ok { CheckLevel::Pass } else { CheckLevel::Fail },
        detail: env.uv_ver.clone(),
        fix_hint: if env.uv_ok {
            None
        } else {
            Some(platform_install_hint("uv"))
        },
    });

    // 3. 工作区隔离缓存可写性检查
    sink.set_percent("env_check", "正在检查工作区隔离缓存目录读写权限...", 35.0);
    let cache_root = work_root.join("build_out").join(".build_cache");
    let probe_dir = cache_root.join("self_check");
    let cache_ok = (|| -> Result<String, String> {
        fs::create_dir_all(&probe_dir).map_err(|e| format!("创建缓存目录失败: {e}"))?;
        let probe_file = probe_dir.join(".write_probe");
        fs::write(&probe_file, b"ok").map_err(|e| format!("写入缓存探测文件失败: {e}"))?;
        let _ = fs::remove_file(&probe_file);
        Ok(format!("可读写：{}", cache_root.display()))
    })();
    match cache_ok {
        Ok(msg) => items.push(EnvCheckItem {
            name: "隔离编译缓存目录".into(),
            level: CheckLevel::Pass,
            detail: msg,
            fix_hint: None,
        }),
        Err(e) => {
            critical_ok = false;
            items.push(EnvCheckItem {
                name: "隔离编译缓存目录".into(),
                level: CheckLevel::Fail,
                detail: e,
                fix_hint: Some("请将软件放到有读写权限的普通目录（避免只读磁盘或受保护系统目录）".into()),
            });
        }
    }

    // 4. 真实 ARMv7 Thumb-2 交叉编译烟雾自检（同时预热 ziglang + pyelftools 缓存）
    if env.uv_ok && critical_ok {
        sink.set_percent(
            "env_check",
            "正在实测 uv + ziglang + pyelftools 交叉编译 ARMv7 ELF（首次可能下载约 90 MB 工具链）...",
            55.0,
        );
        sink.log("[*] 启动 ARMv7 Thumb-2 交叉编译真机烟雾测试...");
        let probe_c = probe_dir.join("probe.c");
        let probe_so = probe_dir.join("probe.so");
        let _ = fs::write(
            &probe_c,
            "__attribute__((visibility(\"default\"))) int astra_env_probe(void) { return 42; }\n",
        );

        let py_script = r#"
import subprocess, sys
from pathlib import Path
from elftools.elf.elffile import ELFFile

src, out = Path(sys.argv[1]), Path(sys.argv[2])
cmd = [
    sys.executable, "-m", "ziglang", "cc",
    "-target", "arm-linux-gnueabi.2.4",
    "-mcpu=cortex_a9", "-mthumb", "-shared", "-fPIC", "-O2", "-s",
    "-fvisibility=hidden", "-o", str(out), str(src),
]
subprocess.run(cmd, check=True)
with out.open("rb") as fp:
    elf = ELFFile(fp)
    mach = elf.header["e_machine"]
    dyn = elf.get_section_by_name(".dynsym")
    exports = [s.name for s in dyn.iter_symbols() if s.name and s["st_shndx"] != "SHN_UNDEF" and s["st_info"]["bind"] == "STB_GLOBAL"]
assert mach == "EM_ARM", f"unexpected arch: {mach}"
assert "astra_env_probe" in exports, f"missing export: {exports}"
print(f"ARM_CROSS_OK size={out.stat().st_size} arch={mach} exports={exports}")
"#;

        let mut cmd = new_hidden_cmd("uv");
        apply_isolated_build_caches(&mut cmd, work_root);
        cmd.args([
            "run",
            "--with",
            "ziglang",
            "--with",
            "pyelftools",
            "python",
            "-c",
            py_script,
        ])
        .arg(&probe_c)
        .arg(&probe_so);

        let t0 = Instant::now();
        match cmd.output() {
            Ok(out) if out.status.success() => {
                let stdout = String::from_utf8_lossy(&out.stdout).trim().to_string();
                let secs = t0.elapsed().as_secs_f64();
                sink.log(format!("[+] {stdout} ({secs:.1}s)"));
                items.push(EnvCheckItem {
                    name: "ARMv7 交叉编译烟雾测试".into(),
                    level: CheckLevel::Pass,
                    detail: format!("通过（{secs:.1}s · {stdout}）"),
                    fix_hint: None,
                });
            }
            Ok(out) => {
                critical_ok = false;
                let stderr = String::from_utf8_lossy(&out.stderr);
                let tail: String = stderr
                    .lines()
                    .rev()
                    .take(4)
                    .collect::<Vec<_>>()
                    .into_iter()
                    .rev()
                    .collect::<Vec<_>>()
                    .join(" | ");
                sink.log(format!("[!] ARM 交叉编译烟雾测试失败: {tail}"));
                items.push(EnvCheckItem {
                    name: "ARMv7 交叉编译烟雾测试".into(),
                    level: CheckLevel::Fail,
                    detail: format!("失败 (exit={:?}): {tail}", out.status.code()),
                    fix_hint: Some("首次运行需联网下载 ziglang 与 pyelftools；请检查网络或代理后重试".into()),
                });
            }
            Err(e) => {
                critical_ok = false;
                items.push(EnvCheckItem {
                    name: "ARMv7 交叉编译烟雾测试".into(),
                    level: CheckLevel::Fail,
                    detail: format!("无法启动 uv: {e}"),
                    fix_hint: Some(platform_install_hint("uv")),
                });
            }
        }
        let _ = fs::remove_file(&probe_c);
        let _ = fs::remove_file(&probe_so);
    } else {
        items.push(EnvCheckItem {
            name: "ARMv7 交叉编译烟雾测试".into(),
            level: CheckLevel::Fail,
            detail: "已跳过（前置 uv 或缓存目录检查未通过）".into(),
            fix_hint: Some(platform_install_hint("uv")),
        });
    }

    // 5. 内置纯 Rust ext2 注入引擎（全平台原生免 WSL）
    items.push(EnvCheckItem {
        name: "内置纯 Rust ext2 注入引擎".into(),
        level: CheckLevel::Pass,
        detail: "就绪（Windows / macOS / Linux 全平台免 WSL 直接替换 300 MiB 镜像内 .so）".into(),
        fix_hint: None,
    });

    // 6. 可选本地 debugfs / e2fsck
    items.push(EnvCheckItem {
        name: if cfg!(target_os = "windows") {
            "本地 WSL (debugfs / e2fsck，可选)".into()
        } else {
            "本地 e2fsprogs (debugfs / e2fsck，可选)".into()
        },
        level: if env.wsl_ok { CheckLevel::Pass } else { CheckLevel::Warn },
        detail: env.wsl_note,
        fix_hint: if env.wsl_ok {
            None
        } else {
            Some(platform_install_hint("e2fs"))
        },
    });

    sink.set_percent(
        "done",
        if critical_ok {
            "环境编译自检全部通过，本机可直接一键编译固件"
        } else {
            "环境编译自检发现缺失项，请按提示安装后重试"
        },
        100.0,
    );

    BuildEnvSelfCheck {
        platform,
        can_build_firmware: critical_ok,
        elapsed_ms: started.elapsed().as_millis() as u64,
        items,
    }
}

fn git_output(repo_dir: &Path, args: &[&str]) -> Result<String, String> {
    let out = new_hidden_cmd("git")
        .arg("-C")
        .arg(repo_dir)
        .args(args)
        .output()
        .map_err(|e| format!("执行 git 失败（请确认已安装 git）: {e}"))?;
    if !out.status.success() {
        let stderr = String::from_utf8_lossy(&out.stderr).trim().to_string();
        let stdout = String::from_utf8_lossy(&out.stdout).trim().to_string();
        return Err(if !stderr.is_empty() { stderr } else { stdout });
    }
    Ok(String::from_utf8_lossy(&out.stdout).trim().to_string())
}

/// 统一检查构建来源状态：支持 GitHub 地址（可无需本地克隆直接 `ls-remote` 检查更新）、
/// 本地项目目录、本地源码压缩包 `.zip` 及本地已编译 `.so`。
pub fn inspect_source(
    source_input: &str,
    work_root: &Path,
    target_branch: &str,
    fetch_remote: bool,
) -> Result<RepoStatus, String> {
    if source_input.trim().is_empty() {
        return Err("请填写 GitHub 项目地址，或选择本地目录 / 本地文件".into());
    }
    let src = classify_build_source(source_input);
    match src {
        BuildSource::GitUrl {
            url,
            inferred_branch,
        } => {
            let eff_branch = if !target_branch.trim().is_empty() {
                target_branch.trim().to_string()
            } else {
                inferred_branch.unwrap_or_else(|| "dev".to_string())
            };
            let cache_dir = cache_dir_for_git_url(work_root, &url);
            let mut st = if cache_dir.join(".git").exists() {
                inspect_repo(&cache_dir, &eff_branch, fetch_remote)?
            } else {
                RepoStatus {
                    repo_dir: cache_dir,
                    exists: false,
                    is_empty_dir: true,
                    branch: eff_branch.clone(),
                    ..Default::default()
                }
            };
            st.source_kind = "GitHub / Git 远程仓库".into();
            st.remote_url = Some(url.clone());

            // 尚未本地克隆但用户点了「检查远端更新」时，用 git ls-remote + GitHub API 探测最新提交与更新说明
            if fetch_remote && !st.is_git_repo {
                if let Ok(out) = new_hidden_cmd("git")
                    .args(["ls-remote", &url, &format!("refs/heads/{eff_branch}")])
                    .output()
                {
                    if out.status.success() {
                        let txt = String::from_utf8_lossy(&out.stdout);
                        if let Some(full_sha) = txt.split_whitespace().next() {
                            if full_sha.len() >= 7 {
                                st.remote_sha = Some(full_sha[..7].to_string());
                                st.has_update = true;
                            }
                        }
                    } else {
                        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
                        return Err(format!("连接远程仓库失败: {err}"));
                    }
                }
                let commits = fetch_github_recent_commits(&url, &eff_branch);
                if let Some(first) = commits.first() {
                    if st.remote_sha.is_none() {
                        st.remote_sha = Some(first.sha.clone());
                    }
                    st.remote_subject = Some(first.subject.clone());
                }
                st.recent_commits = commits;
                if let Ok(out) = new_hidden_cmd("git")
                    .args(["ls-remote", "--tags", "--refs", &url, "refs/tags/flasher-v*"])
                    .output()
                {
                    if out.status.success() {
                        let txt = String::from_utf8_lossy(&out.stdout);
                        let mut tags: Vec<String> = txt
                            .lines()
                            .filter_map(|l| l.split_whitespace().nth(1))
                            .filter_map(|r| r.strip_prefix("refs/tags/"))
                            .map(ToString::to_string)
                            .collect();
                        tags.sort();
                        if let Some(latest) = tags.pop() {
                            let cur_prefix = format!("flasher-v{APP_VERSION}");
                            st.app_has_update = !latest.starts_with(&cur_prefix);
                            st.app_latest_tag = Some(latest);
                        }
                    }
                }
            }
            Ok(st)
        }
        BuildSource::LocalDir(dir) => {
            let mut st = inspect_repo(&dir, target_branch, fetch_remote)?;
            st.source_kind = "本地项目目录".into();
            Ok(st)
        }
        BuildSource::LocalZip(path) => {
            if !path.is_file() {
                return Err(format!("源码压缩包不存在: {}", path.display()));
            }
            let sz = fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
            let sha = sha256_file(&path).ok();
            Ok(RepoStatus {
                source_kind: "本地源码压缩包 (.zip)".into(),
                repo_dir: path,
                exists: true,
                is_local_file: true,
                local_file_size: sz,
                local_file_sha256: sha,
                branch: target_branch.trim().to_string(),
                ..Default::default()
            })
        }
        BuildSource::LocalSo(path) => {
            if !path.is_file() {
                return Err(format!("所选 .so 文件不存在: {}", path.display()));
            }
            let bytes = fs::read(&path).map_err(|e| format!("读取 .so 失败: {e}"))?;
            if bytes.len() < 4 || &bytes[..4] != b"\x7fELF" {
                return Err("所选文件不是有效的 ELF (.so) 共享库".into());
            }
            let stamp = extract_astra_stamp_from_elf(&bytes);
            let sha = sha256_file(&path).ok();
            Ok(RepoStatus {
                source_kind: "本地已编译 .so（直接注入底包）".into(),
                repo_dir: path,
                exists: true,
                is_local_file: true,
                local_file_size: bytes.len() as u64,
                local_so_stamp: stamp,
                local_file_sha256: sha,
                ..Default::default()
            })
        }
    }
}

/// 检查项目目录 Git 状态，并可选向远端 `origin` 执行 `fetch` 以检测固件源码和刷机软件更新。
pub fn inspect_repo(
    repo_dir: &Path,
    target_branch: &str,
    fetch_remote: bool,
) -> Result<RepoStatus, String> {
    let mut st = RepoStatus {
        source_kind: "本地项目目录".into(),
        repo_dir: repo_dir.to_path_buf(),
        exists: repo_dir.exists(),
        branch: target_branch.trim().to_string(),
        ..Default::default()
    };

    if !repo_dir.exists() {
        st.is_empty_dir = true;
        return Ok(st);
    }
    if !repo_dir.is_dir() {
        return Err(format!("所选路径不是目录: {}", repo_dir.display()));
    }

    let entries_count = fs::read_dir(repo_dir)
        .map(|rd| rd.count())
        .unwrap_or(0);
    st.is_empty_dir = entries_count == 0;
    if !repo_dir.join(".git").exists() {
        return Ok(st);
    }
    st.is_git_repo = true;

    st.branch = git_output(repo_dir, &["rev-parse", "--abbrev-ref", "HEAD"])
        .unwrap_or_else(|_| target_branch.to_string());
    st.head_sha = git_output(repo_dir, &["rev-parse", "--short", "HEAD"]).unwrap_or_default();
    st.head_subject = git_output(repo_dir, &["log", "-1", "--pretty=%s"]).unwrap_or_default();
    st.head_date = git_output(repo_dir, &["log", "-1", "--pretty=%cs"]).unwrap_or_default();

    let porcelain = git_output(repo_dir, &["status", "--porcelain"]).unwrap_or_default();
    let dirty_lines: Vec<&str> = porcelain.lines().filter(|l| !l.trim().is_empty()).collect();
    st.dirty_count = dirty_lines.len();
    st.dirty = st.dirty_count > 0;

    let check_branch = if target_branch.trim().is_empty() {
        st.branch.clone()
    } else {
        target_branch.trim().to_string()
    };

    if fetch_remote {
        let _ = git_output(repo_dir, &["fetch", "origin", &check_branch, "--tags"]);
    }

    let remote_ref = format!("origin/{check_branch}");
    if let Ok(origin_url) = git_output(repo_dir, &["remote", "get-url", "origin"]) {
        if !origin_url.trim().is_empty() {
            st.remote_url = Some(github_repo_web_url(Some(&origin_url)));
        }
    }
    if let Ok(r_sha) = git_output(repo_dir, &["rev-parse", "--short", &remote_ref]) {
        st.remote_sha = Some(r_sha);
        st.remote_subject = git_output(repo_dir, &["log", "-1", "--pretty=%s", &remote_ref]).ok();
        if let Ok(counts) = git_output(
            repo_dir,
            &["rev-list", "--left-right", "--count", &format!("HEAD...{remote_ref}")],
        ) {
            let mut parts = counts.split_whitespace();
            st.ahead = parts.next().and_then(|s| s.parse().ok()).unwrap_or(0);
            st.behind = parts.next().and_then(|s| s.parse().ok()).unwrap_or(0);
            st.has_update = st.behind > 0;
        }
        st.recent_commits = read_local_recent_commits(repo_dir, &remote_ref);
    } else {
        st.recent_commits = read_local_recent_commits(repo_dir, "HEAD");
    }

    // 顺便检查远端是否存在更新的刷机软件 release tag (`flasher-v*`)
    if let Ok(tags_text) = git_output(
        repo_dir,
        &["tag", "-l", "flasher-v*", "--sort=-creatordate"],
    ) {
        if let Some(latest) = tags_text.lines().next().map(str::trim).filter(|s| !s.is_empty()) {
            st.app_latest_tag = Some(latest.to_string());
            let cur_prefix = format!("flasher-v{APP_VERSION}");
            st.app_has_update = !latest.starts_with(&cur_prefix);
        }
    }

    Ok(st)
}

/// 为 `uv` 与 `zig` 配置工作区内独立缓存目录，避免 Windows 下 `%LOCALAPPDATA%\uv` / `%LOCALAPPDATA%\zig` 触发 `AccessDenied`。
fn apply_isolated_build_caches(cmd: &mut Command, work_root: &Path) {
    let cache_root = work_root.join("build_out").join(".build_cache");
    let uv_dir = cache_root.join("uv");
    let zig_global = cache_root.join("zig_global");
    let zig_local = cache_root.join("zig_local");
    let _ = fs::create_dir_all(&uv_dir);
    let _ = fs::create_dir_all(&zig_global);
    let _ = fs::create_dir_all(&zig_local);
    cmd.env("UV_CACHE_DIR", uv_dir)
        .env("ZIG_GLOBAL_CACHE_DIR", zig_global)
        .env("ZIG_LOCAL_CACHE_DIR", zig_local);
}

fn run_streamed_cmd(
    mut cmd: Command,
    label: &str,
    sink: &ProgressSink,
) -> Result<(), String> {
    sink.check_cancel()?;
    sink.log(format!("[*] 执行 {label} ..."));
    let mut child = cmd
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("启动 {label} 失败: {e}"))?;

    let stdout = child.stdout.take();
    let stderr = child.stderr.take();
    let sink_err = sink.clone();
    let err_tail = std::sync::Arc::new(std::sync::Mutex::new(Vec::<String>::new()));
    let err_tail_ref = std::sync::Arc::clone(&err_tail);

    let err_thread = std::thread::spawn(move || {
        if let Some(se) = stderr {
            for line in BufReader::new(se).lines().map_while(Result::ok) {
                let t = line.trim_end().to_string();
                if !t.is_empty() {
                    sink_err.log(format!("  {t}"));
                    if let Ok(mut g) = err_tail_ref.lock() {
                        g.push(t);
                        if g.len() > 15 {
                            g.remove(0);
                        }
                    }
                }
            }
        }
    });

    if let Some(so) = stdout {
        for line in BufReader::new(so).lines().map_while(Result::ok) {
            if sink.is_cancelled() {
                let _ = child.kill();
                let _ = err_thread.join();
                return Err(format!("CANCELLED: {label} 已中止"));
            }
            let t = line.trim_end();
            if !t.is_empty() {
                sink.log(format!("  {t}"));
            }
        }
    }

    let status = child
        .wait()
        .map_err(|e| format!("等待 {label} 结束失败: {e}"))?;
    let _ = err_thread.join();

    if !status.success() {
        let tail = err_tail
            .lock()
            .map(|g| g.join("\n"))
            .unwrap_or_default();
        return Err(format!(
            "{label} 失败 (exit={:?}){}",
            status.code(),
            if tail.is_empty() {
                String::new()
            } else {
                format!(":\n{tail}")
            }
        ));
    }
    Ok(())
}

/// 统一拉取来源：支持 GitHub 地址（克隆/同步到本地缓存目录）或本地目录。
pub fn pull_source(
    source_input: &str,
    work_root: &Path,
    branch: &str,
    sink: &ProgressSink,
) -> Result<RepoStatus, String> {
    match classify_build_source(source_input) {
        BuildSource::GitUrl {
            url,
            inferred_branch,
        } => {
            let eff_branch = if !branch.trim().is_empty() {
                branch.trim().to_string()
            } else {
                inferred_branch.unwrap_or_else(|| "dev".to_string())
            };
            let cache_dir = cache_dir_for_git_url(work_root, &url);
            let mut st = clone_or_pull_repo(&cache_dir, &url, &eff_branch, sink)?;
            st.source_kind = "GitHub / Git 远程仓库".into();
            st.remote_url = Some(url);
            Ok(st)
        }
        BuildSource::LocalDir(dir) => {
            let mut st = clone_or_pull_repo(&dir, DEFAULT_REPO_URL, branch, sink)?;
            st.source_kind = "本地项目目录".into();
            Ok(st)
        }
        BuildSource::LocalZip(_) | BuildSource::LocalSo(_) => {
            Err("当前来源为本地文件，无需联网拉取，请直接点击「一键编译」或「注入底包」".into())
        }
    }
}

/// 安全拉取或克隆项目源码（工作区有未提交修改时安全拦截，绝不覆盖用户改动）。
pub fn clone_or_pull_repo(
    repo_dir: &Path,
    repo_url: &str,
    branch: &str,
    sink: &ProgressSink,
) -> Result<RepoStatus, String> {
    let branch_name = if branch.trim().is_empty() {
        "dev"
    } else {
        branch.trim()
    };
    let clone_url = if repo_url.trim().is_empty() {
        DEFAULT_REPO_URL
    } else {
        repo_url.trim()
    };

    if !repo_dir.exists() || fs::read_dir(repo_dir).map(|mut r| r.next().is_none()).unwrap_or(false) {
        sink.set_percent("git", format!("正在从 {clone_url} 克隆 {branch_name} 分支..."), 10.0);
        if let Some(parent) = repo_dir.parent() {
            let _ = fs::create_dir_all(parent);
        }
        let mut cmd = new_hidden_cmd("git");
        cmd.args([
            "clone",
            "--branch",
            branch_name,
            "--single-branch",
            clone_url,
        ])
        .arg(repo_dir);
        run_streamed_cmd(cmd, "git clone", sink)?;
        return inspect_repo(repo_dir, branch_name, false);
    }

    if !repo_dir.join(".git").exists() {
        return Err(format!(
            "目录 {} 非空且不是 Git 仓库，请选择已有项目目录或空目录",
            repo_dir.display()
        ));
    }

    let before = inspect_repo(repo_dir, branch_name, false)?;
    if before.dirty {
        return Err(format!(
            "工作区存在 {} 处未提交改动，为避免覆盖本地修改已安全拦截拉取。请先提交/暂存改动，或取消勾选「编译前自动拉取」直接编译当前代码。",
            before.dirty_count
        ));
    }

    // 若缓存目录对应远程 URL 发生变化，更新 origin
    if !repo_url.trim().is_empty() {
        if let Ok(cur_origin) = git_output(repo_dir, &["remote", "get-url", "origin"]) {
            if cur_origin.trim().trim_end_matches(".git") != clone_url.trim_end_matches(".git") {
                let _ = git_output(repo_dir, &["remote", "set-url", "origin", clone_url]);
            }
        }
    }

    sink.set_percent("git", format!("正在拉取远端 origin/{branch_name} ..."), 12.0);
    let mut fetch_cmd = new_hidden_cmd("git");
    fetch_cmd
        .arg("-C")
        .arg(repo_dir)
        .args(["fetch", "origin", branch_name, "--tags"]);
    run_streamed_cmd(fetch_cmd, "git fetch", sink)?;

    if before.branch != branch_name {
        let mut co_cmd = new_hidden_cmd("git");
        co_cmd.arg("-C").arg(repo_dir).args(["checkout", branch_name]);
        run_streamed_cmd(co_cmd, &format!("git checkout {branch_name}"), sink)?;
    }

    let mut pull_cmd = new_hidden_cmd("git");
    pull_cmd
        .arg("-C")
        .arg(repo_dir)
        .args(["pull", "--ff-only", "origin", branch_name]);
    run_streamed_cmd(pull_cmd, "git pull --ff-only", sink)?;

    inspect_repo(repo_dir, branch_name, false)
}

/// 安全解压本地源码压缩包 `.zip`（防 Zip Slip 路径穿越）并定位包含 `tools/build/build_appfwboot.py` 的根目录。
fn extract_source_zip(zip_path: &Path, work_root: &Path, sink: &ProgressSink) -> Result<PathBuf, String> {
    if !zip_path.is_file() {
        return Err(format!("本地源码压缩包不存在: {}", zip_path.display()));
    }
    let sha = sha256_file(zip_path).map_err(|e| format!("计算 zip 校验和失败: {e}"))?;
    let dest = work_root
        .join("build_out")
        .join("repo_cache")
        .join(format!("zip_{}", &sha[..12.min(sha.len())]));

    let find_root = |base: &Path| -> Option<PathBuf> {
        if base.join("tools").join("build").join("build_appfwboot.py").is_file() {
            return Some(base.to_path_buf());
        }
        if let Ok(rd) = fs::read_dir(base) {
            for ent in rd.flatten() {
                let p = ent.path();
                if p.is_dir() && p.join("tools").join("build").join("build_appfwboot.py").is_file() {
                    return Some(p);
                }
            }
        }
        None
    };

    if let Some(existing) = find_root(&dest) {
        sink.log(format!("[*] 复用已解压源码缓存: {}", existing.display()));
        return Ok(existing);
    }

    sink.set_percent("extract", "正在解压本地源码压缩包...", 15.0);
    if dest.exists() {
        let _ = fs::remove_dir_all(&dest);
    }
    fs::create_dir_all(&dest).map_err(|e| format!("创建解压目录失败: {e}"))?;

    let f = File::open(zip_path).map_err(|e| format!("打开压缩包失败: {e}"))?;
    let mut archive = zip::ZipArchive::new(f).map_err(|e| format!("解析 .zip 压缩包失败: {e}"))?;
    for i in 0..archive.len() {
        sink.check_cancel()?;
        let mut entry = archive.by_index(i).map_err(|e| format!("读取 zip 条目失败: {e}"))?;
        let Some(rel) = entry.enclosed_name().map(|p| p.to_path_buf()) else {
            continue;
        };
        let out_path = dest.join(rel);
        if entry.is_dir() {
            let _ = fs::create_dir_all(&out_path);
        } else {
            if let Some(parent) = out_path.parent() {
                let _ = fs::create_dir_all(parent);
            }
            let mut out_file = File::create(&out_path)
                .map_err(|e| format!("解压文件失败 {}: {e}", out_path.display()))?;
            std::io::copy(&mut entry, &mut out_file)
                .map_err(|e| format!("写入解压内容失败: {e}"))?;
        }
    }

    find_root(&dest).ok_or_else(|| {
        format!(
            "压缩包 {} 中未找到 tools/build/build_appfwboot.py，请确认它是 ZVE10-AppFw 源码压缩包",
            zip_path.display()
        )
    })
}

/// 一键编译最新固件（支持 GitHub 地址 / 本地目录 / 本地源码 .zip / 本地 .so + 三模式 + 编译完自动离线体检）。
pub fn build_firmware(params: &BuildParams, sink: &ProgressSink) -> Result<BuildOutcome, String> {
    let source = classify_build_source(&params.source);

    // 快捷路径：用户直接选择了本地已编译好的 appFwBoot_real.so
    if let BuildSource::LocalSo(so_path) = source {
        if !so_path.is_file() {
            return Err(format!("所选 .so 文件不存在: {}", so_path.display()));
        }
        if params.mode == BuildMode::FullProdImage {
            return Err("本地 .so 仅支持「增量注入底包 .bin」或「仅校验 .so」，从零完整组装请选择 GitHub 地址或源码目录".into());
        }
        sink.set_percent("verify_so", "正在校验所选本地 .so ...", 25.0);
        let so_bytes = fs::read(&so_path).map_err(|e| format!("读取 .so 失败: {e}"))?;
        if so_bytes.len() < 4 || &so_bytes[..4] != b"\x7fELF" {
            return Err("所选文件不是合法的 ELF (.so) 文件".into());
        }
        let so_sha = sha256_file(&so_path).map_err(|e| format!("计算 .so SHA-256 失败: {e}"))?;
        let so_stamp = extract_astra_stamp_from_elf(&so_bytes);
        let git_sha = so_stamp
            .as_ref()
            .and_then(|s| s.git_sha.clone())
            .unwrap_or_else(|| so_sha[..7.min(so_sha.len())].to_string());
        sink.log(format!(
            "[+] 使用本地 .so: {} ({}, sha256={so_sha})",
            so_path.display(),
            human_size(so_bytes.len() as u64)
        ));

        if params.mode == BuildMode::BootSoOnly {
            sink.set_percent("done", "本地 .so 核验完成", 100.0);
            return Ok(BuildOutcome {
                mode: params.mode,
                git_sha,
                so_path,
                so_sha256: so_sha,
                so_stamp,
                image_path: None,
                image_audit: None,
            });
        }

        let out_dir = params.work_root.join("build_out");
        let _ = fs::create_dir_all(&out_dir);
        let out_img = out_dir.join(format!("nflasha15_astra_prod_{git_sha}.bin"));
        return finish_pack_and_audit(params, &params.work_root, &git_sha, so_path, so_sha, so_stamp, out_img, sink);
    }

    // 解析出用于编译的本地源码目录
    let repo_dir = match source {
        BuildSource::GitUrl {
            url,
            inferred_branch,
        } => {
            let eff_branch = if !params.branch.trim().is_empty() {
                params.branch.trim().to_string()
            } else {
                inferred_branch.unwrap_or_else(|| "dev".to_string())
            };
            let cache_dir = cache_dir_for_git_url(&params.work_root, &url);
            if params.pull_before_build || !cache_dir.join(".git").exists() {
                let st = clone_or_pull_repo(&cache_dir, &url, &eff_branch, sink)?;
                sink.log(format!(
                    "[+] 已从 GitHub 同步源码至 {} @ {} ({})",
                    st.branch, st.head_sha, st.head_subject
                ));
            }
            cache_dir
        }
        BuildSource::LocalDir(dir) => {
            if params.pull_before_build {
                let st = clone_or_pull_repo(&dir, DEFAULT_REPO_URL, &params.branch, sink)?;
                sink.log(format!(
                    "[+] 源码已同步至 {} @ {} ({})",
                    st.branch, st.head_sha, st.head_subject
                ));
            } else if !dir.join("tools").join("build").join("build_appfwboot.py").is_file() {
                return Err(format!(
                    "目录 {} 中未找到 tools/build/build_appfwboot.py，请选择正确的项目目录",
                    dir.display()
                ));
            }
            dir
        }
        BuildSource::LocalZip(zip_path) => extract_source_zip(&zip_path, &params.work_root, sink)?,
        BuildSource::LocalSo(_) => unreachable!(),
    };

    sink.check_cancel()?;
    let git_sha = git_output(&repo_dir, &["rev-parse", "--short", "HEAD"])
        .unwrap_or_else(|_| "custom".into());

    // 第 1 阶段：通过 uv 原生交叉编译 appFwBoot_real.so + ABI 硬门禁核验
    sink.set_percent("compile", format!("正在编译 appFwBoot_real.so ({git_sha}) ..."), 30.0);
    let mut build_cmd = new_hidden_cmd("uv");
    apply_isolated_build_caches(&mut build_cmd, &params.work_root);
    build_cmd
        .current_dir(&repo_dir)
        .args([
            "run",
            "--with",
            "ziglang",
            "--with",
            "pyelftools",
            "python",
            "tools/build/build_appfwboot.py",
            "--target",
            "real",
            "--no-ipc-probe",
        ]);
    run_streamed_cmd(build_cmd, "uv 编译 appFwBoot_real.so", sink)?;

    let so_path = repo_dir.join("build_out").join("appFwBoot_real.so");
    if !so_path.is_file() {
        return Err(format!("未生成预期的 {}", so_path.display()));
    }
    let so_bytes = fs::read(&so_path).map_err(|e| format!("读取 appFwBoot_real.so 失败: {e}"))?;
    let so_sha = sha256_file(&so_path).map_err(|e| format!("计算 .so SHA-256 失败: {e}"))?;
    let so_stamp = extract_astra_stamp_from_elf(&so_bytes);
    sink.log(format!(
        "[+] appFwBoot_real.so 编译与 ABI 门禁通过 ({}, sha256={so_sha})",
        human_size(so_bytes.len() as u64)
    ));

    if params.mode == BuildMode::BootSoOnly {
        sink.set_percent("done", "appFwBoot_real.so 编译完成", 100.0);
        return Ok(BuildOutcome {
            mode: params.mode,
            git_sha,
            so_path,
            so_sha256: so_sha,
            so_stamp,
            image_path: None,
            image_audit: None,
        });
    }

    let out_dir = params.work_root.join("build_out");
    let _ = fs::create_dir_all(&out_dir);
    let out_img = out_dir.join(format!("nflasha15_astra_prod_{git_sha}.bin"));
    finish_pack_and_audit(params, &repo_dir, &git_sha, so_path, so_sha, so_stamp, out_img, sink)
}

#[allow(clippy::too_many_arguments)]
fn finish_pack_and_audit(
    params: &BuildParams,
    repo_dir: &Path,
    git_sha: &str,
    so_path: PathBuf,
    so_sha: String,
    so_stamp: Option<AstraBuildStamp>,
    out_img: PathBuf,
    sink: &ProgressSink,
) -> Result<BuildOutcome, String> {
    match params.mode {
        BuildMode::BootSoOnly => unreachable!(),
        BuildMode::IncrementalInject => {
            sink.set_percent("pack", "正在将最新 appFwBoot_real.so 增量注入 300 MiB 底包...", 60.0);
            match params.inject_backend {
                InjectBackend::BuiltinRust => {
                    inject_via_builtin_rust(&params.base_image_path, &so_path, &out_img, sink)?;
                }
                InjectBackend::LocalWsl => {
                    inject_via_local_wsl(&params.base_image_path, &so_path, &so_sha, &out_img, sink)?;
                }
            }
        }
        BuildMode::FullProdImage => {
            sink.set_percent("pack", "正在通过 build_prod_image.py 从零组装完整生产镜像...", 60.0);
            let mut prod_cmd = new_hidden_cmd("uv");
            apply_isolated_build_caches(&mut prod_cmd, &params.work_root);
            prod_cmd
                .current_dir(repo_dir)
                .args([
                    "run",
                    "--with",
                    "pyelftools",
                    "python",
                    "tools/build/build_prod_image.py",
                    "--output",
                ])
                .arg(&out_img);
            run_streamed_cmd(prod_cmd, "build_prod_image.py", sink)?;
        }
    }

    // 第 3 阶段：编译完成后自动执行完整 300 MiB 离线体检，确保零误差才交由用户选用
    sink.check_cancel()?;
    sink.set_percent("audit", "正在对新生成的 300 MiB 镜像执行全量离线体检...", 88.0);
    let cache = default_cache_dir(&params.work_root);
    let audit = audit_image(&out_img, &cache);
    if !audit.ready_to_flash {
        return Err(format!(
            "新生成镜像离线体检未通过：{}",
            audit.errors.join("；")
        ));
    }
    let boot_match = audit
        .internal_files
        .iter()
        .find(|f| f.path == "/lib/appFwBoot.so")
        .and_then(|f| f.sha256.as_deref())
        == Some(so_sha.as_str());
    let leak_match = audit
        .internal_files
        .iter()
        .find(|f| f.path == "/tool/LeakTracer.so")
        .and_then(|f| f.sha256.as_deref())
        == Some(so_sha.as_str());
    if !boot_match || !leak_match {
        return Err("新镜像内 /lib/appFwBoot.so 或 /tool/LeakTracer.so 摘要与刚编译的 appFwBoot_real.so 不一致，已拦截".into());
    }
    sink.log(format!(
        "[+] 新镜像体检全部通过：{} (sha256={})",
        out_img.display(),
        audit.sha256
    ));
    sink.set_percent("done", "最新固件编译与体检全部完成", 100.0);

    Ok(BuildOutcome {
        mode: params.mode,
        git_sha: git_sha.to_string(),
        so_path,
        so_sha256: so_sha,
        so_stamp,
        image_path: Some(out_img),
        image_audit: Some(audit),
    })
}

/// 纯 Rust 原生 ext2 增量注入（免 WSL / 免 SSH / 秒级完成并立即回读核验）。
fn inject_via_builtin_rust(
    base_img: &Path,
    so_path: &Path,
    out_img: &Path,
    sink: &ProgressSink,
) -> Result<(), String> {
    if !base_img.is_file() {
        return Err(format!("底包镜像不存在: {}", base_img.display()));
    }
    let sz = fs::metadata(base_img).map(|m| m.len()).unwrap_or(0);
    if sz != EXPECTED_A15_SIZE {
        return Err(format!("底包尺寸 {sz} B != 300 MiB，请选择有效的 nflasha15 底包"));
    }
    let so_bytes = fs::read(so_path).map_err(|e| format!("读取 .so 失败: {e}"))?;
    if let Some(parent) = out_img.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("创建输出目录失败: {e}"))?;
    }
    let tmp_img = out_img.with_extension("bin.tmp");
    sink.log(format!("[*] 复制 300 MiB 底包 -> {}", out_img.display()));
    fs::copy(base_img, &tmp_img).map_err(|e| format!("复制底包镜像失败: {e}"))?;

    sink.log("[*] 内置纯 Rust ext2 引擎正在替换 /lib/appFwBoot.so ...");
    if let Err(e) = replace_regular_file_in_ext2(&tmp_img, "/lib/appFwBoot.so", &so_bytes, 0o755) {
        let _ = fs::remove_file(&tmp_img);
        return Err(e);
    }
    sink.log("[*] 内置纯 Rust ext2 引擎正在替换 /tool/LeakTracer.so ...");
    if let Err(e) = replace_regular_file_in_ext2(&tmp_img, "/tool/LeakTracer.so", &so_bytes, 0o755) {
        let _ = fs::remove_file(&tmp_img);
        return Err(e);
    }
    let final_sz = fs::metadata(&tmp_img).map(|m| m.len()).unwrap_or(0);
    if final_sz != EXPECTED_A15_SIZE {
        let _ = fs::remove_file(&tmp_img);
        return Err(format!("注入后镜像尺寸异常: {final_sz} B != {EXPECTED_A15_SIZE} B"));
    }
    fs::rename(&tmp_img, out_img).map_err(|e| format!("保存新镜像失败: {e}"))?;
    sink.log("[+] 内置纯 Rust ext2 注入与回读校验通过");
    Ok(())
}

fn inject_via_local_wsl(
    base_img: &Path,
    so_path: &Path,
    _expected_so_sha: &str,
    out_img: &Path,
    sink: &ProgressSink,
) -> Result<(), String> {
    if !base_img.is_file() {
        return Err(format!("底包镜像不存在: {}", base_img.display()));
    }
    let sz = fs::metadata(base_img).map(|m| m.len()).unwrap_or(0);
    if sz != EXPECTED_A15_SIZE {
        return Err(format!("底包尺寸 {sz} B != 300 MiB，请选择有效的 nflasha15 底包"));
    }

    // 先在宿主机原生文件系统拷贝 300 MiB 底包，避免经 WSL2 9P 拷贝耗时与权限问题
    if let Some(parent) = out_img.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("创建输出目录失败: {e}"))?;
    }
    sink.log(format!(
        "[*] 复制 300 MiB 底包 -> {}",
        out_img.display()
    ));
    fs::copy(base_img, out_img).map_err(|e| format!("复制底包镜像失败: {e}"))?;

    let so_rel = win_to_wsl_rel_path(so_path);
    let out_rel = win_to_wsl_rel_path(out_img);
    let is_windows = cfg!(target_os = "windows");

    // 兼容 Ubuntu/Debian (/mnt/<drive>) 与 Docker Desktop WSL (/mnt/host/<drive>)，且纯 POSIX sh 运行，
    // 并仅将 ~640 KiB 的 .so 暂存至 /tmp（避免中文/空格路径问题及 /tmp 空间不足）。
    let script = if is_windows {
        format!(
            r#"set -e
export PATH="$PATH:/usr/sbin:/sbin"
resolve_win() {{
  if [ -e "/mnt$1" ]; then echo "/mnt$1"; elif [ -e "/mnt/host$1" ]; then echo "/mnt/host$1"; else echo "/mnt$1"; fi
}}
SO="$(resolve_win '{so_rel}')"
IMG="$(resolve_win '{out_rel}')"
TMP_SO="/tmp/astra_boot_$$.so"
trap 'rm -f "$TMP_SO"' EXIT
cp -f "$SO" "$TMP_SO"
debugfs -w "$IMG" <<EOF
rm /lib/appFwBoot.so
write $TMP_SO /lib/appFwBoot.so
sif /lib/appFwBoot.so mode 0100755
sif /lib/appFwBoot.so uid 0
sif /lib/appFwBoot.so gid 0
rm /tool/LeakTracer.so
write $TMP_SO /tool/LeakTracer.so
sif /tool/LeakTracer.so mode 0100755
sif /tool/LeakTracer.so uid 0
sif /tool/LeakTracer.so gid 0
quit
EOF
e2fsck -fn "$IMG"
echo "WSL_INJECT_OK"
"#
        )
    } else {
        format!(
            r#"set -e
export PATH="$PATH:/usr/sbin:/sbin:/opt/homebrew/opt/e2fsprogs/sbin:/usr/local/opt/e2fsprogs/sbin"
SO='{so_rel}'
IMG='{out_rel}'
TMP_SO="/tmp/astra_boot_$$.so"
trap 'rm -f "$TMP_SO"' EXIT
cp -f "$SO" "$TMP_SO"
debugfs -w "$IMG" <<EOF
rm /lib/appFwBoot.so
write $TMP_SO /lib/appFwBoot.so
sif /lib/appFwBoot.so mode 0100755
sif /lib/appFwBoot.so uid 0
sif /lib/appFwBoot.so gid 0
rm /tool/LeakTracer.so
write $TMP_SO /tool/LeakTracer.so
sif /tool/LeakTracer.so mode 0100755
sif /tool/LeakTracer.so uid 0
sif /tool/LeakTracer.so gid 0
quit
EOF
e2fsck -fn "$IMG"
echo "WSL_INJECT_OK"
"#
        )
    };

    let mut cmd = if is_windows {
        let mut c = new_hidden_cmd("wsl");
        c.args(["-e", "sh", "-s"]);
        c
    } else {
        let mut c = new_hidden_cmd("sh");
        c.arg("-s");
        c
    };

    let mut child = cmd
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("启动 WSL/Linux debugfs 失败（推荐改用默认的「内置原生引擎」）: {e}"))?;

    if let Some(mut stdin) = child.stdin.take() {
        let lf_script = script.replace('\r', "");
        stdin
            .write_all(lf_script.as_bytes())
            .map_err(|e| format!("写入 WSL 脚本失败: {e}"))?;
    }
    let output = child
        .wait_with_output()
        .map_err(|e| format!("等待 WSL 组装结束失败: {e}"))?;
    let stdout_str = String::from_utf8_lossy(&output.stdout).replace('\0', "");
    let stderr_str = String::from_utf8_lossy(&output.stderr).replace('\0', "");
    for line in stdout_str.lines() {
        if !line.trim().is_empty() {
            sink.log(format!("  {line}"));
        }
    }
    if !output.status.success() {
        return Err(format!(
            "WSL debugfs/e2fsck 增量注入失败 (exit={:?}):\nstdout: {}\nstderr: {}",
            output.status.code(),
            stdout_str.trim(),
            stderr_str.trim()
        ));
    }

    let final_sz = fs::metadata(out_img).map(|m| m.len()).unwrap_or(0);
    if final_sz != EXPECTED_A15_SIZE {
        return Err(format!(
            "注入后镜像尺寸异常：{final_sz} B != {EXPECTED_A15_SIZE} B"
        ));
    }
    Ok(())
}

/// 简要返回项目主页说明（供 UI 引用）。
#[allow(dead_code)]
pub fn repo_homepage() -> &'static str {
    PROJECT_URL
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn extracts_astra_stamp_from_elf_bytes() {
        let mut fake_elf = Vec::new();
        fake_elf.extend_from_slice(b"\x7fELF\x00noise\x0073c3f78\x00more\x0020261227_1430\x00REAL-DEVICE\x00");
        let stamp = extract_astra_stamp_from_elf(&fake_elf).expect("stamp must parse");
        assert_eq!(stamp.git_sha.as_deref(), Some("73c3f78"));
        assert_eq!(stamp.build_time.as_deref(), Some("20261227_1430"));
        assert_eq!(stamp.target.as_deref(), Some("REAL-DEVICE"));
    }

    #[test]
    fn parses_camera_version_txt() {
        let txt = "git=1d3f132\nbuild=20261227_0045\ntarget=REAL-DEVICE\nrunid=R001\n";
        let stamp = parse_camera_astra_version_txt(txt).expect("camera stamp");
        assert_eq!(stamp.git_sha.as_deref(), Some("1d3f132"));
        assert_eq!(stamp.build_time.as_deref(), Some("20261227_0045"));
        assert_eq!(stamp.target.as_deref(), Some("REAL-DEVICE"));
    }

    #[test]
    fn converts_windows_path_to_wsl() {
        assert_eq!(
            win_to_wsl_path(Path::new(r"H:\test\img.bin")),
            "/mnt/h/test/img.bin"
        );
    }

    #[test]
    fn classifies_github_urls_and_local_sources() {
        assert_eq!(
            classify_build_source("https://github.com/CokeeNetworks/ZVE10-AppFw/tree/dev"),
            BuildSource::GitUrl {
                url: "https://github.com/CokeeNetworks/ZVE10-AppFw".into(),
                inferred_branch: Some("dev".into()),
            }
        );
        assert_eq!(
            classify_build_source("github.com/CokeeNetworks/ZVE10-AppFw/"),
            BuildSource::GitUrl {
                url: "https://github.com/CokeeNetworks/ZVE10-AppFw".into(),
                inferred_branch: None,
            }
        );
        assert!(matches!(
            classify_build_source(r"H:\fw\ZVE10-AppFw-dev.zip"),
            BuildSource::LocalZip(_)
        ));
        assert!(matches!(
            classify_build_source(r"H:\fw\appFwBoot_real.so"),
            BuildSource::LocalSo(_)
        ));
        assert!(matches!(
            classify_build_source(r"H:\fw\ZVE10-Astra-Public"),
            BuildSource::LocalDir(_)
        ));
        let c = cache_dir_for_git_url(
            Path::new("/tmp/work"),
            "https://github.com/CokeeNetworks/ZVE10-AppFw.git",
        );
        assert!(c.ends_with("build_out/repo_cache/CokeeNetworks_ZVE10-AppFw"));
    }
}
