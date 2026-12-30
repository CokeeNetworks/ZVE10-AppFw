#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
ndk="${ANDROID_NDK_HOME:-$ANDROID_HOME/ndk/28.2.13676358}"
case "$(uname -s)" in
    Darwin) host=darwin-x86_64 ;;
    Linux) host=linux-x86_64 ;;
    *) exit 1 ;;
esac
extra_flags=()
if [ "${ASTRA_CHANNEL:-}" = "release" ]; then
    extra_flags+=(--features release-channel)
fi
cargo build --locked --manifest-path native/Cargo.toml --release --target aarch64-linux-android "${extra_flags[@]}"
out=app/build/native/arm64-v8a
mkdir -p "$out"
"$ndk/toolchains/llvm/prebuilt/$host/bin/clang" --target=aarch64-linux-android29 -shared -fPIC -O2 -Wall -Werror native/bridge.c \
    "${CARGO_TARGET_DIR:-native/target}/aarch64-linux-android/release/libastra_mobile.a" \
    -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL -Wl,--no-undefined -llog -ldl -lm -s -o "$out/libastra.so"
