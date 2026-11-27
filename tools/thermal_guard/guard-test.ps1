param([string]$Dir)
$ErrorActionPreference = 'Stop'
$g = Join-Path $Dir 'thermal-guard.ps1'
function Run-Case([string]$name, [scriptblock]$tcAt, [int]$rowsFor, [int]$secs, [double]$te = 100.0) {
    $log = Join-Path $Dir "$name.csv"; $out = Join-Path $Dir "$name.txt"
    Remove-Item $log, $out -ErrorAction SilentlyContinue
    Set-Content $log 'utc,t_s,key,value,raw_hex,type,status' -Encoding ascii
    $dummy = Start-Process powershell -ArgumentList '-NoProfile', '-Command', "Start-Sleep 120; '$name-guardtest-dummy'" -PassThru -WindowStyle Hidden
    $writer = Start-Job -ScriptBlock { param($log, $tcAt, $n, $te) for ($i = 0; $i -lt $n; $i++) {
            $u = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ss.fffZ'); $v = & ([scriptblock]::Create($tcAt)) $i
            Add-Content $log ("{0},{1},TCMz,{2:F3},00,flt,ok" -f $u, $i, $v) -Encoding ascii
            Add-Content $log ("{0},{1},Te3z,{2:F3},00,flt,ok" -f $u, $i, $te) -Encoding ascii
            Start-Sleep -Seconds 1 } } -ArgumentList $log, $tcAt.ToString(), $rowsFor, $te
    $p = Start-Process powershell -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $g, '-SmcLog', $log, '-KillMatch', "$name-guardtest-dummy", '-Seconds', $secs, '-Out', $out -PassThru -Wait -WindowStyle Hidden
    Stop-Job $writer -ErrorAction SilentlyContinue; Remove-Job $writer -Force
    $alive = -not $dummy.HasExited
    if ($alive) { Stop-Process -Id $dummy.Id -Force }
    "CASE $name rc=$($p.ExitCode) dummy_alive=$alive :: $((Get-Content $out) -join ' | ')"
}
Run-Case 'hold' { param($i) if ($i -lt 5) { 110 } else { 118.4 } } 60 60
Run-Case 'stale' { param($i) 100 } 3 60
Run-Case 'quiet' { param($i) 112 } 40 20 109.9
Run-Case 'te3z' { param($i) 112 } 60 60 110.2
