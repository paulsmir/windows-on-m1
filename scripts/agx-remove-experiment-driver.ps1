[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$ExpectedPublishedName,
    [Parameter(Mandatory=$true)][string]$ExpectedInfSha256,
    [Parameter(Mandatory=$true)][string]$ExpectedSysSha256,
    [Parameter(Mandatory=$true)][string]$ExpectedUmdSha256,
    [Parameter(Mandatory=$true)][string]$ExpectedSignerThumbprint,
    [Parameter(Mandatory=$true)][string]$ReceiptPath,
    [Parameter(Mandatory=$true)][string]$DurabilityManifestPath,
    [int]$ExpectedProblemCode = 43
)

$ErrorActionPreference = 'Stop'
$id = 'ACPI\APPL0002\0'
$key = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002\0\Device Parameters'
$umd = 'C:\Windows\System32\AppleAgxRenderAdmissionUmd.dll'

function Resolve-ExactDriverStoreSysPath([string]$StoreInfPath, [string]$ImagePath, [string]$WindowsDir) {
    # The INF uses ServiceBinary=%13%\AppleAgxRenderAdmission.sys. Resolve
    # the actual bound package rather than assuming a System32\drivers copy.
    if (!$StoreInfPath -or !$ImagePath -or !$WindowsDir) { throw 'driver path identity missing' }
    $root = [IO.Path]::GetFullPath((Join-Path $WindowsDir 'System32\DriverStore\FileRepository')).TrimEnd('\') + '\'
    $inf = [IO.Path]::GetFullPath($StoreInfPath)
    if (!$inf.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw 'INF outside DriverStore root' }
    $relative = $inf.Substring($root.Length)
    if ($relative -notmatch '^[^\\]+\\appleagxrenderadmission\.inf$') { throw 'unexpected DriverStore INF path' }
    $sysPath = Join-Path (Split-Path $inf -Parent) 'AppleAgxRenderAdmission.sys'
    $expectedImage = '\SystemRoot' + $sysPath.Substring($WindowsDir.TrimEnd('\').Length)
    if ($ImagePath -ine $expectedImage) { throw 'service ImagePath differs from exact staged SYS' }
    return $sysPath
}

function Get-InfCopiedFile([string]$Text) {
    # The files that the INF's CopyFiles sections install, with the DirID of
    # their section. The same text stands in verify-package-version.ps1 and
    # agx-remove-experiment-driver.ps1 (the guest gets that one alone).
    $section = ''; $dirs = @{}; $files = @{}; $wanted = @()
    foreach ($raw in ($Text -split '\r?\n')) {
        $line = ($raw -replace ';.*$', '').Trim()
        if (!$line) { continue }
        if ($line -match '^\[(.+)\]$') { $section = $Matches[1].Trim(); continue }
        if ($section -eq 'DestinationDirs') {
            $name, $value = $line -split '=', 2
            $dirs[$name.Trim()] = ($value -replace '\s', '')
        } elseif ($line -match '^CopyFiles\s*=\s*(.+)$') {
            $wanted += @($Matches[1] -split ',' | ForEach-Object { $_.Trim() })
        } else {
            if (!$files.ContainsKey($section)) { $files[$section] = @() }
            $files[$section] += ($line -split ',')[0].Trim()
        }
    }
    if (!$wanted.Count) { throw 'INF without CopyFiles' }
    foreach ($name in $wanted) {
        if (!$dirs.ContainsKey($name) -or !$files.ContainsKey($name)) { throw "INF CopyFiles section incomplete: $name" }
        if (@('11', '13', '10,SysWOW64') -notcontains $dirs[$name]) { throw "INF destination not known: $name=$($dirs[$name])" }
        foreach ($file in $files[$name]) {
            if ($file -notmatch '^[A-Za-z0-9_.-]+$') { throw "INF file name not known: $file" }
            [pscustomobject]@{ Name = $file; Directory = $dirs[$name] }
        }
    }
}

# A program that runs keeps the DLLs that it has loaded: Windows refuses to delete
# them, but a loaded file can get another name. It then no longer answers for the
# package, the next package can copy its own file, and Windows deletes the old one
# at the next restart. What is left is in $LeftFiles for the next run.
$LeftFiles = Join-Path $env:ProgramData 'AppleAgx\files-left.json'
function Request-DeleteAtRestart([string]$Path, [uint32]$Flags = 4) {
    # MoveFileEx with MOVEFILE_DELAY_UNTIL_REBOOT and no new name
    if (!('AppleAgx.Restart' -as [type])) {
        Add-Type -Namespace AppleAgx -Name Restart -MemberDefinition '[DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] public static extern bool MoveFileEx(string existing, IntPtr none, uint flags);'
    }
    return [AppleAgx.Restart]::MoveFileEx($Path, [IntPtr]::Zero, $Flags)
}
function Remove-InstalledFile([string]$Path) {
    # Nothing when the file is gone, else the record of the file that is left.
    if (!(Test-Path -LiteralPath $Path)) { return }
    try { Remove-Item -LiteralPath $Path -Force -ErrorAction Stop; return } catch { $reason = "$($_.Exception.Message)" }
    $left = [ordered]@{ Utc = [DateTime]::UtcNow.ToString('o'); Original = $Path; Path = $Path; Sha256 = $null;
        DeleteAtRestart = $false; Reason = $reason }
    try { $left.Sha256 = (Get-FileHash -LiteralPath $Path -Algorithm SHA256 -ErrorAction Stop).Hash } catch { $left.Reason += " / hash: $($_.Exception.Message)" }
    try {
        $aside = "$Path.left-" + [guid]::NewGuid().ToString('N')
        [IO.File]::Move($Path, $aside)
        $left.Path = $aside
        # Only the new name: the old one may belong to the next package by then.
        $left.DeleteAtRestart = Request-DeleteAtRestart $aside
    } catch { $left.Reason += " / rename: $($_.Exception.Message)" }
    [pscustomobject]$left
}
function Read-LeftFile {
    if (!(Test-Path -LiteralPath $LeftFiles)) { return }
    try { $entries = Get-Content -LiteralPath $LeftFiles -Raw | ConvertFrom-Json }
    catch { Write-Warning "$LeftFiles is not readable: $($_.Exception.Message)"; return }
    foreach ($entry in $entries) { $entry }
}
function Write-LeftFile([object[]]$Entries) {
    if (!$Entries.Count) { Remove-Item -LiteralPath $LeftFiles -Force -ErrorAction SilentlyContinue; return }
    New-Item -ItemType Directory -Force (Split-Path $LeftFiles -Parent) | Out-Null
    ConvertTo-Json -InputObject $Entries -Depth 3 | Set-Content -LiteralPath $LeftFiles -Encoding UTF8
}
function Clear-LeftFile {
    # The files of an earlier run. Another file under the same name (a newer
    # package) is not ours to delete: its entry is dropped.
    $kept = @()
    foreach ($entry in @(Read-LeftFile)) {
        # The list lies where other users can write: only names of this package.
        if ((Split-Path $entry.Path -Leaf) -notmatch '^AppleAgx\w+\.(dll|sys)(\.left-[0-9a-f]{32})?$') { continue }
        if (!(Test-Path -LiteralPath $entry.Path)) { continue }
        try {
            if ($entry.Path -eq $entry.Original -and
                (!$entry.Sha256 -or (Get-FileHash -LiteralPath $entry.Path -Algorithm SHA256 -ErrorAction Stop).Hash -ne $entry.Sha256)) { continue }
            Remove-Item -LiteralPath $entry.Path -Force -ErrorAction Stop
        } catch { $kept += $entry }
    }
    Write-LeftFile $kept
    $kept
}

function Assert-Hex([string]$Value, [int]$Digits) {
    if ($Value -cnotmatch "^[0-9A-Fa-f]{$Digits}$") { throw "invalid exact hash or thumbprint: $Value" }
}
function Assert-Hash([string]$Path, [string]$Expected) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw "missing exact artifact: $Path" }
    $actual = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
    if ($actual -ne $Expected) { throw "identity mismatch: $Path" }
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -or
    $env:COMPUTERNAME -ne 'J313-WIN') { throw 'wrong host or privilege' }
$earlier = @(Clear-LeftFile)
if ($ExpectedPublishedName -notmatch '^oem[0-9]+\.inf$') { throw 'invalid exact published name' }
foreach ($hash in @($ExpectedInfSha256, $ExpectedSysSha256, $ExpectedUmdSha256)) { Assert-Hex $hash 64 }
Assert-Hex $ExpectedSignerThumbprint 40
$device = Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue
if (!$device -or [int]$device.Problem -ne $ExpectedProblemCode) { throw 'unexpected device state' }
if ((Get-ItemProperty $key -Name G3Armed -ErrorAction SilentlyContinue).G3Armed -or
    (Get-ItemProperty $key -Name B1Armed -ErrorAction SilentlyContinue).B1Armed) { throw 'one-shot arm remains' }
$staged = @(Get-WindowsDriver -Online -All | Where-Object OriginalFileName -match 'AppleAgxRenderAdmission\.inf$')
if ($staged.Count -ne 1 -or $staged[0].Driver -ne $ExpectedPublishedName) { throw 'staged identity uncertain' }
$bound = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverInfPath -ErrorAction SilentlyContinue).Data
if ($bound -ne $ExpectedPublishedName) { throw 'bound identity uncertain' }
Assert-Hash (Join-Path $env:windir "INF\$ExpectedPublishedName") $ExpectedInfSha256
Assert-Hash $staged[0].OriginalFileName $ExpectedInfSha256
$sys = Resolve-ExactDriverStoreSysPath $staged[0].OriginalFileName (Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Services\AppleAgxAdmission" -Name ImagePath).ImagePath $env:windir
Assert-Hash $sys $ExpectedSysSha256
Assert-Hash $umd $ExpectedUmdSha256
# pnputil /delete-driver leaves the copies outside the driver store (EXP2777):
# the bound INF, hash-checked above, says which ones there are.
$copies = @(Get-InfCopiedFile (Get-Content -LiteralPath $staged[0].OriginalFileName -Raw) |
    Where-Object Directory -ne '13' | ForEach-Object {
        $directory = if ($_.Directory -eq '11') { 'System32' } else { 'SysWOW64' }
        Join-Path (Join-Path $env:windir $directory) $_.Name })
if ($copies -notcontains $umd) { throw 'the INF does not copy the UMD' }
$service = Get-CimInstance Win32_SystemDriver -Filter "Name='AppleAgxAdmission'" -ErrorAction SilentlyContinue

# EXP821: deleting the package while APPL0002 still existed left a phantom
# devnode that rebound oem5 on the next two ordinary boots.
$remove = @(& pnputil.exe /remove-device $id 2>&1 | ForEach-Object { "$_" })
if ($LASTEXITCODE -ne 0) { throw "remove-device failed: $remove" }
$remaining = Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue
if ($remaining -and [int]$remaining.Problem -eq 45) {
    # PnP can retain the just-removed instance as a non-present phantom.
    # EXP821 demonstrated that deleting the package while it exists allows
    # that phantom to rebind on a later ordinary boot.
    $phantomRemove = @(& pnputil.exe /remove-device $id 2>&1 | ForEach-Object { "$_" })
    if ($LASTEXITCODE -ne 0) { throw "phantom remove-device failed: $phantomRemove" }
    $remove += $phantomRemove
    $remaining = Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue
}
if ($remaining) { throw 'phantom devnode remains' }
for ($attempt = 0; $attempt -lt 10; ++$attempt) {
    $service = Get-CimInstance Win32_SystemDriver -Filter "Name='AppleAgxAdmission'" -ErrorAction SilentlyContinue
    if (!$service -or $service.State -ne 'Running') { break }
    Start-Sleep -Milliseconds 500
}
if ($service -and $service.State -eq 'Running') { throw 'service still running' }
$delete = @(& pnputil.exe /delete-driver $ExpectedPublishedName /uninstall 2>&1 | ForEach-Object { "$_" })
if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010) { throw "delete-driver failed: $delete" }
if (@(Get-WindowsDriver -Online -All | Where-Object OriginalFileName -match 'AppleAgxRenderAdmission\.inf$').Count -ne 0) {
    throw 'staged package remains'
}
# The package is gone: from here on nothing may stop the rest of the removal.
$left = @(foreach ($file in @($sys) + $copies) { Remove-InstalledFile $file })
try { Write-LeftFile ($earlier + $left) } catch { Write-Warning "$LeftFiles not written: $($_.Exception.Message)" }
if ($service) { & sc.exe delete AppleAgxAdmission | Out-Null }
foreach ($store in @('Root', 'TrustedPublisher')) {
    $cert = "Cert:\LocalMachine\$store\$ExpectedSignerThumbprint"
    if (Test-Path $cert) { Remove-Item $cert -Force }
}
[Environment]::SetEnvironmentVariable('APPLE_AGX_UMD_TRACE_FILE', $null, 'Machine')
$result = [ordered]@{ Utc = [DateTime]::UtcNow.ToString('o'); DeviceId = $id;
    PublishedName = $ExpectedPublishedName; Remove = $remove; Delete = $delete;
    Staged = 0; Arm = $null; Sys = (Test-Path $sys); Umd = (Test-Path $umd);
    Copies = @($copies | Where-Object { Test-Path -LiteralPath $_ });
    FilesLeft = @($earlier + $left);
    CleanupComplete = $false; Durability = 'PendingOrderedGuestRestart';
    NextRequiredAction = 'Ordered Windows restart scheduled; run durable preflight after reboot before any SoC reset' }
$result | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $ReceiptPath -Encoding UTF8
if ($result.Sys -or $result.Umd -or $result.Copies.Count) { throw 'exact driver files remain: restart Windows, run this script again (it removes them, then stops at the device check), then commit the durable transition' }
Get-Content -LiteralPath $ReceiptPath
& (Join-Path $PSScriptRoot 'durable-transition.ps1') -Mode Commit -ManifestPath $DurabilityManifestPath
