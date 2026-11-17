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
# EXP2684: a second gate run in the same boot read problem 14 (NEED_RESTART): the AppleAudio image of the
# earlier run was still loaded, so AddDevice may have run the OLD binary.  One gate run per boot.
$svcState = (Get-CimInstance Win32_SystemDriver -Filter "Name='AppleAudio'" -ErrorAction SilentlyContinue).State
'SERVICE_STATE ' + [string]$svcState
if ($svcState -eq 'Running') { 'GATE_REFUSED AppleAudio image still loaded in this boot; reboot first'; exit 5 }

Get-ChildItem $PackageDir -File | ForEach-Object {
    "SHA256 " + (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower() + "  " + $_.Name
}

$add = & pnputil /add-driver (Join-Path $PackageDir 'AppleAudio.inf') 2>&1
$add | ForEach-Object { 'PNPUTIL ' + [string]$_ }
$oem = ($add | Select-String -Pattern '(oem\d+\.inf)' | Select-Object -First 1).Matches.Groups[1].Value
if (-not $oem) { "GATE_FAIL no published oem inf"; exit 3 }

$id = $null
try {
    $gen = & $Devgen /add /hardwareid 'ACPI\APPL0006' 2>&1
    $gen | ForEach-Object { 'DEVGEN ' + [string]$_ }
    $id = ($gen | Select-String -Pattern '(SWD\\DEVGEN\\\S+)' | Select-Object -First 1).Matches.Groups[1].Value
    if (-not $id) { "GATE_FAIL devgen gave no instance id"; exit 4 }

    Start-Sleep -Seconds $WaitSeconds
    $p = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleAudio\Parameters' -ErrorAction SilentlyContinue
    # REG_DWORD reads back as Int32 (0xC000000D is negative): mask, never cast to uint32.
    $step = if ($p -and $null -ne $p.AddStep) { [int64]$p.AddStep -band 0xffffffffL } else { 0 }
    $st = if ($p -and $null -ne $p.AddStatus) { [int64]$p.AddStatus -band 0xffffffffL } else { 0 }
    $code = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode -ErrorAction SilentlyContinue).Data
    $pst = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemStatus -ErrorAction SilentlyContinue).Data
    $svc = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Service -ErrorAction SilentlyContinue).Data
    $ver = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverVersion -ErrorAction SilentlyContinue).Data
    # No -f on strings that carry the instance id (SWD ids contain braces, EXP2680): hex via ToString.
    $pstHex = if ($null -eq $pst) { 'none' } else { ([int64]$pst -band 0xffffffffL).ToString('x8') }
    'DEVNODE ' + [string]$id + ' service=' + [string]$svc + ' driver=' + [string]$ver
    'PREPAREHW problem=' + [string]$code + ' status=0x' + $pstHex + ' (a software devnode is expected to fail PrepareHardware at AMID)'
    'ADDSTEP ' + [string]$step + ' ADDSTATUS 0x' + ([int64]$st).ToString('x8')
    if ($code -eq 14) { 'GATE_INCONCLUSIVE problem 14 NEED_RESTART: a stale AppleAudio image ran AddDevice; reboot and rerun' }
    elseif ($step -eq 999) { 'GATE_PASS EvtDeviceAdd returned success' }
    else { 'GATE_FAIL AddStep ' + [string]$step }
}
finally {
    if ($id) { & $Devgen /remove $id 2>&1 | ForEach-Object { 'DEVGEN_REMOVE ' + [string]$_ } }
    & pnputil /delete-driver $oem /uninstall /force 2>&1 | ForEach-Object { 'PNPUTIL_DEL ' + [string]$_ }
}
