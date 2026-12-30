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
pub const ZADIG_FALLBACK_URL: &str = "https://zadig.akeo.ie/downloads/zadig-2.9.exe";
#[allow(dead_code)]
pub const ZADIG_MIN_BYTES: u64 = 1_000_000;

#[allow(dead_code)]
pub const LINUX_UDEV_RULES_CONTENT: &str = r#"# Sony ZV-E10 Astra Flasher — USB / Fastboot / Pico udev rules
# Copy to /etc/udev/rules.d/99-sony-zve10.rules and run:
#   sudo udevadm control --reload-rules && sudo udevadm trigger
SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="0d95", MODE="0666", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="0336", MODE="0666", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="18d1", ATTR{idProduct}=="4ee0", MODE="0666", TAG+="uaccess"
SUBSYSTEM=="tty", ATTRS{idVendor}=="2e8a", MODE="0666", TAG+="uaccess"
"#;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum DriverStatusKind {
    Ready,
    NeedWinUsb,
    WrongCameraMode,
    InfoOnly,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CameraUsbDriverEntry {
    pub vid_pid: String,
    pub role: String,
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

/// 枚举当前已连接的 ZV-E10 / Fastboot USB 设备及其驱动绑定状态。
pub fn inspect_camera_usb_drivers() -> Vec<CameraUsbDriverEntry> {
    let Ok(devs) = nusb::list_devices() else {
        return Vec::new();
    };
    let mut out = Vec::new();
    for dev in devs {
        let vid = dev.vendor_id();
        let pid = dev.product_id();
        let matched = (vid == SONY_VID && matches!(pid, MSC_PID | SVC_PID | MTP_PID | HID_PID))
            || (vid == FASTBOOT_VID && pid == FASTBOOT_PID);
        if !matched {
            continue;
        }
        let vid_pid = format!("{vid:04X}:{pid:04X}");
        let role = match (vid, pid) {
            (SONY_VID, MSC_PID) => "Sony 大容量存储 (MSC)".to_string(),
            (SONY_VID, SVC_PID) => "Sony 服务模式 (Senser)".to_string(),
            (FASTBOOT_VID, FASTBOOT_PID) => "ZV-E10 Fastboot 模式".to_string(),
            (SONY_VID, MTP_PID) => "Sony MTP/PTP 模式".to_string(),
            (SONY_VID, HID_PID) => "Sony HID 模式".to_string(),
            _ => "USB 设备".to_string(),
        };

        #[cfg(target_os = "windows")]
        let raw_drv = dev.driver().unwrap_or("未绑定").to_string();
        #[cfg(not(target_os = "windows"))]
        let raw_drv = "系统原生 USB".to_string();

        let (status, hint) = if vid == SONY_VID && pid == MTP_PID {
            (
                DriverStatusKind::WrongCameraMode,
                "请在相机菜单将「USB连接」改为「大容量存储」后重插数据线".to_string(),
            )
        } else if vid == SONY_VID && pid == HID_PID {
            (
                DriverStatusKind::WrongCameraMode,
                "相机处于 HID 模式：若刚切过服务模式说明 054C:0336 缺少 WinUSB 驱动".to_string(),
            )
        } else {
            #[cfg(target_os = "windows")]
            {
                if raw_drv.eq_ignore_ascii_case("winusb") {
                    (
                        DriverStatusKind::Ready,
                        "已绑定 WinUSB，可直接连接操作".to_string(),
                    )
                } else if raw_drv.eq_ignore_ascii_case("usbstor") {
                    (
                        DriverStatusKind::NeedWinUsb,
                        "当前为 Windows 存储驱动 USBSTOR，需用 Zadig 替换为 WinUSB（刷完可一键恢复原厂存储驱动）"
                            .to_string(),
                    )
                } else if raw_drv.to_ascii_lowercase().contains("libusb") {
                    (
                        DriverStatusKind::NeedWinUsb,
                        format!(
                            "当前为 {raw_drv}；Astra Flasher 使用 WinUSB，请用 Zadig 切换为 WinUSB"
                        ),
                    )
                } else {
                    (
                        DriverStatusKind::NeedWinUsb,
                        format!("当前驱动为 {raw_drv}，请用 Zadig 安装 WinUSB 驱动"),
                    )
                }
            }
            #[cfg(target_os = "macos")]
            {
                (
                    DriverStatusKind::InfoOnly,
                    "macOS 免装驱动；软件会自动 unmountDisk（严禁手动 eject），独占 USB 如报权限不足请用 sudo 启动"
                        .to_string(),
                )
            }
            #[cfg(all(not(target_os = "windows"), not(target_os = "macos")))]
            {
                (
                    DriverStatusKind::InfoOnly,
                    "Linux 免装驱动；请确保已安装 99-sony-zve10.rules udev 规则或以 sudo 运行"
                        .to_string(),
                )
            }
        };

        out.push(CameraUsbDriverEntry {
            vid_pid,
            role,
            driver_name: raw_drv,
            status,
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

        let bytes = fs::read(&target).map_err(|e| format!("读取 Zadig 校验失败: {e}"))?;
        let sha = sha256_hex(&bytes);
        sink.log(format!(
            "[Driver] Zadig {ZADIG_VERSION} ({} B) SHA-256={sha}",
            bytes.len()
        ));

        sink.update_phase("driver", "正在以管理员权限启动 Zadig...");
        let escaped = target.to_string_lossy().replace('\'', "''");
        let launch_cmd = format!("Start-Process -FilePath '{escaped}' -Verb RunAs");
        let launch = std::process::Command::new("powershell.exe")
            .args(["-NoProfile", "-Command", &launch_cmd])
            .creation_flags(CREATE_NO_WINDOW)
            .output()
            .map_err(|e| format!("启动 Zadig 失败: {e}"))?;
        if !launch.status.success() {
            let err_txt = String::from_utf8_lossy(&launch.stderr).trim().to_string();
            return Err(format!(
                "未能拉起 Zadig（可能取消了 UAC 提权，可手动双击 {}）：{err_txt}",
                target.display()
            ));
        }

        let detected = inspect_camera_usb_drivers();
        let dev_hint = if detected.is_empty() {
            "当前未检测到相机 USB，请先插好数据线并把相机设为「大容量存储」模式".to_string()
        } else {
            detected
                .iter()
                .map(|d| format!("{} ({} -> 当前 {})", d.vid_pid, d.role, d.driver_name))
                .collect::<Vec<_>>()
                .join("；")
        };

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
        // 仅针对 VID_054C&PID_0D95 查询并卸载第三方 oem*.inf，再触发 pnputil /scan-devices 恢复 USBSTOR
        let inner_ps = r#"
$devs = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'USB\\VID_054C&PID_0D95' }
$removed = @()
foreach ($d in $devs) {
    $infProp = Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue
    $inf = if ($infProp) { [string]$infProp.Data } else { '' }
    & pnputil.exe /remove-device $d.InstanceId | Out-Null
    if ($inf -match '^oem\d+\.inf$') {
        & pnputil.exe /delete-driver $inf /uninstall /force | Out-Null
        $removed += $inf
    }
}
& pnputil.exe /scan-devices | Out-Null
"#;
        let encoded = base64_utf16le(inner_ps);
        let launcher = format!(
            "Start-Process -FilePath 'powershell.exe' -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-EncodedCommand','{encoded}' -Verb RunAs -Wait"
        );
        let out = std::process::Command::new("powershell.exe")
            .args(["-NoProfile", "-Command", &launcher])
            .creation_flags(CREATE_NO_WINDOW)
            .output()
            .map_err(|e| format!("拉起管理员恢复驱动失败: {e}"))?;
        if !out.status.success() {
            let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
            return Err(format!("恢复原厂驱动未完成（可能取消了 UAC 提权）: {err}"));
        }
        sink.log("[Driver] 已执行 054C:0D95 原厂存储驱动恢复与设备重新扫描");
        Ok(vec![
            "已针对 054C:0D95 执行自定义 WinUSB 卸载并触发 Windows 重新扫描硬件".into(),
            "请拔插相机 USB 线，相机即会恢复为原厂「大容量存储 (USBSTOR)」正常读取 SD 卡".into(),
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
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        std::process::Command::new("cmd.exe")
            .args(["/C", "start", "", "devmgmt.msc"])
            .creation_flags(CREATE_NO_WINDOW)
            .spawn()
            .map_err(|e| format!("打开设备管理器失败: {e}"))?;
        Ok(())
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
    }
}
