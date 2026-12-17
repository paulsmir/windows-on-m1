# wlanctl: ARM64 user-mode build (cl /W4 /WX, static CRT), unsigned.  Never installs anything.
$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -prerelease -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath
if ([string]::IsNullOrWhiteSpace($vs)) { throw 'Visual Studio with the ARM64 VC tools is required' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
$out = Join-Path $PSScriptRoot 'out'
New-Item -ItemType Directory -Force $out | Out-Null
$src = Join-Path $PSScriptRoot 'wlanctl.c'
cmd /c "`"$vcvars`" x64_arm64 >nul && cd /d `"$out`" && cl /nologo /W4 /WX /O2 /MT /DUNICODE /D_UNICODE `"$src`" /Fe:wlanctl.exe /link wlanapi.lib"
if ($LASTEXITCODE -ne 0) { throw "wlanctl build failed: $LASTEXITCODE" }
Get-FileHash (Join-Path $out 'wlanctl.exe') | ForEach-Object { 'wlanctl.exe {0} {1}' -f (Get-Item $_.Path).Length, $_.Hash }
