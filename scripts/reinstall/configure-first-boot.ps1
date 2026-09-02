[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$PayloadRoot = 'C:\J313-Reinstall'
$AppleInputRoot = Join-Path $PayloadRoot 'AppleInput'
$AppleInputInstance = 'ACPI\APPL0001\0'
$GpuInstance = 'ACPI\APPL0002\0'
$RetryTaskName = 'J313-FinishProvisioning'
$SshCapabilityName = 'OpenSSH.Server~~~~0.0.1.0'
$StartedAt = Get-Date
$script:Errors = @()
$script:Blockers = @()
$script:PayloadHashes = [ordered]@{}
$script:AppleInputResult = [ordered]@{}
$script:SshResult = [ordered]@{}

$ExpectedPayload = [ordered]@{
    'AppleInput\AppleInput.sys' = '15fbb42e0b7a686282c7874495fb1ac0214096a81a20e879b1a2690c9c19c1ef'
    'AppleInput\AppleInput.inf' = '6d57e67faa703e0698027c587d7761bb0b3287fbc96575daeb6573159fec0a23'
    'AppleInput\appleinput.cat' = '325875ac2aacabfbb2ab008dcb31149bb7e9c7361143e7d16e31bac61cd8bd07'
    'AppleInput\AppleInputTest.cer' = 'fea6b5b61a715ec47317abcfb77988d56023a218e7a373b8347237449d1269ed'
    'air.pub' = '44cd215090d342a00b4d6e3338e50c263bc697f6c20437ec8139192549ae38d0'
}
$ExpectedSshFingerprint = 'SHA256:pzT35zYDdvVfzT6yC9rGt3WPATApWtH2yoemlH2Rbmg'

function Add-ErrorRecord([string]$Stage, [string]$Message) {
    $script:Errors += [ordered]@{ Stage = $Stage; Message = $Message }
}

function Add-Blocker([string]$Stage, [string]$Message) {
    $script:Blockers += [ordered]@{ Stage = $Stage; Message = $Message }
}

function Assert-NoPrivateKeyPayload {
    $privateName = '(?i)^(air|id_(rsa|dsa|ecdsa|ed25519)|.+\.(pem|key|ppk))$'
    $privateHeader = 'BEGIN (OPENSSH |RSA |EC |DSA )?PRIVATE KEY'
    foreach ($file in @(Get-ChildItem -LiteralPath $PayloadRoot -File -Recurse)) {
        if ($file.Name -match $privateName) {
            throw "Forbidden private-key-like payload: $($file.FullName)"
        }
        if ($file.Length -le 65536) {
            $text = [IO.File]::ReadAllText($file.FullName)
            if ($text -match $privateHeader) {
                throw "Private key header found in payload: $($file.FullName)"
            }
        }
    }
}

function Get-NormalizedManifestPath([string]$Path) {
    return $Path.Trim().Replace('/', '\').TrimStart([char[]]@('.', '\'))
}

function Assert-PayloadManifest {
    $manifestPath = Join-Path $PayloadRoot 'payload.sha256'
    if (!(Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
        throw "Payload manifest not found: $manifestPath"
    }

    $manifest = @{}
    foreach ($line in @(Get-Content -LiteralPath $manifestPath)) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        if ($line -notmatch '^([0-9A-Fa-f]{64})\s+[ *]?(.+?)\s*$') {
            throw "Malformed payload manifest line: $line"
        }
        $relative = Get-NormalizedManifestPath $Matches[2]
        if ($relative -match '(?i)(^|\\)(air|id_(rsa|dsa|ecdsa|ed25519))$' -or
                $relative -match '(?i)\.(pem|key|ppk)$') {
            throw "Forbidden private-key path in payload manifest: $relative"
        }
        if ($manifest.ContainsKey($relative)) {
            throw "Duplicate payload manifest path: $relative"
        }
        $manifest[$relative] = $Matches[1].ToLowerInvariant()
    }

    foreach ($entry in $ExpectedPayload.GetEnumerator()) {
        $relative = $entry.Key
        $expected = $entry.Value.ToLowerInvariant()
        if (!$manifest.ContainsKey($relative) -or $manifest[$relative] -ne $expected) {
            throw "Payload manifest identity mismatch for $relative"
        }
        $path = Join-Path $PayloadRoot $relative
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
            throw "Payload file not found: $path"
        }
        $actual = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actual -ne $expected) {
            throw "Payload SHA-256 mismatch for $relative`: expected $expected, got $actual"
        }
        $script:PayloadHashes[$relative] = $actual
    }
}

function Get-SshPublicKeyFingerprint([string]$Path) {
    $lines = @([IO.File]::ReadAllLines($Path) | Where-Object { $_.Trim().Length -gt 0 })
    if ($lines.Count -ne 1 -or $lines[0] -notmatch '^ssh-ed25519\s+([A-Za-z0-9+/=]+)(?:\s+\S.*)?$') {
        throw 'air.pub must contain exactly one ssh-ed25519 public key line.'
    }
    $blob = [Convert]::FromBase64String($Matches[1])
    $sha256 = [Security.Cryptography.SHA256]::Create()
    try {
        $digest = $sha256.ComputeHash($blob)
    } finally {
        $sha256.Dispose()
    }
    return 'SHA256:' + [Convert]::ToBase64String($digest).TrimEnd('=')
}

function Invoke-PnpUtil([string[]]$Arguments, [int[]]$AllowedExitCodes = @(0)) {
    $output = @(& pnputil.exe @Arguments 2>&1 | ForEach-Object { "$_" })
    $exitCode = $LASTEXITCODE
    if ($AllowedExitCodes -notcontains $exitCode) {
        throw "pnputil $($Arguments -join ' ') failed with exit code $exitCode`: $($output -join '; ')"
    }
    return [ordered]@{ Arguments = $Arguments; ExitCode = $exitCode; Output = $output }
}

function Get-DeviceRecord([string]$InstanceId) {
    $device = Get-PnpDevice -InstanceId $InstanceId -ErrorAction SilentlyContinue
    if (!$device) { return $null }
    $problem = Get-PnpDeviceProperty -InstanceId $InstanceId `
        -KeyName 'DEVPKEY_Device_ProblemCode' -ErrorAction SilentlyContinue
    $driverInf = Get-PnpDeviceProperty -InstanceId $InstanceId `
        -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue
    return [ordered]@{
        InstanceId = $InstanceId
        Status = "$($device.Status)"
        ProblemCode = if ($problem) { $problem.Data } else { $null }
        DriverInf = if ($driverInf) { $driverInf.Data } else { $null }
    }
}

function Get-VhfChildren {
    return @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object {
        $_.InstanceId -like 'HID\HID_DEVICE_SYSTEM_VHF*'
    } | ForEach-Object {
        [ordered]@{ InstanceId = $_.InstanceId; Status = "$($_.Status)"; FriendlyName = $_.FriendlyName }
    })
}

function Wait-AppleInputHealthy {
    $deadline = (Get-Date).AddSeconds(30)
    do {
        $parent = Get-DeviceRecord $AppleInputInstance
        $vhfChildren = @(Get-VhfChildren)
        $unhealthyChildren = @($vhfChildren | Where-Object Status -ne 'OK')
        if ($parent -and $parent.Status -eq 'OK' -and $parent.ProblemCode -eq 0 -and
                (Get-ServiceState 'AppleInput') -eq 'Running' -and
                $vhfChildren.Count -ge 2 -and $unhealthyChildren.Count -eq 0) {
            return [ordered]@{ Parent = $parent; VhfChildren = $vhfChildren }
        }
        Start-Sleep -Milliseconds 500
    } while ((Get-Date) -lt $deadline)
    throw 'AppleInput did not reach healthy parent/service/two-VHF-child state within 30 seconds.'
}

function Install-PinnedCertificate([string]$Path) {
    $certificate = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($Path)
    foreach ($store in @('Cert:\LocalMachine\Root', 'Cert:\LocalMachine\TrustedPublisher')) {
        $present = Get-ChildItem -LiteralPath $store | Where-Object Thumbprint -eq $certificate.Thumbprint
        if (!$present) {
            Import-Certificate -FilePath $Path -CertStoreLocation $store -Confirm:$false | Out-Null
        }
    }
    return $certificate.Thumbprint
}

function Install-AppleInput {
    $appleInputInf = Join-Path $AppleInputRoot 'AppleInput.inf'
    $certificatePath = Join-Path $AppleInputRoot 'AppleInputTest.cer'
    $thumbprint = Install-PinnedCertificate $certificatePath
    $install = Invoke-PnpUtil @("/add-driver", $appleInputInf, "/install") @(0, 259)

    $parent = @(Get-PnpDevice -PresentOnly -InstanceId $AppleInputInstance -ErrorAction SilentlyContinue)
    if ($parent.Count -ne 1) {
        throw "Expected one present $AppleInputInstance, found $($parent.Count)."
    }
    $publishedInf = (Get-PnpDeviceProperty -InstanceId $AppleInputInstance `
        -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction Stop).Data
    if ($publishedInf -notmatch '^oem\d+\.inf$') {
        throw "APPL0001 did not report a published INF identity: $publishedInf"
    }
    $publishedInfPath = Join-Path $env:windir (Join-Path 'INF' $publishedInf)
    $publishedInfHash = (Get-FileHash -LiteralPath $publishedInfPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($publishedInfHash -ne $ExpectedPayload['AppleInput\AppleInput.inf']) {
        throw "Bound AppleInput INF hash mismatch for $publishedInf"
    }

    $parameters = 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleInput\Parameters'
    New-Item -Path $parameters -Force | Out-Null
    New-ItemProperty -Path $parameters -Name TransportOnly -PropertyType DWord -Value 0 -Force | Out-Null
    New-ItemProperty -Path $parameters -Name PublishKeyboard -PropertyType DWord -Value 1 -Force | Out-Null
    New-ItemProperty -Path $parameters -Name PublishTrackpad -PropertyType DWord -Value 1 -Force | Out-Null
    $restart = Invoke-PnpUtil @("/restart-device", $AppleInputInstance)
    $health = Wait-AppleInputHealthy

    $script:AppleInputResult = [ordered]@{
        Complete = $true
        CertificateThumbprint = $thumbprint
        PublishedInf = $publishedInf
        PublishedInfHash = $publishedInfHash
        Install = $install
        Restart = $restart
        Health = $health
    }
}

function Set-SshdPasswordAuthentication([string]$Path) {
    $lines = if (Test-Path -LiteralPath $Path) { @([IO.File]::ReadAllLines($Path)) } else { @() }
    $output = New-Object Collections.Generic.List[string]
    $inserted = $false
    foreach ($line in $lines) {
        if ($line -match '^\s*#?\s*PasswordAuthentication\s+') {
            if (!$inserted) {
                $output.Add('PasswordAuthentication no')
                $inserted = $true
            }
            continue
        }
        if (!$inserted -and $line -match '^\s*Match\s+') {
            $output.Add('PasswordAuthentication no')
            $inserted = $true
        }
        $output.Add($line)
    }
    if (!$inserted) { $output.Add('PasswordAuthentication no') }
    [IO.File]::WriteAllLines($Path, $output, (New-Object System.Text.UTF8Encoding($false)))
}

function Register-ProvisioningRetry {
    $arguments = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File C:\J313-Reinstall\configure-first-boot.ps1'
    $action = New-ScheduledTaskAction -Execute 'PowerShell.exe' -Argument $arguments
    $startup = New-ScheduledTaskTrigger -AtStartup
    $recurring = New-ScheduledTaskTrigger -Once -At (Get-Date).AddMinutes(5) `
        -RepetitionInterval ([TimeSpan]::FromMinutes(5)) `
        -RepetitionDuration ([TimeSpan]::FromDays(3650))
    $settings = New-ScheduledTaskSettingsSet -StartWhenAvailable `
        -ExecutionTimeLimit ([TimeSpan]::FromMinutes(4))
    Register-ScheduledTask -TaskName $RetryTaskName -Action $action `
        -Trigger @($startup, $recurring) -Settings $settings -User 'SYSTEM' `
        -RunLevel Highest -Force | Out-Null
}

function Remove-ProvisioningRetry {
    if (Get-ScheduledTask -TaskName $RetryTaskName -ErrorAction SilentlyContinue) {
        Unregister-ScheduledTask -TaskName $RetryTaskName -Confirm:$false
    }
}

function Install-OpenSsh {
    $capability = Get-WindowsCapability -Online -Name $SshCapabilityName
    if ($capability.State -eq 'NotPresent') {
        try {
            Add-WindowsCapability -Online -Name $SshCapabilityName -ErrorAction Stop | Out-Null
        } catch {
            $message = "OpenSSH capability payload unavailable: $($_.Exception.Message)"
            Add-Blocker 'OpenSSHCapability' $message
            Register-ProvisioningRetry
            $script:SshResult = [ordered]@{ Complete = $false; Blocker = $message }
            return $false
        }
        $capability = Get-WindowsCapability -Online -Name $SshCapabilityName
    }
    if ($capability.State -ne 'Installed') {
        $message = "OpenSSH capability state is $($capability.State), not Installed."
        Add-Blocker 'OpenSSHCapability' $message
        Register-ProvisioningRetry
        $script:SshResult = [ordered]@{ Complete = $false; Blocker = $message }
        return $false
    }

    Set-Service -Name sshd -StartupType Automatic
    Start-Service -Name sshd
    $sshDirectory = Join-Path $env:ProgramData 'ssh'
    New-Item -ItemType Directory -Path $sshDirectory -Force | Out-Null
    $publicKeyPath = Join-Path $PayloadRoot 'air.pub'
    $fingerprint = Get-SshPublicKeyFingerprint $publicKeyPath
    if ($fingerprint -cne $ExpectedSshFingerprint) {
        throw "SSH public-key fingerprint mismatch: expected $ExpectedSshFingerprint, got $fingerprint"
    }
    $keyLine = ([IO.File]::ReadAllLines($publicKeyPath) | Where-Object { $_.Trim() })[0].Trim()
    $authorizedKeys = Join-Path $sshDirectory 'administrators_authorized_keys'
    [IO.File]::WriteAllText($authorizedKeys, $keyLine + "`n", (New-Object System.Text.UTF8Encoding($false)))
    & icacls.exe $authorizedKeys /inheritance:r /grant:r '*S-1-5-18:F' '*S-1-5-32-544:F' | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "icacls failed with exit code $LASTEXITCODE" }

    $configPath = Join-Path $sshDirectory 'sshd_config'
    Set-SshdPasswordAuthentication $configPath
    $firewall = Get-NetFirewallRule -Name 'OpenSSH-Server-In-TCP' -ErrorAction SilentlyContinue
    if (!$firewall) { throw 'Built-in OpenSSH-Server-In-TCP firewall rule is absent.' }
    Set-NetFirewallRule -Name 'OpenSSH-Server-In-TCP' -Enabled True -Profile Private
    Restart-Service -Name sshd

    $script:SshResult = [ordered]@{
        Complete = $true
        CapabilityState = "$($capability.State)"
        Service = "$(Get-Service -Name sshd | Select-Object -ExpandProperty Status)"
        KeyFingerprint = $fingerprint
        AuthorizedKeysPath = $authorizedKeys
        PasswordAuthentication = 'no'
        FirewallRule = 'OpenSSH-Server-In-TCP'
    }
    return $true
}

function Set-BaselineSettings {
    & powercfg.exe /hibernate off
    if ($LASTEXITCODE -ne 0) { throw "powercfg /hibernate off failed with exit code $LASTEXITCODE" }
    $power = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power'
    New-ItemProperty -Path $power -Name HiberbootEnabled -PropertyType DWord -Value 0 -Force | Out-Null

    $winlogon = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon'
    New-ItemProperty -Path $winlogon -Name AutoAdminLogon -PropertyType String -Value '0' -Force | Out-Null
    foreach ($name in @('DefaultPassword', 'AutoLogonCount')) {
        Remove-ItemProperty -Path $winlogon -Name $name -ErrorAction SilentlyContinue
    }
}

function Get-ServiceState([string]$Name) {
    $service = Get-Service -Name $Name -ErrorAction SilentlyContinue
    if ($service) { return "$($service.Status)" }
    return 'Absent'
}

function Get-RecentSystemEvidence {
    $since = (Get-Date).AddHours(-24)
    $event129 = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 129; StartTime = $since } `
        -ErrorAction SilentlyContinue | Where-Object ProviderName -eq 'stornvme')
    $bugchecks = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 1001; StartTime = $since } `
        -ErrorAction SilentlyContinue | Where-Object ProviderName -eq 'Microsoft-Windows-WER-SystemErrorReporting')
    $kernel41 = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 41; StartTime = $since } `
        -ErrorAction SilentlyContinue | Where-Object ProviderName -eq 'Microsoft-Windows-Kernel-Power')
    return [ordered]@{
        SinceUtc = $since.ToUniversalTime().ToString('o')
        Event129Count = $event129.Count
        BugCheckCount = $bugchecks.Count
        KernelEvent41Count = $kernel41.Count
    }
}

function Get-BaselineSnapshot {
    $parameters = Get-ItemProperty `
        -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleInput\Parameters' `
        -ErrorAction SilentlyContinue
    $children = @(Get-VhfChildren)
    return [ordered]@{
        NumberOfLogicalProcessors = (Get-CimInstance Win32_ComputerSystem).NumberOfLogicalProcessors
        Services = [ordered]@{
            AppleInput = Get-ServiceState 'AppleInput'
            sshd = Get-ServiceState 'sshd'
            stornvme = Get-ServiceState 'stornvme'
        }
        APPL0001 = Get-DeviceRecord $AppleInputInstance
        APPL0002 = Get-DeviceRecord $GpuInstance
        AppleInputParameters = if ($parameters) {
            [ordered]@{
                TransportOnly = $parameters.TransportOnly
                PublishKeyboard = $parameters.PublishKeyboard
                PublishTrackpad = $parameters.PublishTrackpad
            }
        } else { $null }
        VhfChildren = $children
        Events = Get-RecentSystemEvidence
    }
}

function Write-Receipt([bool]$Complete) {
    $receipt = [ordered]@{
        FormatVersion = 1
        StartedAtUtc = $StartedAt.ToUniversalTime().ToString('o')
        CompletedAtUtc = (Get-Date).ToUniversalTime().ToString('o')
        Complete = $Complete
        Blockers = $script:Blockers
        Errors = $script:Errors
        PayloadHashes = $script:PayloadHashes
        AppleInput = $script:AppleInputResult
        SSH = $script:SshResult
        Baseline = Get-BaselineSnapshot
    }
    $json = $receipt | ConvertTo-Json -Depth 8
    [IO.File]::WriteAllText(
        (Join-Path $PayloadRoot 'first-boot-result.json'),
        $json + "`n",
        (New-Object System.Text.UTF8Encoding($false)))
}

function Invoke-Provisioning {
    $complete = $false
    $exitCode = 1
    try {
        Assert-NoPrivateKeyPayload
        Assert-PayloadManifest

        try { Install-AppleInput } catch { Add-ErrorRecord 'AppleInput' $_.Exception.Message }
        $sshComplete = $false
        try { $sshComplete = Install-OpenSsh } catch { Add-ErrorRecord 'OpenSSH' $_.Exception.Message }
        try { Set-BaselineSettings } catch { Add-ErrorRecord 'BaselineSettings' $_.Exception.Message }

        $complete = ($script:Errors.Count -eq 0 -and $script:Blockers.Count -eq 0 -and
            $script:AppleInputResult.Complete -eq $true -and $sshComplete)
        if ($complete) {
            Remove-ProvisioningRetry
            $exitCode = 0
        }
    } catch {
        Add-ErrorRecord 'PayloadValidation' $_.Exception.Message
    } finally {
        try { Write-Receipt $complete } catch {
            Add-ErrorRecord 'Receipt' $_.Exception.Message
            $exitCode = 1
        }
    }
    exit $exitCode
}

Invoke-Provisioning
