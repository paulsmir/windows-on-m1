# thermal-guard.ps1: kit-side stop rule for unclamped CPU blocks (PWR11 TZ1P01, architect condition 2026-11-27).
# With no TZCP passive trip and no _CRT, this script is the run's only thermal guard. It reads the bench SMC log
# (smcsensor.exe log, columns utc,t_s,key,value,raw_hex,type,status) and stops the load when a bound is crossed:
#   TCMz >= 118.0 C on every row for >= 10 s, or any TCMz row >= 120.5 C, or Te3z >= 110.0 C for >= 10 s (below SOCHOT 111; architect 2026-11-27),
#   or no fresh TCMz row for 30 s (the guard cannot see the die: stop rather than run blind).
# Bounds (from the record): Windows P-only TCMz maxima 109.8-113.2 (EXP2981/2990/2995/2999), all-core 117.3 (EXP2990)
# unclamped; GravityMark firmware plateau 118-120, observed maximum 120.3 (EXP2937); Te3z SOCHOT 111.
# Stop action: terminate every process whose command line contains -KillMatch, write <Out> with the reason.
# Exit 0 = window ended without a stop, 1 = stopped (bound crossed), 2 = stopped (log stale or unreadable).
param([string]$SmcLog = 'C:\Users\pavel\smc016\smc-log.csv', [string]$KillMatch = 'cpuload.ps1',
      [int]$Seconds = 1500, [string]$Out = 'C:\Users\pavel\thermal-guard.txt',
      [double]$TcmzHold = 118.0, [double]$TcmzTrip = 120.5, [double]$Te3zHold = 110.0,
      [int]$HoldS = 10, [int]$StaleS = 30)
$ErrorActionPreference = 'Stop'
function Stamp { [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ') }
function Stop-Load([string]$why, [int]$rc) {
    $killed = @()
    Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.Contains($KillMatch) -and $_.ProcessId -ne $PID } |
        ForEach-Object { try { Stop-Process -Id $_.ProcessId -Force; $killed += $_.ProcessId } catch {} }
    $line = "$(Stamp) GUARD_STOP rc=$rc why=$why killed=$($killed -join ';')"
    Add-Content -Path $Out -Value $line -Encoding ascii
    Write-Output $line
    exit $rc
}
Add-Content -Path $Out -Value "$(Stamp) GUARD_START log=$SmcLog match=$KillMatch seconds=$Seconds tcmz_hold=$TcmzHold tcmz_trip=$TcmzTrip te3z_hold=$Te3zHold hold_s=$HoldS stale_s=$StaleS" -Encoding ascii
$end = (Get-Date).AddSeconds($Seconds)
$tcHighSince = $null; $teHighSince = $null; $lastFresh = Get-Date; $lastUtc = ''
while ((Get-Date) -lt $end) {
    Start-Sleep -Seconds 2
    try {
        $fs = [System.IO.File]::Open($SmcLog, 'Open', 'Read', 'ReadWrite')
        try {
            $len = $fs.Length; $take = [Math]::Min($len, 65536)
            [void]$fs.Seek($len - $take, 'Begin')
            $buf = New-Object byte[] $take; [void]$fs.Read($buf, 0, $take)
        } finally { $fs.Dispose() }
        $text = [System.Text.Encoding]::ASCII.GetString($buf)
    } catch {
        if (((Get-Date) - $lastFresh).TotalSeconds -ge $StaleS) { Stop-Load "log_unreadable:$($_.Exception.Message)" 2 }
        continue
    }
    $rows = $text -split "`n" | Where-Object { $_ -match '^\d{4}-\d\d-\d\dT[^,]+,[^,]*,(TCMz|Te3z),' }
    $tc = @($rows | Where-Object { $_ -match ',TCMz,' }); $te = @($rows | Where-Object { $_ -match ',Te3z,' })
    if ($tc.Count -eq 0) {
        if (((Get-Date) - $lastFresh).TotalSeconds -ge $StaleS) { Stop-Load 'no_TCMz_rows' 2 }
        continue
    }
    $f = $tc[-1].Split(','); $utc = $f[0]
    if ($utc -ne $lastUtc) { $lastUtc = $utc; $lastFresh = Get-Date }
    elseif (((Get-Date) - $lastFresh).TotalSeconds -ge $StaleS) { Stop-Load "TCMz_stale_since=$utc" 2 }
    $now = Get-Date
    $tcv = [double]::Parse($f[3], [Globalization.CultureInfo]::InvariantCulture)
    if ($f[6].Trim() -eq 'ok' -and $tcv -ge $TcmzTrip) { Stop-Load "TCMz=$tcv>=trip$TcmzTrip at $utc" 1 }
    if ($f[6].Trim() -eq 'ok' -and $tcv -ge $TcmzHold) { if (-not $tcHighSince) { $tcHighSince = $now } } else { $tcHighSince = $null }
    if ($tcHighSince -and ($now - $tcHighSince).TotalSeconds -ge $HoldS) { Stop-Load "TCMz>=$TcmzHold for ${HoldS}s (last $tcv at $utc)" 1 }
    if ($te.Count -gt 0) {
        $g = $te[-1].Split(','); $tev = [double]::Parse($g[3], [Globalization.CultureInfo]::InvariantCulture)
        if ($g[6].Trim() -eq 'ok' -and $tev -ge $Te3zHold) { if (-not $teHighSince) { $teHighSince = $now } } else { $teHighSince = $null }
        if ($teHighSince -and ($now - $teHighSince).TotalSeconds -ge $HoldS) { Stop-Load "Te3z>=$Te3zHold for ${HoldS}s (last $tev at $($g[0]))" 1 }
    }
}
Add-Content -Path $Out -Value "$(Stamp) GUARD_END no stop" -Encoding ascii
Write-Output "$(Stamp) GUARD_END no stop"
exit 0
