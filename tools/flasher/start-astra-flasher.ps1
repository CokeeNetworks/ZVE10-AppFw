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
        $pyOk = $false
        if (Get-Command py -ErrorAction SilentlyContinue) {
            & py -3 -c "import sys; raise SystemExit(0 if sys.version_info >= (3, 10) else 1)" 2>$null
            if ($LASTEXITCODE -eq 0) { $pyOk = $true }
        }
        if ($pyOk) {
            & py -3 -IB @launchArgs --offline
        } elseif (Get-Command python -ErrorAction SilentlyContinue) {
            & python -IB @launchArgs --offline
        } elseif (Test-Path (Join-Path $RepoRoot ".venv\Scripts\python.exe")) {
            & (Join-Path $RepoRoot ".venv\Scripts\python.exe") -IB @launchArgs --offline
        } else {
            throw "未找到可用的 Python 3.10+ 解释器"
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
