# Build, catalogue and test-sign AppleAudio on the Windows builder.
#
# Usage (on the builder, from the extracted source tree root that contains
# drivers\audio):
#   powershell -ExecutionPolicy Bypass -File drivers\audio\windows\scripts\package-driver.ps1 `
#       -Packages "C:\Users\pauls\APPLE AGX\active\packages" -Out <dir>
#
# - Toolchain: the pinned NuGet WDK/SDK 10.0.28000.2526 (repo Directory.Build.props)
#   and MSBuild 18 (the WDK build tasks are *.18.0.dll).
# - The INF is not stamped by MSBuild (DriverVer is set in the INF); the catalog
#   is made with Inf2Cat /os:10_NI_ARM64 and both .sys and .cat are signed with
#   the bench test signer the guest trusts (thumbprint below).
param(
    [Parameter(Mandatory = $true)][string]$Packages,
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Thumbprint = "35F48BAE3E8BDCD1AC0BA7CFF66DDB6E063AF20B",
    [ValidateSet("Release", "Debug")][string]$Configuration = "Release"
)
$ErrorActionPreference = "Stop"
$root = (Get-Location).Path
$win = Join-Path $root "drivers\audio\windows"

# Directory.Build.props pointing at the restored pinned packages.
$props = Get-Content (Join-Path $PSScriptRoot "..\..\..\..\Directory.Build.props") -Raw -ErrorAction SilentlyContinue
if (-not $props) { throw "Directory.Build.props not found next to the source tree" }
$props.Replace('packages\', ($Packages.TrimEnd('\') + '\')) | Set-Content (Join-Path $root "Directory.Build.props") -Encoding UTF8

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
$msbuild = & $vswhere -latest -prerelease -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
if (-not $msbuild) { throw "MSBuild not found" }
& $msbuild (Join-Path $win "AppleAudio.vcxproj") /m /nologo /v:minimal "/p:Configuration=$Configuration" /p:Platform=ARM64
if ($LASTEXITCODE) { throw "BUILD_FAIL $LASTEXITCODE" }

New-Item -ItemType Directory -Force $Out | Out-Null
Copy-Item (Join-Path $win "ARM64\$Configuration\AppleAudio.sys") $Out -Force
Copy-Item (Join-Path $win "ARM64\$Configuration\AppleAudio.pdb") $Out -Force -ErrorAction SilentlyContinue
Copy-Item (Join-Path $win "AppleAudio.inf") $Out -Force

$wdkBin = Join-Path $Packages "Microsoft.Windows.WDK.ARM64.10.0.28000.2526\c\bin\10.0.28000.0"
$kits = "C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0"
$signtool = Join-Path $kits "x64\signtool.exe"
$inf2cat = Join-Path $wdkBin "x86\Inf2Cat.exe"
if (-not (Test-Path $inf2cat)) { $inf2cat = Join-Path $kits "x86\Inf2Cat.exe" }

& $signtool sign /sha1 $Thumbprint /s My /fd SHA256 (Join-Path $Out "AppleAudio.sys")
if ($LASTEXITCODE) { throw "SIGN_SYS_FAIL" }
& $inf2cat /driver:$Out /os:10_NI_ARM64 /uselocaltime
if ($LASTEXITCODE) { throw "INF2CAT_FAIL" }
& $signtool sign /sha1 $Thumbprint /s My /fd SHA256 (Join-Path $Out "appleaudio.cat")
if ($LASTEXITCODE) { throw "SIGN_CAT_FAIL" }

Get-ChildItem $Out -File | ForEach-Object { "SHA256 " + (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower() + "  " + $_.Name }
"PACKAGE_OK"
