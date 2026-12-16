# tracegate.ps1 (2026-12-16, architect trace-file rule 3 + pending_delete refinement; read-only): the chain-start gate on UMD trace leftovers.
# Prints one line: TRACEGATE env=[<machine APPLE_AGX_UMD_TRACE_FILE>] appl0002=[<status>/<problem>] drv=[<bound version>] big=[<EXP*-Trace\umd.log over 1 GiB: name:MiB,...>] files=<n> pend=[<EXP*-Trace names whose umd.log is in PendingFileRenameOperations with an empty target>] cfree=<C: free MB>
$v=[Environment]::GetEnvironmentVariable('APPLE_AGX_UMD_TRACE_FILE','Machine')
$d=Get-PnpDevice -InstanceId 'ACPI\APPL0002\0' -ErrorAction SilentlyContinue
$drv=(Get-CimInstance Win32_VideoController | Where-Object PNPDeviceID -like 'ACPI\APPL0002*' | Select-Object -First 1).DriverVersion
$f=@(Get-ChildItem -Path 'C:\ProgramData' -Directory -Filter 'EXP*-Trace' -ErrorAction SilentlyContinue | ForEach-Object { Get-Item (Join-Path $_.FullName 'umd.log') -ErrorAction SilentlyContinue } | Where-Object { $_ })
$big=@($f | Where-Object { $_.Length -gt 1073741824 } | ForEach-Object { (Split-Path $_.DirectoryName -Leaf) + ':' + [int]($_.Length/1MB) }) -join ','
# PendingFileRenameOperations: REG_MULTI_SZ of (source, target) pairs; a delete has an empty target. Read raw so empty strings keep their slots.
$k=[Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('SYSTEM\CurrentControlSet\Control\Session Manager')
$a=@($k.GetValue('PendingFileRenameOperations',@(),'DoNotExpandEnvironmentNames'))
$pend=@(for($i=0;$i+1 -lt $a.Count;$i+=2){ if($a[$i+1] -eq '' -and $a[$i] -match '\\ProgramData\\(EXP[0-9]{4}[a-z]?-Trace)\\umd\.log$'){ $Matches[1] } }) -join ','
$cf=[int]((Get-PSDrive C).Free/1MB)
'TRACEGATE env=[{0}] appl0002=[{1}/{2}] drv=[{3}] big=[{4}] files={5} pend=[{6}] cfree={7}' -f $v, $d.Status, $d.Problem, $drv, $big, $f.Count, $pend, $cf
