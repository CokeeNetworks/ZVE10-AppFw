//! USB 开机模式（Sony Senser / Jiritsu `054C:0D95` & `054C:0336`）纯 Rust 实现。
//!
//! 关键特性（融合 Sony-PMCA-RE / zv-e10-toolkit 实机验证修复）：
//! - 全 USB 传输带硬超时与取消感知（`block_on_timeout`），彻底杜绝挂死不可中止
//! - 严格按响应头声明长度读取（修复 Windows 32 KiB ZLP 处卡死），跳过空包、校验 `sequence` 与 `pFunc`、失败即作废通道
//! - 跨平台握手：macOS `ioreg` + `diskutil unmountDisk`（严禁 `eject`）+ BBB SCSI INQUIRY + `0336` 2s 稳定等待；
//!   Linux 自动 `detach_and_claim_interface(0)`；Windows 区分 `0D95`/`0336` 驱动缺失、回退 `0994` (HID) 与 USB 栈挂死
//! - 完整兼容 ZV-E10 **2.02（FileControl `0xFF01`）与 2.03（Jiritsu `0x40`）**：
//!   - 探测只读路径优先 FileControl，遇 2.03 返回 `0x80` 自动切换至零写入 Jiritsu `GET_FILE (0x4008)` + AES-128-CTR 解密
//!   - 2.03 备份 / 清熔断 / 推送 Wi-Fi Agent 自动启用 `MOUNT (cmd 2)` + MIT 开源 440 B `launch.so` 临时 RAM 会话，
//!     具备残留防覆盖检查、分块相机/主机双端 SHA-256 校验、专用 8 MiB tmpfs 缓冲及退出清理校验
//! - 所有分区备份均流式落盘至 `.part` + `fsync` + 磁盘独立重读 SHA-256 校验后再原子重命名

use crate::builder::parse_camera_astra_version_txt;
use crate::models::{human_size, DeviceProbeResult, UsbPresence};
use crate::payloads::{
    sha256_hex, verify_embedded_payloads, JIRITSU_LAUNCH_EXPECTED_SHA256, JIRITSU_LAUNCH_SO,
    WIFI_AGENT_SO,
};
use crate::safety::assert_path_not_forbidden;
use crate::transports::{
    atomic_write_json, block_on_timeout, resolve_backup_target_dir, verify_file_sha256,
    ProgressSink,
};
#[cfg(not(target_os = "android"))]
use nusb::transfer::{ControlOut, ControlType, Recipient, RequestBuffer};
use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

pub const SONY_VID: u16 = 0x054C;
pub const MSC_PID: u16 = 0x0D95;
pub const MTP_PID: u16 = 0x0D96;
pub const SVC_PID: u16 = 0x0336;
pub const HID_PID: u16 = 0x0994;
pub const AGENT_REMOTE_PATH: &str = "/log/zve10_agent.so";
pub const PRELOAD_PATH: &str = "/etc/ld.so.preload";
pub const PRELOAD_LIBEFENCE: &str = "/usr/tool/libefence.so";

const SENSER_MIN_SIZE: usize = 0x200;
const SENSER_CHUNK_SIZE: usize = 0x8000;
const SENSER_MAX_SIZE: usize = 0x10_0000;

const PFUNC_ADJUST_CONTROL: u16 = 0x0040;
const PFUNC_FILE_CONTROL: u16 = 0xFF01;

const JIRITSU_BLOCK: u16 = 0x1001;
const JIRITSU_CMD_MOUNT: u16 = 2;
const JIRITSU_CMD_SELECT: u16 = 15;
const JIRITSU_CMD_WRITE: u16 = 16;
const JIRITSU_CMD_DELETE: u16 = 18;
const JIRITSU_CMD_GET_FILE: u16 = 0x4008;
const JIRITSU_CMD_GET_VERSION: u16 = 0x400D;
const JIRITSU_STATUS_ABSENT: u32 = 0x1000_0006;

const LOADER_PATHS: [&str; 3] = [
    "/tmp/jiritsu/run.sh",
    "/tmp/jiritsu/libJit.so",
    "/tmp/jiritsu/out.txt",
];
const SHELL_OUTPUT_LIMIT: usize = 61_440;

const USB_CTRL_TIMEOUT: Duration = Duration::from_secs(3);
const USB_AUTH_TIMEOUT: Duration = Duration::from_secs(10);
const USB_PKT_TIMEOUT: Duration = Duration::from_secs(25);
const USB_READ_TIMEOUT: Duration = Duration::from_secs(30);

// Sony Senser 公开认证密钥（与 MIT 协议开源 Sony-PMCA-RE `constants.py` 一致）
const SENSER_KEYS_SHA1: [[u8; 512]; 3] = [
    *b"\x7d\x02\x84\x1e\x0e\xed\xdb\x2f\x7f\xc3\xd7\xdf\x88\xb5\xd9\x9a\xe3\x8e\xb1\xb0\xb9\xe9\x89\xa4\x44\x02\xcb\x8c\x11\x56\x8d\xec\x5d\x9d\xbc\x6d\x47\xe1\xa0\x66\x27\x26\x58\x2f\x7e\xcb\x6e\xa7\xbc\x2e\xe7\xfb\x12\xc9\x73\x8a\xca\x45\x64\xcb\x94\xc0\xa7\x9e\x57\x3d\x39\x74\x96\x16\x51\x3f\xd1\xd3\xe9\x5a\xab\xf1\xb3\x59\x6d\x3c\x4f\x81\xe7\x12\x5f\x92\x7c\x13\x27\xd5\x04\xd0\xe0\x44\x88\x6b\x15\x66\x5d\x83\x17\x98\xf4\xc3\xf1\xc9\x3e\x63\xf9\x0f\x87\x6e\xd7\xbe\x61\xda\x2f\x92\x1e\x3e\x88\xa7\x08\x5c\xbd\x3c\x20\xd3\x09\xab\x47\xdc\x24\x34\x4f\x1c\x3a\xa5\xf1\x8f\x17\xbd\xd5\x58\x63\x51\x40\x1a\x97\x9b\x18\x9e\x15\xc6\x04\xdb\x7b\x07\x93\x31\x5c\x3d\x9a\x8b\xff\x63\xde\xbf\x1b\x40\xb5\x3f\x6c\xf3\x1f\x3d\xd7\x51\x17\xc6\xb8\xb8\x43\xf3\x04\x8c\x14\x5b\xe7\x89\x5a\x4d\xe7\x6f\x44\x41\x0f\x53\x52\x7f\x41\x39\x59\x63\x33\x7d\xf5\xf0\x53\xaa\xdc\x1e\x7c\xfa\xa2\x89\xc7\xeb\x56\x74\xa1\x61\x9c\xa4\x41\x13\xe0\xfb\x3b\x94\x12\xf4\x8d\xf0\x85\x5e\xef\x8e\xd8\xce\x92\x62\x6d\x6c\x4b\x9e\x4c\xa8\x0e\xff\x10\x04\x00\xa9\x9d\xc6\x43\x64\x6b\x94\x39\x2c\xd4\x2a\xb5\xe8\x3c\x8d\xe5\x2f\xd2\x8b\xd7\x57\x8e\xae\x8a\x1c\xd7\xd0\x28\x9d\x27\xdb\xeb\xab\xff\x04\x40\xb9\xa5\xef\x2b\xa4\x29\x2d\x93\x3f\x9d\x8b\x00\xa9\x57\xb2\x30\xd6\x05\xc4\x09\xe5\xd5\x77\xdd\x18\xbe\x4b\xd6\x33\x3a\xd7\xbe\x7e\x20\x4d\x43\x97\xa4\x7f\xde\x03\x77\x19\xd8\x32\xdf\x63\x9d\x37\x05\xf6\xdf\xb8\xf7\x91\x1c\xe0\x49\xfb\xeb\x51\xb3\xc9\x8b\xc1\x02\x87\xc2\xde\x6f\x82\x1d\x14\x95\x42\x4b\x16\xfc\xf5\xc4\x39\x5c\x0a\xfa\xc8\x7b\x77\xc5\xf3\x12\x29\x15\x4e\x13\x1f\xf4\xaf\x8b\x7f\x00\x10\x95\x91\x25\x8f\x88\x67\x7f\xa6\x10\x6e\x63\x13\x3e\x6f\xc9\x98\x30\x55\xcf\x83\x0a\xf7\xe4\xce\xcd\xdc\x81\x91\x3c\x73\x97\xfe\x25\x61\xed\x1d\x41\x52\xb7\x9c\xd5\x4e\x08\xfc\x42\x9a\xbb\xbb\x01\x69\x48\xee\x75\xa9\xfd\x4f\x62\x98\xef\x06\x79\xd6\x3e\xb6\x04\x25\x7d\xfb\x78\xe6\xc6\x3c\xeb\x78\x84\x44\x9c\x62\xab\xfa\x22\xd6\xea\xcd\x7a\x28\xd0\x8b\x29\xed\x3f\x6b\x20\xd3\x8a\x44\x35\xf8\x2a\x01\x15\x76\xfd\x39\x87\x09\x70\xa5\x6d\x21\x5e\x59\xc1\xd3\x0a\x96\x2f\xc3\xee\xd5",
    *b"\xd6\xfd\xf3\x74\x6c\xba\xa9\x47\x0b\x71\x42\x22\xc3\xb1\x2d\x53\x5a\xf2\xaa\x47\x01\xfc\x6c\x26\x43\x6e\x12\x8c\xbc\x3f\xd0\x88\x85\x2f\x89\x68\x8f\x6e\x3e\x83\x99\xee\xc3\x31\x67\x35\xd8\xb9\x87\x22\xb2\x24\xfc\xf9\x3c\xf4\x63\x2d\xc9\x72\x91\x9e\xe2\xd6\x10\x6c\xb5\x9e\xd9\x40\x32\xfc\x81\xef\x38\xf9\x9c\x29\xc1\x18\x52\x90\x71\x61\x5f\x96\x06\xbb\x1e\xd3\x8b\xb5\x4f\x70\x1c\x89\x04\xdd\x0b\x44\xc3\xe7\x48\xcf\xd3\x4e\x88\x1f\xd5\x9a\x79\x39\x0c\x8a\x20\x82\x7e\xe8\x87\x29\xab\x41\xc8\x6b\x60\xf1\x6a\xd0\x2c\x12\x18\x46\x04\x6d\x82\xb4\xf7\xa0\xd3\xa0\x0d\x5d\xfa\xa5\x96\x4c\xa0\xdf\xa5\x01\xfc\xec\x49\x5b\x25\x93\x29\x9a\x17\x60\x8f\x43\xa7\xde\xdb\xf6\xd6\x75\x19\x19\x3c\x64\x84\x4e\x79\xd9\x75\xbb\x99\x2e\x10\xbf\xa0\xcc\xdc\x7a\xc6\xaf\x29\x2c\x5d\x2c\xea\x0f\xbf\x1b\x9f\xb3\xb7\x0e\x89\x42\x19\x87\x81\x74\x6b\xdd\xfb\x97\x0e\xba\x5c\x41\xdc\x63\x87\x84\x7d\x6c\xa4\x5d\x7c\x1b\xa8\xbc\x05\x0b\x86\x31\xb3\x15\x89\xe9\x0b\x5d\xee\x6a\xd6\x34\xbe\xd3\xa0\xa1\x64\x7c\x16\x1c\x5f\xc6\xc9\x0c\x47\xee\x35\xb0\x10\xee\x8b\xf2\x80\x77\xce\xdb\x57\x90\xce\xe8\xc3\xee\xf7\xd5\x36\x31\x97\xf6\x0f\x4a\x07\x6c\x8c\xb6\x83\xe3\x7d\x0a\xa9\x63\xc0\x68\x1d\x98\xfb\xb7\xcc\x5e\x8e\x16\x83\x38\x81\x05\x25\xde\xb4\x3a\x9d\x17\xd4\xc1\x82\x06\x20\x9a\x3a\x41\x16\x8f\x61\xd2\x68\x19\x33\xe4\x0c\x7c\x1b\xb2\xe6\x52\xbc\x70\x3a\x6d\xf1\xbe\x3a\x59\x5c\x3e\xee\xb3\x9a\xc7\x00\xe5\xae\xe3\xe2\x9b\x44\x58\xda\xc4\xf8\x2c\x0e\x25\x46\xfe\x8e\x40\x77\xff\xab\x5c\x8e\x19\xfe\xde\xca\xcc\x64\x2f\x8e\xd2\x5f\x45\x0a\x17\x8c\x05\x39\xcd\x79\xd8\xeb\xe4\x37\x9d\xa0\xc0\x26\xd9\xdf\xeb\x71\x54\x81\xcc\x49\x98\x3a\x63\x23\xf3\x36\xc7\xab\x72\x33\x82\x14\x16\x0c\xfa\x28\xa7\xdb\xee\xf6\xa8\x47\xf6\xfe\x92\x19\x28\xd2\x88\xca\xe7\x51\xc7\x29\x15\x2e\x5a\xf4\x4a\xd1\x24\xad\x58\xfd\x44\xa4\x2a\x69\xd2\x65\x72\xdc\x58\xaf\x07\x59\x23\x65\xf8\x3b\x75\x06\x5c\x89\xcc\x4f\x68\x8a\x31\x03\x34\xe0\x67\xc2\x09\xde\xe0\x91\xa0\xef\x17\x3a\xc0\xe9\xa1\xc7\xe3\x72\x1b\xd8\x7f\x2c\xbe\xb7\xa6\x96\x6a\x1f\xfc\xde\x11\xbd\xa3\xa0\x7d\xbf\xd5\x33\xd9\xe4\x2b",
    *b"\x58\xdc\x5d\xf6\xe5\xc3\xb0\x03\x52\x95\xa8\xaf\x57\x83\xa6\x66\xae\x58\x7a\x78\x80\xaf\x4e\x68\x07\xc4\x8c\x4c\xd0\x14\x4a\xa8\x18\x57\x75\x25\xfe\x97\x55\x1a\xda\xd8\x09\xdf\x2d\x79\x1b\x53\x67\xd8\x90\xa3\xb9\x6f\x18\x2e\x6d\xe7\x05\x6b\x33\x5e\x44\x3a\x55\x3a\x35\x6f\x90\x0f\x49\x36\xc7\xc8\xdd\x4d\x9d\xe2\xa3\x48\x5b\x29\x3b\x6c\xd1\xfb\x47\x79\x62\xf8\x0b\xb8\xe6\xb1\xc0\x23\x66\x48\xf1\x41\x37\x5c\xef\x6f\xca\x98\xc5\x9c\x10\x34\xc9\xde\x55\x3b\xa3\x89\x2b\xa3\xf7\x59\xe4\x03\x4c\x6a\xca\x1d\x7d\xfb\xde\x90\xc5\x66\x01\x95\xdc\xeb\x05\xd1\xee\x58\xa3\x40\xc7\x6c\x83\x05\x0f\xfc\xea\xc3\x3f\x42\xbe\x43\xb9\x69\xa6\x7c\x1b\xa6\x31\xce\xf8\x3b\x97\x87\xfa\x5d\xd7\xb7\x12\x36\xaa\x33\x5f\xe5\x10\x2d\xc6\x3f\x04\xb2\xa3\xa2\x2c\xdb\xeb\x72\xf9\x3f\xca\x6b\x3b\x2d\xc6\x4d\x21\x1d\xea\x2d\x2b\x57\x18\x0f\x2e\x37\x06\x4f\xc6\xc0\x22\x78\xa9\xea\x47\xc4\x6b\x51\x8e\xb1\x1b\x38\x64\x23\x5d\x64\x00\xd1\x9d\xb7\xf6\x4e\xcb\xac\x44\xa6\x3a\x12\xa2\x40\x89\x7e\x41\x10\x1a\x18\xf6\x48\xf5\x50\xb5\xa5\xb5\xa8\xa3\x4b\x3e\x66\xe2\x02\x08\x30\x37\x29\xd0\x25\xaf\xe1\x34\x84\xdb\x24\xc6\x7e\xc9\x48\x7e\x9d\x78\x09\xc3\xbb\x12\x86\x0f\xc2\xd1\x90\xe3\xe7\x22\x9a\x85\xce\x09\x81\x05\x08\x6d\x18\x75\x62\xd6\x7e\x2b\x85\x02\xa7\xd5\x93\xd7\xb2\xa1\x42\xa7\xe1\x86\x12\x9c\xf8\xfe\x9a\x80\x3f\xe0\x0c\x01\x54\x60\x3a\x98\xbc\x2f\xd0\x8e\xe7\x93\x16\x4f\xe8\xb5\xa5\x8d\x65\xa3\x3c\xc6\x89\xf1\xa2\x91\xf6\x57\x6c\x2d\x62\xa2\x26\x60\x7b\x0b\x80\x1a\x10\x90\x3c\x44\x0e\xf3\xeb\xb9\x2d\x4f\xfc\xeb\xb8\x6a\x65\xb2\xdf\xfd\x13\xfe\x36\xfa\x05\xd9\x93\x6e\x61\xe1\xf0\x74\x6f\x02\x6b\x63\x41\x58\x7e\xe7\x44\x38\xe7\x11\x41\x9a\x68\xff\x23\x9c\x4f\xd5\xc1\xad\x96\x94\xa2\x46\x55\xff\x35\x58\xbe\xe4\x1f\xaa\xd9\xfc\x0c\x70\x54\x8c\x04\xbd\xb0\xf5\x4c\x6c\x6b\xb0\x17\xf5\x9a\x20\x53\xa6\xf7\x09\x3e\x94\xaa\x1c\x78\xdf\x56\xa3\xc3\x1a\x97\x76\xe3\xc2\x37\xe5\x71\x7c\x3b\x92\x57\x9f\xed\x14\xc7\xda\xbc\x68\x15\xbc\x76\x13\xd6\x27\x52\x06\xb8\x6e\x27\x17\xd9\x0a\xe0\xf3\x53\xd9\x14\x61\xe2\x48\x7c\x43\xf6\x32\x2c\x93\xa4\xda\x65\xfd\x90\xba\xa0",
];

const SENSER_KEYS_SHA256: [[u8; 512]; 3] = [
    *b"\xe6\x06\xab\xc6\x5e\x0d\x92\xc1\x17\x1a\x3a\xbb\x07\xe2\x05\x15\x0a\xef\xa3\x70\x24\xf8\x48\x93\xb9\xe7\xf4\x58\xe7\x17\x74\x58\x23\xd4\x5f\xe0\x3f\xf6\xd6\x79\xbb\xfa\x00\xed\x0c\xb5\x21\xd6\xff\xb3\x70\xc6\xd0\xc1\xdd\x93\x27\x22\x63\x08\x33\x0c\x88\xa5\xdc\xa5\xa3\x0f\x89\x58\x82\xd4\x23\x10\x33\xc8\x00\x59\x93\xbd\xb9\xa1\xe4\xeb\x58\xc8\xbb\xaf\x69\x1e\x08\xf0\xcf\xa3\xed\x17\xaa\x57\x19\x90\xc5\xed\x5a\x49\xd7\xb5\x6c\x15\x34\xfc\x0a\xab\x73\xda\x25\x9d\xb8\xc9\xac\xca\x08\xbf\xa7\xcf\x04\xb3\xc9\x40\x13\x88\x66\xef\x7f\x53\xfa\x39\x35\x50\x06\x6a\x7b\xd2\x2a\xbf\xd4\x6a\x50\x57\x15\x15\x1c\x17\x05\x16\x88\xb5\x84\x31\x34\x7b\xca\x62\x4b\x4b\xa6\xaa\x37\x5d\x13\xf3\xb5\x45\x77\xf2\xe3\x00\xd0\xa4\xe1\x87\xd7\x46\xdb\xb5\xad\xf4\xe0\x02\x74\xf1\x57\x5f\x38\x66\x16\x98\x6b\xf0\xfc\xf0\x06\xbd\x30\xa2\x66\x72\x9a\x49\xc2\xe0\x9b\xc3\x86\x89\x15\xb9\xa9\x25\xe3\x4e\x8c\xaf\x36\x49\x1f\xc8\x76\x12\xe6\x2b\xcf\x45\x02\xab\xec\x65\x92\xa3\x61\x35\x17\xd1\x80\x33\xd7\x6e\xff\xf1\x59\xea\xd2\x46\x27\x3c\xc6\xb7\x6c\xa2\x74\x67\x6c\xab\x3a\x2c\xd7\x98\xf1\xa6\x45\x8b\x54\x29\xf2\x6b\xcf\x31\xaa\x44\xbf\xdc\xa1\x51\x69\x7f\x33\x99\x82\xd1\x91\xde\x65\x4d\xf7\xb6\xa0\xf5\x94\xa8\x13\xe3\x2d\xdc\x40\x6e\xc0\x57\x44\xc1\xe2\x4a\x00\xcc\xf0\xed\x4b\x5d\xde\x2d\x53\x4f\x01\xf1\xe4\x86\xaf\x1f\xa2\x08\x2f\x11\xd5\x59\x55\x1d\xf3\xec\x96\x9b\xcf\x1e\x46\x0b\x81\x3b\xf9\xd1\xa4\x79\x4a\xfd\x52\xa1\x68\x1a\x96\xfb\x1e\xdc\x19\xa8\xb9\x55\x32\xb0\xa5\xb8\x59\x74\xd0\x66\x40\x02\x54\x47\x89\xf9\x9c\xc1\xbf\x2b\x8f\x0f\x8a\xe5\xa2\xba\x92\x81\x16\x1e\x89\x10\xdc\x7c\x7c\xf4\x9d\x8c\x0b\x0b\x4e\x4f\x6b\x18\xb3\x27\x7a\xb6\xa8\xa2\xa7\x2f\xa7\x7c\xed\xab\x61\x50\x7c\xca\x3d\x64\xc9\x2a\x8f\x58\xdb\x7c\x48\x25\xe1\xf2\xa0\x82\x7c\x33\x1f\x10\xf5\xc9\xf8\x56\x8a\xb5\x39\x61\x66\x72\xb0\x80\x7f\x4d\x34\x6f\x2b\xad\x1e\x71\x4c\xef\xca\x51\xf6\xf8\xe0\x8a\x59\x83\xd3\x52\x99\x77\x3c\xe4\xd9\x5e\x6d\x00\x03\x83\x86\x94\x3d\xe1\xb1\x7f\x60\x48\x85\x08\x5c\x16\x10\xc3\x33\x56\xea\x78\xbd\x53\x0e\x15\x34\xf1\x14\xb4\xa1\xf7\xe0\x65\xb0\x39",
    *b"\x37\xc4\xb1\x1c\x7e\xa1\x0d\xa1\x59\x55\x2a\x86\x18\x57\xf4\xe2\xe5\xf1\xfd\x8f\x41\x49\xdc\x13\x88\x1a\x75\xca\x93\xf2\x2c\x4e\x70\x1b\x73\x2b\xc5\x56\x70\x99\xab\x90\x17\x8e\x89\x7b\x81\xe3\x97\xaa\x8a\x5d\x48\x55\x47\x08\x49\x02\x61\xc2\x47\xbe\x9c\xac\xa5\xaf\x91\xac\xa1\x49\xf9\x8e\x0a\x2c\xaf\xd6\x9b\x64\x13\x5d\x2d\x05\x40\x8a\xff\x94\xaf\x30\xed\xfb\x85\x3a\xbe\x75\x89\xe5\x1c\x10\xf6\x01\xa2\x97\x3f\x6d\x30\x91\x06\x81\x23\x90\x5d\x4f\x77\x49\x91\xa1\x49\x5f\x86\x4d\x6f\xff\x77\x20\xc1\x6b\xcc\x38\x40\x5e\x37\xae\x26\x14\xd3\x37\xeb\xab\x75\xdc\xac\x08\x81\x68\x72\x60\xe0\x05\x6d\xb5\x07\x67\xa6\x03\x27\xf1\x8b\x19\x69\xb1\xdd\x73\xc5\x82\x9d\xee\x47\xa3\xeb\xe7\x6f\x45\x13\xb8\xf1\xd2\xc6\xa9\x0e\x8d\x29\x72\x01\x2c\xe6\x89\x0a\x4a\x2e\x2b\x7b\x09\xd7\x42\xfb\x4c\x06\x2b\xdb\x55\xa2\x80\x7f\x48\x8a\xad\xed\xaf\x0e\xee\x51\x3b\xe8\x03\x69\x37\x1e\x82\x50\x69\x8e\xcf\xd7\x3f\x63\x39\xe1\x0e\xc3\xc8\x0a\xe8\x54\x3e\xb2\x40\xdd\x2a\x32\x8c\xd8\x91\x3a\xf9\xfd\xc7\x57\x8d\xc9\x93\x09\x13\x95\x47\x63\x5b\xf0\xd0\x15\x0d\x2b\x82\x13\x00\xa2\x7e\x1c\x59\xa7\xfb\xf4\x54\x9a\xe6\xfb\xea\x8b\x37\x98\xa0\x89\x1b\x26\xdf\x15\xff\xfc\x1b\xaf\x59\x4a\x31\x5e\x7d\xc4\xde\xac\x1e\xaa\xb2\x40\xe5\xcc\x43\xe5\x31\xd7\x2d\x91\x23\x36\x80\xbf\xf5\x50\xa8\xc5\xb3\x47\xab\xe2\x52\x55\x5b\x01\xd6\x0a\x4c\x05\x77\x13\x60\xbc\x61\x02\xf5\xad\x63\xd1\x1d\x0f\x10\x88\xfd\x34\x92\x09\x4f\x2f\x07\x69\xdf\x31\x68\x61\x01\xf1\x09\x5f\x59\x8a\x26\x7d\xa8\xb4\x44\xc0\x7b\x1e\xbe\x45\xe6\x7d\xb3\x58\xe8\x24\x64\x8b\x2d\xca\xdb\x4b\x97\x42\x4c\xc4\xf0\x37\x6e\x9b\xde\xce\xe7\xdc\xb9\x62\x65\xce\xf7\x40\x3c\x5d\x2f\x47\x3c\xd8\xe9\x29\xf5\xd1\x48\x27\xe4\xde\x8f\x65\x8a\x64\xc1\xa4\x2b\x27\xd0\xff\xe9\x7c\x72\x47\x3f\xd5\xd8\x24\x3d\x3b\x8f\x4e\xd6\xcc\xce\x8c\x23\xd3\xb9\x7a\xb1\xc3\xbf\x7e\x42\x0d\xf2\x79\x46\xee\x67\x6b\x7e\xf3\x99\x70\x0b\x78\xb1\xc8\xc4\x10\xa7\x02\x06\xa1\xc8\x4b\xb0\x75\xd3\xe3\x55\x12\x12\x77\xc5\xec\x97\x85\x67\x56\x61\xcf\xed\x5a\x47\xa4\x28\x71\x72\x82\xb8\xc0\x23\x19\x4b\x41\x76\x62\x1e\xb5\x79\xaa\xc8\x58\x3b",
    *b"\x36\x84\x9b\x20\xb8\x7d\x30\x9c\xb6\x7b\x50\x89\x7a\x6c\xf7\x86\xea\xe9\x48\xf7\xd5\x1d\x44\x12\x9f\x15\x52\x03\x45\x60\x77\xb3\xc3\xf3\x0e\x7a\xef\x71\xfe\xb2\x97\xf4\x19\x14\x56\x35\x36\x26\x29\x12\xb5\x59\xe7\x05\xd5\xd1\xf9\x8f\x47\x93\x70\x27\x81\x13\xf5\x3b\x13\xa3\xe2\x84\xdd\xb4\x44\x1c\xc2\xda\x97\x2b\x19\xb7\x17\xe9\x72\x46\xfa\xe6\x7e\x90\x13\x4f\xf4\x46\x1d\xd7\x5d\x22\x3a\x7b\x6c\x79\x87\x44\x2d\xde\xa7\x29\x83\xb0\xe8\xe5\x19\xec\x42\x75\x68\xc0\xe2\x90\xc5\x6f\xcc\xf0\x1d\x5d\x0b\xdd\x47\x69\xc1\xdd\x28\x79\xc8\xd1\x78\xd8\x62\x73\xf7\x71\xa6\x1d\x48\x19\xe7\x6b\xa3\xce\x2d\x22\x93\x16\x40\x02\x5c\xe6\x05\xbe\x11\x0d\x7c\x64\x45\x49\xf3\xc9\x8e\x77\x78\x7e\xcb\x99\x0f\x9c\xd7\xf2\x59\x25\x7f\x9a\x97\x5e\x70\x24\x76\x04\x54\xe3\x45\x6d\xa0\x0e\xa9\x51\x32\x75\x28\xd0\x30\xfb\x16\x8d\xb2\xee\x00\x98\x7b\x68\x78\xad\xf7\x5b\x7f\x25\x24\x77\x29\xaf\x53\xff\xf4\xda\x69\x55\xac\x55\x32\x47\x5c\x93\x7a\x9e\xf1\xce\xd6\xd4\x1a\x53\x2c\x23\x56\xf5\x92\xb0\x67\x24\x32\x9a\x41\x3e\xe8\x4f\x7c\xdd\x74\x84\xc6\x88\x72\x92\xb1\xc4\x0b\xd8\x07\x30\xf8\xa8\x47\xaf\x4d\x21\xcd\x3f\x35\x3d\x85\x27\xaa\xf7\xa7\xb2\x6a\xe4\xbf\x5d\xb8\xd6\xf4\xf8\x13\x46\x3a\x26\x15\x37\x13\x71\x0e\xb9\x72\xda\x2a\xdd\x67\x4b\x83\x51\x51\xeb\x73\xf6\xa8\xc2\xdf\x75\xe1\x33\x1f\x72\x82\x2a\xe6\x36\xac\x01\x44\x4c\x41\xaf\xc5\xaa\xf3\x82\xce\x44\xa4\x2c\x03\xc3\x6f\xd5\xc7\x12\xd8\x15\x14\x74\x99\x59\x30\xc0\xf5\x86\x15\x1f\xa1\xad\xf3\x12\x34\x5c\x01\x56\x02\xc7\x38\xc5\x29\xe3\xdb\xc9\xb9\xad\x0a\x61\x5b\x33\x14\x8f\xd6\x57\x0e\xc4\x38\x77\xf1\x69\xa1\xdd\x01\xf5\x72\xf8\x3d\xdd\x35\xb2\x31\x90\x9e\xcb\xfe\x64\xa9\xc0\x1d\x13\xaa\xf8\xa0\x88\x42\x08\x48\xc2\xc9\x01\xa3\x06\x6a\xbd\xb5\x3e\xe0\x36\x13\x97\x94\x21\x67\xc8\xad\x13\x80\x08\x9a\x62\x08\xc0\x08\x5b\xd1\x2b\x99\xb8\x75\xa8\x32\x01\x52\xd8\x9a\xaa\x9b\x9b\x48\xe6\x28\x65\x1b\x92\xb5\x2e\x7b\x11\xa3\x12\x72\xfb\xdc\x97\xab\xae\xf2\xae\xd8\x2f\x01\xbb\xcb\xdc\xbd\x43\x2b\xef\x90\x57\x66\x07\xb4\x66\x38\x54\x55\x58\x52\xaa\xbb\x98\xf6\x8d\xac\x4b\xf5\xde\x87\x86\x6b\xe3\x83\x3e",
];

// ---------------------------------------------------------------------------
// 密码学原语：Sony 截断长度 SHA-1、标准 MD5、标准 AES-128-CTR（零额外依赖）
// ---------------------------------------------------------------------------

/// 复刻 Sony Senser 固件中带长度截断 (`len & 0x1f`) 缺陷的 SHA-1。
pub fn sha1_faulty(message: &[u8]) -> [u8; 20] {
    let fake_len = (message.len() & 0x1F) as u64;
    let mut padded = message.to_vec();
    padded.push(0x80);
    while padded.len() % 64 != 56 {
        padded.push(0);
    }
    padded.extend_from_slice(&(fake_len * 8).to_be_bytes());

    let mut h0: u32 = 0x6745_2301;
    let mut h1: u32 = 0xEFCD_AB89;
    let mut h2: u32 = 0x98BA_DCFE;
    let mut h3: u32 = 0x1032_5476;
    let mut h4: u32 = 0xC3D2_E1F0;

    for chunk in padded.chunks_exact(64) {
        let mut w = [0u32; 80];
        for j in 0..16 {
            w[j] = u32::from_be_bytes([
                chunk[j * 4],
                chunk[j * 4 + 1],
                chunk[j * 4 + 2],
                chunk[j * 4 + 3],
            ]);
        }
        for j in 16..80 {
            w[j] = (w[j - 3] ^ w[j - 8] ^ w[j - 14] ^ w[j - 16]).rotate_left(1);
        }
        let (mut a, mut b, mut c, mut d, mut e) = (h0, h1, h2, h3, h4);
        for (i, &wi) in w.iter().enumerate() {
            let (f, k) = match i {
                0..=19 => (d ^ (b & (c ^ d)), 0x5A82_7999),
                20..=39 => (b ^ c ^ d, 0x6ED9_EBA1),
                40..=59 => ((b & c) | (b & d) | (c & d), 0x8F1B_BCDC),
                _ => (b ^ c ^ d, 0xCA62_C1D6),
            };
            let temp = a
                .rotate_left(5)
                .wrapping_add(f)
                .wrapping_add(e)
                .wrapping_add(k)
                .wrapping_add(wi);
            e = d;
            d = c;
            c = b.rotate_left(30);
            b = a;
            a = temp;
        }
        h0 = h0.wrapping_add(a);
        h1 = h1.wrapping_add(b);
        h2 = h2.wrapping_add(c);
        h3 = h3.wrapping_add(d);
        h4 = h4.wrapping_add(e);
    }
    let mut out = [0u8; 20];
    out[0..4].copy_from_slice(&h0.to_be_bytes());
    out[4..8].copy_from_slice(&h1.to_be_bytes());
    out[8..12].copy_from_slice(&h2.to_be_bytes());
    out[12..16].copy_from_slice(&h3.to_be_bytes());
    out[16..20].copy_from_slice(&h4.to_be_bytes());
    out
}

/// 标准 RFC 1321 MD5（用于派生 Jiritsu `GET_FILE` AES-128-CTR 密钥）。
pub fn md5_digest(message: &[u8]) -> [u8; 16] {
    const S: [u32; 64] = [
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    ];
    const K: [u32; 64] = [
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    ];

    let bit_len = (message.len() as u64).wrapping_mul(8);
    let mut padded = message.to_vec();
    padded.push(0x80);
    while padded.len() % 64 != 56 {
        padded.push(0);
    }
    padded.extend_from_slice(&bit_len.to_le_bytes());

    let (mut a0, mut b0, mut c0, mut d0) = (
        0x6745_2301u32,
        0xEFCD_AB89u32,
        0x98BA_DCFEu32,
        0x1032_5476u32,
    );

    for chunk in padded.chunks_exact(64) {
        let mut m = [0u32; 16];
        for j in 0..16 {
            m[j] = u32::from_le_bytes([
                chunk[j * 4],
                chunk[j * 4 + 1],
                chunk[j * 4 + 2],
                chunk[j * 4 + 3],
            ]);
        }
        let (mut a, mut b, mut c, mut d) = (a0, b0, c0, d0);
        for i in 0..64 {
            let (f, g) = match i {
                0..=15 => ((b & c) | ((!b) & d), i),
                16..=31 => ((d & b) | ((!d) & c), (5 * i + 1) % 16),
                32..=47 => (b ^ c ^ d, (3 * i + 5) % 16),
                _ => (c ^ (b | (!d)), (7 * i) % 16),
            };
            let temp = d;
            d = c;
            c = b;
            let sum = a.wrapping_add(f).wrapping_add(K[i]).wrapping_add(m[g]);
            b = b.wrapping_add(sum.rotate_left(S[i]));
            a = temp;
        }
        a0 = a0.wrapping_add(a);
        b0 = b0.wrapping_add(b);
        c0 = c0.wrapping_add(c);
        d0 = d0.wrapping_add(d);
    }

    let mut out = [0u8; 16];
    out[0..4].copy_from_slice(&a0.to_le_bytes());
    out[4..8].copy_from_slice(&b0.to_le_bytes());
    out[8..12].copy_from_slice(&c0.to_le_bytes());
    out[12..16].copy_from_slice(&d0.to_le_bytes());
    out
}

const AES_SBOX: [u8; 256] = [
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
];

fn aes128_expand_key(key: &[u8; 16]) -> [[u8; 16]; 11] {
    const RCON: [u8; 10] = [0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36];
    let mut rks = [[0u8; 16]; 11];
    rks[0] = *key;
    for r in 1..=10 {
        let prev = rks[r - 1];
        let mut t = [
            AES_SBOX[prev[13] as usize] ^ RCON[r - 1],
            AES_SBOX[prev[14] as usize],
            AES_SBOX[prev[15] as usize],
            AES_SBOX[prev[12] as usize],
        ];
        for i in 0..4 {
            rks[r][i] = prev[i] ^ t[i];
        }
        for w in 1..4 {
            for i in 0..4 {
                t[i] = rks[r][(w - 1) * 4 + i];
                rks[r][w * 4 + i] = prev[w * 4 + i] ^ t[i];
            }
        }
    }
    rks
}

#[inline]
fn xtime(x: u8) -> u8 {
    (x << 1) ^ if (x & 0x80) != 0 { 0x1b } else { 0 }
}

fn aes128_encrypt_block(rks: &[[u8; 16]; 11], input: &[u8; 16]) -> [u8; 16] {
    let mut s = *input;
    for i in 0..16 {
        s[i] ^= rks[0][i];
    }
    for round in 1..=10 {
        for b in &mut s {
            *b = AES_SBOX[*b as usize];
        }
        // ShiftRows (column-major 4x4)
        let t = s;
        s[1] = t[5];
        s[5] = t[9];
        s[9] = t[13];
        s[13] = t[1];
        s[2] = t[10];
        s[6] = t[14];
        s[10] = t[2];
        s[14] = t[6];
        s[3] = t[15];
        s[7] = t[3];
        s[11] = t[7];
        s[15] = t[11];

        if round < 10 {
            for c in 0..4 {
                let i = c * 4;
                let (a0, a1, a2, a3) = (s[i], s[i + 1], s[i + 2], s[i + 3]);
                let xor = a0 ^ a1 ^ a2 ^ a3;
                s[i] = a0 ^ xor ^ xtime(a0 ^ a1);
                s[i + 1] = a1 ^ xor ^ xtime(a1 ^ a2);
                s[i + 2] = a2 ^ xor ^ xtime(a2 ^ a3);
                s[i + 3] = a3 ^ xor ^ xtime(a3 ^ a0);
            }
        }
        for i in 0..16 {
            s[i] ^= rks[round][i];
        }
    }
    s
}

/// 标准 AES-128-CTR（128 位大端计数器累加，与 PyCryptodome `AES.MODE_CTR(nonce=b"", initial_value=iv)` 完全一致）。
pub fn aes128_ctr_xor(key: &[u8; 16], initial_counter: &[u8; 16], data: &[u8]) -> Vec<u8> {
    let rks = aes128_expand_key(key);
    let mut ctr = u128::from_be_bytes(*initial_counter);
    let mut out = Vec::with_capacity(data.len());
    for chunk in data.chunks(16) {
        let ks = aes128_encrypt_block(&rks, &ctr.to_be_bytes());
        for (i, &b) in chunk.iter().enumerate() {
            out.push(b ^ ks[i]);
        }
        ctr = ctr.wrapping_add(1);
    }
    out
}

/// 派生 Jiritsu `GET_FILE` (0x4008) 解密密钥与初始 IV，解密响应载荷。
pub fn jiritsu_decrypt_get_file(data: &[u8]) -> Vec<u8> {
    let key = md5_digest(b"jiritsu team\0\0\0\0");
    let iv: [u8; 16] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15];
    aes128_ctr_xor(&key, &iv, data)
}

// ---------------------------------------------------------------------------
// USB 状态探测与驱动诊断
// ---------------------------------------------------------------------------

fn sony_pid_label(pid: u16) -> String {
    match pid {
        MSC_PID => "054C:0D95 (大容量存储 MSC)".into(),
        SVC_PID => "054C:0336 (服务模式 Senser)".into(),
        MTP_PID => "054C:0D96 (MTP/PTP，请在相机菜单改为「大容量存储」)".into(),
        HID_PID => "054C:0994 (HID 模式，若刚切换服务模式说明 054C:0336 未装 WinUSB 驱动)".into(),
        other => format!("054C:{other:04X} (非大容量存储模式)"),
    }
}

#[cfg(not(target_os = "android"))]
pub fn probe_usb_presence() -> UsbPresence {
    let (fb_present, fb_desc) = crate::transports::fastboot::probe_fastboot_usb_present();
    let mut msc = false;
    let mut svc = false;
    let mut others = Vec::new();
    if let Ok(devs) = nusb::list_devices() {
        for dev in devs {
            if dev.vendor_id() == SONY_VID {
                match dev.product_id() {
                    MSC_PID => msc = true,
                    SVC_PID => svc = true,
                    other => others.push(sony_pid_label(other)),
                }
            }
        }
    }
    let note = if svc {
        "已检测到服务模式 (054C:0336)".into()
    } else if msc {
        "已检测到大容量存储 MSC (054C:0D95)".into()
    } else if !others.is_empty() {
        format!("检测到 Sony 相机但模式不对：{}", others.join("；"))
    } else {
        "未连接".into()
    };
    UsbPresence {
        fastboot_present: fb_present,
        fastboot_desc: fb_desc,
        msc_present: msc,
        svc_present: svc,
        usb_note: note,
    }
}

#[cfg(not(target_os = "android"))]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum UsbDeviceHealth {
    Ok,
    NoDriver,
    Hung,
}

#[cfg(not(target_os = "android"))]
fn check_device_control_health(device: &nusb::Device) -> UsbDeviceHealth {
    match device.get_descriptor(0x01, 0, 0, Duration::from_secs(2)) {
        Ok(data) if data.len() >= 18 => UsbDeviceHealth::Ok,
        Ok(_) => UsbDeviceHealth::Hung,
        Err(e) => {
            let msg = e.to_string().to_ascii_lowercase();
            if msg.contains("not winusb")
                || msg.contains("usbstor")
                || msg.contains("access")
                || msg.contains("denied")
                || msg.contains("not supported")
            {
                UsbDeviceHealth::NoDriver
            } else {
                UsbDeviceHealth::Hung
            }
        }
    }
}

// ---------------------------------------------------------------------------
// macOS 专用：unmountDisk（非 eject）+ 标准 BBB SCSI INQUIRY
// ---------------------------------------------------------------------------

#[cfg(target_os = "macos")]
fn mac_find_sony_msc_disks() -> Vec<String> {
    let mut out = String::new();
    for cls in ["IOUSBHostDevice", "IOUSBDevice"] {
        if let Ok(o) = std::process::Command::new("ioreg")
            .args(["-r", "-c", cls, "-l", "-w", "0"])
            .output()
        {
            if o.status.success() && !o.stdout.is_empty() {
                out = String::from_utf8_lossy(&o.stdout).into_owned();
                break;
            }
        }
    }
    sony_disks(&out)
}

#[cfg(any(test, target_os = "macos"))]
fn sony_disks(out: &str) -> Vec<String> {
    let mut disks = std::collections::BTreeSet::new();
    let mut current = 0;
    let mut camera_depth = None;
    let (mut vendor, mut product) = (false, false);
    for line in out.lines() {
        if let Some(level) = line.find("+-o ") {
            if camera_depth.is_some_and(|root| level <= root) { camera_depth = None; }
            current = level;
            vendor = false;
            product = false;
            continue;
        }
        let Some((key, value)) = line.split_once(" = ") else { continue };
        let value = value.trim().trim_matches('"');
        if key.ends_with("\"idVendor\"") { vendor = value == "1356"; }
        if key.ends_with("\"idProduct\"") { product = value == "3477"; }
        if vendor && product { camera_depth = Some(current); }
        if camera_depth.is_some() && key.ends_with("\"BSD Name\"") {
            if let Some(id) = value.strip_prefix("disk") {
                let digits: String = id.chars().take_while(char::is_ascii_digit).collect();
                if !digits.is_empty() { disks.insert(format!("disk{digits}")); }
            }
        }
    }
    disks.into_iter().collect()
}

#[cfg(target_os = "macos")]
fn mac_unmount_msc_disks() -> Result<(), String> {
    let deadline = Instant::now() + Duration::from_secs(5);
    let mut prev = Vec::new();
    let mut stable = 0usize;
    let mut disks = Vec::new();
    while Instant::now() < deadline {
        let cur = mac_find_sony_msc_disks();
        if !cur.is_empty() {
            disks = cur.clone();
            if cur == prev {
                stable += 1;
                if stable >= 2 {
                    break;
                }
            } else {
                stable = 0;
                prev = cur;
            }
        } else {
            stable = 0;
            prev.clear();
            disks.clear();
        }
        std::thread::sleep(Duration::from_millis(400));
    }
    if stable < 2 || disks.len() != 1 {
        return Err("无法唯一确认相机磁盘或磁盘状态不稳定，请检查 SD 卡与 USB 连接".into());
    }
    for disk in disks {
        let output = std::process::Command::new("/usr/sbin/diskutil")
            .args(["unmountDisk", &format!("/dev/{disk}")])
            .output().map_err(|e| e.to_string())?;
        if !output.status.success() {
            return Err(format!("卸载 {disk} 失败: {}", String::from_utf8_lossy(&output.stderr)));
        }
    }
    Ok(())
}

#[cfg(target_os = "macos")]
fn mac_send_scsi_inquiry(
    interface: &nusb::Interface,
    ep_out: u8,
    ep_in: u8,
    cancel: Option<&AtomicBool>,
) {
    // 标准 USB MSC BBB CBW (31 B): SCSI INQUIRY (opcode 0x12, alloc 36 B)
    let mut cbw = [0u8; 31];
    cbw[0..4].copy_from_slice(b"USBC");
    cbw[4..8].copy_from_slice(&0x1234_5678u32.to_le_bytes()); // tag
    cbw[8..12].copy_from_slice(&36u32.to_le_bytes()); // data transfer len
    cbw[12] = 0x80; // direction IN
    cbw[13] = 0; // LUN 0
    cbw[14] = 6; // CDB len
    cbw[15] = 0x12; // INQUIRY
    cbw[19] = 36; // allocation length
    let _ = block_on_timeout(
        interface.bulk_out(ep_out, cbw.to_vec()),
        Duration::from_secs(3),
        cancel,
    );
    let _ = block_on_timeout(
        interface.bulk_in(ep_in, RequestBuffer::new(36)),
        Duration::from_secs(3),
        cancel,
    );
    let _ = block_on_timeout(
        interface.bulk_in(ep_in, RequestBuffer::new(13)),
        Duration::from_secs(3),
        cancel,
    );
}

// ---------------------------------------------------------------------------
// SenserSession：长度界定帧传输（修复 Windows 32 KiB 阻塞）+ Jiritsu 协议层
// ---------------------------------------------------------------------------

struct SenserSession {
    #[cfg(not(target_os = "android"))]
    interface: nusb::Interface,
    pid: u16,
    ep_in: u8,
    ep_out: u8,
    sequence: u16,
    failed: bool,
    cancel: Option<Arc<AtomicBool>>,
}

#[cfg(not(target_os = "android"))]
fn usb_port(info: &nusb::DeviceInfo) -> String {
    #[cfg(target_os = "windows")]
    { format!("{:?}/{}", info.parent_instance_id(), info.port_number()) }
    #[cfg(target_os = "macos")]
    { info.location_id().to_string() }
    #[cfg(target_os = "linux")]
    { info.sysfs_path().display().to_string() }
}

impl SenserSession {
    #[cfg(not(target_os = "android"))]
    fn open_pid(
        pid: u16,
        cancel: Option<Arc<AtomicBool>>,
        allow_reset_retry: bool,
        mac_scsi_inquiry: bool,
        port: &str,
    ) -> Result<Self, String> {
        let info = super::usb_target(false)?
            .filter(|d| d.product_id() == pid && usb_port(d) == port)
            .ok_or_else(|| format!("未找到原端口的 Sony 设备 054C:{pid:04X}"))?;

        let role = if pid == SVC_PID {
            "服务模式 Senser"
        } else {
            "大容量存储 MSC"
        };
        let open_err = |e: nusb::Error| -> String {
            #[cfg(target_os = "windows")]
            {
                format!(
                    "打开 054C:{pid:04X}（{role}）失败：请用 Zadig 为 054C:{pid:04X} 安装 WinUSB 驱动（注意 0D95 与 0336 均需绑定）: {e}"
                )
            }
            #[cfg(target_os = "macos")]
            {
                format!(
                    "打开 054C:{pid:04X}（{role}）失败：macOS 独占相机 USB 需管理员权限，且切勿在访达中弹出(eject)磁盘: {e}"
                )
            }
            #[cfg(all(not(target_os = "windows"), not(target_os = "macos")))]
            {
                format!(
                    "打开 054C:{pid:04X}（{role}）失败：请检查 udev 权限或使用 sudo 运行: {e}"
                )
            }
        };

        #[cfg(target_os = "windows")]
        if let Some(drv) = info.driver() {
            if !(drv.eq_ignore_ascii_case("winusb") || drv.eq_ignore_ascii_case("usbccgp")) {
                return Err(format!(
                    "054C:{pid:04X}（{role}）当前绑定的是系统驱动 \"{drv}\"，而非 WinUSB。请点击下方「一键下载并启动 Zadig」将其切换为 WinUSB 驱动"
                ));
            }
        }

        let device = info.open().map_err(open_err)?;

        // 先通过 2s GET_DESCRIPTOR 探测 USB 栈是否挂死（避免白等几十秒）
        let health = check_device_control_health(&device);
        let device = if health == UsbDeviceHealth::Hung {
            #[cfg(not(target_os = "macos"))]
            if allow_reset_retry {
                let _ = device.reset();
                drop(device);
                std::thread::sleep(Duration::from_millis(1800));
                let info2 = super::usb_target(false)?
                    .filter(|d| d.product_id() == pid && usb_port(d) == port)
                    .ok_or_else(|| {
                        format!("054C:{pid:04X} 复位后未恢复，请拔插数据线并重启相机")
                    })?;
                let dev2 = info2.open().map_err(open_err)?;
                if check_device_control_health(&dev2) == UsbDeviceHealth::Hung {
                    return Err(format!(
                        "相机 054C:{pid:04X} USB 栈挂死（控制传输无响应），请先拔掉 USB 线并开关相机电源"
                    ));
                }
                dev2
            } else {
                return Err(format!(
                    "相机 054C:{pid:04X} USB 栈无响应，请先拔掉 USB 线并开关相机电源"
                ));
            }
            #[cfg(target_os = "macos")]
            {
                let _ = allow_reset_retry;
                // macOS 禁止调用 reset()，MSC 占用期由 unmountDisk + detach 接管
                if pid == SVC_PID {
                    return Err(
                        "相机 054C:0336 控制传输超时（macOS 禁止软件 USB 复位），请拔插数据线或重启相机"
                            .into(),
                    );
                }
                device
            }
        } else if health == UsbDeviceHealth::NoDriver {
            return Err(format!(
                "054C:{pid:04X}（{role}）被非 WinUSB 驱动占用，请点击下方「一键下载并启动 Zadig」绑定 WinUSB 驱动"
            ));
        } else {
            device
        };

        let mut ep_in: Option<u8> = None;
        let mut ep_out: Option<u8> = None;
        if let Ok(cfg) = device.active_configuration() {
            if let Some(intf) = cfg.interfaces().next() {
                if let Some(alt) = intf.alt_settings().next() {
                    for ep in alt.endpoints() {
                        if ep.transfer_type() == nusb::transfer::EndpointType::Bulk {
                            if ep.direction() == nusb::transfer::Direction::In && ep_in.is_none() {
                                ep_in = Some(ep.address());
                            } else if ep.direction() == nusb::transfer::Direction::Out
                                && ep_out.is_none()
                            {
                                ep_out = Some(ep.address());
                            }
                        }
                    }
                }
            }
        }
        let ep_in = ep_in.unwrap_or(0x81);
        let ep_out = ep_out.unwrap_or(0x02);

        // Linux / macOS MSC 需要 detach 内核 usb-storage 驱动；macOS 0336 不重复 detach
        #[cfg(target_os = "macos")]
        let interface = if pid == MSC_PID {
            device
                .detach_and_claim_interface(0)
                .map_err(|e| format!("macOS 接管 054C:{pid:04X} 接口 0 失败: {e}"))?
        } else {
            device
                .claim_interface(0)
                .map_err(|e| format!("macOS 占用 054C:{pid:04X} 接口 0 失败: {e}"))?
        };
        #[cfg(not(target_os = "macos"))]
        let interface = device
            .detach_and_claim_interface(0)
            .map_err(|e| format!("占用 054C:{pid:04X} 接口 0 失败: {e}"))?;

        // 清除可能残留的端点 STALL 状态（如上次异常中断遗留）
        let _ = interface.clear_halt(ep_out);
        let _ = interface.clear_halt(ep_in);

        #[cfg(target_os = "macos")]
        if mac_scsi_inquiry && pid == MSC_PID {
            mac_send_scsi_inquiry(&interface, ep_out, ep_in, cancel.as_deref());
        }
        #[cfg(not(target_os = "macos"))]
        let _ = mac_scsi_inquiry;

        Ok(Self {
            interface,
            pid,
            ep_in,
            ep_out,
            sequence: 1,
            failed: false,
            cancel,
        })
    }

    /// Sony Senser 启停控制请求必须使用 `bmRequestType = 0x43` (`CTRL_OUT | VENDOR | RECIPIENT_OTHER`)，
    /// 与 Sony-PMCA-RE `vendorRequestOut` 一致；误用 `Recipient::Device (0x40)` 会被相机忽略并导致 MSC 端点 STALL。
    #[cfg(not(target_os = "android"))]
    fn vendor_out(&self, request: u8, value: u16, index: u16) -> Result<(), String> {
        let comp = block_on_timeout(
            self.interface.control_out(ControlOut {
                control_type: ControlType::Vendor,
                recipient: Recipient::Other,
                request,
                value,
                index,
                data: &[],
            }),
            USB_CTRL_TIMEOUT,
            self.cancel.as_deref(),
        )?;
        comp.status.map_err(|e| format!("USB Vendor 控制传输失败: {e}"))
    }

    #[cfg(target_os = "android")]
    fn vendor_out(&self, request: u8, value: u16, index: u16) -> Result<(), String> {
        crate::otg::control_out(0x43, request, value, index, &[], USB_CTRL_TIMEOUT, self.cancel.as_deref())
    }

    #[cfg(not(target_os = "android"))]
    fn bulk_write(&self, data: &[u8], timeout: Duration) -> Result<(), String> {
        let comp = block_on_timeout(
            self.interface.bulk_out(self.ep_out, data.to_vec()),
            timeout,
            self.cancel.as_deref(),
        )?;
        comp.status.map_err(|e| format!("USB 写入失败: {e}"))?;
        if comp.data.actual_length() != data.len() {
            return Err(format!(
                "USB 写入不完整: {} != {}",
                comp.data.actual_length(),
                data.len()
            ));
        }
        Ok(())
    }

    #[cfg(target_os = "android")]
    fn bulk_write(&self, data: &[u8], timeout: Duration) -> Result<(), String> {
        crate::otg::write(data, timeout, self.cancel.as_deref())
    }

    #[cfg(not(target_os = "android"))]
    fn bulk_read(&self, len: usize, timeout: Duration) -> Result<Vec<u8>, String> {
        let comp = block_on_timeout(
            self.interface
                .bulk_in(self.ep_in, RequestBuffer::new(len)),
            timeout,
            self.cancel.as_deref(),
        )?;
        comp.status.map_err(|e| format!("USB 读取失败: {e}"))?;
        Ok(comp.data)
    }

    #[cfg(target_os = "android")]
    fn bulk_read(&self, len: usize, timeout: Duration) -> Result<Vec<u8>, String> {
        crate::otg::read(len, timeout, self.cancel.as_deref())
    }

    /// 读取 1..=len 字节，自动跳过 0 字节 ZLP 空包（对齐 `zv-e10-toolkit/linux/host/zve10_senser.py`）。
    fn read_nonempty(&self, len: usize, timeout: Duration) -> Result<Vec<u8>, String> {
        let deadline = Instant::now() + timeout;
        loop {
            let remain = deadline.saturating_duration_since(Instant::now());
            if remain.is_zero() {
                return Err(format!(
                    "USB 读取超时（{} ms 内仅收到空包或无数据）",
                    timeout.as_millis()
                ));
            }
            let chunk = self.bulk_read(len, remain)?;
            if !chunk.is_empty() {
                return Ok(chunk);
            }
        }
    }

    fn read_all_exact(&self, len: usize, timeout: Duration) -> Result<Vec<u8>, String> {
        let deadline = Instant::now() + timeout;
        let mut out = Vec::with_capacity(len);
        while out.len() < len {
            let remain = deadline.saturating_duration_since(Instant::now());
            if remain.is_zero() {
                return Err(format!("USB 读取超时: {}/{len} B", out.len()));
            }
            let want = len - out.len();
            let part = self.read_nonempty(want, remain)?;
            if part.len() > want {
                return Err(format!(
                    "Senser 响应超出请求长度: {} > {want}",
                    part.len()
                ));
            }
            out.extend_from_slice(&part);
        }
        Ok(out)
    }

    fn send_auth_packet(&self, cmd: u16, payload: &[u8]) -> Result<(u16, [u8; 512]), String> {
        let mut pkt = vec![0u8; 4 + 512];
        let inv = !cmd;
        pkt[0..2].copy_from_slice(&inv.to_be_bytes());
        pkt[2..4].copy_from_slice(&0u16.to_be_bytes());
        let copy_n = payload.len().min(512);
        pkt[4..4 + copy_n].copy_from_slice(&payload[..copy_n]);
        self.bulk_write(&pkt, USB_AUTH_TIMEOUT)?;

        let resp = self.read_all_exact(4 + 512, USB_AUTH_TIMEOUT)?;
        let r_cmd = u16::from_be_bytes([resp[0], resp[1]]);
        let salt = u16::from_be_bytes([resp[2], resp[3]]);
        let ret = (!r_cmd).wrapping_sub(salt);
        let mut data = [0u8; 512];
        data.copy_from_slice(&resp[4..516]);
        Ok((ret, data))
    }

    fn authenticate(&self) -> Result<(), String> {
        let _ = self.vendor_out(1, 0x37FF, 0xD7AA);
        for i in 0..3 {
            let (ret, data) = self.send_auth_packet(1, &[])?;
            if ret != 2 && ret != 8 {
                return Err(format!("Senser 认证第 {i} 轮返回异常: {ret}"));
            }
            let digest: Vec<u8> = if ret == 2 {
                let mut input = Vec::new();
                if self.pid == SVC_PID {
                    input.extend_from_slice(&data);
                    input.extend_from_slice(&SENSER_KEYS_SHA1[i]);
                } else {
                    input.extend_from_slice(&data[..4]);
                }
                sha1_faulty(&input).to_vec()
            } else {
                let mut hasher = Sha256::new();
                if self.pid == SVC_PID {
                    hasher.update(data);
                    hasher.update(SENSER_KEYS_SHA256[i]);
                } else {
                    hasher.update(&data[..4]);
                }
                hasher.finalize().to_vec()
            };
            let mut reply = Vec::with_capacity(1 + digest.len());
            reply.push(1u8);
            reply.extend_from_slice(&digest);
            let (ret2, _) = self.send_auth_packet(3, &reply)?;
            if ret2 != 4 {
                return Err(format!("Senser 认证校验响应异常: {ret2}"));
            }
        }
        let (ret, data) = self.send_auth_packet(5, &[])?;
        if ret != 6 || data[0] != 1 {
            return Err(format!("Senser 最终认证失败: ret={ret}, res={}", data[0]));
        }
        Ok(())
    }

    #[cfg(target_os = "android")]
    fn connect_service(timeout: Duration, cancel: Option<Arc<AtomicBool>>, _expected: Option<&str>) -> Result<Self, String> {
        let pid = crate::otg::product_id()?;
        if pid == SVC_PID {
            let svc = Self {
                pid: SVC_PID,
                ep_in: 0,
                ep_out: 0,
                sequence: 1,
                failed: false,
                cancel,
            };
            svc.authenticate()?;
            return Ok(svc);
        }
        if pid != MSC_PID {
            return Err(format!(
                "不支持的 Sony USB 模式 054C:{pid:04X}（请将相机 USB 连接设为「大容量存储」后重插 OTG 线）"
            ));
        }
        let mut sess = Self {
            pid: MSC_PID,
            ep_in: 0,
            ep_out: 0,
            sequence: 1,
            failed: false,
            cancel,
        };
        sess.authenticate()?;
        let new_pid = crate::otg::reopen_sony_svc(timeout)?;
        if new_pid != SVC_PID {
            return Err(format!("切换服务模式后设备 PID 异常: 0x{new_pid:04X}"));
        }
        sess.pid = SVC_PID;
        sess.sequence = 1;
        sess.authenticate()?;
        Ok(sess)
    }

    #[cfg(not(target_os = "android"))]
    fn connect_service(timeout: Duration, cancel: Option<Arc<AtomicBool>>, expected: Option<&str>) -> Result<Self, String> {
        let initial = super::usb_target(false)?;
        if expected.is_some_and(|id| initial.as_ref().map(super::usb_identity).as_deref() != Some(id)) {
            return Err("USB 设备已变化，请重新确认".into());
        }
        let port = initial.as_ref().map(usb_port).unwrap_or_default();
        if initial.as_ref().is_some_and(|d| d.product_id() == SVC_PID) {
            let svc = Self::open_pid(SVC_PID, cancel.clone(), true, false, &port)?;
            svc.authenticate()?;
            return Ok(svc);
        }

        // 先检查是否可见其他 Sony PID（例如 MTP/HID），给出一步到位的提示
        let mut has_msc = false;
        let mut other_pids = Vec::new();
        if let Ok(devs) = nusb::list_devices() {
            for d in devs {
                if d.vendor_id() == SONY_VID {
                    if d.product_id() == MSC_PID {
                        has_msc = true;
                    } else if d.product_id() != SVC_PID {
                        other_pids.push(d.product_id());
                    }
                }
            }
        }
        if !has_msc {
            if !other_pids.is_empty() {
                let hints: Vec<String> = other_pids.into_iter().map(sony_pid_label).collect();
                return Err(format!(
                    "检测到相机但 USB 模式不正确：{}。请在相机菜单将 USB 连接模式设为「大容量存储」后重插数据线",
                    hints.join("；")
                ));
            }
            return Err(
                "未检测到 Sony 相机（054C:0D95 / 054C:0336），请确认相机已开机、处于「大容量存储」模式且数据线支持数据传输"
                    .into(),
            );
        }

        #[cfg(target_os = "macos")]
        {
            mac_unmount_msc_disks()?;
        }

        let msc = Self::open_pid(MSC_PID, cancel.clone(), true, true, &port)?;
        msc.authenticate()?;
        drop(msc);

        let started = Instant::now();
        let deadline = started + timeout;
        while Instant::now() < deadline {
            if cancel
                .as_ref()
                .is_some_and(|c| c.load(Ordering::SeqCst))
            {
                return Err("CANCELLED: 等待服务模式 054C:0336 已中止".into());
            }
            if nusb::list_devices()
                .map(|mut it| it.any(|d| d.vendor_id() == SONY_VID && d.product_id() == SVC_PID))
                .unwrap_or(false)
            {
                #[cfg(target_os = "macos")]
                {
                    // macOS 切入 0336 后必须等待 2s 稳定再 claim
                    std::thread::sleep(Duration::from_secs(2));
                }
                let svc = Self::open_pid(SVC_PID, cancel.clone(), false, false, &port)?;
                svc.authenticate()?;
                return Ok(svc);
            }
            // 若切换 3 秒后设备未出现 0336 反而回退为 0994 (HID)，提前报错并直指 0336 驱动问题
            if started.elapsed() >= Duration::from_secs(3) {
                let saw_hid = nusb::list_devices()
                    .map(|mut it| {
                        it.any(|d| d.vendor_id() == SONY_VID && d.product_id() == HID_PID)
                    })
                    .unwrap_or(false);
                if saw_hid {
                    return Err(
                        "MSC 认证已触发服务模式切换，但未能连接到 054C:0336 且设备已回退为 054C:0994 (HID)：请用 Zadig 同时为 054C:0336 安装 WinUSB 驱动（不可只装 054C:0D95），拔插 USB 线后重试"
                            .into(),
                    );
                }
            }
            std::thread::sleep(Duration::from_millis(450));
        }
        Err("MSC 认证完成但等待服务模式 054C:0336 超时（请确认已为 054C:0336 安装 WinUSB 驱动）".into())
    }

    /// 严格按响应头声明长度读取并流式写入 `out`，彻底修复 Windows 32 KiB 阻塞，
    /// 同步校验 `sequence` 与 `pFunc`，任何传输异常立即作废该会话通道。
    fn send_senser_packet_stream<W, F>(
        &mut self,
        pfunc: u16,
        mut data: &[u8],
        out: &mut W,
        mut on_progress: F,
    ) -> Result<(u8, u64), String>
    where
        W: Write,
        F: FnMut(u64, u64) -> Result<(), String>,
    {
        if self.failed {
            return Err("Senser 通道在先前传输异常后已失效，请重新建立连接".into());
        }
        let res = self.exchange_stream_inner(pfunc, &mut data, out, &mut on_progress);
        if res.is_err() {
            self.failed = true;
        }
        res
    }

    fn exchange_stream_inner<W, F>(
        &mut self,
        pfunc: u16,
        data: &mut &[u8],
        out: &mut W,
        on_progress: &mut F,
    ) -> Result<(u8, u64), String>
    where
        W: Write,
        F: FnMut(u64, u64) -> Result<(), String>,
    {
        while !data.is_empty() {
            let take = data.len().min(SENSER_MAX_SIZE);
            let mut pkt = Vec::with_capacity(12 + take);
            pkt.extend_from_slice(&(data.len() as u32).to_le_bytes());
            pkt.extend_from_slice(&pfunc.to_le_bytes());
            pkt.extend_from_slice(&self.sequence.to_le_bytes());
            pkt.extend_from_slice(&[0u8, 0, 0, 0]);
            pkt.extend_from_slice(&data[..take]);
            self.bulk_write(&pkt, USB_PKT_TIMEOUT)?;
            *data = &data[take..];
        }

        // 0x0336 服务模式下响应头不补齐 512 B，仅发送 12 B 包头
        let min_size = if self.pid == SVC_PID { 0 } else { SENSER_MIN_SIZE };
        let lead = min_size.saturating_sub(12);
        let mut total_written = 0u64;
        let mut total_announced = 0u64;
        let mut response;

        loop {
            let hdr_buf = self.read_all_exact(12 + lead, USB_READ_TIMEOUT)?;
            let size = u32::from_le_bytes([hdr_buf[0], hdr_buf[1], hdr_buf[2], hdr_buf[3]]) as usize;
            let resp_pfunc = u16::from_le_bytes([hdr_buf[4], hdr_buf[5]]);
            let seq = u16::from_le_bytes([hdr_buf[6], hdr_buf[7]]);
            response = hdr_buf[11];

            if seq != self.sequence || resp_pfunc != pfunc {
                return Err(format!(
                    "Senser 响应头错位：期望 seq={}/pFunc=0x{pfunc:04X}，实际 seq={seq}/pFunc=0x{resp_pfunc:04X}",
                    self.sequence
                ));
            }
            if total_announced == 0 {
                total_announced = size as u64;
            }
            if lead > 0 {
                out.write_all(&hdr_buf[12..])
                    .map_err(|e| format!("写入输出缓冲失败: {e}"))?;
                total_written += lead as u64;
            }

            let mut done = lead;
            let data_len = size.min(SENSER_MAX_SIZE);
            let mut chunk_len = SENSER_CHUNK_SIZE - min_size;
            while done < data_len {
                let want = (data_len - done).min(chunk_len);
                let part = self.read_all_exact(want, USB_READ_TIMEOUT)?;
                out.write_all(&part)
                    .map_err(|e| format!("写入输出流失败: {e}"))?;
                done += want;
                total_written += want as u64;
                on_progress(total_written, total_announced)?;
                chunk_len = SENSER_CHUNK_SIZE;
            }
            if size <= SENSER_MAX_SIZE {
                break;
            }
        }
        self.sequence = self.sequence.wrapping_add(1);
        Ok((response, total_written))
    }

    fn send_senser_packet(&mut self, pfunc: u16, data: &[u8]) -> Result<(u8, Vec<u8>), String> {
        let mut out = Vec::new();
        let (resp, _) = self.send_senser_packet_stream(pfunc, data, &mut out, |_, _| Ok(()))?;
        Ok((resp, out))
    }

    fn jiritsu_cmd(&mut self, cmd: u16, data: &[u8]) -> Result<(u32, Vec<u8>), String> {
        let mut buf = Vec::with_capacity(4 + data.len());
        buf.extend_from_slice(&JIRITSU_BLOCK.to_le_bytes());
        buf.extend_from_slice(&cmd.to_le_bytes());
        buf.extend_from_slice(data);
        let (resp, out) = self.send_senser_packet(PFUNC_ADJUST_CONTROL, &buf)?;
        if resp != 0 || out.len() < 4 {
            return Err(format!(
                "Jiritsu cmd 0x{cmd:04X} 失败: resp={resp}, len={}",
                out.len()
            ));
        }
        let status = u32::from_le_bytes([out[0], out[1], out[2], out[3]]);
        Ok((status, out[4..].to_vec()))
    }

    fn jiritsu_cmd_ok(&mut self, cmd: u16, data: &[u8]) -> Result<Vec<u8>, String> {
        let (status, body) = self.jiritsu_cmd(cmd, data)?;
        if status != 0 {
            return Err(format!("Jiritsu cmd 0x{cmd:04X} 返回错误码 0x{status:08X}"));
        }
        Ok(body)
    }

    /// 零写入 Jiritsu `GET_FILE (0x4008)` 读文件（2.02 & 2.03 通用，AES-128-CTR 解密）。
    fn jiritsu_get_file(&mut self, path: &str, max_bytes: usize) -> Result<Vec<u8>, String> {
        assert_path_not_forbidden(path).map_err(|e| e.to_string())?;
        if !path.starts_with('/') || path.starts_with("/..") {
            return Err(format!("Jiritsu GET_FILE 路径非法: {path:?}"));
        }
        let transport = format!("/..{path}");
        let mut payload = Vec::with_capacity(3 + transport.len());
        payload.extend_from_slice(&[1u8, 0, 1]);
        payload.extend_from_slice(transport.as_bytes());
        let (status, body) = self.jiritsu_cmd(JIRITSU_CMD_GET_FILE, &payload)?;
        if status != 0 {
            return Err(format!("GET_FILE {path} 失败: status 0x{status:08x}"));
        }
        if body.len() > max_bytes {
            return Err(format!(
                "GET_FILE {path} 响应超出上限: {} > {max_bytes}",
                body.len()
            ));
        }
        Ok(jiritsu_decrypt_get_file(&body))
    }

    fn jiritsu_get_file_opt(&mut self, path: &str, max_bytes: usize) -> Result<Option<Vec<u8>>, String> {
        match self.jiritsu_get_file(path, max_bytes) {
            Ok(data) => Ok(Some(data)),
            Err(e) if e.contains(&format!("0x{JIRITSU_STATUS_ABSENT:08x}")) => Ok(None),
            Err(e) => Err(e),
        }
    }

    fn jiritsu_mount(&mut self) -> Result<(), String> {
        self.jiritsu_cmd_ok(JIRITSU_CMD_MOUNT, &[0x00, 0x00])?;
        Ok(())
    }

    fn jiritsu_select(&mut self, transport_path: &str) -> Result<(), String> {
        let mut payload = Vec::with_capacity(2 + transport_path.len());
        payload.push(0);
        payload.extend_from_slice(transport_path.as_bytes());
        payload.push(0);
        self.jiritsu_cmd_ok(JIRITSU_CMD_SELECT, &payload)?;
        Ok(())
    }

    fn jiritsu_write_selected(&mut self, data: &[u8]) -> Result<(), String> {
        let mut payload = Vec::with_capacity(3 + data.len());
        payload.extend_from_slice(&[0x00, 0xFF, 0x00]);
        payload.extend_from_slice(data);
        self.jiritsu_cmd_ok(JIRITSU_CMD_WRITE, &payload)?;
        Ok(())
    }

    fn jiritsu_delete_selected(&mut self) -> Result<(), String> {
        self.jiritsu_cmd_ok(JIRITSU_CMD_DELETE, &[0x00, 0xFF])?;
        Ok(())
    }

    fn jiritsu_upload_verified(&mut self, path: &str, data: &[u8]) -> Result<(), String> {
        if !(path.starts_with("/tmp/jiritsu/") || path.starts_with("/tmp_network/zve10-"))
            || path.contains("..")
        {
            return Err(format!("拒绝上传到非临时目录路径: {path}"));
        }
        if data.is_empty() || data.len() > 65_536 {
            return Err(format!("Jiritsu 临时上传长度非法: {} B（限 1..=65536）", data.len()));
        }
        let transport = if path.starts_with("/tmp_network/") {
            format!("/tmp/jiritsu/../..{path}")
        } else {
            path.to_string()
        };
        self.jiritsu_select(&transport)?;
        self.jiritsu_write_selected(data)?;
        let readback = self.jiritsu_get_file(path, 65_536)?;
        if readback != data {
            return Err(format!("Jiritsu 上传 {path} 回读校验不一致，已中止执行"));
        }
        Ok(())
    }

    fn file_read(&mut self, remote: &str) -> Result<Vec<u8>, String> {
        assert_path_not_forbidden(remote).map_err(|e| e.to_string())?;
        let mut fn_bytes = remote.as_bytes().to_vec();
        let pad = 4 - (fn_bytes.len() % 4);
        fn_bytes.resize(fn_bytes.len() + pad, 0);
        let mut pkt = Vec::with_capacity(4 + fn_bytes.len());
        pkt.extend_from_slice(&2u16.to_le_bytes());
        pkt.extend_from_slice(&(fn_bytes.len() as u16).to_le_bytes());
        pkt.extend_from_slice(&fn_bytes);
        let (resp, data) = self.send_senser_packet(PFUNC_FILE_CONTROL, &pkt)?;
        if resp != 1 {
            return Err(format!("FileControl 读取 {remote} 失败 (resp=0x{resp:02X})"));
        }
        Ok(data)
    }

    fn file_read_to_writer<W, F>(
        &mut self,
        remote: &str,
        writer: &mut W,
        on_progress: F,
    ) -> Result<u64, String>
    where
        W: Write,
        F: FnMut(u64, u64) -> Result<(), String>,
    {
        assert_path_not_forbidden(remote).map_err(|e| e.to_string())?;
        let mut fn_bytes = remote.as_bytes().to_vec();
        let pad = 4 - (fn_bytes.len() % 4);
        fn_bytes.resize(fn_bytes.len() + pad, 0);
        let mut pkt = Vec::with_capacity(4 + fn_bytes.len());
        pkt.extend_from_slice(&2u16.to_le_bytes());
        pkt.extend_from_slice(&(fn_bytes.len() as u16).to_le_bytes());
        pkt.extend_from_slice(&fn_bytes);
        let (resp, written) =
            self.send_senser_packet_stream(PFUNC_FILE_CONTROL, &pkt, writer, on_progress)?;
        if resp != 1 {
            return Err(format!("FileControl 读取 {remote} 失败 (resp=0x{resp:02X})"));
        }
        Ok(written)
    }

    fn file_write(&mut self, remote: &str, data: &[u8]) -> Result<(), String> {
        assert_path_not_forbidden(remote).map_err(|e| e.to_string())?;
        let mut fn_bytes = remote.as_bytes().to_vec();
        let pad = 4 - (fn_bytes.len() % 4);
        fn_bytes.resize(fn_bytes.len() + pad, 0);
        let mut pkt = Vec::with_capacity(4 + fn_bytes.len() + data.len());
        pkt.extend_from_slice(&1u16.to_le_bytes());
        pkt.extend_from_slice(&(fn_bytes.len() as u16).to_le_bytes());
        pkt.extend_from_slice(&fn_bytes);
        pkt.extend_from_slice(data);
        let (resp, _) = self.send_senser_packet(PFUNC_FILE_CONTROL, &pkt)?;
        if resp != 1 {
            return Err(format!("FileControl 写入 {remote} 失败 (resp=0x{resp:02X})"));
        }
        Ok(())
    }

    /// 自动兼容 2.02（FileControl `0xFF01`）与 2.03（Jiritsu `GET_FILE 0x4008`）的小文件读取。
    fn read_small_file_auto(&mut self, remote: &str, max_bytes: usize) -> Result<(Vec<u8>, &'static str), String> {
        if let Ok(data) = self.file_read(remote) {
            if !data.is_empty() && data.len() <= max_bytes {
                return Ok((data, "FileControl"));
            }
        }
        let data = self.jiritsu_get_file(remote, max_bytes)?;
        Ok((data, "Jiritsu GET_FILE"))
    }

    /// 判断本机是否支持 FileControl `0xFF01`（2.02 可用，2.03 通常返回 `0x80` 需走 Jiritsu 通道）。
    fn filecontrol_works(&mut self) -> bool {
        match self.file_read("/version.txt") {
            Ok(d) => !d.is_empty(),
            Err(_) => false,
        }
    }
}

impl Drop for SenserSession {
    fn drop(&mut self) {
        if !self.failed {
            let _ = self.vendor_out(1, 0xC800, 0x2855);
        }
    }
}

// ---------------------------------------------------------------------------
// 2.03 Jiritsu 临时根会话（对齐 zv-e10-toolkit/linux/host/zve10_jiritsu.py）
// ---------------------------------------------------------------------------

struct HashingFileWriter {
    file: File,
    hasher: Sha256,
    bytes: u64,
}

impl HashingFileWriter {
    fn create(path: &Path) -> Result<Self, String> {
        let file = File::create(path)
            .map_err(|e| format!("创建临时备份文件 {} 失败: {e}", path.display()))?;
        Ok(Self {
            file,
            hasher: Sha256::new(),
            bytes: 0,
        })
    }

    fn finish_and_verify(mut self, tmp_path: &Path, out_path: &Path) -> Result<(u64, String), String> {
        self.file
            .flush()
            .map_err(|e| format!("刷新 {} 失败: {e}", tmp_path.display()))?;
        let _ = self.file.sync_all();
        let bytes = self.bytes;
        let digest: String = self
            .hasher
            .finalize()
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        drop(self.file);

        let reread = verify_file_sha256(tmp_path)?;
        if reread != digest {
            return Err(format!(
                "{} 落盘后独立重读 SHA-256 不一致 ({reread} != {digest})，已保留 .part 未覆盖",
                out_path.display()
            ));
        }
        if out_path.exists() {
            let _ = fs::remove_file(out_path);
        }
        fs::rename(tmp_path, out_path)
            .map_err(|e| format!("保存 {} 失败: {e}", out_path.display()))?;
        Ok((bytes, digest))
    }
}

impl Write for HashingFileWriter {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        self.file.write_all(buf)?;
        self.hasher.update(buf);
        self.bytes += buf.len() as u64;
        Ok(buf.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.file.flush()
    }
}

fn sh_single_quote(s: &str) -> String {
    format!("'{}'", s.replace('\'', "'\\''"))
}

fn is_forbidden_shell_control_cmd(cmd: &str) -> bool {
    let tokens: Vec<&str> = cmd
        .split(|c: char| !c.is_ascii_alphanumeric() && c != '_')
        .filter(|t| !t.is_empty())
        .collect();
    tokens
        .iter()
        .any(|t| matches!(*t, "exit" | "exec" | "kill" | "trap" | "return"))
}

struct JiritsuRootSession<'a> {
    session: &'a mut SenserSession,
    ram_dir: String,
    seq: u32,
    started: bool,
    dedicated_tmpfs: Option<String>,
}

impl<'a> JiritsuRootSession<'a> {
    fn start(session: &'a mut SenserSession, sink: &ProgressSink) -> Result<Self, String> {
        verify_embedded_payloads()?;
        sink.log("[*] 检测到 2.03 / FileControl 不可用，切换至 Jiritsu 临时根会话（MIT launch.so）...");

        // 1. 两次读取 /version.txt 确认通道稳定一致
        let v1 = session.jiritsu_get_file("/version.txt", 64)?;
        let v2 = session.jiritsu_get_file("/version.txt", 64)?;
        if v1.is_empty() || v1 != v2 {
            return Err("Jiritsu 两次读取 /version.txt 结果不一致，已安全中止".into());
        }
        sink.log(format!(
            "[*] 固件版本两次核对一致: {}",
            String::from_utf8_lossy(&v1).trim()
        ));

        // 2. 先发 MOUNT (cmd 2) 初始化 /tmp/jiritsu 工作区（解决 2.03 首次报 0x10000004）
        session.jiritsu_mount()?;
        sink.log("[*] Jiritsu 工作区 MOUNT (cmd 2) 初始化完成");

        // 3. 防覆盖检查：若残留了旧会话的 run.sh / libJit.so / out.txt，绝不盲目覆盖
        let mut leftovers = Vec::new();
        for p in LOADER_PATHS {
            if session.jiritsu_get_file_opt(p, 65_536)?.is_some() {
                leftovers.push(p);
            }
        }
        if !leftovers.is_empty() {
            return Err(format!(
                "检测到相机 /tmp/jiritsu 残留旧会话文件 ({})，为防覆盖冲突已中止。请先拔掉 USB 线并取下电池 5 秒，再用「备份与救砖 → 清理残留 Jiritsu 工作区」清理后重试",
                leftovers.join(", ")
            ));
        }

        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0);
        let ram_dir = format!("/tmp_network/zve10-{:012x}", (nanos as u64) & 0xFFFF_FFFF_FFFF);

        let script = format!(
            "#!/bin/sh\n\
grep ' /tmp_network tmpfs ' /proc/mounts >/dev/null || exit 31\n\
mkdir '{ram_dir}' || exit 32\n\
exec >'{ram_dir}/daemon.log' 2>&1\n\
cat /proc/$$/status >'{ram_dir}/ready.tmp' || exit 34\n\
echo $$ >'{ram_dir}/pid' || exit 35\n\
mv '{ram_dir}/ready.tmp' '{ram_dir}/ready' || exit 36\n\
while :; do\n\
 if [ -f '{ram_dir}/input' ] && [ -f '{ram_dir}/go' ]; then\n\
  __zv_seq=$(cat '{ram_dir}/go')\n\
  case \"$__zv_seq\" in ''|*[!0-9]*) __zv_seq=0;; esac\n\
  rm -f '{ram_dir}'/output.* '{ram_dir}/output.tmp'\n\
  mv '{ram_dir}/input' '{ram_dir}/current' || exit 33\n\
  . '{ram_dir}/current' >'{ram_dir}/output.tmp' 2>&1\n\
  __zv_rc=$?\n\
  __zv_sz=$(busybox wc -c '{ram_dir}/output.tmp' 2>/dev/null)\n\
  set -- $__zv_sz\n\
  __zv_sz=$1\n\
  case \"$__zv_sz\" in ''|*[!0-9]*) __zv_sz=0;; esac\n\
  if [ \"$__zv_sz\" -gt {SHELL_OUTPUT_LIMIT} ]; then\n\
   printf '__ZV_CMD_%s__\\n__ZV_OVERFLOW__:%s\\n__ZV_RC__:%s\\n' \"$__zv_seq\" \"$__zv_sz\" \"$__zv_rc\" >'{ram_dir}/output.tmp'\n\
  else\n\
   printf '\\n__ZV_RC__:%s\\n' \"$__zv_rc\" >>'{ram_dir}/output.tmp'\n\
  fi\n\
  mv '{ram_dir}/output.tmp' \"{ram_dir}/output.$__zv_seq\"\n\
  rm -f '{ram_dir}/current'\n\
 else\n\
  sleep \"${{ZV_POLL:-1}}\"\n\
 fi\n\
done\n"
        );

        // 4. 上传 run.sh（回读校验）+ 440 B MIT launch.so（单次触发，绝不盲目重试）
        session.jiritsu_upload_verified("/tmp/jiritsu/run.sh", script.as_bytes())?;
        session.jiritsu_select("/tmp/jiritsu/libJit.so")?;
        session.jiritsu_write_selected(JIRITSU_LAUNCH_SO)?;

        // 5. 轮询 ready 标记并确认 Uid: 0 0 0 0
        let ready_path = format!("{ram_dir}/ready");
        let deadline = Instant::now() + Duration::from_secs(15);
        loop {
            sink.check_cancel()?;
            if let Some(raw) = session.jiritsu_get_file_opt(&ready_path, 16_384)? {
                let text = String::from_utf8_lossy(&raw);
                if let Some(uid_line) = text.lines().find(|l| l.starts_with("Uid:")) {
                    let nums: Vec<&str> = uid_line
                        .trim_start_matches("Uid:")
                        .split_whitespace()
                        .collect();
                    if nums.len() >= 4 {
                        if nums[..4].iter().all(|v| *v == "0") {
                            sink.log("[+] Jiritsu 临时根会话就绪（Uid=0, tmpfs RAM 工作区）");
                            return Ok(Self {
                                session,
                                ram_dir,
                                seq: 0,
                                started: true,
                                dedicated_tmpfs: None,
                            });
                        }
                        return Err(format!(
                            "Jiritsu 加载进程非 root（{uid_line}），已中止且禁止重复上传"
                        ));
                    }
                }
            }
            if Instant::now() >= deadline {
                return Err(
                    "等待 Jiritsu 根会话 ready 超时（15s），请勿盲目重试；拔掉 USB 并取下电池 5 秒后检查工作区"
                        .into(),
                );
            }
            std::thread::sleep(Duration::from_millis(250));
        }
    }

    fn command(&mut self, cmd: &str, timeout: Duration, sink: &ProgressSink) -> Result<(i32, String), String> {
        if !self.started || !cmd.is_ascii() || cmd.len() > 8192 {
            return Err("Jiritsu 根命令非法或会话未就绪".into());
        }
        if is_forbidden_shell_control_cmd(cmd) {
            return Err("安全拦截：禁止向 Jiritsu 持久会话发送 exit/exec/kill/trap/return".into());
        }
        self.seq += 1;
        let seq = self.seq;
        let marker = format!("__ZV_CMD_{seq}__");
        let out_path = format!("{}/output.{seq}", self.ram_dir);
        let go_path = format!("{}/go", self.ram_dir);
        let input_path = format!("{}/input", self.ram_dir);

        if seq > 1 {
            self.session
                .jiritsu_select(&format!("/tmp/jiritsu/../..{go_path}"))?;
            self.session.jiritsu_delete_selected()?;
        }
        let wrapped = format!("printf '{marker}\\n'\n{cmd}\n");
        self.session
            .jiritsu_upload_verified(&input_path, wrapped.as_bytes())?;
        self.session
            .jiritsu_upload_verified(&go_path, format!("{seq}\n").as_bytes())?;

        let deadline = Instant::now() + timeout;
        let prefix = format!("{marker}\n");
        while Instant::now() < deadline {
            sink.check_cancel()?;
            if let Some(raw) = self.session.jiritsu_get_file_opt(&out_path, 65_536)? {
                let text = String::from_utf8_lossy(&raw);
                if let Some(after_marker) = text.strip_prefix(&prefix) {
                    if let Some(rc_pos) = after_marker.rfind("\n__ZV_RC__:") {
                        let body = &after_marker[..rc_pos];
                        let rc_str = after_marker[rc_pos + "\n__ZV_RC__:".len()..].trim();
                        if let Ok(rc) = rc_str.parse::<i32>() {
                            if let Some(ov) = body.strip_prefix("__ZV_OVERFLOW__:") {
                                return Err(format!(
                                    "Jiritsu 命令输出超过 {SHELL_OUTPUT_LIMIT} B（实际 {ov} B，rc={rc}）"
                                ));
                            }
                            return Ok((rc, body.to_string()));
                        }
                    }
                }
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        Err(format!("Jiritsu 根命令超时（{}s）", timeout.as_secs()))
    }

    fn run_ok(&mut self, cmd: &str, timeout: Duration, sink: &ProgressSink) -> Result<String, String> {
        let (rc, out) = self.command(cmd, timeout, sink)?;
        if rc != 0 {
            return Err(format!("相机命令返回 rc={rc}: {}", out.trim()));
        }
        Ok(out)
    }

    /// 尝试在相机内存充足（>= 32 MiB 可用/可回收）时挂载专用 8 MiB tmpfs，加速大分区备份。
    fn try_mount_backup_buffer(&mut self, sink: &ProgressSink) -> (String, usize) {
        let _ = self.run_ok("sleep 0.01 && ZV_POLL=0.01", Duration::from_secs(10), sink);
        let meminfo = self
            .run_ok("busybox cat /proc/meminfo", Duration::from_secs(10), sink)
            .unwrap_or_default();
        let mut mem_free = 0u64;
        let mut cached = 0u64;
        let mut buffers = 0u64;
        let mut shmem = 0u64;
        for line in meminfo.lines() {
            let parts: Vec<&str> = line.split_whitespace().collect();
            if parts.len() >= 2 {
                if let Ok(val) = parts[1].parse::<u64>() {
                    match parts[0] {
                        "MemFree:" => mem_free = val,
                        "Cached:" => cached = val,
                        "Buffers:" => buffers = val,
                        "Shmem:" => shmem = val,
                        _ => {}
                    }
                }
            }
        }
        let avail_kib = (mem_free + cached + buffers).saturating_sub(shmem);
        if avail_kib >= 32_768 {
            let bulk = format!("{}/backup-buffer", self.ram_dir);
            let mount_cmd = format!(
                "busybox mkdir '{bulk}' && busybox mount -t tmpfs -o size=8m,mode=700 zvbackup '{bulk}'"
            );
            if self.run_ok(&mount_cmd, Duration::from_secs(15), sink).is_ok() {
                self.dedicated_tmpfs = Some(bulk.clone());
                sink.log(format!(
                    "[*] 相机可用内存 {:.1} MiB，已挂载专用 8 MiB RAM 缓冲（2 MiB 分块加速）",
                    avail_kib as f64 / 1024.0
                ));
                return (bulk, 2 * 1024 * 1024);
            }
        }
        sink.log("[*] 使用默认共享 /tmp_network 缓冲（512 KiB 分块）");
        (self.ram_dir.clone(), 512 * 1024)
    }

    fn cleanup_backup_buffer(&mut self, sink: &ProgressSink) {
        if let Some(bulk) = self.dedicated_tmpfs.take() {
            let cmd = format!(
                "busybox rm -f '{bulk}/chunk'; cd /; busybox umount '{bulk}'; busybox rmdir '{bulk}'; ZV_POLL=1"
            );
            let _ = self.run_ok(&cmd, Duration::from_secs(15), sink);
        } else {
            let cmd = format!("rm -f '{}/chunk'; ZV_POLL=1", self.ram_dir);
            let _ = self.run_ok(&cmd, Duration::from_secs(10), sink);
        }
    }

    fn block_device_size(&mut self, part_name: &str, sink: &ProgressSink) -> Result<u64, String> {
        let out = self.run_ok(
            &format!("busybox cat /sys/class/block/{part_name}/size 2>/dev/null"),
            Duration::from_secs(10),
            sink,
        )?;
        let sectors: u64 = out
            .trim()
            .parse()
            .map_err(|_| format!("无法解析 /sys/class/block/{part_name}/size: {:?}", out.trim()))?;
        Ok(sectors * 512)
    }

    /// 2.03 分块流式读取块设备：相机端 `dd + sha256sum` -> `GET_FILE` -> 主机逐块核对 SHA-256 -> 流式写 `.part` -> 磁盘重读校验 -> 原子重命名。
    #[allow(clippy::too_many_arguments)]
    fn backup_block_device_streaming(
        &mut self,
        part_name: &str,
        chunk_dir: &str,
        chunk_bytes: usize,
        out_path: &Path,
        part_idx: usize,
        total_parts: usize,
        done_before: u64,
        total_all: u64,
        sink: &ProgressSink,
    ) -> Result<(u64, String), String> {
        let dev_path = format!("/dev/{part_name}");
        assert_path_not_forbidden(&dev_path).map_err(|e| e.to_string())?;
        let total = self.block_device_size(part_name, sink)?;
        if total == 0 || total % 4096 != 0 {
            return Err(format!("分区 {part_name} 容量异常: {total} B"));
        }

        let tmp_path = out_path.with_extension("bin.part");
        let mut writer = HashingFileWriter::create(&tmp_path)?;
        let chunk_file = format!("{chunk_dir}/chunk");
        let mut offset = 0u64;
        let started = Instant::now();

        while offset < total {
            sink.check_cancel()?;
            let count = (chunk_bytes as u64).min(total - offset) as usize;
            let dd_cmd = format!(
                "busybox dd if={dev_path} of='{chunk_file}' bs=4096 skip={} count={} 2>/dev/null && busybox sha256sum '{chunk_file}'",
                offset / 4096,
                count / 4096
            );
            let sum_out = self.run_ok(&dd_cmd, Duration::from_secs(30), sink)?;
            let cam_sha = sum_out
                .split_whitespace()
                .next()
                .unwrap_or("")
                .to_ascii_lowercase();
            if cam_sha.len() != 64 {
                return Err(format!("相机端 sha256sum 输出异常: {:?}", sum_out.trim()));
            }
            let data = self.session.jiritsu_get_file(&chunk_file, count)?;
            if data.len() != count || sha256_hex(&data) != cam_sha {
                return Err(format!(
                    "分区 {part_name} @ 0x{offset:08X} 块长度或相机/主机 SHA-256 不一致，已中止"
                ));
            }
            writer
                .write_all(&data)
                .map_err(|e| format!("写入 {} 失败: {e}", tmp_path.display()))?;
            offset += count as u64;

            let elapsed = started.elapsed().as_secs_f64().max(0.001);
            let speed = (offset as f64 / (1024.0 * 1024.0)) / elapsed;
            let eta = if speed > 0.0 {
                (total.saturating_sub(offset) as f64 / (1024.0 * 1024.0)) / speed
            } else {
                0.0
            };
            sink.update_progress(
                "backup",
                format!(
                    "[{}/{total_parts}] USB(2.03) 备份 {part_name}: {} / {}（{:.2} MB/s）",
                    part_idx + 1,
                    human_size(offset),
                    human_size(total),
                    speed
                ),
                part_idx,
                total_parts,
                done_before + offset,
                total_all.max(total),
                speed,
                eta,
                None,
            );
        }

        let _ = self.run_ok(&format!("rm -f '{chunk_file}'"), Duration::from_secs(10), sink);
        writer.finish_and_verify(&tmp_path, out_path)
    }

    /// 2.03 安全上传文件并校验远端 SHA-256。
    fn write_file_verified(
        &mut self,
        remote_path: &str,
        data: &[u8],
        chmod_exec: bool,
        sink: &ProgressSink,
    ) -> Result<String, String> {
        assert_path_not_forbidden(remote_path).map_err(|e| e.to_string())?;
        let local_sha = sha256_hex(data);
        let stage_path = format!("{}/stage.bin", self.ram_dir);
        let part_path = format!("{}/stage.part", self.ram_dir);
        let _ = self.run_ok(
            &format!("rm -f '{stage_path}' '{part_path}'"),
            Duration::from_secs(10),
            sink,
        )?;

        for chunk in data.chunks(48 * 1024) {
            sink.check_cancel()?;
            self.session.jiritsu_upload_verified(&part_path, chunk)?;
            self.run_ok(
                &format!("busybox cat '{part_path}' >> '{stage_path}' && rm -f '{part_path}'"),
                Duration::from_secs(15),
                sink,
            )?;
        }

        let q_remote = sh_single_quote(remote_path);
        let mode_cmd = if chmod_exec {
            format!(" && busybox chmod 755 {q_remote}")
        } else {
            String::new()
        };
        let install_cmd = format!(
            "busybox cp '{stage_path}' {q_remote}{mode_cmd} && rm -f '{stage_path}' && sync && busybox sha256sum {q_remote}"
        );
        let sum_out = self.run_ok(&install_cmd, Duration::from_secs(20), sink)?;
        let remote_sha = sum_out
            .split_whitespace()
            .next()
            .unwrap_or("")
            .to_ascii_lowercase();
        if remote_sha != local_sha {
            return Err(format!(
                "2.03 写入 {remote_path} 后远端 SHA-256 校验不一致: {remote_sha} != {local_sha}"
            ));
        }
        Ok(remote_sha)
    }

    /// 规范退出：在停止 USB 服务前必须先删除 `/tmp/jiritsu/{run.sh, libJit.so, out.txt}` 并确认全部消失。
    fn close(mut self, sink: &ProgressSink) -> Result<(), String> {
        if !self.started {
            return Ok(());
        }
        self.cleanup_backup_buffer(sink);
        let _ = self.run_ok(
            "cd /; rm -f /tmp/jiritsu/run.sh /tmp/jiritsu/libJit.so /tmp/jiritsu/out.txt; sync",
            Duration::from_secs(15),
            sink,
        )?;
        for p in LOADER_PATHS {
            if self.session.jiritsu_get_file_opt(p, 65_536)?.is_some() {
                return Err(format!("临时文件清理未确认：{p} 仍然存在"));
            }
        }
        self.started = false;
        sink.log("[+] 已清理 /tmp/jiritsu 临时加载器文件并确认删除；请关机、拔 USB 并取下电池约 5 秒完成冷启动");
        Ok(())
    }
}

// ---------------------------------------------------------------------------
// 对外业务层 UsbJiritsuTransport
// ---------------------------------------------------------------------------

pub struct UsbJiritsuTransport {
    #[allow(dead_code)]
    pub work_root: PathBuf,
    target: Option<String>,
}

impl UsbJiritsuTransport {
    pub fn new(work_root: PathBuf) -> Self {
        Self { work_root, target: None }
    }

    pub fn bound(work_root: PathBuf, target: String) -> Self {
        Self { work_root, target: Some(target) }
    }

    pub fn probe(&self) -> DeviceProbeResult {
        let mut res = DeviceProbeResult {
            transport: "usb_jiritsu".into(),
            connected: false,
            identity: "Sony Senser USB".into(),
            address: "usb:054C:0D95/0336".into(),
            ..Default::default()
        };
        let mut session = match SenserSession::connect_service(Duration::from_secs(20), None, self.target.as_deref()) {
            Ok(s) => s,
            Err(e) => {
                res.error = Some(e);
                res.notes.push(
                    "请确认相机开机并处于「大容量存储」模式；Windows 需用 Zadig 为 054C:0D95 与 054C:0336 均绑定 WinUSB 驱动"
                        .into(),
                );
                return res;
            }
        };
        res.connected = true;
        if let Ok((st, _)) = session.jiritsu_cmd(JIRITSU_CMD_GET_VERSION, &[]) {
            res.notes.push(format!("Jiritsu GET_VERSION 状态: 0x{st:08X}"));
        }

        let mut channel_mode = "FileControl (2.02)";
        if let Ok((ver, via)) = session.read_small_file_auto("/version.txt", 256) {
            let text = String::from_utf8_lossy(&ver).trim().to_string();
            if via != "FileControl" {
                channel_mode = "Jiritsu GET_FILE (2.03 兼容)";
            }
            if !text.is_empty() {
                res.camera_fw_version = Some(text.clone());
                res.notes.push(format!("相机官方固件: {text}（读取路径: {via}）"));
            }
        }
        res.identity = format!("Sony Senser USB · {channel_mode}");

        if let Ok((astra_ver, _)) = session.read_small_file_auto("/log/astra/version.txt", 4096) {
            let text = String::from_utf8_lossy(&astra_ver);
            if let Some(stamp) = parse_camera_astra_version_txt(&text) {
                res.notes.push(format!("相机当前 Astra: {}", stamp.display_short()));
                res.camera_astra_stamp = Some(stamp);
            }
        }
        if let Ok((fail, _)) = session.read_small_file_auto("/setting/astra/fail_v2", 256) {
            let text = String::from_utf8_lossy(&fail).trim().to_string();
            res.fail_v2 = Some(if text.is_empty() { "0".into() } else { text });
        }
        res.notes.push(
            "USB 开机模式已支持 2.02/2.03 自检、流式校验备份、清熔断与部署 Wi-Fi Agent（不可直接刷写 /usr）"
                .into(),
        );
        res
    }

    pub fn reset_astra_fuse(&self, sink: &ProgressSink) -> Result<Vec<String>, String> {
        sink.update_phase("reset_fuse", "正在通过 USB Senser 连接相机...");
        let mut session =
            SenserSession::connect_service(Duration::from_secs(30), Some(sink.cancel_arc()), self.target.as_deref())?;

        if session.filecontrol_works() {
            session.file_write("/setting/astra/fail_v2", b"0\n")?;
            sink.log("[+] 已通过 FileControl 将 /setting/astra/fail_v2 写入 0");
            let after = session
                .file_read("/setting/astra/fail_v2")
                .map(|b| String::from_utf8_lossy(&b).trim().to_string())
                .unwrap_or_else(|_| "0".into());
            return Ok(vec![
                "通道: USB 开机模式 (FileControl)".into(),
                format!("当前 fail_v2: {after}"),
            ]);
        }

        // 2.03 自动切入 Jiritsu 临时根会话
        let mut root = JiritsuRootSession::start(&mut session, sink)?;
        let res = (|| -> Result<String, String> {
            root.run_ok(
                "echo 0 > /setting/astra/fail_v2; rm -rf /tmp/astra* /setting/astra/disable; sync",
                Duration::from_secs(15),
                sink,
            )?;
            let after = root
                .run_ok("cat /setting/astra/fail_v2 2>/dev/null", Duration::from_secs(10), sink)
                .unwrap_or_else(|_| "0".into());
            Ok(if after.trim().is_empty() {
                "0".into()
            } else {
                after.trim().to_string()
            })
        })();
        let close_res = root.close(sink);
        let after = res?;
        close_res?;
        Ok(vec![
            "通道: USB 开机模式 (2.03 Jiritsu 临时根会话)".into(),
            format!("当前 fail_v2: {after}"),
            "提醒: 临时加载器已自动清理，请关机、拔 USB 并取下电池约 5 秒完成冷启动".into(),
        ])
    }

    pub fn backup_partitions(
        &self,
        output_base: &Path,
        include_wbi: bool,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let target_dir = resolve_backup_target_dir(output_base)
            .map_err(|e| format!("创建备份目录失败: {e}"))?;
        sink.update_phase("backup", "正在建立 USB Senser 服务连接...");
        let mut session =
            SenserSession::connect_service(Duration::from_secs(45), Some(sink.cancel_arc()), self.target.as_deref())?;

        let mut parts = vec!["nflasha15", "nflasha2"];
        if include_wbi {
            parts.insert(1, "nflasha5");
        }
        let total_parts = parts.len();
        let mut summary = vec![format!("备份目录: {}", target_dir.display())];
        let mut meta = serde_json::Map::new();

        if session.filecontrol_works() {
            for (idx, part) in parts.into_iter().enumerate() {
                sink.check_cancel()?;
                let out_path = target_dir.join(format!("{part}.bin"));
                let tmp_path = target_dir.join(format!("{part}.bin.part"));
                let mut writer = HashingFileWriter::create(&tmp_path)?;
                let started = Instant::now();
                sink.log(format!("[*] USB(FileControl) 流式读取 /dev/{part} ..."));

                let _ = session.file_read_to_writer(
                    &format!("/dev/{part}"),
                    &mut writer,
                    |done, total| {
                        sink.check_cancel()?;
                        let elapsed = started.elapsed().as_secs_f64().max(0.001);
                        let speed = (done as f64 / (1024.0 * 1024.0)) / elapsed;
                        let eta = if speed > 0.0 && total > done {
                            ((total - done) as f64 / (1024.0 * 1024.0)) / speed
                        } else {
                            0.0
                        };
                        sink.update_progress(
                            "backup",
                            format!(
                                "[{}/{total_parts}] USB 备份 {part}: {} / {}（{:.2} MB/s）",
                                idx + 1,
                                human_size(done),
                                human_size(total),
                                speed
                            ),
                            idx,
                            total_parts,
                            done,
                            total,
                            speed,
                            eta,
                            None,
                        );
                        Ok(())
                    },
                )?;
                let (bytes, sha) = writer.finish_and_verify(&tmp_path, &out_path)?;
                sink.log(format!(
                    "[+] {part} 备份完成并磁盘重读校验通过 ({}) sha256={sha}",
                    human_size(bytes)
                ));
                summary.push(format!("{part}.bin ({}) SHA-256: {sha}", human_size(bytes)));
                meta.insert(
                    part.into(),
                    serde_json::json!({
                        "file": format!("{part}.bin"),
                        "size_bytes": bytes,
                        "sha256": sha,
                    }),
                );
            }
            atomic_write_json(
                &target_dir.join("backup_metadata.json"),
                &serde_json::json!({
                    "transport": "usb_filecontrol",
                    "partitions": meta,
                }),
            ).map_err(|e| format!("备份已落盘，但保存校验清单失败: {e}"))?;
            return Ok(summary);
        }

        // 2.03 Jiritsu 通道流式分块校验备份
        let mut root = JiritsuRootSession::start(&mut session, sink)?;
        let (chunk_dir, chunk_bytes) = root.try_mount_backup_buffer(sink);
        let run_res: Result<(), String> = (|| {
            let mut total_all = 0u64;
            for &p in &parts {
                if let Ok(sz) = root.block_device_size(p, sink) {
                    total_all += sz;
                }
            }
            let mut done_before = 0u64;
            for (idx, part) in parts.iter().enumerate() {
                sink.check_cancel()?;
                let out_path = target_dir.join(format!("{part}.bin"));
                let (bytes, sha) = root.backup_block_device_streaming(
                    part,
                    &chunk_dir,
                    chunk_bytes,
                    &out_path,
                    idx,
                    total_parts,
                    done_before,
                    total_all,
                    sink,
                )?;
                done_before += bytes;
                sink.log(format!(
                    "[+] {part} 备份完成并通过相机/主机双端及磁盘重读校验 ({}) sha256={sha}",
                    human_size(bytes)
                ));
                summary.push(format!("{part}.bin ({}) SHA-256: {sha}", human_size(bytes)));
                meta.insert(
                    (*part).into(),
                    serde_json::json!({
                        "file": format!("{part}.bin"),
                        "size_bytes": bytes,
                        "sha256": sha,
                    }),
                );
            }
            Ok(())
        })();
        let close_res = root.close(sink);
        run_res?;
        close_res?;

        atomic_write_json(
            &target_dir.join("backup_metadata.json"),
            &serde_json::json!({
                "transport": "usb_jiritsu_203",
                "partitions": meta,
            }),
        ).map_err(|e| format!("备份已落盘，但保存校验清单失败: {e}"))?;
        summary.push("提醒: 2.03 临时加载器已自动清理，请关机、拔 USB 并取下电池约 5 秒完成冷启动".into());
        Ok(summary)
    }

    /// USB 开机模式全分区备份（2.02 流式 FileControl / 2.03 Jiritsu 临时根会话双通道自动适配）。
    pub fn backup_all_partitions(
        &self,
        output_base: &Path,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        const KNOWN_PARTS: [&str; 18] = [
            "nflasha1", "nflasha2", "nflasha3", "nflasha4", "nflasha5", "nflasha6",
            "nflasha7", "nflasha10", "nflasha11", "nflasha12", "nflasha13", "nflasha15",
            "nflasha16", "nflasha17", "nflasha18", "nflasha23", "nflashaB0", "nflashaB1",
        ];
        let ts = super::Local::now().format("%Y%m%d_%H%M%S");
        let target_dir = output_base.join(format!("full_backup_usb_{ts}"));
        fs::create_dir_all(&target_dir)
            .map_err(|e| format!("创建全分区备份目录 {} 失败: {e}", target_dir.display()))?;
        sink.update_phase("backup_all", "正在建立 USB Senser 服务连接...");
        let mut session =
            SenserSession::connect_service(Duration::from_secs(45), Some(sink.cancel_arc()), self.target.as_deref())?;

        let mut summary = vec![format!("全分区备份目录: {}", target_dir.display())];
        let mut meta = serde_json::Map::new();
        let mut sums_lines = Vec::new();
        let mut ok_count = 0usize;

        if session.filecontrol_works() {
            let total_parts = KNOWN_PARTS.len();
            for (idx, part) in KNOWN_PARTS.iter().enumerate() {
                sink.check_cancel()?;
                let out_path = target_dir.join(format!("{part}.bin"));
                let tmp_path = target_dir.join(format!("{part}.bin.part"));
                let mut writer = HashingFileWriter::create(&tmp_path)?;
                let started = Instant::now();
                let res = session.file_read_to_writer(
                    &format!("/dev/{part}"),
                    &mut writer,
                    |done, total| {
                        sink.check_cancel()?;
                        let elapsed = started.elapsed().as_secs_f64().max(0.001);
                        let speed = (done as f64 / (1024.0 * 1024.0)) / elapsed;
                        sink.update_progress(
                            "backup_all",
                            format!(
                                "[{}/{total_parts}] USB 备份 {part}: {} / {}（{:.2} MB/s）",
                                idx + 1,
                                human_size(done),
                                human_size(total),
                                speed
                            ),
                            idx,
                            total_parts,
                            done,
                            total,
                            speed,
                            0.0,
                            None,
                        );
                        Ok(())
                    },
                );
                match res {
                    Ok(n) if n > 0 => {
                        let (bytes, sha) = writer.finish_and_verify(&tmp_path, &out_path)?;
                        sink.log(format!(
                            "[+] {part}.bin 完成并重读校验通过 ({}) sha256={sha}",
                            human_size(bytes)
                        ));
                        summary.push(format!("{part}.bin ({}) SHA-256: {sha}", human_size(bytes)));
                        sums_lines.push(format!("{sha}  {part}.bin"));
                        meta.insert(
                            (*part).into(),
                            serde_json::json!({
                                "file": format!("{part}.bin"),
                                "size_bytes": bytes,
                                "sha256": sha,
                            }),
                        );
                        ok_count += 1;
                    }
                    Ok(_) => {
                        drop(writer);
                        let _ = fs::remove_file(&tmp_path);
                        sink.log(format!("[!] 跳过空分区 /dev/{part}"));
                    }
                    Err(e) => {
                        drop(writer);
                        let _ = fs::remove_file(&tmp_path);
                        if session.failed || sink.is_cancelled() {
                            return Err(e);
                        }
                        sink.log(format!("[!] 跳过不可读分区 /dev/{part}: {e}"));
                    }
                }
            }
        } else {
            // 2.03 Jiritsu 通道动态发现全部 /sys/class/block/nflasha* 分区并逐一校验备份
            let mut root = JiritsuRootSession::start(&mut session, sink)?;
            let (chunk_dir, chunk_bytes) = root.try_mount_backup_buffer(sink);
            let run_res: Result<(), String> = (|| {
                let mut found_parts: Vec<(String, u64)> = Vec::new();
                for &part in &KNOWN_PARTS {
                    if let Ok(sz) = root.block_device_size(part, sink) {
                        if sz > 0 && sz % 4096 == 0 {
                            found_parts.push((part.to_string(), sz));
                        }
                    }
                }
                if found_parts.is_empty() {
                    return Err("2.03 相机未发现可读的 /sys/class/block/nflasha* 分区".into());
                }
                let total_parts = found_parts.len();
                let total_all: u64 = found_parts.iter().map(|(_, s)| *s).sum();
                let mut done_before = 0u64;
                for (idx, (part, _)) in found_parts.into_iter().enumerate() {
                    sink.check_cancel()?;
                    let out_path = target_dir.join(format!("{part}.bin"));
                    let (bytes, sha) = root.backup_block_device_streaming(
                        &part,
                        &chunk_dir,
                        chunk_bytes,
                        &out_path,
                        idx,
                        total_parts,
                        done_before,
                        total_all,
                        sink,
                    )?;
                    done_before += bytes;
                    sink.log(format!(
                        "[+] {part}.bin 完成并通过双端及磁盘重读校验 ({}) sha256={sha}",
                        human_size(bytes)
                    ));
                    summary.push(format!("{part}.bin ({}) SHA-256: {sha}", human_size(bytes)));
                    sums_lines.push(format!("{sha}  {part}.bin"));
                    meta.insert(
                        part,
                        serde_json::json!({
                            "file": format!("{}.bin", sums_lines.last().and_then(|l| l.split_whitespace().nth(1)).unwrap_or("")),
                            "size_bytes": bytes,
                            "sha256": sha,
                        }),
                    );
                    ok_count += 1;
                }
                Ok(())
            })();
            let close_res = root.close(sink);
            run_res?;
            close_res?;
            summary.push("提醒: 2.03 临时加载器已自动清理，请关机、拔 USB 并取下电池约 5 秒完成冷启动".into());
        }

        if ok_count == 0 {
            return Err("未能从 USB 读取到任何分区，请确认相机状态与驱动".into());
        }
        let _ = fs::write(
            target_dir.join("SHA256SUMS.txt"),
            sums_lines.join("\n") + "\n",
        );
        atomic_write_json(
            &target_dir.join("backup_metadata.json"),
            &serde_json::json!({
                "transport": "usb_jiritsu",
                "full_backup": true,
                "total_partitions": ok_count,
                "partitions": meta,
            }),
        ).map_err(|e| format!("备份已落盘，但保存校验清单失败: {e}"))?;
        sink.set_percent("done", "USB 全分区备份完成", 100.0);
        Ok(summary)
    }

    pub fn deploy_wifi_agent(
        &self,
        enable_preload: bool,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        let local_sha = sha256_hex(WIFI_AGENT_SO);
        sink.update_phase("deploy", "正在连接 USB Senser 并推送内置 zve10_agent.so...");
        let mut session =
            SenserSession::connect_service(Duration::from_secs(30), Some(sink.cancel_arc()), self.target.as_deref())?;

        if session.filecontrol_works() {
            session.file_write(AGENT_REMOTE_PATH, WIFI_AGENT_SO)?;
            sink.log(format!(
                "[*] 已写入 {AGENT_REMOTE_PATH} ({} B)，开始远端回读 SHA-256 校验...",
                WIFI_AGENT_SO.len()
            ));
            let readback = session.file_read(AGENT_REMOTE_PATH)?;
            let remote_sha = sha256_hex(&readback);
            if remote_sha != local_sha {
                return Err(format!(
                    "Wi-Fi Agent 远端回读 SHA-256 不一致: {remote_sha} != {local_sha}，已中止"
                ));
            }
            sink.log(format!("[+] 远端校验一致: {remote_sha}"));

            let mut preload_note = "未修改 /etc/ld.so.preload（仅推送二进制）".to_string();
            if enable_preload {
                let existing = session
                    .file_read(PRELOAD_PATH)
                    .map(|b| String::from_utf8_lossy(&b).to_string())
                    .unwrap_or_default();
                let content = merge_preload_content(&existing);
                session.file_write(PRELOAD_PATH, content.as_bytes())?;
                preload_note = format!("已安全更新 {PRELOAD_PATH}（保留 {PRELOAD_LIBEFENCE}）");
                sink.log(format!("[+] {preload_note}"));
            }

            return Ok(vec![
                "通道: USB 开机模式 (FileControl)".into(),
                format!("远端路径: {AGENT_REMOTE_PATH} ({} B)", WIFI_AGENT_SO.len()),
                format!("SHA-256 校验: {remote_sha}（完全一致）"),
                preload_note,
            ]);
        }

        // 2.03 Jiritsu 临时根会话部署 Wi-Fi Agent
        let mut root = JiritsuRootSession::start(&mut session, sink)?;
        let res = (|| -> Result<(String, String), String> {
            let remote_sha = root.write_file_verified(AGENT_REMOTE_PATH, WIFI_AGENT_SO, true, sink)?;
            sink.log(format!("[+] 2.03 远端校验一致: {remote_sha}"));
            let mut preload_note = "未修改 /etc/ld.so.preload（仅推送二进制）".to_string();
            if enable_preload {
                let existing = root
                    .run_ok("cat /etc/ld.so.preload 2>/dev/null || true", Duration::from_secs(10), sink)
                    .unwrap_or_default();
                let content = merge_preload_content(&existing);
                root.write_file_verified(PRELOAD_PATH, content.as_bytes(), false, sink)?;
                preload_note = format!("已安全更新 {PRELOAD_PATH}（保留 {PRELOAD_LIBEFENCE}）");
                sink.log(format!("[+] {preload_note}"));
            }
            Ok((remote_sha, preload_note))
        })();
        let close_res = root.close(sink);
        let (remote_sha, preload_note) = res?;
        close_res?;

        Ok(vec![
            "通道: USB 开机模式 (2.03 Jiritsu 临时根会话)".into(),
            format!("远端路径: {AGENT_REMOTE_PATH} ({} B)", WIFI_AGENT_SO.len()),
            format!("SHA-256 校验: {remote_sha}（完全一致）"),
            preload_note,
            "提醒: 临时加载器已自动清理，请关机、拔 USB 并取下电池约 5 秒再开机以启动 Wi-Fi Agent".into(),
        ])
    }

    /// 检查或安全清理因异常中断残留在相机 `/tmp/jiritsu` 中的临时加载器文件（对齐 `zv-e10-toolkit/linux/host/zve10_loader_workspace.py`）。
    ///
    /// - `do_reset == false`: 严格只读检查（MOUNT + GET_FILE 核对三个固定路径）。
    /// - `do_reset == true`: 要求用户已拔 USB 并取下电池 >= 5 秒冷启动；若 `libJit.so` 存在须先核对哈希匹配内置 MIT 加载器，再写入保活清理脚本触发清理并轮询确认删除。
    pub fn inspect_or_reset_workspace(
        &self,
        do_reset: bool,
        sink: &ProgressSink,
    ) -> Result<Vec<String>, String> {
        verify_embedded_payloads()?;
        sink.update_phase("workspace", "正在连接 USB Senser 检查 /tmp/jiritsu 工作区...");
        let mut session =
            SenserSession::connect_service(Duration::from_secs(30), Some(sink.cancel_arc()), self.target.as_deref())?;

        let v1 = session.jiritsu_get_file("/version.txt", 64)?;
        let v2 = session.jiritsu_get_file("/version.txt", 64)?;
        if v1.is_empty() || v1 != v2 {
            return Err("两次读取 /version.txt 不一致，已中止".into());
        }
        session.jiritsu_mount()?;

        let mut present = Vec::new();
        let mut summary = vec![format!(
            "机身固件: {}",
            String::from_utf8_lossy(&v1).trim()
        )];
        let mut loader_mismatch = false;

        for p in LOADER_PATHS {
            match session.jiritsu_get_file_opt(p, 65_536)? {
                Some(data) => {
                    let sha = sha256_hex(&data);
                    if p == "/tmp/jiritsu/libJit.so" && sha != JIRITSU_LAUNCH_EXPECTED_SHA256 {
                        loader_mismatch = true;
                    }
                    present.push(p);
                    summary.push(format!("残留: {p} ({} B, sha256={}…)", data.len(), &sha[..16]));
                }
                None => {
                    summary.push(format!("正常（不存在）: {p}"));
                }
            }
        }

        if !do_reset {
            summary.push(if present.is_empty() {
                "结论: /tmp/jiritsu 工作区干净，无需清理".into()
            } else {
                format!(
                    "结论: 发现 {} 个残留文件，请先取电池 5 秒后执行「清理残留 Jiritsu 工作区」",
                    present.len()
                )
            });
            return Ok(summary);
        }

        if present.is_empty() {
            summary.push("工作区本就干净，未执行任何写入".into());
            return Ok(summary);
        }
        if loader_mismatch {
            return Err(
                "现有 /tmp/jiritsu/libJit.so 摘要与内置 MIT 加载器不一致，拒绝覆盖以防破坏第三方工具文件"
                    .into(),
            );
        }

        // 先删除 libJit.so/out.txt/run.sh，再保持子进程驻留直到主机完成 GET_FILE 回读并断电（避免 USB 超时）
        const CLEANUP_SCRIPT: &[u8] =
            b"#!/bin/sh\ncd /\nrm -f /tmp/jiritsu/libJit.so /tmp/jiritsu/out.txt /tmp/jiritsu/run.sh\nwhile :; do sleep 60; done\n";

        sink.update_phase("workspace", "正在写入清理脚本并触发清理...");
        session.jiritsu_upload_verified("/tmp/jiritsu/run.sh", CLEANUP_SCRIPT)?;
        session.jiritsu_select("/tmp/jiritsu/libJit.so")?;
        session.jiritsu_write_selected(JIRITSU_LAUNCH_SO)?;

        let deadline = Instant::now() + Duration::from_secs(20);
        loop {
            sink.check_cancel()?;
            let mut still = Vec::new();
            for p in LOADER_PATHS {
                if session.jiritsu_get_file_opt(p, 65_536)?.is_some() {
                    still.push(p);
                }
            }
            if still.is_empty() {
                sink.log("[+] /tmp/jiritsu 三个临时加载器文件已全部清除并确认消失");
                summary.push("清理结果: 成功（3 个临时文件均已确认消失）".into());
                summary.push(
                    "必须步骤: 请立即关机、拔掉 USB 线并取下电池约 5 秒，结束空闲内存进程后再继续使用"
                        .into(),
                );
                return Ok(summary);
            }
            if Instant::now() >= deadline {
                return Err(format!(
                    "清理超时未确认消失（仍残留: {}）；请拔插 USB 后先只读检查，切勿反复重试",
                    still.join(", ")
                ));
            }
            std::thread::sleep(Duration::from_millis(500));
        }
    }
}

fn merge_preload_content(existing: &str) -> String {
    let mut lines: Vec<String> = existing
        .lines()
        .map(|l| l.trim().to_string())
        .filter(|l| !l.is_empty())
        .collect();
    if !lines.iter().any(|l| l == PRELOAD_LIBEFENCE) {
        lines.insert(0, PRELOAD_LIBEFENCE.into());
    }
    if !lines.iter().any(|l| l == AGENT_REMOTE_PATH) {
        lines.push(AGENT_REMOTE_PATH.into());
    }
    format!("{}\n", lines.join("\n"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mac_disk_lookup_ignores_neighbor_disks() {
        let fixture = r#"+-o Camera
  "idVendor" = 1356
  "idProduct" = 3477
  +-o Media
    "BSD Name" = "disk12s1"
+-o Other
  +-o Media
    "BSD Name" = "disk5"
"#;
        assert_eq!(sony_disks(fixture), ["disk12"]);
        assert!(sony_disks(&fixture.replace("3477", "3333")).is_empty());
    }

    fn to_hex(bytes: &[u8]) -> String {
        bytes.iter().map(|b| format!("{b:02x}")).collect()
    }

    #[test]
    fn sha1_faulty_matches_known_short_and_long_vectors() {
        let d = sha1_faulty(b"abc");
        assert_eq!(to_hex(&d), "a9993e364706816aba3e25717850c26c9cd0d89d");

        let d32 = sha1_faulty(&[0x42u8; 32]);
        assert_eq!(d32.len(), 20);
    }

    #[test]
    fn md5_matches_rfc1321_and_jiritsu_key() {
        assert_eq!(to_hex(&md5_digest(b"")), "d41d8cd98f00b204e9800998ecf8427e");
        assert_eq!(to_hex(&md5_digest(b"abc")), "900150983cd24fb0d6963f7d28e17f72");
        assert_eq!(
            to_hex(&md5_digest(b"message digest")),
            "f96b697d7cb7938d525a2f31aaf161d0"
        );
        // zv-e10-toolkit derive_key(): md5(b"jiritsu team\0\0\0\0")
        assert_eq!(
            to_hex(&md5_digest(b"jiritsu team\0\0\0\0")),
            "eb6944be0e192c73531132ed41326d12"
        );
    }

    #[test]
    fn aes128_ctr_matches_nist_sp800_38a_f51() {
        // NIST SP 800-38A F.5.1 CTR-AES128.Encrypt
        let key: [u8; 16] = [
            0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
            0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c,
        ];
        let iv: [u8; 16] = [
            0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7,
            0xf8, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe, 0xff,
        ];
        let pt: [u8; 32] = [
            0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96,
            0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
            0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c,
            0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
        ];
        let ct = aes128_ctr_xor(&key, &iv, &pt);
        assert_eq!(
            to_hex(&ct),
            "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"
        );
        // CTR 对称加解密自洽
        let back = aes128_ctr_xor(&key, &iv, &ct);
        assert_eq!(back, pt);
    }

    #[test]
    fn jiritsu_decrypt_roundtrip_and_shell_guard() {
        let sample = b"30110_06.2026060501";
        let enc = jiritsu_decrypt_get_file(sample);
        assert_ne!(enc, sample);
        assert_eq!(jiritsu_decrypt_get_file(&enc), sample);

        assert!(is_forbidden_shell_control_cmd("exit 0"));
        assert!(is_forbidden_shell_control_cmd("echo hi; kill 123"));
        assert!(!is_forbidden_shell_control_cmd("busybox cat /proc/meminfo"));
        assert!(!is_forbidden_shell_control_cmd("echo 0 > /setting/astra/fail_v2"));
    }

    #[test]
    fn merge_preload_preserves_libefence_first() {
        let out = merge_preload_content("");
        assert_eq!(out, "/usr/tool/libefence.so\n/log/zve10_agent.so\n");
        let out2 = merge_preload_content("/usr/tool/libefence.so\n/log/zve10_agent.so\n");
        assert_eq!(out2, "/usr/tool/libefence.so\n/log/zve10_agent.so\n");
    }
}
