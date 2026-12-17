# Offline ARM64 build of AppleKbdBacklight (pattern: drivers/storage/appleans/windows/build-offline.ps1).
# Pinned WDK 10.0.26100.0, Code Analysis and warnings-as-errors, no signing, no install.
param(
    [string]$VisualStudioRoot,
    [string]$WdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10"
)
$ErrorActionPreference = 'Stop'
$kit = '10.0.26100.0'
foreach ($h in @('km\wdm.h', 'shared\vhf.h', 'shared\acpiioct.h')) {
    if (-not (Test-Path (Join-Path $WdkRoot "Include\$kit\$h"))) { throw "Pinned WDK $kit header missing: $h" }
}
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $VisualStudioRoot = & $vswhere -all -prerelease -products '*' -property installationPath | Where-Object {
        Test-Path (Join-Path $_ 'MSBuild\Microsoft\VC\v170\Platforms\ARM64\PlatformToolsets\WindowsKernelModeDriver10.0\Toolset.props')
    } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) { throw 'An ARM64 WDK-capable Visual Studio is required' }
$msbuild = Join-Path $VisualStudioRoot 'MSBuild\Current\Bin\amd64\MSBuild.exe'
$wdkProperty = '/p:WDKContentRoot=' + $WdkRoot.Replace('\','/').TrimEnd('/') + '/'
$root = Split-Path -Parent $PSScriptRoot
& $msbuild (Join-Path $root 'AppleKbdBacklight.vcxproj') /m:1 /t:Rebuild `
    /p:Configuration=Release /p:Platform=ARM64 /p:RunCodeAnalysis=true `
    /p:SignMode=Off $wdkProperty /p:WDKBuildFolder=$kit `
    /p:ImportDirectoryBuildProps=false /p:ImportDirectoryBuildTargets=false
if ($LASTEXITCODE -ne 0) { throw "ARM64 WDK build failed: $LASTEXITCODE" }
& $msbuild (Join-Path $root 'tools\kbdblctl\kbdblctl.vcxproj') /m:1 /t:Rebuild `
    /p:Configuration=Release /p:Platform=ARM64 /p:RunCodeAnalysis=true `
    /p:ImportDirectoryBuildProps=false /p:ImportDirectoryBuildTargets=false
if ($LASTEXITCODE -ne 0) { throw "kbdblctl build failed: $LASTEXITCODE" }
Get-ChildItem (Join-Path $root 'out\ARM64\Release'), (Join-Path $root 'tools\kbdblctl\out\ARM64\Release') -Recurse -Include *.sys,*.inf,*.cat,*.pdb,*.exe |
    Get-FileHash -Algorithm SHA256 | Format-Table Hash, Path -AutoSize
