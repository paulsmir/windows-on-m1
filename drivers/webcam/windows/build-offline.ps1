param(
    [string]$VisualStudioRoot,
    [ValidateRange(0,2)][int]$Stage = 0,
    [ValidateRange(0,1)][int]$Diag = 0,
    [ValidateRange(0,1)][int]$Irq = 0,
    [ValidateRange(0,1)][int]$NoStart = 1,  # privacy review P4: start-capable only with -NoStart 0
    [string]$WdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10"
)
# Builds AppleIsp.sys for one stage with the pinned WDK.  Never signs,
# installs, or contacts a device (same contract as AppleAns build-offline.ps1).
$ErrorActionPreference = 'Stop'
$kit = '10.0.26100.0'
foreach ($h in @('km\ntddk.h', 'shared\ks.h', 'shared\ksmedia.h', 'shared\acpiioct.h')) {
    if (-not (Test-Path (Join-Path $WdkRoot "Include\$kit\$h"))) { throw "Pinned WDK $kit header $h is missing" }
}
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $VisualStudioRoot = & $vswhere -all -prerelease -products '*' -property installationPath | Where-Object {
        Test-Path (Join-Path $_ 'MSBuild\Microsoft\VC\v170\Platforms\ARM64\PlatformToolsets\WindowsKernelModeDriver10.0\Toolset.props')
    } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($VisualStudioRoot)) { throw 'An existing Visual Studio ARM64 WDK toolset is required' }
$msbuild = Join-Path $VisualStudioRoot 'MSBuild\Current\Bin\amd64\MSBuild.exe'
$wdkProperty = '/p:WDKContentRoot=' + $WdkRoot.Replace('\','/').TrimEnd('/') + '/'
& $msbuild (Join-Path $PSScriptRoot 'AppleIsp.vcxproj') /m:1 /t:Rebuild `
    /p:Configuration=Release /p:Platform=ARM64 /p:WindowsTargetPlatformVersion=10.0.26100.0 /p:RunCodeAnalysis=true /p:SignMode=Off `
    "/p:AppleIspStage=$Stage" "/p:AppleIspDiag=$Diag" "/p:AppleIspIrq=$Irq" "/p:AppleIspNoStart=$NoStart" $wdkProperty /p:WDKBuildFolder=10.0.26100.0 `
    /p:ImportDirectoryBuildProps=false /p:ImportDirectoryBuildTargets=false
if ($LASTEXITCODE -ne 0) { throw "ARM64 WDK build failed: $LASTEXITCODE" }
$name = if ($Diag -ne 0) { "stage$Stage-diag" } else { "stage$Stage" }
if ($Irq -ne 0) { $name = "$name-irq" }
if ($NoStart -ne 0 -and $Stage -eq 2) { $name = "$name-nostart" }
$out = Join-Path $PSScriptRoot "out\$name\ARM64\Release"
Get-ChildItem $out -Recurse -Include *.sys,*.inf,*.cat | Get-FileHash -Algorithm SHA256 |
    ForEach-Object { '{0}  {1}' -f $_.Hash.ToLowerInvariant(), $_.Path }
