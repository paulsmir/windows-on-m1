# build.ps1 - build wasapi-glitch.exe for ARM64 (target) and x64 (self-test host).
# Run from any directory; outputs go to .\out\arm64 and .\out\x64 next to this script.
#   powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 [-SelfTest]
# -SelfTest runs only "out\x64\wasapi-glitch.exe --selftest" (no audio device is opened).
param([switch]$SelfTest)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
# Use the newest installation whose default MSVC toolset carries the ARM64 static
# C++ runtime (libcpmt.lib); some installs ship ARM64 compilers without it.
$latest = & $vswhere -latest -prerelease -products * -property installationPath
$all = @($latest) + @(& $vswhere -all -prerelease -products * -property installationPath)
$vs = $null
foreach ($i in $all) {
    $verFile = Join-Path $i 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt'
    if (-not (Test-Path $verFile)) { continue }
    $ver = (Get-Content $verFile -TotalCount 1).Trim()
    if (Test-Path (Join-Path $i "VC\Tools\MSVC\$ver\lib\arm64\libcpmt.lib")) { $vs = $i; break }
}
if (-not $vs) { throw 'no Visual Studio installation with the ARM64 static C++ runtime (libcpmt.lib)' }
Write-Host "== Visual Studio: $vs (MSVC $ver)"
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
$flags = '/nologo /O2 /EHsc /W4 /WX- /MT /std:c++17 /permissive- /DUNICODE /D_UNICODE'
$libs = 'ole32.lib avrt.lib'
$rc = 0
foreach ($t in @(@{ Arch = 'x64_arm64'; Dir = 'arm64' }, @{ Arch = 'x64'; Dir = 'x64' })) {
    $out = Join-Path $here ('out\' + $t.Dir)
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    $cmd = "call `"$vcvars`" $($t.Arch) >nul && cd /d `"$here`" && cl $flags /Fo`"$out\\`" /Fe`"$out\wasapi-glitch.exe`" wasapi_glitch.cpp $libs"
    Write-Host "== $($t.Arch): cl $flags ... wasapi_glitch.cpp $libs"
    cmd /c $cmd
    Write-Host "== $($t.Arch) exit $LASTEXITCODE"
    if ($LASTEXITCODE -ne 0) { $rc = 1 }
}
foreach ($d in 'arm64', 'x64') {
    $exe = Join-Path $here "out\$d\wasapi-glitch.exe"
    if (Test-Path $exe) { Write-Host ("{0} {1}" -f (Get-FileHash -Algorithm SHA256 $exe).Hash.ToLower(), "out\$d\wasapi-glitch.exe") }
}
if ($SelfTest -and $rc -eq 0) {
    & (Join-Path $here 'out\x64\wasapi-glitch.exe') --selftest
    if ($LASTEXITCODE -ne 0) { $rc = 1 }
}
exit $rc
