# h0-collect.ps1 <label> - saves the facts and the logs of one stage into a new folder.
# The logs of a test VM name its test account; they stay out of git.
param([Parameter(Mandatory)][ValidatePattern('^[A-Za-z0-9-]+$')][string]$Label)
. "$PSScriptRoot\h0-common.ps1"
Assert-H0Machine
$to = Join-Path $H0 "result-$Label"
if (Test-Path $to) { throw "exists: $to" }
New-Item -ItemType Directory $to | Out-Null
Get-H0State | Set-Content "$to\state.txt"
& "$H0\h0ctl.exe" units | Set-Content "$to\units.txt"
Get-PnpDevice -Class Biometric -ErrorAction SilentlyContinue | Format-List * | Out-String | Set-Content "$to\device.txt"
$logs = @{
    'biometrics' = 'Microsoft-Windows-Biometrics/Operational'
    'codeintegrity' = 'Microsoft-Windows-CodeIntegrity/Operational'
    'hello' = 'Microsoft-Windows-HelloForBusiness/Operational'
}
foreach ($name in $logs.Keys) {
    $events = @(Get-WinEvent -LogName $logs[$name] -MaxEvents 500 -ErrorAction SilentlyContinue)
    if ($events.Count -eq 0) { "EMPTY or missing: $($logs[$name])" | Set-Content "$to\$name.txt"; continue }
    $events | Sort-Object TimeCreated | Format-List TimeCreated, Id, LevelDisplayName, Message | Out-String -Width 400 |
        Set-Content "$to\$name.txt"
}
$ours = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'H0FakeSensor', 'H0FakeEngine' } -ErrorAction SilentlyContinue)
if ($ours.Count -eq 0) { 'EMPTY' | Set-Content "$to\h0.txt" } else {
    $ours | Sort-Object TimeCreated | ForEach-Object { "{0:o} {1} {2}" -f $_.TimeCreated, $_.ProviderName, ($_.Properties.Value -join ' ') } |
        Set-Content "$to\h0.txt"
}
"saved: $to"
