<#
.SYNOPSIS
    tools/flash_safe.ps1 —— 本项目的稳妥烧写流程（全量 3 段 + 前置检查）。

.DESCRIPTION
    这个脚本是为了规避本项目踩过的 4 个坑而写的：

    1) 串口被残留进程占用  → 前置清理 python 进程 + 端口可用性探测
    2) bootloader 与 app 的 PSRAM 频率不一致导致 boot 崩
       （250MHz 那次：bootloader 是 200M、app 是 250M → invalid header + WDT 复位）
       → 检查 bootloader.bin 是否早于 sdkconfig，早于则警告并给出重建命令
    3) 只烧 app 会漏掉 bootloader → 这里固定烧 3 段
       0x0 bootloader / 0x8000 partition-table / 0x10000 app
    4) RTS 复位不可靠，出现"Hash verified 但板子仍跑旧固件"的假象
       → 刻意使用 --after no-reset，烧完**必须物理断电**再上电

.PARAMETER Port
    串口，默认 COM6

.PARAMETER Baud
    烧写波特率，默认 230400

.PARAMETER BuildDir
    构建目录，默认 build

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\flash_safe.ps1
#>
param(
    [string]$Port = 'COM6',
    [int]$Baud = 230400,
    [string]$BuildDir = 'build'
)

$ErrorActionPreference = 'Stop'

$py   = 'C:\Espressif\tools\python\master\venv\Scripts\python.exe'
$root = Split-Path -Parent $PSScriptRoot
$bl   = Join-Path $root "$BuildDir\bootloader\bootloader.bin"
$pt   = Join-Path $root "$BuildDir\partition_table\partition-table.bin"
$app  = Join-Path $root "$BuildDir\esp32_s31_korvo_factory_demo.bin"
$sdk  = Join-Path $root 'sdkconfig'
$log  = Join-Path $env:TEMP 'flash_safe.log'

# ---- 1) 产物是否齐全 ----
foreach ($f in @($bl, $pt, $app)) {
    if (-not (Test-Path -LiteralPath $f)) {
        throw "missing artifact: $f  (run 'idf.py build' first)"
    }
}
Write-Host ("bootloader : {0}  {1} B  {2:MM-dd HH:mm:ss}" -f (Split-Path $bl -Leaf), (Get-Item $bl).Length, (Get-Item $bl).LastWriteTime)
Write-Host ("partition  : {0}  {1} B  {2:MM-dd HH:mm:ss}" -f (Split-Path $pt -Leaf), (Get-Item $pt).Length, (Get-Item $pt).LastWriteTime)
Write-Host ("app        : {0}  {1} B  {2:MM-dd HH:mm:ss}" -f (Split-Path $app -Leaf), (Get-Item $app).Length, (Get-Item $app).LastWriteTime)

# ---- 2) bootloader 与 sdkconfig 一致性（PSRAM 频率必须一致）----
if ((Test-Path -LiteralPath $sdk)) {
    $blTime  = (Get-Item $bl).LastWriteTime
    $sdkTime = (Get-Item $sdk).LastWriteTime
    # 容差 5 分钟：IDF 每次 build 都会重写 sdkconfig（仅规范化），mtime 会更新，
    # 但那不代表配置变了，所以不要按"秒级"比较。
    if ($blTime -lt $sdkTime.AddMinutes(-5)) {
        Write-Warning ("bootloader.bin ({0:MM-dd HH:mm:ss}) 明显早于 sdkconfig ({1:MM-dd HH:mm:ss})" -f $blTime, $sdkTime)
        Write-Warning '若改过 SPIRAM / flash 相关配置（例如 SPIRAM_SPEED），必须重建 bootloader，'
        Write-Warning '否则会出现 bootloader 200M + app 250M 这种组合，板子启动即崩溃。重建命令：'
        Write-Warning ("  Remove-Item -Recurse -Force $BuildDir\bootloader, $BuildDir\bootloader-prefix ; idf.py build")
        Write-Warning '（如已确认一致，忽略本警告；脚本不会中断）'
    } else {
        Write-Host 'bootloader / sdkconfig 时间关系正常。' -ForegroundColor Green
    }
}

# ---- 3) 清理可能占用串口的残留 python ----
$strays = Get-Process python, python3 -ErrorAction SilentlyContinue
if ($strays) {
    foreach ($p in $strays) {
        Write-Host "killing stray $($p.ProcessName) PID=$($p.Id) (may hold $Port)"
        Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
    }
    Start-Sleep -Milliseconds 600
}

# ---- 4) 端口可用性 ----
try {
    $probe = New-Object System.IO.Ports.SerialPort $Port, 115200
    $probe.Open()
    $probe.Close()
} catch {
    throw "port $Port is busy: $($_.Exception.Message)"
}
Write-Host "$Port is free." -ForegroundColor Green

# ---- 5) 全量烧录（3 段，不复位）----
$esptoolArgs = @(
    '-m','esptool','--chip','esp32s31','-p',$Port,'-b',"$Baud",
    '--before','default-reset','--after','no-reset',
    'write-flash','--flash-mode','dio','--flash-freq','80m','--flash-size','16MB',
    '0x0',$bl, '0x8000',$pt, '0x10000',$app
)
Write-Host ''
Write-Host 'flashing: 0x0 bootloader | 0x8000 partition-table | 0x10000 app' -ForegroundColor Cyan
& $py @esptoolArgs 2>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) {
    throw "esptool failed (exit=$LASTEXITCODE), see $log"
}

# ---- 6) 逐段校验 ----
$text  = Get-Content -LiteralPath $log -Raw
$verif = ([regex]::Matches($text, 'Hash of data verified')).Count
if ($verif -lt 3) {
    throw "expected 3 verified segments, got $verif (see $log)"
}

Write-Host ''
Write-Host "OK: $verif/3 segments written and verified." -ForegroundColor Green
Write-Host 'NOT reset on purpose: RTS hard-reset is unreliable on this board,' -ForegroundColor Yellow
Write-Host '(it can look like a reboot while the CPU is still running the old image).' -ForegroundColor Yellow
Write-Host '==> Now POWER-CYCLE the board (unplug ~3s, replug) before testing.' -ForegroundColor Yellow