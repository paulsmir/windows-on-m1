# AppleBcmProbe — build and install recipe (not yet executed)

Milestone M2 of `docs/drivers/wifi-bt/DESIGN.md`.  Nothing here has been built or
run.  Requires milestone M1 (Windows enumerates `PCI\VEN_14E4&DEV_4425`), which needs
an m1n1 + Mu wireless profile that does not exist yet.

## Build (Windows builder, WDK 10.0.26100, ARM64)

From a Developer PowerShell with the pinned WDK:

```powershell
msbuild drivers\wireless\windows\probe\AppleBcmProbe.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

Output: `drivers\wireless\windows\probe\ARM64\Release\AppleBcmProbe\` with
`AppleBcmProbe.sys`, `AppleBcmProbe.inf`, `AppleBcmProbe.cat`.  Sign the catalog with
the project's test signer (same signer path as the AppleAns/AppleInput packages), then
record SHA-256 of `.sys`, `.inf`, `.cat` in the experiment entry before install.  The
INF has no VERSIONINFO pairing because the driver has no `.rc`; if one is added, its
FILEVERSION must equal the INF `DriverVer` (repository rule: Code 31 otherwise).

Before packaging: `/W4 /WX` has not been exercised; the driver uses only `ntddk.h`,
`wdf.h`, `wdmguid.h`, `drivers/wireless/common/bcm_chip.h` and `bcm_chips.c` (the
latter is host-tested with `-Wall -Wextra -Wconversion -Werror`).

## Install (guest, elevated, pinned SSH)

```powershell
pnputil /add-driver C:\stage\AppleBcmProbe\AppleBcmProbe.inf /install
pnputil /enum-devices /deviceid "PCI\VEN_14E4&DEV_4425" /drivers   # Wi-Fi device ID of the machine's chip-table row
```

Receipt (after the device starts):

```powershell
$k = Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\PCI' -Recurse -ErrorAction SilentlyContinue |
     Where-Object { $_.PSChildName -eq 'Device Parameters' -and $_.Name -match 'VEN_14E4&DEV_4425' }
$k | Get-ItemProperty | Select-Object ProbeVersion, ChipTableVersion, PciDevice, ProbeStatus, WindowReadback, ChipIdRaw, ChipId, ChipRev, SteppingKnown
```

`ProbeStatus`: 1 ok, 2 no BAR0, 3 map failed, 4 no bus interface, 5 window readback
mismatch, 6 unexpected chip, 7 PCI device not in the chip table.  `SteppingKnown` = 1
when the chip revision maps to a firmware stepping in the table.

## Rollback

```powershell
pnputil /enum-drivers | Select-String -Context 0,6 AppleBcmProbe   # find oemNN.inf
pnputil /delete-driver oemNN.inf /uninstall /force
```

The device returns to Code 28.  The probe writes only PCI config `0x80` (backplane
window, volatile) and its own registry values; nothing persists across a power cycle.

## Firmware staging (for M3, not used by the probe)

On the target Mac's own macOS (decision D-1), outside the repository:

```bash
python3 -I tools/wifi_bt/macos_firmware_extract.py --volume / --machine j313 --out ~/apple-bcm-stage
```

Copy `~/apple-bcm-stage` to the guest as `C:\ProgramData\AppleBcm\firmware\` and keep
its `manifest.json`; the M3 driver verifies each file's SHA-256 against it before use.
