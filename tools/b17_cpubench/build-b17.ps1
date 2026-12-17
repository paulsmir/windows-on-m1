# Offline build of b17bench (PWR11 B17/B18). ARM64 for the bench, x64 for the builder self-test. No signing, no install.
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
foreach ($a in @(@('x64_arm64', 'arm64'), @('x64', 'x64'))) {
    $o = Join-Path $OutDir $a[1]
    New-Item -ItemType Directory -Force -Path $o | Out-Null
    $src = (Join-Path $PSScriptRoot 'b17bench.c') + '" "' + (Join-Path $PSScriptRoot 'sha256_i.c')
    $cmd = "`"$vcvars`" $($a[0]) >nul && cl /nologo /W4 /WX /O2 /MT /std:c11 `"$src`" /Fo`"$o\\`" /Fe`"$o\\b17bench.exe`" /FAs /Fa`"$o\\`" /link bcrypt.lib"
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "b17bench $($a[1]) build failed: $LASTEXITCODE" }
}
Get-FileHash -Algorithm SHA256 (Join-Path $OutDir 'arm64\b17bench.exe'), (Join-Path $OutDir 'x64\b17bench.exe') | Format-Table Hash, Path -AutoSize
