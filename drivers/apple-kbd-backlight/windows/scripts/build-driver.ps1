param([ValidateSet("Debug", "Release")][string]$Configuration = "Release",
      [ValidateSet("ARM64")][string]$Platform = "ARM64",
      [switch]$CodeAnalysis)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (!(Test-Path $vswhere)) { throw "vswhere.exe was not found" }
$msbuild = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe | Select-Object -First 1
if (!$msbuild) { throw "MSBuild was not found" }
$properties = "/p:Configuration=$Configuration", "/p:Platform=$Platform"
if ($CodeAnalysis) { $properties += "/p:RunCodeAnalysis=true" }
& $msbuild (Join-Path $root "AppleKbdBacklight.vcxproj") /m @properties
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$out = Join-Path $root "$Platform\$Configuration\AppleKbdBacklight"
Get-ChildItem $out -File | Get-FileHash -Algorithm SHA256 | Format-Table -AutoSize
