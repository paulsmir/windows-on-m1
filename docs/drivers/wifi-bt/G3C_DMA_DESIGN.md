# G3c — DMA window for the BCM4378 functions (offline design)

Written 2026-11-15 by the Wi-Fi/BT session.  Offline only; nothing here has run.
Base: G3b-1r (EXP2462) and G3b-2 (EXP2463) PASS on m1n1 `bf15adfb` (7d1549d9).
This note supersedes the G3c paragraph in `G3_DRIVER_PLAN.md` (the carve-out plus
`_DSD` design); the reason is in **Decision** below.

Machine-readable plan: `python3 tools/wifi_bt/g3c_dma_plan.py --machine j313`.
Offline capacity contract: `tests/test_wifi_bt_g3c_capacity.py`.

## Summary

- **Decision: an identity window.**  m1n1 programs `dart-apcie0`, stream 1, so that
  IOVA == guest IPA for exactly the guest RAM that Windows has below 4 GiB.  That RAM
  is the low DRAM window, IPA `0x100000`–`0x40000000`, backed by PA
  `0x8A0100000`–`0x8E0000000`.  Each 16 KiB DART page points at the PA that stage 2
  maps it to.
- **Windows then needs nothing special.**  Both functions use ordinary WDF DMA with
  32-bit addressing.  Windows has no IOMMU here (no IORT can describe a DART), so
  its logical address equals the guest physical address, and that address is the
  IOVA.
- **Bus mastering stays masked until the window exists.**  The ECAM filter already
  has a `mask_bme` switch.  It turns off only after the DART and RID2SID are
  programmed and verified, so a failure leaves today's G3b behaviour.
- **The root port stays m1n1's.**  Windows' writes to the root port's
  PM/MSI/PCIe/AER registers stay dropped.  One consequence must be enforced before
  any DMA: the functions' Max_Payload_Size must not exceed the root port's.
- **What G3c can prove: programming only.**  Without firmware the chip never
  masters, so G3c proves the window is installed and fault-free, and that BME
  reaches the device.  The first real DMA is G4: the firmware reads the shared area
  and the rings.

## Decision: identity window, not carve-out

| | Carve-out + `_DSD` (old plan) | Identity window (this plan) |
|---|---|---|
| Windows DMA path | private: driver maps an IPA range with MmMapIoSpaceEx and hands out IOVAs itself; no WDF DMA enabler | standard: WDF DMA enabler, `NET_ADAPTER_DMA_CAPABILITIES`, common buffers, S/G lists |
| Mu change | reserve memory, publish `_DSD` per function | none for DMA (optional `_DSD` with the window bounds for checking, see TRANSLATION) |
| m1n1 change | DART + RID2SID | DART + RID2SID (same) |
| Precedent on this machine | none | xHCI: `hv_prepare_j313_xhci_darts()` maps the IPA→PA stage-2 view into `dart-usb1`, and USBXHCI runs with AC64 masked (32-bit DMA) on every bench boot (e.g. EXP2462 log: `xHCI DART 32-bit stage-2 view ready`) |
| Bluetooth | needs a second carve-out split | same window (same SID, see ASAHI CONTRACT) |
| Cost | none | 32-bit DMA: Windows bounces buffers above 4 GiB through map registers (TX); RX buffers are allocated below `MaximumPhysicalAddress` |

The identity window is the standard Windows contract, has a working precedent on this
SoC, and needs no firmware change.  A faster 64-bit path (mapping high guest RAM at a
32-bit alias, as the xHCI view does for `0x8_xxxx_xxxx`) needs driver-side address
translation.  It is a later optimisation, only if G7 throughput measurements ask for
it.

## Sources inspected

| Source | What it gives |
|---|---|
| live ADT `.local/wbt000/adt.bin` | `/arm-io/dart-apcie0`: `compatible dart,t8020`, `page-size 0x4000`, `vm-base 0x100000`, `vm-size 0xbfe00000`, `vm-offset 0x800000000`, `interrupts 696`, `dart-tunables-instance-0`, `error-reflector`, child mappers `mapper-apcie0-wlan`/`-bt`; `/arm-io/apcie`: `msi-address 0xfffff000`, `msi-vector-offset 704`, `pci-aer-*`; `/arm-io/apcie/pci-bridge0`: `pci-max-payload-size 0` (128 B), `maximum-link-speed 2`, `pci-l1pm-control`, `function-dart_force_active/request_sid/release_sid/self` |
| Asahi `linux@6ba0637d` `arch/arm64/boot/dts/apple/t8103.dtsi:1856-1910` | `pcie0_dart_0` at 0x681008000, IRQ 696 level, power domain `ps_apcie_gp`; `iommu-map = <0x100 &pcie0_dart_0 1 1>`, `iommu-map-mask = <0xff00>` (all of bus 1 → SID 1); `dma-coherent` |
| Asahi `drivers/iommu/apple-dart.c` | `apple_dart_hw_t8103`: oas 36, `max_sid_count 16`; T8020 TCR bits; `DART_T8020_ERROR` 0x40 layout; MSI doorbell page reserved from IOVA space (`apple_dart_get_resv_regions`) |
| Asahi `drivers/pci/controller/pcie-apple.c:116-121, 544-554, 711-715, 836-861` | RID2SID: `PORT_RID2SID 0x828 + 4*i` = `VALID(31) \| sid<<16 \| rid`, 64 entries on t8103; Linux resets every entry at port setup and writes one per enabled function |
| Asahi brcmfmac `pcie.c:755-790, 1274, 1415, 1567-1584` (ISC) | ASPM cleared around the chip reset and restored afterwards; rings, index buffers and the shared area are coherent DMA allocations |
| Asahi `hci_bcm4377.c:48, 2282` (MIT option) | Bluetooth also does DMA, 32-bit mask |
| m1n1 `src/dart.c` (wifi/integrated 7d1549d9) | `dart_init_adt` (locked detection, stream enable, 4 TTBR L1s), `dart_map` (16 KiB pages, L2 = 2048 PTEs = 32 MiB, `iova >> 36` = TTBR); tables come from the heap |
| m1n1 `src/hv_vgic.c:60-130` | xHCI precedent (stage-2 view → DART) |
| m1n1 `src/heapblock.c` | heap panics when an allocation crosses the guest ceiling |
| m1n1 `src/apcie_ecam_policy.c:41-80` | `mask_bme`; root-port writes ≥ 0x40 dropped; bus-1 writes pass except BME |
| m1n1 `src/hv_irq_routes.h` | dynamic route capacity = owners AGX_G2 9 + input 1 + ANS 1 + APCIE_INTX 1 |
| Mu (EXP2462 log) | low DRAM window `0x100000 + 0x3FF00000` backed by `0x8A0100000`; Windows memory map has no other RAM below 4 GiB |
| `tools/wifi_bt/generate_pci1_acpi.py` | `PCI1._CCA = One`; `_OSC` returns `Arg3` unchanged (grants every requested control) |
| WDK 26100 `km/netcx/kmdf/adapter/2.4/netadapter.h:292-335, 430-590` | `NET_ADAPTER_DMA_CAPABILITIES{DmaEnabler, MaximumPhysicalAddress, CacheEnabled, PreferredNode}`; RX/TX `MappingRequirement = NetMemoryMappingRequirementDmaMapped` |
| EXP2462 `full-after-probe.log` | the exact root-port writes Windows makes and the filter drops (table below) |

## WINDOWS CONTRACT

- **DMA addressing.**  ARM64 Windows supports DMA remapping only through IORT + SMMU.
  An Apple DART cannot be described there, so Windows treats DMA as untranslated:
  - the HAL DMA adapter's logical address == the guest physical address (IPA);
  - a device with `Dma32BitAddresses` (WDF `WdfDmaProfileScatterGather`, or the
    duplex variant) gets addresses below 4 GiB;
  - buffers above that limit are bounced through map registers allocated from low
    memory.
- **NetAdapterCx (WiFiCx sits on it).**
  - `NET_ADAPTER_DMA_CAPABILITIES.MaximumPhysicalAddress` bounds the RX buffers it
    allocates.
  - `NetMemoryMappingRequirementDmaMapped` hands the driver logical addresses for
    TX/RX fragments, already mapped (bounced if needed) through the DMA enabler.
- **Coherency.**  `_CCA 1` on `PCI1` (already present) tells Windows the device is
  cache-coherent, so common buffers are cached and no flushes are issued.  Asahi
  marks the controller `dma-coherent`.
- **Bus mastering.**  pci.sys sets Command.BME (bit 2) when a driver's
  `WdfDmaEnablerCreate` / IoGetDmaAdapter path runs.  It also sets BME on the bridge
  (root port 00:00.0, offset 0x04 < 0x40, which passes) so upstream requests are
  forwarded.  It clears BME on D3 and on removal.
- **Root port.**
  - Because `_OSC` grants native control, pci.sys programs the root port's AER,
    Root Control, PM and PCIe capability registers.  The filter drops all of those
    (reg ≥ 0x40).
  - Windows does not read back what it wrote.  Its MPS choice is applied to the
    function too, and that write is not dropped (bus 1).
- **MSI.**  Windows assigns MSI only when the INF opts in (`MSISupported`) and the
  MADT describes an MSI frame.  Our INFs do not opt in, so both functions stay on
  INTx (GSIV 695).

## ASAHI CONTRACT (behaviour reference; GPL/ISC code is not copied)

- **One DART stream for the whole bus.**  `iommu-map-mask 0xff00` sends RID
  0x100 (Wi-Fi) and 0x101 (BT) to `pcie0_dart_0` SID 1.  Linux puts both functions in
  one IOMMU group, so they share a single address space.
- **RID2SID.**
  - Linux zeroes all 64 port entries at port setup; it does not keep iBoot's state.
  - It then writes one entry per enabled function: `0x80010100`, `0x80010101`.
  - A DMA from an unmapped RID raises `PORT_INT_RID2SID_MAPERR` (bit 22) and is
    not translated through SID 1.
- **DART T8020.**
  - 16 streams; 32-bit input, 36-bit output; 16 KiB pages; 4 TTBRs per stream.
  - The fault IRQ is a level line: AIC 696 for `pcie0_dart_0`.
  - The ERROR register at 0x40 records the stream, the code (NO_PTE/NO_PMD/NO_TTBR,
    read/write fault) and the address (0x50/0x54).
- **MSI doorbell.**
  - The port claims writes to its doorbell page (ADT `msi-address` 0xfffff000)
    before translation.
  - Linux reserves that page in the IOVA space; nothing may be mapped there.
- **Bridge forwarding.**  An upstream request whose address falls inside the root
  port's memory window (bus 0xC0000000–0xC0CFFFFF) is peer-to-peer and never reaches
  the DART.  The IOVA window must avoid it.
- **ASPM.**  brcmfmac clears ASPM in the function's Link Control around the chip
  reset and restores it afterwards.  It relies on the root port being configured
  consistently.

## m1n1 CONTRACT (today, wifi/integrated 7d1549d9)

- Nothing touches `dart-apcie0` or `PORT_RID2SID` today: no hit in `src/pcie.c`,
  `pcie_wlan.c` or `hv_apcie_ecam.c`.  Their contents are whatever iBoot/macOS left
  (U-G3c-1).
- `dart_init_adt(path, 0, sid, false)`:
  - detects a locked DART (CONFIG bit 15) and enables the stream bit;
  - allocates 4 L1 tables (16 KiB each) from the heap, programs the TTBRs and sets
    TCR = translate;
  - `dart_map` then allocates one 16 KiB L2 per 32 MiB of IOVA.
- The heap's ceiling is the guest RAM base.  An allocation that would cross it
  **panics m1n1**.  So the preflight must check headroom before allocating.
- `mask_bme` is a policy field.  The filter rewrites a bus-1 Command write with BME
  cleared while it is true, and counts every masked write.

## TRANSLATION (who owns what)

| Concern | Owner | Mechanism |
|---|---|---|
| DART `dart-apcie0` SID 1 tables, TCR, TTBR, TLB | m1n1 | new `hv_apcie_dma.c` (opt-in, below), tables in the m1n1 heap, installed once before guest entry and kept for the guest's lifetime |
| RID2SID entries for 01:00.0 / 01:00.1 | m1n1 | two writes to free slots of port 0's table, verified by readback |
| IOVA space | m1n1 | identity over the guest layout's low DRAM window only; no other IOVA is valid (DART NO_PTE for everything else) |
| DART faults (AIC 696) | m1n1 | not routed to the guest, not unmasked; m1n1 reads `DART_ERROR` with each APCIE stats line and on a proxy stats call |
| Bus mastering on the functions | Windows, gated by m1n1 | filter passes BME only when the window is ready (`mask_bme = !window_ready`) |
| Bus mastering on the root port | Windows | already passes (reg 0x04) |
| Function MPS/MRRS | Windows, bounded by m1n1 | filter clamps the function's Device Control MPS field (bits 7:5) to the root port's current MPS; ADT `pci-max-payload-size 0` = 128 B is the platform's own limit |
| Root-port PM/MSI/PCIe/AER/LnkCtl2 | m1n1 (writes dropped) | unchanged; optional Mu `_OSC` that keeps AER/PME/capability-structure control in firmware (run G3c-M) |
| DMA buffers, S/G, bounce | Windows HAL + WDF DMA enabler | `WdfDmaProfileScatterGather` (32-bit); `NET_ADAPTER_DMA_CAPABILITIES.MaximumPhysicalAddress` = window end − 1, from the function's `_DSD` |
| Window bounds known to the driver | Mu | optional `_DSD` on `RP00.WLAN`/`RP00.BLTH`: `apple,dma-window-base`, `apple,dma-window-size` (generated from the machine row); the driver fails closed if a logical address falls outside |
| Interrupts | unchanged | INTx GSIV 695 (G3b) |

### Root-port writes Windows makes (EXP2462, all dropped) and the decision for each

Capability offsets are inferred from the written registers: PM 0x40, MSI 0x50,
PCIe 0x70, AER 0x100.  Every write lands on a defined field of those layouts.  G3c-0
confirms the layout by reading the capability list (U-G3c-3).

| Reg | Field | Windows wrote | Decision | Why |
|---|---|---|---|---|
| 0x044 | PMCSR | 0x8 (D0) | keep dropping | m1n1 owns the root port's power; it must stay D0 |
| 0x052 | MSI Message Control | 0x80 (MSI off) | keep dropping | root-port MSI is unused |
| 0x078 | Device Control | 0x17, 0x810, 0x830 (last: MPS 256 B, MRRS 128 B, RO, No Snoop) | keep dropping; **clamp the functions' MPS** | the root port stays at its hardware MPS; the ADT says 128 B; a function at 256 B would send TLPs the port rejects as malformed |
| 0x07a | Device Status | 0xf (W1C) | keep dropping | cosmetic: stale error bits stay set |
| 0x080 | Link Control | 0x0 (×6) | keep dropping | m1n1 trained the link; ASPM on the port stays as is |
| 0x08c | Root Control | 0x10, 0x18 (CRS SV, PME IE) | keep dropping | a root-port PME interrupt would share line 695 |
| 0x098 | Device Control 2 | 0x0 | keep dropping | completion timeout stays at its hardware default |
| 0x0a0 | Link Control 2 | 0x42 (target Gen2) | keep dropping | matches ADT `maximum-link-speed 2` anyway |
| 0x104–0x118 | AER status/mask/severity/control | W1C clears, masks 0 | keep dropping | m1n1 owns error handling |
| 0x12c | Root Error Command | 0x0, then 0x7 | **must stay dropped** | 0x7 enables root-port error interrupts, which would share line 695 (storm risk) |
| 0x130 | Root Error Status | 0x7fffffff (W1C) | keep dropping | as above |

The function's own registers pass unchanged (bus 1), except BME and, after G3c, the
MPS field.  That covers PMCSR at 0x4c, MSI at 0x58, Device Control at 0xb4, Link
Control at 0xbc and Device Control 2 at 0xcc (PCIe cap at 0xac, EXP2426).  G3c-0
records their final values (U-G3c-4).

## Shared tables and resources G3c adds to (offline contract: `tests/test_wifi_bt_g3c_capacity.py`)

| Table / resource | Capacity | Bench owners today | G3c adds | Remaining |
|---|---|---|---|---|
| m1n1 dynamic IRQ route table | 12 in `PCIE_WLAN_LINK` builds (AGX_G2 9 + input 1 + ANS 1 + APCIE_INTX 1) | 12 | **0**: the DART line is polled, not routed | 0 (unchanged; the test asserts AIC 696 is not an owner) |
| Port 0 `PORT_RID2SID` | 64 entries (Asahi t8103) | 0 known; iBoot state unknown (U-G3c-1) | 2 (`0x80010100`, `0x80010101`) | 62 |
| `dart-apcie0` streams | 16 (Asahi `max_sid_count`; m1n1's generic t8020 row says 32) | 0 known (U-G3c-1) | 1 (SID 1; TTBR0 only) | 15 |
| m1n1 heap below the guest ceiling | ceiling = guest RAM base; headroom measured at G3c-0 (U-G3c-2) | AGX, ANS, xHCI DART view (2 × 128 L2 = 4 MiB) | 36 × 16 KiB = 576 KiB nominal, 1.125 MiB worst case (alignment) | preflight refuses below 2 MiB headroom |
| Stage 2 | — | — | nothing (the DART points at PA already mapped to the guest) | — |
| ECAM filter policy | — | `mask_bme = true` | `mask_bme` follows `window_ready`; MPS clamp on bus-1 Device Control | — |
| Proxy ops, wireless block | 0xc40–0xc4f | 0xc40, 0xc41, 0xc42 | 0xc43 `P_HV_APCIE_DMA` | 0xc44–0xc4f (ANS owns 0xc20–0xc22, never reused) |
| Guest low memory (Windows' only RAM < 4 GiB) | 1023 MiB | xHCI 32-bit DMA, Windows' own low allocations | Wi-Fi rings/shared area ~2 MiB, RX pool a few MiB, BT a few hundred KiB, bounce buffers | ample |

## The m1n1 change (to be written after this design is accepted)

`src/hv_apcie_dma.c`, plus a pure planner `src/apcie_dma_window.c` with a host test.
It is built only with `WIFI_PCIE_LINK=1` and runs only on opt-in proxy op 0xc43
(`WOM1_WIFI_PCIE_DMA=1`), issued after the ECAM map and before guest entry.
Steps, each fail-closed (any failure prints one line naming the step and leaves
`mask_bme = true`):

1. **Preconditions:** the port is linked (`pcie_wlan_linked_port() == 0`) and the
   ECAM filter is active.
2. **Plan:** the window is computed from the launch contract's LOW_MEMORY region
   (IPA, PA, size), the same numbers as `g3c_dma_plan.py`.
   - Every 16 KiB page is checked: `hv_ipa_to_pa(ipa) == pa + offset`.  A mismatch
     refuses.
   - The window must not overlap the MSI doorbell page (ADT `msi-address`), the
     root port's window or the guest ECAM.
3. **Capacity:**
   - heap headroom = ceiling − current base must be ≥ 2 MiB, else refuse with
     "heap headroom";
   - two RID2SID slots must have VALID clear, else refuse with "RID2SID full";
   - `dart_init_adt` must not report the DART locked, else refuse with "DART
     locked".
4. **Program:**
   - `dart_init_adt("/arm-io/dart-apcie0", 0, 1, false)`, then `dart_map` over the
     window (runs of contiguous PA), then TLB invalidate;
   - read back TCR(1) == translate, TTBR0(1) valid, `DART_ERROR` == 0;
   - write the two RID2SID entries and read them back.
5. **Arm:** `window_ready = true` makes the filter pass BME.  Print one line:
   `HV: APCIE DMA window ready iova 0x100000..0x40000000 pa 0x8a0100000 l2=32 heap <before>-><after> rid2sid <i>,<j> dart_err 0x0`.

Not done: no DART teardown at guest runtime and no PMGR, PHY or clock writes.  The
window lives until the next m1n1 boot.  A function-level reset or D3 of the function
does not touch the DART.

## WHAT IS STILL UNKNOWN

| ID | Unknown | Resolved by |
|---|---|---|
| U-G3c-1 | `dart-apcie0` state left by iBoot: CONFIG lock, TCR/TTBR of each SID, `ENABLED_STREAMS`, `DART_ERROR`; `PORT_RID2SID[0..63]` contents; `PORT_MSIADDR` | G3c-0 read-only inventory |
| U-G3c-2 | m1n1 heap headroom at the point the window would be built | G3c-0 prints heap base and ceiling |
| U-G3c-3 | root-port capability list (inferred PM 0x40, MSI 0x50, PCIe 0x70, AER 0x100), Device Capabilities (MPS supported) and the hardware Device Control/Link Control values after Windows' dropped writes.  Reading ADT `pci-max-payload-size 0` as 128 B assumes the PCIe MPS encoding (a hypothesis until this read) | G3c-0 snapshot |
| U-G3c-4 | final values of the function's Device Control (MPS/MRRS), Link Control (ASPM), PMCSR and MSI control after Windows' configuration | G3c-0 (probe rev 4 receipt) |
| U-G3c-5 | whether `dart-tunables-instance-0` must be applied (macOS applies ADT tunables; m1n1's DART path and Asahi do not) | G3c-0 reads the tunable registers and compares them with the ADT values |
| U-G3c-6 | meaning of ADT `vm-offset 0x800000000` and `error-reflector` | not needed for an identity window inside `vm-base..vm-size`; recorded only |
| U-G3c-7 | whether an IOVA miss is contained (fault recorded, no SError, no bus hang) | first seen at G4 if firmware misbehaves; no host-only way to make the chip master before firmware |

## PORTABILITY

- **No SoC constant in the code path.**  Window, DART node, SID, RID2SID size, MSI
  doorbell, page size and IAS/OAS come from the ADT (m1n1) and from the machine row
  (`config/wireless-machines.json`, used by the planner and the Mu generator).
- **T8110-style DARTs** (M2 and later: 256 streams, different TCR and ERROR layout)
  are already abstracted by m1n1 `dart.c` params.  Only the ERROR decode in the
  stats line needs a per-type table.
- **T602X RID2SID** sits at a different offset with 512 entries (Asahi
  `PORT_T602X_RID2SID 0x3000`); that is a row field, not code.
- **A layout without a low DRAM window** (all guest RAM above 4 GiB) needs the
  high-alias variant and driver-side translation.  The planner refuses that layout
  today instead of guessing.

## RISK shared-domain teardown

None.
- G3c writes only `dart-apcie0` registers (power domain `apcie_gp`, a wireless
  leaf, on for the guest lifetime) and port-0 RID2SID entries (port 0 block).
- No PMGR, APCIE controller, PHY, IMX or clock write; `pcie_shutdown` is not called.
- SSD state at every G3c step: ANS-DIRECT running, untouched.
- Hazard: an access to the DART while `apcie_gp` is off would SError.  The
  preflight runs only after `pcie_wlan_linked_port() == 0`, which requires the
  powered port.

## ATOMIC CONTRACT

None.  Each piece can be tested on its own:
- the inventory is print-only;
- the window is opt-in (`WOM1_WIFI_PCIE_DMA`);
- the BME gate follows the window;
- the MPS clamp is a filter rule;
- the Mu `_OSC`/`_DSD` changes are a separate image.

## Runs (each changes one variable; to be preregistered by the architect)

All runs use the integration base (see **Integration**).  Rollback for every run:
omit `WOM1_WIFI_PCIE_DMA`, or boot the G3b-2 set (`bf15adfb` + MUWIFI003 + probe
rev 3).

### G3c-0 — read-only inventory (diagnostics only)

- Variable: print-only m1n1 code plus probe rev 4, which adds the function's PCIe
  registers to the receipt.  No register write is added.
- m1n1 prints once at filter init:
  - `dart-apcie0` CONFIG, `ENABLED_STREAMS`, TCR/TTBR0..3 of SID 0..15, ERROR,
    ADDR, and the registers named in `dart-tunables-instance-0` compared with their
    ADT values;
  - `PORT_RID2SID[0..63]` (read only, no 0xbad1d probe write) and `PORT_MSIADDR`;
  - heap base and ceiling.
- m1n1 prints with each stats line: the root port's capability list, DevCap,
  DevCtl, LnkCap, LnkCtl, LnkSta, DevCap2, DevCtl2.
- The probe adds to the receipt: function DevCap, DevCtl, LnkCap, LnkCtl, DevCtl2,
  PMCSR, MSI control.
- PASS: everything prints, the G3b-2 receipt is otherwise identical, no new
  hypervisor message.
- Decides:
  - U-G3c-1..5;
  - whether the MPS clamp is needed (function MPS > root-port MPS);
  - whether the window's RID2SID slots and SID 1 are free.

### G3c-1 — window installed, BME still masked

- Variable: `WOM1_WIFI_PCIE_DMA=1`; `mask_bme` is forced true for this run.
- PASS:
  - the `window ready` line appears with heap after − before ≤ 1.125 MiB;
  - TCR(1) = translate, `DART_ERROR` = 0, RID2SID readback correct;
  - guest boots, G3b-2 receipt identical, perf gate unchanged.
- FAIL: any refusal line (then the guest must still boot with G3b behaviour), SError,
  ANS error.

### G3c-2 — BME gated by the window (and MPS clamp if G3c-0 asks for it)

- Variable: `mask_bme = !window_ready`.  If G3c-0 shows function MPS > root-port
  MPS, the MPS clamp lands first as its own run, G3c-2a.
- PASS:
  - Windows' 0x406 Command write reaches the function (probe readback Command
    bit 2 = 1);
  - `bme_masks` stops increasing after the window is ready;
  - `DART_ERROR` = 0 and no `RID2SID_MAPERR` at 60 s;
  - G3b-2 interrupt criteria still hold (IsrCount 0, no storm).
- What it does not prove: a DMA transfer.  The chip has no running core.

### G3c-M (optional, Mu only) — firmware keeps root-port control

- Variable: `PCI1._OSC` clears CDW3 bits 2 (PME), 3 (AER) and 4 (PCIe capability
  structure).
- PASS: the dropped-write count for the root port falls and the functions still
  start.
- Purpose: Windows' view then matches who actually owns the root port.  Not required
  for G4.

## Integration into the bench m1n1

- **One branch** `wifi/bench-integration` on `gpu/rst2-reset-path` (`ecc084da`, the
  bench a6916e26 source):
  1. merge `wifi/integrated` (b7c1f1e0..7d1549d9);
  2. merge the ANS guard `pcie/shutdown-ans-guard` 97714ab5.  A trial merge on
     2026-11-15 conflicted only in two union hunks: the `src/pcie.c` include list and
     the `tests/run_host_tests.sh` test list.  Nothing semantic.
  3. add G3c commits on top.
- **Per-owner IRQ counts** are already in `hv_irq_routes.h` (7d1549d9).  G3c adds
  no owner.  The host test `hv_irq_routes_wifi_test` covers both registration
  orders.
- **The ANS guard.**
  - It changes the default build: its commit records the default bench-flag build
    as `ee6b4a9e`, deliberately not `a6916e26`.
  - In flag builds it protects the one wireless path that calls `pcie_shutdown()`
    while ANS runs: `hv_init` when the link did not train.
- **Must be re-validated on the merged base:**
  1. Default build (no `WIFI_PCIE_LINK`): a new hash, so one bench boot, the
     post-experiment perf gate and the reset path (RST-2 crash self-return).  It must
     equal `a6916e26` behaviour: in the default path `pcie_initialized` is false and
     the guard returns early.
  2. Flag build: repeat the G3b-1r and G3b-2 criteria (route=1, no ANS rejection,
     receipt, IsrCount 0).
  3. Guard scenario: offline only (`pcie_shutdown_policy_test`).  A hardware
     link-down boot with ANS up is optional and not needed for G3c.
- **Order.**  I-0 (merged default build), then I-1 (merged flag build = G3b-2
  repeat), then G3c-0, G3c-1, G3c-2.  Each is one variable relative to the previous.
