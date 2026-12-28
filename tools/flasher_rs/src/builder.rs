//! 源码拉取、版本与更新检测、以及三模式一键固件编译引擎。
//!
//! 支持：
//! 1. 项目目录 Git 状态检测 / 远端更新对比 / 空目录自动克隆 / 干净工作区 `pull --ff-only`
//! 2. 镜像内嵌 Astra 版本戳 (`git_sha` / `build_time` / `target`) 与相机 `/log/astra/version.txt` 解析
//! 3. 三种编译模式：
//!    - `BootSoOnly`: Windows 本机直接通过 `uv` 编译 `appFwBoot_real.so` 并做 ABI 硬门禁校验
//!    - `IncrementalInject`: 将最新 `appFwBoot_real.so` 增量注入底包 `nflasha15`，支持本地 WSL 或远端 Linux SSH
//!    - `FullProdImage`: 调用仓库 `tools/build/build_prod_image.py` 从零组装完整生产镜像

use crate::image_audit::{audit_image, default_cache_dir, sha256_file};
use crate::models::{
    human_size, AstraBuildStamp, ImageAuditResult, APP_VERSION, PROJECT_URL,
};
use crate::safety::EXPECTED_A15_SIZE;
use crate::transports::ProgressSink;
use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

pub const DEFAULT_REPO_URL: &str = "https://github.com/CokeeNetworks/ZVE10-AppFw.git";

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
    LocalWsl,
    RemoteSsh,
}

#[derive(Debug, Clone, Default)]
pub struct ToolEnvStatus {
    pub git_ok: bool,
    pub git_ver: String,
    pub uv_ok: bool,
    pub uv_ver: String,
    pub wsl_ok: bool,
    pub wsl_note: String,
    pub ssh_ok: bool,
}

#[derive(Debug, Clone, Default)]
pub struct RepoStatus {
    pub repo_dir: PathBuf,
    pub exists: bool,
    pub is_git_repo: bool,
    pub is_empty_dir: bool,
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
}

#[derive(Debug, Clone)]
pub struct BuildParams {
    pub repo_dir: PathBuf,
    pub branch: String,
    pub pull_before_build: bool,
    pub mode: BuildMode,
    pub inject_backend: InjectBackend,
    pub base_image_path: PathBuf,
    pub ssh_target: String,
    pub ssh_remote_dir: String,
    pub ssh_remote_base: String,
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

pub fn win_to_wsl_path(path: &Path) -> String {
    let resolved = path.canonicalize().unwrap_or_else(|_| path.to_path_buf());
    let raw = resolved.to_string_lossy();
    let stripped = raw.strip_prefix(r"\\?\").unwrap_or(&raw);
    let slash = stripped.replace('\\', "/");
    let bytes = slash.as_bytes();
    if bytes.len() >= 2 && bytes[1] == b':' && bytes[0].is_ascii_alphabetic() {
        let drive = (bytes[0] as char).to_ascii_lowercase();
        return format!("/mnt/{drive}{}", &slash[2..]);
    }
    slash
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
    let ssh = quick_version("ssh", &["-V"]);

    let (wsl_ok, wsl_note) = if cfg!(target_os = "windows") {
        match new_hidden_cmd("wsl")
            .args(["-e", "sh", "-c", "command -v debugfs >/dev/null && command -v e2fsck >/dev/null && echo OK"])
            .output()
        {
            Ok(out) if out.status.success() && String::from_utf8_lossy(&out.stdout).contains("OK") => {
                (true, "已就绪（含 debugfs + e2fsck）".into())
            }
            Ok(out) if out.status.success() => (false, "WSL 可用但缺少 e2fsprogs (debugfs/e2fsck)".into()),
            _ => (false, "未安装或未启用 WSL".into()),
        }
    } else {
        let has_tools = new_hidden_cmd("sh")
            .args(["-c", "command -v debugfs >/dev/null && command -v e2fsck >/dev/null"])
            .status()
            .is_ok_and(|s| s.success());
        (
            has_tools,
            if has_tools {
                "本机 Linux e2fsprogs 就绪".into()
            } else {
                "缺少 debugfs / e2fsck".into()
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
        ssh_ok: ssh.is_some(),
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

/// 检查项目目录 Git 状态，并可选向远端 `origin` 执行 `fetch` 以检测固件源码和刷机软件更新。
pub fn inspect_repo(
    repo_dir: &Path,
    target_branch: &str,
    fetch_remote: bool,
) -> Result<RepoStatus, String> {
    let mut st = RepoStatus {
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

/// 安全拉取或克隆项目源码（工作区有未提交修改时安全拦截，绝不覆盖用户改动）。
pub fn clone_or_pull_repo(
    repo_dir: &Path,
    branch: &str,
    sink: &ProgressSink,
) -> Result<RepoStatus, String> {
    let branch_name = if branch.trim().is_empty() {
        "dev"
    } else {
        branch.trim()
    };

    if !repo_dir.exists() || fs::read_dir(repo_dir).map(|mut r| r.next().is_none()).unwrap_or(false) {
        sink.set_percent("git", format!("正在从 GitHub 克隆 {branch_name} 分支..."), 10.0);
        if let Some(parent) = repo_dir.parent() {
            let _ = fs::create_dir_all(parent);
        }
        let mut cmd = new_hidden_cmd("git");
        cmd.args([
            "clone",
            "--branch",
            branch_name,
            "--single-branch",
            DEFAULT_REPO_URL,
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

/// 一键编译最新固件（支持 3 种模式 + 编译完自动离线体检）。
pub fn build_firmware(params: &BuildParams, sink: &ProgressSink) -> Result<BuildOutcome, String> {
    if params.pull_before_build {
        let st = clone_or_pull_repo(&params.repo_dir, &params.branch, sink)?;
        sink.log(format!(
            "[+] 源码已同步至 {} @ {} ({})",
            st.branch, st.head_sha, st.head_subject
        ));
    } else if !params.repo_dir.join("tools").join("build").join("build_appfwboot.py").is_file() {
        return Err(format!(
            "目录 {} 中未找到 tools/build/build_appfwboot.py，请选择正确的项目目录",
            params.repo_dir.display()
        ));
    }

    sink.check_cancel()?;
    let git_sha = git_output(&params.repo_dir, &["rev-parse", "--short", "HEAD"])
        .unwrap_or_else(|_| "custom".into());

    // 第 1 阶段：通过 uv 原生交叉编译 appFwBoot_real.so + ABI 硬门禁核验
    sink.set_percent("compile", format!("正在编译 appFwBoot_real.so ({git_sha}) ..."), 30.0);
    let mut build_cmd = new_hidden_cmd("uv");
    build_cmd
        .current_dir(&params.repo_dir)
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

    let so_path = params.repo_dir.join("build_out").join("appFwBoot_real.so");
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

    let out_img = params
        .repo_dir
        .join("build_out")
        .join(format!("nflasha15_astra_prod_{git_sha}.bin"));

    match params.mode {
        BuildMode::BootSoOnly => unreachable!(),
        BuildMode::IncrementalInject => {
            sink.set_percent("pack", "正在将最新 appFwBoot_real.so 增量注入 300 MiB 底包...", 60.0);
            match params.inject_backend {
                InjectBackend::LocalWsl => {
                    inject_via_local_wsl(&params.base_image_path, &so_path, &so_sha, &out_img, sink)?;
                }
                InjectBackend::RemoteSsh => {
                    inject_via_remote_ssh(
                        &params.ssh_target,
                        &params.ssh_remote_dir,
                        &params.ssh_remote_base,
                        &git_sha,
                        &so_path,
                        &so_sha,
                        &out_img,
                        sink,
                    )?;
                }
            }
        }
        BuildMode::FullProdImage => {
            sink.set_percent("pack", "正在通过 build_prod_image.py 从零组装完整生产镜像...", 60.0);
            let mut prod_cmd = new_hidden_cmd("uv");
            prod_cmd
                .current_dir(&params.repo_dir)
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
    let cache = default_cache_dir(&params.repo_dir);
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
    if !boot_match {
        return Err("新镜像内 /lib/appFwBoot.so 摘要与刚编译的 appFwBoot_real.so 不一致，已拦截".into());
    }
    sink.log(format!(
        "[+] 新镜像体检全部通过：{} (sha256={})",
        out_img.display(),
        audit.sha256
    ));
    sink.set_percent("done", "最新固件编译与体检全部完成", 100.0);

    Ok(BuildOutcome {
        mode: params.mode,
        git_sha,
        so_path,
        so_sha256: so_sha,
        so_stamp,
        image_path: Some(out_img),
        image_audit: Some(audit),
    })
}

fn inject_via_local_wsl(
    base_img: &Path,
    so_path: &Path,
    expected_so_sha: &str,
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

    let base_l = win_to_wsl_path(base_img);
    let so_l = win_to_wsl_path(so_path);
    let out_l = win_to_wsl_path(out_img);

    let script = format!(
        r#"set -e
BASE='{base_l}'
SO='{so_l}'
IMG='{out_l}'
EXP='{expected_so_sha}'
cp -f "$BASE" "$IMG"
debugfs -w "$IMG" <<EOF
rm /lib/appFwBoot.so
write $SO /lib/appFwBoot.so
sif /lib/appFwBoot.so mode 0100755
sif /lib/appFwBoot.so uid 0
sif /lib/appFwBoot.so gid 0
rm /tool/LeakTracer.so
write $SO /tool/LeakTracer.so
sif /tool/LeakTracer.so mode 0100755
sif /tool/LeakTracer.so uid 0
sif /tool/LeakTracer.so gid 0
quit
EOF
e2fsck -fn "$IMG"
test "$(stat -c %s "$IMG")" -eq 314572800
test "$(debugfs -R 'cat /lib/appFwBoot.so' "$IMG" 2>/dev/null | sha256sum | cut -d' ' -f1)" = "$EXP"
test "$(debugfs -R 'cat /tool/LeakTracer.so' "$IMG" 2>/dev/null | sha256sum | cut -d' ' -f1)" = "$EXP"
echo "WSL_INJECT_OK"
"#
    );

    let mut cmd = if cfg!(target_os = "windows") {
        let mut c = new_hidden_cmd("wsl");
        c.args(["-e", "bash", "-s"]);
        c
    } else {
        let mut c = new_hidden_cmd("bash");
        c.arg("-s");
        c
    };

    let mut child = cmd
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("启动 WSL/Linux debugfs 失败（若未安装 WSL，可改选远端 Linux SSH）: {e}"))?;

    if let Some(mut stdin) = child.stdin.take() {
        stdin
            .write_all(script.as_bytes())
            .map_err(|e| format!("写入 WSL 脚本失败: {e}"))?;
    }
    let output = child
        .wait_with_output()
        .map_err(|e| format!("等待 WSL 组装结束失败: {e}"))?;
    for line in String::from_utf8_lossy(&output.stdout).lines() {
        if !line.trim().is_empty() {
            sink.log(format!("  {line}"));
        }
    }
    if !output.status.success() {
        let err = String::from_utf8_lossy(&output.stderr);
        return Err(format!("WSL debugfs/e2fsck 增量注入失败:\n{err}"));
    }
    Ok(())
}

#[allow(clippy::too_many_arguments)]
fn inject_via_remote_ssh(
    ssh_target: &str,
    remote_dir: &str,
    remote_base: &str,
    git_sha: &str,
    so_path: &Path,
    expected_so_sha: &str,
    out_img: &Path,
    sink: &ProgressSink,
) -> Result<(), String> {
    let target = ssh_target.trim();
    if target.is_empty() {
        return Err("请先填写远端 Linux SSH 地址（例如 user@192.168.x.x）".into());
    }
    let rdir = if remote_dir.trim().is_empty() {
        "~/zve10-astra-build"
    } else {
        remote_dir.trim()
    };
    let rbase = remote_base.trim();
    if rbase.is_empty() {
        return Err("请填写远端底包路径（例如 ~/zve10-astra-build/base_img/nflasha15_base.bin）".into());
    }

    let remote_so = format!("{rdir}/in/appFwBoot_real_{git_sha}.so");
    let remote_img = format!("{rdir}/out/nflasha15_astra_prod_{git_sha}.bin");

    sink.log(format!("[*] 上传 appFwBoot_real.so -> {target}:{remote_so}"));
    let mut mkdir_cmd = new_hidden_cmd("ssh");
    mkdir_cmd.args([
        "-o",
        "BatchMode=yes",
        target,
        &format!("mkdir -p {rdir}/in {rdir}/out {rdir}/tmp"),
    ]);
    run_streamed_cmd(mkdir_cmd, "ssh 准备远端目录", sink)?;

    let mut scp_up = new_hidden_cmd("scp");
    scp_up.arg(so_path).arg(format!("{target}:{remote_so}"));
    run_streamed_cmd(scp_up, "scp 上传 .so", sink)?;

    let script = format!(
        r#"set -e
BASE={rbase}
SO={remote_so}
IMG={remote_img}
EXP='{expected_so_sha}'
test "$(sha256sum "$SO" | cut -d' ' -f1)" = "$EXP"
cp -f "$BASE" "$IMG"
debugfs -w "$IMG" <<EOF
rm /lib/appFwBoot.so
write $SO /lib/appFwBoot.so
sif /lib/appFwBoot.so mode 0100755
sif /lib/appFwBoot.so uid 0
sif /lib/appFwBoot.so gid 0
rm /tool/LeakTracer.so
write $SO /tool/LeakTracer.so
sif /tool/LeakTracer.so mode 0100755
sif /tool/LeakTracer.so uid 0
sif /tool/LeakTracer.so gid 0
quit
EOF
e2fsck -fn "$IMG"
test "$(stat -c %s "$IMG")" -eq 314572800
test "$(debugfs -R 'cat /lib/appFwBoot.so' "$IMG" 2>/dev/null | sha256sum | cut -d' ' -f1)" = "$EXP"
test "$(debugfs -R 'cat /tool/LeakTracer.so' "$IMG" 2>/dev/null | sha256sum | cut -d' ' -f1)" = "$EXP"
echo "SSH_INJECT_OK"
"#
    );

    sink.log(format!("[*] 在 {target} 执行 debugfs + e2fsck 校验注入..."));
    let mut child = new_hidden_cmd("ssh")
        .args(["-o", "BatchMode=yes", target, "tr -d '\\r' | bash -s"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("执行远端 ssh 注入失败: {e}"))?;
    if let Some(mut stdin) = child.stdin.take() {
        stdin
            .write_all(script.as_bytes())
            .map_err(|e| format!("发送远端脚本失败: {e}"))?;
    }
    let output = child
        .wait_with_output()
        .map_err(|e| format!("等待远端注入失败: {e}"))?;
    for line in String::from_utf8_lossy(&output.stdout).lines() {
        if !line.trim().is_empty() {
            sink.log(format!("  {line}"));
        }
    }
    if !output.status.success() {
        return Err(format!(
            "远端 Linux debugfs/e2fsck 失败:\n{}",
            String::from_utf8_lossy(&output.stderr)
        ));
    }

    sink.set_percent("download", "正在拉回新组装的 300 MiB 镜像...", 78.0);
    if let Some(parent) = out_img.parent() {
        let _ = fs::create_dir_all(parent);
    }
    let mut scp_down = new_hidden_cmd("scp");
    scp_down.arg(format!("{target}:{remote_img}")).arg(out_img);
    run_streamed_cmd(scp_down, "scp 拉回最新镜像", sink)?;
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
}
