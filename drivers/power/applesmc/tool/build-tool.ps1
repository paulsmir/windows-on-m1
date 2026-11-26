# Offline ARM64 build of the smcsensor user-mode tool (PWR10). No signing, no install.
param([string]$VisualStudioRoot, [string]$OutDir)
$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $VisualStudioRoot = & $vswhere -all -prerelease -products '*' -property installationPath | Where-Object {
        Test-Path (Join-Path $_ 'VC\Auxiliary\Build\vcvarsall.bat')
    } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) { throw 'Visual Studio with VC tools is required' }
$vcvars = Join-Path $VisualStudioRoot 'VC\Auxiliary\Build\vcvarsall.bat'
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $PSScriptRoot 'out' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$src = Join-Path $PSScriptRoot 'smcsensor.c'
$exe = Join-Path $OutDir 'smcsensor.exe'
$cmd = "`"$vcvars`" x64_arm64 >nul && cl /nologo /W4 /WX /O2 /MT /std:c11 `"$src`" /Fo`"$OutDir\\`" /Fe`"$exe`" /link setupapi.lib"
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "smcsensor build failed: $LASTEXITCODE" }
# PWR11 add-path gate tool (software devnode with an exact hardware-ID order).
$gsrc = Join-Path $PSScriptRoot 'swdevgate.c'
$gexe = Join-Path $OutDir 'swdevgate.exe'
$gcmd = "`"$vcvars`" x64_arm64 >nul && cl /nologo /W4 /WX /O2 /MT /std:c11 `"$gsrc`" /Fo`"$OutDir\\`" /Fe`"$gexe`" /link cfgmgr32.lib advapi32.lib"
cmd /c $gcmd
if ($LASTEXITCODE -ne 0) { throw "swdevgate build failed: $LASTEXITCODE" }
Get-FileHash -Algorithm SHA256 $exe, $gexe | Format-Table Hash, Path -AutoSize
