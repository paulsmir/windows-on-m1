# J313 Wi-Fi and Bluetooth under Windows — scope and architecture

Status 2026-11-12: **design + offline first-milestone tooling only.  Nothing in this
document has run on hardware.**  Hardware work on new drivers starts only after the
GPU result is within 5 % of macOS (user rule; the GPU architect session announces it).

Evidence labels used below: **OBSERVED** (reproducible observation on a machine),
**SOURCE** (current source in a named file), **DOC** (official documentation/headers),
**HYPOTHESIS** (explicitly unverified; each has a checkpoint that settles it).

## 0. Sources inspected

| Source | What it settled |
|---|---|
| `m1n1_windows/src/pcie.c` (MIT) | APCIE RC/PHY/port bring-up sequence, fuse copy, tunables, PERST release, link-up polling, `pcie_shutdown()` |
| `m1n1_windows/src/hv.c:181` | `hv_init()` calls `pcie_shutdown()` — every guest launch today starts with the PCIe ports in reset |
| `m1n1_windows/src/hv_pci.c`, `hv_autonomous_runtime.c:444`, `hv_autonomous_layout.generated.h:53` | the guest's only PCI segment is an **emulated** QEMU-NVMe at ECAM `0x690000000` — the real APCIE ECAM address |
| `m1n1_windows/src/hv_vgic.c:93-131` | precedent: m1n1 programs `dart-usb1` with a static guest-IPA→PA view (32-bit IOVA, high-RAM aliases) before xHCI DMA |
| `m1n1_windows/src/kboot.c:734-1013` | ADT → FDT for Linux: `/chosen mac-address-wifi0/bluetooth0` (BT byte-swapped), `/arm-io/wlan wifi-antenna-sku-info` bytes 8..15 = antenna SKU, `wifi-calibration-msf`, `/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}` |
| `m1n1_windows/src/dcp.c:767-785`, `smc.c` | precedent: m1n1 drives an SMC GPIO power rail (`smc_write_u32(gpio_key, 0x800001)`) from an ADT `function-*` reference |
| Asahi `arch/arm64/boot/dts/apple/t8103.dtsi:1666-1790`, `t8103-jxxx.dtsi:217-234`, `t8103-j313.dts:52-58` (local copy) | PCIe node, DARTs, IRQs, windows, port00 children `pci14e4,4425`@`0,0` and `pci14e4,5f69`@`0,1`, `pwren-gpios = <&smc_gpio 13>`, PERST `pinctrl_ap 152`, board type `apple,shikoku` |
| Mu `AppleSiliconPciPlatformDxe` (+ header; Asahi-derived, GPL-2.0 portion) | APCIE port register map: `PORT_INTSTAT 0x100` (INTx = bits 0..3, link up/down 12/14), `PORT_INTMSK/SET/CLR 0x104/0x108/0x10c`, `PORT_MSICFG 0x124`, `PORT_RID2SID 0x828`, `PORT_PERST 0x814`; driver is **not** in the J313 FDF and has no `pwren` handling |
| Mu `MacBookAirMid2020Pkg/AcpiTables/{DSDT.asl,DSDTAnsDirect.asl,MCFG.aslc}` (branch `feature/j313-mu-gpu-ans-direct`) | `PCI0` (PNP0A08, bus 0..0, 512 MB window at `0x400000000`, `_PRT` dev0 INTA→GSIV 64) and MCFG at `0x690000000` are present in **every** J313 profile including ANS-DIRECT; Mu has no ADT access (`SmbiosInfoDxe` "TODO: add ADT") |
| Linux brcmfmac (local copy in a 4.9 Android tree, ISC licence) `firmware.c`, `pcie.c`, `chip.c`, `include/chipcommon.h`, `soc.h` | NVRAM text→image contract, BAR0 backplane window (cfg `0x80`, 4 KiB), `SI_ENUM_BASE 0x18000000`, chip-ID layout, msgbuf/commonring/flowring protocol structure.  **This copy predates BCM4378 and all Apple additions** |
| macOS `/usr/share/firmware/{wifi,bluetooth}` on the host Mac (macOS 27.0.1, 26A434) — names and NVRAM format only, nothing copied into the repo | file grammar, symlink aliasing, J313 board set; see §6 |
| macOS 15.7.8 J313 kernelcache (local, `.local/reference/macos-kernelcache-j313-15.7.8`) | contains `com.apple.driver.AppleBCMWLANCoreV3`, `AppleConvergedIPCOLYBTControl`, `AppleBluetoothModule`, `IOPCIFamily` for later behaviour RE (not yet analysed) |
| WDK/SDK 26100 headers (local `.local/reference/winsdk26100/km`): `wificx/1.2/wificx.h`, `wditypes.hpp`, `dot11wificxintf.h`, `netcx/`, `bthxddi.h` | WiFiCx device/adapter model (`WIFI_DEVICE_CONFIG{WdiVersion, SendCommand, CreateAdapter}`), WDI message inventory (23 TASK / 35 SET / 8 GET / 51 INDICATION ids), BthX transport DDI (`IOCTL_BTHX_{GET,SET}_VERSION/QUERY_CAPABILITIES/WRITE_HCI/READ_HCI`) |

Downloaded 2026-11-12 with the user's permission (read-only reference copies under
`/Volumes/pwdev/public_windows/.local/reference/asahi-wireless/`, never copied into the
repository):

| Source | What it settled |
|---|---|
| Asahi `linux@6ba0637d` `drivers/pci/controller/pcie-apple.c` (GPL-2.0) | INTx are **level** and are never acked at the port (only non-INTx bits are W1C in `PORT_INTSTAT`); masking is `PORT_INTMSK` set/clear; RID→SID table of 64 entries at `PORT_RID2SID + 4*i`, `VALID | sid<<16 | rid`; `pwren` (100 ms) before PERST release, then 100 ms, then `PORT_STATUS` ready; a port whose link is already up is not re-initialised |
| same, `drivers/iommu/apple-dart.c` | T8020-type DART (t8103): input address width 32 bits, output 36 |
| same, `brcm80211/brcmfmac` (ISC) | enumeration base `0x18000000` for every device (`brcmf_chip_enum_base`); BCM4378 rev 0..3 → `4378B1` ("revision ID 3"), rev ≥ 5 → `4378B3`; TCM RAM base `0x352000`; OTP in the GCI core at `0x1120`, `0x170` words, record `0x15` (SYS_VENDOR) with tags `M`/`V`/`m`; Apple firmware needs a 256-byte random seed rTLV (`0xfeedc0de`) below NVRAM; MSI if available, else the legacy line; after boot `clmload`, `txcapload`, `calload` (ADT `wifi-calibration-msf`) and `cur_etheraddr` iovars; Apple name chain `board-M-V-m-A`, `board-M-V-m`, `board-M-V`, `board-M`, `board-A`, `board` |
| same, `drivers/bluetooth/hci_bcm4377.c` (GPL-2.0 OR MIT) | BCM4378 BT: BAR0 windows `0x18002000`/`0x1810a000`/core2 `0x18107000`, OTP at BAR0 `0x4120`, DMA mask `0xfffffe00` (32-bit), function reset, firmware `.bin` then `.ptb` (sent in 0xcf-byte HCI chunks) and Taurus calibration (0xe6-byte chunks); **interrupts: `pci_alloc_irq_vectors(..., PCI_IRQ_MSI)` — MSI only, no legacy fallback**; no dependency on the Wi-Fi function |
| asahi-installer `e93743d5` `asahi_firmware/wifi.py`, `bluetooth.py` (MIT) | macOS→Linux renaming; identical leaves are pruned upward, so Linux's fallback chain only ever reaches content-identical files; NVRAM keys are whitespace-stripped (`key =value` occurs in real shikoku NVRAM); BT vendors AMKOR/MUR/USI/GEN, `.bin`+`.ptb`, `_DEV` skipped |

Still missing: Microsoft WiFiCx/BthX samples, KMDF headers, and a live J313 ADT dump of
`/arm-io/apcie*`, `/arm-io/dart-apcie*`, `/arm-io/wlan`, `/arm-io/bluetooth`.

## 1. Inventory: what the repository has today

- **No wireless work exists.** `git log --all` has no commit mentioning wifi, wlan,
  bcm, brcm or bluetooth; no ADT capture in `tests/fixtures`, `config/` or
  `investigation/artifacts` contains the `wlan`, `bluetooth` or `apcie` nodes.
- **PCIe host:** m1n1 can bring the real APCIE up (`pcie_init`, used by kboot and the
  `P_PCIE_INIT` proxy op) but **shuts it down before every guest** (`hv_init`).  The
  guest's PCI0/MCFG describe one bus at the real ECAM address, and m1n1 traps that
  window to emulate an NVMe controller (`hv_pci.c`, stage `HV_AUTONOMOUS_STAGE_PCI_NVME`).
- **What Windows sees for the wireless chip today: nothing.** The real port is in reset
  and the ECAM is emulated, so `PCI\VEN_14E4&DEV_4425/5F69` cannot enumerate.
- **DMA:** precedent for m1n1-owned static DART views (xHCI).  No DART for APCIE is
  touched by m1n1 in the guest path.
- **Interrupts:** m1n1 routes reviewed AIC lines to vSPIs (AGX, AppleInput, emulated
  NVMe INTx).  No APCIE route.  The vGIC has no ITS/MSI frame, so guest MSI is not
  available.
- **Per-machine data (MACs, calibration, antenna SKU):** m1n1 already parses them for
  Linux; nothing carries them to Mu/ACPI/Windows.

## 2. WINDOWS CONTRACT

**Wi-Fi.** New Windows 11 Wi-Fi drivers use **WiFiCx** (NetAdapterCx + WDI), KMDF.
`WifiDeviceInitConfig` → `WifiDeviceInitialize(WIFI_DEVICE_CONFIG{WdiVersion,
SendCommand, CreateAdapter})`; control is WDI TLV messages delivered to
`EvtWifiDeviceSendCommand` and completed with `WifiRequestComplete`; unsolicited events
go up with `WifiDeviceReceiveIndication`; the data path is NetAdapterCx packet/fragment
rings (`netcx/`), with `WifiAdapterInitAddTxDemux` for per-peer/WMM queues
(DOC: `wificx/1.2/wificx.h`).  WDI is a full-MAC model: the device does scanning,
association, and (optionally) the 4-way handshake; Windows' WLAN service owns profiles,
the supplicant and SAE unless the driver offloads them.  Station mode that can join a
WPA2-Personal network minimally needs (from the WDI id inventory, to be confirmed
against the WiFiCx sample before M4): device capabilities, `WDI_TASK_OPEN/CLOSE`,
`WDI_TASK_CREATE_PORT`, `WDI_TASK_SCAN` + `WDI_INDICATION_BSS_ENTRY_LIST`,
`WDI_TASK_CONNECT` + association indications, `WDI_SET_ADD_CIPHER_KEYS` /
`DELETE_CIPHER_KEYS`, `WDI_TASK_DISCONNECT`, link-state and statistics indications,
EAPOL frames through the data path, `WDI_TASK_DOT11_RESET`, and the country/regulatory
`WDI_SET_*` used by the WLAN service.  WPA3-Personal adds host SAE (driver transmits/
receives SAE auth frames, `WDI_INDICATION_SAE_AUTH_PARAMS_NEEDED` family) or an offload;
PMF (802.11w) is mandatory for WPA3.  Power: `D0Entry/D0Exit`, NetAdapter power
offloads and wake sources are optional for connectivity but required for Modern
Standby quality.

**Bluetooth.** Windows has no inbox transport for a PCIe Bluetooth function.  The
supported route is the **Bluetooth extensible transport (BthX)**: a vendor transport
bus driver owns the hardware and enumerates a child PDO for Microsoft's `BthMini`
(compatible ID `MS_BTHX_BTHMINI`), which talks HCI to it through
`IOCTL_BTHX_GET_VERSION/SET_VERSION/QUERY_CAPABILITIES/WRITE_HCI/READ_HCI` with
`BTHX_HCI_READ_WRITE_CONTEXT{DataLen, Type, Data}` (DOC: `km/bthxddi.h`).  Windows
then runs the full host stack (bthport, profiles, pairing UI) unchanged.

**PCI.** `pci.sys` needs a PNP0A08 root with `_OSC`, an MCFG ECAM range claimed by a
PNP0C02, `_CRS` bus range and memory windows, and `_PRT` (or MSI) for interrupts
(SOURCE: the existing PCI0 comments record each of these as hardware-learned
requirements).  A function driver receives translated BARs and an interrupt resource;
DMA addresses come from a WDF DMA enabler and are guest IPAs, because the guest has no
IOMMU description.

**What cannot be reused from Linux structure:** cfg80211/mac80211/nl80211 glue
(`cfg80211.c` ~5 k lines in the old tree), netdev/NAPI, Linux firmware loader and
request_firmware fallback naming, bcm47xx NVRAM, Linux IRQ-domain/MSI and the
pcie-apple irqchip, the hci_bcm4377 hci_dev glue.  Reusable as *behaviour*: the
PCIe bus/backplane protocol, firmware download and boot handshake, msgbuf rings and
flowrings, fwil iovar/event formats, OTP parsing, the BT IPC ring protocol.  No code is
copied (brcmfmac is ISC and could be reviewed for reuse later; hci_bcm4377 and
pcie-apple are GPL-2.0 and cannot be).

## 3. HARDWARE / ASAHI CONTRACT

| Item | Value | Evidence |
|---|---|---|
| Chip | Broadcom BCM4378, combo Wi-Fi + BT on one PCIe device | SOURCE t8103-jxxx.dtsi; OBSERVED macOS dir `C-4378__s-B1` holds the only `shikoku` files |
| Wi-Fi function | `14e4:4425`, bus 1 dev 0 fn 0 behind root port 0 | SOURCE dtsi `wifi@0,0` `reg = <0x10000 ...>`; NVRAM `devid=0x4425` (OBSERVED) |
| BT function | `14e4:5f69`, bus 1 dev 0 fn 1 | SOURCE dtsi `bluetooth@0,1` |
| Board | `shikoku` (`brcm,board-type = "apple,shikoku"`) | SOURCE t8103-j313.dts |
| Chip revision dir | macOS 27.0.1 ships `shikoku` only under `C-4378__s-B1` | OBSERVED host Mac dry run (§6) |
| APCIE ECAM / RC / port0 | `0x690000000` (16 MB) / `0x680000000` / `0x681000000` | SOURCE dtsi `reg`; m1n1 pcie.c ADT index table |
| Bus range | 0..3; port00 bus 1 | SOURCE dtsi |
| Memory windows | 64-bit pref `0x6a0000000` +512 MB (identity); 32-bit non-pref PCI `0xc0000000` → CPU `0x6c0000000` +1 GB (**translated**) | SOURCE dtsi `ranges` |
| IRQs | port0 `AIC 695`, port1 698, port2 701 (level); DART0 `AIC 696`; MSI `AIC 704..735` edge via the APCIE MSI block | SOURCE dtsi |
| INTx | per-port `PORT_INTSTAT[3:0]`, masks at `0x104/0x108/0x10c`, chained under the port IRQ | SOURCE Mu header (Asahi-derived) |
| DART | `pcie0_dart_0` @ `0x681008000`, `iommu-map 0x100 → dart_0 sid 1` (bus 1 → SID 1); RID→SID programmed through `PORT_RID2SID 0x828` | SOURCE dtsi + Mu header |
| Port power | `pwren-gpios = <&smc_gpio 13>` (SMC GPIO); PERST# `pinctrl_ap 152` and/or `PORT_PERST 0x814` | SOURCE dtsi; m1n1 releases only the port register PERST |
| Per-machine data | `/chosen mac-address-wifi0`, `mac-address-bluetooth0` (byte-reversed for BT), `/arm-io/wlan wifi-antenna-sku-info[8..15]`, `wifi-calibration-msf`, `/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}` | SOURCE m1n1 kboot.c |
| Wi-Fi firmware set | per board: `<board>[-<ant>].trx` (firmware), `.clmb` (CLM regulatory blob, `BLOB` header), `.txcb` (TX-cap blob, `BLOB` header), `P-<board>[-<ant>]_M-<module>_V-<vendor>__m-<ver>.txt` (NVRAM) | OBSERVED |
| Firmware selection inputs | board (platform), antenna SKU (ADT), module/vendor/version (GCI OTP record 0x15) | SOURCE brcmfmac `brcmf_pcie_read_otp`, m1n1 kboot.c |
| BT firmware | `BCM4378B1_<ver>_PCIE_macOS_Shikoku_OS_<MUR|USI>_<date>.bin` + `BCM4378B1_FinalV0_PCIE_macOS_Shikoku_OS_<MUR|USI>_K_R_<date>.ptb`; vendor from the BT function's OTP | OBSERVED; SOURCE hci_bcm4377 |
| Wi-Fi host protocol | brcmfmac PCIe "msgbuf": BAR0 backplane window + BAR2 TCM, firmware to TCM at `0x352000`, random seed + NVRAM at the top of RAM, ARM core released, shared-area handshake, H2D/D2H common rings + per-flow TX rings, mailbox doorbell interrupts; CLM/txcap/calibration as iovars after boot | SOURCE Asahi brcmfmac |
| BT host protocol | hci_bcm4377: function reset, BAR0/BAR2 windows, OTP, firmware DMA'd from a host window, RTI handshake, context + transfer/completion rings in host memory, then HCI with vendor commands for PTB and calibration; **MSI only** | SOURCE hci_bcm4377.c |

What **m1n1** does today: optional `pcie_init()` (power domain, tunables, PHY clocks,
fuses, PERST release, link up, speed/width) for Linux; it does not drive `pwren`;
`hv_init` undoes it.  What **Asahi Linux** does additionally: `pcie-apple` re-runs the
port bring-up including `pwren`, programs RID2SID and the MSI block, exposes INTx as an
irqchip; `apple-dart` maps per-device IOVAs; brcmfmac reads OTP, builds firmware names
from board/module/vendor/version/antenna, uploads trx+NVRAM+CLM+txcap and the ADT
calibration, then runs msgbuf; hci_bcm4377 loads `brcmbt4378b1-*` firmware and the
Taurus calibration.

## 4. TRANSLATION

### 4.1 Split and order (decision)

**Two Windows drivers, one shared static library, one platform change set.**

- `AppleBcmWlan.sys` — WiFiCx/NetAdapterCx driver for `PCI\VEN_14E4&DEV_4425`.
- `AppleBcmBt.sys` — BthX transport bus driver for `PCI\VEN_14E4&DEV_5F69`.
- `drivers/wireless/common` — firmware name grammar, selection, NVRAM image, chip-ID,
  manifest reader, firmware-file loader (kernel side at M3).  Portable C, host-tested.

Why two: the functions are separate PCI functions with separate BARs, separate
firmware, separate IPC protocols and **different Windows class models** (Net vs.
Bluetooth); a single driver would have to be a bus driver over both functions for no
gain and would couple Wi-Fi recovery to BT.  What is shared is the platform (port
power, PERST, DART, INTx routing, ECAM exposure — owned by m1n1/Mu, not by either
driver) and the firmware staging.  One coupling to resolve: both functions share
one port, one PERST and one power rail, so function-level reset is the only reset a
driver may perform on its own (§4.3).

**Order: platform first, then Wi-Fi, then Bluetooth.**  Platform work gates both.
Wi-Fi first because the msgbuf protocol has a local primary source (old brcmfmac),
it is the user-visible feature, and the BT protocol source is not yet local.  BT can
start in parallel once M1 holds, because its driver is independent.

### 4.2 Ownership table

| Concern | m1n1 (EL2) | Mu / ACPI | Windows driver |
|---|---|---|---|
| Initialization | port0 power domain, tunables, PHY, `pwren` (SMC GPIO, dcp.c precedent), PERST release, link up, RID2SID for bus 1, INTx mask setup; **not** shut down by `hv_init` in the wireless profile | PCI0 describes the real segment: bus 0..1, windows, `_PRT`, `_DSD` per-function data | chip bring-up: backplane, firmware download, boot handshake |
| Runtime | traps ECAM: passes bus-1 config through, filters root-port DWC space (`>= 0x700`) and hides ports 1/2 | none | rings, commands, data path |
| Interrupts | AIC 695 → one level vSPI; INTx status mirrored from `PORT_INTSTAT[3:0]` | `_PRT` maps fn0 INTA / fn1 INT? to that GSIV | WDF interrupt, device-level mailbox ack |
| DMA | `dart-apcie0` programmed with the guest IPA→PA view (xHCI pattern) before the driver enables bus mastering | `_CCA` | WDF DMA enabler, 32-bit addressing profile (DART input space is 32-bit on t8103 — SOURCE hv_vgic.c comment for t8103 DART) |
| Power | port stays powered for the boot; D3cold/`pwren` off deferred (needs a guest→EL2 or SMC path) | `_PRW`/`_PR0` deferred | D0/D3hot per function, firmware sleep |
| Recovery | port re-train / PERST pulse on request (later) | none | function reset + firmware reload; whole-chip reset needs EL2 |
| Per-machine data | reads ADT (MACs, antenna SKU, calibration) and publishes it to the guest (open decision D-3) | exposes it as `_DSD` on the function nodes | reads it; never hard-codes it |

### 4.3 Differences to resolve

1. **ECAM collision.** The emulated NVMe sits at the real ECAM address.  The wireless
   profile needs that window for the real RC.  Options: (a) drop the emulated NVMe in
   the ANS-DIRECT profile (AppleAns binds `APPL0003`, not PCI) if WBT001-pre confirms
   nothing binds to it; (b) move it to its own segment/ECAM IPA.  Decision belongs to
   the m1n1/Mu owner; (a) is smaller if valid.
2. **Translated non-prefetchable window.** BARs that are 64-bit non-prefetchable must
   live in the bridge's 32-bit window, which on APCIE is translated (PCI `0xc0000000`
   ↔ CPU `0x6c0000000`).  Windows ARM64 support for an ACPI `_CRS` memory
   `TranslationOffset` is **unknown** (U-5).  Fallback: m1n1 traps BAR writes and
   applies the offset, or Mu assigns BARs and Windows keeps them.
3. **No MSI — blocks Bluetooth, not Wi-Fi.** Asahi uses APCIE MSIs; Windows on this
   vGIC has none.  brcmfmac falls back to the legacy line, so Wi-Fi can start on INTx
   (level, mirrored in `PORT_INTSTAT[3:0]`, m1n1 forwards it as a level vSPI and
   masks/unmasks with `PORT_INTMSK`).  hci_bcm4377 requests **MSI only**; whether the
   BT function even has an interrupt pin is unknown (U-11).  If it has none, Bluetooth
   needs MSI virtualisation in m1n1: a GICv2m-style MSI frame in the vGIC (MADT "GIC
   MSI Frame") whose doorbell writes m1n1 traps through the device's MSI capability
   (ECAM trap) and redirects to the APCIE MSI block, with AIC `704+n` forwarded as the
   frame's SPI.  That is an m1n1 feature of its own (estimate +3–5 weeks).
4. **IOMMU ownership.** Linux owns the DART per device; Windows cannot (it sees IPAs,
   not PAs, and has no DART driver), so EL2 owns it statically, like xHCI.
5. **Firmware location.** Linux reads `/lib/firmware`; Windows cannot read APFS.  The
   firmware is staged into the guest by a host tool (§6) and read by the driver from a
   fixed directory; it is never in the signed package.
6. **Per-machine data path.** Linux gets it in the FDT from m1n1; Mu has no ADT access
   today.  Needs a new m1n1→guest channel (D-3).

## 5. WHAT IS STILL UNKNOWN

| Id | Unknown | Settled by |
|---|---|---|
| U-1 | Live J313 ADT of `/arm-io/apcie`, `pci-bridge0`, `dart-apcie0`, `wlan`, `bluetooth` (incl. the `pwren` function reference name) | WBT000 (proxy, read-only) |
| U-2 | Whether the WLAN rail is on at iBoot hand-off, i.e. whether `pcie_init()` alone links up to bus 1 | WBT000 |
| U-3 | Whether anything in Windows binds the emulated NVMe in the ANS-DIRECT profile | WBT001-pre (guest read-only query) |
| U-4 | Chip-ID word on the J313 (source says enumeration base `0x18000000`, rev 3 = B1) | WBT002 (probe receipt) |
| U-5 | Windows ARM64 handling of `_CRS` memory `TranslationOffset` | Microsoft documentation read before M1; else WBT001 |
| U-6 | ~~INTx semantics~~ settled by pcie-apple.c: level, no port ack.  Still open: fn0 interrupt pin value | WBT000 (config read at `0x3d`) |
| U-7 | ~~Apple deltas~~ settled by brcmfmac (OTP, TCM base, seed, upload order).  Still open: whether the J313 firmware also wants a `.sig` (none exists for 4378 on macOS 27) | WBT003 |
| U-8 | ~~BT protocol and names~~ settled by hci_bcm4377.c | — |
| U-9 | ~~DART input width~~ settled: 32 bits (apple-dart.c T8020) | — |
| U-11 | Whether the BT function (fn1) has a legacy interrupt pin, i.e. whether Bluetooth needs MSI virtualisation | WBT000 (config read at `0x3d` of fn1, MSI capability list) |
| U-10 | Runtime power: who toggles `pwren` for D3cold under Windows | after M5 |

## 6. Firmware on the user's macOS volume (legal acquisition)

The firmware is Apple's, licensed with the user's macOS on the user's Mac.  The design
never downloads or redistributes it: `tools/wifi_bt/macos_firmware_extract.py` copies,
on the user's own machine, the files for one board from a macOS system volume the user
owns into a staging directory **outside** the repository (it refuses an output path
inside the git worktree), with a SHA-256 manifest.  The staged directory is then copied
into the Windows guest (`C:\ProgramData\AppleBcm\firmware\`, see `BUILD.md`), the
same machine and owner.  The signed driver package contains no firmware.

OBSERVED on the host Mac (macOS 27.0.1, `--volume / --dry-run`, nothing copied): 62
Wi-Fi/BT `.bin` files (64 with the BT `.ptb`) for `shikoku`/4378 — 45 NVRAM, 5 each of trx/clmb/txcb (antenna variants
`ID`, `X0`, `X2`, `X3` + generic), 2 BT files (`MUR`, `USI`).  `shikoku.trx` is a
symlink to `honshu.trx`; antenna variants are symlinks to the generic files; the
stager dereferences them inside the chip directory only.  The **preferred source is
the J313's own macOS** (same model, its own install); the host Mac's copy is a
fallback that needs the user's explicit choice (D-1).

Selection policy (implemented in `bcm_fw.c`, fail closed): firmware/CLM/txcap prefer
`<board>-<antenna>`, else `<board>`; NVRAM must match board+module+vendor+version
exactly, antenna-specific first, else generic; no fallback across module, vendor or
version.  This equals Asahi's outcome: brcmfmac walks `board-M-V-m-A … board`, but
asahi-installer only creates the less specific names by pruning content-identical
leaves, so Linux never loads a different NVRAM than the exact one.  BT: chip+rev+board
exact, OTP vendor first, then `GEN` (hci_bcm4377 tries `<board>-<vendor>` then
`<board>`), highest dotted version wins, ambiguous non-dotted tags fail closed.  The
macOS 27.0.1 dry run now stages 64 files (adds the two Shikoku `.ptb`).  The NVRAM
image builder strips whitespace before `=` (real file: `slice/1/olpc_thresh2g =32`);
all 45 shikoku NVRAM files match the installer's output entry for entry (OBSERVED,
checked locally, nothing stored).

## 7. Milestones and falsifiable checkpoints

Every hardware step needs its own preregistered EXPERIMENTS entry; BEFORE texts for
the first three are in `BEFORE_EXPERIMENTS.md`.

| M | Goal | Smallest checkpoint | Recovery |
|---|---|---|---|
| M0 | Facts | WBT000: at `Running proxy`, ADT dump of the five nodes, `pcie_init()`, read bus-1 vendor/device of fn0/fn1 and `PORT_LINKSTS`; then `pcie_shutdown()` | power-cycle to proxy; nothing persistent written |
| M1 | Windows enumerates both functions | Device Manager / `pnputil /enum-devices` shows `PCI\VEN_14E4&DEV_4425` and `DEV_5F69` with BARs assigned, Code 28 | previous m1n1 + Mu artifacts (ordinary ANS recovery profile) |
| M2 | Identify the chip from Windows | WBT002: `AppleBcmProbe` receipt `ProbeStatus=1`, `ChipId=0x4378`, `ChipRev` recorded | `pnputil /delete-driver` of the probe; device returns to Code 28 |
| M3 | Wi-Fi firmware boots | OTP read → selection receipt; TCM download; shared-area handshake within 2 s; firmware version string via one iovar | function reset; else reboot to M2 profile |
| M4 | Scan | WiFiCx adapter up, `netsh wlan show networks` lists SSIDs | uninstall WLAN driver |
| M5 | Associate (open, then WPA2-PSK) + DHCP | `ping` the gateway over Wi-Fi with Ethernet/USB unplugged | same |
| M6 | WPA3-SAE + PMF, roaming, power | join a WPA3-only AP; 1 h soak | same |
| B1 | BT firmware boots | IPC context up, HCI Reset → Command Complete | uninstall BT driver |
| B2 | BthMini binds | Bluetooth radio in Settings, discovery lists a device | same |
| B3 | Pair + HID/A2DP | pair a mouse; audio is a stretch (SCO/A2DP) | same |

## 8. Effort (honest, one engineer, no hardware surprises counted twice)

| Layer | Estimate |
|---|---|
| m1n1: wireless profile (keep port0 up, pwren, ECAM trap/filter, INTx reflection, DART view, NVMe relocation) | 3–6 weeks |
| Mu/ACPI: real PCI0 segment, windows, `_PRT`, `_DSD` data channel | 1–2 weeks (+ D-3 channel 1–2 weeks) |
| WLAN bus layer (backplane, OTP, TCM download, boot handshake, msgbuf rings, flowrings, interrupts) | 5–8 weeks |
| WLAN fwil (iovars, events) | 2–3 weeks |
| WiFiCx/WDI station (capabilities, scan, connect, keys, data path, disconnect, roaming indications) | 8–14 weeks |
| WPA3/SAE + PMF | 2–4 weeks |
| Regulatory/CLM, txcap, country | 1–2 weeks |
| Power (D3, firmware sleep, Modern Standby) | 3–6 weeks |
| BT IPC transport | 3–6 weeks |
| m1n1 MSI virtualisation (only if fn1 has no INTx pin, U-11) | +3–5 weeks |
| BthX bus driver + BthMini integration | 2–3 weeks |
| **Total to "WPA2 Wi-Fi works"** | **≈ 5–8 months** |
| **+ usable Bluetooth** | **+ 2–3 months** |

## 9. Delivered offline (this branch)

- `drivers/wireless/common/bcm_fw.{h,c}` — macOS firmware-name grammar, Wi-Fi/BT
  selection, NVRAM text→image (brcmfmac contract), dotted-version compare.
- `drivers/wireless/common/bcm_chip.h` + `bcm_chips.c` — versioned chip table
  (BCM4378/4387/4388), lookups by chip ID and PCI device, stepping map, chip-ID check.
- `config/wireless-machines.json` — per-machine table (J313 row only).
- `drivers/wireless/common/tests/` — ASan/UBSan host tests, grammar dump harness.
- Portability guards in `tests/test_wifi_bt_firmware.py` (§10).
- `tools/wifi_bt/macos_firmware_extract.py` — stager with manifest, symlink
  containment, repository refusal.
- `tests/test_wifi_bt_firmware.py` — synthetic-tree tests; C/Python grammar agreement.
- `drivers/wireless/windows/probe/` — M2 KMDF probe + INF + vcxproj (**not built**,
  no KMDF headers locally) and `BUILD.md`.
- No m1n1 or Mu change: the M1 platform change depends on U-1..U-3 and D-2.

## 10. PORTABILITY (M2, M3, M4, M5 machines)

Operator requirement 2026-11-13: a later port must cost a table row, at most one
backend.  How this design meets it:

**Three places hold everything machine- or chip-specific; driver logic holds none.**

| Layer | Holds | Adding a machine |
|---|---|---|
| `drivers/wireless/common/bcm_chips.c` (`BCM_CHIP_TABLE_VERSION` 1) | per chip: chip ID, Wi-Fi/BT PCI device IDs, enumeration base, TCM RAM base, OTP core/offset/size, BT BAR windows and OTP offset, revision→stepping masks | nothing if the chip is already there (4378, 4387, 4388 are) |
| `config/wireless-machines.json` (`apple-wireless-machines/1`) | per machine: board name, chip, APCIE controller/port/bus/functions, port IRQ, MSI range, `pwren`/PERST, BAR windows, DART node/SID/input width, ADT property names for antenna SKU, calibration, MACs | one row, from the Apple DT/ADT and the Asahi DTS |
| Generated ACPI (Mu) and m1n1's ADT reader | runtime copies of the machine row for Windows: PCI segment, `_PRT`, `_DSD` (board, antenna SKU, calibration, MACs) | generated from the row, no hand edits |

Rules enforced by tests (`tests/test_wifi_bt_firmware.py`): no `j313`/`t8103`/`shikoku`
and no chip or PCI-ID literal in `drivers/wireless/**/*.c|h` outside `bcm_chips.c`;
the probe INF lists exactly the table's Wi-Fi device IDs; every machine row names a
chip the C table knows; the stager takes `--machine <row>` and refuses unvalidated
rows.  The probe looks the chip up by PCI device ID and writes `ChipTableVersion`.

**Interfaces a new machine may need a backend for** (each is a small interface so a
new SoC adds one implementation, not edits across the driver):

1. *Port bring-up* (m1n1): APCIE type — t8103/t600x/t8112 vs. t602x register sets
   already differ in m1n1 `pcie.c` (`regs_t8xxx_t600x` / `regs_t602x`); the wireless
   profile calls that existing per-type code, keyed by ADT `compatible`.
2. *Power rail* (m1n1): `pwren` kind from the machine row (`smc_gpio` today; a GPIO
   or PMU kind is a second backend).
3. *DART view* (m1n1): T8020-type DART (32-bit IOVA) today; T8110/T6000 DARTs with
   wider IOVA are a second backend of the same "guest IPA→PA view" interface.
4. *MSI delivery* (m1n1): needed for Bluetooth on every chip (hci_bcm4377 is MSI-only);
   the AIC MSI range comes from the machine row.
5. *Chip protocol* (drivers): msgbuf Wi-Fi and the hci_bcm4377 IPC are common to
   4378/4387/4388; per-chip differences are table fields.  Known exceptions already
   modelled as data: 4388's BT `bar2_offset`, 4387's PCIe config bit-19 quirk (to be
   added as a flag when the BT driver is written), firmware `.sig` files where macOS
   ships them.

**Machines visible in the Asahi DTS (unvalidated candidates for rows):**

| SoC family | Boards (board type) | Wi-Fi device → chip |
|---|---|---|
| t8103 (M1) | j274 atlantisb, j293 honshu, j313 shikoku, j456 capri, j457 santorini | 4425 → 4378 |
| t600x (M1 Pro/Max/Ultra) | j314 maldives, j316 madagascar, j375 okinawa | 4433 → 4387 |
| t602x (M2 Pro/Max/Ultra) | j414 tokara, j416 amami, j474 tasmania, j475 canary, j180 sumatra | 4434 → 4388 (j414/j416); j474/j475 inherit j375's node (check overrides) |
| t8112 (M2) | j413 hokkaido, j415 snake, j473 miyake, j493 kyushu | not found by a `pci14e4` search in the DTS; read the DTS before adding rows |
| t603x (M3 Pro/Max) | j514 texa, j516 jura | 4433 per DTS (check) |
| t8122 (M3) | j433 azores, j434 iona, j504 tresco, j613 dnieper, j615 tuzla | 4434 → 4388 |
| M4 / M5 | not in this Asahi checkout | unknown; may be a non-Broadcom chip, which would be a new backend behind the same Windows drivers' bus interface |

Each candidate row needs its ADT read (U-1 equivalent) before `validated: true`.

## 12. Active development contract (2026-11-13)

Operator go-ahead via the GPU architect: Wi-Fi first (carry the bench's SSH so the USB
Ethernet adapter can free its Type-C port), Bluetooth after.  The bench stays owned by
the implementer session; this session hands staged steps to the architect.

**Isolation (a Wi-Fi fault must not take the guest down; USB Ethernet stays the
control path until Wi-Fi has carried SSH across several boots):**

- *DMA confinement.* m1n1 maps `dart-apcie0` (SID of bus 1) only onto a dedicated
  guest DMA window — a Mu-reserved region (e.g. 32 MiB, described to the driver as a
  `_CRS` memory resource), not all guest RAM.  The Wi-Fi/BT drivers allocate every
  ring, descriptor and packet buffer inside that window and copy to/from NetAdapter
  buffers.  A misbehaving chip can then corrupt only its own window; a stray DMA
  outside it is a DART fault (AIC 696), which m1n1 logs and counts without injecting
  anything into the guest.  Cost: one copy per packet, acceptable at Wi-Fi rates.
- *Firmware crash.* The firmware's trap indication (D2H mailbox / shared-area trap
  flag, brcmfmac `brcmf_pcie_handle_mb_data`) makes the driver mark the adapter failed,
  report link down to NetAdapter, and run a bounded recovery (function reset + firmware
  reload, at most N per hour); after the limit the adapter stays down.  No bugcheck
  path: all firmware-originated data is length-checked before use.
- *PCIe link drop.* Config/BAR reads return all-ones; every driver read that can see
  all-ones is checked, the driver reports surprise removal (`WdfDeviceSetFailed` with
  `WdfDeviceFailedNoRestart`), and m1n1's port IRQ handler records `PORT_INT_LINK_DOWN`.
  m1n1 never re-trains the link on its own while the guest runs.
- *Guest-side.* Separate driver packages; installing/removing the Wi-Fi driver never
  touches the USB Ethernet stack; Wi-Fi's route metric is set higher than Ethernet's
  until the SSH-over-Wi-Fi checkpoint passes.

**Firmware, NVRAM, calibration, regulatory — where they come from on this machine:**

| Item | Source | Download? |
|---|---|---|
| Wi-Fi firmware `.trx`, CLM `.clmb`, TX-cap `.txcb`, NVRAM `.txt` | macOS system volume on the J313's own disk (`/usr/share/firmware/wifi/C-4378__s-B1/`), staged by `macos_firmware_extract.py --machine j313` while the J313 runs macOS (as asahi-installer does at install time); D-1 fallback: the host Mac's identical macOS copy, only with the operator's explicit choice | none |
| Bluetooth `.bin` + `.ptb` | same volume, `/usr/share/firmware/bluetooth/` | none |
| Wi-Fi calibration (`wifi-calibration-msf`), antenna SKU, BT Taurus calibration, MAC addresses | the J313's ADT, read by m1n1 at boot (machine row `adt` keys), passed to Windows (D-3) | none |
| Regulatory domain | `ccode`/`regrev` in the selected NVRAM plus the board's CLM blob (`clmload`); the driver never sets a country itself and reports the firmware's country to WDI.  World-safe until the firmware's 802.11d logic changes it | none |
| Transmit power | the board's TX-cap blob (`txcapload`) + NVRAM per-antenna-SKU tables + ADT calibration (`calload`); no driver defaults | none |

No file has to be downloaded.  Nothing above enters the repository or the signed
package; the staged directory and its manifest live on the guest at
`C:\ProgramData\AppleBcm\firmware\`.

## 11. Open decisions for the user

- **D-1** Firmware source: the J313's own macOS (preferred; needs the J313 booted into
  macOS once) or the host Mac's copy.
- **D-2** ECAM collision: drop the emulated NVMe in the wireless/ANS-DIRECT profile, or
  move it to its own segment.
- **D-3** Per-machine data channel (MACs/calibration): m1n1 publishes an ADT-derived
  block that Mu turns into `_DSD` (production), versus a host tool writing it into the
  driver's registry key (faster, but a second path).
- ~~D-4~~ granted 2026-11-12; sources in §0.
