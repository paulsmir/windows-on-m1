<#
  J313 first boot (SYSTEM, from SetupComplete.cmd). Installs the drivers that work under the
  install-vehicle image, through the same online paths the bench uses, and leaves the rest
  copied but not staged:
    1. verify every payload file against payload-manifest.json (written by the bundle tool);
    2. AppleInput (ACPI\APPL0001): trust its test signer, pnputil /add-driver /install, then
       write the bench publication values TransportOnly=0 PublishKeyboard=1 PublishTrackpad=1
       (the INF writes 1/0/0, which hides the built-in keyboard and trackpad) and read them back;
    3. AppleAns 0.4.8.9 (ACPI\APPL0003): drivers\AppleAns\install-appleans.ps1 (own signer,
       boot-start service, BusType 0x11, records/devnode when missing, AnsStartOverrideGuard for
       bridge + native boots), then Services\AppleAns\Parameters\Device BounceEnable=1 as on the
       bench (BENCH-M1N1.json storage_driver), read back;
    4. AppleAgx and AppleKbdBacklight stay as copied files: their devices (APPL0002, APPL0005)
       exist only under the working-profile image, and a staged GPU package on another profile
       bugchecked the bench (0x133, 2026-11-15). working-profile.ps1 installs them later.
  Writes C:\ProgramData\J313\firstboot-receipt.json. Stops at the first failure.
#>
$ErrorActionPreference = 'Stop'
$root = 'C:\ProgramData\J313'
$receipt = [ordered]@{ Utc = [DateTime]::UtcNow.ToString('o'); Steps = @() }
function Step([string]$name, [string]$detail) { $receipt.Steps += "$name $detail"; "STEP $name $detail" }
function Save { $receipt | ConvertTo-Json -Depth 4 | Set-Content "$root\firstboot-receipt.json" }
function Trust([string]$cer) {
    foreach ($store in 'Root', 'TrustedPublisher') {
        Import-Certificate -FilePath $cer -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
    }
}
function Set-Dwords([string]$key, $values) {
    if (-not (Test-Path $key)) { New-Item -Path $key -Force | Out-Null }
    foreach ($name in $values.Keys) {
        New-ItemProperty -Path $key -Name $name -PropertyType DWord -Value $values[$name] -Force | Out-Null
    }
    $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('SYSTEM', $false); try { $k.Flush() } finally { $k.Close() }
    $now = Get-ItemProperty $key
    foreach ($name in $values.Keys) {
        if ($now.$name -ne $values[$name]) { throw "readback $key\$name = $($now.$name), wanted $($values[$name])" }
    }
}

try {
    $manifest = Get-Content "$root\payload-manifest.json" -Raw | ConvertFrom-Json
    foreach ($p in $manifest.files.PSObject.Properties) {
        if (-not $p.Name.StartsWith('drivers/') -and -not $p.Name.StartsWith('firstboot/')) { continue }
        $file = Join-Path $root ($p.Name -replace '/', '\')
        if ((Get-FileHash $file -Algorithm SHA256).Hash.ToLower() -ne $p.Value) { throw "payload hash mismatch: $($p.Name)" }
    }
    Step 'payload' 'hashes verified'

    # 2. AppleInput + publication values
    $ai = "$root\drivers\AppleInput"
    Trust "$ai\AppleInputTest.cer"
    & pnputil.exe /add-driver "$ai\AppleInput.inf" /install
    if ($LASTEXITCODE -notin 0, 259, 3010) { throw "AppleInput pnputil exit $LASTEXITCODE" }
    Set-Dwords 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleInput\Parameters' ([ordered]@{
        TransportOnly = 0; PublishKeyboard = 1; PublishTrackpad = 1 })
    Step 'appleinput' "pnputil exit $LASTEXITCODE; publication 0/1/1 read back"

    # 3. AppleAns 0.4.8.9 + BounceEnable=1
    $ans = "$root\drivers\AppleAns"
    $sys = $manifest.files.'drivers/AppleAns/AppleAns.sys'
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$ans\install-appleans.ps1" -PackageDir $ans -SysSha256 $sys -CertFile "$ans\AppleAnsSigner.cer"
    if ($LASTEXITCODE) { throw "install-appleans.ps1 exit $LASTEXITCODE" }
    Set-Dwords 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleAns\Parameters\Device' ([ordered]@{ BounceEnable = 1 })
    Step 'appleans' 'install-appleans.ps1 OK; BounceEnable=1 read back'

    # 4. GPU and keyboard backlight: copied only (installed by working-profile.ps1)
    $staged = @(Get-WindowsDriver -Online | Where-Object OriginalFileName -match 'AppleAgxRenderAdmission\.inf$')
    if ($staged.Count) { throw 'an AppleAgx package is staged; refusing to leave it under the install-vehicle profile' }
    Step 'appleagx' 'copied, not staged'
    Step 'applekbdbacklight' 'copied, not installed'

    $receipt.Result = 'FIRSTBOOT_OK'
} catch {
    $receipt.Result = 'FIRSTBOOT_FAILED'
    $receipt.Error = "$_"
    "FIRSTBOOT_FAILED $_"
} finally {
    Save
}
