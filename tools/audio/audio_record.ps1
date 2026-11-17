# AUDIO-M2/M3 helper (guest, interactive user session via the bench arm-task
# wrapper): records from the DEFAULT capture endpoint with MCI (winmm), 48 kHz
# 16-bit stereo, and reports per-half RMS and peak in dBFS.  -PlayTone also
# plays tools/audio/audio_tone.ps1's WAV on the default render endpoint during
# the recording (AUDIO-M3 full duplex).  Never changes default endpoints or volumes.
param([string]$Out = "C:\ProgramData\AudioM", [int]$Seconds = 10, [switch]$PlayTone,
      [string]$ToneWav = "C:\ProgramData\AudioH2\tone-1k-m20dbfs.wav")
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force $Out | Out-Null
$log = Join-Path $Out "m.txt"
Add-Type -Namespace AaRec -Name Mci -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("winmm.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
public static extern int mciSendStringW(string cmd, System.Text.StringBuilder ret, int len, System.IntPtr cb);
'@
function Mci([string]$cmd) {
    $sb = New-Object System.Text.StringBuilder 256
    $rc = [AaRec.Mci]::mciSendStringW($cmd, $sb, 256, [IntPtr]::Zero)
    if ($rc -ne 0) { throw "MCI '$cmd' rc=$rc" }
}
$wav = Join-Path $Out ("rec-" + (Get-Date -Format "HHmmss") + ".wav")
Get-PnpDevice -InstanceId 'ACPI\APPL0006\0' | Format-List Status, Problem | Out-String | Tee-Object -Append $log
Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0006\0\Device Parameters' -ErrorAction SilentlyContinue |
    Select-Object HsDetStatus, HsDetResult, HsMic | Format-List | Out-String | Tee-Object -Append $log
try {
    Mci "open new type waveaudio alias aarec"
    Mci "set aarec bitspersample 16 samplespersec 48000 channels 2 bytespersec 192000 alignment 4"
    $player = $null
    Mci "record aarec"
    "AUDIO_M_RECORD_START " + (Get-Date -Format o) | Tee-Object -Append $log
    if ($PlayTone) { $player = New-Object System.Media.SoundPlayer $ToneWav; $player.Play() }
    Start-Sleep -Seconds $Seconds
    Mci "stop aarec"
    if ($player) { $player.Stop() }
    Mci "save aarec `"$wav`""
    Mci "close aarec"
} catch {
    try { Mci "close aarec" } catch {}
    "AUDIO_M_RECORD_FAILED " + $_.Exception.Message | Tee-Object -Append $log
    "AUDIO_M_DONE" | Tee-Object -Append $log
    exit 1
}
# 16-bit PCM after the 44-byte canonical header (MCI writes canonical WAV).
$b = [IO.File]::ReadAllBytes($wav)
$n = [int](($b.Length - 44) / 2)
$half = [int]($n / 2)
function Stats([int]$from, [int]$to) {
    [double]$sum = 0; [int]$peak = 0
    for ($i = $from; $i -lt $to; $i++) {
        $v = [BitConverter]::ToInt16($b, 44 + 2 * $i)
        $sum += [double]$v * $v
        $a = [math]::Abs([int]$v); if ($a -gt $peak) { $peak = $a }
    }
    $rms = [math]::Sqrt($sum / [math]::Max(1, $to - $from))
    $db = { param($x) if ($x -le 0) { -200 } else { [math]::Round(20 * [math]::Log10($x / 32768.0), 1) } }
    "rms_dbfs={0} peak_dbfs={1}" -f (& $db $rms), (& $db $peak)
}
"AUDIO_M_WAV $wav " + (Get-FileHash $wav -Algorithm SHA256).Hash.ToLower() + " samples=$n" | Tee-Object -Append $log
"AUDIO_M_FIRST_HALF " + (Stats 0 $half) | Tee-Object -Append $log
"AUDIO_M_SECOND_HALF " + (Stats $half $n) | Tee-Object -Append $log
Get-PnpDevice -InstanceId 'ACPI\APPL0006\0' | Format-List Status, Problem | Out-String | Tee-Object -Append $log
"AUDIO_M_DONE" | Tee-Object -Append $log
