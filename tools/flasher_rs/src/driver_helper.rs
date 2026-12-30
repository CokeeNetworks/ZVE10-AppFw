//! USB 驱动实时检测、Zadig 快速下载/更新/启动与原厂存储驱动恢复助手。
//!
//! 解决 Windows 下 `Device driver is "USBSTOR", not WinUSB` 及 `054C:0336` / `18D1:4EE0`
//! 缺少 WinUSB 驱动的常见问题：
//! - 实时读取 `nusb::DeviceInfo::driver()` 显示每个相机 USB 身份当前绑定的实际驱动名
//! - 一键从 `pbatard/libwdi` 官方 GitHub Releases 下载并校验 `zadig-2.9.exe`（缓存至工作区
//!   `build_out/drivers/`，已下载则秒开，亦支持强制检查更新重新下载）
//! - 一键以管理员权限卸载 `054C:0D95` 自定义 WinUSB 驱动包并重新扫描恢复 Windows 原厂 `USBSTOR`
//! - Linux 自动生成 `99-sony-zve10.rules` udev 规则文件；macOS 给出独占权限提示

use crate::payloads::sha256_hex;
use crate::transports::fastboot::{FASTBOOT_PID, FASTBOOT_VID};
use crate::transports::usb_jiritsu::{HID_PID, MSC_PID, MTP_PID, SONY_VID, SVC_PID};
use crate::transports::ProgressSink;
use serde::{Deserialize, Serialize};
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};

#[allow(dead_code)]
pub const ZADIG_VERSION: &str = "2.9";
#[allow(dead_code)]
pub const ZADIG_FILENAME: &str = "zadig-2.9.exe";
#[allow(dead_code)]
pub const ZADIG_PRIMARY_URL: &str =
    "https://github.com/pbatard/libwdi/releases/download/v1.5.1/zadig-2.9.exe";
#[allow(dead_code)]
pub const ZADIG_FALLBACK_URL: &str =
    "https://github.com/pbatard/libwdi/releases/latest/download/zadig-2.9.exe";
#[allow(dead_code)]
pub const ZADIG_MIN_BYTES: u64 = 1_000_000;

#[cfg(target_os = "windows")]
fn win32_shell_execute(verb: &str, file: &str, params: Option<&str>, dir: Option<&str>) -> Result<(), String> {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;

    #[link(name = "shell32")]
    extern "system" {
        fn ShellExecuteW(
            hwnd: isize,
            lp_operation: *const u16,
            lp_file: *const u16,
            lp_parameters: *const u16,
            lp_directory: *const u16,
            n_show_cmd: i32,
        ) -> isize;
    }

    fn to_wide(s: &str) -> Vec<u16> {
        OsStr::new(s).encode_wide().chain(std::iter::once(0)).collect()
    }

    let w_verb = to_wide(verb);
    let w_file = to_wide(file);
    let w_params = params.map(to_wide);
    let w_dir = dir.map(to_wide);
    const SW_SHOWNORMAL: i32 = 1;

    let ret = unsafe {
        ShellExecuteW(
            0,
            w_verb.as_ptr(),
            w_file.as_ptr(),
            w_params.as_ref().map_or(std::ptr::null(), |v| v.as_ptr()),
            w_dir.as_ref().map_or(std::ptr::null(), |v| v.as_ptr()),
            SW_SHOWNORMAL,
        )
    };
    if ret <= 32 {
        return Err(format!("Windows ShellExecuteW 返回错误码 {ret}"));
    }
    Ok(())
}

#[allow(dead_code)]
pub const LINUX_UDEV_RULES_CONTENT: &str = include_str!("../99-sony-zve10.rules");

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum DriverStatusKind {
    Ready,
    NeedWinUsb,
    WrongCameraMode,
    InfoOnly,
    NotInstalled,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CameraUsbDriverEntry {
    pub vid_pid: String,
    pub role: String,
    pub online: bool,
    pub driver_name: String,
    pub status: DriverStatusKind,
    pub hint: String,
}

pub fn drivers_dir(work_root: &Path) -> PathBuf {
    work_root.join("build_out").join("drivers")
}

#[allow(dead_code)]
pub fn zadig_cache_path(work_root: &Path) -> PathBuf {
    drivers_dir(work_root).join(ZADIG_FILENAME)
}

#[allow(dead_code)]
pub fn is_valid_pe_exe(path: &Path) -> bool {
    let Ok(meta) = fs::metadata(path) else {
        return false;
    };
    if meta.len() < ZADIG_MIN_BYTES {
        return false;
    }
    let Ok(mut f) = fs::File::open(path) else {
        return false;
    };
    let mut magic = [0u8; 2];
    f.read_exact(&mut magic).is_ok() && &magic == b"MZ"
}

#[cfg(any(target_os = "windows", test))]
fn parse_reg_service_values(stdout: &str) -> Vec<String> {
    let mut services = Vec::new();
    for line in stdout.lines() {
        let trimmed = line.trim();
        if let Some(rest) = trimmed.strip_prefix("Service") {
            let parts: Vec<&str> = rest.split_whitespace().collect();
            if parts.len() >= 2 && parts[0].eq_ignore_ascii_case("REG_SZ") {
                let svc = parts[1..].join(" ").trim().to_string();
                if !svc.is_empty() && !services.iter().any(|s: &String| s.eq_ignore_ascii_case(&svc))
                {
                    services.push(svc);
                }
            }
        }
    }
    services
}

/// 检查某个 `Enum\USB` 键名是否匹配指定的 `VID_xxxx&PID_yyyy`（兼容精确键与 `&MI_00` / `&REV_*` 复合子键）。
#[cfg(any(target_os = "windows", test))]
fn usb_enum_key_matches(key_line: &str, vid: u16, pid: u16) -> bool {
    let needle = format!("VID_{vid:04X}&PID_{pid:04X}");
    let upper = key_line.trim().to_ascii_uppercase();
    let Some(pos) = upper.find(&needle) else {
        return false;
    };
    let after = &upper[pos + needle.len()..];
    after.is_empty() || after.starts_with('&') || after.starts_with('\\')
}

/// 检查一段 `.inf` 文本是否同时声明了指定 `VID_xxxx&PID_yyyy` 与 `WinUSB` 驱动服务。
#[cfg(any(target_os = "windows", test))]
fn inf_declares_winusb_for(inf_text: &str, vid: u16, pid: u16) -> bool {
    let needle = format!("VID_{vid:04X}&PID_{pid:04X}");
    let upper = inf_text.to_ascii_uppercase();
    upper.contains(&needle) && upper.contains("WINUSB")
}

/// 扫描 `C:\Windows\INF\oem*.inf`（免管理员只读）判断 Windows Driver Store 是否已装过该 VID:PID 的 WinUSB 驱动包。
#[cfg(target_os = "windows")]
fn windows_inf_store_has_winusb(vid: u16, pid: u16) -> bool {
    let windir = std::env::var_os("SystemRoot")
        .or_else(|| std::env::var_os("WINDIR"))
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(r"C:\Windows"));
    let inf_dir = windir.join("INF");
    let Ok(entries) = fs::read_dir(&inf_dir) else {
        return false;
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().to_ascii_lowercase();
        if !(name.starts_with("oem") && name.ends_with(".inf")) {
            continue;
        }
        let Ok(bytes) = fs::read(entry.path()) else {
            continue;
        };
        // Zadig 生成的 .inf 可能是 ASCII/UTF-8，也可能是 UTF-16LE（带或不带 BOM）
        let text = if bytes.len() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE {
            let u16s: Vec<u16> = bytes[2..]
                .chunks_exact(2)
                .map(|c| u16::from_le_bytes([c[0], c[1]]))
                .collect();
            String::from_utf16_lossy(&u16s)
        } else if bytes.len() >= 4 && bytes[1] == 0 && bytes[3] == 0 {
            let u16s: Vec<u16> = bytes
                .chunks_exact(2)
                .map(|c| u16::from_le_bytes([c[0], c[1]]))
                .collect();
            String::from_utf16_lossy(&u16s)
        } else {
            String::from_utf8_lossy(&bytes).into_owned()
        };
        if inf_declares_winusb_for(&text, vid, pid) {
            return true;
        }
    }
    false
}

/// 枚举 `HKLM\SYSTEM\CurrentControlSet\Enum\USB` 下全部子键（含 `&MI_00` 等复合接口键），免管理员权限。
#[cfg(target_os = "windows")]
fn list_windows_usb_enum_keys() -> Vec<String> {
    use std::os::windows::process::CommandExt;
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;

    let Ok(out) = std::process::Command::new("reg.exe")
        .args(["query", r"HKLM\SYSTEM\CurrentControlSet\Enum\USB"])
        .creation_flags(CREATE_NO_WINDOW)
        .output()
    else {
        return Vec::new();
    };
    if !out.status.success() {
        return Vec::new();
    }
    String::from_utf8_lossy(&out.stdout)
        .lines()
        .map(str::trim)
        .filter(|l| l.to_ascii_uppercase().starts_with(r"HKEY_LOCAL_MACHINE\SYSTEM\CURRENTCONTROLSET\ENUM\USB\"))
        .map(ToString::to_string)
        .collect()
}

/// 查询指定 `VID:PID` 在 Windows 注册表（含精确键与 `&MI_*` 复合子键）中的全部已绑定 `Service`，
/// 并结合 `C:\Windows\INF\oem*.inf` 判断 Driver Store 是否已安装 WinUSB 驱动包。
#[cfg(target_os = "windows")]
fn query_windows_installed_usb_services(
    all_enum_keys: &[String],
    vid: u16,
    pid: u16,
) -> (bool, Vec<String>, bool) {
    use std::os::windows::process::CommandExt;
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;

    let mut matched_keys: Vec<String> = all_enum_keys
        .iter()
        .filter(|k| usb_enum_key_matches(k, vid, pid))
        .cloned()
        .collect();

    if matched_keys.is_empty() {
        let fallback = format!(
            r"HKLM\SYSTEM\CurrentControlSet\Enum\USB\VID_{vid:04X}&PID_{pid:04X}"
        );
        if let Ok(check) = std::process::Command::new("reg.exe")
            .args(["query", &fallback])
            .creation_flags(CREATE_NO_WINDOW)
            .output()
        {
            if check.status.success() {
                matched_keys.push(fallback);
            }
        }
    }

    let mut services = Vec::new();
    for key in &matched_keys {
        if let Ok(out) = std::process::Command::new("reg.exe")
            .args(["query", key, "/s", "/v", "Service"])
            .creation_flags(CREATE_NO_WINDOW)
            .output()
        {
            for svc in parse_reg_service_values(&String::from_utf8_lossy(&out.stdout)) {
                if !services.iter().any(|s: &String| s.eq_ignore_ascii_case(&svc)) {
                    services.push(svc);
                }
            }
        }
    }

    let has_winusb_inf = windows_inf_store_has_winusb(vid, pid);
    (!matched_keys.is_empty(), services, has_winusb_inf)
}

/// 枚举 ZV-E10 核心 3 个 USB 身份（`054C:0D95` / `054C:0336` / `18D1:4EE0`）的在线状态与驱动安装状态，
/// 同时补充当前插着的其他 Sony 模式（如 MTP `054C:0D96` / HID `054C:0994`）。
pub fn inspect_camera_usb_drivers() -> Vec<CameraUsbDriverEntry> {
    use std::collections::BTreeMap;

    // 1. 先采集当前实时在线的 USB 设备（nusb）
    let mut live_map: BTreeMap<(u16, u16), (String, String)> = BTreeMap::new();
    if let Ok(devs) = nusb::list_devices() {
        for dev in devs {
            let vid = dev.vendor_id();
            let pid = dev.product_id();
            if vid != SONY_VID && !(vid == FASTBOOT_VID && pid == FASTBOOT_PID) {
                continue;
            }
            #[cfg(target_os = "windows")]
            let drv = dev.driver().unwrap_or("").to_string();
            #[cfg(not(target_os = "windows"))]
            let drv = "系统原生 USB".to_string();
            let prod = dev.product_string().unwrap_or("").to_string();
            live_map.insert((vid, pid), (drv, prod));
        }
    }

    let core_targets: [(u16, u16, &str); 3] = [
        (SONY_VID, MSC_PID, "Sony 大容量存储 (MSC)"),
        (SONY_VID, SVC_PID, "Sony 服务模式 (Senser)"),
        (FASTBOOT_VID, FASTBOOT_PID, "ZV-E10 Fastboot 刷写/救砖"),
    ];

    #[cfg(target_os = "windows")]
    let all_enum_keys = list_windows_usb_enum_keys();

    let mut out = Vec::new();
    for (vid, pid, role) in core_targets {
        let vid_pid = format!("{vid:04X}:{pid:04X}");
        let live = live_map.remove(&(vid, pid));
        let online = live.is_some();

        #[cfg(target_os = "windows")]
        let (driver_name, status, hint) = {
            let live_drv = live
                .as_ref()
                .map(|(d, _)| d.trim().to_string())
                .filter(|d| !d.is_empty());
            let (reg_seen, reg_svcs, has_winusb_inf) =
                query_windows_installed_usb_services(&all_enum_keys, vid, pid);

            let reg_has_winusb = reg_svcs.iter().any(|s| s.eq_ignore_ascii_case("winusb"));
            let live_is_winusb = live_drv
                .as_deref()
                .is_some_and(|d| d.eq_ignore_ascii_case("winusb"));
            let live_is_composite = live_drv
                .as_deref()
                .is_some_and(|d| d.eq_ignore_ascii_case("usbccgp"));

            // 若在线驱动明确为 USBSTOR/libusb0/libusbK，以实时在线驱动为准（说明需要切回 WinUSB）；
            // 若在线为 WinUSB、或复合设备 usbccgp 且子接口已装 WinUSB、或离线但注册表/DriverStore 已装 WinUSB，均判为已安装就绪。
            if live_is_winusb || (live_is_composite && (reg_has_winusb || has_winusb_inf)) {
                (
                    if live_is_composite {
                        "WinUSB (复合接口)".to_string()
                    } else {
                        "WinUSB".to_string()
                    },
                    DriverStatusKind::Ready,
                    "已在线且已安装 WinUSB 驱动，可直接连接（无需重复安装）".to_string(),
                )
            } else if let Some(d) = live_drv.as_deref().filter(|d| !d.eq_ignore_ascii_case("usbccgp")) {
                if d.eq_ignore_ascii_case("usbstor") {
                    (
                        "USBSTOR".to_string(),
                        DriverStatusKind::NeedWinUsb,
                        "已在线，当前为系统存储驱动 USBSTOR，需用 Zadig 切换为 WinUSB".to_string(),
                    )
                } else if d.to_ascii_lowercase().contains("libusb") {
                    (
                        d.to_string(),
                        DriverStatusKind::NeedWinUsb,
                        format!("当前为 {d}，Astra Flasher 需要 WinUSB，请用 Zadig 切换为 WinUSB"),
                    )
                } else {
                    (
                        d.to_string(),
                        DriverStatusKind::NeedWinUsb,
                        format!("当前驱动为 {d}，请用 Zadig 切换为 WinUSB 驱动"),
                    )
                }
            } else if reg_has_winusb || has_winusb_inf {
                (
                    "WinUSB".to_string(),
                    DriverStatusKind::Ready,
                    if online {
                        "已在线且系统已安装 WinUSB 驱动，可直接连接".to_string()
                    } else {
                        "系统已安装 WinUSB 驱动（下次插线直接打开即可，无需再次安装）".to_string()
                    },
                )
            } else if let Some(d) = reg_svcs.first() {
                if d.eq_ignore_ascii_case("usbstor") {
                    (
                        "USBSTOR".to_string(),
                        DriverStatusKind::NeedWinUsb,
                        "上次为系统存储驱动 USBSTOR（插上相机后用 Zadig 切换为 WinUSB）".to_string(),
                    )
                } else {
                    (
                        d.clone(),
                        DriverStatusKind::NeedWinUsb,
                        format!("历史绑定驱动为 {d}，请用 Zadig 切换为 WinUSB"),
                    )
                }
            } else if reg_seen || online {
                (
                    "未绑定驱动".to_string(),
                    DriverStatusKind::NeedWinUsb,
                    "检测到该设备记录但尚未绑定 WinUSB（设备管理器可能带黄色感叹号），请用 Zadig 安装 WinUSB"
                        .to_string(),
                )
            } else {
                (
                    "未安装记录".to_string(),
                    DriverStatusKind::NotInstalled,
                    "本机尚未连接/安装过该模式的 WinUSB 驱动（首次进入该模式后用 Zadig 安装一次即可）"
                        .to_string(),
                )
            }
        };

        #[cfg(target_os = "macos")]
        let (driver_name, status, hint) = (
            "macOS 原生 IOKit".to_string(),
            if online {
                DriverStatusKind::Ready
            } else {
                DriverStatusKind::InfoOnly
            },
            if online {
                "已在线（macOS 免装驱动；如独占 USB 报权限不足请用 sudo 启动）".to_string()
            } else {
                "macOS 免装驱动（当前未连接该模式）".to_string()
            },
        );

        #[cfg(all(not(target_os = "windows"), not(target_os = "macos")))]
        let (driver_name, status, hint) = {
            let has_rules = Path::new("/etc/udev/rules.d/99-sony-zve10.rules").exists();
            (
                if has_rules {
                    "udev 规则已装".to_string()
                } else {
                    "Linux 原生 USB".to_string()
                },
                if online && has_rules {
                    DriverStatusKind::Ready
                } else {
                    DriverStatusKind::InfoOnly
                },
                if has_rules {
                    if online {
                        "已在线且已安装 99-sony-zve10.rules".to_string()
                    } else {
                        "已安装 99-sony-zve10.rules（当前未连接该模式）".to_string()
                    }
                } else {
                    "未检测到 /etc/udev/rules.d/99-sony-zve10.rules，可点下方生成规则或使用 sudo"
                        .to_string()
                },
            )
        };

        out.push(CameraUsbDriverEntry {
            vid_pid,
            role: role.to_string(),
            online,
            driver_name,
            status,
            hint,
        });
    }

    // 2. 补充其他当前在线的 Sony 异常模式（如 MTP 0D96、HID 0994、串流等）
    for ((vid, pid), (drv, prod)) in live_map {
        let vid_pid = format!("{vid:04X}:{pid:04X}");
        let role = match pid {
            MTP_PID => "Sony MTP/PTP 模式".to_string(),
            HID_PID => "Sony HID 模式".to_string(),
            _ => {
                if prod.is_empty() {
                    "Sony 其他模式".to_string()
                } else {
                    format!("Sony 设备 ({prod})")
                }
            }
        };
        let hint = match pid {
            MTP_PID => "请在相机菜单将「USB连接」改为「大容量存储」后重插数据线".to_string(),
            HID_PID => "相机处于 HID 模式：若刚切过服务模式说明 054C:0336 缺少 WinUSB 驱动".to_string(),
            _ => "非大容量存储/服务模式：请在相机菜单将「USB连接」设为「大容量存储」".to_string(),
        };
        out.push(CameraUsbDriverEntry {
            vid_pid,
            role,
            online: true,
            driver_name: if drv.is_empty() { "未知".into() } else { drv },
            status: DriverStatusKind::WrongCameraMode,
            hint,
        });
    }
    out
}

/// 下载（或更新）官方 Zadig 并在 Windows 上拉起安装界面；Linux 生成 udev 规则；macOS 返回权限指引。
pub fn download_and_launch_driver_tool(
    work_root: &Path,
    force_redownload: bool,
    sink: &ProgressSink,
) -> Result<Vec<String>, String> {
    #[cfg(target_os = "windows")]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;

        let dir = drivers_dir(work_root);
        fs::create_dir_all(&dir)
            .map_err(|e| format!("创建驱动缓存目录 {} 失败: {e}", dir.display()))?;
        let target = zadig_cache_path(work_root);

        if force_redownload || !is_valid_pe_exe(&target) {
            let tmp = target.with_extension("exe.part");
            let _ = fs::remove_file(&tmp);
            sink.update_phase(
                "driver",
                format!("正在下载官方 Zadig {ZADIG_VERSION}（pbatard/libwdi）..."),
            );

            let mut downloaded = false;
            let mut last_err = String::new();
            for url in [ZADIG_PRIMARY_URL, ZADIG_FALLBACK_URL] {
                sink.check_cancel()?;
                sink.log(format!("[Driver] 尝试下载: {url}"));
                let curl_res = std::process::Command::new("curl.exe")
                    .args([
                        "-L",
                        "--fail",
                        "--connect-timeout",
                        "15",
                        "--max-time",
                        "120",
                        "-o",
                        &tmp.to_string_lossy(),
                        url,
                    ])
                    .creation_flags(CREATE_NO_WINDOW)
                    .output();

                match curl_res {
                    Ok(o) if o.status.success() && is_valid_pe_exe(&tmp) => {
                        downloaded = true;
                        break;
                    }
                    Ok(o) => {
                        last_err = String::from_utf8_lossy(&o.stderr).trim().to_string();
                        sink.log(format!("[Driver] curl 下载未成功，尝试下一源: {last_err}"));
                    }
                    Err(e) => {
                        last_err = e.to_string();
                    }
                }
            }

            if !downloaded {
                sink.check_cancel()?;
                sink.log("[Driver] 回退至 PowerShell Invoke-WebRequest 下载...");
                let ps_cmd = format!(
                    "[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12; \
                     Invoke-WebRequest -UseBasicParsing -Uri '{}' -OutFile '{}'",
                    ZADIG_PRIMARY_URL,
                    tmp.to_string_lossy().replace('\'', "''")
                );
                let out = std::process::Command::new("powershell.exe")
                    .args(["-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", &ps_cmd])
                    .creation_flags(CREATE_NO_WINDOW)
                    .output()
                    .map_err(|e| format!("调用 PowerShell 下载失败: {e}"))?;
                if !out.status.success() || !is_valid_pe_exe(&tmp) {
                    let _ = fs::remove_file(&tmp);
                    let err_txt = String::from_utf8_lossy(&out.stderr).trim().to_string();
                    return Err(format!(
                        "下载官方 Zadig 失败（请检查网络连接或手动访问 https://zadig.akeo.ie/）：{last_err} {err_txt}"
                    ));
                }
            }

            if target.exists() {
                let _ = fs::remove_file(&target);
            }
            fs::rename(&tmp, &target)
                .map_err(|e| format!("保存 {} 失败: {e}", target.display()))?;
            sink.log(format!("[Driver] 已下载至 {}", target.display()));
        } else {
            sink.log(format!(
                "[Driver] 复用已缓存的官方 Zadig: {}",
                target.display()
            ));
        }

        // Keep the executable locked against modification through ShellExecute.
        use std::os::windows::fs::OpenOptionsExt;
        let mut locked = fs::OpenOptions::new().read(true).share_mode(1).open(&target)
            .map_err(|e| format!("无法锁定 Zadig: {e}"))?;
        let mut bytes = Vec::new();
        locked.read_to_end(&mut bytes).map_err(|e| e.to_string())?;
        let check = std::process::Command::new(system_powershell()?)
            .args(["-NoProfile", "-NonInteractive", "-Command", r#"
                $ErrorActionPreference = 'Stop'
                $s = Get-AuthenticodeSignature -LiteralPath $env:ASTRA_ZADIG
                if ($s.Status -ne 'Valid') { exit 1 }
                $s.SignerCertificate.GetNameInfo('SimpleName', $false)
            "#])
            .env("ASTRA_ZADIG", &target)
            .creation_flags(CREATE_NO_WINDOW).output().map_err(|e| e.to_string())?;
        require_zadig_signer(check.status.success(), &String::from_utf8_lossy(&check.stdout))?;
        sink.check_cancel()?;
        let sha = sha256_hex(&bytes);
        sink.log(format!(
            "[Driver] Zadig {ZADIG_VERSION} ({} B) SHA-256={sha}",
            bytes.len()
        ));

        sink.update_phase("driver", "正在以管理员权限启动 Zadig...");
        let target_str = target.to_string_lossy().to_string();
        let dir_str = dir.to_string_lossy().to_string();
        win32_shell_execute("runas", &target_str, None, Some(&dir_str)).map_err(|e| {
            format!(
                "未能拉起 Zadig（如取消了 UAC 提权，可手动双击 {}）：{e}",
                target.display()
            )
        })?;

        let detected = inspect_camera_usb_drivers();
        let dev_hint = detected
            .iter()
            .map(|d| {
                let state = if d.online { "在线" } else { "离线" };
                format!("{} [{state}] {} ({})", d.vid_pid, d.driver_name, d.role)
            })
            .collect::<Vec<_>>()
            .join("；");

        Ok(vec![
            format!("已启动官方 Zadig {ZADIG_VERSION} ({})", target.display()),
            format!("文件 SHA-256: {sha}"),
            format!("当前检测到设备: {dev_hint}"),
            "步骤 1: 在 Zadig 顶部点击 Options → 勾选 List All Devices".into(),
            "步骤 2: 下拉选中相机设备（054C:0D95 / 054C:0336 / 18D1:4EE0）".into(),
            "步骤 3: 右侧目标驱动务必选「WinUSB」，点 Replace Driver / Install Driver".into(),
            "步骤 4: 首次用 USB 开机模式在 0D95 认证后会切换到 054C:0336，若提示无驱动请为 0336 再装一次 WinUSB".into(),
        ])
    }

    #[cfg(target_os = "linux")]
    {
        let _ = force_redownload;
        let dir = drivers_dir(work_root);
        fs::create_dir_all(&dir)
            .map_err(|e| format!("创建驱动规则目录 {} 失败: {e}", dir.display()))?;
        let rules_path = dir.join("99-sony-zve10.rules");
        fs::write(&rules_path, LINUX_UDEV_RULES_CONTENT)
            .map_err(|e| format!("写入 udev 规则失败: {e}"))?;
        sink.log(format!("[Driver] 已生成 Linux udev 规则: {}", rules_path.display()));
        Ok(vec![
            "Linux 无需额外 WinUSB 驱动，仅需 udev 权限规则：".into(),
            format!("已生成规则文件: {}", rules_path.display()),
            format!(
                "请在终端执行: sudo cp \"{}\" /etc/udev/rules.d/99-sony-zve10.rules && sudo udevadm control --reload-rules && sudo udevadm trigger",
                rules_path.display()
            ),
            "执行完毕后重新插拔相机 USB 线即可免 sudo 使用".into(),
        ])
    }

    #[cfg(target_os = "macos")]
    {
        let _ = (work_root, force_redownload);
        sink.log("[Driver] macOS 无需安装 Zadig 驱动");
        Ok(vec![
            "macOS 无需安装 WinUSB 驱动（系统原生 IOKit USB）".into(),
            "1. 软件已内置 ioreg + diskutil unmountDisk + SCSI INQUIRY 自动握手（切勿在访达手动弹出/Eject 磁盘）".into(),
            "2. 如独占相机 USB 报权限不足，请在终端以 sudo 启动 Astra Flasher".into(),
        ])
    }
}

#[cfg(target_os = "windows")]
fn system_powershell() -> Result<PathBuf, String> {
    let root = std::env::var_os("SystemRoot").ok_or("找不到 Windows 系统目录")?;
    Ok(PathBuf::from(root).join(r"System32\WindowsPowerShell\v1.0\powershell.exe"))
}

// https://zadig.akeo.ie/ identifies the official signing publisher.
#[cfg(any(target_os = "windows", test))]
fn require_zadig_signer(valid: bool, publisher: &str) -> Result<(), String> {
    if !valid || publisher.trim() != "Akeo Consulting" {
        return Err("Zadig 签名无效或发布者不匹配，已拒绝启动。请重新下载官方版本。".into());
    }
    Ok(())
}

/// Windows 一键恢复 054C:0D95 原厂存储驱动（卸载自定义 WinUSB OEM 驱动并重新扫描恢复 USBSTOR）。
#[allow(dead_code)]
pub fn restore_stock_storage_driver(sink: &ProgressSink) -> Result<Vec<String>, String> {
    #[cfg(target_os = "windows")]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;

        sink.update_phase(
            "driver_restore",
            "正在请求管理员权限卸载 054C:0D95 自定义 WinUSB 驱动并恢复原厂 USBSTOR...",
        );
        let device = crate::transports::usb_target(false)?
            .filter(|d| d.product_id() == MSC_PID)
            .ok_or("请仅连接一台处于大容量存储模式的相机")?;
        let id = device.instance_id().to_string_lossy().replace('\'', "''");
        let script = format!("$expectedId = '{id}'\n{}", include_str!("restore_storage.ps1"));
        let encoded = base64_utf16le(&script);
        let launcher = format!(
            "$ErrorActionPreference='Stop'; $p = Start-Process -FilePath (Join-Path $PSHOME 'powershell.exe') -ArgumentList '-NoProfile','-NonInteractive','-EncodedCommand','{encoded}' -Verb RunAs -WindowStyle Hidden -Wait -PassThru; exit $p.ExitCode"
        );
        let out = std::process::Command::new(system_powershell()?)
            .args(["-NoProfile", "-Command", &launcher])
            .creation_flags(CREATE_NO_WINDOW)
            .output()
            .map_err(|e| format!("拉起管理员恢复驱动失败: {e}"))?;
        if !out.status.success() {
            let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
            return Err(format!("未确认 USBSTOR 恢复成功（状态 {}）。请检查设备、共享驱动及系统授权: {err}", out.status));
        }
        sink.log("[Driver] 已执行 054C:0D95 原厂存储驱动恢复与设备重新扫描");
        Ok(vec![
            "已针对 054C:0D95 执行自定义 WinUSB 卸载并触发 Windows 重新扫描硬件".into(),
            "已复查设备在线且当前服务为 USBSTOR".into(),
            "如需再次使用本软件的 USB 开机模式，随时可点击「一键下载并启动 Zadig」重新切换为 WinUSB".into(),
        ])
    }

    #[cfg(not(target_os = "windows"))]
    {
        sink.log("[Driver] 非 Windows 系统无需恢复 USBSTOR 驱动");
        Ok(vec!["当前系统非 Windows，无需恢复原厂存储驱动（拔插相机即可正常挂载）".into()])
    }
}

/// 打开系统设备管理器（Windows `devmgmt.msc`）。
#[allow(dead_code)]
pub fn open_device_manager() -> Result<(), String> {
    #[cfg(target_os = "windows")]
    {
        win32_shell_execute("open", "devmgmt.msc", None, None)
            .map_err(|e| format!("打开设备管理器失败: {e}"))
    }
    #[cfg(not(target_os = "windows"))]
    {
        Err("仅 Windows 支持打开设备管理器".into())
    }
}

#[cfg(any(target_os = "windows", test))]
fn base64_utf16le(s: &str) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut bytes = Vec::with_capacity(s.len() * 2);
    for u in s.encode_utf16() {
        bytes.extend_from_slice(&u.to_le_bytes());
    }
    let mut out = String::with_capacity((bytes.len() + 2) / 3 * 4);
    for chunk in bytes.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = if chunk.len() > 1 { chunk[1] as u32 } else { 0 };
        let b2 = if chunk.len() > 2 { chunk[2] as u32 } else { 0 };
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(TABLE[((n >> 18) & 63) as usize] as char);
        out.push(TABLE[((n >> 12) & 63) as usize] as char);
        out.push(if chunk.len() > 1 {
            TABLE[((n >> 6) & 63) as usize] as char
        } else {
            '='
        });
        out.push(if chunk.len() > 2 {
            TABLE[(n & 63) as usize] as char
        } else {
            '='
        });
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn base64_utf16le_matches_powershell_encoding() {
        // "hi" in UTF-16LE = [0x68, 0x00, 0x69, 0x00] -> "aABpAA=="
        assert_eq!(base64_utf16le("hi"), "aABpAA==");
    }

    #[test]
    fn udev_rules_cover_all_zve10_usb_ids() {
        assert!(LINUX_UDEV_RULES_CONTENT.contains("054c"));
        assert!(LINUX_UDEV_RULES_CONTENT.contains("0d95"));
        assert!(LINUX_UDEV_RULES_CONTENT.contains("0336"));
        assert!(LINUX_UDEV_RULES_CONTENT.contains("18d1"));
        assert!(LINUX_UDEV_RULES_CONTENT.contains("4ee0"));
        for rule in LINUX_UDEV_RULES_CONTENT.lines().filter(|line| line.starts_with("SUBSYSTEM")) {
            assert!(rule.contains("idProduct") && !rule.contains("0666"));
        }
    }

    #[test]
    fn zadig_requires_valid_official_signature() {
        assert!(require_zadig_signer(true, "Akeo Consulting\r\n").is_ok());
        assert!(require_zadig_signer(false, "Akeo Consulting").is_err());
        assert!(require_zadig_signer(true, "Other").is_err());
    }

    #[test]
    fn parses_windows_registry_service_values() {
        let sample = "\r\nHKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_054C&PID_0D95\\0001\r\n    Service    REG_SZ    WinUSB\r\n\r\nHKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_054C&PID_0D95\\0002\r\n    Service    REG_SZ    USBSTOR\r\n";
        let svcs = parse_reg_service_values(sample);
        assert_eq!(svcs, vec!["WinUSB".to_string(), "USBSTOR".to_string()]);
    }

    #[test]
    fn matches_composite_usb_keys_and_winusb_inf() {
        assert!(usb_enum_key_matches(
            r"HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\USB\VID_054C&PID_0D95",
            0x054C,
            0x0D95
        ));
        assert!(usb_enum_key_matches(
            r"HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\USB\VID_054C&PID_0D95&MI_00",
            0x054C,
            0x0D95
        ));
        assert!(!usb_enum_key_matches(
            r"HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\USB\VID_054C&PID_0D950",
            0x054C,
            0x0D95
        ));
        assert!(inf_declares_winusb_for(
            "%DeviceName% = USB_Install, USB\\VID_054C&PID_0336\nAddService = WinUSB,0x00000002",
            0x054C,
            0x0336
        ));
    }
}
