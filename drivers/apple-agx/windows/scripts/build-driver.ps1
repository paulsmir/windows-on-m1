param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [switch]$PowerQualification,
    [switch]$MmioQualification,
    [switch]$LifecycleQualification,
    [switch]$FirmwareQualification,
    [switch]$PoweredStatusQualification,
    [switch]$RtkitQualification,
    [switch]$UatSnapshotQualification,
    [switch]$ProductionBackend,
    [switch]$OneShotQualification
)

$ErrorActionPreference = "Stop"
if ($ProductionBackend -and
    ($PowerQualification -or $MmioQualification -or
     $LifecycleQualification -or $FirmwareQualification -or
     $PoweredStatusQualification -or $RtkitQualification -or
     $UatSnapshotQualification)) {
    throw "ProductionBackend cannot be combined with a qualification build"
}
if ($OneShotQualification -and -not $ProductionBackend) {
    throw "OneShotQualification requires ProductionBackend"
}
if ($OneShotQualification -and
    ($PowerQualification -or $MmioQualification -or
     $LifecycleQualification -or $FirmwareQualification -or
     $PoweredStatusQualification -or $RtkitQualification -or
     $UatSnapshotQualification)) {
    throw "OneShotQualification cannot be combined with another qualification build"
}
$root = Split-Path -Parent $PSScriptRoot
$project = Join-Path $root "AppleAgx.vcxproj"
$powerQualificationValue = if ($PowerQualification) { "true" } else { "false" }
$mmioQualificationValue = if ($MmioQualification) { "true" } else { "false" }
$lifecycleQualificationValue = if ($LifecycleQualification) { "true" } else { "false" }
$firmwareQualificationValue = if ($FirmwareQualification) { "true" } else { "false" }
$poweredStatusQualificationValue = if ($PoweredStatusQualification) { "true" } else { "false" }
$rtkitQualificationValue = if ($RtkitQualification) { "true" } else { "false" }
$uatSnapshotQualificationValue = if ($UatSnapshotQualification) { "true" } else { "false" }
$productionBackendValue = if ($ProductionBackend) { "true" } else { "false" }
$oneShotQualificationValue = if ($OneShotQualification) { "true" } else { "false" }

$msbuildCommand = Get-Command msbuild -ErrorAction SilentlyContinue
if ($null -ne $msbuildCommand) {
    $msbuild = $msbuildCommand.Source
} else {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) {
        throw "MSBuild is not on PATH and vswhere.exe was not found"
    }
    $msbuild = & $vswhere -latest -prerelease -products * -requires Microsoft.Component.MSBuild `
        -find "MSBuild\**\Bin\amd64\MSBuild.exe" | Select-Object -First 1
    if ([string]::IsNullOrWhiteSpace($msbuild)) {
        throw "A Visual Studio installation with ARM64 MSBuild support was not found"
    }
}

& $msbuild $project /m /t:Clean,Build "/p:Configuration=$Configuration" `
    /p:Platform=ARM64 /p:RunCodeAnalysis=true /p:Inf2CatUseLocalTime=true `
    "/p:AppleAgxPowerQualification=$powerQualificationValue" `
    "/p:AppleAgxMmioQualification=$mmioQualificationValue" `
    "/p:AppleAgxLifecycleQualification=$lifecycleQualificationValue" `
    "/p:AppleAgxFirmwareQualification=$firmwareQualificationValue" `
    "/p:AppleAgxPoweredStatusQualification=$poweredStatusQualificationValue" `
    "/p:AppleAgxRtkitQualification=$rtkitQualificationValue" `
    "/p:AppleAgxUatSnapshotQualification=$uatSnapshotQualificationValue" `
    "/p:AppleAgxProductionBackend=$productionBackendValue" `
    "/p:AppleAgxOneShotQualification=$oneShotQualificationValue"
if ($LASTEXITCODE -ne 0) {
    throw "AppleAgx ARM64 WDK build failed with exit code $LASTEXITCODE"
}

if ($OneShotQualification) {
    $triggerProject = Join-Path $root "one-shot\AppleAgxOneShot.vcxproj"
    & $msbuild $triggerProject /m /t:Clean,Build `
        "/p:Configuration=$Configuration" /p:Platform=ARM64
    if ($LASTEXITCODE -ne 0) {
        throw "AppleAgx one-shot ARM64 trigger build failed with exit code $LASTEXITCODE"
    }
}
