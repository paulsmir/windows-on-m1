# T6: stop both AppleAgx sessions and print what the host must fetch.
# Prints one AGX_ETW_FILE <name> bytes=<n> sha256=<hex> per ETL, then
# AGX_ETW_STOPPED; AGX_ETW_STOP_FAILED <reason> and exit 1 otherwise.
param([string]$Dir = 'C:\agx-etw')
$ErrorActionPreference = 'Stop'
$failed = $null
foreach ($name in @('agxkmd', 'agxumd')) {
  & logman.exe stop $name -ets | Out-Null
  if ($LASTEXITCODE -ne 0 -and -not $failed) { $failed = "logman_$($name)_$LASTEXITCODE" }
}
foreach ($name in @('agxkmd', 'agxumd')) {
  $etl = Join-Path $Dir ($name + '.etl')
  if (-not (Test-Path $etl)) {
    if (-not $failed) { $failed = "missing_$name" }
    continue
  }
  $item = Get-Item $etl
  $hash = (Get-FileHash -Algorithm SHA256 -Path $etl).Hash.ToLowerInvariant()
  Write-Output "AGX_ETW_FILE $($name).etl bytes=$($item.Length) sha256=$hash"
}
if ($failed) {
  Write-Output "AGX_ETW_STOP_FAILED $failed"
  exit 1
}
Write-Output "AGX_ETW_STOPPED dir=$Dir"
