# G4 firmware boot plan, the D-1 file list, and the Bluetooth function

Written 2026-11-15 by the Wi-Fi/BT session.  Offline only.  **Nothing is copied or
downloaded without the user's explicit yes (decision D-1).**  Vendor firmware never
enters the repository, a package, or a download.

## 1. What G4 needs, file by file

### Source of the list

- The list comes from `tools/wifi_bt/macos_firmware_extract.py --volume / --machine j313
  --dry-run` on the host Mac's own macOS 27.0.1 (26A434), run 2026-11-15.  It reads
  names and hashes and copies nothing.
- The selection rules come from asahi-installer `asahi_firmware/wifi.py` and
  `bluetooth.py` (MIT) and from brcmfmac's firmware-name construction (ISC,
  behaviour only).
- Totals: 64 names resolve to **8 distinct files, 2 264 319 bytes**.  The rest are
  symlinks or byte-identical aliases.

| # | File (path under `/usr/share/firmware/`) | Bytes | SHA-256 | Role | Names that resolve to it |
|---|---|---|---|---|---|
| 1 | `wifi/C-4378__s-B1/honshu.trx` (reached as `shikoku.trx`, a symlink) | 1 496 446 | 5c39bb25efc1d444… | Wi-Fi dongle firmware, downloaded into TCM | `shikoku{,-ID,-X0,-X2,-X3}.trx` |
| 2 | `wifi/C-4378__s-B1/shikoku.clmb` | 35 973 | b4db0dcabc291425… | CLM regulatory blob (`clmload`, G4b) | `shikoku{,-ID,-X0,-X2,-X3}.clmb` |
| 3 | `wifi/C-4378__s-B1/shikoku.txcb` | 697 | 6d6375fc4e01cd75… | TX power cap blob (`txcapload`, G4b) | `shikoku{,-ID,-X0,-X2,-X3}.txcb` |
| 4 | `wifi/C-4378__s-B1/P-shikoku_M-RASP_V-m__m-<ver>.txt` (25 names, one content) | 7 690 | 2e15b8551b3cbf94… | NVRAM, module RASP, vendor **m** | versions 6.1, 6.11, 6.3, …; antenna variants |
| 5 | `wifi/C-4378__s-B1/P-shikoku_M-RASP_V-u__m-<ver>.txt` (20 names, one content) | 7 629 | c1440baec1eb255a… | NVRAM, module RASP, vendor **u** | versions 3.7, 6.1, 6.3, …; antenna variants |
| 6 | `bluetooth/BCM4378B1_24.1.548.4087_PCIE_macOS_Shikoku_OS_MUR_20251217.bin` | 357 682 | 8386c240b19b791c… | BT firmware, module vendor MUR | 1 |
| 7 | `bluetooth/BCM4378B1_24.1.548.4088_PCIE_macOS_Shikoku_OS_USI_20251217.bin` | 357 682 | 493e940beb8e0a32… | BT firmware, module vendor USI | 1 |
| 8 | `bluetooth/BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_{MUR,USI}_K_R_20200902.ptb` (2 names, one content) | 520 | 01f059c62863ab3b… | BT patch | 2 |

Full hashes and all 64 names are in the dry-run manifest.  The tool writes the same
`manifest.json` next to the staged files.

### Which of the 8 this J313 actually uses

- **Fixed for every J313:** 1, 2, 3 and 8.
- **One of 4 / 5 and one of 6 / 7.**  The module vendor decides (Murata or USI).
  brcmfmac and asahi-installer choose it from the chip's **OTP**: module, vendor and
  version, plus the antenna SKU from the ADT `wifi-antenna-sku-info`.
- **OTP is readable before firmware.**  It sits in the chipcommon core, reached
  through the BAR0 window the probe already uses (CPU MMIO, no DMA).  So a probe
  revision can read it and shrink the copy to **6 files**.  Without that, copy all
  8 (2.26 MB); the driver picks at run time.

### Where the files go and how the driver reads them

- Staging on the host Mac: a directory outside the repository with `manifest.json`
  (SHA-256 per file).
- In the guest: `C:\ProgramData\AppleBcm\firmware\` (bench copy step).
- The driver reads them at PASSIVE_LEVEL in EvtDevicePrepareHardware (`ZwReadFile`).
  It verifies the manifest hash before using a file.
- The selection code already exists with tests: `drivers/wireless/common/bcm_fw.c`,
  `bcm_chips.c`, `tests/test_wifi_bt_firmware.py`.

### D-1: the two options to put to the user

| | Option A: J313's own macOS | Option B: host Mac's macOS 27.0.1 |
|---|---|---|
| Operator action | boot the J313 into macOS once, run `python3 macos_firmware_extract.py --volume / --machine j313 --out ~/apple-bcm-stage`, move the stage dir to the host Mac | none on the J313; the same command with `--out` on the host Mac |
| Files | the set of whatever macOS the J313 runs (same names expected; version unknown) | exactly the 8 files above (2 264 319 B) |
| Provenance | from the machine itself | from the user's other Mac, for this machine |
| Risk | macOS boot on the J313 changes nothing in the Windows setup; the boot picker returns to m1n1 afterwards (operator) | none technical; a licensing/consent question for the user |

Either way the files stay on the user's machines.

## 2. G4 sequence (one falsifiable step each)

Behaviour follows brcmfmac `pcie.c` and `chip.c` (ISC; ported under
attribution as the plan says) and needs G3c in place (DMA window, BME):

| Step | Action | Pass |
|---|---|---|
| G4-0 | probe reads OTP (vendor/module/version) via chipcommon; no firmware | receipt names vendor m or u, module RASP; picks NVRAM 4 or 5 and BT 6 or 7 |
| G4-1 | EROM walk, core list, ARM CR4 halt, TCM size | cores match brcmfmac's 4378 table; RAM size read |
| G4-2 | firmware download into TCM over BAR, random-seed footer, NVRAM at RAM top, release ARM | dongle writes the shared-area address into the last TCM word (polled; no DMA yet) |
| G4-3 | shared-area handshake: ring info, D2H doorbell enabled (mailbox mask D2H_DB \| FN0) | **first real INTx** (ISR claims it) and **first real DMA**: firmware reads host ring memory through the G3c window; `DART_ERROR` stays 0 |
| G4-4 | control ring: `ver` iovar | firmware version string in the receipt |

Risks named in advance:
- **MPS:** a function MPS above the root port's must already be clamped (G3c-2a)
  before G4-3.
- **ASPM:** brcmfmac clears ASPM around the reset; our driver does the same through
  bus-1 config writes, which pass.
- **Recovery:** the function can be reset (FLR passes) without touching the
  controller.  No PMGR or PERST action is taken from Windows.

## 3. Bluetooth (fn1, 14e4:5f69)

### What G3b-3 (MUWIFI004) would prove on its own

- MUWIFI004 adds `RP00._PRT` (INTA, INTB → GSIV 695).  Its only new effect is fn1's
  INTB route.
- With MUWIFI003, fn1's INTB swizzles to the root port's INTB, and `PCI1._PRT` has no
  INTB entry, so fn1 can never get a line.
- No driver binds fn1, so it stays Code 28 and Windows assigns it nothing.
- **So G3b-3 alone proves only that fn0 is unchanged and that the table compiles.**
  It is not worth a run by itself.

### Folding it in: BT-1

- **Probe rev 4** binds both functions (INF adds `PCI\VEN_14E4&DEV_5F69`).
  - On fn1 it does no BAR access: the BT function's BARs are not the chipcommon
    window.
  - It reads Command/Status, connects the line if one was assigned, and writes a
    separate receipt subkey.
  - The same rev 4 carries the G3c-0 receipt fields.
- **Run order, one variable each:**
  1. G3c-0 on MUWIFI003: fn1 binds and must report **no interrupt resource**.  That
     falsifies or confirms the `_PRT` gap.
  2. BT-1: MUWIFI003 → MUWIFI004 only.  fn1 must get GSIV 695, level/shared;
     IsrCount 0, StormGuard 0 at 60 s; fn0 unchanged.
- **DMA for Bluetooth needs nothing extra.**  Both functions share SID 1, and G3c
  writes RID2SID for 0x101 too.  The identity window covers BT's 32-bit DMA (Asahi
  `hci_bcm4377.c` mask).
- **Integration.**  BT-1 is a Mu image plus an INF line, independent of the m1n1
  integration.  It slots in after G3c-0 and before G3c-1 without touching m1n1.
- **After that.**  The BT driver itself (BthX transport, KMDF, ported from
  `hci_bcm4377.c` under its MIT option) follows the Wi-Fi G4 milestone.  It needs
  files 6/7 and 8 and the ADT Taurus calibration (D-3).
