# h0-install.ps1 - trusts the throwaway certificate and installs the fake sensor. Test VM only.
. "$PSScriptRoot\h0-common.ps1"
Assert-H0Machine
Assert-H0Files
Get-H0State
foreach ($store in 'Root', 'TrustedPublisher') {
    Import-Certificate -FilePath "$H0\H0Test.cer" -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
}
& "$H0\h0ctl.exe" add "$H0\package\H0FakeSensor.inf"
if ($LASTEXITCODE -ne 0) { throw 'the package was not installed' }
Restart-Service WbioSrvc
Start-Sleep 5
Get-PnpDevice -Class Biometric | Format-List FriendlyName, Status, Problem
& "$H0\h0ctl.exe" units
