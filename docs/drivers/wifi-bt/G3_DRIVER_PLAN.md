# After G2: G3 (chip, INTx, DMA) and the Windows Wi-Fi driver

Status 2026-11-14: G2b passed (EXP2436).  G3a probe built (dc9b343d, 0 warnings);
G3b Mu MUWIFI004 and the single wireless m1n1 image built.  Nothing here has run.

## G3, split so each part is one falsifiable step

| Step | What | Exists | Needs | Pass |
|---|---|---|---|---|
| G3a | chip ID from Windows | `drivers/wireless/windows/probe/` built at dc9b343d (handoff `bcmprobe-20261114T122353Z-dc9b343d`) | test signing (bench), the unchanged G2b profile (m1n1 2a67ed6c + Mu MUWIFI003) | receipt `ProbeStatus=1`, `ChipId=0x4378` (17272), `ChipRev=3`, `SteppingKnown=1` |
| G3b | INTx | m1n1 `wifi/g3-intx` 204ec6c8: `hv_apcie_intx_init`, `P_HV_APCIE_INTX` 0xc42; proxyclient opt-in `WOM1_WIFI_PCIE_INTX=1`; Mu `wifi/pci1-g3b` c0fdaa7e (MUWIFI004, FD 23ed1318): PCI1._PRT plus `PCI1.RP00._PRT` INTA/INTB → GSIV 695 (supersedes MUWIFI002, which lacked PCI1._PRT) | m1n1 `wifi/integrated` 472b7442 (c3d06532) + MUWIFI004 | Windows lists GSIV 695 for both functions; with the probe bound, no interrupt storm (route counters flat).  A real interrupt is first seen at G4 (firmware doorbell) |
| G3c | DMA window | design: `G3C_DMA_DESIGN.md` | m1n1 DART + RID2SID (opt-in), BME gate, MPS clamp if needed | window ready line, `DART_ERROR` 0, BME reaches the function |

How G3a works:
- When a driver binds, Windows starts the function, and pci.sys enables memory decode
  (Command bit 1).  The filter passes that write and masks only BME.
- The probe writes config 0x80 (the BAR0 window): a bus-1 write, which the filter passes.
- It then reads BAR0 at the bus-address window 0xc0000000.., which stage 2
  passes through to the real BAR.
- No interrupt and no DMA are involved.

G3a expected resources (from the EXP2436 BasicConfigVectors, the root port window
0xC0000000–0xC0CFFFFF):
- With the probe bound to fn0 (4425), pci.sys moves it from Code 28 to started and
  writes an AllocConfig for it: two CmResourceTypeMemory ranges, 0x10000 (BAR0) and
  0x800000 (BAR2), each naturally aligned and inside 0xC0000000–0xC0CFFFFF, plus one
  line interrupt, GSIV 695 (level, shared).
  - With MUWIFI003 the interrupt comes from the bridge swizzle: fn0 INTA behind
    device 0 maps to the root port's INTA, which `PCI1._PRT` routes to 695.
  - The likely packing of the 13 MiB window, largest BAR first: wlan BAR2 0xC0000000,
    bt BAR2 0xC0800000, wlan BAR0 0xC0C00000, bt BAR0 0xC0C10000.  The exact
    placement is the arbiter's choice; the pass criterion is only "inside the
    window, aligned, no overlap".
- fn1 (5F69) stays Code 28 (the INF has no Bluetooth line).
- Command register: pci.sys sets Memory Space (bit 1); the filter passes it.  If
  Windows sets Bus Master (bit 2), the filter masks it, so the device's real BME
  stays 0.  The stats line `bme_masks` counts each masked write; a config read of
  offset 0x04 from the guest still shows BME 0.
- The vSPI for 695 is not routed (no `WOM1_WIFI_PCIE_INTX`), so even an assigned
  line can never fire; the probe does not connect an interrupt anyway.
- Receipt: `ProbeStatus=1`, `ChipId=0x4378`, `ChipRev=3`, `SteppingKnown=1`,
  `WindowReadback=0x18000000`.

G3c, the long pole for G4 — **superseded 2026-11-15 by `G3C_DMA_DESIGN.md`** (identity
window over the low DRAM window, standard 32-bit WDF DMA, no carve-out; G3b passed
EXP2462/EXP2463).  The original sketch is kept below for the record:
- **DART:** T8020, 32-bit IOVA, stream from `iommu-map 0x100 → dart-apcie0 sid 1`.
  - m1n1 programs `PORT_RID2SID` for 01:00.0 and 01:00.1 → SID 1.
  - It inits `dart-apcie0`, as `hv_prepare_j313_xhci_darts()` does for xHCI.
  - It maps IOVA [0x0100_0000, +32 MiB) onto a guest RAM carve-out: contiguous IPA,
    with the PA view taken from stage 2.  Nothing else is mapped.
  - The DART fault IRQ (AIC 696) is counted in m1n1 and never routed to the guest.
  - Estimate ~250 lines + host tests.
- **Mu:**
  - reserve the carve-out (EfiReservedMemoryType, absent from Windows' memory map);
  - `Device (WLAN) { _ADR 0x0000 }` and `Device (BLTH) { _ADR 0x0001 }` under `RP00`;
  - each with `_DSD` properties `dma-window-ipa`, `dma-window-iova`, `dma-window-size`
    (per function: half each);
  - all generated from the machine row.
- **Driver:** maps the IPA range (MmMapIoSpaceEx, cached; `_CCA` 1) and programs the
  device with IOVAs.  No WDF DMA enabler.
- Order: G3c is done offline next; it is a precondition of G4, not of G3a/G3b.

## The Windows Wi-Fi driver (WiFiCx)

### Structure

`drivers/wireless/windows/wlan/` (KMDF, WiFiCx 1.2, NetAdapterCx) on
`PCI\VEN_14E4&DEV_4425` (chip table rows), plus portable C in
`drivers/wireless/common/` with host tests.

| Layer | Files | Source |
|---|---|---|
| Firmware selection, NVRAM image, OTP, chip table | `common/bcm_fw.c`, `bcm_chips.c` (exist, tested) | own code |
| Backplane + cores (EROM walk, core reset, BAR0 window) | `common/bcm_chip_enum.c` | brcmfmac `chip.c` (ISC) |
| PCIe bus: TCM download, random-seed rTLV, NVRAM at top of RAM, ARM release, shared-area handshake, mailbox/doorbells | `common/bcm_pcie_bus.c` | brcmfmac `pcie.c` (ISC) |
| Rings: common ring, H2D/D2H submission/completion, flow rings | `common/bcm_ring.c`, `bcm_flowring.c` | brcmfmac `commonring.c`, `flowring.c` (ISC) |
| msgbuf protocol: control (iovar/dcmd), RX post, TX, completions, events | `common/bcm_msgbuf.c` | brcmfmac `msgbuf.c` (ISC) |
| fwil: iovar/dcmd wrappers, structures | `common/bcm_fwil.c`, `bcm_fwil_types.h` | brcmfmac `fwil.c`, `fwil_types.h` (ISC) |
| Events | `common/bcm_fweh.c` | brcmfmac `fweh.c`/`fweh.h` (ISC) |
| Scan/join parameter building (escan, join params, WSEC/WPA) | `common/bcm_join.c` | brcmfmac `cfg80211.c` (ISC), the parameter-building parts only |
| WDI: TLV parse/build, tasks (OPEN, CLOSE, CREATE_PORT, SCAN, CONNECT, DISCONNECT, DOT11_RESET), sets (keys, …), indications | `windows/wlan/wdi_*.c` | own code against `km/dot11wificxintf.h`, `wditypes.hpp` |
| Data path: NetAdapter TX/RX queues ↔ flow rings / RX post; EAPOL through the data path | `windows/wlan/datapath.c` | own code |
| Platform: carve-out allocator, INTx ISR/DPC, D0/D3 | `windows/wlan/device.c`, `dma.c`, `isr.c` | own code |

- Attribution: every file derived from brcmfmac keeps its ISC notice ("Copyright (c)
  Broadcom Corporation …") and lists the source file and kernel commit (Asahi
  `linux@6ba0637d`); `drivers/wireless/THIRD_PARTY_NOTICES.md` collects them.
- Bluetooth later uses `hci_bcm4377.c` under its MIT option, with the same treatment.

### Files needed and where they come from (nothing is downloaded)

From the J313's own macOS system volume:

| Kind | Path on macOS | Count (macOS 27.0.1 set) |
|---|---|---|
| Wi-Fi firmware | `/usr/share/firmware/wifi/C-4378__s-B1/shikoku.trx` and `shikoku-{ID,X0,X2,X3}.trx` (symlinks to `honshu.trx`) | 5 names, 1 file |
| CLM (regulatory) | `…/C-4378__s-B1/shikoku[-ANT].clmb` | 5 |
| TX-cap | `…/C-4378__s-B1/shikoku[-ANT].txcb` | 5 |
| NVRAM | `…/C-4378__s-B1/P-shikoku[-ANT]_M-<module>_V-<m\|u>__m-<ver>.txt` (the driver picks one by OTP module/vendor/version + antenna SKU) | 45 |
| BT firmware | `/usr/share/firmware/bluetooth/BCM4378B1_*_PCIE_macOS_Shikoku_OS_{MUR,USI}_*.bin` | 2 |
| BT patch | `/usr/share/firmware/bluetooth/BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_{MUR,USI}_K_R_*.ptb` | 2 |

Machine data that is not files comes from the ADT through m1n1 → Mu `_DSD`, needed
from G4b (D-3): `wifi-calibration-msf`, `wifi-antenna-sku-info`, MAC addresses, BT Taurus
calibration.

Size of the set (dry run on the host Mac's own macOS 27.0.1, 2026-11-14): 64 names,
8 726 814 bytes, resolving to 8 distinct files of 2 264 319 bytes (aliases and
symlinks share contents): Wi-Fi firmware 1 file (5 names), CLM 1 (5), TX-cap 1 (5),
NVRAM 2 distinct contents (45 names), BT firmware 2, BT patch 1 (2 names).

Copy step — the decision belongs to the user (D-1):
- **Option A (preferred): the J313's own macOS.**  The operator boots the J313 into
  macOS once, then runs
  `python3 macos_firmware_extract.py --volume / --machine j313 --out ~/apple-bcm-stage`
  (the tool and `config/wireless-machines.json` copied over, e.g. by AirDrop/USB).
  The stage directory with `manifest.json` (SHA-256 per file) goes to the host Mac.
  The bench copies it into the guest as `C:\ProgramData\AppleBcm\firmware\`.
- **Option B, no operator boot: the host Mac's own macOS 27.0.1.**  It carries the
  same `C-4378__s-B1` shikoku set (verified by the dry run: 62 + 2 `.ptb` files).
  The user would have to accept that copy, from their own other Mac, for this
  machine.
- Either way, the files stay on the user's machines; nothing enters the repository
  or the signed package.

### Checkpoint sequence (realistic, one engineer)

| # | Step | Pass | Effort |
|---|---|---|---|
| G3a | probe reads the chip ID | `ChipId 0x4378`, rev 3 → B1 | bench build only |
| G3b | INTx route + `_PRT` | GSIV 695 assigned, no storm | done offline |
| G3c | DART window + carve-out + `_DSD` | probe reads `_DSD`; DART programmed; no fault | 3–5 days |
| G4 | firmware boot: OTP → selection → TCM download + seed + NVRAM → shared-area handshake (doorbell IRQ via INTx) | firmware version via `ver` iovar | 2–3 weeks |
| G4b | CLM/txcap/calibration load, MAC from `_DSD` | `clmload_status` and `txcapload_status` OK, `cur_etheraddr` = ADT MAC | 3–5 days |
| G5 | escan from a test IOCTL (no WiFiCx yet) | BSS list matches nearby APs | 1 week |
| G6 | WiFiCx adapter: open, create port, WDI scan | `netsh wlan show networks` | 3–4 weeks |
| G7 | WPA2-PSK connect (host 4-way handshake: EAPOL over the data path, key install via WDI sets) + DHCP | ping gateway over Wi-Fi | 3–4 weeks |
| G8 | SSH over Wi-Fi, USB Ethernet still connected, several boots | bench SSH via Wi-Fi | 1 week |
| G9 | WPA3-SAE (host SAE via WDI), PMF, roaming, D3/firmware sleep | WPA3 AP join; 1 h soak | 3–6 weeks |
