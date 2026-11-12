# Build AppleAudio on the Windows builder (NOT run offline; see DESIGN.md section 7).
param([ValidateSet("Debug", "Release")][string]$Configuration = "Debug",
      [ValidateSet("ARM64")][string]$Platform = "ARM64")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (!(Test-Path $vswhere)) { throw "vswhere.exe was not found" }
$msbuild = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe | Select-Object -First 1
if (!$msbuild) { throw "MSBuild was not found" }
& $msbuild (Join-Path $root "AppleAudio.vcxproj") /m "/p:Configuration=$Configuration" "/p:Platform=$Platform"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
Get-FileHash -Algorithm SHA256 (Join-Path $root "$Platform\$Configuration\AppleAudio\*") | Format-Table -AutoSize
