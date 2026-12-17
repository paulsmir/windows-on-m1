<#
  Enable the standing drivers that need the working-profile image (m1n1 + Mu exposing GPU, Wi-Fi/BT,
  SMC0 and KBDL; today the assisted standing pair 23e826a5 + 170a91b4, standalone image pending SA-1).
  Run elevated by the user once, under that image.  Pins: tools/installer/artifacts.json (each from its
  package's own SHA256SUMS; STANDING.json 2026-12-08).

    1. refuse unless every device is present and every payload hash still matches;
    2. AppleSmc 0.1.0.23 (ACPI\APPL0008/9) and AppleKbdBacklight BL-dee0c2e0 (ACPI\APPL0005): install;
    3. Wi-Fi AppleBcmWlan 0.1.71.2 (PCI 14E4:4425):
       - firmware staged on this machine from its own macOS (C:\ProgramData\J313\wireless\firmware,
         copied by deploy.cmd) -> C:\ProgramData\AppleBcm\firmware; Parameters FirmwareFile, NvramFile,
         ClmFile, TxcapFile (driver BcmBus.c reads them via WdfDriverOpenParametersRegistryKey);
       - device-unique MacAddress and CalBlob from C:\ProgramData\J313\wireless\secret (read from this
         machine's ADT in macOS); written to the registry, then the secret files are wiped;
       - DmaWindowBase/Length 0x100000/0x3ff00000 (wlan_mac_stage.py DMA_WINDOW default);
       - install, then CountryCode (REG_SZ, the driver key = PLUGPLAY_REGKEY_DRIVER, BcmBus.c
         BcmCountryStep at 0418d399f) from wireless.cfg: AUTO (default; 802.11d, EXP3164) or the
         user's two-letter code, which wins over the derived one; read back, then restart the device;
    4. Bluetooth AppleBcmBt 0.0.20.0 (PCI 14E4:5F69): Parameters BdAddr, CalBlob, CalBfBlob, Board,
       FirmwarePath, PtbPath, DmaWindowBase/Length, and the standing persistent start (StartMode 1,
       PersistentForVersion 0.0.20.0, RadioPolicy 4, ClearAtShutdown 1; STANDING drivers.AppleBcmBt);
    5. AppleAgx 30.0.3086.0: verify the signer, stage the package, and write the standing start contract
       to Device Parameters: Wom1StartPolicy=1 (lifecycle.c:364 at c7cac03a6 reads it from the device
       key at every start attempt; policy 1 starts without the one-shot G3Armed once Wom1StartPending
       is durable, lifecycle.c:742-752) plus the standing switches of the accepted package
       (Wom1CrossProcessPairs, Wom1SubmitRequeue, Wom1MpoTwoPlanes = 1).  No G3Armed is written, and
       DisableDDisplay is left at the Windows default (the standing stage receipt EXP3152 records 0).
       One reboot binds the GPU.
  Remove: pnputil /delete-driver <oemNN.inf> /uninstall per package.
#>
$ErrorActionPreference = 'Stop'
$root = 'C:\ProgramData\J313'
$gpu = 'ACPI\APPL0002\0'
$kbd = 'ACPI\APPL0005\0'
function Require-Device([string]$Pattern) {
    $d = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like $Pattern })
    if ($d.Count -lt 1) { throw "no device $Pattern: boot the working-profile image first" }
    return $d[0]
}
function Set-Params([string]$Key, $Values) {
    if (-not (Test-Path $Key)) { New-Item -Path $Key -Force | Out-Null }
    foreach ($n in $Values.Keys) {
        $v = $Values[$n]
        if ($v -is [byte[]]) { New-ItemProperty -Path $Key -Name $n -PropertyType Binary -Value $v -Force | Out-Null }
        elseif ($v -is [string]) { New-ItemProperty -Path $Key -Name $n -PropertyType String -Value $v -Force | Out-Null }
        else { New-ItemProperty -Path $Key -Name $n -PropertyType DWord -Value ([int]$v) -Force | Out-Null }
    }
    $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('SYSTEM', $false); try { $k.Flush() } finally { $k.Close() }
}
function Install-Inf([string]$Inf, [int[]]$Ok = @(0, 259, 3010)) {
    & pnputil.exe /add-driver $Inf /install
    if ($LASTEXITCODE -notin $Ok) { throw "pnputil $Inf exit $LASTEXITCODE" }
}
function Read-Secret([string]$Name, [int]$Min, [int]$Max) {
    $f = Join-Path "$root\wireless\secret" $Name
    if (-not (Test-Path $f)) { throw "secret $Name missing (stage it from this machine's macOS)" }
    $b = [IO.File]::ReadAllBytes($f)
    if ($b.Length -lt $Min -or $b.Length -gt $Max) { throw "secret $Name has length $($b.Length), outside $Min..$Max" }
    return $b
}
function Wipe-Secrets {
    Get-ChildItem "$root\wireless\secret" -File -ErrorAction SilentlyContinue | ForEach-Object {
        [IO.File]::WriteAllBytes($_.FullName, (New-Object byte[] $_.Length)); Remove-Item $_.FullName -Force
    }
}

# 1. devices and hashes
$null = Require-Device $gpu
$null = Require-Device $kbd
$null = Require-Device 'ACPI\APPL0008\*'
$wlan = Require-Device 'PCI\VEN_14E4&DEV_4425*'
$bt = Require-Device 'PCI\VEN_14E4&DEV_5F69*'
$manifest = Get-Content "$root\payload-manifest.json" -Raw | ConvertFrom-Json
foreach ($p in $manifest.files.PSObject.Properties) {
    if (-not $p.Name.StartsWith('drivers/')) { continue }
    $file = Join-Path $root ($p.Name -replace '/', '\')
    if ((Get-FileHash $file -Algorithm SHA256).Hash.ToLower() -ne $p.Value) { throw "payload hash mismatch: $($p.Name)" }
}
$cfg = @{}
foreach ($line in Get-Content "$root\wireless\wireless.cfg") { if ($line -match '^([A-Z_]+)=(.*)$') { $cfg[$Matches[1]] = $Matches[2] } }
foreach ($k in 'WLAN_FIRMWARE', 'WLAN_NVRAM', 'WLAN_CLM', 'WLAN_TXCAP', 'BT_FIRMWARE', 'BT_PTB', 'BOARD', 'COUNTRY') {
    if (-not $cfg[$k]) { throw "wireless.cfg lacks $k" }
}
if ($cfg['COUNTRY'] -cnotmatch '^([A-Z]{2}|AUTO)$') { throw "wireless.cfg COUNTRY must be AUTO or an ISO 3166 two-letter code" }

# 2. SMC + backlight
Install-Inf "$root\drivers\AppleSmc\AppleSmc.inf"
Install-Inf "$root\drivers\AppleKbdBacklight\AppleKbdBacklight.inf"
"SMC_AND_BACKLIGHT_INSTALLED"

# 3. Wi-Fi: firmware, per-machine data, install, country
$fw = 'C:\ProgramData\AppleBcm\firmware'
New-Item -ItemType Directory -Force $fw | Out-Null
Copy-Item -Recurse -Force "$root\wireless\firmware\*" $fw
$wp = 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleBcmWlan\Parameters'
Set-Params $wp ([ordered]@{
    FirmwareFile = "\??\$fw\wifi\$($cfg['WLAN_FIRMWARE'])"; NvramFile = "\??\$fw\wifi\$($cfg['WLAN_NVRAM'])"
    ClmFile = "\??\$fw\wifi\$($cfg['WLAN_CLM'])"; TxcapFile = "\??\$fw\wifi\$($cfg['WLAN_TXCAP'])"
    MacAddress = (Read-Secret 'wlan-mac.bin' 6 6); CalBlob = (Read-Secret 'wlan-cal.bin' 1 8192)
    DmaWindowBase = 0x100000; DmaWindowLength = 0x3ff00000 })
Install-Inf "$root\drivers\AppleBcmWlan\AppleBcmWlan.inf"
$drv = (Get-PnpDeviceProperty -InstanceId $wlan.InstanceId -KeyName DEVPKEY_Device_Driver).Data
$dk = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$drv"
New-ItemProperty -Path $dk -Name CountryCode -PropertyType String -Value $cfg['COUNTRY'] -Force | Out-Null
if ((Get-ItemProperty $dk).CountryCode -ne $cfg['COUNTRY']) { throw 'CountryCode readback failed' }
& pnputil.exe /restart-device $wlan.InstanceId | Out-Null
"WLAN_INSTALLED country=$($cfg['COUNTRY'])"

# 4. Bluetooth
$bp = 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleBcmBt\Parameters'
Set-Params $bp ([ordered]@{
    BdAddr = (Read-Secret 'bt-addr.bin' 6 6); CalBlob = (Read-Secret 'bt-cal.bin' 1 65536)
    CalBfBlob = (Read-Secret 'bt-cal-bf.bin' 1 65536); Board = $cfg['BOARD']
    FirmwarePath = "\??\$fw\bluetooth\$($cfg['BT_FIRMWARE'])"; PtbPath = "\??\$fw\bluetooth\$($cfg['BT_PTB'])"
    DmaWindowBase = 0x100000; DmaWindowLength = 0x3ff00000
    StartMode = 1; PersistentForVersion = '0.0.20.0'; RadioPolicy = 4; ClearAtShutdown = 1 })
Install-Inf "$root\drivers\AppleBcmBt\AppleBcmBt.inf"
Wipe-Secrets
"BT_INSTALLED"

# 5. GPU: stage + standing start contract (no one-shot arm)
$agx = "$root\drivers\AppleAgx"
$cert = [Security.Cryptography.X509Certificates.X509Certificate2]::new("$agx\pinned.cer")
if ($cert.Thumbprint -ne 'E9BE15BD2A184BFABA0C8035B3C620C58037A241') { throw "unexpected GPU signer $($cert.Thumbprint)" }
foreach ($store in 'Root', 'TrustedPublisher') {
    Import-Certificate -FilePath "$agx\pinned.cer" -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
}
$sig = Get-AuthenticodeSignature "$agx\appleagxrenderadmission.cat"
if ($sig.SignerCertificate.Thumbprint -ne $cert.Thumbprint) { throw "catalog signed by $($sig.SignerCertificate.Thumbprint)" }
& pnputil.exe /add-driver "$agx\AppleAgxRenderAdmission.inf"
if ($LASTEXITCODE -notin 0, 259) { throw "AppleAgx pnputil exit $LASTEXITCODE" }
$staged = @(Get-WindowsDriver -Online | Where-Object OriginalFileName -match 'AppleAgxRenderAdmission\.inf$')
if ($staged.Count -ne 1) { throw "expected exactly one staged AppleAgx package, found $($staged.Count)" }
$key = "HKLM:\SYSTEM\CurrentControlSet\Enum\$gpu\Device Parameters"
Set-Params $key ([ordered]@{ Wom1StartPolicy = 1; Wom1CrossProcessPairs = 1; Wom1SubmitRequeue = 1; Wom1MpoTwoPlanes = 1 })
if ((Get-ItemProperty $key).Wom1StartPolicy -ne 1) { throw 'start policy readback failed' }
"GPU_STAGED_START_POLICY_1 $($staged[0].Driver) (reboot once)"
