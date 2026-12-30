param(
    [string]$Ndk = "$env:ANDROID_HOME\ndk\28.2.13676358",
    [switch]$Offline,
    [switch]$Release
)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $bin = Join-Path $Ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin'
    $out = 'app\build\native\arm64-v8a'
    New-Item -ItemType Directory -Force $out | Out-Null
    $flags = @('build','--manifest-path','native/Cargo.toml','--release','--target','aarch64-linux-android')
    if ($Release -or $env:ASTRA_CHANNEL -eq 'release') { $flags += @('--features','release-channel') }
    if ($Offline) { $flags += '--offline' }
    if (Test-Path -LiteralPath 'native/Cargo.lock') { $flags += '--locked' }
    cargo @flags
    if ($LASTEXITCODE) {throw 'Rust build failed'}
    $target = if ($env:CARGO_TARGET_DIR) { $env:CARGO_TARGET_DIR } else { 'native\target' }
    & "$bin\clang.exe" --target=aarch64-linux-android29 -shared -fPIC -O2 -Wall -Werror native/bridge.c "$target\aarch64-linux-android\release\libastra_mobile.a" '-Wl,-z,max-page-size=16384' '-Wl,--exclude-libs,ALL' '-Wl,--no-undefined' -llog -ldl -lm -s -o "$out\libastra.so"
    if ($LASTEXITCODE) {throw 'JNI link failed'}
} finally { Pop-Location }
