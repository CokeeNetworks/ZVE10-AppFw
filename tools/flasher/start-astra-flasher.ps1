# ZV-E10 Astra Flasher — Windows PowerShell 一键启动脚本
param(
    [int]$Port = 8765,
    [switch]$Hardware,
    [switch]$NoBrowser,
    [switch]$BrowserTab
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Push-Location $RepoRoot
try {
    $launchArgs = @("tools/flasher/app.py", "--port", "$Port")
    if ($NoBrowser) { $launchArgs += "--no-browser" }
    if ($BrowserTab) { $launchArgs += "--browser-tab" }
    if (-not $Hardware) {
        if (Get-Command py -ErrorAction SilentlyContinue) {
            & py -3 -IB @launchArgs --offline
        } else {
            & python -IB @launchArgs --offline
        }
        exit $LASTEXITCODE
    }
    $launchArgs += "--hardware"
    $argsList = @(
        "run", "--no-project", "--isolated", "--python", ">=3.10",
        "--with", "pyusb",
        "--with", "libusb-package",
        "--with", "pyserial",
        "--with", "pycryptodome",
        "--with", "pyelftools",
        "python"
    )
    & uv @argsList @launchArgs
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
