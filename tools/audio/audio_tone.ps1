# AUDIO-H2 helper (guest, run in the interactive user session, e.g. via the
# bench arm-task wrapper): writes a 1 kHz sine at -20 dBFS (48 kHz, 16-bit
# stereo, 10 s) and plays it on the default render endpoint, then records the
# AppleAudio device state.  Never changes the default endpoint or any volume.
param([string]$Out = "C:\ProgramData\AudioH2", [int]$Seconds = 10,
      [ValidateSet('both', 'left', 'right')][string]$Side = 'both')
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force $Out | Out-Null
$rate = 48000; $ch = 2; $amp = [int](32767 * 0.1)   # -20 dBFS
$frames = $rate * $Seconds
$wav = Join-Path $Out "tone-1k-m20dbfs.wav"
$fs = [System.IO.File]::Create($wav); $bw = New-Object System.IO.BinaryWriter($fs)
$data = $frames * $ch * 2
$bw.Write([Text.Encoding]::ASCII.GetBytes("RIFF")); $bw.Write([int](36 + $data))
$bw.Write([Text.Encoding]::ASCII.GetBytes("WAVEfmt ")); $bw.Write([int]16); $bw.Write([int16]1)
$bw.Write([int16]$ch); $bw.Write([int]$rate); $bw.Write([int]($rate * $ch * 2)); $bw.Write([int16]($ch * 2)); $bw.Write([int16]16)
$bw.Write([Text.Encoding]::ASCII.GetBytes("data")); $bw.Write([int]$data)
for ($i = 0; $i -lt $frames; $i++) {
    $s = [int16]([math]::Round($amp * [math]::Sin(2 * [math]::PI * 1000 * $i / $rate)))
    $l = if ($Side -eq 'right') { [int16]0 } else { $s }
    $r = if ($Side -eq 'left') { [int16]0 } else { $s }
    $bw.Write($l); $bw.Write($r)
}
$bw.Close()
"AUDIO_H2_WAV " + (Get-FileHash $wav -Algorithm SHA256).Hash.ToLower() | Tee-Object (Join-Path $Out "h2.txt")
Get-PnpDevice -InstanceId 'ACPI\APPL0006\0' | Format-List Status, Problem, FriendlyName | Out-String | Tee-Object -Append (Join-Path $Out "h2.txt")
$t0 = Get-Date
try {
    (New-Object System.Media.SoundPlayer $wav).PlaySync()
    "AUDIO_H2_PLAYED " + ((Get-Date) - $t0).TotalSeconds | Tee-Object -Append (Join-Path $Out "h2.txt")
} catch {
    "AUDIO_H2_PLAY_FAILED " + $_.Exception.Message | Tee-Object -Append (Join-Path $Out "h2.txt")
}
Get-PnpDevice -InstanceId 'ACPI\APPL0006\0' | Format-List Status, Problem | Out-String | Tee-Object -Append (Join-Path $Out "h2.txt")
"AUDIO_H2_DONE" | Tee-Object -Append (Join-Path $Out "h2.txt")
