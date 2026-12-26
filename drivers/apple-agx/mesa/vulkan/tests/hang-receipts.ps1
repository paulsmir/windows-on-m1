# The two receipts of a GPU hang for a Vulkan run: hang-receipts.ps1 on|off
#
# on:  only while the installed kernel driver is the one named by -Kernel. Sets
#      Wom1GpuFaultInfoRead and Wom1GpuHangStream and writes down when. The driver
#      reads them at its start only: restart Windows, then run-steps.ps1.
# off: saves every Wom1 value of the device key, reads the file back, then deletes
#      Wom1GpuHangStreamData and both switches. Restart Windows afterwards; until then
#      the running driver still has them on.
# Neither restarts Windows. Last line HANG_RECEIPTS ON, OFF or STOP.
param([Parameter(Mandatory)][ValidateSet('on','off')][string]$Set,
  [ValidatePattern('^[0-9a-fA-F]{64}$')][string]$Kernel='3aafdb4f8899de3a3b8f0a60e1fd59fc1cfd9020ac48b050a87ff69f9d8bfa95')
$ErrorActionPreference='Stop'; Set-Location $PSScriptRoot
$key='HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002\0\Device Parameters'
$switches='Wom1GpuFaultInfoRead','Wom1GpuHangStream'
$marker='SOFTWARE\AgxHangReceiptsThisStart'
function Stop-Here($why){ Write-Output $why; Write-Output 'HANG_RECEIPTS STOP'; exit 1 }
function Values{ $k=Get-Item $key; $h=@{}; foreach($n in $k.GetValueNames()){ if($n -like 'Wom1*'){ $h[$n]=$k.GetValue($n) } }; $h }
$now=(Get-Date).ToUniversalTime()
if($Set -eq 'on'){
  $driver=@(Get-CimInstance Win32_SystemDriver -Filter "Name='AppleAgxAdmission'")
  if($driver.Count -ne 1 -or $driver[0].State -ne 'Running'){ Stop-Here 'the kernel driver does not run' }
  $file=$driver[0].PathName -replace '^\\\?\?\\','' -replace '^\\SystemRoot',"$env:SystemRoot"
  $sum=(Get-FileHash $file -Algorithm SHA256).Hash
  if($sum -ne $Kernel){ Stop-Here "the kernel driver is $sum" }
  $old=Values
  foreach($n in 'Wom1TdrHaltRecover','Wom1TdrHaltObserve','Wom1GpuFaultRecoverChannel'){ if($old[$n]){ Stop-Here "$n is on" } }
  if($old.ContainsKey('Wom1GpuHangStreamData')){ Stop-Here 'Wom1GpuHangStreamData of an earlier hang is there: off saves and deletes it' }
  # This key lives until Windows restarts. The clock alone cannot show a restart: the
  # guest starts with an old time, and LastBootUpTime moves when the clock is set.
  $mark=[Microsoft.Win32.Registry]::LocalMachine.CreateSubKey($marker,[Microsoft.Win32.RegistryKeyPermissionCheck]::Default,[Microsoft.Win32.RegistryOptions]::Volatile)
  if(-not $mark){ Stop-Here 'the marker of this start cannot be made' }
  $mark.Close()
  foreach($n in $switches){ Set-ItemProperty $key $n 1 -Type DWord }
  $new=Values
  foreach($n in $switches){ if($new[$n] -ne 1){ Stop-Here "$n reads back as $($new[$n])" } }
  $now=(Get-Date).ToUniversalTime().ToString('o')
  [IO.File]::WriteAllText("$PSScriptRoot\hang-receipts-on.txt",$now)
  "both are 1 since $now; restart Windows now"; 'HANG_RECEIPTS ON'; exit 0
}
$old=Values
$lines=@($old.Keys | Sort-Object | ForEach-Object { $v=$old[$_]; if($v -is [byte[]]){ "$_ hex $([BitConverter]::ToString($v) -replace '-')" } else { "$_ value $v" } })
$file="$PSScriptRoot\receipts-$($now.ToString('yyyyMMdd-HHmmss')).txt"
if(-not $lines.Count){ Stop-Here 'no Wom1 value can be read' }
[IO.File]::WriteAllLines($file,[string[]]$lines)
if(([IO.File]::ReadAllLines($file) -join "`n") -cne ($lines -join "`n")){ Stop-Here "$file does not read back" }
"saved $($lines.Count) values in $file, SHA-256 $((Get-FileHash $file -Algorithm SHA256).Hash)"
foreach($n in @('Wom1GpuHangStreamData')+$switches){ if($old.ContainsKey($n)){ Remove-ItemProperty $key $n } }
$new=Values
foreach($n in @('Wom1GpuHangStreamData')+$switches){ if($new.ContainsKey($n)){ Stop-Here "$n is still there" } }
Remove-Item "$PSScriptRoot\hang-receipts-on.txt" -ErrorAction SilentlyContinue
'both switches and the stream are gone; restart Windows, then switches.ps1 must print SWITCHES_CLEAR'; 'HANG_RECEIPTS OFF'
