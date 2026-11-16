# AppleIsp — Apple ISP built-in camera (offline; first machine J313)

Design: `docs/drivers/webcam/DESIGN.md`. Hardware run order with artifact
hashes: `docs/drivers/webcam/RUNSHEETS.md` (drafts: `EXPERIMENTS_BEFORE.md`).
**Built and signed (stages 0/1/2), never run on hardware.**

| Path | Status |
| --- | --- |
| `protocol/` | portable C11, host-tested (`tests/test_apple_isp_protocol.py`), also compiled into the driver and the Mu DXE |
| `acpi/<MACHINE>AppleIsp.asl.inc` | generated per machine, iasl-clean, built into the Mu candidate `MUISP001` |
| `m1n1/hv_camera_isp_<machine>.generated.h` | generated route/ADT-check header for the m1n1 candidate |
| `mu/mu-camera-isp.patch` | Mu candidate (`AispCameraAcpiDxe`, `J313_CAMERA_ISP` flag, default off) |
| `windows/` | AVStream driver, WDK 26100 ARM64 build, 0 warnings incl. code analysis |
| `tools/aisp_capture.cpp` | Media Foundation capture probe for CAM-E4 |

Regenerate the ACPI/m1n1/test contract after editing any `config/<machine>-isp.json`:

```bash
python3 tools/generate_isp_contract.py
```

```bash
cd tests && python3 -m unittest test_apple_isp_protocol test_apple_isp_contract
```

## Build recipe (builder PC)

Pinned WDK 10.0.26100 with the ARM64 `WindowsKernelModeDriver10.0` toolset,
same as AppleAns. Copy the changed files into the persistent tree (builder
layout `C:\Users\pauls\APB12E~1\active`; tar with `COPYFILE_DISABLE=1`), then:

```powershell
powershell -ExecutionPolicy Bypass -File drivers\webcam\windows\build-offline.ps1 -Stage 0
```

Stages 1 and 2 use `-Stage 1|2`. Each stage gets its own DriverVer
`0.1.<stage>.0`, which matches the `.sys` VERSIONINFO. Sign the `.sys` and
the Inf2Cat `10_NI_ARM64` catalog with the trusted AppleAns test certificate
`35F48BAE`; never create a new certificate. After WSL use, run
`sudo fstrim -av`. The capture probe is built in a `vcvarsamd64_arm64.bat`
shell:

```bat
cl /nologo /W4 /WX /EHsc /O2 /DUNICODE /D_UNICODE aisp_capture.cpp /Fe:aisp-capture.exe
```

Current signed set: `.local/experiments/webcam-pkg-37ad361a/` (SHA256SUMS).

## Install recipe (bench guest, after the GPU gate, per preregistered run)

Prerequisites per stage: stage 0 and above need the Mu camera image.
Stage 2 interrupts need the m1n1 routes image (A).

```powershell
pnputil /add-driver AppleIsp.inf /install
pnputil /enum-devices /instanceid "ACPI\APPL0004\0" /properties
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0004\0\Device Parameters"
```

Rollback (exact package):

```powershell
pnputil /remove-device "ACPI\APPL0004\0"
pnputil /delete-driver oem<N>.inf /uninstall /force
```

## Mu candidate (MUISP001)

Apply `mu/mu-camera-isp.patch` to a MUCPC001 clone with
`sed 's#MUCPC001/work/mu/##; s#MUISP001/work/mu/##' | patch -p0`. The patch adds:

- the `AispCameraAcpiDxe` driver. At ReadyToBoot it finds the camera SSDT
  through `EFI_ACPI_SDT_PROTOCOL`, reads `/arm-io/isp` `segment-ranges` and
  `/chosen` `firmware-version`, fills the seven ICFG sentinels with
  `aisp_icfg_patch` (all-or-nothing), and reinstalls the table;
- the `J313_CAMERA_ISP` flag;
- the SSDT entry in the Kbd-Cam table INF.

`AcpiPlatformDxe` is not touched. With the flag off, the build is
byte-identical to bench MUCPC001 (`d9fe3a34`). Build-info:
`.local/experiments/MUISP001/mu-build-info.json`.

## m1n1 candidate (cec68a61, base 54c329a4)

- `HV_CAMERA_ISP=1` checks the ADT `interrupts` of `/arm-io/isp` and
  `/arm-io/dart-isp` against the generated contract and routes AIC 246/251
  (level) to the same vINTIDs.
- `HV_CAMERA_ISP_DAPF=1` calls `dapf_init("/arm-io/dart-isp", 5)`, as
  `kboot_boot` does for Linux.

Both flags are off by default. Host test: `hv_camera_isp_test`. Build-info:
`.local/experiments/m1n1-webcam-cec68a61/m1n1-build-info.json`.

## Calibration file (optional, stage 4)

The driver streams without calibration, like Asahi. With the user's own
`isp_1820_01XX.dat` (IMX248 setfile, big-endian magic `0x18200103`, at least
0x442c bytes), copied from their macOS to
`%SystemRoot%\System32\drivers\AppleIsp\isp_1820_01XX.dat`, the driver
loads it with `CISP_CMD_CH_SET_FILE_LOAD`. This project never downloads or
redistributes the file.
