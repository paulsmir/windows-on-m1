# h0-remove.ps1 - removes the fake sensor, its package, its templates and the certificate.
# Deleting the virtual machine is still the real way back.
. "$PSScriptRoot\h0-common.ps1"
Assert-H0Machine
& "$H0\h0ctl.exe" remove
if ($LASTEXITCODE -ne 0) { throw 'the device was not removed' }
Stop-Service WbioSrvc -Force
foreach ($driver in Get-WindowsDriver -Online | Where-Object { (Split-Path -Leaf $_.OriginalFileName) -eq 'h0fakesensor.inf' }) {
    pnputil /delete-driver $driver.Driver /uninstall
    if ($LASTEXITCODE -ne 0) { throw "package $($driver.Driver) was not removed" }
}
Remove-Item "$env:SystemRoot\System32\WinBioDatabase\0FD1A198-4046-43F5-A99F-EC18A50187A3.DAT" -ErrorAction SilentlyContinue
$print = (Get-PfxCertificate "$H0\H0Test.cer").Thumbprint
foreach ($store in 'Root', 'TrustedPublisher') { Remove-Item "Cert:\LocalMachine\$store\$print" -ErrorAction SilentlyContinue }
Start-Service WbioSrvc
& "$H0\h0ctl.exe" units
'removed'
