//! 统一从环境变量 `ASTRA_FLASHER_VERSION` 或仓库单一真相源 `tools/FLASHER_VERSION` 注入版本号。

use std::env;
use std::fs;
use std::path::PathBuf;

fn resolve_version() -> String {
    if let Ok(v) = env::var("ASTRA_FLASHER_VERSION") {
        let trimmed = v.trim().trim_start_matches('v').to_string();
        if !trimmed.is_empty() {
            return trimmed;
        }
    }
    let version_file = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap_or_default())
        .join("..")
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

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=../../FLASHER_VERSION");
    println!("cargo:rerun-if-env-changed=ASTRA_FLASHER_VERSION");
    let ver = resolve_version();
    println!("cargo:rustc-env=ASTRA_APP_VERSION={ver}");
}
