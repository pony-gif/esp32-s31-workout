<#
.SYNOPSIS
    把 ESP-IDF 的 I2C clear-bus 超时从 50 ms 降到 2 ms（消除每次总线报错 ~50 ms 的忙等卡顿）。

.DESCRIPTION
    现场日志每次出现
        E i2c.master: clear bus failed.
    都对应 components/esp_driver_i2c/i2c_master.c 里这段：

        #define I2C_CLR_BUS_TIMEOUT_MS  (50)
        while (i2c_ll_master_is_bus_clear_done(hal->dev)) {
            if ((xTaskGetTickCount() - start_tick) > timeout_ticks) {
                ESP_LOGE(TAG, "clear bus failed.");
                ...
            }
        }

    这是一个**不让出 CPU 的忙等**：状态机一旦被同总线上其它设备（ES8389 / 摄像头
    SCCB）扰动到不收敛，就把 LVGL 任务所在的核心独占 50 ms —— 界面表现为卡一下。

    真正的总线清除只是发 9 个 SCL 脉冲，100 kHz 下约 90 us，2 ms 已给 20 倍余量。

    收益（单次报错的总同步阻塞）：
        clear bus 忙等   50 ms -> 2 ms
        transfer 超时    50 ms -> 15 ms（见 esp_lcd_touch_gt911.c）
        合计            100 ms -> 17 ms

    ⚠ 这是对 IDF 源码的修改，不在本仓库的 git 里。重装 / 升级 ESP-IDF 之后必须
      再跑一次本脚本，否则改动会丢失（只会退回卡顿，不会导致编译失败）。

.PARAMETER IdfPath
    ESP-IDF 根目录，默认 C:\esp\master\esp-idf。

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\patch_i2c_clr_bus_timeout.ps1
#>
param(
    [string]$IdfPath = 'C:\esp\master\esp-idf'
)
$ErrorActionPreference = 'Stop'

$path = Join-Path $IdfPath 'components\esp_driver_i2c\i2c_master.c'
$path = [System.IO.Path]::GetFullPath($path)

if (-not (Test-Path -LiteralPath $path)) {
    Write-Error "not found: $path (pass -IdfPath if IDF lives elsewhere)"
}
$text = Get-Content -LiteralPath $path -Raw

# 幂等：已经是 2 就直接退出
if ($text -match '#define\s+I2C_CLR_BUS_TIMEOUT_MS\s+\(2\)') {
    Write-Host '[SKIP] already patched (I2C_CLR_BUS_TIMEOUT_MS = 2 ms)'
    exit 0
}

# 只认原始那一行（含它原本的行尾注释）
$old = '#define I2C_CLR_BUS_TIMEOUT_MS\s+\(50\)[^\r\n]*'
$new = '#define I2C_CLR_BUS_TIMEOUT_MS        (2)   /* [PROJECT MOD] 50 -> 2 ms: see tools/patch_i2c_clr_bus_timeout.ps1 */'

$patched = [regex]::Replace($text, $old, $new)
if ($patched -eq $text) {
    Write-Error 'anchor not found: I2C_CLR_BUS_TIMEOUT_MS (50) not found; IDF version changed, update this script'
}

Set-Content -LiteralPath $path -Value $patched -NoNewline
Write-Host '[OK] I2C clear-bus timeout: 50 ms -> 2 ms (busy-wait 50x shorter on every failed clear)'
Write-Host "     $path"