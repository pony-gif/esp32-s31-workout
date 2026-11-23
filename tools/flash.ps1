# tools/flash.ps1 -- safe flash + boot verification (ASCII only, no Chinese to avoid PS1 encoding issues)
#
# Why: if the write is interrupted (or the port is stolen by a serial monitor),
# flash can end up half-written -> bootloader loops with
#   "E esp_image: segment N length 0xffffffff exceeds partition size"
#   "E boot: Factory app partition is not bootable"
# This script checks the port first, flashes with verify, and only then
# reports PASS/FAIL plus a short boot log check.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\flash.ps1
#   powershell ... -File tools\flash.ps1 -Port COM6 -Baud 230400

param(
    [string]$Port = "COM6",
    [int]$Baud = 230400
)

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root 'build\esp32_s31_korvo_factory_demo.bin'
$py = 'C:\Espressif\tools\python\master\venv\Scripts\python.exe'

if (-not (Test-Path $bin)) {
    Write-Host "[FAIL] bin not found: $bin  (run a build first)" -ForegroundColor Red
    exit 1
}
$binSize = (Get-Item $bin).Length
Write-Host ("[INFO] bin = {0} ({1} bytes)" -f $bin, $binSize)

# 1) port must be free
$busy = $true
try {
    $t = New-Object System.IO.Ports.SerialPort $Port, 115200
    $t.Open()
    $t.Close()
    $busy = $false
} catch {}
if ($busy) {
    Write-Host "[FAIL] $Port is busy -- close SerialDebug / any serial tool, then retry" -ForegroundColor Red
    exit 1
}

# 2) flash (esptool verifies automatically: "Hash of data verified")
Write-Host "[INFO] flashing at $Baud ..." -ForegroundColor Cyan
& $py -m esptool --chip esp32s31 -p $Port -b $Baud --before default-reset --after hard-reset write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB 0x10000 $bin
$flashExit = $LASTEXITCODE
if ($flashExit -ne 0) {
    Write-Host "[FAIL] esptool exit=$flashExit -- check the message above (port stolen? cable?)" -ForegroundColor Red
    exit 1
}
Write-Host "[OK] write + hash verify finished" -ForegroundColor Green

# 3) boot log check (12 s)
Start-Sleep -Seconds 2
$s = ''
try {
    $p = New-Object System.IO.Ports.SerialPort $Port, 115200
    $p.ReadTimeout = 300
    $p.Open()
    $t0 = Get-Date
    while (((Get-Date) - $t0).TotalSeconds -lt 12) {
        $s += $p.ReadExisting()
        Start-Sleep -Milliseconds 100
    }
    $p.Close()
} catch {
    $s = ''
}

$bad = ($s -split "`r?`n") | Select-String -Pattern 'not bootable|length 0xffffffff|No bootable app|Guru|panic|task_wdt'
if ($bad) {
    Write-Host "[FAIL] boot log has errors:" -ForegroundColor Red
    $bad | ForEach-Object { Write-Host ("   " + $_.Line) }
    exit 1
}
if ($s -match 'ui workout ready') {
    Write-Host "[PASS] app booted, UI ready" -ForegroundColor Green
    ($s -split "`r?`n") | Select-String -Pattern '\[pose\] mode|ui workout ready' | Select-Object -Last 2 | ForEach-Object { Write-Host ("   " + $_.Line) }
} else {
    Write-Host "[WARN] no 'ui workout ready' within 12 s -- open a serial monitor to check" -ForegroundColor Yellow
}
exit 0