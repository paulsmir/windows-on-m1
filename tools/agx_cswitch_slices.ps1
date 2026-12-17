# GMCPU (2026-11-26): per-thread run slices from an xperf "-a dumper" text dump (CSwitch rows, TimeStamp in us).
# A slice = a thread switch-in to the next switch on that CPU. Reports, per thread: slices/s, ms/s, mean/p10/p50/p90/p99/max
# slice in us, the time share of slices > 200 us (spin-like), CPUs, and switch-out wait reasons. Used for EXP2968/EXP2969.
# Usage: powershell -File agx_cswitch_slices.ps1 -f <dump.txt> -tids <tid[,tid]> [-proc GravityMark] [-from us] [-to us]
param([string]$f, [string]$tids, [string]$proc = 'GravityMark', [int64]$from = 40000000, [int64]$to = 160000000)
# slice durations, CPUs and switch-out wait reasons for the given TIDs (comma list), window relative to first CSwitch (us)
$want = @{}; foreach ($x in $tids.Split(',')) { $want[$x.Trim()] = 1 }
$curT = @{}; $curS = @{}; $t0 = $null
$sl = @{}; $cpuT = @{}; $wr = @{}; $os = @{}; $span0 = $null; $span1 = 0
foreach ($l in [IO.File]::ReadLines($f)) {
  if (-not $l.StartsWith('                CSwitch,')) { continue }
  $p = $l.Split(','); $ts = 0; if (-not [int64]::TryParse($p[1].Trim(), [ref]$ts)) { continue }
  if ($t0 -eq $null) { $t0 = $ts }
  $rel = $ts - $t0; $cpu = $p[16].Trim()
  $inwin = ($rel -ge $from -and $rel -le $to)
  if ($inwin) { if ($span0 -eq $null) { $span0 = $ts }; $span1 = $ts }
  if ($curT.ContainsKey($cpu)) {
    $old = $curT[$cpu]
    if ($inwin -and $want.ContainsKey($old)) {
      $d = $ts - $curS[$cpu]
      if (-not $sl.ContainsKey($old)) { $sl[$old] = New-Object System.Collections.Generic.List[int64] }
      $sl[$old].Add($d); $cpuT["$old|$cpu"] += $d
      $wr["$old|" + $p[13].Trim() + "|" + $p[12].Trim()]++
    }
  }
  if ($p[2].Contains($proc)) { $want[$p[3].Trim()] = 1 }
  $curT[$cpu] = $p[3].Trim(); $curS[$cpu] = $ts
}
$span = ($span1 - $span0) / 1e6; "SPAN_S $span"
foreach ($k in ($sl.Keys | Where-Object { ($sl[$_] | Measure-Object -Sum).Sum -gt 1000000 })) {
  $a = $sl[$k].ToArray(); [Array]::Sort($a); $n = $a.Length; $sum = ($a | Measure-Object -Sum).Sum
  "TID $k n=$n per_s={0:F0} run_ms_s={1:F1} mean_us={2:F1} p10={3} p50={4} p90={5} p99={6} max={7}" -f ($n/$span), ($sum/1000/$span), ($sum/$n), $a[[int]($n*0.1)], $a[[int]($n*0.5)], $a[[int]($n*0.9)], $a[[int]($n*0.99)], $a[$n-1]
  # time share of slices longer than 200 us (spin-like)
  $long = ($a | Where-Object { $_ -gt 200 } | Measure-Object -Sum).Sum; "TID $k long>200us share={0:F1}%" -f (100.0*$long/$sum)
  "TID $k CPUS " + (($cpuT.GetEnumerator() | Where-Object { $_.Name.StartsWith("$k|") } | Sort-Object Value -Descending | ForEach-Object { "cpu{0}={1:F1}ms/s" -f $_.Name.Split('|')[1], ($_.Value/1000/$span) }) -join ' ')
  "TID $k OUT " + (($wr.GetEnumerator() | Where-Object { $_.Name.StartsWith("$k|") } | Sort-Object Value -Descending | Select-Object -First 6 | ForEach-Object { "{0}={1:F0}/s" -f ($_.Name.Substring($k.Length+1)), ($_.Value/$span) }) -join ' ; ')
}
