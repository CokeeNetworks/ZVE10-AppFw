//! 静态内嵌仓库中的开源非专有刷机辅助载荷（零索尼专有固件）。
//!
//! 全部载荷均来自本开源仓库 `tools/flash/` 与 `tools/cam_agent/prebuilt/`：
//! - `stage1.bin` (7,636 B): Fastboot stage1 引导载荷，用于 Pico 串口注入与运行态 ABI 指纹校验
//! - `stage2-flash.bin` (10,228 B): 支持 Darwin 0x16 硬件看门狗保活与 1 MiB libsparse 的长会话 stage2
//! - `launch.so` (440 B, MIT): ZV-E10 2.03 Jiritsu 临时根会话加载器（fork + 关闭继承 fd 3..255 + exec `/tmp/jiritsu/run.sh`，无开机驻留）
//! - `zve10_agent.so` (18,344 B): 相机端 TCP 7777 无线代理库

use sha2::{Digest, Sha256};

pub const STAGE1_BIN: &[u8] = include_bytes!("../../flash/toolkit_fastboot/prebuilt/stage1.bin");
pub const STAGE1_EXPECTED_SHA256: &str =
    "8573b5d1a1e18b0b71269d3f163f9fec56ecbbd9544693a5b73687968bab9f19";
pub const STAGE1_IMMUTABLE_SIZE: usize = 0x1DD0;

pub const STAGE2_FLASH_BIN: &[u8] =
    include_bytes!("../../flash/toolkit_fastboot/prebuilt/stage2-flash.bin");
pub const STAGE2_EXPECTED_SHA256: &str =
    "902ed1050f49c84e024f83045ccd512592da66d3c2f5b93578db6f38572fff56";
pub const STAGE2_IDENTITY: &str = "stage2-flash-20261026";

pub const JIRITSU_LAUNCH_SO: &[u8] = include_bytes!("../../flash/toolkit_jiritsu/launch.so");
pub const JIRITSU_LAUNCH_EXPECTED_SHA256: &str =
    "c22deba2d43a6643c628a0dd5e7f524fa7b50dcc766fcee0eb37d667895c4b24";

pub const WIFI_AGENT_SO: &[u8] = include_bytes!("../../cam_agent/prebuilt/zve10_agent.so");

pub fn sha256_hex(data: &[u8]) -> String {
    let mut hasher = Sha256::new();
    hasher.update(data);
    let bytes = hasher.finalize();
    let mut out = String::with_capacity(64);
    for b in bytes {
        use std::fmt::Write;
        let _ = write!(&mut out, "{b:02x}");
    }
    out
}

pub fn verify_embedded_payloads() -> Result<(), String> {
    if STAGE1_BIN.len() != 7636 || sha256_hex(STAGE1_BIN) != STAGE1_EXPECTED_SHA256 {
        return Err("内嵌 stage1.bin 摘要与固定 ABI 不匹配".into());
    }
    if STAGE2_FLASH_BIN.len() != 10228 || sha256_hex(STAGE2_FLASH_BIN) != STAGE2_EXPECTED_SHA256 {
        return Err("内嵌 stage2-flash.bin 摘要与固定发布版本不匹配".into());
    }
    if JIRITSU_LAUNCH_SO.len() != 440 || sha256_hex(JIRITSU_LAUNCH_SO) != JIRITSU_LAUNCH_EXPECTED_SHA256 {
        return Err("内嵌 Jiritsu launch.so 摘要与固定 MIT 版本不匹配".into());
    }
    if WIFI_AGENT_SO.is_empty() {
        return Err("内嵌 zve10_agent.so 为空".into());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn embedded_payloads_match_pinned_hashes() {
        verify_embedded_payloads().expect("embedded payloads must match pinned SHA-256");
    }
}
