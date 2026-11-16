<#
  Enable the GPU and the keyboard backlight. Run elevated by the user, ONLY while booted with the
  working-profile image (m1n1 + Mu that expose ACPI\APPL0002 and ACPI\APPL0005; today that is the
  assisted bench pair m1n1 6a9c2435 + Mu MUCPC001 -- no standalone image exists yet).
    1. refuse unless both devices are present and the payload hashes still match;
    2. AppleKbdBacklight: pnputil /add-driver /install (signer 35F48BAE, trusted by the AppleAns
       install at first boot);
    3. AppleAgx 30.0.2481.0 (pkg/next 04fe217c2): verify the pinned signer, trust it, verify the
       catalog with signtool if present, pnputil /add-driver (staged; binds at the next boot);
    4. arm the G3 qualification KMD for the NEXT boot only: Device Parameters\G3Armed=1 and
       HKLM\SOFTWARE\Microsoft\Windows\Dwm DisableDDisplay=1, as the bench stage scripts do
       (stage2481.ps1). No Wom1* switch is set.
  Remove: pnputil /delete-driver <oemNN.inf> /uninstall for both packages.
#>
$ErrorActionPreference = 'Stop'
$root = 'C:\ProgramData\J313'
$gpu = 'ACPI\APPL0002\0'
$kbd = 'ACPI\APPL0005\0'
foreach ($id in $gpu, $kbd) {
    if (-not (Get-PnpDevice -InstanceId $id -ErrorAction SilentlyContinue)) {
        throw "$id is not present: boot the working-profile image first"
    }
}
$manifest = Get-Content "$root\payload-manifest.json" -Raw | ConvertFrom-Json
foreach ($p in $manifest.files.PSObject.Properties) {
    if (-not ($p.Name.StartsWith('drivers/AppleAgx/') -or $p.Name.StartsWith('drivers/AppleKbdBacklight/'))) { continue }
    $file = Join-Path $root ($p.Name -replace '/', '\')
    if ((Get-FileHash $file -Algorithm SHA256).Hash.ToLower() -ne $p.Value) { throw "payload hash mismatch: $($p.Name)" }
}

# 2. keyboard backlight
& pnputil.exe /add-driver "$root\drivers\AppleKbdBacklight\AppleKbdBacklight.inf" /install
if ($LASTEXITCODE -notin 0, 259, 3010) { throw "AppleKbdBacklight pnputil exit $LASTEXITCODE" }
"KBDBACKLIGHT_INSTALLED"

# 3. GPU package (staged)
$agx = "$root\drivers\AppleAgx"
$cert = [Security.Cryptography.X509Certificates.X509Certificate2]::new("$agx\pinned.cer")
if ($cert.Thumbprint -ne 'E9BE15BD2A184BFABA0C8035B3C620C58037A241') { throw "unexpected GPU signer $($cert.Thumbprint)" }
foreach ($store in 'Root', 'TrustedPublisher') {
    Import-Certificate -FilePath "$agx\pinned.cer" -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
}
$sig = Get-AuthenticodeSignature "$agx\appleagxrenderadmission.cat"
if ($sig.SignerCertificate.Thumbprint -ne $cert.Thumbprint) { throw "catalog signed by $($sig.SignerCertificate.Thumbprint)" }
& pnputil.exe /add-driver "$agx\AppleAgxRenderAdmission.inf"
if ($LASTEXITCODE -notin 0, 259) { throw "AppleAgx pnputil exit $LASTEXITCODE" }
$staged = @(Get-WindowsDriver -Online | Where-Object OriginalFileName -match 'AppleAgxRenderAdmission\.inf$')
if ($staged.Count -ne 1) { throw "expected exactly one staged AppleAgx package, found $($staged.Count)" }

# 4. arm the next boot
$key = "HKLM:\SYSTEM\CurrentControlSet\Enum\$gpu\Device Parameters"
New-Item -Path $key -Force | Out-Null
New-ItemProperty -Path $key -Name G3Armed -PropertyType DWord -Value 1 -Force | Out-Null
New-ItemProperty -Path 'HKLM:\SOFTWARE\Microsoft\Windows\Dwm' -Name DisableDDisplay -PropertyType DWord -Value 1 -Force | Out-Null
foreach ($hive in 'SYSTEM', 'SOFTWARE') {
    $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($hive, $false); try { $k.Flush() } finally { $k.Close() }
}
if ((Get-ItemProperty $key).G3Armed -ne 1) { throw 'arm readback failed' }
"GPU_STAGED_AND_ARMED_FOR_NEXT_BOOT $($staged[0].Driver)"
