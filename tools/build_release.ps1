# Build ONE flashable firmware image: bootloader + partition table + app + ESP-DL model.
#
# Output : redhare5_workout.bin at the repo root, ready to flash at offset 0x0.
# Usage  : powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_release.ps1
#
# Layout (taken from build/flash_args + partitions.csv, verified against the
# offsets tools/flash_safe.ps1 has been using successfully on this board):
#   0x000000  bootloader.bin                       (~22 KB)
#   0x008000  partition-table.bin                  (3 KB)
#   0x010000  esp32_s31_korvo_factory_demo.bin     (app, ~4.1 MB)
#   0x810000  espdet_yolo11n_pose_160_160_coco.espdl  (model, 3.13 MB)
#
# NOTE on the bootloader offset: sdkconfig says CONFIG_BOOTLOADER_OFFSET_IN_FLASH=0x2000,
# but this board has been flashed at 0x0 (tools/flash_safe.ps1) and verified working
# many times. The merged image therefore starts at 0x0, matching the proven layout.
# If a board ever fails to boot from this image, flash with flash_safe.ps1 instead.
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
Set-Location $repo

$py     = 'C:\Espressif\tools\python\master\venv\Scripts\python.exe'
$boot   = 'build\bootloader\bootloader.bin'
$ptable = 'build\partition_table\partition-table.bin'
$app    = 'build\esp32_s31_korvo_factory_demo.bin'
$model  = 'espdet_yolo11n_pose_160_160_coco.espdl'
$out    = 'redhare5_workout.bin'

foreach ($f in @($boot, $ptable, $app, $model)) {
    if (-not (Test-Path $f)) {
        Write-Error "missing input: $f  (run a full build first)"
    }
}

# flash mode/freq/size must match sdkconfig:
#   CONFIG_ESPTOOLPY_FLASHMODE="dio"  FLASHFREQ="80m"  FLASHSIZE="16MB"
& $py -m esptool --chip esp32s31 merge-bin `
    -o $out `
    --flash-mode dio --flash-freq 80m --flash-size 16MB `
    0x0      $boot `
    0x8000   $ptable `
    0x10000  $app `
    0x810000 $model

if ($LASTEXITCODE -ne 0) {
    Write-Error "merge-bin failed (exit $LASTEXITCODE)"
}

# Sanity check the image headers so a bad merge never reaches the board.
$img = [System.IO.File]::ReadAllBytes((Join-Path $repo $out))
function HexAt([byte[]]$b, [int]$off, [int]$n) {
    return (($b[$off..($off + $n - 1)]) | ForEach-Object { '0x{0:x2}' -f $_ }) -join ' '
}
$bad = @()
if ($img[0]     -ne 0xE9) { $bad += 'bootloader magic @0x0' }
if ($img[0x8000] -ne 0xAA) { $bad += 'partition table magic @0x8000' }
if ($img[0x10000] -ne 0xE9) { $bad += 'app magic @0x10000' }
if ($img[0x810000] -ne 0x45) { $bad += 'model magic @0x810000' }

Write-Host ''
Write-Host ("image  : {0}" -f (Join-Path $repo $out)) -ForegroundColor Cyan
Write-Host ("size   : {0} bytes (0x{1})" -f $img.Length, $img.Length.ToString('x')) -ForegroundColor Cyan
Write-Host ("0x0      : {0}  (expect e9)" -f (HexAt $img 0x0 4))
Write-Host ("0x8000   : {0}  (expect aa)" -f (HexAt $img 0x8000 4))
Write-Host ("0x10000  : {0}  (expect e9)" -f (HexAt $img 0x10000 4))
Write-Host ("0x810000 : {0}  (expect 45 44 4c 32 = EDL2)" -f (HexAt $img 0x810000 4))

if ($bad.Count -gt 0) {
    Write-Error ("header check failed: " + ($bad -join ', '))
}

Write-Host ''
Write-Host 'OK: single image ready. Flash it with:' -ForegroundColor Green
Write-Host ('    ' + $py + ' -m esptool --chip esp32s31 -p COM6 -b 460800 write_flash 0x0 ' + $out)
Write-Host 'Then POWER-CYCLE the board (RTS reset is unreliable on this hardware).'