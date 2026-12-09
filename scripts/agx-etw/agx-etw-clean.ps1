# T6: delete the ETLs after the host fetched them (the 4 GiB disk gate).
# Deletes a file only when its SHA-256 equals the hash the host verified.
# Prints AGX_ETW_CLEANED, or AGX_ETW_CLEAN_REFUSED <reason> and exits 1.
param([string]$Dir = 'C:\agx-etw', [string]$KmdSha256, [string]$UmdSha256)
$ErrorActionPreference = 'Stop'
$want = @{ 'agxkmd' = $KmdSha256; 'agxumd' = $UmdSha256 }
foreach ($name in @('agxkmd', 'agxumd')) {
  $etl = Join-Path $Dir ($name + '.etl')
  if (-not $want[$name]) { Write-Output "AGX_ETW_CLEAN_REFUSED no_hash_$name"; exit 1 }
  if (-not (Test-Path $etl)) { Write-Output "AGX_ETW_CLEAN_REFUSED missing_$name"; exit 1 }
  $hash = (Get-FileHash -Algorithm SHA256 -Path $etl).Hash.ToLowerInvariant()
  if ($hash -ne $want[$name].ToLowerInvariant()) { Write-Output "AGX_ETW_CLEAN_REFUSED hash_$name"; exit 1 }
}
foreach ($name in @('agxkmd', 'agxumd')) {
  Remove-Item -LiteralPath (Join-Path $Dir ($name + '.etl'))
}
Write-Output "AGX_ETW_CLEANED dir=$Dir"
