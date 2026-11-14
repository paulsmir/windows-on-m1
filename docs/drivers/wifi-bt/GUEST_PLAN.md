# Wi-Fi/BT in the Windows guest — ownership plan after WBT000d (2026-11-14)

Status: plan.  Proven on hardware so far, at the proxy only (EXP2398…EXP2426): the
rail, per-port refclk, PERST# release and LTSSM start train the link, and both
functions enumerate.  Nothing below has run in a guest.

## 0. Hardware facts established (OBSERVED)

| Fact | Evidence |
|---|---|
| Wireless rail = SMC `gP0d` ← 0x800001 (ADT `/amfm function-reg_on`); the module answers by asserting CLKREQ# (GPIO 150 1 → 0) | EXP2414, EXP2417 |
| m1n1 `pcie_init` on t8103 brings up the controller and port registers but not the port refclk, PERST# pin or LTSSM | EXP2417 (link down), m1n1 `src/pcie.c:566-588` (refclk T602X-only) |
| Port refclk sequence on PHY 0x680084000 ACKs at once: LANE_CFG 0x0 → 0xf → 0x60f, PORT_REFCLK 0x100 → 0x101 | EXP2426 `4-refclk.json` |
| After PERST# release + LTSSM start: link up at the first poll, LINKSTS 0x99000001 | EXP2426 `6-link.json` |
| fn0 `14e4:4425` class 0x028000, interrupt pin 1 (INTA); fn1 `14e4:5f69` class 0x028000, pin 2 (INTB).  Both: PM 0x48, MSI 0x58, vendor 0x68, PCIe 0xac | EXP2426 |
| Shared power with the SSD: APCIE and IMX only (live PMGR table); the SSD is ANS (`/arm-io/ans`, gate APCIE_ST), not an APCIE port device | EXP2398 ADT; machine row `power` |

U-11 is closed: the Bluetooth function has a legacy pin, so MSI virtualisation is
not required to start (the Linux driver's MSI-only choice is a driver decision, not a
hardware limit).

## 1. WINDOWS CONTRACT

**Wi-Fi.**  WiFiCx (NetAdapterCx + WDI, KMDF) function driver on
`PCI\VEN_14E4&DEV_4425` (DOC: `km/wificx/1.2/wificx.h`).  This is unchanged from
DESIGN.md §2.

**Bluetooth.**  The BthX extensible transport (DOC: `km/bthxddi.h`).
- Our KMDF bus driver on `PCI\VEN_14E4&DEV_5F69` speaks the BCM4377-family PCIe IPC
  protocol.
- It enumerates a child PDO with compatible ID `MS_BTHX_BTHMINI`.  Microsoft's
  `BthMini` binds to it and exchanges HCI through `IOCTL_BTHX_*`.  The inbox stack
  (bthport, profiles, pairing UI) does the rest.

**PCI.**
- `pci.sys` enumerates through MCFG + a PNP0A08 root with `_OSC`, `_CRS` (bus range,
  memory windows), `_PRT` and a PNP0C02 ECAM claim.
- Devices get line-based interrupts from `_PRT`.  MSI would require a GICv3 ITS or a
  GICv2m MSI frame in the MADT, and the vGIC has neither.
- Without an IOMMU description (no IORT), Windows treats bus addresses as guest
  physical addresses.

## 2. HARDWARE / SOURCE CONTRACT (file:line)

| Item | Source |
|---|---|
| Port bring-up order: APPCLK, PERST# asserted, pwren, refclk, 100 ms, PERST# off, 100 ms, LTSSM, ≤500 ms link | Asahi `pcie-apple.c:604-634, :734, :36` (GPL-2.0, behaviour only) |
| Refclk: CFGACC, REFCLK0/1 REQ+ACK, REFCLKEN, PORT_REFCLK_EN | `pcie-apple.c:508-541` |
| INTx: `PORT_INTSTAT[3:0]`, level, never acked at the port; masks `PORT_INTMSK/SET/CLR` | `pcie-apple.c:66-84, :305-326` |
| RID→SID: `PORT_RID2SID + 4*i` = VALID\|sid<<16\|rid, 64 entries on t8103 | `pcie-apple.c:116-121, :544-555, :172` |
| DART t8103: T8020 type, 32-bit IOVA, SID from `iommu-map 0x100 → dart_0 sid 1` (mask 0xff00 covers fn0 and fn1) | `apple-dart.c:1483, :1585-1590`; `t8103.dtsi` pcie0 iommu-map |
| BT IPC protocol, BAR windows, OTP, firmware .bin + .ptb, calibration | `hci_bcm4377.c` (GPL-2.0-only OR MIT) |
| Wi-Fi msgbuf protocol, OTP, firmware selection, random seed | brcmfmac `pcie.c`, `msgbuf.c`, `commonring.c`, `firmware.c` (ISC) |

Licence status under the 2026-11-14 decision (SPDX checked per file):
- **Permissive** — may be taken with attribution:
  - brcmfmac `pcie.c`, `chip.c`, `firmware.c`, `msgbuf.c`, `commonring.c`,
    `cfg80211.c` (ISC);
  - `hci_bcm4377.c`, `mfd/macsmc.c`, `gpio-macsmc.c`, `macsmc-power.c` (GPL-2.0-only
    OR MIT);
  - the DTS files (GPL-2.0+ OR MIT);
  - asahi-installer (MIT);
  - m1n1 (MIT).
- **GPL-only** — behaviour reference only: `pcie-apple.c` (GPL-2.0), `apple-dart.c`
  (GPL-2.0-only), `pinctrl-apple-gpio.c` (GPL-2.0-only).
- Note: brcmfmac is ISC, not GPL.

## 3. TRANSLATION — ownership

| Concern | m1n1 (EL2), before guest entry and during the guest | Mu / ACPI | Windows drivers |
|---|---|---|---|
| Power | rail via SMC (`pcie_wlan_rail_on`, session kept, never quiesced); APCIE/IMX/APCIE_GP on for the guest lifetime (S2 spec §D) | none | D0/D3hot inside the device only |
| Link | `pcie_init` with `WIFI_PCIE_LINK` in the wireless launch profile (refclk, PERST#, LTSSM); `hv_init` must not call `pcie_shutdown` in that profile | none | never touches the root port |
| Config space | real ECAM 0x690000000 behind a trap: bus 0 shows only the root port (writes ≥ 0x40 dropped); bus 1 passed through; the emulated NVMe leaves this window (D-2) | MCFG + PCI0 `_CRS` bus 0–1, PNP0C02 ECAM claim | standard config access via pci.sys |
| BARs | none (or pre-assign, see U-13) | `_CRS` memory windows: 64-bit prefetchable 0x6a0000000 (512 MB, identity); 32-bit 0xc0000000 → 0x6c0000000 only if `TranslationOffset` works (U-5) | MmMapIoSpaceEx of translated BARs |
| Interrupts | route AIC 695 (port 0, level) to one level vSPI; `PORT_INTMSK` = everything masked except INTx A and B | `_PRT`: device 0 INTA and INTB → the same GSIV, level, shared | WDF interrupt, shared level, ISR checks its own device status |
| DMA | program RID2SID (bus 1 → SID 1) and `dart-apcie0` with a fixed IOVA window mapped onto a guest DMA carve-out (IPA→PA view, the xHCI pattern in `hv_vgic.c:93-131`); nothing else mapped; DART faults counted, never injected | reserve the carve-out (absent from the UEFI memory map given to Windows); pass base/size/IOVA to the drivers by `_DSD` on the function nodes (`_ADR 0x0000/0x0001` under the root port) | allocate rings and buffers only inside the carve-out (bounce copies); no WDF DMA enabler on these functions |
| Firmware | none | none | load staged files (`C:\ProgramData\AppleBcm\firmware\`), verify the manifest |
| Per-machine data | read ADT: antenna SKU, MACs, calibration | publish in `_DSD` (D-3) | read `_DSD` |
| Recovery | port-only PERST#/rail service; no controller reset or PMGR change while the guest runs | none | PCIe FLR of their own function, firmware reload |

Why DMA isolation needs the carve-out:
- T8020 DART input is 32-bit (`apple-dart.c:1483`).
- Guest IPA ≠ PA (`hv_vgic.c:107-114`).
- Windows has no DART driver.

So the hypervisor must own the translation.  A fixed window is both the 32-bit
constraint and the isolation boundary: a misbehaving chip reaches only its
carve-out.  The alternative — mapping all of low guest RAM as for xHCI — is
simpler but gives no isolation from the guest's own memory; it is listed as a
fallback, not the plan.

SSD:
- The SSD is ANS (`nvme@27bcc0000`, gates ANS2 + APCIE_ST), not a device on APCIE
  port 0.
- Writes that touch controller state shared with it happen only inside `pcie_init`,
  before guest entry: PMGR enable of `/arm-io/apcie`, controller tunables, controller
  PHY.
- `pcie_wlan.c` itself writes only:
  - SMC key `gP0d`;
  - the port-0 PHY (0x680084000, per-port: `rc + 0x84000 + 0x4000*port`);
  - port-0 registers (0x681000080, 0x681000810);
  - the PERST# GPIO register.
- None of these is a controller-level block.

## 4. WHAT IS STILL UNKNOWN

| Id | Unknown | Settled by |
|---|---|---|
| U-5 | Windows ARM64 handling of `_CRS` memory `TranslationOffset` | Microsoft documentation; else BARs only in the 64-bit identity window |
| U-12 | Can a completion timeout on port 0 stall the APCIE fabric the SSD hangs off? | G2 with SSD I/O while the function is held in PERST# |
| U-13 | BAR sizes and types of fn0/fn1 (BAR0/BAR2 64-bit? prefetchable?) | read-only BAR read at G1; sizing writes at G1b (config space only) |
| U-14 | Does `pcie_init` disturb an SSD that m1n1 already brought up in the same boot? | G2 SSD throughput check |
| U-15 | Reserved-RAM mapping attributes for the carve-out under Windows (cached + `_CCA`) | G3 |
| U-16 | BT IPC over INTx (the protocol is written for MSI in Linux) | B1 |

## 5. PORTABILITY

- No machine data in code:
  - rail, PERST# pin, port index and register bases come from the ADT (`/amfm`, bridge
    `function-perst`, `/arm-io/apcie` reg[]);
  - chip constants come from `drivers/wireless/common/bcm_chips.c`;
  - machine cross-checks come from `config/wireless-machines.json`.
- `pcie_wlan.c` runs only on T81XX-type APCIE (t8103/t6000/t8112).  T602X already
  does the port refclk in m1n1 and has its own PERST register (`pcie.c:566-592`).
  Its rail/PERST#/LTSSM steps are the same calls keyed by the ADT, to be checked when
  a t602x machine joins.
- `/amfm` is Apple's wireless-manager node.  On a machine without it, the rail is
  not touched (fail closed) and that machine needs a row-specific rail backend.
- DART: T8020 (32-bit IOVA) today; T8110/T6000 DARTs (wider IOVA) use the same
  window interface.

## 6. Checkpoints, in order (each the smallest falsifiable step)

| # | Step | Needs | Pass | Recovery |
|---|---|---|---|---|
| G1 | m1n1 `WIFI_PCIE_LINK=1` chainloaded at the proxy; unchanged `wbt000_apcie_probe.py` (its `P_PCIE_INIT` now trains the link) | the flag build | TTY `pcie-wlan: port 0 link up`; probe verdict `BOTH_FUNCTIONS` | proxy reboot |
| G1b | same + read-only BAR read and config-space BAR sizing of fn0/fn1 | probe extension | BAR sizes recorded (U-13) | proxy reboot |
| G2 | **guest boot**, wireless launch profile: flag `pcie_init` in the launch path, no `pcie_shutdown`, ECAM trap with bus 1 passthrough, emulated NVMe off, Mu PCI0 real segment | m1n1 S2 A1/A3/A4, Mu B1/B5 | `pnputil` lists `PCI\VEN_14E4&DEV_4425` and `DEV_5F69` (Code 28) with BARs in the windows; SSD throughput, GPU, USB Ethernet unchanged | ANS recovery profile |
| G3 | INTx route + RID2SID + DART window + Mu carve-out/`_DSD`; probe driver reads the chip ID through BAR0 | S2 A5–A7, B2–B4 | `ChipId 0x4378`, stepping B1; no DART fault in the m1n1 log | pnputil rollback |
| G4 | Wi-Fi firmware boot into the carve-out, INTx doorbells | WLAN bus layer | firmware version iovar answered | function reset; reboot |
| G5 | WiFiCx scan → G6 WPA2 association + DHCP + SSH over Wi-Fi with USB Ethernet still connected | WiFiCx driver | as DESIGN §7 M4–M5 | uninstall |
| B1 | BT IPC bring-up over INTx, HCI Reset | BT bus driver | Command Complete | uninstall |
| B2 | BthMini binds; discovery | BthX | Bluetooth radio in Settings | uninstall |

## 7. G2 design (2026-11-14, architect's placement adopted)

Bench evidence (EXP2429 full.log):
- UEFI's `NvmExpressDriverBindingStart` binds the emulated NVMe 00:00.0 at segment 0
  (lines 1705-1772).
- The boot image is loaded from `PciRoot(0x0)/Pci(0x0,0x0)/NVMe(0x1,…)/HD(5,GPT,…)`
  (line 1902).
- Only after that does `HV ANS direct handoff` release ANS (line 1929).
- So the emulator is the UEFI boot disk and stays exactly as it is.

Placement:

| Segment | Guest IPA ECAM | Buses | Backing | ACPI |
|---|---|---|---|---|
| 0 | 0x690000000 (unchanged) | 0-0 | m1n1 emulated NVMe (hv_pci.c) | MCFG entry 0, DSDT PCI0 (unchanged) |
| 1 | 0xbfe00000 (new) | 0-1 | real APCIE ECAM 0x690000000 through hv_apcie_ecam.c (the filter translates IPA → PA) | MCFG entry 1, SSDT PCI1 (`_SEG 1`), RES1 claim |

BAR MMIO:
- The real root port decodes bus addresses in its 32-bit non-prefetchable window
  (ADT ranges 0x02000000: bus 0xc0000000 → CPU 0x6c0000000).
- The guest gets guest IPA = bus address 0xc0000000…0xc0ffffff (16 MiB).  G1b needs
  12.1 MiB naturally aligned: 8 MiB, 4 MiB, 64 KiB, 32 KiB.
- m1n1 stage 2 maps that range pass-through, with no trap, onto CPU 0x6c0000000.
- ACPI therefore declares the window with `_TRA = 0`, the plain host-bridge case.  U-5
  (Windows ARM64 handling of `TranslationOffset`) is removed by construction rather
  than decided.
- Nothing else lives in that guest range: guest low RAM is 0x100000–0x40000000; the
  brokers are at 0x3000xxxxx; the emulator ECAM and BARs at 0x690000000 and
  0x400000000; GIC at 0xf00000000.  The proxyclient refuses an overlap with the
  emulator, low RAM or the emulator's BAR window.

Why Windows sees two segments:
- MCFG carries one allocation structure per segment, each with its segment group
  number and bus range.
- Each PNP0A08 names its segment with `_SEG` and its start bus with `_BBN`, and its
  `_CRS` bus range matches the MCFG entry.
- pci.sys pairs PCI0 with entry 0 (segment 0, bus 0) and PCI1 with entry 1
  (segment 1, buses 0–1).

Implementation status:
- m1n1 `wifi/g2-ecam` (ad86ba5c): image `2a67ed6c`, default build = `a6916e26`.
- Mu `wifi/pci1-segment` (7a51120e): FD `90b80bce`, default build = MUANSCPPC002
  `ce17dea8`.  Both ACPI files are generated from `config/wireless-machines.json`
  `guest_pci_segment`; DSDT is untouched (independent of the KBDL profile).
- U-14 is checked first by `tools/wifi_bt/wbt_ans_order.py` (proxy-only, read-only).
