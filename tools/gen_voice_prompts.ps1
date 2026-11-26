# Generate 16 kHz / 16 bit / mono voice prompts with the built-in zh-CN TTS.
# Pure ASCII on purpose: Windows PowerShell 5.1 reads BOM-less UTF-8 scripts as ANSI,
# so all Chinese text lives in voice_texts.txt (read with -Encoding UTF8).
#
# Output: main/voice_pcm/pXX_name.pcm  - raw little-endian int16 mono PCM,
#         WAV header stripped and leading/trailing silence trimmed.
#         Embedded into the firmware by main/CMakeLists.txt EMBED_FILES (no runtime decode).
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Speech

$repo    = 'c:\Users\21936\Desktop\esp32_s31_redhare5\esp32_s31_demo'
$outDir  = Join-Path $repo 'main\voice_pcm'
$texts   = Join-Path $PSScriptRoot 'voice_texts.txt'
$report  = Join-Path $env:TEMP 'tts_report.txt'

New-Item -ItemType Directory -Force -Path $outDir | Out-Null
Remove-Item (Join-Path $outDir '*.pcm') -Force -ErrorAction SilentlyContinue

$fmt = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(
    16000,
    [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,
    [System.Speech.AudioFormat.AudioChannel]::Mono)

# Silence trim: threshold in LSB, keep 20 ms margin so no syllable onset is clipped.
$thr    = 250
$margin = 320

$lines = @()
$total = 0
foreach ($line in (Get-Content $texts -Encoding UTF8)) {
    if ($line.Trim() -eq '' -or $line.StartsWith('#')) { continue }
    $parts = $line.Split('|')
    if ($parts.Count -lt 2) { continue }
    $id   = $parts[0].Trim()
    $text = $parts[1].Trim()
    $rate = 0
    if ($parts.Count -ge 3) { $rate = [int]$parts[2].Trim() }

    $wavPath = Join-Path $env:TEMP ($id + '.wav')
    $pcmPath = Join-Path $outDir ($id + '.pcm')

    $synth = New-Object System.Speech.Synthesis.SpeechSynthesizer
    $synth.SelectVoice('Microsoft Huihui Desktop')
    $synth.Rate   = $rate
    $synth.Volume = 100
    $synth.SetOutputToWaveFile($wavPath, $fmt)
    $synth.Speak($text)
    $synth.Dispose()

    # Locate the data chunk (do not assume a fixed 44 byte header).
    $b = [System.IO.File]::ReadAllBytes($wavPath)
    $dataStart = -1; $dataLen = 0
    $i = 12
    while ($i -le $b.Length - 8) {
        $cid = [System.Text.Encoding]::ASCII.GetString($b, $i, 4)
        $csz = [BitConverter]::ToInt32($b, $i + 4)
        if ($cid -eq 'data') { $dataStart = $i + 8; $dataLen = $csz; break }
        $i += 8 + $csz + ($csz % 2)
    }
    if ($dataStart -lt 0) { throw "no data chunk in $wavPath" }

    $n = [int]($dataLen / 2)
    $s = New-Object 'int16[]' $n
    [System.Buffer]::BlockCopy($b, $dataStart, $s, 0, $dataLen)

    $a = 0
    while ($a -lt $n -and [Math]::Abs([int]$s[$a]) -lt $thr) { $a++ }
    $z = $n - 1
    while ($z -gt $a -and [Math]::Abs([int]$s[$z]) -lt $thr) { $z-- }
    if ($a -ge $z) { $a = 0; $z = $n - 1 }
    $a = [Math]::Max(0, $a - $margin)
    $z = [Math]::Min($n - 1, $z + $margin)
    $keep = $z - $a + 1

    $out = New-Object byte[] ($keep * 2)
    [System.Buffer]::BlockCopy($s, $a * 2, $out, 0, $keep * 2)
    [System.IO.File]::WriteAllBytes($pcmPath, $out)

    $total += $out.Length
    $rawMs = [int]($n * 1000 / 16000)
    $ms    = [int]($keep * 1000 / 16000)
    $lines += ('{0,-14} rate={1,3} {2,5} ms -> {3,5} ms  {4,6} bytes' -f $id, $rate, $rawMs, $ms, $out.Length)
    Remove-Item $wavPath -Force -ErrorAction SilentlyContinue
}

$lines += ('TOTAL_BYTES=' + $total)
$lines | Set-Content $report -Encoding utf8