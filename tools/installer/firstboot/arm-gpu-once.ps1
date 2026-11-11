<#
  Arm the AppleAgx GPU driver for the NEXT boot only (run elevated by the user, under the
  working-profile boot.bin that exposes ACPI\APPL0002).  The packaged KMD is a G3
  qualification build: StartDevice consumes Device Parameters\G3Armed=1 once
  (render-admission/src/lifecycle.c AdmissionConsumeGpuvaArm), so a crash cannot loop.
  Same values as the bench stage scripts (EXP2341 stage2341.ps1): G3Armed=1 and
  HKLM\SOFTWARE\Microsoft\Windows\Dwm DisableDDisplay=1 (EXP952).  No Wom1* switch is set.
#>
$ErrorActionPreference = 'Stop'
$id = 'ACPI\APPL0002\0'
$dev = Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue
if (-not $dev) { throw "$id is not present: boot the working-profile boot.bin first" }
$staged = @(Get-WindowsDriver -Online | Where-Object OriginalFileName -match 'AppleAgxRenderAdmission\.inf$')
if ($staged.Count -ne 1) { throw "expected exactly one staged AppleAgx package, found $($staged.Count)" }
$key = "HKLM:\SYSTEM\CurrentControlSet\Enum\$id\Device Parameters"
New-Item -Path $key -Force | Out-Null
New-ItemProperty -Path $key -Name G3Armed -PropertyType DWord -Value 1 -Force | Out-Null
New-ItemProperty -Path 'HKLM:\SOFTWARE\Microsoft\Windows\Dwm' -Name DisableDDisplay -PropertyType DWord -Value 1 -Force | Out-Null
foreach ($hive in 'SYSTEM', 'SOFTWARE') {
    $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($hive, $false); try { $k.Flush() } finally { $k.Close() }
}
if ((Get-ItemProperty $key).G3Armed -ne 1) { throw 'arm readback failed' }
"ARMED_FOR_NEXT_BOOT $($staged[0].Driver)"
