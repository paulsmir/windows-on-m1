# tracegate.ps1 (2026-12-16, architect trace-file rule 3; read-only): the chain-start gate on UMD trace leftovers.
# Prints one line: TRACEGATE env=[<machine APPLE_AGX_UMD_TRACE_FILE>] appl0002=[<status>/<problem>] drv=[<bound version>] big=[<EXP*-Trace\umd.log over 1 GiB: name:MiB,...>] files=<n>
$v=[Environment]::GetEnvironmentVariable('APPLE_AGX_UMD_TRACE_FILE','Machine')
$d=Get-PnpDevice -InstanceId 'ACPI\APPL0002\0' -ErrorAction SilentlyContinue
$drv=(Get-CimInstance Win32_VideoController | Where-Object PNPDeviceID -like 'ACPI\APPL0002*' | Select-Object -First 1).DriverVersion
$f=@(Get-ChildItem -Path 'C:\ProgramData' -Directory -Filter 'EXP*-Trace' -ErrorAction SilentlyContinue | ForEach-Object { Get-Item (Join-Path $_.FullName 'umd.log') -ErrorAction SilentlyContinue } | Where-Object { $_ })
$big=@($f | Where-Object { $_.Length -gt 1073741824 } | ForEach-Object { (Split-Path $_.DirectoryName -Leaf) + ':' + [int]($_.Length/1MB) }) -join ','
'TRACEGATE env=[{0}] appl0002=[{1}/{2}] drv=[{3}] big=[{4}] files={5}' -f $v, $d.Status, $d.Problem, $drv, $big, $f.Count
