<#
  J313 first boot (SYSTEM, from SetupComplete.cmd). Installs the project drivers through the
  same online paths the bench uses:
    1. verify every payload file against payload-manifest.json (written by the macOS bundle step);
    2. AppleInput (ACPI\APPL0001): trust its test signer, pnputil /add-driver /install;
    3. AppleAns (ACPI\APPL0003): drivers\AppleAns\install-appleans.ps1 (own signer, boot-start
       service, records/devnode when missing, AnsStartOverrideGuard for bridge + native boots);
    4. AppleAgx (ACPI\APPL0002): trust the package signer and STAGE the package only.  The device
       exists only under a working-profile boot.bin; G3Armed and DisableDDisplay are set later and
       explicitly by arm-gpu-once.ps1, never here.
  Writes C:\ProgramData\J313\firstboot-receipt.json.  Stops at the first failure.
#>
$ErrorActionPreference = 'Stop'
$root = 'C:\ProgramData\J313'
$receipt = [ordered]@{ Utc = [DateTime]::UtcNow.ToString('o'); Steps = @() }
function Step([string]$name, [string]$detail) { $receipt.Steps += "$name $detail"; "STEP $name $detail" }
function Save { $receipt | ConvertTo-Json -Depth 4 | Set-Content "$root\firstboot-receipt.json" }

try {
    $manifest = Get-Content "$root\payload-manifest.json" -Raw | ConvertFrom-Json
    foreach ($p in $manifest.files.PSObject.Properties) {
        if (-not $p.Name.StartsWith('drivers/') -and -not $p.Name.StartsWith('firstboot/')) { continue }
        $file = Join-Path $root ($p.Name -replace '/', '\')
        if ((Get-FileHash $file -Algorithm SHA256).Hash.ToLower() -ne $p.Value) { throw "payload hash mismatch: $($p.Name)" }
    }
    Step 'payload' 'hashes verified'

    function Trust([string]$cer) {
        foreach ($store in 'Root', 'TrustedPublisher') {
            Import-Certificate -FilePath $cer -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
        }
    }

    # 2. AppleInput
    $ai = "$root\drivers\AppleInput"
    Trust "$ai\AppleInputTest.cer"
    & pnputil.exe /add-driver "$ai\AppleInput.inf" /install
    if ($LASTEXITCODE -notin 0, 259, 3010) { throw "AppleInput pnputil exit $LASTEXITCODE" }
    Step 'appleinput' "pnputil exit $LASTEXITCODE"

    # 3. AppleAns
    $ans = "$root\drivers\AppleAns"
    $sys = $manifest.files.'drivers/AppleAns/AppleAns.sys'
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$ans\install-appleans.ps1" -PackageDir $ans -SysSha256 $sys -CertFile "$ans\AppleAnsSigner.cer"
    if ($LASTEXITCODE) { throw "install-appleans.ps1 exit $LASTEXITCODE" }
    Step 'appleans' 'install-appleans.ps1 OK'

    # 4. AppleAgx (stage only)
    $agx = "$root\drivers\AppleAgx"
    Trust "$agx\pinned.cer"
    & pnputil.exe /add-driver "$agx\AppleAgxRenderAdmission.inf"
    if ($LASTEXITCODE -notin 0, 259) { throw "AppleAgx pnputil exit $LASTEXITCODE" }
    Step 'appleagx' "staged, pnputil exit $LASTEXITCODE"

    $receipt.Result = 'FIRSTBOOT_OK'
} catch {
    $receipt.Result = 'FIRSTBOOT_FAILED'
    $receipt.Error = "$_"
    "FIRSTBOOT_FAILED $_"
} finally {
    Save
}
