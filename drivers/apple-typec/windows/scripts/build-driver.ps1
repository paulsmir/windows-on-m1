param([string]$VisualStudioRoot,
      [string]$WdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10",
      [switch]$CodeAnalysis)
# Same procedure as drivers/storage/appleans/windows/build-offline.ps1: pinned installed
# WDK 10.0.26100.0, an existing VS ARM64 kernel-mode toolset, no Directory.Build.props.
$ErrorActionPreference = 'Stop'
$kit = '10.0.26100.0'
$root = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path (Join-Path $WdkRoot "Include\$kit\km\urs\1.0\UrsCx.h"))) {
    throw 'Pinned WDK 10.0.26100.0 UrsCx.h is missing'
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
Write-Host "MSBuild: $msbuild"
$analysis = @()
if ($CodeAnalysis) {
    # WDK code analysis (/analyze with the driver rule set); /WX keeps its warnings fatal.
    $analysis = @('/p:RunCodeAnalysis=true', '/p:CodeAnalysisTreatWarningsAsErrors=true')
}
$wdkProperty = '/p:WDKContentRoot=' + $WdkRoot.Replace('\','/').TrimEnd('/') + '/'
& $msbuild (Join-Path $root 'AppleTypeCPort.vcxproj') /m:1 /t:Rebuild `
    /p:Configuration=Release /p:Platform=ARM64 /p:SignMode=Off $wdkProperty /p:WDKBuildFolder=10.0.26100.0 `
    /p:ImportDirectoryBuildProps=false /p:ImportDirectoryBuildTargets=false @analysis
exit $LASTEXITCODE
