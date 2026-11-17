# AppleAudio add-path gate: run EvtDeviceAdd without the audio hardware (H1 EXP2674/2677/2678).
#
# Binds the package to a software devnode (devgen, SWD\DEVGEN\..., gone at the next reboot) that
# carries the hardware id ACPI\APPL0006, so EvtDeviceAdd runs exactly as on the ACPI devnode.  The
# driver touches no hardware before PrepareHardware; on a software devnode PrepareHardware fails
# closed at the ACPI AMID evaluation (no ACPI parent, no MMIO resources), which is expected here.
# PASS = Services\AppleAudio\Parameters AddStep 999 (EvtDeviceAdd returned success).
#
# Preconditions: an ARM64 Windows that trusts the package signer (the bench guest); the real
# ACPI\APPL0006\0 devnode disabled or without a started driver, so only the software devnode binds.
# Usage (elevated): powershell -ExecutionPolicy Bypass -File addpath-gate.ps1 -PackageDir <dir> -Devgen <devgen.exe>
param(
    [Parameter(Mandatory = $true)][string]$PackageDir,
    [Parameter(Mandatory = $true)][string]$Devgen,
    [int]$WaitSeconds = 15
)
$ErrorActionPreference = "Stop"

$real = Get-PnpDevice -InstanceId 'ACPI\APPL0006\0' -ErrorAction SilentlyContinue
if ($real -and $real.Status -eq 'OK') { "GATE_REFUSED ACPI\APPL0006\0 is started; disable it first"; exit 2 }
"REAL_DEVNODE " + $(if ($real) { $real.Status } else { 'absent' })

Get-ChildItem $PackageDir -File | ForEach-Object {
    "SHA256 " + (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower() + "  " + $_.Name
}

$add = & pnputil /add-driver (Join-Path $PackageDir 'AppleAudio.inf') 2>&1
$add | ForEach-Object { "PNPUTIL $_" }
$oem = ($add | Select-String -Pattern '(oem\d+\.inf)' | Select-Object -First 1).Matches.Groups[1].Value
if (-not $oem) { "GATE_FAIL no published oem inf"; exit 3 }

$id = $null
try {
    $gen = & $Devgen /add /hardwareid 'ACPI\APPL0006' 2>&1
    $gen | ForEach-Object { "DEVGEN $_" }
    $id = ($gen | Select-String -Pattern '(SWD\\DEVGEN\\\S+)' | Select-Object -First 1).Matches.Groups[1].Value
    if (-not $id) { "GATE_FAIL devgen gave no instance id"; exit 4 }

    Start-Sleep -Seconds $WaitSeconds
    $p = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleAudio\Parameters' -ErrorAction SilentlyContinue
    $step = if ($p) { [uint32]$p.AddStep } else { 0 }
    $st = if ($p) { [uint32]$p.AddStatus } else { 0 }
    $code = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode -ErrorAction SilentlyContinue).Data
    $pst = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemStatus -ErrorAction SilentlyContinue).Data
    $svc = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Service -ErrorAction SilentlyContinue).Data
    $ver = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverVersion -ErrorAction SilentlyContinue).Data
    "DEVNODE $id service=$svc driver=$ver problem=$code status=0x{0:x8}" -f [uint32]$pst
    "ADDSTEP $step ADDSTATUS 0x{0:x8}" -f $st
    if ($step -eq 999) { "GATE_PASS EvtDeviceAdd returned success (PrepareHardware may fail on a software devnode)" }
    else { "GATE_FAIL AddStep $step" }
}
finally {
    if ($id) { & $Devgen /remove $id 2>&1 | ForEach-Object { "DEVGEN_REMOVE $_" } }
    & pnputil /delete-driver $oem /uninstall /force 2>&1 | ForEach-Object { "PNPUTIL_DEL $_" }
}
