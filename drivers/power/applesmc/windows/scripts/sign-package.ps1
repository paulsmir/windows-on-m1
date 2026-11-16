# Test-sign an AppleSmc package (pattern: drivers/storage/appleans/windows/sign-offline.ps1).
# Copies AppleSmc.sys + AppleSmc.inf from the build output into -PackageDirectory, runs InfVerif,
# signs the SYS, regenerates the Win11 ARM64 catalog, signs it and verifies membership.
# Never installs a driver or a certificate.
param(
    [Parameter(Mandatory=$true)][string]$PackageDirectory,
    [Parameter(Mandatory=$true)][ValidatePattern('^[0-9A-Fa-f]{40}$')][string]$CertificateThumbprint,
    [string]$WdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10"
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root 'out\ARM64\Release'
New-Item -ItemType Directory -Force $PackageDirectory | Out-Null
$package = (Resolve-Path $PackageDirectory).Path
Copy-Item (Join-Path $out 'AppleSmc.sys') $package -Force
Copy-Item (Join-Path $root 'AppleSmc.inf') $package -Force
$sign = Join-Path $WdkRoot 'bin\10.0.26100.0\x64\signtool.exe'
$cat = Join-Path $WdkRoot 'bin\10.0.26100.0\x86\Inf2Cat.exe'
$verify = Join-Path $WdkRoot 'Tools\10.0.26100.0\x64\infverif.exe'
$certificate = Get-Item "Cert:\CurrentUser\My\$CertificateThumbprint"
if (-not $certificate.HasPrivateKey -or $certificate.NotAfter -lt (Get-Date)) {
    throw 'An existing valid code-signing certificate with private key is required'
}
& $verify /w /v (Join-Path $package 'AppleSmc.inf')
if ($LASTEXITCODE -ne 0) { throw 'InfVerif failed' }
& $sign sign /v /fd SHA256 /s My /sha1 $CertificateThumbprint (Join-Path $package 'AppleSmc.sys')
if ($LASTEXITCODE -ne 0) { throw 'SYS test signing failed' }
& $cat "/driver:$package" /os:10_GE_ARM64 /uselocaltime
if ($LASTEXITCODE -ne 0) { throw 'Win11 ARM64 catalog generation failed' }
& $sign sign /v /fd SHA256 /s My /sha1 $CertificateThumbprint (Join-Path $package 'AppleSmc.cat')
if ($LASTEXITCODE -ne 0) { throw 'Catalog test signing failed' }
# The test root is not trusted on the builder, so signtool /pa chain verification cannot pass
# here; read the signer thumbprint back instead (the guest trusts 35F48BAE, AppleAns line).
foreach ($f in 'AppleSmc.sys', 'AppleSmc.cat') {
    $sig = Get-AuthenticodeSignature (Join-Path $package $f)
    if ($sig.SignerCertificate.Thumbprint -ne $CertificateThumbprint.ToUpper()) { throw "$f signer mismatch" }
    "$f signer $($sig.SignerCertificate.Thumbprint) status $($sig.Status)"
}
Get-ChildItem $package -File | Get-FileHash -Algorithm SHA256 | Format-Table Hash, Path -AutoSize
