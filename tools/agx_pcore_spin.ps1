# agx_pcore_spin.ps1 -Seconds N [-Affinity 0x80] [-Out C:\Users\Public\pcore-spin.txt]
# Diagnostic only (DRAMFAST-1): one busy thread with a hard affinity, so the cluster that owns the
# core is driven to its top performance state for the duration of a benchmark arm.  Affinity 0x80 =
# core 7 (P cluster, J313); 0x01 = core 0 (E cluster, the occupancy control).  Changes no guest
# setting; ends by itself after -Seconds.  Start it through a wrapper task (arm-task.ps1 does not
# forward arguments).
param([int]$Seconds = 120, [int]$Affinity = 0x80, [string]$Out = 'C:\Users\Public\pcore-spin.txt')
$p = [System.Diagnostics.Process]::GetCurrentProcess()
$p.ProcessorAffinity = [IntPtr]$Affinity
$p.PriorityClass = 'Normal'
$t0 = [System.Diagnostics.Stopwatch]::StartNew()
"SPIN_START affinity=0x{0:x} seconds={1} utc={2}" -f $Affinity, $Seconds, (Get-Date).ToUniversalTime().ToString('o') | Set-Content $Out
$n = [uint64]0
while ($t0.Elapsed.TotalSeconds -lt $Seconds) { for ($i = 0; $i -lt 200000; $i++) { $n++ } }
"SPIN_DONE affinity=0x{0:x} elapsed_s={1:n1} iterations={2} utc={3}" -f $Affinity, $t0.Elapsed.TotalSeconds, $n, (Get-Date).ToUniversalTime().ToString('o') | Add-Content $Out
