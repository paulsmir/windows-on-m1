param([Parameter(Mandatory=$true)][string]$InfPath,
      [Parameter(Mandatory=$true)][string]$ExpectedSysSha256)
$ErrorActionPreference = "Stop"
if (!(Test-Path $InfPath)) { throw "INF not found: $InfPath" }
$sys = Join-Path (Split-Path -Parent $InfPath) "AppleKbdBacklight.sys"
$actual = (Get-FileHash -Algorithm SHA256 $sys).Hash
if ($actual -ne $ExpectedSysSha256.ToUpperInvariant()) {
    throw "AppleKbdBacklight.sys hash $actual does not match the preregistered hash"
}
$device = Get-PnpDevice -InstanceId "ACPI\APPL0005\0" -ErrorAction SilentlyContinue
if (!$device) { throw "ACPI\APPL0005\0 is not enumerated: the Mu image lacks the KBDL device" }
pnputil /add-driver $InfPath /install
if ($LASTEXITCODE -and $LASTEXITCODE -ne 3010) { exit $LASTEXITCODE }
Get-PnpDevice -InstanceId "ACPI\APPL0005\0" | Format-List Status, Problem, FriendlyName
