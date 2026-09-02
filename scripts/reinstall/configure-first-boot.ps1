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
$script:SnapshotErrors = @()

$ExpectedPayload = [ordered]@{
    'AppleInput\AppleInput.sys' = '15fbb42e0b7a686282c7874495fb1ac0214096a81a20e879b1a2690c9c19c1ef'
    'AppleInput\AppleInput.inf' = '6d57e67faa703e0698027c587d7761bb0b3287fbc96575daeb6573159fec0a23'
    'AppleInput\appleinput.cat' = '325875ac2aacabfbb2ab008dcb31149bb7e9c7361143e7d16e31bac61cd8bd07'
    'AppleInput\AppleInputTest.cer' = 'fea6b5b61a715ec47317abcfb77988d56023a218e7a373b8347237449d1269ed'
    'air.pub' = '44cd215090d342a00b4d6e3338e50c263bc697f6c20437ec8139192549ae38d0'
}
$ExpectedSshFingerprint = 'SHA256:pzT35zYDdvVfzT6yC9rGt3WPATApWtH2yoemlH2Rbmg'
$AllowedPayloadFiles = @(
    'configure-first-boot.ps1'
    'payload.sha256'
    'air.pub'
    'AppleInput\AppleInput.sys'
    'AppleInput\AppleInput.inf'
    'AppleInput\appleinput.cat'
    'AppleInput\AppleInputTest.cer'
    'first-boot-result.json'
    'setupcomplete-exit.txt'
)
$AllowedManifestPaths = @(
    'configure-first-boot.ps1'
    'air.pub'
    'AppleInput\AppleInput.sys'
    'AppleInput\AppleInput.inf'
    'AppleInput\appleinput.cat'
    'AppleInput\AppleInputTest.cer'
)

function Add-ErrorRecord([string]$Stage, [string]$Message) {
    $script:Errors += [ordered]@{ Stage = $Stage; Message = $Message }
}

function Add-Blocker([string]$Stage, [string]$Message) {
    $script:Blockers += [ordered]@{ Stage = $Stage; Message = $Message }
}

function Assert-NoPrivateKeyPayload {
    $root = [IO.Path]::GetFullPath($PayloadRoot).TrimEnd('\')
    foreach ($file in @(Get-ChildItem -LiteralPath $PayloadRoot -File -Recurse)) {
        $fullName = [IO.Path]::GetFullPath($file.FullName)
        if (!$fullName.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw "Payload path escaped the fixed root: $fullName"
        }
        $relative = $fullName.Substring($root.Length + 1)
        if ($AllowedPayloadFiles -notcontains $relative) {
            throw "Unexpected payload path outside the strict allowlist: $relative"
        }
    }
    foreach ($directory in @(Get-ChildItem -LiteralPath $PayloadRoot -Directory -Recurse)) {
        $fullName = [IO.Path]::GetFullPath($directory.FullName)
        $relative = $fullName.Substring($root.Length + 1)
        if ($relative -ine 'AppleInput') {
            throw "Unexpected payload directory outside the strict allowlist: $relative"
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
        if ($AllowedManifestPaths -notcontains $relative) {
            throw "Unexpected payload manifest path outside the strict allowlist: $relative"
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

function Test-DeviceDescendsFrom([string]$ChildInstanceId, [string]$AncestorInstanceId) {
    $visited = @{}
    $current = $ChildInstanceId
    for ($depth = 0; $depth -lt 32; $depth++) {
        if ($current -ieq $AncestorInstanceId) { return $true }
        if ([string]::IsNullOrWhiteSpace($current) -or $visited.ContainsKey($current)) {
            return $false
        }
        $visited[$current] = $true
        $parent = Get-PnpDeviceProperty -InstanceId $current `
            -KeyName 'DEVPKEY_Device_Parent' -ErrorAction SilentlyContinue
        if (!$parent -or [string]::IsNullOrWhiteSpace("$($parent.Data)")) {
            return $false
        }
        $current = "$($parent.Data)"
    }
    return $false
}

function Get-VhfChildren {
    return @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object {
        $_.InstanceId -like 'HID\HID_DEVICE_SYSTEM_VHF*' -and
            (Test-DeviceDescendsFrom $_.InstanceId $AppleInputInstance)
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
    $script:AppleInputResult = [ordered]@{
        Complete = $false
        CandidateInf = $appleInputInf
        CertificateThumbprint = $null
        Install = $null
        PublishedInf = $null
        PublishedInfHash = $null
        Restart = $null
        Health = $null
    }
    $thumbprint = Install-PinnedCertificate $certificatePath
    $script:AppleInputResult.CertificateThumbprint = $thumbprint
    $install = Invoke-PnpUtil @("/add-driver", $appleInputInf, "/install") @(0, 259)
    $script:AppleInputResult.Install = $install

    $parent = @(Get-PnpDevice -PresentOnly -InstanceId $AppleInputInstance -ErrorAction SilentlyContinue)
    if ($parent.Count -ne 1) {
        throw "Expected one present $AppleInputInstance, found $($parent.Count)."
    }
    $publishedInf = (Get-PnpDeviceProperty -InstanceId $AppleInputInstance `
        -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction Stop).Data
    if ($publishedInf -notmatch '^oem\d+\.inf$') {
        throw "APPL0001 did not report a published INF identity: $publishedInf"
    }
    $script:AppleInputResult.PublishedInf = $publishedInf
    $publishedInfPath = Join-Path $env:windir (Join-Path 'INF' $publishedInf)
    $publishedInfHash = (Get-FileHash -LiteralPath $publishedInfPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $script:AppleInputResult.PublishedInfHash = $publishedInfHash
    if ($publishedInfHash -ne $ExpectedPayload['AppleInput\AppleInput.inf']) {
        throw "Bound AppleInput INF hash mismatch for $publishedInf"
    }

    $parameters = 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleInput\Parameters'
    New-Item -Path $parameters -Force | Out-Null
    New-ItemProperty -Path $parameters -Name TransportOnly -PropertyType DWord -Value 0 -Force | Out-Null
    New-ItemProperty -Path $parameters -Name PublishKeyboard -PropertyType DWord -Value 1 -Force | Out-Null
    New-ItemProperty -Path $parameters -Name PublishTrackpad -PropertyType DWord -Value 1 -Force | Out-Null
    $restart = Invoke-PnpUtil @("/restart-device", $AppleInputInstance)
    $script:AppleInputResult.Restart = $restart
    $health = Wait-AppleInputHealthy
    $script:AppleInputResult.Health = $health
    $script:AppleInputResult.Complete = $true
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

function Set-AuthorizedKeyAcl([string]$Path) {
    & icacls.exe $Path /reset | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "icacls /reset failed with exit code $LASTEXITCODE" }
    & icacls.exe $Path /inheritance:r | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "icacls /inheritance:r failed with exit code $LASTEXITCODE" }
    & icacls.exe $Path /grant:r '*S-1-5-18:F' '*S-1-5-32-544:F' | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "icacls /grant:r failed with exit code $LASTEXITCODE" }

    $allowedSids = @('S-1-5-18', 'S-1-5-32-544')
    $access = @((Get-Acl -LiteralPath $Path).Access)
    $actualSids = @()
    foreach ($rule in $access) {
        $sid = $rule.IdentityReference.Translate(
            [Security.Principal.SecurityIdentifier]).Value
        $actualSids += $sid
        if ($rule.IsInherited -or
                $rule.AccessControlType -ne [Security.AccessControl.AccessControlType]::Allow -or
                $allowedSids -notcontains $sid) {
            throw "Unexpected authorized-key ACL entry: $rule"
        }
    }
    if ($actualSids.Count -ne 2 -or
            @($allowedSids | Where-Object { $actualSids -notcontains $_ }).Count -ne 0) {
        throw "Unexpected authorized-key ACL identities: $($actualSids -join ', ')"
    }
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
    $existingSshd = Get-Service -Name sshd -ErrorAction SilentlyContinue
    if ($existingSshd) {
        Set-Service -Name sshd -StartupType Disabled
        Stop-Service -Name sshd -Force -ErrorAction SilentlyContinue
    }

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

    $sshDirectory = Join-Path $env:ProgramData 'ssh'
    New-Item -ItemType Directory -Path $sshDirectory -Force | Out-Null
    $openSshDirectory = Join-Path $env:windir 'System32\OpenSSH'
    $configPath = Join-Path $sshDirectory 'sshd_config'
    if (!(Test-Path -LiteralPath $configPath -PathType Leaf)) {
        $defaultConfig = Join-Path $openSshDirectory 'sshd_config_default'
        if (!(Test-Path -LiteralPath $defaultConfig -PathType Leaf)) {
            throw "OpenSSH default configuration is absent: $defaultConfig"
        }
        Copy-Item -LiteralPath $defaultConfig -Destination $configPath
    }
    $firewall = Get-NetFirewallRule -Name 'OpenSSH-Server-In-TCP' -ErrorAction SilentlyContinue
    if (!$firewall) { throw 'Built-in OpenSSH-Server-In-TCP firewall rule is absent.' }

    $publicKeyPath = Join-Path $PayloadRoot 'air.pub'
    $fingerprint = Get-SshPublicKeyFingerprint $publicKeyPath
    if ($fingerprint -cne $ExpectedSshFingerprint) {
        throw "SSH public-key fingerprint mismatch: expected $ExpectedSshFingerprint, got $fingerprint"
    }
    $keyLine = ([IO.File]::ReadAllLines($publicKeyPath) | Where-Object { $_.Trim() })[0].Trim()
    $authorizedKeys = Join-Path $sshDirectory 'administrators_authorized_keys'
    [IO.File]::WriteAllText($authorizedKeys, $keyLine + "`n", (New-Object System.Text.UTF8Encoding($false)))
    Set-AuthorizedKeyAcl $authorizedKeys

    Set-SshdPasswordAuthentication $configPath
    $sshKeygen = Join-Path $openSshDirectory 'ssh-keygen.exe'
    & $sshKeygen -A
    if ($LASTEXITCODE -ne 0) { throw "ssh-keygen -A failed with exit code $LASTEXITCODE" }
    $sshdExe = Join-Path $openSshDirectory 'sshd.exe'
    & $sshdExe -t -f $configPath
    if ($LASTEXITCODE -ne 0) { throw "sshd configuration validation failed with exit code $LASTEXITCODE" }

    Set-Service -Name sshd -StartupType Automatic
    Start-Service -Name sshd
    Restart-Service -Name sshd
    Set-NetFirewallRule -Name 'OpenSSH-Server-In-TCP' -Enabled True -Profile Private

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

function Invoke-SnapshotProbe([string]$Name, [scriptblock]$Operation, $DefaultValue = $null) {
    try {
        return & $Operation
    } catch {
        $script:SnapshotErrors += [ordered]@{ Name = $Name; Error = $_.Exception.Message }
        return $DefaultValue
    }
}

function Get-RecentSystemEvidence {
    $since = (Get-Date).AddHours(-24)
    $event129 = @(Invoke-SnapshotProbe 'Event129' {
        @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 129; StartTime = $since } `
            -ErrorAction Stop | Where-Object ProviderName -eq 'stornvme')
    } @())
    $bugchecks = @(Invoke-SnapshotProbe 'BugCheck' {
        @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 1001; StartTime = $since } `
            -ErrorAction Stop | Where-Object ProviderName -eq 'Microsoft-Windows-WER-SystemErrorReporting')
    } @())
    $kernel41 = @(Invoke-SnapshotProbe 'KernelPower41' {
        @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 41; StartTime = $since } `
            -ErrorAction Stop | Where-Object ProviderName -eq 'Microsoft-Windows-Kernel-Power')
    } @())
    return [ordered]@{
        SinceUtc = $since.ToUniversalTime().ToString('o')
        Event129Count = $event129.Count
        BugCheckCount = $bugchecks.Count
        KernelEvent41Count = $kernel41.Count
    }
}

function Get-BaselineSnapshot {
    $parameters = Invoke-SnapshotProbe 'AppleInputParameters' {
        Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleInput\Parameters' `
            -ErrorAction Stop
    } $null
    $children = @(Invoke-SnapshotProbe 'VhfChildren' { @(Get-VhfChildren) } @())
    return [ordered]@{
        NumberOfLogicalProcessors = Invoke-SnapshotProbe 'LogicalProcessors' {
            (Get-CimInstance Win32_ComputerSystem -ErrorAction Stop).NumberOfLogicalProcessors
        } $null
        Services = Invoke-SnapshotProbe 'Services' {
            [ordered]@{
                AppleInput = Get-ServiceState 'AppleInput'
                sshd = Get-ServiceState 'sshd'
                stornvme = Get-ServiceState 'stornvme'
            }
        } @{}
        APPL0001 = Invoke-SnapshotProbe 'APPL0001' {
            Get-DeviceRecord $AppleInputInstance
        } $null
        APPL0002 = Invoke-SnapshotProbe 'APPL0002' {
            Get-DeviceRecord $GpuInstance
        } $null
        AppleInputParameters = if ($parameters) {
            [ordered]@{
                TransportOnly = $parameters.TransportOnly
                PublishKeyboard = $parameters.PublishKeyboard
                PublishTrackpad = $parameters.PublishTrackpad
            }
        } else { $null }
        VhfChildren = $children
        Events = Invoke-SnapshotProbe 'SystemEvents' { Get-RecentSystemEvidence } @{}
    }
}

function Write-Receipt([bool]$Complete) {
    $baseline = Get-BaselineSnapshot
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
        Baseline = $baseline
        SnapshotErrors = $script:SnapshotErrors
    }
    $json = $receipt | ConvertTo-Json -Depth 8
    [IO.File]::WriteAllText(
        (Join-Path $PayloadRoot 'first-boot-result.json'),
        $json + "`n",
        (New-Object System.Text.UTF8Encoding($false)))
}

function Write-MinimalReceipt([bool]$Complete, [string]$ReceiptFailure) {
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
        Baseline = $null
        SnapshotErrors = $script:SnapshotErrors
        ReceiptFailure = $ReceiptFailure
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
            $receiptFailure = $_.Exception.Message
            Add-ErrorRecord 'Receipt' $receiptFailure
            try { Write-MinimalReceipt $false $receiptFailure } catch {}
            $exitCode = 1
        }
    }
    exit $exitCode
}

Invoke-Provisioning
