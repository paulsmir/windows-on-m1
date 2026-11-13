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
| A1 | `hv_init()` keeps the wireless port up and never calls `pcie_shutdown()` in the wireless profile (section D1); unused ports get a port-only quiesce | `src/hv.c:181`, `src/pcie.c` (add `pcie_port_quiesce(port)`) | `pcie.controller`, `pcie.port` |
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

## D. Power-domain ownership (wireless port vs. SSD)

Reviewer finding 2026-11-13, checked against primary sources:

- Asahi `t8103.dtsi`: the SSD controller `nvme@27bcc0000` uses power domains `ans2` +
  `apcie_st`; `pcie0` and its DARTs use `apcie_gp`.
- Asahi `t8103-pmgr.dtsi`: `apcie_st` ← `apcie`, `ans2`; `apcie_gp` ← `apcie`
  (always-on); `apcie` ← `imx`, `pcie_ref`.
- So `apcie`, `pcie_ref` and `imx` are **shared** by the wireless port and the SSD.

| Domain / block | Needed by | Owner | Rule while a guest runs |
|---|---|---|---|
| `imx`, `pcie_ref`, `apcie` | Wi-Fi port and SSD | m1n1 | on for the whole guest lifetime; never visible to the guest |
| `apcie_gp` | Wi-Fi port, its DARTs | m1n1 | on for the guest lifetime |
| `apcie_st`, `ans2` | SSD | m1n1 brings up, AppleAns runs | on for the guest lifetime |
| APCIE controller blocks: RC, controller PHY / PHY-IP, AXI, fuses, common tunables | all ports; possibly the storage link (`apcie_st` = "APCIE storage", relation to the controller PHY unproven) | m1n1, set once before guest entry | never reset, re-tuned or clock-gated after guest entry |
| Port 0 registers, port PHY, `PORT_PERST`, PERST# pin, `pwren` rail | Wi-Fi chip only | m1n1 | the only things a wireless recovery may toggle |
| Function-level reset of 14e4:4425/5f69 (PCIe FLR in their own config space) | Wi-Fi chip only | Windows drivers | allowed |

What the current m1n1 does:

- `pcie_init()` enables the controller power: `pmgr_adt_power_enable("/arm-io/apcie")`,
  and on t602x only `pmgr_adt_power_disable_index(path, 1)`.
- `pcie_shutdown()` makes **no PMGR call**: it asserts port PERST, gates APPCLK, and
  resets / drops the clock requests of the controller PHY.  That PHY reset is treated
  as touching a shared block.
- `hv_init()` calls `pcie_shutdown()` once, before guest entry.  It is a no-op unless
  `pcie_init()` ran in the same boot.

Required m1n1 rules for the S2 profile:

- **D1. Ordering.**
  - `pcie_init()` for the wireless port runs before guest entry, after which no
    controller-level block is touched again.
  - `pcie_shutdown()` is never called in the wireless profile.  A port-only
    `pcie_port_quiesce()` replaces it where needed: port PERST + APPCLK, no
    controller PHY.
  - Whether `pcie_init()` disturbs an SSD that m1n1 has already brought up is
    unproven.  It must run before any ANS activity in that boot, and the M1
    checkpoint includes SSD I/O.
- **D2. Recovery scope.**
  - The Windows drivers may do PCIe FLR on their own functions.
  - A port-level reset (PERST, `pwren`) is an m1n1 service limited to the port
    registers and the port's own GPIOs.
  - Link retrain, controller reset or any PMGR change while the guest runs is
    forbidden.
- **D3. Guard.**
  - m1n1's PMGR layer gets a guest-lifetime deny set: the row's
    `power.guest_lifetime_on`, resolved to PMGR device IDs at `hv_init`.
  - After guest entry, `pmgr_set_mode`/`pmgr_reset` on any of them returns an
    error and logs.  This also covers the proxy ops `P_PMGR_ADT_POWER_DISABLE` and
    `P_PMGR_RESET`, which a host tool could otherwise send while the guest runs.
  - Needs an m1n1 host test.
- **D4. Static guard (exists).** `tests/test_wifi_bt_power.py` checks the row
  (wireless and storage domain closures, shared set ⊆ guest-lifetime-on, reset scope
  names no PMGR/controller item) and the m1n1 source:
  - `pcie_shutdown()` makes no PMGR call;
  - it is called only from `hv_init` and the proxy;
  - no APCIE/ANS PMGR disable/reset outside `nvme.c`/`pcie.c`.

  It must be extended when D1/D3 land, so that no `pcie_shutdown` is reachable in
  the wireless profile and the deny set is installed.

**What happens to the SSD when the Wi-Fi port faults — required: nothing.**

- *AER / port error interrupts.*
  - `PORT_INTMSK` keeps every non-INTx source masked from the guest.  m1n1 handles
    link-down/error bits by counting and logging only.
  - The ECAM filter drops root-port writes at offset 0x40 and above, so Windows
    cannot enable root-port AER or change DWC settings.
  - No error path resets anything shared.
- *Link down.* The functions read all-ones and the drivers report surprise removal.
  m1n1 does not retrain.  Shared domains and controller blocks stay as they are.
- *Hung config or MMIO access.* Completion timeout is a port interrupt
  (`PORT_INT_CPL_TIMEOUT`, bit 23).  Whether a timed-out non-posted request on
  port 0 can stall the APCIE AXI fabric that `apcie_st` hangs off is **unknown
  (U-12)**.  It is the one open risk to the SSD.  A falsifiable check belongs in
  M1: with the Wi-Fi function held in PERST, read its BAR from the guest while SSD
  I/O runs; expect all-ones (or an m1n1-logged completion timeout) and unchanged
  SSD throughput.
- *DART fault.* `dart-apcie0` is a separate DART (power `apcie_gp`); the SSD has no
  DART (SART on `ans2`), so a wireless DMA fault cannot touch the SSD's translation.

Clocks: the ADT `clock-gates`/`power-gates` of `/arm-io/apcie` and `/arm-io/ans` are
recorded by WBT000 (allowlisted, non-personal).  Any clock gate the two share joins
the guest-lifetime deny set.

## C. Checkpoint M1 (one variable: the wireless profile image)

Expected: `pnputil /enum-devices /connected` lists `PCI\VEN_14E4&DEV_4425` and
`DEV_5F69` (Code 28), the root port is present, BARs fall inside B1 windows, and a
SSD read/write throughput check matches the previous profile (D1, U-12).  USB
Ethernet, SSH, display, ANS boot and the GPU stack are unchanged.  m1n1 log: no ECAM
drops other than the expected DWC-space writes, no DART faults.
Failure: bugcheck, missing functions, or any change in the other functions.
Recovery: the current ANS-DIRECT profile (m1n1 + Mu artifacts recorded before install).
