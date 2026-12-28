//! 铁律安全护栏（对齐 SPEC §1 与 Python 版 safety.py）。
//!
//! 红线（不可配置、不可绕过）：
//! 1. 常规刷写只允许写入 `nflasha15`（`/usr`，精确 314,572,800 B，起始 LBA `0x16C000`）。
//! 2. `nflasha5`（WBI1 引导头，绝对扇区 `0x2C000`）、`nflasha3`（内核）、`nflasha7`（rootfs）
//!    在常规路径绝对禁止写入；只有独立双重确认的 `restore_wbi` 可以写 `nflasha5` 的 512 B 头。
//! 3. Wi-Fi 原始 `WR` 写入目标强制白名单 `/dev/nflasha15`。
//! 4. `/setting/BACKUP.BIN` 严禁触碰。

use thiserror::Error;

/// `nflasha15` (`/usr`) 精确字节数（300 MiB）。
pub const EXPECTED_A15_SIZE: u64 = 314_572_800;
/// ext2 / libsparse 逻辑块大小。
pub const SPARSE_BLK: u64 = 4096;
/// `nflasha15` 在 eMMC 上的起始 LBA（512 B 扇区）。
pub const PARTITION_A15_START_LBA: u64 = 0x16C000;
/// WBI1 引导头所在的绝对扇区。
pub const FORBIDDEN_SECTOR_WBI: u64 = 0x2C000;
/// 常规刷写目标分区名。
pub const FLASH_PARTITION: &str = "nflasha15";
/// WBI1 所在分区名。
pub const WBI_PARTITION: &str = "nflasha5";
/// eMMC 扇区大小。
pub const SECTOR_SIZE: u64 = 512;
/// WBI1 引导头长度。
pub const WBI_HEADER_SIZE: usize = 512;
/// 默认分块大小（256 KiB）。
#[allow(dead_code)]
pub const DEFAULT_CHUNK_SIZE: u64 = 256 * 1024;
/// Wi-Fi 允许写入的唯一设备。
pub const ALLOWED_WIFI_DEVICE: &str = "/dev/nflasha15";
/// 严禁触碰的出厂配置备份路径。
pub const FORBIDDEN_BACKUP_PATH: &str = "/setting/BACKUP.BIN";
/// 常规路径绝对禁止写入的分区列表。
pub const FORBIDDEN_PARTITIONS: &[&str] = &["nflasha5", "nflasha3", "nflasha7"];

/// 原厂 `libObj.so` SHA-256（审计提示用，不作为刷写拦截门槛）。
pub const STOCK_LIBOBJ_SHA256: &str =
    "bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea";

/// 已知原厂 `nflasha15` 镜像 SHA-256 集合（FW 2.03 / 2.00-2.01 备份）。
pub const FACTORY_A15_SHA256_SET: &[&str] = &[
    "d9ad99548522727adf140437cc66bbac8e0111bb43eeab4440b8f9370fce4821",
    "cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60",
];

#[derive(Debug, Clone, Error, PartialEq, Eq)]
#[error("安全护栏拦截: {0}")]
pub struct SafetyViolationError(pub String);

#[derive(Debug, Clone, Default, serde::Serialize, serde::Deserialize)]
pub struct SafetyAck {
    pub has_backup: bool,
    pub understands_risk: bool,
    pub confirm_wbi_write: bool,
}

pub fn is_factory_a15_sha256(digest: &str) -> bool {
    let lower = digest.trim().to_ascii_lowercase();
    FACTORY_A15_SHA256_SET.iter().any(|known| *known == lower)
}

fn normalize_partition(partition: &str) -> Result<String, SafetyViolationError> {
    let trimmed = partition.trim();
    if trimmed.is_empty() {
        return Err(SafetyViolationError(format!("非法分区名: {partition:?}")));
    }
    let stripped = trimmed.strip_prefix("/dev/").unwrap_or(trimmed);
    if stripped.is_empty()
        || !stripped
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'_')
    {
        return Err(SafetyViolationError(format!(
            "非法分区名: {partition:?}（只接受 [A-Za-z0-9_]）"
        )));
    }
    Ok(stripped.to_string())
}

fn normalize_remote_path(path: &str) -> Result<String, SafetyViolationError> {
    let trimmed = path.trim();
    if trimmed.is_empty() {
        return Err(SafetyViolationError(format!("非法远端路径: {path:?}")));
    }
    let slash = trimmed.replace('\\', "/");
    let mut collapsed = String::with_capacity(slash.len());
    let mut prev_slash = false;
    for ch in slash.chars() {
        if ch == '/' {
            if !prev_slash {
                collapsed.push('/');
            }
            prev_slash = true;
        } else {
            collapsed.push(ch);
            prev_slash = false;
        }
    }
    Ok(collapsed)
}

/// 常规刷写分区白名单 + WBI1 扇区拦截。
pub fn assert_partition_writable(
    partition: &str,
    start_lba: Option<u64>,
    allow_wbi: bool,
) -> Result<(), SafetyViolationError> {
    let name = normalize_partition(partition)?;
    if FORBIDDEN_PARTITIONS.contains(&name.as_str()) {
        if !(allow_wbi && name == WBI_PARTITION) {
            let reason = match name.as_str() {
                "nflasha5" => "WBI1 引导头（绝对扇区 0x2C000），写坏会导致相机无法开机",
                "nflasha3" => "内核分区（/system）",
                "nflasha7" => "rootfs 分区（/）",
                _ => "受保护分区",
            };
            return Err(SafetyViolationError(format!(
                "分区 {name} 受硬锁保护（{reason}），常规刷写路径绝对禁止写入；WBI1 仅允许通过独立双重确认的 WBI1 恢复操作写回"
            )));
        }
    } else if name != FLASH_PARTITION {
        return Err(SafetyViolationError(format!(
            "分区 {name} 不在常规刷写白名单内；只允许写入 {FLASH_PARTITION}（/usr）"
        )));
    }

    if let Some(lba) = start_lba {
        if !allow_wbi {
            if lba == FORBIDDEN_SECTOR_WBI {
                return Err(SafetyViolationError(
                    "目标起始扇区 0x2C000 是 WBI1 引导头，常规刷写路径禁止写入".into(),
                ));
            }
            if name == FLASH_PARTITION && lba != PARTITION_A15_START_LBA {
                return Err(SafetyViolationError(format!(
                    "{FLASH_PARTITION} 起始 LBA 异常: 0x{lba:x}（期望 0x{PARTITION_A15_START_LBA:x}）"
                )));
            }
        } else if name != WBI_PARTITION {
            return Err(SafetyViolationError(format!(
                "allow_wbi 只允许用于 {WBI_PARTITION}（WBI1 恢复），收到 {name}"
            )));
        }
    }

    Ok(())
}

/// Wi-Fi 原始 `WR` 目标白名单：只允许 `/dev/nflasha15`。
pub fn assert_wifi_target_device(device_path: &str) -> Result<(), SafetyViolationError> {
    let target = device_path.trim();
    if target != ALLOWED_WIFI_DEVICE {
        return Err(SafetyViolationError(format!(
            "Wi-Fi 写入目标 {device_path:?} 不在白名单 [{ALLOWED_WIFI_DEVICE}] 内；Wi-Fi 通道只允许写 /dev/nflasha15（/usr）"
        )));
    }
    Ok(())
}

/// 拦截 `/setting/BACKUP.BIN`（含大小写 / 多余斜杠变体）。
pub fn assert_path_not_forbidden(path: &str) -> Result<(), SafetyViolationError> {
    let normalized = normalize_remote_path(path)?;
    let upper = normalized.to_ascii_uppercase();
    if upper == FORBIDDEN_BACKUP_PATH || upper.contains("/SETTING/BACKUP.BIN") {
        return Err(SafetyViolationError(format!(
            "路径 {path:?} 命中严禁触碰名单（/setting/BACKUP.BIN 是相机出厂备份，禁止读写）"
        )));
    }
    Ok(())
}

/// 镜像尺寸必须精确等于 `nflasha15` 容量（314,572,800 B），且按 4 KiB 及 `chunk_size` 整除。
pub fn assert_valid_image_size(size_bytes: u64, chunk_size: u64) -> Result<(), SafetyViolationError> {
    if size_bytes == 0 {
        return Err(SafetyViolationError("镜像尺寸必须大于 0".into()));
    }
    if size_bytes != EXPECTED_A15_SIZE {
        return Err(SafetyViolationError(format!(
            "镜像尺寸 {size_bytes} B != nflasha15 期望 {EXPECTED_A15_SIZE} B，拒绝写入"
        )));
    }
    if size_bytes % SPARSE_BLK != 0 {
        return Err(SafetyViolationError(format!(
            "镜像尺寸 {size_bytes} B 未按 {SPARSE_BLK} B 对齐"
        )));
    }
    if chunk_size == 0 || chunk_size % SPARSE_BLK != 0 {
        return Err(SafetyViolationError(format!(
            "chunk_size 非法: {chunk_size} B（必须为 4 KiB 的正整数倍）"
        )));
    }
    if size_bytes % chunk_size != 0 {
        return Err(SafetyViolationError(format!(
            "镜像尺寸 {size_bytes} B 无法按 {chunk_size} B 整除（分块不完整）"
        )));
    }
    Ok(())
}

/// 校验用户操作前的二次安全确认。
pub fn validate_safety_ack(ack: &SafetyAck, require_wbi_ack: bool) -> Result<(), SafetyViolationError> {
    let mut missing = Vec::new();
    if !ack.has_backup {
        missing.push("已核实原厂备份");
    }
    if !ack.understands_risk {
        missing.push("已了解刷写风险");
    }
    if !missing.is_empty() {
        return Err(SafetyViolationError(format!(
            "安全确认不完整，必须先勾选: {}",
            missing.join("、")
        )));
    }
    if require_wbi_ack && !ack.confirm_wbi_write {
        return Err(SafetyViolationError(
            "WBI1 写入需要额外勾选高风险双重确认，拒绝执行".into(),
        ));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn allows_nflasha15_at_expected_lba() {
        assert!(assert_partition_writable("nflasha15", Some(PARTITION_A15_START_LBA), false).is_ok());
        assert!(assert_partition_writable("/dev/nflasha15", None, false).is_ok());
    }

    #[test]
    fn blocks_wbi_and_protected_partitions() {
        assert!(assert_partition_writable("nflasha5", None, false).is_err());
        assert!(assert_partition_writable("nflasha3", None, false).is_err());
        assert!(assert_partition_writable("nflasha7", None, false).is_err());
        assert!(assert_partition_writable("nflasha15", Some(FORBIDDEN_SECTOR_WBI), false).is_err());
        assert!(assert_partition_writable("nflasha15", Some(0x16C001), false).is_err());
        assert!(assert_partition_writable("nflasha5", Some(FORBIDDEN_SECTOR_WBI), true).is_ok());
    }

    #[test]
    fn enforces_wifi_and_backup_bin_guardrails() {
        assert!(assert_wifi_target_device("/dev/nflasha15").is_ok());
        assert!(assert_wifi_target_device("/dev/nflasha5").is_err());
        assert!(assert_path_not_forbidden("/setting/BACKUP.BIN").is_err());
        assert!(assert_path_not_forbidden("//setting\\backup.bin").is_err());
        assert!(assert_path_not_forbidden("/log/astra/boot.log").is_ok());
    }

    #[test]
    fn validates_size_and_safety_ack() {
        assert!(assert_valid_image_size(EXPECTED_A15_SIZE, DEFAULT_CHUNK_SIZE).is_ok());
        assert!(assert_valid_image_size(EXPECTED_A15_SIZE - 4096, DEFAULT_CHUNK_SIZE).is_err());
        assert!(assert_valid_image_size(EXPECTED_A15_SIZE, 28 * 1024).is_err());

        let mut ack = SafetyAck::default();
        assert!(validate_safety_ack(&ack, false).is_err());
        ack.has_backup = true;
        ack.understands_risk = true;
        assert!(validate_safety_ack(&ack, false).is_ok());
        assert!(validate_safety_ack(&ack, true).is_err());
        ack.confirm_wbi_write = true;
        assert!(validate_safety_ack(&ack, true).is_ok());
    }
}
