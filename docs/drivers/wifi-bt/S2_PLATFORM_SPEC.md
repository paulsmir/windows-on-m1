# S2 wireless platform profile — m1n1 + Mu specification (not implemented)

Goal (milestone M1): Windows enumerates the machine's wireless PCI functions
(`14e4:4425`, `14e4:5f69` on J313) with Code 28, while USB Ethernet and every other
bench function is unchanged.  Owners: m1n1 (EL2) and Mu/ACPI.  The Windows drivers
do not compensate for anything here.  Prerequisites: WBT000 (link, pins, MSI caps,
ADT `pwren` reference) and WBT001-pre (emulated NVMe usage).  Every machine value
below comes from the machine row (`config/wireless-machines.json`) or the ADT; the
J313 values are shown only as an example.

## A. m1n1

| # | Change | Where | Machine data used |
|---|---|---|---|
| A1 | `hv_init()` keeps the wireless port up: call `pcie_shutdown()` for every controller/port except the row's port when the launch profile declares wireless | `src/hv.c:181`, `src/pcie.c` (add `pcie_shutdown_except(port)`) | `pcie.controller`, `pcie.port` |
| A2 | Power rail before link training if WBT000 shows `LINK_DOWN`: SMC GPIO write following the `dcp.c:767-785` pattern (`smc_write_u32(key, 0x800001)`), then 100 ms (pcie-apple: Tpvperl) | `src/pcie.c` port bring-up | `pcie.pwren` + ADT function reference |
| A3 | ECAM: replace the emulated-NVMe hook on the ECAM window by a filtering hook for bus 0..`bus`. Bus 0: only device `port` is visible.  Type-1 header writes (0x00-0x3f) of the root port pass through, except the bus-number register, whose secondary/subordinate bytes must equal `bus`.  Writes at or above 0x40 are dropped and logged (DWC/vendor space, incl. `0x8bc` RO-WR enable).  Bus `bus`: functions pass through.  Every other BDF reads all-ones | new `src/hv_apcie.c` | `pcie.ecam_base`, `bus`, `port` |
| A4 | Emulated NVMe: per WBT001-pre either not instantiated in the wireless profile (`HV_AUTONOMOUS_STAGE_PCI_NVME` skipped) or moved to its own ECAM IPA/segment | `src/hv_autonomous_runtime.c:444`, layout generator | — |
| A5 | RID→SID: program `PORT_RID2SID + 4*i` = `VALID | sid<<16 | rid` for each function on `bus` (pcie-apple.c `apple_pcie_rid2sid_write`), verify read-back | `src/hv_apcie.c` | `dart.sid`, `bus`, functions |
| A6 | DART: init `dart.node` like `hv_prepare_j313_xhci_darts()`, map **only** the reserved guest DMA window (B3) with the guest IPA→PA view; nothing else is reachable | `src/hv_apcie.c` (reuse `hv_xhci_map_stage2_span` generalised) | `dart.node`, `dart.ias_bits`, window from layout |
| A7 | INTx: register the port IRQ as a level route to one vSPI (`hv_irq_route_register(port_irq, vintid, true)`); at init write `PORT_INTMSK` = all ones except INTx bits [3:0] that the functions use (WBT000 pins); never write `PORT_INTSTAT` for INTx (level, no ack — pcie-apple.c) | `src/hv_apcie.c`, `hv_irq_routes.c` | `pcie.port_irq_aic` |
| A8 | Faults: DART IRQ (`dart.irq_aic`) and `PORT_INT_LINK_DOWN` are handled in m1n1 (count + log), never injected; no link re-train while the guest runs | `src/hv_apcie.c` | `dart.irq_aic` |
| A9 | Launch contract: the profile records port, ECAM policy, DMA window, routes in the existing contract snapshot so preflight can refuse a mismatch | `src/hv_launch_golden_j313.c` pattern | all of the above |

Offline tests that must accompany A3/A5/A7 (m1n1 host-test style): ECAM policy table
(visible BDFs, dropped writes, bus-number clamp), RID2SID word encoding, INTMSK value
from interrupt pins.

## B. Mu / ACPI

| # | Change | Machine data used |
|---|---|---|
| B1 | `PCI0` describes the real segment: `_CRS` bus 0..`bus`, memory windows from `pcie.windows`.  The 32-bit window is translated (PCI `0xc0000000` = CPU `0x6c0000000` on J313).  Whether Windows ARM64 honours a `QWordMemory` `TranslationOffset` is open (DESIGN U-5): resolve it from Microsoft documentation before writing ASL, else use only the 64-bit window and let firmware assign BARs | `pcie.windows` |
| B2 | `_PRT` under the root port for the device bus: fn0 INTA (and fn1's pin from WBT000) → the A7 vSPI GSIV, level/active-high as forwarded by m1n1 | WBT000 pins, A7 vintid |
| B3 | Reserved DMA window (e.g. 32 MiB) carved from guest RAM, absent from the UEFI memory map given to Windows, described to the wireless functions as a `_CRS` memory resource on their `_ADR` nodes (`Device(WLAN){_ADR 0x00000000}`, `Device(BLTH){_ADR 0x00000001}`) | layout generator |
| B4 | `_DSD` on those nodes: board, antenna SKU, and (D-3) calibration and MAC.  The values come from m1n1's ADT read at boot, never from the repository | `adt.*` keys |
| B5 | MCFG and the PNP0C02 ECAM reservation sized to bus 0..`bus` | `pcie.ecam_base`, `bus` |

## C. Checkpoint M1 (one variable: the wireless profile image)

Expected: `pnputil /enum-devices /connected` lists `PCI\VEN_14E4&DEV_4425` and
`DEV_5F69` (Code 28), the root port is present, and BARs fall inside B1 windows.  USB
Ethernet, SSH, display, ANS boot and the GPU stack are unchanged.  m1n1 log: no ECAM
drops other than the expected DWC-space writes, no DART faults.
Failure: bugcheck, missing functions, or any change in the other functions.
Recovery: the current ANS-DIRECT profile (m1n1 + Mu artifacts recorded before install).
