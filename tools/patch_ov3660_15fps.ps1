<#
.SYNOPSIS
    把 OV3660 的 240x240 RGB565 DVP 帧率从 24 fps 改成 15 fps（改 VTS）。

.DESCRIPTION
    esp_cam_sensor 的 Kconfig 只提供 24 fps（240x240）和 10 fps（640x480）两档，
    没有 240x240@15fps 选项。本脚本直接修改组件内的寄存器表：
        HTS = 0x380C/0x380D = 0x07FC (2044)   —— 不变
        VTS = 0x380E/0x380F = 0x030F (783)    -> 0x04E5 (1253)
        PCLK 不变 = 24 x 2044 x 783 = 38.4 MHz
        新帧率 = 38.4M / (2044 x 1253) = 15.0 fps

    收益：DVP DMA 写 PSRAM 从 2.76 MB/s 降到 1.73 MB/s，缓解与 LCD bounce、
          推理权重读取的总线争用（见 docs §15.20 的 LCD underrun）。

    ⚠ managed_components/ 被 .gitignore 排除，重新拉依赖后本脚本必须再跑一次。

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\patch_ov3660_15fps.ps1
#>
$ErrorActionPreference = 'Stop'

$path = Join-Path $PSScriptRoot '..\managed_components\espressif__esp_cam_sensor\sensors\ov3660\private_include\ov3660_settings.h'
$path = [System.IO.Path]::GetFullPath($path)

if (-not (Test-Path -LiteralPath $path)) {
    Write-Error "not found: $path (run 'idf.py reconfigure' first to fetch dependencies)"
}
$text = Get-Content -LiteralPath $path -Raw

# 幂等：已经改过就直接退出
if ($text -match '\{0x380e,\s*0x04\}') {
    Write-Host '[SKIP] already patched (VTS = 0x04E5 -> 15 fps)'
    exit 0
}

# 只改 240x240 那个宏：用 "0x380c, 0x07"（2044 HTS）作为锚点，640x480 用的是 0x380c, 0x08
$old = '\{0x380c, 0x07\}(,\s*\\\r?\n\s*)\{0x380d, 0xfc\}(,\s*\\\r?\n\s*)\{0x380e, 0x03\}(,\s*\\\r?\n\s*)\{0x380f, 0x0f\}'
$new = '{0x380c, 0x07}$1{0x380d, 0xfc}$2{0x380e, 0x04}$3{0x380f, 0xe5}'

$patched = [regex]::Replace($text, $old, $new)
if ($patched -eq $text) {
    Write-Error 'anchor not found: the 240x240 register table changed upstream; update this script'
}

Set-Content -LiteralPath $path -Value $patched -NoNewline
Write-Host '[OK] OV3660 240x240: VTS 0x030F(783) -> 0x04E5(1253), 24fps -> 15.0fps'
Write-Host "     $path"