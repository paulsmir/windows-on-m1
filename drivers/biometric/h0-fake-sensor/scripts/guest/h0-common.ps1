# h0-common.ps1 - checks shared by the H0 guest scripts.
$ErrorActionPreference = 'Stop'
$H0 = $PSScriptRoot

function Assert-H0Machine {
    $me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'run this elevated' }
    # Without a command h0ctl checks the machine and prints its usage.
    if ((& "$H0\h0ctl.exe" | Out-String) -notmatch 'selftest') { throw 'this is not a known virtual machine' }
}

function Assert-H0Files {
    foreach ($line in Get-Content "$H0\SHA256SUMS.txt") {
        $hash, $name = $line -split '  ', 2
        if ((Get-FileHash (Join-Path $H0 $name) -Algorithm SHA256).Hash -ne $hash) { throw "changed file: $name" }
    }
}

# The facts that decide how a result reads; written before every stage.
function Get-H0State {
    $os = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    $guard = Get-CimInstance -Namespace root\Microsoft\Windows\DeviceGuard -ClassName Win32_DeviceGuard -ErrorAction SilentlyContinue
    $tpm = Get-Tpm -ErrorAction SilentlyContinue
    $secure = try { Confirm-SecureBootUEFI } catch { "unknown: $($_.Exception.Message)" }
    [pscustomobject]@{
        TimeUtc     = (Get-Date).ToUniversalTime().ToString('s')
        Build       = "$($os.CurrentBuild).$($os.UBR) $($os.EditionID)"
        Arch        = $env:PROCESSOR_ARCHITECTURE
        StartOptions = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control').SystemStartOptions
        SecureBoot  = $secure
        TpmReady    = $tpm.TpmReady
        VbsStatus   = $guard.VirtualizationBasedSecurityStatus
        VbsRunning  = $guard.SecurityServicesRunning -join ','
    } | Format-List | Out-String
}
