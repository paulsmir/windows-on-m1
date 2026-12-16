# T6 (gpu-line-etw-provider-plan.md): start the AppleAgx trace sessions.
# Run from the ELEVATED SSH session, never from the GravityMark task (logman
# fails there: memory guest-etw-disk). One logman session per provider, the
# proven "-p {GUID} flags level" form; -ets sessions do not survive a reboot.
# Prints AGX_ETW_STARTED, or AGX_ETW_REFUSED <reason> and exits 1.
# -Keywords: the UMD session's keywords: 0x1 JobTiming (FrameMark), 0x3 adds
# the T8 Dispatch and E4 Submit events (EXP3179 run C: 151 MB for 480 k Dispatch
# + FrameMark events in 130 s; the Submit events about double it, so 512 MB).
# The KMD session always records JobTiming (0x1). With 0x3 (the split arm,
# one job per dispatch, ~200 JobDone per frame, ~2.6 MB/s) its file grows to
# 512 MB so a 130 s run does not wrap; 64 MB holds ~8 jobs/frame runs.
param([string]$Dir = 'C:\agx-etw', [ValidateSet('0x1', '0x3')][string]$Keywords = '0x1')
$ErrorActionPreference = 'Stop'
$UmdMaxMb = if ($Keywords -eq '0x3') { 512 } else { 16 }
$KmdMaxMb = if ($Keywords -eq '0x3') { 512 } else { 64 }
$Sessions = @(
  @{ Name = 'agxkmd'; Guid = '{16ed8006-3c68-5e2f-b2d9-d87295371a1b}'; MaxMb = $KmdMaxMb; Keyword = '0x1' },
  @{ Name = 'agxumd'; Guid = '{860e899e-fc8e-53c7-d0d9-18e10d6d87be}'; MaxMb = $UmdMaxMb; Keyword = $Keywords }
)
$Level = '5'
$MinFreeBytes = 4GB + ($KmdMaxMb + $UmdMaxMb) * 1MB  # the 4 GiB disk policy gate plus both ETLs

function Refuse([string]$Reason) {
  Write-Output "AGX_ETW_REFUSED $Reason"
  exit 1
}

$wpr = (& wpr.exe -status 2>&1 | Out-String)
if ($wpr -match 'recording is in progress') { Refuse 'wpr_recording' }
foreach ($s in $Sessions) {
  & logman.exe query $s.Name -ets *> $null
  if ($LASTEXITCODE -eq 0) { Refuse "session_exists_$($s.Name)" }
}
$free = (Get-PSDrive -Name C).Free
if ($free -lt $MinFreeBytes) { Refuse "disk_free_$free" }
New-Item -ItemType Directory -Force -Path $Dir | Out-Null
foreach ($s in $Sessions) {
  $etl = Join-Path $Dir ($s.Name + '.etl')
  if (Test-Path $etl) { Refuse "stale_etl_$($s.Name)" }
}
$started = @()
foreach ($s in $Sessions) {
  $etl = Join-Path $Dir ($s.Name + '.etl')
  & logman.exe create trace $s.Name -ets -p $s.Guid $s.Keyword $Level -o $etl -mode Circular -max $s.MaxMb -bs 256 | Out-Null
  if ($LASTEXITCODE -ne 0) {
    foreach ($name in $started) { & logman.exe stop $name -ets | Out-Null }
    Refuse "logman_$($s.Name)_$LASTEXITCODE"
  }
  $started += $s.Name
}
Write-Output ("AGX_ETW_STARTED sessions=" + ($started -join ',') + " keywords=$Keywords dir=$Dir")
