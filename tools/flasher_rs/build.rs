//! 编译期为 Windows MSVC `.exe` 嵌入专属镜头光圈 `.ico` 图标、版本详细信息与 asInvoker 清单。
//! 在无 `rc.exe` / `windres` 的 Linux Zig 交叉编译环境下自动跳过，保证双环境均零阻力编译。

use std::env;
use std::fs;
use std::path::PathBuf;

/// 生成标准 Windows ICO 文件（内含 64x64 32-bit BGRA BMP DIB 数据，零外部图片依赖）。
fn build_ico_bytes() -> Vec<u8> {
    let w: u32 = 64;
    let h: u32 = 64;
    let c = (w as f32 - 1.0) * 0.5;

    let mut xor_pixels = Vec::with_capacity((w * h * 4) as usize);
    // ICO BMP 像素行自底向上存储，格式为 BGRA
    for y in (0..h).rev() {
        for x in 0..w {
            let dx = x as f32 - c;
            let dy = y as f32 - c;
            let r = (dx * dx + dy * dy).sqrt();
            let [red, green, blue, alpha] = if r <= 6.0 {
                [225u8, 76, 34, 255]
            } else if (14.5..=17.0).contains(&r) {
                [225u8, 76, 34, 235]
            } else if (23.5..=27.5).contains(&r) {
                [250u8, 250, 252, 255]
            } else if r <= 30.0 {
                [24u8, 27, 33, 255]
            } else {
                [0u8, 0, 0, 0]
            };
            xor_pixels.extend_from_slice(&[blue, green, red, alpha]);
        }
    }

    // AND 掩码：每行 64 bit = 8 字节（4 字节对齐）
    let and_mask = vec![0u8; (h * 8) as usize];

    let mut dib = Vec::with_capacity(40 + xor_pixels.len() + and_mask.len());
    dib.extend_from_slice(&40u32.to_le_bytes()); // biSize
    dib.extend_from_slice(&(w as i32).to_le_bytes()); // biWidth
    dib.extend_from_slice(&((h * 2) as i32).to_le_bytes()); // biHeight (XOR + AND)
    dib.extend_from_slice(&1u16.to_le_bytes()); // biPlanes
    dib.extend_from_slice(&32u16.to_le_bytes()); // biBitCount
    dib.extend_from_slice(&0u32.to_le_bytes()); // biCompression (BI_RGB)
    dib.extend_from_slice(&((xor_pixels.len() + and_mask.len()) as u32).to_le_bytes());
    dib.extend_from_slice(&[0u8; 16]); // ppm & colors
    dib.extend_from_slice(&xor_pixels);
    dib.extend_from_slice(&and_mask);

    let mut ico = Vec::with_capacity(6 + 16 + dib.len());
    // ICONDIR
    ico.extend_from_slice(&0u16.to_le_bytes());
    ico.extend_from_slice(&1u16.to_le_bytes()); // ICO
    ico.extend_from_slice(&1u16.to_le_bytes()); // 1 image
    // ICONDIRENTRY
    ico.push(w as u8);
    ico.push(h as u8);
    ico.push(0); // color count
    ico.push(0); // reserved
    ico.extend_from_slice(&1u16.to_le_bytes()); // planes
    ico.extend_from_slice(&32u16.to_le_bytes()); // bpp
    ico.extend_from_slice(&(dib.len() as u32).to_le_bytes());
    ico.extend_from_slice(&22u32.to_le_bytes()); // offset = 6 + 16
    ico.extend_from_slice(&dib);
    ico
}

fn resolve_app_version() -> String {
    if let Ok(v) = env::var("ASTRA_FLASHER_VERSION") {
        let trimmed = v.trim().trim_start_matches('v').to_string();
        if !trimmed.is_empty() {
            return trimmed;
        }
    }
    let version_file = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap_or_default())
        .join("..")
        .join("FLASHER_VERSION");
    if let Ok(text) = fs::read_to_string(&version_file) {
        let trimmed = text.trim().trim_start_matches('v').to_string();
        if !trimmed.is_empty() {
            return trimmed;
        }
    }
    env::var("CARGO_PKG_VERSION").unwrap_or_else(|_| "1.0.0".into())
}

#[cfg(target_os = "windows")]
fn parse_pe_version_quad(ver: &str) -> (u16, u16, u16, u16) {
    let (core, pre) = ver.split_once('-').map_or((ver, None), |(a, b)| (a, Some(b)));
    let mut nums = core.split('.').map(|p| p.parse::<u16>().unwrap_or(0));
    let major = nums.next().unwrap_or(1);
    let minor = nums.next().unwrap_or(0);
    let patch = nums.next().unwrap_or(0);
    let rev = match pre {
        None => 999,
        Some(tag) => {
            let lower = tag.to_ascii_lowercase();
            let n = lower
                .split('.')
                .nth(1)
                .and_then(|s| s.parse::<u16>().ok())
                .unwrap_or(0);
            if lower.starts_with("rc") {
                700 + n.min(199)
            } else if lower.starts_with("beta") {
                500 + n.min(199)
            } else if lower.starts_with("alpha") {
                300 + n.min(199)
            } else {
                n.min(299)
            }
        }
    };
    (major, minor, patch, rev)
}

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=../FLASHER_VERSION");
    println!("cargo:rerun-if-env-changed=ASTRA_FLASHER_VERSION");

    let app_version = resolve_app_version();
    println!("cargo:rustc-env=ASTRA_APP_VERSION={app_version}");

    if env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }

    // 仅在 Windows 宿主机（如 GitHub Actions windows-latest MSVC）嵌入 PE 资源
    #[cfg(target_os = "windows")]
    {
        let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR"));
        let ico_path = out_dir.join("astra_flasher.ico");
        fs::write(&ico_path, build_ico_bytes()).expect("write astra_flasher.ico");

        let is_release = env::var("CARGO_FEATURE_RELEASE_CHANNEL").is_ok();
        let desc = if is_release {
            "ZV-E10 Astra Flasher"
        } else {
            "ZV-E10 Astra Flasher (Dev)"
        };
        let orig_name = if is_release {
            "AstraFlasher-Release.exe"
        } else {
            "AstraFlasher-Dev.exe"
        };
        let (maj, min, pat, rev) = parse_pe_version_quad(&app_version);
        let packed = ((maj as u64) << 48)
            | ((min as u64) << 32)
            | ((pat as u64) << 16)
            | (rev as u64);

        let mut res = winresource::WindowsResource::new();
        res.set_icon(ico_path.to_str().expect("ico path"));
        res.set_version_info(winresource::VersionInfo::FILEVERSION, packed);
        res.set_version_info(winresource::VersionInfo::PRODUCTVERSION, packed);
        res.set("FileVersion", &format!("{maj}.{min}.{pat}.{rev}"));
        res.set("ProductVersion", &app_version);
        res.set("ProductName", "ZV-E10 Astra Flasher");
        res.set("FileDescription", desc);
        res.set("CompanyName", "CokeeNetworks / ZVE10-AppFw (GPLv3)");
        res.set("LegalCopyright", "GPL-3.0-only Open Source Contributors");
        res.set("OriginalFilename", orig_name);
        res.set_manifest(
            r#"
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level="asInvoker" uiAccess="false"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
</assembly>
"#,
        );
        if let Err(e) = res.compile() {
            println!("cargo:warning=winresource skipped: {e}");
        }
    }

    #[cfg(not(target_os = "windows"))]
    {
        let _ = (PathBuf::new(), fs::metadata("."), build_ico_bytes);
    }
}
