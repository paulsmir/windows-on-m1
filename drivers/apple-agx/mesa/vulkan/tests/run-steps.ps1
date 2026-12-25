# A step of the Vulkan port on the guest. Run from the folder of the files.
# Order: model test (no GPU), ICD without a device, WDDM layer 10 then 1000
# cycles and its fence, ICD with the device. The first failure stops the series.
# Nothing is installed. Steps 1 and 2 submit nothing.
#
# Step 3: -Until check (default) asks the kernel driver about a job and does not
# send it; -Until one also runs one dispatch on the GPU; -Until all adds fills,
# copies, timestamps and 160 jobs in a row.
param([Parameter(Mandatory)][int]$Step,[ValidateSet('check','one','all')][string]$Until='check')
$ErrorActionPreference='Stop'; Set-Location $PSScriptRoot
$env:AGX_VK_DEVICE=''
function Run($exe,$arguments,$seconds,$message){
  $name=[IO.Path]::GetFileNameWithoutExtension($exe)+'-'+($arguments -replace '[^\w]+','_')
  Write-Output "== $exe $arguments"
  $h=@{FilePath=(Join-Path $PSScriptRoot $exe);NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$name.out";RedirectStandardError="$name.err"}
  if($arguments){ $h.ArgumentList=$arguments }
  $p=Start-Process @h; $null=$p.Handle
  $ended=$p.WaitForExit($seconds*1000)
  if($ended){ $p.WaitForExit() }
  Get-Content "$name.out"; Get-Content "$name.err" | Select-Object -First 20
  if(-not $ended){ $p.Kill(); Write-Output "STEP$Step STOP timeout $exe $arguments"; exit 1 }
  Write-Output ("exit 0x{0:x}" -f $p.ExitCode)
  if($p.ExitCode){ Write-Output "STEP$Step STOP $exe $arguments"; exit 1 }
  if($message -and -not (Select-String -Path "$name.err" -SimpleMatch $message -Quiet)){
    Write-Output "STEP$Step STOP no message '$message'"; exit 1 }
}
foreach($line in Get-Content SHA256SUMS){
  $sum,$file=$line -split '\s+',2
  if((Get-FileHash $file -Algorithm SHA256).Hash -ne $sum){ Write-Output "STEP$Step STOP hash $file"; exit 1 }
}
Run 'wddm_test.exe' '' 120
Run 'icd_smoke.exe' 'vulkan_asahi.dll' 60
if($Step -eq 3){
  Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm' 120
  Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm check' 120 'the KMD would run this job, AGX_VK_SUBMIT=check does not send it'
  if($Until -ne 'check'){ Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm compute 1' 180 }
  if($Until -eq 'all'){ Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm compute 20' 300 }
  Write-Output "STEP3 PASS until $Until"; exit 0
}
Run 'kernel_smoke.exe' 'wddm 10' 60
Run 'kernel_smoke.exe' 'wddm 1000' 600
Run 'icd_smoke.exe' 'vulkan_asahi.dll wddm' 300
Write-Output "STEP$Step PASS"
