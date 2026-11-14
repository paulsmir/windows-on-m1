# AppleBcmProbe — build and install recipe

G3a of `docs/drivers/wifi-bt/G3_DRIVER_PLAN.md`.  Built 2026-11-14 (0 warnings, 0
errors, Code Analysis on, unsigned); not yet installed or run.

## Build (Windows builder, VS 2022 MSVC 14.44, pinned WDK 10.0.26100.0, ARM64)

Sources = `git archive HEAD drivers/wireless` unpacked into an own directory under
`APPLE AGX\active\wifibt-build\`, then:

```powershell
.\src\drivers\wireless\windows\probe\build-offline.ps1
```

The script selects the existing VS instance with the ARM64 KMDF toolset and runs
msbuild Rebuild Release|ARM64 with `RunCodeAnalysis=true`, `SignMode=Off`,
Directory.Build.* off.  It never installs, signs or changes a global setting.
Output: `out\ARM64\Release\AppleBcmProbe\` with `AppleBcmProbe.sys`,
`AppleBcmProbe.inf` (stamped `DriverVer = <date>,0.0.2.0`), `applebcmprobe.cat`
(unsigned).  The bench signs the catalog with its test signer and records SHA-256 of
`.sys`, `.inf`, `.cat` before install.  No VERSIONINFO resource, so DriverVer cannot
mismatch (Code 31 rule).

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
