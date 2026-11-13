# AppleIsp — Apple ISP built-in camera (offline; first machine J313)

Design: `docs/drivers/webcam/DESIGN.md`. Experiments: `docs/drivers/webcam/EXPERIMENTS_BEFORE.md`.
**Nothing here has been built with the WDK or run on hardware.**

| Path | Status |
| --- | --- |
| `protocol/` | portable C11, host-tested (`tests/test_apple_isp_protocol.py`) |
| `acpi/<MACHINE>AppleIsp.asl.inc` | generated per machine, iasl-clean, not included by Mu yet |
| `windows/` | AVStream skeleton, never compiled |

Regenerate the ACPI devices after editing any `config/<machine>-isp.json`:

```bash
python3 tools/generate_isp_contract.py
```

```bash
cd tests && python3 -m unittest test_apple_isp_protocol test_apple_isp_contract
```

## Build recipe (builder PC, not run)

Pinned WDK 10.0.26100 with the ARM64 `WindowsKernelModeDriver10.0` toolset,
same as AppleAns. Persistent tree, changed files only (builder layout
`C:\Users\pauls\APB12E~1\active`), then on the builder:

```powershell
powershell -ExecutionPolicy Bypass -File drivers\webcam\windows\build-offline.ps1 -Stage 0
```

Outputs `drivers\webcam\windows\out\stage<N>\ARM64\Release\AppleIsp.{sys,inf,cat}`
and prints their SHA-256. Signing: the existing project signer, as for AppleAns
(`drivers/storage/appleans/windows/sign-offline.ps1` pattern); never a new
certificate. Expected first-build risks: MSVC `/W4 /WX` on C11 designated
initializers in `pin.c` and non-constant aggregate initializers in `hw.c`
(C4204), `KSDATARANGE` being a union under `_MSC_VER`.

## Install recipe (bench guest, after the GPU gate, per preregistered run)

Prerequisites per stage (DESIGN.md §6): stage 0 needs the Mu image with the
ACPI include and boot patch; stage 2 needs the m1n1 AIC 246/251 routes.

```powershell
pnputil /add-driver AppleIsp.inf /install
pnputil /enum-devices /instanceid "ACPI\APPL0004\0" /properties
```

Rollback (exact package):

```powershell
pnputil /remove-device "ACPI\APPL0004\0"
pnputil /delete-driver oem<N>.inf /uninstall /force
```

## Mu integration (not done here; Mu is a separate repository)

1. `DSDT.asl`: `Include ("J313AppleIsp.asl.inc")` once, inside `\_SB`, copied
   from `drivers/webcam/acpi/` by the build (never hand-edited).
2. Boot patch before installing the DSDT: read `/arm-io/isp`
   `segment-ranges` (two entries: phys, iova, remap, size) and the system
   firmware version with `AppleDTLib`; replace each `IPAT` sentinel QWord
   exactly once inside the `ICFG` buffer (`patch_aml` in `tools/generate_isp_contract.py` is the
   reference algorithm and its test); if the ISP node is absent, leave the
   sentinels — the driver then fails closed.
3. The binary DSDT gate should assert one `APPL0004` and zero surviving
   sentinels, like `tools/verify_apple_input_acpi_aml.py`.

## m1n1 integration (not done here)

1. Stage 2 prerequisite: register `{.hw_irq = 246, .vintid = 246, .level = true}`
   and `{.hw_irq = 251, .vintid = 251, .level = true}` for the Windows launch
   (`src/hv_irq_routes.c`), with a host test like the AGX G2 routes.
2. Stage 1a, only if stage 1 shows DART faults or a silent firmware: call
   `dapf_init("/arm-io/dart-isp", 5)` on the Windows launch path, as
   `kboot_boot` does for Linux (the Asahi driver relies on it).

## Calibration file (optional, stage 4)

The driver streams without calibration, like Asahi. With the user's own
`isp_1820_01XX.dat` (IMX248 setfile, big-endian magic `0x18200103`, at least
0x442c bytes), copied from their macOS to
`%SystemRoot%\System32\drivers\AppleIsp\isp_1820_01XX.dat`, the driver
loads it with `CISP_CMD_CH_SET_FILE_LOAD`. This project never downloads or
redistributes the file.
