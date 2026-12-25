# A step of the Vulkan port on the guest. Run from the folder of the files.
# Order: model test (no GPU), ICD without a device, WDDM layer 10 then 1000
# cycles and its fence, ICD with the device. The first failure stops the series.
# Nothing is installed. Steps 1 and 2 submit nothing. Before and after each program
# the fault receipts of the kernel driver and event 4101 are read; a change stops too.
#
# Step 3: -Until check (default) asks the kernel driver about a job and does not
# send it; -Until one also runs one dispatch on the GPU; -Until all adds fills,
# copies, timestamps and 160 jobs in a row.
#
# Step 4: the numbered draws of icd_smoke_draw.h (-Draws, default: those every kernel
# driver with scenes builds). check asks about each; one also runs each on the GPU
# with every pixel compared, one after the other; all adds 20 rounds of each.
# Draws 7 to 9 need a kernel driver with AGX_WIN32_DEVICE_FEATURE_FREE_DEPTH.
param([Parameter(Mandatory)][int]$Step,[ValidateSet('check','one','all')][string]$Until='check',[string]$Draws='1,2,3,4,5,6,10,11,12,13')
$ErrorActionPreference='Stop'; Set-Location $PSScriptRoot
$env:AGX_VK_DEVICE=''
# What the kernel driver and Windows write down when a job goes wrong. The driver
# writes from a worker, so look a little later. A change stops the series.
$key='HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002\0\Device Parameters'
function Notes{
  Start-Sleep -Seconds 3
  $values=Get-ItemProperty $key; $notes=[ordered]@{}
  foreach($n in 'Wom1GpuFault','Wom1GpuFaultMapping','Wom1GpuFaultMappingLast','Wom1GpuReset','Wom1G4SubmitFailure','Wom1G4BindRefusal','Wom1FirmwareRecovery'){
    $notes[$n]=if($null -eq $values.$n){'none'}else{[BitConverter]::ToString([byte[]]$values.$n) -replace '-'} }
  $f=$values.Wom1G4SubmitFailure
  $notes['refused submits']=if($null -eq $f){0}else{[BitConverter]::ToUInt32([byte[]]$f,56)}
  try{ $e=@(Get-WinEvent -FilterHashtable @{LogName='System';Id=4101} -MaxEvents 1)[0].RecordId }
  catch{ if($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*'){ throw }; $e=0 }
  $notes['last event 4101']=$e
  $notes
}
function Changes($when){
  $now=Notes; $script:changed=$false
  foreach($n in $now.Keys){ if("$($now[$n])" -cne "$($first[$n])"){ $script:changed=$true; "CHANGED $when ${n}: $($first[$n]) -> $($now[$n])" } }
}
$asked='the KMD would run this job, AGX_VK_SUBMIT=check does not send it'
function Run($exe,$arguments,$seconds,$message,$line){
  Changes 'before'
  if($changed){ Write-Output "STEP$Step STOP receipts before $exe $arguments"; exit 1 }
  $name=[IO.Path]::GetFileNameWithoutExtension($exe)+'-'+($arguments -replace '[^\w]+','_')
  Write-Output "== $exe $arguments"
  $h=@{FilePath=(Join-Path $PSScriptRoot $exe);NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$name.out";RedirectStandardError="$name.err"}
  if($arguments){ $h.ArgumentList=$arguments }
  $p=Start-Process @h; $null=$p.Handle
  $ended=$p.WaitForExit($seconds*1000)
  if($ended){ $p.WaitForExit() }
  Get-Content "$name.out"; Get-Content "$name.err" | Select-Object -First 20
  if(-not $ended){ $p.Kill() }
  Changes 'after'
  if(-not $ended){ Write-Output "STEP$Step STOP timeout $exe $arguments"; exit 1 }
  Write-Output ("exit 0x{0:x}" -f $p.ExitCode)
  if($p.ExitCode){ Write-Output "STEP$Step STOP $exe $arguments"; exit 1 }
  if($message -and -not (Select-String -Path "$name.err" -SimpleMatch $message -Quiet)){
    Write-Output "STEP$Step STOP no message '$message'"; exit 1 }
  if($line -and -not (Select-String -Path "$name.out" -Pattern $line -Quiet)){
    Write-Output "STEP$Step STOP no line '$line'"; exit 1 }
  if($changed){ Write-Output "STEP$Step STOP receipts after $exe $arguments"; exit 1 }
}
foreach($line in Get-Content SHA256SUMS){
  $sum,$file=$line -split '\s+',2
  if((Get-FileHash $file -Algorithm SHA256).Hash -ne $sum){ Write-Output "STEP$Step STOP hash $file"; exit 1 }
}
$first=Notes
foreach($n in $first.Keys){ $v="$($first[$n])"; "at the start ${n}: $(if($v.Length -gt 40){$v.Substring(0,40)+'...'}else{$v})" }
Run 'wddm_test.exe' '' 120
Run 'icd_smoke.exe' 'vulkan_asahi.dll' 60
if($Step -eq 3){
  Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm' 120
  Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm check' 120 $asked
  if($Until -ne 'check'){ Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm compute 1' 180 }
  if($Until -eq 'all'){ Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm compute 20' 300 }
  Write-Output "STEP3 PASS until $Until"; exit 0
}
if($Step -eq 4){
  $list=@($Draws -split ',' | ForEach-Object { [int]$_ })
  if(-not $list.Count -or @($list | Where-Object { $_ -lt 1 -or $_ -gt 13 }).Count){ Write-Output 'STEP4 STOP draws are 1 to 13'; exit 1 }
  # a dispatch first: without a working step 3 no render
  if($Until -ne 'check'){ Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm compute 1' 180 }
  foreach($n in $list){ Run 'icd_smoke.exe' "vulkan_asahi.dll wddm check $n" 120 $asked }
  if($Until -ne 'check'){ foreach($n in $list){ Run 'icd_smoke.exe' "vulkan_asahi.dll wddm render 1 $n" 180 '' "draw $n, .*: 1 times, every pixel right$" } }
  if($Until -eq 'all'){ foreach($n in $list){ Run 'icd_smoke.exe' "vulkan_asahi.dll wddm render 20 $n" 300 '' "draw $n, .*: 20 times, every pixel right$" } }
  Write-Output "STEP4 PASS until $Until draws $($list -join ',')"; exit 0
}
if($Step -ne 1 -and $Step -ne 2){ Write-Output "STEP$Step STOP unknown step"; exit 1 }
Run 'kernel_smoke.exe' 'wddm 10' 60
Run 'kernel_smoke.exe' 'wddm 1000' 600
Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm' 300
Write-Output "STEP$Step PASS"
