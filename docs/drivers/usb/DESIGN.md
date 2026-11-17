# J313 USB under Windows: audit and design

Status: design + offline implementation, 2026-11-12.  Nothing in this document has
run on hardware.  Owner: USB driver session (`claude/driver-usb-0460ed`).  The
Thunderbolt / external-display session owns DisplayPort alternate mode and USB4 on
the same two ports; the shared parts (CD3217 events, ATC PHY mode) are marked
**[shared with TB/DP]**.

Bases inspected:

| Component | Revision | Notes |
|---|---|---|
| root repo | `6c6567321` (main) | `investigation/`, `config/j313-guest-layout.json` |
| m1n1 | gitlink `882985fb47bc` | `src/hv_vgic.c`, `src/hv_xhci_handoff.c`, `src/usb.c`, `src/tps6598x.c`, `src/dart.c`, `src/hv_autonomous_runtime.c`, `proxyclient/m1n1/hv/__init__.py` |
| Mu | gitlink `4ffc47444fce` | `AppleUsbTypeCBringupDxe`, `AppleDartIoMmuDxe`, `MacBookAirMid2020Pkg/AcpiTables/DSDT.asl` |
| live ADT | `ANSDART001-R3/adt.bin`, SHA-256 `d1d05756…eedfa733` | extracted to `tests/fixtures/j313-usb-contract.json` |
| live trace | `EXP2366-dp1/full-chainload.log` (bench profile, 2026-11) | xHCI capability and DART lines quoted below |
| Asahi Linux | `.local/reference/asahi-linux-asahi` `77cb8f2` | `drivers/usb/dwc3/dwc3-apple.c`, `drivers/phy/apple/atc.c`, `drivers/usb/typec/tipd/{core.c,tps6598x.h}`, `drivers/iommu/apple-dart.c`, `arch/arm64/boot/dts/apple/t8103*.dts*` (read for behaviour only, GPL; no code copied) |
| WDK 26100 | `.local/reference/winsdk26100/km/urs/1.0/*.h`, `km/ucm` | URS / UCM class-extension interfaces |
| Microsoft Learn | pages listed in section 3 | read 2026-11-12 |

---

## 1. Audit of the current USB path

### 1.1 How USB reaches Windows today

```
 port "left-back"  (hpm0, usb-drd0, dart-usb0, atc-phy0)  -> m1n1 proxy + vUART (CDC ACM, device mode)
 port "left-front" (hpm1, usb-drd1, dart-usb1, atc-phy1)  -> Windows (hub, keyboard, mouse, USB Ethernet)
```

1. **m1n1** (`src/usb.c:usb_init`) talks to both CD3217 port controllers over
   `/arm-io/i2c0`, powers them to S0 (`SSPS`), saves and then **masks all their
   interrupts** (`tps6598x_disable_irqs`), and for every port powers the ATC PHY,
   DART and DRD domains and writes the PHY into a fixed USB2-only state
   (`usb_phy_bringup`: `PIPEHANDLER_MUX_CTRL = DUMMY`, DWC3 reset released).  The
   interrupt masks are restored only by `usb_hpm_restore_irqs()` on chainload.
2. The hypervisor deletes the ADT nodes of the proxy port
   (`proxyclient/m1n1/hv/__init__.py:2084`), maps **every `/arm-io` range
   pass-through** to the guest (`__init__.py:1772`; standalone:
   `hv_autonomous_runtime.c:182 map_arm_io_ranges`), and installs one 16 KiB hook on
   the first xHCI page (`hv_vgic.c:216`) that masks `HCCPARAMS1.AC64` and, on the first
   write of a DMA pointer (CRCR/DCBAAP/ERSTBA/ERDP), re-initialises both
   `dart-usb1` instances in translation mode with a static 32-bit view
   (`hv_vgic.c:93`).  AIC 857 (usb-drd1) is routed into the vGIC as a level SPI.
3. **Mu** (`AppleDartIoMmuDxe`) puts every stream of `dart-usb1` into
   **bypass, including the DAPF address filter** (`TCR = BYPASS_DART|BYPASS_DAPF`),
   installs no IOMMU protocol, and (`AppleUsbTypeCBringupDxe`) at EndOfDxe soft-resets
   DWC3 instance 1, writes the Apple CIO registers, selects host mode and registers
   it as a non-discoverable xHCI for the EDK2 `XhciDxe`.
4. **ACPI** (`DSDT.asl:157`) describes `XHC1`, `_HID PNP0D15`, MMIO
   `0x502280000 + 0x100000`, `Interrupt 857 level high`, `_CCA 1`, `_STA 0xF`.
   There is no `_UPC`/`_PLD`, no IORT, no Type-C device, no URS/UCM device.
5. **Windows** binds the inbox `USBXHCI`/`USBHUB3` to `XHC1`.  No project driver
   takes part.

Live values (EXP2366 bench trace): `HCCPARAMS1 0x0238ffcd` (AC64 set in hardware,
xECP = 0x238 dwords = offset 0x8E0), `CAPLENGTH 0x20`, `DBOFF 0x4e0`, `RTSOFF 0x440`;
at route-enable `DCBAAP 0x3ffd9000`, `ERSTBA 0x3ffde000`, `ERDP 0x3ffdd000`; DART
`TCR0/TCR1 = 0x80` (translate enable), view `pages=524160 runs=4`.

### 1.2 Defects

Evidence class: **P** = proven from source and/or live trace; **H** = hypothesis.

| ID | Defect | Evidence | Consequence | Owner layer |
|---|---|---|---|---|
| USB-D1 | Every `/arm-io` MMIO range is identity-mapped into the guest, including both `dart-usb*` register pages, the DWC3 global/Apple registers, the ATC PHY, the pipehandler, `i2c0` (CD3217 bus) and the whole **m1n1 proxy controller `usb-drd0` and its `dart-usb0`**. | P: `hv/__init__.py:1772-1775`, `hv_autonomous_runtime.c:182-201`; only xHCI page 0 is hooked (`hv_vgic.c:221`). | **Security**: any guest kernel code can write `dart-usb1` `TCR = BYPASS_DART|BYPASS_DAPF` (or a TTBR of its own) and then point xHCI DMA at any physical address, including m1n1 code, heap, stage-2 and DART tables (EL2 escape).  The same guest can reprogram the proxy DWC3 and `dart-usb0` (m1n1's own debug link and its DMA into the m1n1 heap), power ATC domains off through PMGR, or talk to the CD3217s (power role, VDMs). | m1n1 (stage-2 ownership) |
| USB-D2 | Nobody handles Type-C events for the guest port.  m1n1 masks all CD3217 interrupts; Mu initialises DWC3 once at EndOfDxe; ACPI exposes a static, always-present `XHC1`; Windows has no URS/UCM. | P (absence): `usb.c:usb_init_i2c`, `AppleUsbTypeCBringupDxe.c:209`, `DSDT.asl:157-177`.  Mechanism: Asahi `dwc3-apple.c` (state documentation) — after the first connect the eUSB2 repeater is reset out of band by the CD3217 on every CC change; xHCI then shows the port in PORTSC but "no interrupt ever comes in"; a full PHY + DWC3 reset is required per cable event. | **Hot-plug**: a device plugged into the running machine is not recognised (user report).  Devices behind an already-attached hub still work because the hub, not the Type-C port, sees them.  Also: unplugging the hub leaves DWC3/PHY in a stale state until reboot. | m1n1 (port/PHY owner) + Windows (role consumer) |
| USB-D3 | `XHC1` describes 1 MiB (`0x502280000–0x50237ffff`) although the ADT xHCI block is `0x11800` and the xHCI registers end below `0xc000`; the window contains the DWC3 globals (`+0xc100`), the Apple vendor block (`+0xcd00`, ADT `reg[2]`, `reg[8]`) and 0xee800 bytes beyond the device. | P: `tests/test_usb_contract.py::test_current_dsdt_window_is_overexposed`. | Security/reliability: the Windows driver stack is told it owns PHY-mode, reset and power registers.  Defence in depth once D1 is fixed. | Mu/ACPI |
| USB-D4 | Mu `AppleDartIoMmuDxe` sets `dart-usb1` to bypass including DAPF and says so ("NOT a secure driver"); its IoMmu Map/Unmap/Allocate are stubs. | P: `AppleDartIoMmuDxe.c:344-348, 470-479`. | During firmware, until the first DMA-pointer write triggers `hv_prepare_j313_xhci_darts()`, the controller can reach all physical memory.  P: m1n1 overrides the bypass before the first DMA pointer reaches xHCI (`hv_vgic.c:145`), so no DMA was observed in bypass; the window still exists and D1 lets the guest re-enter it at any time. | Mu (stop touching DARTs) + m1n1 (own DART from power-on) |
| USB-D5 | The m1n1 DART view maps IOVA `0x40000000–0xffffffff` to IPA `0x840000000–0x8ffffffff` ("high alias") in addition to the LOW alias.  With AC64 masked, a correct guest never names those IOVAs. | P: `hv_vgic.c:98-127`; bench trace `pages=524160 runs=4` = 2 × (4 GiB − 1 MiB); live pointers all < 0x40000000.  `tests/hv_usb_dma_policy_test.c` quantifies the extra exposure (3 GiB on the bench profile whose guest RAM starts at 0x818000000; 2.75 GiB on the standalone layout). | Security (defence in depth): the controller can write 3 GiB of guest RAM that Windows never gave it (GPU/ANS buffers, the framebuffer, page tables).  Does **not** reach EL2 memory: the view is built through `hv_ipa_to_pa`, i.e. only stage-2 RAM. | m1n1 |
| USB-D6 | Mu passes the **result** of the DWC3 init, cast to `NON_DISCOVERABLE_DEVICE_INIT`, as the init callback.  On success that is `NULL` (works); on failure it is `(VOID *)EFI_DEVICE_ERROR`, which `NonDiscoverablePciDeviceIo.c:1801` calls → jump to `0x8000000000000007`. | P: `AppleUsbTypeCBringupDxe.c:166-205, 258-264`. | Reliability: a DWC3 that fails its identity check crashes the firmware instead of being skipped. | Mu (**fixed** on branch, section 6) |
| USB-D7 | DSDT and m1n1 hard-code port 2 (`0x502280000`, AIC 857, `dart-usb1`) while the proxy port is a launch choice (`iodev`).  If m1n1 ever runs its proxy on port 2, Windows is handed m1n1's controller. | P: `DSDT.asl:169`, `hv_vgic.c:47-51,116`; H: today's launchers always use port 1. | Reliability/security hazard. | m1n1 contract (refuse launch) + Mu (generate from ADT) |
| USB-D8 | USB 2.0 only: the PIPE mux is left on the dummy PHY; USB3 needs ATC tunables from the ADT and the full mode switch. | P: `usb.c:usb_phy_bringup`; Asahi `atc.c` header ("without these only USB2 operation is possible"). | Performance (USB Ethernet and disks run at 480 Mb/s). | m1n1 **[shared with TB/DP]** |
| USB-D10 | `tps6598x_command` compares CMD1 with `0x21434d44`, but `i2c_smbus_read32()` assembles bytes little-endian, so the controller's "!CMD" answer reads `0x444d4321` (Linux tipd `INVALID_CMD`); the poll has no bound. | P: m1n1 `src/tps6598x.c:17,64-71`, `src/i2c.c:185`; found by the TB/DP session. | Reliability: an unknown or rejected 4CC (e.g. `SSPS` at boot) hangs m1n1 forever. | m1n1 (**fixed** on branch: `3b446d56`, regression test `tests/tps6598x_cmd_test.c`, RED with the old constant) |
| USB-D11 | The guest has raw access to all 212 AP GPIO pins (whole block granted to AppleInput), although AppleInput uses only pin 195's config word. | P: Mu `J313AppleInput.asl.inc:14-17`, m1n1 `hv_apple_input.c:112`, AppleInput `gpio.c:15-20,37`. | Security: guest can drive power enables, resets and muxes of other SoC devices, and pin 106 (CD3217 interrupt). | m1n1 (filter `8fb7f46a`, section 4.2) |
| USB-D9 | No `_UPC/_PLD`; no D-state description (`_S0W`, `_PR0/_PR3`); controller is never powered down. | P: `DSDT.asl:157-177`. | Power; Windows shows ports as internal/unknown. | Mu/ACPI |

### 1.3 Precise threat statement (what an attacker reaches today)

* **Compromised guest kernel / malicious Windows driver (P).**  Through D1 it can
  (a) set `dart-usb1` streams to bypass and make xHCI DMA to any physical address —
  m1n1 text, heap, stage-2 tables, other guests' memory does not exist but EL2 does,
  so this is a full hypervisor escape; (b) do the same with the m1n1 proxy controller
  (`usb-drd0` + `dart-usb0`), whose rings live in the m1n1 heap; (c) power-gate ATC/DART
  domains via PMGR or send commands to the CD3217s.  This turns "Windows is
  compromised" into "the machine below Windows is compromised", which the
  hypervisor exists to prevent.
* **Malicious USB device on the Windows port (P for the mechanism, H for
  exploitability).**  A USB 2/3 device cannot initiate DMA; xHCI only writes the
  buffers the host driver posted.  Its reach is the Windows USB stack parsers
  (descriptors, HID, NCM/RNDIS, mass storage) and the DWC3 hardware.  If it obtains
  kernel code execution through such a bug, D1 extends that to EL2.  With D1 fixed,
  the same bug ends at the Windows kernel, as on any PC.
* **USB4/Thunderbolt/PCIe tunnelling (H).**  ACIO/APCIE-on-ACIO is not brought up by
  m1n1 or Mu and the CD3217 is never asked to enter TBT/USB4, so no PCIe tunnel exists
  today; a TBT device should see no DMA path.  Not verified on hardware.  Owned by the
  TB/DP session.
* **Apple debug VDMs on the CD3217 (H).**  The CD3217 implements Apple vendor messages
  used by tools such as `macvdmtool` (reboot, debug UART); whether it accepts them in
  this configuration is not established.  Out of this design's reach (port-controller
  firmware), recorded so it is not mistaken for a solved problem.
* **The m1n1 proxy port (P, by design).**  Anyone with a cable on port 1 of a
  debug-profile machine controls EL2.  Production profiles must not start the proxy
  (`hv_autonomous_profile_accept_proxy`); unchanged here.

---

## 2. hardware-ASAHI CONTRACT

All addresses from the live ADT (fixture), cross-checked with Asahi `t8103.dtsi`.

| Item | Port 1 "left-back" (proxy) | Port 2 "left-front" (Windows) | Source |
|---|---|---|---|
| CD3217 (`usbc,cd3217`) on `/arm-io/i2c0` (0x235010000, AIC 627) | addr 0x38 | addr 0x3f | ADT `hpm*/hpm-iic-addr`; Asahi `t8103-jxxx.dtsi` |
| CD3217 interrupt | AP GPIO 106, level low, **shared by both** | same | ADT `hpmBusManager/interrupts`; Asahi `pinctrl_ap 106 IRQ_TYPE_LEVEL_LOW` |
| DWC3 (`usb-drd,t8103`) | 0x382280000 / 0x11800 | 0x502280000 / 0x11800 | ADT reg[0] |
| DWC3 interrupts | AIC 777 (xHCI) … | AIC 857 (xHCI), 858–860, 816 | ADT; Asahi uses 857 |
| DWC3 split | xHCI 0x0000–0xc0ff, DWC3 globals 0xc100, Apple vendor 0xcd00–0xffff | | Asahi `dwc3-core` 0xcd00 + `dwc3-apple` 0x3200; m1n1 `usb_dwc3_regs.h` |
| DART (`dart,t8020`, 2 instances, 16 KiB pages, SIDs mask 0xb) | 0x382f00000, 0x382f80000, AIC 781 | 0x502f00000, 0x502f80000, AIC 861 | ADT; Asahi `iommus = <&dart_0 0>, <&dart_1 1>` |
| DART lock | `CONFIG (0x60) bit 15` — once set, TCR/TTBR are read-only until the domain resets | | Asahi `apple-dart.c`; m1n1 `dart.c:360` |
| ATC PHY | 0x383000000 … | 0x503000000 (core), 0x502a90000 (usb2phy), 0x502a84000 (pipehandler) … | ADT `atc-phy1/reg`; Asahi reg-names |
| Shared windows listed by atc-phy | 0x380000000/16 MiB, 0x23d2bc000 | 0x500000000/16 MiB, 0x23d2bc000 | ADT; overlap PMGR/APCIE → **not** USB-owned |

CD3217 register contract (offsets; m1n1 `tps6598x.c` MIT for the first group, Asahi
tipd for the rest): `CMD1 0x08`, `DATA1 0x09`, `INT_EVENT1 0x14`, `INT_MASK1 0x16`,
`INT_CLEAR1 0x18` (9 bytes each), `STATUS 0x1a`, `SYSTEM_POWER_STATE 0x20`,
`POWER_STATUS 0x3f`, `DATA_STATUS 0x5f`.  Apple interrupt bits: `PLUG_EVENT bit1`,
`STATUS_UPDATE bit8`, `POWER_STATUS_UPDATE bit9`, `DATA_STATUS_UPDATE bit10`; Asahi
enables 1, 9, 10.  `STATUS`: bit0 plug present, bit4 upside-down, bit5 power role,
bit6 data role.  `DATA_STATUS`: bit0 connection, bit4 USB2, bit5 USB3, bit7 USB data
role (set = we are UFP), bit8 DP, bit16 TBT.  Asahi debounces 500 ms.

Sequencing contract (Asahi `dwc3-apple.c`, `atc.c`):

1. Bring-up per cable: CD3217 reports attach → ATC PHY `configure(mode)` (power on
   incl. USB2 PHY; mode USB2/USB3/DP… from DATA_STATUS) → USB2 PHY host mode **while
   DWC3 is still in reset** → DWC3 reset release (pipehandler `AON_GEN`) → DWC3 core
   soft reset + init → Apple CIO registers (0xcd38/0xcd3c/0xcd40) → `PRTCAP = host`,
   `SUSPHY` → (USB3 only: switch PIPE from dummy to USB3) → xHCI start.
2. Teardown per cable or role change: xHCI stopped → `SUSPHY`, DWC3 core exit →
   reset assert (pipehandler `DWC3_RESET_N` clear + `FORCE_CLAMP_EN`, PIPE to dummy,
   USB2 PHY off) → ATC PHY off.  "Nothing may touch xHCI while the PHY changes mode";
   wrong order can require a SoC reset or trip an unidentified watchdog.
3. DART: translation per stream (SID 0 on instance 0, SID 1 on instance 1); bypass is
   supported by T8020 but bypasses the DAPF too.

Quirks: only the first device after DWC3 init produces a port-change interrupt
(eUSB2 repeater, above); some SoCs repeat identical CD321x interrupts (Asahi ignores
same-role calls); M1 is T8103 generation (no `ATCPHY_EVT_USB2_CTL`).

## 3. WINDOWS CONTRACT

Sources: WDK 26100 `km/urs/1.0/UrsDevice.h`, `UrsTypes.h`; Microsoft Learn
`usbcon/usb-dual-role-driver-stack-architecture`,
`usbcon/bring-up-a-usb-type-c-connector-on-a-windows-system`,
`install/using-acpi-to-configure-usb-ports-on-a-computer`,
`bringup/other-acpi-namespace-objects`, `bringup/device-management-namespace-objects`,
`bringup/device-power-management`, `security/.../kernel-dma-protection-for-thunderbolt`,
`pci/enabling-dma-remapping-for-device-drivers`, `pci/dsd-for-pcie-root-ports`.

* **xHCI binding.** `PNP0D10` (with standard debug) / `PNP0D15` (without) select the
  inbox `USBXHCI`.  The current `PNP0D15` choice is correct for DWC3 without DbC.
* **Dual-role / role switch (URS).** The URS client loads on an ACPI parent whose
  `_CRS` holds the controller MMIO; children `_ADR 0` (host, own interrupt) and
  `_ADR 1` (function).  UrsCx enumerates the host child as `URS\<HID>&HOST`; the host
  INF includes/needs the inbox `usbxhci.inf`.  Client interface (header):
  `URS_CONFIG{HostInterfaceType = UrsHostInterfaceTypeXhci,
  EvtUrsFilterRemoveResourceRequirements, EvtUrsSetRole}`,
  `UrsReportHardwareEvent(Device, UrsHardwareEventDetach | PortTypeDfp | PortTypeUfp
  | IdGround | IdFloat)`, `UrsSetHardwareEventSupport(Device, TRUE)`, roles
  `UrsRoleNone/Host/Function`.  On a role change UrsCx "tears down the existing role
  drivers and loads drivers for the new role" (Learn, UCM page).  Supported "starting
  with Windows 10 for desktop editions" (dual-role page; Windows 11 not stated).
* **Type-C connector (UCM).** Optional on desktop ("communication between the class
  extension and the role-switch drivers is optional").  UcmCx clients report
  `UcmConnectorTypeCAttach/Detach`, `DataDirectionChanged`; UcmUcsi is for UCSI
  embedded controllers only — the CD3217 here is behind EL2 and is not UCSI.
* **Ports.** Root hub `_ADR 0` under the controller, one child per port with `_UPC`
  and `_PLD`; Type-C example `_UPC {0x01, 0x09, 0, 0}`; "not connectable but visible"
  is invalid.
* **DMA protection.** Kernel DMA Protection targets PCIe hot-plug (Thunderbolt,
  USB4, CFexpress) and requires a system IOMMU; Learn names only VT-d and AMD-Vi, no
  Arm/DART path; "non-PCI peripherals, such as USB devices, don't perform DMA".
  `ExternalFacingPort`/`DmaProperty` `_DSD` are PCIe root-port properties.  ⇒ Windows
  cannot manage the DART; DMA confinement of the xHCI is an EL2 duty.
* **Power.** `_S0W` 3/4 for runtime idle, `_PR0`/`_PR3` for D0/D3hot; D3cold needs
  platform `_OSC` and driver opt-in.  Not used in the first stages.

## 4. TRANSLATION (ownership)

| Concern | m1n1 (EL2) | Mu / ACPI | Windows |
|---|---|---|---|
| CD3217 (I2C, power state, interrupt masks, events) | **owns**: I2C transport, AP GPIO pin 106 (polling in U1, interrupt AIC 190+group from U1b), reads/clears `INT_EVENT1`, publishes `STATUS/DATA_STATUS/POWER_STATUS` | nothing (no I2C/GPIO description) | port driver consumes mailbox events and owns the policy |
| AP GPIO block (212 pins) | **owns**; filtered guest view: pin 195 config word only | AppleInput `_CRS` unchanged | AppleInput unchanged (through the filter) |
| ATC PHY, pipehandler, USB2 PHY, DWC3 globals/reset, PMGR domains of the ATC/DART/DRD | **owns** (sequencing of section 2) | must not touch | must not touch |
| DART `dart-usb1` | **owns**: translation only, never bypass; strict window; locked | describes nothing (Windows cannot use it) | — |
| xHCI operational registers (`+0x0000–0xbfff`) | maps them only in `HOST_UP`; RAZ/WI hook otherwise | describes exactly this window | `USBXHCI` owns at runtime |
| xHCI interrupt AIC 857 | routes to vGIC SPI 857 | `Interrupt` on the host child | `USBXHCI` |
| Role / hot-plug | state machine `hv_usb_typec.c`, bounded wait for guest release | URS parent `APPL0007` + host child, event interrupt + mailbox page | `AppleUsbRoleSwitch` (UrsCx client) → UrsCx → `USBXHCI` |
| Recovery | forced teardown after timeout; FAULT holds hardware down | — | PnP re-enumeration on the next attach |
| Proxy port | **owns** entirely | absent | absent |

Differences between the expectations:

* Asahi lets the OS driver own CD3217, PHY, DWC3 and DART together; Windows has no
  driver for Apple I2C, ATC PHY or DART and cannot use DART for DMA protection, and
  the hypervisor must not grant the guest those registers (D1).  ⇒ EL2 owns them.
* Windows models a role change as removal of the host child; Asahi models it as
  `dwc3_host_exit` + reset.  Both require the host stack to stop **before** the PHY
  changes; URS gives EL2 a precise "host stack stopped" point (`EvtUrsSetRole(None)`),
  which an ACPI `_STA` surprise-removal would not.
* m1n1 today acts once at boot (USB2 PHY up, interrupts masked); Asahi acts per
  cable event.  ⇒ the m1n1 state machine replaces the one-shot bring-up.
* Mu today configures DWC3 and the DART; in the target Mu only describes.  EDK2
  `XhciDxe` still needs a running controller during boot: m1n1 brings the port up
  before Mu starts (it already powers PHY/DART/DRD there), Mu keeps only the
  non-discoverable registration.

### 4.1 Architect decision 2026-11-12: one port driver per Type-C port

Decision: the end-state owner of a port is **one port driver** (this session's);
USB hot-plug and DisplayPort alternate mode are two consumers of the same event
source; the xHCI function is the port driver's child, not a static ACPI device.

How this design implements it, layer by layer:

* **Windows port driver `AppleTypeCPort.sys`** (KMDF, binds `ACPI\APPL0007`) is the
  single policy owner.  It is a **UrsCx client**: UrsCx is Microsoft's documented
  bus-driver mechanism for exactly this — it enumerates the host child
  `URS\APPL0007&HOST` (inbox `USBXHCI` via `Include/Needs usbxhci.inf`) with
  resources handed down by `EvtUrsFilterRemoveResourceRequirements`, and removes it
  on `UrsReportHardwareEvent(Detach)` before calling `EvtUrsSetRole(None)`.  A
  hand-written child PDO would have to re-implement this resource hand-down
  (memory + interrupt arbitration) for no gain.
* It consumes the CD3217 state from the EL2 mailbox, decides the PHY mode
  (USB2/USB3/DP/USB3+DP + orientation), asks m1n1 for it, and controls the xHCI child
  lifetime around every mode change.  DP alt-mode events go to AppleAgx over the
  private interface the TB/DP session defined (`axd_altmode.h`; see the shared note).
* **m1n1** keeps hardware ownership of the CD3217 I2C bus, the ATC PHY, DWC3 globals
  and DART (section 4 table) and enforces the hardware ordering: a PHY request is
  refused while the xHCI window is guest-visible; the guest's release is bounded by a
  timeout.  Until the port driver registers (Mu, early boot, today's bench) m1n1
  applies the EL2 USB-host policy so the bench keeps its input; registration switches
  the port to guest-managed (`hv_typec_set_guest_managed`, `hv_typec_on_guest_request`,
  m1n1 `aba29628`).

Checked against Microsoft's Type-C model (WDK 26100 `km/ucm/1.0`, Learn UCM/URS
pages): **no contradiction**.  UcmCx 1.0 exports only connector creation,
`TypeCAttach/Detach`, current advertisement, data/power direction, PD state, source
caps and charging state — it has **no alternate-mode interface**, and on desktop
"communication between the class extension and the role-switch drivers is
optional".  So UCM neither owns DP alt mode nor the xHCI lifetime; URS owns the
lifetime, and alt mode is outside the documented model either way (UCSI systems do it
in EC firmware).  A UcmCx client may be added later inside the same driver package for
Settings/charging notifications (`UcmConnectorTypeCAttach` with partner type and
current); whether one WDFDEVICE may be both a UcmCx and a UrsCx client is not
documented, so the plan keeps UCM optional (UNKNOWN 10).

Superseded by TBX alignment v2 (2026-11-12, after the revised D3): the alt-mode policy
(`axd_altmode`) and CD3217 decode (`axd_hpm`) run inside m1n1, extending
`hv_usb_typec`; there is no guest-to-guest GUID interface; the port driver receives
PHY plans in the mailbox (`PHY_PLAN` 0x40, section 5.4).  Historical text of v1:
Interface with the TB/DP session (shared note `tb-extdisplay-usb-coordination.md`,
proposal v1, accepted with one amendment): the port driver exports
`GUID_APPLE_TYPEC_DP_ALTMODE` (IRP_MN_QUERY_INTERFACE, Version 1, Register/Unregister
callback) and delivers `AXD_EVENT`s produced by the TB session's
`AxdHpmDecodeStatus/AxdHpmStatusToEvents` from the mailbox status words, at
PASSIVE_LEVEL, serialized per port, replayed to a late registrant.  Entry ordering:
`DpConfigure`/`Hpd` only after the USB restart in the new PHY mode completed.
Amendment (exit ordering): `DpExit`/`Detach` are delivered first and the callback must
return only after the KMD released crossbar/DPTX; only then does the port driver stop
xHCI and request the new PHY mode.

Answer to TB/DP question U12 (flipped cable on today's USB): today's guest USB is
USB2-only (PIPE on the dummy PHY, `usb.c:usb_phy_bringup`); USB2 D+/D- do not depend
on orientation, so a flipped cable changes nothing today.  Orientation matters from
U6 (USB3) and for DP, where it is part of every `PHY_ON` request (`plan.flipped`).

### 4.2 AP GPIO block (keyboard pin 195 and CD3217 interrupt pin 106)

Facts (live ADT + source):

* `/arm-io/gpio` (AP GPIO, ADT phandle `j` = `hpmBusManager`'s interrupt parent):
  `0x23c100000 + 0x100000`, 212 pins, 7 IRQ groups → **AIC 190–196**.  The keyboard's
  interrupt is **not** here: AppleInput's interrupt pin is nub GPIO pin 13
  (`/arm-io/nub-gpio`, `0x23d1f0000`, groups → AIC 330–336, routed to vINTID 865 by
  `hv_apple_input.c:120`).  In the AP GPIO block AppleInput only reads and
  read-modify-writes the config word of pin 195 (`spi_en`, offset 0x30c) with
  mode = output and the data bit (`drivers/apple-input/windows/src/gpio.c:15-20, :37`,
  `apple_input_hw.c:90-97`).  (The earlier "190–196 vs 330–336" question is resolved:
  they are two different blocks.)
* Owner on the bench today: Windows AppleInput gets the whole AP GPIO block (Mu
  `J313AppleInput.asl.inc:14-17`, m1n1 identity map `hv_apple_input.c:112`,
  `AppleInput device.c:204`).  The guest therefore has raw access to all 212 SoC pins
  (security defect **USB-D11**, below).  Pin 106 is untouched because m1n1 masks all
  CD3217 interrupts.

**Architect decision 2026-11-12 (reverses the earlier GpioClx decision D3):** m1n1 owns
the AP GPIO block; the guest gets a filtered view limited to what AppleInput needs;
everything else is refused and counted; pin 106 belongs to m1n1.  AppleInput is not
rewritten.  The filtered view could later be presented to Windows as a GpioClx
controller if a second Windows consumer ever appears; it is not needed now.

Implementation (m1n1 `8fb7f46a`, `src/hv_apgpio_filter.{c,h}`, test
`tests/hv_apgpio_filter_test.c`): a stage-2 hook over the block passes only aligned
32-bit accesses to the pin-195 config word; writes may change only mode/data and must
leave mode = output; all other offsets read as zero, writes are ignored, refusals are
counted per reason.  `hv_apgpio_hpm_pin_config()` sets pin 106 to input, level-low
IRQ in an EL2-chosen group, or IRQ off.

Conditions of the decision:

* (a) **Pin 106 as the real interrupt source: possible under EL2, with polling only as
  the labelled first stage.**  Why it is possible: the AP GPIO parent interrupts AIC
  190–196 are not routed to the guest today, every physical AIC interrupt is taken by
  m1n1 at EL2 first (it already demultiplexes and routes AIC 330 and 857), and the pin's
  group is a field m1n1 writes itself.  Sequence: pin 106 → level-low IRQ in a group no
  one else uses → AIC `190 + group` handled by EL2: mask the AIC line, defer the I2C work
  to the hypervisor's poll context (I2C is too slow for the handler), read+clear
  `INT_EVENT1` of both CD3217s (the level line deasserts), write-1-clear the pin's bit at
  `0x800 + 0x40*group + 4*(106>>5)`, unmask.  Stage U1 polls (pin 106 IRQ off, 1 Hz I2C
  read; labelled "polling, first stage"); stage U1b switches to the interrupt.  UNKNOWN:
  whether the AP GPIO status bit is level-following or latched (Asahi acks then
  re-reads; the sequence above works for both).
* (b) Trap cost: the keyboard **interrupt acknowledge does not go through this filter**
  (it is on the nub GPIO block), so the per-keystroke cost is zero by construction; the
  filter sees only pin-195 accesses at AppleInput start/reset.  U3 still measures the
  hook count and the trap latency of those accesses, and U3 keeps a keyboard recovery
  artefact (today's m1n1 + FD, which map the block unfiltered).
* (c) AppleInput unchanged: it keeps writing the same register; the filter's accepted
  set is exactly `AiGpioOutputValue()` (tested against a restatement of it).

USB-D11 (P): the guest has raw access to all 212 AP GPIO pins (power enables, resets,
peripheral muxes of other devices) — fixed by the filter above.  Note: the nub GPIO
block (23 pins) holding the keyboard interrupt is equally raw today; same filter
pattern, owner AppleInput/platform (follow-up, not in this plan).

### 4.3 Architect decisions recorded 2026-11-12

1. UrsCx client as the port driver, inbox `usbxhci` on its child: **accepted** (a
   documented Microsoft mechanism over a hand-made bus driver).  UcmCx 1.0 has no
   alternate-mode API (WDK 26100 `km/ucm/1.0/UcmCx.h`, `UcmManager.h`: exports are
   connector create, TypeCAttach/Detach, current advertisement, data/power direction,
   PD state, source caps, charging state).
2. tps6598x fix with regression test (m1n1 `3b446d56`): **accepted**; merges with the
   m1n1 branch when the bench opens for this work.
3. AP GPIO: m1n1 owns the block, filtered guest view (section 4.2).
4. CD3217 I2C transport and the ATC PHY stay in m1n1: **accepted** — m1n1 is the single
   owner of the ATC PHY (DisplayPort needs it too); the PHY-switch refusal while the
   xHCI window is mapped is enforced below the guest.  Windows sees a **versioned
   mailbox** (capability bits, refusal codes, defined state after guest reset) and
   requests PHY modes; until the port driver registers, m1n1 keeps today's USB-host
   policy so the bench keeps its input.

## 5. Target design

1. **Stage-2 ownership (fixes D1).**  m1n1 builds a deny list from the ADT
   (`tools/usb/usb_contract.py deny`, mirrored in C at integration) — DART pages
   of both ports, the whole proxy controller, the guest port's DWC3 global/Apple page,
   ATC PHY/pipehandler/USB2 PHY pages, `i2c0` — and installs RAZ/WI hooks with a
   rate-limited log over them **after** the broad `/arm-io` pass-through.  RAZ/WI (not
   unmapped) so a stray Mu/Windows access is logged instead of faulting the guest.
   Shared PMGR windows stay mapped (a platform-wide PMGR broker is a separate decision
   for the m1n1/platform owner; recorded in section 8).
2. **Strict DART (fixes D4, D5).**  m1n1 initialises `dart-usb1` before Mu starts, in
   translation mode only, with `IOVA == guest IPA` over guest RAM below 4 GiB
   (`hv_usb_dma_strict_plan`; on J313 exactly IPA `0x100000 + 0x3ff00000`), then sets
   `CONFIG.LOCK`.  DART errors (`ERROR 0x40`, `ERROR_ADDR 0x50/0x54`, AIC 861) are logged.
   The existing xHCI page-0 hook validates every DMA pointer write with
   `hv_usb_dma_pointer_allowed` (log-only first, then refuse).
3. **Type-C manager (fixes D2).**  m1n1 `hv_usb_typec.c`: per port, observe-only for
   the proxy port.  Input: GPIO 106 level (read-only poll of the AP GPIO register
   `0x23c100000 + 4*106`, bit 0) and, when asserted, I2C reads of `INT_EVENT1`
   (cleared after reading), `STATUS`, `DATA_STATUS`, `POWER_STATUS`.  Interrupt masks
   are set to Asahi's set (bits 1, 9, 10) instead of all-zero.  Event source (decision 2026-11-12, section 4.2): AP GPIO pin 106 owned by m1n1 —
   polling in the first stage (U1), the pin-106 interrupt (AIC 190+group) from U1b.
   (Superseded: the GpioInt/`SERVICE` variant of the reversed decision D3.)  Output: the ordered
   steps of section 2, executed by a small executor that uses the existing m1n1
   `usb.c`/`usb_dwc3` helpers.  The xHCI window is guest-visible only in `HOST_UP`.
4. **Guest role interface.**  ACPI (generated from the ADT contract):
   ```
   Device(URS1) { _HID "APPL0007"; _CRS { Memory 0x502280000+0xc000 (xHCI),
                   Memory <mailbox page>, Interrupt <virtual SPI, level> }
     Device(USB0) { _ADR 0; _CRS { Interrupt 857 level high }; _CCA 1
       Device(RHUB) { _ADR 0; Device(PRT1) { _ADR 1; _UPC {1, 0x09, 0, 0}; _PLD left-front } } } }
   ```
   Mailbox (16 KiB page trapped by m1n1, little-endian u32 registers):
   `0x00 MAGIC 'USBR'`, `0x04 VERSION 1`, `0x08 PORT_STATE` (0 none, 1 host ready,
   2 unsupported partner, 3 fault), `0x0c EVENT_SEQ` (incremented on every state
   change; the virtual SPI is asserted while `EVENT_SEQ != ACK_SEQ`), `0x10 ACK_SEQ`
   (guest writes), `0x14 GUEST_ROLE` (guest writes 0 none / 1 host after
   `EvtUrsSetRole` returns; writing 0 is the "released" signal), `0x18 FLAGS`
   (bit0 flipped, bit1 USB3).  Windows `AppleTypeCPort.sys` (KMDF + UrsCx, section 4.1):
   in EL2-managed mode, on `HOST ready` → `UrsReportHardwareEvent(PortTypeDfp)`; on `none/unsupported`
   → `UrsReportHardwareEvent(Detach)`; `EvtUrsSetRole(role)` writes `GUEST_ROLE`.
   Guest-managed registers (section 4.1): `0x1c DRIVER_PRESENT` (guest writes 1 to
   take policy, 0 to return it to EL2), `0x20 CD3217_STATUS`, `0x24 CD3217_DATA_STATUS`,
   `0x28 CD3217_POWER_STATUS` (raw, read-only), `0x2c PHY_REQUEST` (bits 2:0 mode
   0 off/1 USB2/2 USB3/3 DP/4 USB3+DP, bit 8 host, bit 9 flipped, bit 31 go),
   `0x30 PHY_RESULT` (0 pending, 1 done, 2 refused-xhci-mapped, 3 refused-teardown,
   4 refused-no-partner, 5 refused-no-usb-path, 6 refused-invalid, 7 failed,
   8 refused-plan-mismatch),
   `0x40 PHY_PLAN` (EL2 writes; the mode the port policy needs, TBX alignment v2):
   bits 2:0 required PHY mode (same encoding as `PHY_REQUEST`: 0 OFF, 1 USB2, 2 USB3,
   3 DP, 4 USB3+DP; a detach plan is `OFF`, `HOST=0`, `SUPERSPEED=0`, reason 3,
   `VALID`; `HV_TYPEC_PHY_OFF` = 0 in `hv_usb_typec.h`), bit 8 `HOST` (a USB host stays on the port), bit 9 `FLIPPED`
   (orientation), bit 10 `SUPERSPEED` (host gets USB3 lanes: 1 for pin D / plain USB3,
   0 for pin C/E where the host stays USB2-only), bits 15:12 reason (0 attach,
   1 DP alt-mode enter/reconfigure, 2 DP exit, 3 detach, 4 boot: executed by m1n1
   before the handoff — `PHY_RESULT` is already `done` for this `PLAN_SEQ` and the
   port driver issues no `PHY_REQUEST`, it only creates its xHCI child), bit 31 `VALID`;
   `0x44 PLAN_SEQ` (incremented with every new plan; also bumps `EVENT_SEQ`);
   `0x48 REQUEST_SEQ` (guest writes the `PLAN_SEQ` it answers before setting
   `PHY_REQUEST.go`).  Guest flow per plan: remove the xHCI child (UsbStop) → write
   `PHY_REQUEST` = plan fields + `REQUEST_SEQ` → wait `PHY_RESULT` → if `HOST`, re-create
   the child (UsbStart).  EL2 refuses a request that differs from the valid plan
   (code 8) and feeds every `PHY_RESULT` back to the alt-mode policy (`AxdEvPhyResult`);
   display actions (crossbar, DPTX) run in EL2 only after a successful result, and on
   exit EL2 finishes the display teardown before it posts the plan.  Examples: pin D
   dock → `USB3_DP | HOST | SUPERSPEED`; pin C/E monitor with a USB2 hub →
   `DP | HOST`; DP-only monitor → `DP` (no HOST); plain USB3 device → `USB3 | HOST |
   SUPERSPEED`.
   `0x38 INT_EVENTS` (Apple INT bits latched by EL2 since the guest's last `ACK_SEQ`),
   `0x3c CAPS` (bit0 guest-managed policy, bit1 USB3, bit2 DP alt mode, bit3 interrupt
   source (0 = EL2 polling)).  Versioning: `VERSION` major/minor; a guest that sees an
   unknown major does not write `DRIVER_PRESENT`.  Defined state after guest reset:
   on any guest reset or PSCI restart m1n1 clears `DRIVER_PRESENT`, returns the port to
   the EL2 policy (xHCI unmapped and torn down first if it was guest-managed), and
   restarts `EVENT_SEQ` at a new epoch value.
   The host child is enumerated only after EL2 reports host-ready, so `USBXHCI` never
   sees a half-initialised controller.
5. **Mu**: stop programming `dart-usb*` (m1n1 owns it), keep the DWC3 registration for
   the boot path, generate `XHC1`/`URS1` from the ADT contract (fixes D3, D7).

## 6. Offline implementation in this change

| Layer | Branch / path | What | Tests |
|---|---|---|---|
| root | this branch: `tools/usb/usb_contract.py`, `tests/fixtures/j313-usb-contract.json`, `tests/test_usb_contract.py` | ADT → USB contract; firmware xHCI window checker (D3 regression); EL2 deny-list generator | 7 tests, `cd tests && python3 -m unittest test_usb_contract` |
| m1n1 | branch `usb/typec-dma-policy` from `882985fb47bc` (in `.local/usb-m1n1`) | `src/hv_usb_typec.{c,h}` (Type-C state machine), `src/hv_usb_dma_policy.{c,h}` (strict DART window, pointer validation, legacy rule for comparison); not yet linked into the hypervisor | `tests/hv_usb_typec_test.c` (10 scenarios incl. the reported replug), `tests/hv_usb_dma_policy_test.c`; `./tests/run_host_tests.sh hv_usb_typec_test hv_usb_dma_policy_test` |
| Mu | branch `usb/xhci-bringup-fix` from `4ffc47444fce` (in `.local/usb-mu`) | D6 fix: init synchronously, register only on success, no callback | not compiled here (no Mu build environment offline) |

m1n1 additionally: `3b446d56` fixes USB-D10 (`src/tps6598x_cmd.{c,h}`,
`tests/tps6598x_cmd_test.c`); `aba29628` adds the guest-managed policy (section 4.1)
with two more scenarios (DP entry/exit restarts xHCI; request validation);
`8fb7f46a` adds the AP GPIO filter (`src/hv_apgpio_filter.{c,h}`,
`tests/hv_apgpio_filter_test.c`, section 4.2).  All new
m1n1 sources pass `clang -target aarch64-none-elf -fsyntax-only -Wall -Werror` with
the m1n1 include flags.

Not implemented yet (needs the builder or the bench): wiring the deny hooks, strict
DART and the Type-C executor into `hv_autonomous_runtime.c`/`hv_vgic.c`; ACPI
`URS1`; the Windows `AppleTypeCPort` driver (KMDF headers are not local).

Build recipe (when allowed):

```
# m1n1 host tests (Mac)
cd m1n1_windows && ./tests/run_host_tests.sh hv_usb_typec_test hv_usb_dma_policy_test hv_xhci_handoff_test
# m1n1 image: the project's normal cross build (build-vgic-and-m1n1.sh) on the
#   usb/typec-dma-policy branch after the integration commit; record SHA-256 + manifest.
# Mu: the project's normal FD build (.local/build-mu-g2-*.sh) on usb/xhci-bringup-fix;
#   record FD SHA-256.  Install = launcher --m1n1/--firmware with the recorded hashes.
# Windows driver (stage U4): pinned WDK26100 on the builder, KMDF + UrsCx, own signer,
#   package with an INF that binds ACPI\APPL0007 (role switch) and URS\APPL0007&HOST
#   (Include/Needs usbxhci.inf).
```

## 7. Staged migration (the bench never loses input or network)

The bench keyboard, mouse and USB Ethernet sit on a hub on port 2; recovery uses the
m1n1 proxy on port 1 (never touched by these stages) and the recorded known-good
m1n1 + Mu pair.  Each stage changes one variable.  No stage runs before the
architect's go (GPU within 5 % of macOS) and a preregistered BEFORE entry.

| Stage | Single change | Smallest falsifiable checkpoint | Recovery |
|---|---|---|---|
| U0 | none (this document, offline code) | host tests green | — |
| U1 | m1n1: **observe-only** — log CD3217 `STATUS/DATA_STATUS/INT_EVENT1` of both ports and DART `ERROR` registers each second; no writes except restoring the interrupt mask set | poll reports the boot-time hub on port 2 (`PLUG_PRESENT`, `DATA_STATUS.USB2`, DFP) once per second with no I2C errors; a replug behind the hub leaves it unchanged; boot, input and SSH identical to the previous bench run (the Type-C replug that reproduces D2 is in U5, because the hub carries input and network) | known-good m1n1; nothing else changed |
| U1b | m1n1: pin 106 as level-low IRQ in its own AP GPIO group, handled at EL2 (replaces polling) | same as U1, plus one EL2 IRQ per CD3217 event and zero IRQs at idle; keyboard vINTID 865 rate unchanged | known-good m1n1 |
| U2 | m1n1: strict DART window (LOW alias only) + pointer validation in **log** mode | boot to desktop with hub; zero "pointer outside window" lines, zero DART faults, SSH + input alive for 30 min | known-good m1n1 |
| U3 | m1n1: RAZ/WI deny hooks over the D1 list + DART lock + AP GPIO filter (section 4.2) | same as U2 plus: from the guest, a read of `0x502f00100` (dart-usb1 TCR0) returns 0 and a write is logged and ignored (one PowerShell `\\.\PhysicalMemory`-free probe via the existing KMD diag IOCTL or KD); USB still works | known-good m1n1 |
| U4 | Windows `AppleTypeCPort` (EL2-managed mode only, `DRIVER_PRESENT` stays 0) + ACPI `URS1` (Mu FD), m1n1 Type-C executor active, **hub left attached during boot** | boot: one attach plan, USBXHCI on `URS\APPL0007&HOST`, input + SSH alive; then plug a stick into port 2 **with the hub removed** is not yet tried | known-good FD + m1n1; PnP removal of the package |
| U5 | hot-plug test (no new code) | at the desktop: unplug the hub from port 2 (input and SSH drop by construction; observation continues through the m1n1 log on the port-1 proxy), plug a USB stick directly, then the hub again; pass = stick enumerates, hub input and SSH return without reboot, 20 cycles, zero forced teardowns | automatic: the next attach rebuilds the controller; if SSH does not return within 60 s, reboot through the proxy into the known-good m1n1 + FD |
| U5b | `DRIVER_PRESENT = 1`: the port driver takes policy (no new hardware path; same steps requested by the guest) | U5 repeated with identical results; EL2 log shows guest requests and zero refusals | write 0 from KD / driver unload returns policy to EL2 |
| U6 | USB3 mode (ATC tunables) **[shared with TB/DP]** | `DATA_STATUS.USB3` partner enumerates at SuperSpeed | U5 artefacts |

## 7a. Correction 2026-11-13 to the audit (USB-D2 evidence)

The audit (section 1.1 item 1, USB-D2) says m1n1 masks all CD3217 interrupts.  That
holds only for the proxy port: `hv_init()` calls `usb_hpm_restore_irqs(0)`
(m1n1 `src/hv.c:190`), which restores the iBoot interrupt masks of every hpm whose
iodev is not in use — i.e. of the guest port's CD3217 (hpm1).  The conclusion of
USB-D2 is unchanged (nobody services those events: no driver reads or clears
`INT_EVENT1`, AP GPIO parents AIC 190–196 are not routed), but the shared level-low
line on AP GPIO 106 is therefore probably held asserted after the first port-2 event
(hypothesis; U1 shows it as latched `INT_EVENT1` bits on hpm1 and none on hpm0).

## 9. Active development (operator go-ahead 2026-11-13, via the architect)

The Type-C port work that the external-display path depends on is now active
development; the bench is still operated only by the implementer session, which
receives staged packages.

State of the branches (2026-11-13):

| Branch | Base | State |
|---|---|---|
| `claude/driver-usb-0460ed` (this repo) | `6c6567321` | design, ADT contract checker + tests, ledger rows; no Windows driver source yet (KMDF headers only on the builder) |
| m1n1 `usb/typec-dma-policy` | `882985fb47bc` | `0f5961c7` Type-C state machine + strict DART policy, `3b446d56` tps6598x fix, `aba29628` guest-managed policy, `8fb7f46a` AP GPIO filter, `8b79a40e` U1 observation (`USB_TYPEC_OBSERVE=1`, default off); host tests green; all USB objects compile in the m1n1 Makefile without warnings; full link needs `cargo` (not on this Mac) |
| Mu `usb/xhci-bringup-fix` | `4ffc47444fce` | `640f981e70` D6 fix, not compiled |

The bench m1n1 is not the gitlink: the implementer rebases these commits onto the m1n1
recorded in the bench manifest (they touch only new files, one line in `hv_tick`, one
helper in `tps6598x.c` and one Makefile flag).

Ordered steps to a working port for the external-display session (each one variable):

| Step | Change | Needs from m1n1 (this session) | Needs from TBX | Checkpoint |
|---|---|---|---|---|
| P1 = U1 run A | observation build `USB_TYPEC_OBSERVE=1` on the bench line (m1n1 `usb/u1-observe-bench` @ `2a5f4e88` = `63c13618` + USB commits, tps6598x fix excluded) | done | none; its TBX-S0 at the proxy replaces my dock run B (same registers) | live port-controller registers of all ports, shadow plan, poll cost |
| P2 = U1b | pin 106 as EL2 interrupt (AIC 190+group), observation only | `hv_apgpio_hpm_pin_config` + AIC handler + deferred I2C | — | one EL2 IRQ per CD3217 event, none at idle, keyboard unaffected |
| P3 | EL2 executor brings the port up at boot (USB2) instead of the one-shot `usb_phy_bringup`; static `XHC1` kept | executor over `hv_usb_typec` steps, mailbox page (version, caps, refusal codes) | — | boot identical to today (hub input + SSH) |
| P4 = U4 | Mu FD with `URS1` (`APPL0007`) instead of `XHC1` + `AppleTypeCPort.sys` (UrsCx, EL2-managed mode) — inseparable pair | mailbox `EVENT_SEQ`/`PORT_STATE` + vSPI | — | USBXHCI on `URS\APPL0007&HOST`, input + SSH as today |
| P5 = U5 | hot-plug: detach/attach cycles with guest release | release timeout, forced teardown | — | stick + hub replug without reboot, 20 cycles |
| P6 | DP alt mode: TBX policy (`axd_altmode`, `axd_hpm`) inside `hv_usb_typec`, `PHY_PLAN` posted, port driver answers; ATC PHY DP / USB3+DP lane + orientation programming | PHY executor for DP modes (ATC core/lpdptx tunables from ADT, lane/orientation), plan/mismatch check, `AxdEvPhyResult` hook | `axd_*` merged on `usb/typec-dma-policy`, crossbar + DPTX in the broker, KMD child status (GPU plan C6) | monitor via dock lights up; dock USB (hub, input, Ethernet) stays alive at USB2 |

Operator hardware for P6 (and the dock run of P1): a USB-C dock with DP or HDMI
output **and** a USB hub with the bench keyboard/mouse and USB Ethernet behind it, on
port "left-front".  In every DP mode (pin C, D or E) the USB2 lines stay, so the dock's
hub keeps input and network at 480 Mb/s.  A plain USB-C-to-DP cable on that port would
cost the bench its input and network and is not used.

## 9a. ATC PHY import (2026-11-13)

Operator decision (via the architect, verbatim "Да, бери"): the Asahi ATC PHY code may be
used under its BSD-2-Clause option with attribution.  One import, done by the TBX session:
m1n1 `1a501976` (`src/atcphy.{c,h}`, `atcphy_adt.*`, `atc_tunables.*`,
`3rdparty_licenses/LICENSE.BSD-2.atcphy`; header names `atc.c@77cb8f2` and keeps the
original copyright), fast-forwarded into `usb/typec-dma-policy`; TBX then rebased it onto the bench line
(`6aa51371` import + `c3636260` entry-point names, on `usb/u1-observe-bench` `2a5f4e88`).
Development line from now on: m1n1 branch **`usb/port-dev`** = `c3636260` + `bb538c17`
(`HV_TYPEC_STEP_USB3_PIPE_ON` and the step→atcphy table: `atcphy_set_mode`,
`atcphy_usb2_set_mode`, `atcphy_dwc3_reset_deassert/_assert`, `atcphy_usb3_set_mode`)
+ `6547395d` (tps6598x fix, its own later step).  `usb/typec-dma-policy` is superseded.
Checked: all USB host tests and `atcphy_test` pass; with the bench flags all 182 C objects
compile (only cargo/librust missing here).  Not part of U1 (the bench-line U1
branch does not contain it).  Open on the TBX side: order of common tunables and eFuse
trims (their U13).

## 9b. Runtime-path rule and EXP2396 (2026-11-13)

EXP2396 (U1 run A) confirmed the observation (both controllers, 0 errors; guest port 1
with the dock: STATUS 0x108282ff = plug present, flipped, source, DFP, VCONN;
DATA_STATUS 0x00008573 = USB2+USB3 Gen2, **DP bit 8, pin bits 11:10 = 01, HPD bit 15**;
POWER_STATUS 0x000d = PD contract as source) and was REJECTED as a bench image: the
blocking poll held `hv_tick` 2.7 ms per second (CS −3.43 %, display deadline misses).

Standing rule for everything this design puts into the hypervisor runtime path (tick,
exception and trap handlers): no blocking for more than a few tens of microseconds;
every BEFORE states the worst-case time per invocation and every run measures it.
Consequences: port-controller access goes through `hv_i2c_async` (one bus action per
call); the executor's hardware steps (P3+) are split the same way — anything that waits
(PHY power-up polls, DWC3 soft reset, the xHCI halt) becomes a state that is re-entered
on the next tick, never a `udelay` loop inside the tick.

## 9c. Cold-plug DP at handoff (TBX proposal 2026-11-14)

When a DP partner is attached at m1n1 start, the TBX path sets ATC PHY port K to
USB3+DP (pin D, orientation from STATUS bit 4) while DWC3 is held in reset, through the
shared `atcphy` object, and publishes it as an executed plan (reason 4).  The USB
policy adopts it (`hv_typec_port_adopt`, m1n1 `1d0dab17`) instead of planning its
default USB2 bring-up.  Caveat: SuperSpeed needs the PIPE switch
(`atcphy_usb3_set_mode`) **after** DWC3 core init (Asahi `dwc3-apple.c`); today DWC3
core init is done later by Mu, so until the EL2 executor (P3) owns DWC3 init the host
runs over the dummy PIPE, i.e. the dock's hub works at USB2, which is enough for the
bench input and network.  Also open: Mu's DWC3 soft reset pulses `GUSB3PIPECTL.PHYSOFTRST`
with the ATC PHY already in USB3+DP — not covered by the Asahi sequence; to be observed
in the first guest step.

## 9d. Executor and guest interface building blocks (night 2026-11-17)

Everything below is host-tested and not linked into the hypervisor yet (m1n1 `usb/port-dev`).

* **`hv_mmio_seq`** (`6577aacf`): a bring-up is recorded as WRITE / MASK (read-modify-write
  at replay time) / DELAY / POLL operations and replayed from `hv_tick` with a per-call
  register-access budget; delays are deadlines, polls are re-checked on later calls, a
  poll timeout stops before any later write.  This is how the runtime rule (9b) is kept
  for sequences that are blocking in Linux (`udelay`, `readl_poll_timeout`).
* **`hv_usb_dwc3_seq`** (`5a550108`): DWC3 core init (host) / exit as recordings: device-side
  soft reset (bounded poll), GCTL setup, Apple CIO registers, PRTCAP host, SUSPHY — order of
  Asahi `dwc3_apple_init`; the xHCI block is reset by the guest's xHCI driver (HCRST).
* **ATC PHY recording — request to TBX (owner of `atcphy.c`)**: all 18 `readl_poll_timeout`
  conditions in the import are `reg & BIT` or `!(reg & BIT)`, i.e. mask/value polls, but the
  macro takes an arbitrary C expression and cannot be recorded.  Proposed mechanical change:
  `atcphy_poll_bits(addr, mask, set_or_clear, sleep_us, timeout_us)` at those 18 sites, plus a
  compat mode in which `writel`/`mask32`/`set32`/`clear32`/`udelay`/`atcphy_poll_bits` record
  into an `hv_mmio_seq` (direct `readl` stays a live read; 5 sites).  Until then the PHY
  steps can only run pre-guest (cold plug) or blocking, which the runtime rule forbids.
* **`hv_usb_mailbox`** (`174bc361`): the 5.4 register model as code (refusal codes, plan
  mismatch, reason 4 = boot, epoch after guest reset, level line while EVENT_SEQ != ACK_SEQ).
* **ACPI generator** `tools/usb/gen_usb_acpi.py` (root `6b7ac0e8`): one `APPL0007` device per
  guest port from the machine contract; `_CRS` order [xHCI window, xHCI interrupt, mailbox
  window, mailbox interrupt] is the contract with the port driver; mailbox IPA and GSIV are
  m1n1 launch-contract parameters (not chosen yet); `iasl` compiles it clean.
* **`AppleTypeCPort`** (root `755fef1e`, `drivers/apple-typec/`): KMDF + UrsCx source for the
  EL2-managed mode (P4); KMDF-independent logic host-tested; mailbox ABI header checked
  against m1n1 by `tests/test_apple_typec.py`.  Not compiled (builder copy needs the user's
  permission); INF host-child `Include`/`Needs` section names of `usbxhci.inf` are open.

Still to integrate for an image (P3/P4): the per-port glue (observer snapshot → policy →
plan → mailbox; mailbox trap via `hv_map_hook` on a 16 KiB page; virtual SPI injection for
the mailbox line; executor driving `hv_mmio_seq` recordings per step), and the choice of
mailbox IPA and GSIV in the m1n1 launch contract.

## 9e. Hot-plug end to end, offline (2026-11-17)

Chain for stage P4/P5 (EL2-managed, `DRIVER_PRESENT = 0`), each arrow a tested interface:

1. Port controller event: AP GPIO 106 (level low) or the non-blocking poll → `hv_i2c_async`
   reads `INT_EVENT1`, clears it, reads STATUS / DATA_STATUS / POWER_STATUS (one transfer per
   tick) → snapshot.
2. `hv_usb_port_on_reading` publishes the raw words (`PC_STATUS` 0x20, `PC_DATA` 0x24,
   `PC_POWER` 0x28, latched `INT_EVENTS` 0x38) and feeds the policy; a host change first sets
   `PORT_STATE = NONE` (release request), a new partner waits for the 500 ms debounce.
3. Mailbox page (provisional IPA `0x300020000`, port K at `+K*0x100`) raises its level line
   (GSIV 961) while `EVENT_SEQ != ACK_SEQ`.
4. AppleTypeCPort ISR claims (`atc_isr_claim`), writes `ACK_SEQ`, DPC maps `PORT_STATE` to
   `UrsReportHardwareEvent(PortTypeDfp | Detach)` and decodes the partner
   (`atc_decode_partner`: attach, orientation, data role, DP pin, HPD) for logging/UCM.
5. UrsCx creates or removes `URS\APPL0007&HOST` (inbox usbxhci) and calls
   `EvtUrsSetRole(Host | None)` → `GUEST_ROLE` 1 / 0; 1 → 0 releases the host to EL2, which
   then runs XHCI_UNMAP, XHCI_HALT, DWC3 exit, reset, PHY off.

`drivers/apple-typec/tests/hotplug_e2e_test.c` runs this chain with the real m1n1 glue
(`usb/port-dev`) and the real driver decisions plus a UrsCx model: boot adoption of a pin-D
dock (reason 4), unplug, USB2 hub hot plug, flipped replug with a latched plug event,
DP-only sink and host partner (no host child), a hung guest (forced teardown only after
`HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS`, halt before PHY off), DP entry under a running host.
Invariant after every step: the guest host child exists only while the xHCI window is mapped
(relaxed only after a forced teardown).

Finding (fixed, m1n1 `8e77541b`): `hv_typec_xhci_guest_visible()` is a policy state — true as
soon as a bring-up is planned (before DWC3 is up), false as soon as a teardown starts (while
the guest still runs xHCI on the mapped window).  The stage-2 integration must use
`hv_usb_port_xhci_mapped()`, which follows executed XHCI_MAP / XHCI_UNMAP steps.

Gaps that remain by design of P4 (recorded, not hidden):
* DP alt mode in EL2-managed mode: no alt-mode policy yet; a dock entering DP after attach
  keeps the USB2 host (no USB cycle) and the guest only *sees* DP entry + HPD.  Runtime DP
  needs P6 (alt-mode policy → `PHY_PLAN` → executor; the atcphy recording from TBX `b2fe32eb`
  plus the `hv_mmio_seq` adapter).  Cold-plug DP is preserved by the reason-4 adoption.
* Pin change C/E ↔ D or USB3 ↔ USB3+DP needs a PHY mode change, which the executor refuses
  while xHCI is mapped: every such change costs one guest release/attach of the hub.
* Forced teardown leaves a stale host child until the guest acknowledges: usbxhci sees a
  RAZ/WI window (no escape; device-removal latency only).

UcmCx vs own driver (Microsoft Learn, read 2026-11-17: "Developing Windows drivers for USB
Type-C connectors", "Bring up a USB Type-C connector", "USB dual-role driver stack
architecture"; WDK 26100 headers): the documented models are UCSI (`UcmUcsiCx` + ACPI
client), `UcmTcpciCx` (Windows runs the PD state machine on a TCPCI port controller), a
`UcmCx` client (the hardware/firmware runs PD), and URS (`UrsCx`) for the role switch.
Here the HPM firmware runs PD and alt-mode, and m1n1 owns it, so neither UCSI nor
`UcmTcpciCx` applies.  `UcmCx` offers attach/detach with partner type, data/power
direction, PD and charging state — no alternate-mode or orientation API — and is used by the
OS for policy and the slow-charger notification.  The xHCI lifetime is URS's job.
Decision (unchanged from 4.1, now source-backed): **P4/P5 = UrsCx client only**;
`UcmCx` is a later, optional addition for Settings/charging (P7), as a separate connector
object in the same package once it is known whether one device may be both clients
(UNKNOWN 10).  The docs say UCM notifies URS on desktop "optionally"; this driver reports
URS hardware events itself (`UrsSetHardwareEventSupport(TRUE)`), so the two paths do not
depend on each other.

Registry check of IPA `0x300020000` / GSIV 961 (provisional, `.local/handoff/IPA-GSIV-REGISTRY.md`):
* m1n1 bench line `54c329a4` (= bench image `6a9c2435` source): the only synthetic IPA windows
  are `0x300000000` (+0x1000, AGX power broker), `0x300010000` (+16 KiB, ANS broker),
  `0x300040000` and `0x300044000` (+16 KiB each, CPPC); `0x300020000..0x300023fff` is unused.
* vGIC (`hv_vgic.c:1767`): `GICD_TYPER.ITLinesNumber = 31` → SPIs 32–1019; 961 is a valid SPI.
  Physical AIC interrupts without a route are forwarded with vINTID = AIC number
  (`hv_irq_route_resolve_incoming`): no J313 ADT node lists an interrupt in 940–970
  (ADT WBT000d), so 961 cannot collide with a forwarded hardware line on J313.
  `hv_irq_route_register` accepts 961 for a synthetic route.
* Mu (`mu/Platform`, `mu/Silicon`): no `0x300020000` and no 961/`0x3C1`; the only `0x3000xxxxx`
  addresses in those sources are the AGX broker page `0x300000000..0x300000fff`.
* Verdict: the reservation holds on the bench sources; re-check on the image actually staged
  for P4 (portability note: on other SoCs the forwarded AIC range must be re-checked, see 10).

## 9f. m1n1 integration and the Mu node shape (2026-11-17)

m1n1: `usb/port-dev` is rebased onto the shared `integration/all-flags` 628318e7 as branch
`usb/port-int` (169c1776, local), with **one build flag, `USB_TYPEC_PORT`**.  The flag
covers the mailbox, MMIO sequences, DWC3/xHCI sequences, per-port glue, the guest-request
check, boot adoption, the USB3 PIPE step, `hv_tipd_dp_pin` and the tps6598x "!CMD" fix.
Without the flag, no new object is built, and `hv_usb_typec.c` / `tps6598x.c` compile to
the base text (`#ifdef`).  Proof, untagged builds with the Wi-Fi bench flags:
* flag off: macho `55bc0f71` from both trees (= the integration's untagged flag-off build),
  and all 187 objects are identical after `--strip-debug` (only debug info differs, because
  it carries the build directory);
* `USB_TYPEC_OBSERVE=1` (U1b on the integration base): `fbdd9dd1` from both trees;
* `USB_TYPEC_PORT=1`: `458f2ebe`, 66 warnings (the pre-existing count, none in USB files).

Left out: the atcphy import and its `kboot_atc.c` rewrite.  The external-display line owns
that code, and no USB code calls it.  The policy is host-tested with and without the flag.

Mu: the URS form (`APPL0007` parent carrying the xHCI window and GSIV 857) **replaces**
`XHC1`.  Two ACPI devices with the same memory range and interrupt give a PnP resource
conflict.  Two additive forms keep `XHC1` and can share a DSDT with the other lines' nodes:
* **(A) port device without xHCI resources.**  `APPL0007` `_CRS` = mailbox window +
  mailbox GSIV only; `XHC1` stays as today.  AppleTypeCPort then runs in an observe mode:
  it reports partner, orientation, DP and HPD and answers PHY plans, but it does not own
  the xHCI lifetime.  Usable before P4 and in integration images.  Hot plug is unchanged
  (EL2 keeps the host up).
* **(B) hot plug without a port driver.**  `XHC1._STA` is read from the mailbox page
  (`OperationRegion SystemMemory`).  An ACPI Generic Event Device (`ACPI0013`, `_CRS` =
  the mailbox GSIV, `_EVT` → `Notify(XHC1, 1)`) lets Windows remove and re-add `XHC1`
  when EL2 changes the port state.  Not checked yet: whether Windows' usbxhci handles
  `_STA` 0 on a static ACPI controller as a surprise removal without a bugcheck.  This
  needs one experiment before (B) is planned.
The URS replacement stays the end state (P4/P5) and lives in a USB-specific FD until then.

## 10. PORTABILITY (operator requirement 2026-11-13: M2, M3, M4, M5)

Rule applied to everything new and to existing code when touched: no machine or SoC
constants in driver logic.  Register bases, interrupts, pins, port and lane maps and
quirks come from the Apple device tree (read by m1n1 at run time), from per-machine
contract tables generated from it (`tools/usb/usb_contract.py` →
`tests/fixtures/<machine>-usb-contract.json`) or from the generated ACPI.  Hardware is
reached through small interfaces; a new SoC adds a table and at most one backend.

Variant facts (Asahi device trees and drivers at `77cb8f2`; M4/M5 are not in that tree):

| Area | Variants | Source | Interface in this design |
|---|---|---|---|
| Port controller | **CD321x on I2C**: t8103 M1 (2 ports), t8112 M2 (2), t600x/t602x M1/M2 Pro/Max (3–4, `t600x-j314-j316.dtsi`, `t600x-j375.dtsi`), some t8122 M3 (`t8122-usbpd-i2c.dtsi`).  **SN201202x on SPMI**: other t8122 M3 (`t8122-usbpd-spmi.dtsi`), t603x M3 Pro/Max (`t603x-j514-j516.dtsi`).  Both use the same tipd register model, interrupt handler and interrupt mask (`tipd_cd321x_data` and `tipd_sn201202x_data` in `core.c` share `cd321x_interrupt` and `irq_mask1`). | Asahi `drivers/usb/typec/tipd/{i2c,spmi,core}.c` | m1n1 `hv_usb_pc` (transport backend: I2C done, SPMI to add); policy uses `HV_TIPD_*` only |
| Port-controller interrupt | I2C variants: one shared GPIO pin per `usbc,manager` (J313: AP GPIO 106); SPMI variants: SPMI-delivered (not a GPIO) | ADT `hpmBusManager/interrupts`; Asahi `spmi.c` | interrupt source is a backend property; polling works for all (U1) |
| ATC PHY | **T8103 generation**: t8103, t8112 (`apple,t8112-atcphy`, fallback t8103), t6000/t6020 (fallback t8103).  **T8122 generation**: t8122, t6030/t6031 (fallback t8122).  T8122 differs in the USB2 event-control step, the ACIOPHY_CFG0 bring-up sequence, an RCAL wait and the USB3 pipehandler setup. | Asahi `drivers/phy/apple/atc.c` (`atcphy_hw_t8103/_t8122`, `ATCPHY_GENERATION_*`) | PHY executor behind one `atcphy_ops` per generation (power on/off, USB2 power, configure(mode, flip), pipehandler USB3/dummy); tunables always from the ADT |
| DWC3 integration | every SoC lists `apple,t8103-dwc3` as compatible (t8112, t8122, t6030, t600x, t602x) → one glue contract: Apple CIO registers at +0xcd38..0xcd40, reset through the pipehandler `AON_GEN`, full teardown per cable | Asahi DTs, `dwc3-apple.c` | xHCI window = ADT `usb-drdK reg[0]` up to the DWC3 globals page (`usb_contract.py guest_xhci_window`) |
| DART | `dart,t8020` (M1), `dart,t6000` (M1 Pro/Max), `dart,t8110` (M2 and later: t8112, t602x, t8122, t603x) | ADT `compatible`; m1n1 `dart.c:295-302` already selects the type | `hv_usb_dma_policy` takes page size and DMA limit as parameters; DART input width and lock register per type belong in m1n1 `dart.c`'s type table |
| AP GPIO | one register layout (`gpio,t8101` in the J313 ADT; Asahi has one `pinctrl-apple-gpio` driver for all); pin numbers differ per machine | ADT `#gpio-pins`, AppleInput `function-spi_en`, manager `interrupts` | `struct hv_apgpio_cfg` filled from the ADT; invalid description = everything refused |
| Number of ports | 2 (Air/13"), 3 (14"/16" Pro), 4 (Studio M1 Max) | ADT `usb-drdK`, `hpmK` | ports discovered (up to 8); guest mask = every port m1n1 does not use; ACPI emits one `APPL0007` per guest port with `_UID = K` |
| Firmware versions / quirks | none version-dependent in USB so far | — | if one appears: a versioned module keyed by the ADT/firmware version, as the DCP/AGX code does |

Code status against the rule (2026-11-13):

* Clean: `hv_usb_typec`, `hv_usb_dma_policy`, `hv_usb_pc`, `hv_usb_observe`, `hv_apgpio_filter`,
  `tps6598x_cmd` (m1n1 `6fe5340e`), `tools/usb/usb_contract.py` (renamed from the
  J313-specific name; the J313 data now lives only in the fixture and in tests).
* Existing code with machine constants, to be replaced when touched (owner: this plan,
  step P3): m1n1 `hv_vgic.c` `J313_XHCI1_BASE`, `J313_DART_USB1_*`, AIC 857 route; Mu
  `DSDT.asl` static `XHC1` (replaced by generated `URS1` per port in P4); m1n1 `usb.c`
  `usb_phy_bringup` magic ATC writes (replaced by the per-generation PHY backend).

Mailbox location and interrupt: never constants in the driver or the policy — the guest
learns them from `_CRS` (generated by `gen_usb_acpi.py` from launch-contract parameters),
m1n1 from its launch contract.  A synthetic GSIV must not equal any AIC number the vGIC
forwards with identity on that SoC (check the machine's ADT interrupt list, as done for
J313 in 9e).  Port-controller decoding (`hv_tipd_dp_pin`, `atc_decode_partner`) follows the
tipd register model shared by CD321x and SN201202x; a new controller family gets its own
decoder behind the same snapshot fields.

New-SoC checklist: capture its ADT → `usb_contract.py extract` → add
`tests/fixtures/<machine>-usb-contract.json` and its expectations → add a port-controller
backend only for a new transport, a PHY backend only for a new ATC generation, a DART
type only for a new DART → no change in the policy or the Windows driver.

UNKNOWN for M4/M5 (t8132 and later): port controller transport, ATC generation and DART
type are not in the reference tree; they are read from the machine's ADT when one is
available.

## 8. WHAT IS STILL UNKNOWN

1. Whether UrsCx and the URS host child are supported on Windows 11 ARM64 desktop
   (Learn states Windows 10 desktop) and whether `usbxhci.inf` accepts an
   `Include/Needs` from a third-party INF for `URS\APPL0007&HOST`.  Checkpoint U4.
2. Latency from `UrsReportHardwareEvent(Detach)` to `EvtUrsSetRole(None)`; the 2 s
   `HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS` is a placeholder.  Measured in U5.
3. Whether the AP GPIO IRQ status bit of a level-low pin is latched or level-following
   (EL2 sequence in 4.2 handles both); which AP GPIO group iBoot leaves pin 106 in (EL2
   sets it explicitly); the AIC number (190-196) is from the ADT.
4. Exact executor sequence for USB2-only mode on T8103: Asahi always brings the ATC
   PHY up with tunables; m1n1 today uses the reduced `usb_phy_bringup` writes.  U4
   starts with the m1n1 reduced sequence plus the Asahi USB2 PHY power cycle.
5. The xHCI extended-capability chain end (starts at 0x8e0); assumed < 0xc000 for
   the 48 KiB window.  U2 logs every guest access above 0x8e0.
6. Whether the DART lock survives the ATC domain power-gating done in teardown
   (lock is per power-on); U4 re-programs and re-locks after each bring-up.
7. Whether Windows supports a hardware-reduced GED (`ACPI0013`) — not needed by this
   design, but it would allow a driverless removal path; unverified.
8. Platform-wide: PMGR, AIC and other `/arm-io` blocks are equally pass-through
   (D1 is the USB instance of a general stage-2 policy).  Owner: m1n1/platform; the
   USB stages only take the USB-exclusive pages.
9. CD3217 Apple debug VDM exposure (section 1.3) and TBT/USB4 DMA once the TB/DP
   session brings up ACIO **[shared with TB/DP]**.

10. Whether one KMDF device object can be a client of both UrsCx and UcmCx; if
    not, UCM (optional on desktop) gets its own devnode in the same package.
11. Trap latency of the filtered pin-195 accesses (start/reset only) and of the EL2
    I2C event service; unmeasured (U3, U1b).

WHY CLEAN RECONSTRUCTION: not applicable (no GPU admission boundary); this is a new
component.
