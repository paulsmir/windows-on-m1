# build.ps1 - builds the H0 fake sensor package for one architecture on the builder.
#
#   build.ps1 -Arch arm64|x64 -Out <new folder>
#
# Signing uses a certificate made here and thrown away here: its private key is deleted at the end, so
# nothing else can ever be signed with it. It is NOT one of the project's test certificates, because
# the test MacBook trusts those and must never accept this package.
param(
    [Parameter(Mandatory)][ValidateSet('arm64', 'x64')][string]$Arch,
    [Parameter(Mandatory)][string]$Out,
    [string]$Msvc = 'C:\VS2022Community\VC\Tools\MSVC\14.44.35207',
    [string]$Kit = 'C:\Program Files (x86)\Windows Kits\10',
    [string]$KitVersion = '10.0.26100.0'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (Test-Path $Out) { throw "output folder exists: $Out" }
$obj = Join-Path $Out 'obj'
$pkg = Join-Path $Out 'package'
New-Item -ItemType Directory -Path $obj, $pkg | Out-Null
$Out = (Get-Item $obj).Parent.FullName # one spelling of the path everywhere
$obj = Join-Path $Out 'obj'
$pkg = Join-Path $Out 'package'

function Run([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $Exe) failed with $LASTEXITCODE" }
}

$bin = "$Msvc\bin\Hostx64\$Arch"
$env:PATH = "$Msvc\bin\Hostx64\x64;$env:PATH"
$inc = "$Kit\Include\$KitVersion"
$env:INCLUDE = "$Msvc\include;$inc\ucrt;$inc\shared;$inc\um;$Kit\Include\wdf\umdf\2.33"
$lib = "$Kit\Lib\$KitVersion"
$env:LIB = "$Msvc\lib\$Arch;$lib\ucrt\$Arch;$lib\um\$Arch;$Kit\Lib\wdf\umdf\$Arch\2.33"
$machine = @{ arm64 = 'ARM64'; x64 = 'X64' }[$Arch]
$cpu = @{ arm64 = '_ARM64_'; x64 = '_AMD64_' }[$Arch]

$cl = @('/nologo', '/c', '/W4', '/WX', '/O2', '/MT', '/GS', '/guard:cf', '/Zi', '/utf-8', '/external:anglebrackets', '/external:W0',
    '/DUNICODE', '/D_UNICODE', '/DWIN32_LEAN_AND_MEAN', "/D$cpu", '/D_WIN32_WINNT=0x0A00', '/DWINVER=0x0A00',
    '/DNTDDI_VERSION=0x0A00000C', '/DUMDF_VERSION_MAJOR=2', '/DUMDF_VERSION_MINOR=33',
    '/wd4201', '/wd4324', "/I$root\core", "/Fo$obj/", "/Fd$obj\h0.pdb")
Run "$bin\cl.exe" ($cl + @("$root\core\h0core.c", "$root\sensor\sensor.c", "$root\engine\engine.c", "$root\tool\h0ctl.c"))

$link = @('/nologo', "/MACHINE:$machine", '/guard:cf', '/DYNAMICBASE', '/NXCOMPAT', '/DEBUG', '/OPT:REF', '/OPT:ICF', '/WX')
Run "$bin\link.exe" ($link + @('/DLL', "/OUT:$pkg\H0FakeSensor.dll", "/PDB:$obj\H0FakeSensor.pdb", "/IMPLIB:$obj\s.lib",
        "$obj\sensor.obj", "$obj\h0core.obj", 'WdfDriverStubUm.lib', 'kernel32.lib', 'advapi32.lib', 'ntdll.lib'))
Run "$bin\link.exe" ($link + @('/DLL', "/OUT:$pkg\H0FakeEngine.dll", "/PDB:$obj\H0FakeEngine.pdb", "/IMPLIB:$obj\e.lib",
        "/DEF:$root\engine\engine.def", "$obj\engine.obj", "$obj\h0core.obj", 'kernel32.lib', 'advapi32.lib', 'bcrypt.lib'))
Run "$bin\link.exe" ($link + @("/OUT:$Out\h0ctl.exe", "/PDB:$obj\h0ctl.pdb", '/SUBSYSTEM:CONSOLE',
        "$obj\h0ctl.obj", "$obj\h0core.obj", 'kernel32.lib', 'advapi32.lib', 'setupapi.lib', 'newdev.lib', 'winbio.lib'))

# The engine against a storage adapter in memory. Only x64 code runs on the builder.
New-Item -ItemType Directory "$obj\test" | Out-Null
$test = $cl | Where-Object { $_ -notlike '/F[od]*' }
Run "$bin\cl.exe" ($test + @('/DH0_NO_LOG', "/Fo$obj\test/", "/Fd$obj\test\t.pdb", "$root\core\h0core.c",
        "$root\engine\engine.c", "$root\engine\engine_test.c"))
Run "$bin\link.exe" ($link + @("/OUT:$obj\test\engine_test.exe", "/PDB:$obj\test\e.pdb", '/SUBSYSTEM:CONSOLE',
        "$obj\test\engine_test.obj", "$obj\test\engine.obj", "$obj\test\h0core.obj", 'kernel32.lib', 'advapi32.lib', 'bcrypt.lib'))
if ($Arch -eq 'x64') { Run "$obj\test\engine_test.exe" @() } else { 'engine test: built, not run (not x64)' }

# What a loader needs to find
$exports = & "$bin\dumpbin.exe" /nologo /exports "$pkg\H0FakeSensor.dll" | Out-String
if ($exports -notmatch 'FxDriverEntryUm') { throw 'the sensor does not export FxDriverEntryUm' }
$exports = & "$bin\dumpbin.exe" /nologo /exports "$pkg\H0FakeEngine.dll" | Out-String
if ($exports -notmatch 'WbioQueryEngineInterface') { throw 'the engine does not export WbioQueryEngineInterface' }
foreach ($f in 'H0FakeSensor.dll', 'H0FakeEngine.dll') {
    $headers = & "$bin\dumpbin.exe" /nologo /headers "$pkg\$f" | Out-String
    if ($headers -notmatch "machine \($machine\)") { throw "$f is not $machine" }
}

Copy-Item "$root\package\H0FakeSensor.inf" $pkg
Copy-Item "$root\scripts\guest\*.ps1" $Out
Run "$Kit\Tools\$KitVersion\x64\infverif.exe" @('/v', "$pkg\H0FakeSensor.inf")

$signtool = "$Kit\bin\$KitVersion\x64\signtool.exe"
$cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=H0 fake sensor, throwaway test' `
    -CertStoreLocation Cert:\CurrentUser\My -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddMonths(6)
try {
    Export-Certificate -Cert $cert -FilePath "$Out\H0Test.cer" | Out-Null
    # Embedded signatures with page hashes on both files, then the catalogue over the signed files
    Run $signtool @('sign', '/fd', 'SHA256', '/ph', '/sha1', $cert.Thumbprint, "$pkg\H0FakeSensor.dll", "$pkg\H0FakeEngine.dll")
    $os = @{ arm64 = '10_CO_ARM64'; x64 = '10_CO_X64' }[$Arch]
    Run "$Kit\bin\$KitVersion\x86\Inf2Cat.exe" @("/driver:$pkg", "/os:$os", '/uselocaltime')
    Run $signtool @('sign', '/fd', 'SHA256', '/sha1', $cert.Thumbprint, "$pkg\H0FakeSensor.cat")
} finally {
    Remove-Item "Cert:\CurrentUser\My\$($cert.Thumbprint)" -DeleteKey
    Remove-Item "Cert:\CurrentUser\CA\$($cert.Thumbprint)" -ErrorAction SilentlyContinue
}
if (Test-Path "Cert:\CurrentUser\My\$($cert.Thumbprint)") { throw 'the signing key is still there' }
foreach ($f in Get-ChildItem $pkg -Include *.dll, *.cat -Recurse) {
    $signer = (Get-AuthenticodeSignature $f.FullName).SignerCertificate
    if ($signer.Thumbprint -ne $cert.Thumbprint) { throw "$($f.Name) is not signed by the throwaway certificate" }
}
Get-ChildItem $Out -Recurse -File | Where-Object FullName -NotMatch '\\obj\\' | Sort-Object FullName |
    ForEach-Object { "{0}  {1}" -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.FullName.Substring($Out.Length + 1) } |
    Tee-Object "$Out\SHA256SUMS.txt"
"BUILD_OK $Arch"
