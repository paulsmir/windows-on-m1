# Starts guest-run.ps1 as the logged-on user, in the desktop session, not elevated. The host script replaces @RUN@ @OPTIONS@ @LIMIT@ @TRACE@.
$ProgressPreference = 'SilentlyContinue'
$u = (Get-CimInstance Win32_ComputerSystem).UserName
if (!$u) { 'NO_USER'; exit 0 }
$d = "$env:USERPROFILE\dx-visible"
if (Get-Process agx_dx_visible_arm64 -EA 0) { 'ALREADY_RUNNING'; exit 0 }
Remove-Item "$d\@RUN@\done.txt" -EA 0
'@OPTIONS@' | Set-Content "$d\@RUN@.options"
$a = New-ScheduledTaskAction -Execute conhost.exe -Argument "--headless powershell.exe -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File $d\guest-run.ps1 -Run @RUN@ -LimitSeconds @LIMIT@ @TRACE@"
$s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 40)
Register-ScheduledTask -TaskName DxVisible -Action $a -Settings $s -Principal (New-ScheduledTaskPrincipal -UserId $u -LogonType Interactive -RunLevel Limited) -Force | Out-Null
Start-ScheduledTask -TaskName DxVisible
'ARMED'
exit 0
