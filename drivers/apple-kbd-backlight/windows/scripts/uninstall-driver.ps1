# Remove every staged AppleKbdBacklight package and the devnode's driver.
$ErrorActionPreference = "Stop"
$lines = pnputil /enum-drivers
$names = @()
for ($i = 0; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -match "Original Name\s*:\s*applekbdbacklight\.inf") {
        for ($j = $i; $j -ge [Math]::Max(0, $i - 3); $j--) {
            if ($lines[$j] -match "Published Name\s*:\s*(oem\d+\.inf)") {
                $names += $Matches[1]
                break
            }
        }
    }
}
foreach ($name in ($names | Sort-Object -Unique)) {
    pnputil /delete-driver $name /uninstall /force
}
Write-Host "Removed packages: $($names -join ', ')"
