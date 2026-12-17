param(
    [string]$VisualStudioRoot,
    [string]$WdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10"
)
# AppleBcmProbe (G3a): ARM64 Release build with the pinned WDK, Code Analysis on,
# /W4 /WX (vcxproj), unsigned.  Same toolset selection as the AppleAns offline build.
# Never installs, signs, creates certificates or changes a global setting.
$ErrorActionPreference = 'Stop'
$kit = '10.0.26100.0'
if (-not (Test-Path (Join-Path $WdkRoot "Include\$kit\km\ntddk.h"))) {
    throw 'Pinned WDK 10.0.26100.0 ntddk.h is missing'
}
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $instances = & $vswhere -all -prerelease -products '*' -property installationPath
    $VisualStudioRoot = $instances | Where-Object {
        Test-Path (Join-Path $_ 'MSBuild\Microsoft\VC\v170\Platforms\ARM64\PlatformToolsets\WindowsKernelModeDriver10.0\Toolset.props')
    } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) {
    throw 'An existing Visual Studio ARM64 WDK toolset is required; no tools are installed by this script'
}
$msbuild = Join-Path $VisualStudioRoot 'MSBuild\Current\Bin\amd64\MSBuild.exe'
$wdkProperty = '/p:WDKContentRoot=' + $WdkRoot.Replace('\','/').TrimEnd('/') + '/'
& $msbuild (Join-Path $PSScriptRoot 'AppleBcmProbe.vcxproj') /m:1 /t:Rebuild `
    /p:Configuration=Release /p:Platform=ARM64 /p:RunCodeAnalysis=true `
    /p:SignMode=Off $wdkProperty /p:WDKBuildFolder=$kit `
    /p:ImportDirectoryBuildProps=false /p:ImportDirectoryBuildTargets=false
if ($LASTEXITCODE -ne 0) { throw "ARM64 WDK build failed: $LASTEXITCODE" }
