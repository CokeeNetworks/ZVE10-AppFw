use crate::models::AstraBuildStamp;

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
