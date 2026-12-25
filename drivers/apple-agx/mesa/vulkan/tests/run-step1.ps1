# Vulkan step 1 on the guest. Run from the folder that holds the files.
# Order: model test (no GPU), ICD without a device, WDDM layer 10 then 1000
# cycles, ICD with the device. The first failure stops the series. Nothing is
# installed or submitted.
$ErrorActionPreference='Stop'; Set-Location $PSScriptRoot
$env:AGX_VK_DEVICE=''
function Step($exe,$arguments,$seconds){
  $name=[IO.Path]::GetFileNameWithoutExtension($exe)+'-'+($arguments -replace '[^\w]+','_')
  Write-Output "== $exe $arguments"
  $h=@{FilePath=(Join-Path $PSScriptRoot $exe);NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$name.out";RedirectStandardError="$name.err"}
  if($arguments){ $h.ArgumentList=$arguments }
  $p=Start-Process @h; $null=$p.Handle
  $ended=$p.WaitForExit($seconds*1000)
  if($ended){ $p.WaitForExit() }
  Get-Content "$name.out"; Get-Content "$name.err" | Select-Object -First 20
  if(-not $ended){ $p.Kill(); Write-Output "STEP1 STOP timeout $exe $arguments"; exit 1 }
  Write-Output ("exit 0x{0:x}" -f $p.ExitCode)
  if($p.ExitCode){ Write-Output "STEP1 STOP $exe $arguments"; exit 1 }
}
foreach($line in Get-Content SHA256SUMS){
  $sum,$file=$line -split '\s+',2
  if((Get-FileHash $file -Algorithm SHA256).Hash -ne $sum){ Write-Output "STEP1 STOP hash $file"; exit 1 }
}
Step 'wddm_test.exe' '' 120
Step 'icd_smoke.exe' 'vulkan_asahi.dll' 60
Step 'kernel_smoke.exe' 'wddm 10' 60
Step 'kernel_smoke.exe' 'wddm 1000' 600
Step 'icd_smoke.exe' 'vulkan_asahi.dll wddm' 300
Write-Output 'STEP1 PASS'
