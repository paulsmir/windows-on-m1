# External display over USB-C (DP alternate mode) and Thunderbolt on J313

Status: design + offline implementation, 2026-11-12; revised the same day
after the Asahi `atcphy`/`tipd` sources were fetched (decision D1). Nothing in this document
has run on hardware. No experiment has been launched; the preregistration
drafts are in [HARDWARE_PLAN.md](HARDWARE_PLAN.md) and the build/install recipe
in [BUILD.md](BUILD.md).

> **Superseded in part, 2026-12-25:** ownership (section 3.1, 3.4, 3.5 and
> decisions D2, D3, D6) is replaced by [E1_OWNERSHIP.md](E1_OWNERSHIP.md):
> Windows owns the external pipe and the port. The hardware facts, the
> licence decisions D7 and D8 and the limits below stay valid.

## 0. Verdict

* **DisplayPort alternate mode is feasible** on the MacBook Air M1 (J313):
  one external display, on either USB-C port, never two at once. The J313
  has exactly one external display pipe (`dispext0` + its coprocessor
  `dcpext`); the ADT display crossbar fans that single pipe out to the two
  Type-C PHYs (`atc0`, `atc1`). This is the same limit macOS has on this
  machine ("Display allocation limit" in AppleDisplayCrossbar).
* **In the assisted (proxy) launch profile only port 1 ("left-front",
  `atc1`, HPM at I2C 0x3f) is usable**: port 0 ("left-back") carries the m1n1
  proxy link, and m1n1 keeps its HPM interrupts masked. Port 0 becomes usable
  only in the standalone profile.
* **Thunderbolt / USB4 is out of reach** for this project phase (section 3.7):
  the M1 ACIO router is not a USB4 host interface that the Windows inbox
  connection manager can bind, its connection-manager firmware protocol is
  undocumented, and no reference implementation exists in the local Asahi
  snapshot. Thunderbolt-only displays and docks will not work; USB-C monitors
  and docks that use DP alternate mode will.
* The display path must be built in four layers owned by three parties
  (m1n1 broker, GPU KMD, the USB session's port driver) plus ACPI. The offline work in
  this branch delivers the parts that belong to none of them exclusively:
  the J313 hardware contract, the port-controller command sequencer, the DP
  alt-mode/arbitration policy, the DCP DPTX AP-call responder, and read-only
  tooling for the first hardware checkpoint.

## Sources inspected

| Layer | Source | Identity |
|---|---|---|
| Live J313 ADT | ANSDART001-R3 capture `.worktrees/ans-native/.local/ans-native/ANSDART001-R3/adt.bin` | sha256 `d1d057561a1add9b27471994541cf244b531540671bcbcaacbd31741eedfa733`; extracted to [config/j313-tb-extdisplay.json](../../../config/j313-tb-extdisplay.json) by [tools/tb_extdisplay/extract_contract.py](../../../tools/tb_extdisplay/extract_contract.py) |
| Asahi device tree | `.local/reference/asahi-linux-asahi` `arch/arm64/boot/dts/apple/t8103.dtsi`, `t8103-jxxx.dtsi`, `t8103-j313.dts` | commit 77cb8f2 |
| Asahi DCP driver | `.local/reference/asahi-linux-dcp` `drivers/gpu/drm/apple/{dcp.c,dptxep.[ch],apple_drv.c,iomfb.c}` (GPL-2.0-only OR MIT) | commit 6ba0637 (2026-11-05) |
| Asahi atcphy / tipd / dwc3-apple | fetched 2026-11-12 with user permission (D1) from the snapshot's own origin commit into `/Volumes/pwdev/public_windows/.local/reference-tbx/asahi-linux-77cb8f2/` (`SOURCE.txt`, `SHA256SUMS`): `drivers/phy/apple/{atc.c,dptx.[ch]}` (GPL-2.0 OR BSD-2-Clause), `drivers/usb/typec/tipd/{core.c,i2c.c}` (GPL-2.0) and `tps6598x.h` (GPL-2.0+), `drivers/usb/dwc3/dwc3-apple.c` (GPL-2.0), `Documentation/devicetree/bindings/phy/apple,atcphy.yaml` | AsahiLinux/linux 77cb8f2 |
| Asahi Thunderbolt / ACIO | no driver in the tree at 77cb8f2 | — |
| m1n1 | `m1n1_windows` `src/{usb.c,tps6598x.[ch],i2c.c,kboot_atc.c,display.c,dcp.c,dcp/dptx_port_ep.[ch],dcp/dptx_phy.c,hv.c}`, `proxyclient/m1n1/fw/dcp/dcpav.py`, `proxyclient/experiments/{dcpext_iboot.py,i2c.py}` | gitlink c6d10e04 |
| Mu | `mu/Silicon/Apple/AppleSiliconPkg/Drivers/AppleUsbTypeCBringupDxe`, `mu/Platform/MacBookAirMid2020Pkg/AcpiTables/DSDT.asl` (XHC1) | mu f1ef718e08 |
| GPU KMD (read only) | `drivers/apple-agx/render-admission/src/{display.c,lifecycle.c}` on `gpu/memory-latency` | 9ed2b0eb1 |
| Windows | WDK 26100 `dispmprt.h`, `d3dkmddi.h` (`.local/reference/wdk26100`) | WDK 10.0.26100 |
| macOS behaviour | 15.7.8 J313 kernelcache strings (`.local/reference/macos-kernelcache-j313-15.7.8`) | strings only, no code |

UcmCx / UCSI / USB4 headers are not in the local WDK copy; statements about
them below are from Microsoft's published documentation as I know it and are
marked **[doc, re-verify]** until checked against the full WDK on the builder.

## Inventory: what exists today

* **Mu** brings up the DWC3 controller of `usb-drd1` only
  (`AppleUsbTypeCBringupDxe`, skips 0 and 2) and publishes it as `XHC1`
  (`PNP0D15`, MMIO 0x502280000, SPI 857). It has no code for the HPM, the
  ATC PHY's DP side, the crossbar, `dcpext`, `i2c0`, or ACIO. The DSDT has no
  I2C, GPIO, HPM, Type-C connector (`_UPC`/`_PLD`) or display-output devices
  for the external path.
* **m1n1** (`usb.c`) powers the ATC PHY, its DART and DRD and writes a fixed
  USB-mode PHY init (`usb_phy_bringup`); for each HPM it sends `SSPS` (power
  state S0), saves and masks the 9-byte interrupt mask, and at `hv_init`
  restores the masks of ports **not** used by m1n1 (`usb_hpm_restore_irqs(0)`),
  so the guest receives HPM1 interrupts and HPM0 stays masked. `kboot_atc.c`
  only builds Linux FDT tunables and eFuse calibration (port 0/1 fuse tables
  for t8103) - it is not used on the Windows path. m1n1 contains a complete
  DCP `dptx-port` endpoint and AP-call handler (`dcp/dptx_port_ep.c`) and an
  iBoot-protocol display client (`dcp_iboot.c`) - both used today only for
  M2-family HDMI through `lpdptx-phy`, never for J313. `display.c` selects
  `dcpext` only for M2 configurations. The scan-out broker serves the internal
  `dcp` only.
* **AppleAgx KMD** reports `NumberOfVideoPresentSources = 1`,
  `NumberOfChildren = 1`, one `TypeVideoOutput` child `D3DKMDT_VOT_INTERNAL`
  with `HpdAwarenessInterruptible`.
* **Windows today**: USB on port 1 works through `XHC1`; nothing binds the
  HPM, the PHY's DP side, ACIO or `dcpext`. No ledger entry records an
  external-display attempt (`git log --all --grep`, EXPERIMENTS.md: none).
  What the HPM does on its own when a DP monitor is plugged in is unknown
  (U6).

## 1. WINDOWS CONTRACT

> **Revision 2026-11-12 (architect D3, superseding):** the port controller's
> I2C transport, its interrupt pin 106, the ATC PHY and the AP GPIO block are
> owned by m1n1. The Windows port driver is the USB session's UrsCx client
> `AppleTypeCPort` (`ACPI\\APPL0007`), which receives port events and
> alternate-mode notifications through m1n1's versioned mailbox and requests
> PHY modes there. Sections 1.2, 1.4, 3.1, 3.6 and 3.8 below describe this
> model; earlier variants are kept only in the Decisions history.


### 1.1 Second, hot-pluggable display target (WDDM, owner: GPU KMD)

From `dispmprt.h` / `d3dkmddi.h` (WDK 26100):

* `DxgkDdiStartDevice` returns `NumberOfVideoPresentSources` and
  `NumberOfChildren`. With `dispext0` present: 2 sources, 2 children.
* `DxgkDdiQueryChildRelations` fills one `DXGK_CHILD_DESCRIPTOR` per child.
  For the external connector: `ChildDeviceType = TypeVideoOutput`,
  `ChildUid` = VidPN target id (header note: "If ChildDeviceType ==
  TypeVideoOutput then ChildUid == video present target ID"),
  `InterfaceTechnology = D3DKMDT_VOT_DISPLAYPORT_EXTERNAL`,
  `HpdAwareness = HpdAwarenessInterruptible` (the driver reports changes).
* Hot plug: `DxgkCbIndicateChildStatus` with `DXGK_CHILD_STATUS{Type =
  StatusConnection, ChildUid, HotPlug.Connected}`; `DxgkDdiQueryChildStatus`
  answers the current state.
* EDID: `DxgkDdiQueryDeviceDescriptor` with `DXGK_DEVICE_DESCRIPTOR
  {DescriptorOffset, DescriptorLength, DescriptorBuffer}`; the OS reads the
  EDID in blocks from the child [doc, re-verify the block-size rule].
* VidPN: two independent paths (source 0 -> target 0 internal, source 1 ->
  target 1 external). Clone (one source on two targets) is not required and
  should be rejected by `DxgkDdiIsSupportedVidPn` until the scan-out owner
  supports it.
* Modern alternative (WDDM 2.2+): `DXGK_CONNECTION_CHANGE`,
  `DxgkCbIndicateConnectorChange`, `DxgkDdiQueryConnectionChange`,
  `DxgkDdiSetTimingsFromVidPn`, with statuses `MonitorStatusConnected`,
  `LinkConfigurationStarted/Failed/Succeeded` that map 1:1 onto the DCP
  link-training result. WDDM 3.0 adds `Usb4DisplayPortMonitor` and
  `DXGK_CONNECTION_USB4_INFO` (DP-IN adapter number, USB4 driver id, router
  topology id) - relevant only to USB4 DP tunnelling, i.e. not to J313
  (section 3.7). Which model the KMD uses is the architect's decision; the
  KMD currently uses the classic child-status model for the panel, so the
  external target should use the same.

### 1.2 USB Type-C (owners: m1n1 for the port controller and PHY, the USB session's UrsCx port driver for roles and xHCI)

* Windows has three connector models [doc, re-verify]: UCSI
  (`UcmUcsiCx`, needs a UCSI-compliant PPM), `UcmTcpciCx` (TCPCI port
  controller, Windows runs the PD policy), and a `UcmCx` client driver for a
  PD controller that runs its own policy and reports attach, roles and PD
  contract (`UcmConnectorTypeCAttach`, `UcmConnectorDataDirectionChanged`,
  `UcmConnectorPdConnectionStateChanged`, ...). The J313 HPM (CD3217,
  firmware personality `HPM,29`) runs its own PD policy and is neither UCSI
  nor TCPCI. (First reading was a UcmCx client; superseded by the next
  bullet.)
* UcmCx 1.0 has no alternate-mode API (USB session, WDK 26100 `km/ucm`).
  The port driver is therefore a **UrsCx client** (`AppleTypeCPort`,
  `ACPI\APPL0007`, USB session): UrsCx is Microsoft's documented way for a
  role-switch driver to enumerate the xHCI as its child
  (`URS\APPL0007&HOST`, inbox `usbxhci`), which is what the DWC3 constraint
  (3.8) needs. UCM stays optional.
* On PC platforms the DP HPD reaches the GPU through hardware; on J313 the
  HPD is visible only in the port controller's DATA_STATUS. Because m1n1 owns
  that controller and the whole display path (D2), the KMD does not need any
  guest-to-guest interface: DP entry/exit, link result and hot-plug reach it
  as **broker events from m1n1**, which it turns into child-status
  notifications.
* Bus access: `i2c0` (0x235010000) and its only child `hpmBusManager`, the
  shared level-low HPM interrupt (AP GPIO pin 106) and the AP GPIO block
  (0x23c100000) are owned by m1n1. The guest sees the port controller only as
  raw STATUS / DATA_STATUS / POWER_STATUS words in the USB mailbox (USB
  session DESIGN 5.4) and AppleInput sees a filtered view of the GPIO block
  (pin 195 configuration and interrupt bits only).

### 1.3 USB4 / Thunderbolt on Windows 11 [doc, re-verify]

The inbox USB4 host router driver and connection manager bind to a PCI
function with the USB4 host interface class code (0x0C0340); the platform
supplies `_OSC` USB4 negotiation, `_DSD` properties that link USB4 ports to
Type-C connectors, PCIe root ports with hot-plug for tunnelled PCIe, and a
GPU driver that reports DP-IN adapter / router topology for tunnelled DP
(`DXGK_CONNECTION_USB4_INFO`, present in the local WDK).

### 1.4 Which party owns what on the Windows side

| Concern | Owner |
|---|---|
| VidPN sources/targets, child status, EDID, modes, per-target power | GPU KMD |
| Role switch, xHCI child lifetime, PHY-mode requests to m1n1, USB attach reporting | `AppleTypeCPort` UrsCx client (USB session) |
| HPM I2C transport + pin 106, HPM decoding (`axd_hpm`), alt-mode policy and single-pipe arbitration (`axd_altmode`), ATC PHY, crossbar, DCPEXT | m1n1 |
| ACPI: `APPL0007` port device (USB session), no `i2c0`/HPM/GPIO-interrupt devices; connectors `_UPC`/`_PLD` | Mu |

## 2. HARDWARE / ASAHI CONTRACT

### 2.1 Topology (live ADT, `config/j313-tb-extdisplay.json`)

| Item | Port 0 | Port 1 |
|---|---|---|
| Location / ADT port-number | left-back / 1 | left-front / 2 |
| HPM (`usbc,cd3217`) I2C address | 0x38 | 0x3f |
| ATC PHY core / lpdptx block | 0x383000000 / 0x383050000 | 0x503000000 / 0x503050000 |
| `atcN-dpxbar` | 0x38304c000 | 0x50304c000 |
| Native DP (`atcN-dpphy`): crossbar DFP endpoint / DFP port / tunnelled | 0 / 0 / no | 1 / 0 / no |
| Tunnelled DP-IN (`atcN-dpin0/1`): DFP port, AIC | 1, 807 / 2, 808 | 1, 887 / 2, 888 |
| DWC3 | 0x382280000 | 0x502280000 (Windows `XHC1`) |
| ACIO (Thunderbolt router) / ACIO CPU / PCIe-C | acio0 / acio-cpu0 / apciec0 | acio1 / acio-cpu1 / apciec1 |

Shared: `display-crossbar0` (`ufp-endpoints = dispext0`, `dfp-endpoints =
atc0, atc1`); `dcpext` at 0x271c00000 (`iop,ascwrap-v4`, role DCPEXT, AIC
466-469, RTKit nub present, `dp-switch-parent = display-crossbar0`, UFP port
0); `dispext0` at 0x270000000 (`ext-display-subsystem`, `external = 1`,
DARTs `dart-dispext0`, `dart-dcpext`); HPM interrupt GPIO 106 shared by both
HPMs; ATC eFuse block at 0x23d2bc000 (m1n1 `kboot_atc.c` fuse tables). All
addresses agree with Asahi `t8103.dtsi` (checked by
`tests/test_tb_extdisplay.py`).

### 2.2 The DP alternate-mode chain

1. **Cable and partner**: the HPM negotiates PD and, for a DP partner, the DP
   alternate mode (SVID 0xFF01 Discover/Enter, DP Status/Configure; VESA DP
   Alt Mode). Pin assignment C or E gives four DP lanes and leaves USB 2.0
   only; D gives two DP lanes plus USB SuperSpeed. HPD level and IRQ_HPD
   arrive as DP Status/Attention messages that the HPM firmware reflects in
   its registers. Source-verified (tipd, CD321x variant): STATUS 0x1a bit 0
   plug present, bit 4 upside down; DATA_STATUS 0x5f bit 5 USB3, bit 8 DP,
   bits 11:10 pin assignment (spec letter = `(bits11:10 << 1) | bit5`:
   0 E, 1 F, 2 C, 3 D, 4 A, 6 B), bit 14 HPD IRQ, bit 15 HPD level, bit 16
   Thunderbolt, bit 23 USB4; DP_SID_STATUS 0x58 (17 bytes: mode status +
   status TX/RX, configure, mode data VDOs); Apple interrupt bits 1 plug, 8
   status, 9 power status, 10 data status. Linux reacts to the interrupt by
   clearing the events, reading STATUS, then DATA_STATUS (+ DP_SID_STATUS when
   DP is connected), and debounces mode changes by 500 ms.
2. **Host learns** through the GPIO 106 interrupt + I2C reads
   (`INT_EVENT1`/`INT_MASK1`/`INT_CLEAR1`, 9 bytes; `CMD1`/`DATA1` 4CC
   mailbox; `POWER_STATE`, `SSPS`) - the verified subset in m1n1.
3. **PHY**: the ATC PHY is switched from USB3 to USB3+DP(2) or DP(4) with the
   cable orientation. In Asahi this is the `atcphy` `mode-switch` /
   `orientation-switch` driven by the Type-C mux framework
   (`TYPEC_DP_STATE_C` etc.). `atc.c` defines the modes OFF, USB2, USB3,
   USB3_DP, TBT, USB4, DP; pin C/E -> DP (4 lanes), D -> USB3_DP (2 lanes),
   every other pin -> OFF. The sequence (power on, tunables, t8103 ACIOPHY
   override steps, DP AUX enable in the `lpdptx` block, CIO3PLL clocks, lane
   mode + crossbar protocol per orientation, PHY reset release) and the link
   rate programming (`atcphy_dp_configure`, RBR..HBR3 table, AUSPLL APB
   commands) are in that file. The Linux DP PHY ops reject `set_lanes` and
   `set_voltages`: on ATC ports lanes follow the mode and drive settings are
   not programmed into the PHY. **Hard constraint (dwc3-apple.c): the PHY may
   not change mode while DWC3 is running**; bring-up order is PHY mode ->
   DWC3 core -> PIPE switched to the USB3 PHY -> xHCI, and teardown is the
   reverse. The lane tunables
   `tunable_DP_LN{0,1}_AUSPMA_TX_TOP` from the ADT are applied after a cable
   connects (m1n1 `kboot_atc.c` table).
4. **Crossbar**: `atcN-dpxbar` selects which DFP port of the ATC (0 = native
   `dpphy`, 1/2 = ACIO DP-IN) receives the stream, and the logical
   `display-crossbar0` connects `dispext0` to `atcN`. Asahi models the per-ATC
   block as a mux (`apple,t8103-display-crossbar`, `mux-index`); macOS has
   `AppleT8103ATCDPXBAR` with `tunables` and `validateConnection
   "dispext%u,%u -> atc%u,%u"`.
5. **DCPEXT firmware owns the DP link**: AUX, DPCD, EDID and link training run
   in the coprocessor. The host opens the `dptx-port` endpoint, sends
   CONNECT with the remote-port word `core[3:0] | atc[7:4] | die[11:8] |
   bit15` (Asahi `dptxep.c`, m1n1 `dptx_port_ep.c`; atc values 0-3 are ATC
   ports, 4/5 the standalone (lp)dptx PHYs), REQUEST_DISPLAY, then SET_HPD.
   During training the firmware calls the host back (AP calls 0-24:
   activate, link rate, lane count, drive settings, ...); the host programs
   the PHY and replies. Link done = SET_ACTIVE_LANE_COUNT with lanes > 0.
6. **Display**: the DCP reports hot-plug and timing/colour modes; EDID comes
   from the DCP AV service (`dcpavserv_copy_edid`, flagged "unstable" in
   Asahi). Scan-out uses `dispext0` surfaces through `dart-dispext0`.
   DP audio (`dpaudio1` <-> `dcpext`) is out of scope here.

### 2.3 What works on Linux today, and what does not

From the local snapshot (sources, not memory):

* Works: USB2/USB3 on both Type-C ports (`dwc3` + `atcphy` + `cd321x`
  nodes present and enabled in `t8103-jxxx.dtsi`); HDMI on M2-family machines
  through `dcpext` + `lpdptx` (`apple,connector-type`, `dp2hdmi` GPIOs,
  `dptx_phy > 3` comment in `dptxep.c`).
* `atcphy` (in tree): USB2/USB3/USB3+DP/DP/USB4/TBT modes for t8103 and
  t8122, DP link rates up to HBR3, orientation switch.
* `tipd` (in tree): CD321x interrupts, DATA_STATUS decoding, DP and
  Thunderbolt/USB4 alternate modes reported to the Type-C mux.
* Not wired for M1 in this snapshot: `dcpext` in `t8103.dtsi` is
  `status = "disabled"` and has no `phys`, `mux-controls`, `apple,dptx-phy`
  or `mux-index`; no `t8103-*` board enables it. The DCP driver already
  contains the generic Type-C path (`typec_mux_set` with
  `TYPEC_DP_STATE_C`, out-of-band hot-plug `dcp_dptx_connect_oob` called from
  the DRM connector's `oob_hotplug_event`, i.e. from the Type-C DP alt-mode
  driver).
* Thunderbolt/USB4: no ACIO/NHI driver or node in the snapshot.
* So on Linux at 77cb8f2 the Type-C side (HPM decoding, PHY DP modes) and the
  DCP side (DPTX endpoint, Type-C mux hook) both exist, but the t8103 device
  tree does not connect them; whether that combination has run on an M1
  laptop is not shown by these sources.

m1n1 proxyclient's `dcpext_iboot.py` (M2-era experiment) uses a different
remote-port encoding (`unit | port << 4 | 1 << 8`) and different command
numbers for the `dcpdptx-port-epic` service, and its own comment says
"these seem to not work". The Asahi kernel and m1n1 C code agree with each
other; this design follows them (U5 keeps the conflict open until TBX-S1).

### 2.4 What m1n1 initializes, preserves, or shuts down

* Initializes: ATC PHY power + USB-mode init for usable ports, DART for
  USB, HPM power state S0, HPM interrupt masks (saved, masked, restored for
  guest-owned ports).
* Preserves for the guest: DART configuration of the guest's USB
  controller; physical SPI 857 routed to the vGIC.
* Does not touch on J313: `dcpext`, `dispext0`, `display-crossbar0`,
  `atcN-dpxbar`, ACIO, `apciec*`. Whether `dcpext` firmware is running after
  iBoot on J313 without an external display is unknown (U7).
* m1n1 defect (for the m1n1 owner, not fixed here): `tps6598x_command`
  polls `CMD1` with no iteration bound and compares against `0x21434d44`
  (bytes "DMC!"); Linux tipd uses `INVALID_CMD == 0x444d4321` (bytes "!CMD").
  An unknown command therefore makes m1n1 spin forever instead of failing. The
  sequencer in this branch bounds the poll and treats both byte orders, and
  any value other than 0 or the command itself, as failure (U1c).

### 2.5 macOS behaviour reference (strings of the 15.7.8 kernelcache)

`AppleHPM` + `AppleHPMARMI2C` (HPM over I2C), `AppleT8103TypeCPhy` with
`AppleTypeCPhyDisplayPortInterface` / `AppleTypeCPhyUSBInterface`,
`AppleT8103ATCDPXBAR`, `AppleATCDPAltModePort` (`_phyInterface->open()` with a
lane count, `setDriveSettings`, `getActiveLaneCount`, "DP Alt Mode with PHY
still in use", "IRQ_HPD", "HPD_LEVEL_STATUS"), `AppleDisplayCrossbar`
("Display allocation limit"), `AppleATCDPINAdapterPort` /
`AppleThunderboltDPOutAdapter` for tunnelled DP, and ~40
`AppleThunderbolt*` classes including `AppleThunderboltNHIGenericACIO` and
`AppleThunderboltHALGenericACIO`. This matches the ADT layering: Type-C PHY
service with a DP interface, a per-ATC DP crossbar, a DP port object that
services the DCP's PHY callbacks, and a separate Thunderbolt stack.

### 2.6 Thunderbolt / USB4 hardware

Per port: `acioN` (compatible `acio`, MMIO 0x381f00000 / 0x501f00000,
24 AIC lines, `thunderbolt-drom`, `portmap`, fabric tunables), `acio-cpuN`
(`iop,m3wrap-v2-acio`, an RTKit M3 coprocessor), `apciecN` (`apciec,t8103`,
`device_type = pci-c`, its own ECAM-like window, MSI, `acio-parent`), and the
DP-IN adapters `atcN-dpin0/1`. None of these is a PCI function with the USB4
host-interface class; they are platform devices.

### 2.7 First real sink: HDMI through a DP-to-HDMI converter in a dock

The operator's monitor reaches the J313 through a USB-C dock with an HDMI
output. In a DP-alt-mode dock this is a **DP branch device**: the DCPEXT
firmware trains the DP link with the converter, not with the monitor.
Differences from a native DP sink, with what each means here:

* **Link training and bandwidth.** Lane count and link rate are the
  converter's DPCD capabilities, bounded by the alt-mode pin assignment
  (`atcphy_dp_lanes()`: 2 for pin D, 4 for C/E). Payload after 8b/10b:
  2 lanes x HBR2 = 8.64 Gbit/s, 2 x HBR3 = 12.96, 4 x HBR2 = 17.28,
  4 x HBR3 = 25.92. A CTA 3840x2160@60 timing (594 MHz) needs 14.26 Gbit/s
  at 24 bpp: **not possible on pin D** even at HBR3; 3840x2160@30 (297 MHz,
  7.13) and 2560x1440@60 (241.5 MHz, 5.80) fit. 4K60 needs pin C/E and an
  HDMI 2.0 converter; HDMI 1.4 converters stop at 4K30 (340 MHz TMDS).
* **Mode filtering.** The usable modes are the intersection of the
  monitor's EDID, the link bandwidth, and the converter's maximum TMDS
  clock (DPCD downstream-port capabilities). Whether the DCPEXT firmware
  already filters by the converter's limits is unknown (U14); until shown,
  the m1n1 side drops modes whose pixel clock exceeds what the trained link
  carries before publishing the mode list (`AXD_EXTCONN_MODE`).
* **EDID.** Read by the firmware through I2C-over-AUX passthrough from the
  HDMI monitor; the DCP AV service returns it like a native sink's.
  Converters without a monitor return no EDID.
* **HPD.** A branch device may hold HPD high with no monitor attached and
  signal monitor changes with IRQ_HPD and DPCD SINK_COUNT. So "HPD high"
  does not mean "monitor present": the connector block reaches CONNECTED
  only with at least one mode (`AxdExtConnLinkUp` refuses an empty list),
  stays LINK_PENDING otherwise, and every IRQ_HPD (`AxdActDptxIrqHpd`) lets
  the firmware re-read SINK_COUNT/EDID. Whether the firmware raises its
  hot-plug callback on a downstream change is U15.
* **Audio and HDCP:** HDMI audio passes through the converter as DP audio
  (stage S5); HDCP is not used.

## 3. TRANSLATION

### 3.1 Recommended architecture: the hypervisor owns the display hardware

The internal panel already works with m1n1 owning `dcp` (RTKit, IOMFB, swap)
and the KMD driving it through the scan-out broker. The external pipe uses
the same coprocessor type and firmware family, so the smallest consistent
design keeps **all display hardware in m1n1** and adds an external-target
extension to the broker. The alternative - a Windows-side RTKit/AFK/EPIC/IOMFB
stack for `dcpext` - duplicates m1n1 code, moves DMA ownership into the guest
and contradicts the existing ownership split; it is not recommended.

#### Ownership

| Function | m1n1 (broker) | Mu / ACPI | GPU KMD | Port-controller driver | `axd_*` common code |
|---|---|---|---|---|---|
| Initialization | ATC PHY power + USB mode (exists); HPM `SSPS` and interrupt masks (exists); `dispext0`/`dcpext` power + RTKit start on first request; crossbar tunables | `APPL0007` (USB session); connectors | second source/child at StartDevice | `AppleTypeCPort`: writes DRIVER_PRESENT, enumerates xHCI child | - |
| Runtime | HPM decode, alt-mode policy, ATC PHY modes on guest request, `dpxbar` route, DPTX endpoint, AP calls -> PHY, modes/EDID, swaps | - | VidPN, modes, presents, child status from broker events | stops/starts xHCI around PHY changes, PHY_REQUEST | `axd_hpm` + `axd_altmode` + `axd_dptx` linked into m1n1 |
| Interrupts | HPM pin 106 (real interrupt if EL2 can take it, polling only as a labelled first stage), DCPEXT mailbox (AIC 466-469), `dispext0` lines; raises broker IRQ to KMD and mailbox IRQ to the port driver | - | broker IRQ (existing line) | USB mailbox IRQ | - |
| DMA | `dart-dcpext`, `dart-dispext0` mappings of guest surfaces | - | surface allocation (as for panel) | xHCI DMA policy (USB session) | - |
| Power | `dispext0` PS, ATC PS, HPM power state; DCP display power | - | target power via broker | role/power reporting | - |
| Recovery | on guest reset/TDR: tear down link, release crossbar, PHY back to a safe mode only after the xHCI mapping is gone; never leave lanes in DP after guest loss | - | TDR path drops external target | re-reads mailbox state after restart | teardown order (HPD low -> release -> crossbar -> target -> USB stop -> PHY -> USB start) |

#### Event flow (cold plug and hot plug are the same path)

1. HPM pin 106 -> m1n1 reads INT_EVENT1/STATUS/DATA_STATUS (+ DP_SID_STATUS),
   `AxdHpmStatusToEvents` -> `AxdControllerHandle` (inside m1n1).
2. `UsbStop`/`PhyMode`/`UsbStart` -> an alternate-mode notification in the
   USB mailbox (raw status words + required PHY mode). `AppleTypeCPort`
   removes the xHCI child, sends PHY_REQUEST (mode, host, flipped); m1n1
   refuses it while xHCI is still mapped, otherwise switches the PHY and
   answers PHY_RESULT, which m1n1 feeds back to the policy as
   `AxdEvPhyResult`; the port driver restarts xHCI when the mode keeps USB.
3. Only after `AxdEvPhyResult(ok)` and HPD high does the policy emit the
   display actions (`XbarRoute`, `DptxConnect(0x8000 | atc << 4)`,
   `DptxHpd`, ...); m1n1 executes them, services DCPEXT AP calls with
   `axd_dptx` and the ATC DP backend, and feeds `AxdEvLinkResult` back.
4. `Target(connected)` becomes a broker event; the KMD fetches EDID/modes
   through the broker and calls `DxgkCbIndicateChildStatus`. Unplug runs the
   teardown order in reverse, again with the port driver doing USB stop/start
   around the PHY change.

### 3.2 Differences between Asahi, m1n1, Mu and Windows expectations

| Topic | Asahi | m1n1 today | Mu today | Windows needs |
|---|---|---|---|---|
| Who decodes HPM | `tipd` kernel driver | init-only | nothing | m1n1 (D3 revision); guest sees raw words in the USB mailbox |
| HPD to display | `drm_connector_oob_hotplug_event` | n/a | n/a | m1n1 policy -> broker event -> KMD -> `DxgkCbIndicateChildStatus` |
| PHY mode switch | `atcphy` mode-switch | USB mode only | none | broker op (m1n1 owns PHY registers) |
| DCP ownership | kernel `appledrm` | owns internal `dcp` | none | m1n1 owns `dcpext` too |
| Crossbar | mux framework | none | none | broker op |
| EDID/modes | DCP AV service / timing elements | iboot `getTimingModes` exists | none | broker returns EDID + modes to KMD |
| Port 0 | normal port | proxy link | skipped | disabled in assisted profile (`EnabledMask = 0x2`) |

### 3.3 Staged plan (details, preregistration drafts and recovery in HARDWARE_PLAN.md)

| Stage | Content | Smallest falsifiable checkpoint | Recovery |
|---|---|---|---|
| S0 | Read-only HPM register snapshot at the proxy, port 1, empty vs DP monitor | DATA_STATUS (or equivalent) changes between the two snapshots in the candidate bit positions; resolves U1 | none needed (no writes); power cycle |
| S0b | macOS reference capture (operator boots macOS): `ioreg` of AppleHPM / AppleATCDPAltModePort / dpxbar with the monitor on the left-front port | properties show pin assignment, lane count, link rate | reboot to proxy |
| S1b | ATC1 PHY into USB3+DP (pin D) via proxy op 0x1400 | crossbar/lane/power registers per atc.c | proxy reboot |
| S1c | `dcpext` boot + DPTX CONNECT 0x8010 through the ATC DPTX backend, REQUEST_DISPLAY, HPD (op 0x1402, `S1C_DPTX_BACKEND.md`) | CONNECT echoed; AP calls and modes recorded; resolves U5, informs U16 | proxy reboot |
| S1c2 | display-crossbar route `dispext0` -> ATC1 native PHY (op 0x1403, own code from the facts in `S1C_DPTX_BACKEND.md` 3.7/3.8), then the S1c measurement; only if S1c ends without AUX modes | route registers as planned; S1c outcome moves to AP calls / modes | proxy reboot |
| S1c3 | contingent on S1c2 rejecting the route: op 0x1402 with flags bit 0 answers AP calls inside the AFK command wait on the dcpext DPTX endpoint only (m1n1 9f5876e8, `S1C_DPTX_BACKEND.md` 3.10) | REQUEST_DISPLAY 0, calls served in wait, link training | proxy reboot |
| S1d | offline: `dcp_init()` for N instances (PIODMA DART and PMGR device per instance, optional dp2hdmi, PHY outside `display_config_t`), replacing the proxy-only bring-up | panel `dcp.o`/`display.o` behaviour unchanged (test or disassembly); S1c result reproduced through `dcp_init` | proxy reboot |
| S1 | m1n1-only, at the proxy, no guest: power `dispext0`, start `dcpext`, route `dispext0 -> atc1/dpphy`, PHY DP mode, DPTX connect + HPD, fixed mode, solid colour | the monitor shows the colour; firmware AP-call trace recorded; resolves U2, U3, U5, U7 | `dcp` stop + PMGR reset of DISPEXT_CPU0, PHY back to USB, reboot |
| S2 | Windows, cold plug, fixed mode, external target always reported connected while the link is up | second display in Settings with the fixed mode, internal panel unaffected | ordinary GPU recovery profile (package removal per AGENTS) |
| S3 | Hot plug + IRQ_HPD + EDID/modes through the port driver interface | 20 plug/unplug cycles without guest/DCP/USB hang; mode list = EDID | same as S2 |
| S4 | Port 0 and arbitration, standalone profile only | either port works; the second monitor waits until the first leaves | standalone recovery image |
| S5 | DP audio | after the audio session establishes the Windows audio model | - |
| TB | Thunderbolt / USB4 | declared out of reach (3.7) | - |

Acceptance from ROADMAP Phase 7 ("both ports and orientations") is
reinterpreted for J313 as "either port, both orientations, one display at a
time", because `display-crossbar0` has a single upstream endpoint.

### 3.4 Proposed changes to the GPU driver (for the architect)

None of these is implemented here; `drivers/apple-agx` is not modified.

1. **Second source and child.** `NumberOfVideoPresentSources = 2`,
   `NumberOfChildren = 2`; child 1 = `TypeVideoOutput`,
   `D3DKMDT_VOT_DISPLAYPORT_EXTERNAL`, `HpdAwarenessInterruptible`,
   `ChildUid = 1`. Contract: the internal panel keeps target/source 0 and its
   behaviour is unchanged when no external display is present (regression
   gate: current panel tests and DWM admission unchanged).
2. **Child status + EDID.** `DxgkDdiQueryChildStatus(1)` returns the
   alt-mode controller's `TargetConnected`; `DxgkDdiQueryDeviceDescriptor(1)`
   returns the EDID cached from the broker; changes are reported with
   `DxgkCbIndicateChildStatus`. Contract: never report connected before the
   broker's link result.
3. **VidPN.** Two paths, no clone; modes for target 1 from the broker's mode
   list; commit maps to a broker SET_MODE for the external pipe.
4. **Presents.** Source 1 presents through the same broker swap ABI with a
   target selector. Contract: a present to a disconnected target completes
   without touching hardware.
5. **Hot-plug events.** The alt-mode policy runs in m1n1 (D3 revision); the
   KMD consumes the broker's external-target events (connected /
   disconnected / link failed) and does not link `axd_altmode`.
6. **TDR / stop.** Tear down the external path in the order of
   `ReleasePipe` before resetting the engine.

### 3.5 Proposed changes to the m1n1 broker (for the architect)

The ABI is [BROKER_EXT_ABI.md](BROKER_EXT_ABI.md) **v2** (2026-11-13,
architect review accepted): N display instances (panel included), one 4 KiB
page each as its own ACPI memory resource, `CAP_DISPLAY_INSTANCES` count
field, present block with the panel layout, connector block (state, events,
EDID window, mode records with totals and colour, SET_MODE with settle
event) modelled and tested in `axd_extconn`, shared interrupt with
per-instance status. The list below is the earlier outline.

1. A versioned external-display extension of the scan-out broker (new
   capability bit, separate request slot) with requests `EXT_PHY_MODE(port,
   mode, flip)`, `EXT_ROUTE(port, dfp_port)`, `EXT_RELEASE_ROUTE`,
   `EXT_CONNECT(target)`, `EXT_HPD(level)`, `EXT_IRQ_HPD`,
   `EXT_RELEASE_DISPLAY`, `EXT_GET_MODES`, `EXT_GET_EDID`, `EXT_SET_MODE`,
   `EXT_PRESENT`, and broker IRQ causes `EXT_LINK_RESULT`, `EXT_HOTPLUG`,
   `EXT_LATCH`. Contract: every request has a receipt; requests on a port the
   broker does not own (port 0 in assisted mode) are refused.
2. `dcpext` lifecycle: power `DISPEXT_CPU0`, RTKit boot, endpoint start;
   reuse `dcp/dptx_port_ep.c` with an ATC backend implementing
   `AxdPhyOp` (activate/deactivate, link rate, drive) on the ATC `lpdptx`
   block, and `axd_dptx` as the AP-call model.
3. ATC PHY: DP / USB3+DP mode switching with orientation and DP lane
   tunables; must not disturb the USB controller owned by the guest beyond the
   lanes the alt mode removes.
4. `tps6598x_command`: bound the poll and fix/verify the "!CMD" comparison
   (2.4).

5. **Port-controller side (D3 revision):** reuse the USB session's m1n1
   Type-C state machine and mailbox (`src/hv_usb_typec.{c,h}` on m1n1 branch
   `usb/typec-dma-policy`, USB DESIGN 5.4: raw STATUS/DATA_STATUS/POWER_STATUS
   words, PHY_REQUEST/PHY_RESULT). The display extension adds the DP
   decisions of `axd_altmode` to that state machine (extend, do not fork):
   one HPM reader in m1n1, one PHY owner, `AxdEvPhyResult` fed from
   PHY_RESULT.
   Mailbox contract confirmed by the USB session (its DESIGN 5.4, commit
   5ae14894): EL2 writes PHY_PLAN 0x40 (bits 2:0 mode 0 OFF / 1 USB2 / 2 USB3 /
   3 DP / 4 USB3_DP, bit 8 HOST, bit 9 FLIPPED, bit 10 SUPERSPEED, bits 15:12
   reason 0 attach / 1 DP enter-reconfigure / 2 DP exit / 3 detach, bit 31
   VALID) and PLAN_SEQ 0x44; the guest echoes the plan in PHY_REQUEST 0x2c
   and REQUEST_SEQ 0x48; PHY_RESULT 0x30 (0 pending, 1 done, 2-8 refusals
   and failure, 8 = plan mismatch) becomes `AxdEvPhyResult`. Pin C/E: HOST=1,
   SUPERSPEED=0; pin D: HOST=1, SUPERSPEED=1; DP-only partner: HOST=0.
   Detach plan: mode 0, HOST/SUPERSPEED/FLIPPED clear, reason 3 (USB
   session DESIGN 5.4, commit 555f2827). Encoders: `AxdPhyPlanEncode`,
   `AxdPhyResultToEvent` (axd_altmode).

### 3.6 Mu / ACPI

No `i2c0`, HPM or `GpioInt` descriptors are emitted: m1n1 owns those (D3
revision). The port device `APPL0007` belongs to the USB session. AppleInput
keeps its resources but sees only the filtered GPIO view.

### 3.7 Thunderbolt / USB4: feasibility statement

Out of reach for this project phase. Reasons, each sufficient on its own:

1. **No Windows-bindable host router.** The Windows inbox USB4 connection
   manager binds a PCI USB4 host interface; the M1 ACIO is a platform device
   (`compatible = "acio"`) with a coprocessor (`acio-cpuN`, RTKit) and no PCI
   class code. Windows would need a complete third-party connection manager.
2. **Undocumented firmware protocol.** The ACIO M3 firmware interface, router
   configuration space use, path setup for PCIe/DP/USB3 tunnels and the
   `portmap`/fabric tunables have no public description and no local
   reference implementation (nothing in the Asahi snapshot; macOS implements
   it in ~40 classes).
3. **PCIe tunnelling** additionally needs a Windows driver for `apciecN`
   (root complex, MSI, hot-plug) plus per-device DART isolation for external
   DMA, i.e. a Kernel-DMA-Protection equivalent - a security requirement, not
   an option.
4. **DP tunnelling** (the `atcN-dpin*` adapters) depends on the same
   connection manager.

Precise scope (2026-11-13): **reachable** - DisplayPort alternate mode on
USB-C, one external display at a time (single `dispext0`), port 1
(left-front) in the assisted profile and either port in the standalone
profile; pin C/E = 4 DP lanes + USB 2.0, pin D = 2 DP lanes + USB 3; link
rates up to HBR3 per `atc.c` (unverified on J313); USB-C hubs and docks that
present DP alt mode; USB 2/3 on both ports (USB session). **Not reachable** -
Thunderbolt 3 / USB4 tunnelling of PCIe, DP and USB3 (TB-only displays such
as Pro Display XDR or UltraFine 5K, TB docks in TB mode, a second display
through MST/TB). The ATC PHY side of TBT/USB4 exists in Asahi `atc.c`
(modes TBT, USB4, pipehandler USB4 state) and `tipd` reports TBT/USB4
connections; what is missing is the ACIO connection manager (router config
space, the `acio-cpu` RTKit firmware protocol, path setup, hot-plug), a
Windows-visible PCIe root complex for `apciecN` with ECAM/MSI through the
vGIC, per-device DART isolation, and DP-IN tunnel routing through
`atcN-dpin0/1` (dpxbar DFP ports 1/2) with `DXGK_CONNECTION_USB4_INFO`.

What would change the verdict: a public or Asahi-proven ACIO connection
manager protocol, and a project decision to fund a multi-month effort. Until
then: USB-C DP alt mode monitors, USB-C docks in DP alt mode, and USB devices
work; Thunderbolt-only displays and docks do not.

### 3.8 Consequence of the DWC3 constraint for Windows (new, needs D6)

Windows today runs the inbox xHCI driver on `XHC1` (port 1) continuously,
on a PHY that m1n1 set to USB mode once at boot. Entering or leaving DP
alt mode (and, per `atc.c`, any orientation change, which selects a swapped
crossbar protocol) requires: stop xHCI and DWC3, switch the PHY, restart.
An ACPI-described `XHC1` cannot be stopped and restarted on demand by another
driver. Options for the USB session and the architect:

1. **Bus-driver model - chosen (D6):** realized by the USB session as the
   UrsCx client `AppleTypeCPort`, whose xHCI child (`URS\APPL0007&HOST`) is
   removed before and re-created after each PHY change; m1n1 enforces the
   order by refusing a PHY request while xHCI is mapped.
2. Keep `XHC1` in ACPI and accept that DP alt mode is only entered at boot
   (cold plug; m1n1 sets the PHY before Windows starts) - smaller, but no
   hot plug.
3. m1n1 switches the PHY under a running guest xHCI - rejected: it violates
   the `dwc3-apple` contract and the ownership split.

## 4. WHAT IS STILL UNKNOWN

| Id | Unknown | Resolves it | Blocks |
|---|---|---|---|
| U1 | ~~HPM bit map~~ **resolved from source** (tipd, section 2.2; `config/j313-hpm-cd3217-candidates.json` v2, `AxdHpmDecodeStatus`). Remaining: hardware confirmation, and whether DATA_STATUS bit 14 HPD IRQ is latched or must be taken from the DP Status VDO in DP_SID_STATUS | TBX-S0 | - |
| U1c | ~~"!CMD" byte order~~ **resolved from source**: little-endian 0x444d4321; m1n1 is wrong | - | m1n1 fix |
| U2 | ~~ATC PHY DP sequence~~ **ported** to m1n1 (`tbx/atcphy-import` 1a501976, host-tested); hardware run pending | TBX-S1 | S1 |
| U3 | Max DP link rate: `atc.c` has an HBR3 configuration and accepts 8100; not yet observed on J313 | TBX-S1 | max link rate reply |
| U14 | Does the DCPEXT firmware filter modes by a DP-to-HDMI converter's TMDS limit and the trained link bandwidth? | TBX-S1 with the dock: compare the mode list with the converter's DPCD caps | mode list |
| U15 | Does the firmware report a downstream monitor plug/unplug behind a converter (IRQ_HPD / SINK_COUNT) as a hot-plug callback? | TBX-S3 with the dock, monitor power-cycled | hot-plug through docks |
| U13 | Order of the ATC common tunables and eFuse trims: Linux 77cb8f2 expects `common-a` (before axi2af) and `common-b` (after); this m1n1's `kboot_atc.c` produces one `common` group plus `fuses`. `atcphy_adt.c` applies common tunables, then trims, before axi2af, and leaves common-b empty | trace macOS with m1n1 `proxyclient/hv/trace_atc.py`, or upstream m1n1 kboot_atc | USB3/DP lane quality |
| U4 | Meaning of drive-settings fields 5/7; Linux does not program them into the ATC PHY at all | TBX-S1 AP-call trace | none for ATC |
| U5 | `dcpdptx-port` command numbers and remote-port word on the J313 `dcpext` firmware (m1n1 C `core \| dfp << 4 \| die << 8 \| 1 << 15` vs proxyclient `unit \| port << 4 \| 1 << 8`) | TBX-S1c CONNECT echo (`connect_ret`) | S1 |
| U16 | Display-crossbar route for `atc1-dpxbar` (0x50304c000). Register sequence implemented as own code (m1n1 5a11d6c2, op 0x1403), order identical to Asahi `apple-display-crossbar.c` (GPL-2.0-only OR MIT; D8 allows taking it) and locked by test. Open: whether the route brings AUX/link training | TBX-S1c2 | S1 picture |
| U17 | Can the CD3217 be asked to pick DP pin C/E (4 lanes) for a multi-function partner, and does this dock offer C/E as UFP_D? | DP_SID_STATUS `mode_data` after attach (read-only); for the command, a macOS AppleHPM trace (no local primary source) | 4K60 |
| U6 | Does the HPM enter DP alt mode on its own, or does it need host commands (m1n1's `i2c.py` used `SWDF`/`SWSr`)? | TBX-S0 with monitor attached | port driver |
| U7 | `dcpext` state after iBoot on J313 (firmware loaded? running? IOMFB ABI version as internal 13.5?) | TBX-S1 first step (RTKit hello) | S1 |
| U8 | Absence of an inbox interface to forward alt-mode HPD to a WDDM driver; EDID block rules | full WDK docs on the builder | S2/S3 interface |
| U9 | ~~Does DP disturb `XHC1`?~~ **yes, by contract**: every PHY mode change needs DWC3/xHCI down (3.8) | D6 | S2/S3 |
| U12 | How the current Windows USB3 on port 1 copes with cable orientation, given m1n1 configures the PHY once (for the USB session) | USB session | - |
| U10 | DP audio path | audio session | S5 |

## PORTABILITY (operator requirement 2026-11-13: later ports to M2-M5)

Rule: no machine or SoC constant in driver logic; machine and SoC facts live
in tables generated from the Apple device tree, in per-family profiles, or
behind one backend per hardware generation. Enforced by
`test_no_machine_names_in_common_logic` (no J313/T8103 in
`drivers/apple-extdisplay/common/{src,include}`).

| What is SoC/machine-specific | Where it lives | What a port changes |
|---|---|---|
| Number of USB-C ports, their ATC instance, die, crossbar DFP endpoint and native DP DFP port; number of external pipes and which ports each reaches; DCP/disp paths, DARTs, IRQs, HPM bus and addresses, HPM interrupt pin | ADT -> `tools/tb_extdisplay/extract_contract.py` (discovery by compatible and phandle, no fixed paths) -> `config/<machine>-tb-extdisplay.json` -> `tools/tb_extdisplay/gen_platform.py` -> `platform/axd_platform_<machine>.h` (`AXD_PLATFORM`) | dump the ADT, run the two tools; no C change. Multi-pipe machines (M1/M2 Pro/Max/Ultra: several `dcpext`/`dispext`) and multi-die (Ultra) are expressed by `PipeCount`, `RouteMask` and `Die` |
| Port-controller bit layout | `AXD_HPM_PROFILE` (`AxdHpmProfileCd321x` for `usbc,cd3217`, `hpm-class-type` 10) | a variant adds a profile |
| Port-controller transport | the caller's (m1n1): I2C on M1/M2; SPMI on M3 (m1n1 `usb.c`: `nub-spmi-a0/hpm0`; Asahi `tipd/spmi.c`) | one transport backend in m1n1 |
| ATC PHY generation | m1n1 PHY backend imported from Asahi `atc.c` (D7): generations `T8103` and `T8122` (M3) with a per-generation table (lane-mode and crossbar register offsets, power-on sequence, RCAL wait), selected by ADT compatible (`apple,t8103-atcphy` / `apple,t8122-atcphy` in Asahi; ADT `atc-phy,<soc>`) | a new generation adds a table entry, or one backend if the sequence differs |
| Per-ATC DP crossbar (`atcN-dpxbar`) and display crossbar registers | m1n1 crossbar backend per SoC family (macOS has `AppleT8103/T8112/T600X/T602XATCDPXBAR` and `AppleT8112/T600x/T603x/T8132DisplayCrossbar` classes); topology and options from ADT (`ufp/dfp-endpoints`, `allows-dual-pipe`, `dpxbar-*`) | one backend per crossbar family |
| DCP firmware ABI | m1n1 owns DCP; IOMFB layouts are versioned there (m1n1 `dcp_iomfb_v13_5_abi`; Asahi `iomfb_v12_3/13_3/14_7`). DPTX remote-port encoding and AP calls are in `axd_dptx` (standalone `lpdptx` PHYs of M2 Pro/Max HDMI = atc values 4/5, `StandalonePhy`) | a new firmware = one versioned module in m1n1; the guest-visible broker ABI does not change (mode records carry an opaque DCP id) |
| Newer display pipeline (M4/M5) | not described by any local source (unknown) | a new m1n1 backend behind the same broker present/connector blocks; the KMD and the policy stay |
| Number of displays (panel + external pipes) | broker `CAP_DISPLAY_INSTANCES` and the generated ACPI page list; m1n1 builds one instance per pipe from the ADT crossbars (`AXD_PLATFORM.PipeCount`) plus the panel | more pipes (M1/M2 Pro/Max/Ultra, later SoCs) = more instance pages; no layout or KMD change |
| Crossbar presence and routing | `AXD_PLATFORM` route masks from the ADT `display-crossbar*` nodes; a SoC without a crossbar is a table where each pipe reaches exactly one port | table only |
| External-display coprocessor vs a newer display stack | m1n1 backend behind the instance page (present + connector blocks); the guest sees only the broker | one m1n1 backend per display-stack family |
| Mailbox / broker register layouts | versioned ABIs with capability bits (`BROKER_EXT_ABI.md`, USB session DESIGN 5.4) | none, unless a capability is added |
| Thunderbolt (if ever) | ACIO/`apciec` per port, discovered by the same extractor | out of scope (3.7) |

Machine names remain only in tables and evidence: `config/j313-*.json`,
`platform/axd_platform_j313.h`, `HARDWARE_PLAN.md`, test fixtures.

## Decisions (2026-11-12)

Made by the architect session ("Архитектор"), not by the user, except D1
(user) and D7 (pending with the user).

* **D1 (user):** fetch Asahi `atcphy`/`tipd` - done.
* **D2 - YES:** m1n1 owns the external display hardware (`dcpext`, crossbar,
  ATC DP PHY, DPTX callbacks) behind a versioned extension of the existing
  scan-out broker. Conditions: a new capability bit and ABI version; no
  behaviour change for a guest that does not negotiate it; a refusal code for
  every op; hot-plug reaches the guest as an event the KMD turns into a
  child-status notification; defined state after guest reset and TDR. A
  `dcpext` stack inside Windows is not pursued.
* **D5 - YES in principle:** second source / second child, classic
  child-status model, `D3DKMDT_VOT_DISPLAYPORT_EXTERNAL`, interruptible HPD.
  Section 3.4 stays a proposal; the KMD work is scheduled after the GPU
  performance target and must be written against the driver as it is then
  (two display layers per source, normal DWM path, DirectFlip segment,
  per-allocation geometry checks; display contract in
  `investigation/GPU_CURRENT_STATE.md` on `gpu/memory-latency`).
  `drivers/apple-agx` is not edited from this work.
* **D6 - end state is hot-plug.** "DP only at boot" is allowed only as the
  first verification stage, labelled as such with its list of missing
  features. The end-state owner of a Type-C port is ONE port driver (USB
  session) that receives the port-controller events, asks m1n1 for the PHY
  mode change, and controls the lifetime of the xHCI function under it (stop
  before the PHY switch, restart after) - the bus-driver model of 3.8. This
  work consumes that driver's alternate-mode notification; the interface is
  settled with the USB session in the shared coordination note, and only
  disagreements go back to the architect.
* **D8 - decided by the user, 2026-11-14** (relayed by the architect): Asahi
  Linux code whose SPDX offers a permissive option (MIT/BSD or a dual licence
  with one) may be taken under it with attribution, from now on; GPL-only
  files stay behaviour descriptions for our own code. Rules, SPDX survey and
  what was applied: [LICENCE_NOTE_asahi_permissive.md](LICENCE_NOTE_asahi_permissive.md).
  S1c2 stays own code; its order is locked against the Asahi crossbar
  sequence by a test (m1n1 c8797f2f).
* **D7 - decided by the user, 2026-11-13** (relayed by the architect; the
  operator's answer to "Можно ли взять код порта Type-C из Asahi с указанием
  авторства?" was "Да, бери"): the Asahi ATC PHY code (`atc.c`) is taken
  into m1n1 under its BSD-2-Clause option with attribution, as
  LICENCE_NOTE_atcphy.md proposes; GPL-only files (`tipd`, `dwc3-apple`)
  stay facts-only. The same approval covers the USB session's use of that
  PHY code.
  **Done 2026-11-13:** m1n1 branch `tbx/atcphy-import` (first 1a501976
  on `usb/typec-dma-policy`; now 6aa51371 + c3636260 on the bench line
  `usb/u1-observe-bench` 2a5f4e88, with the USB entry points named after the
  Linux callbacks; the USB session's development line `usb/port-dev` builds
  on it, so later atcphy changes branch from there): `src/atcphy.c`
  (BSD-2-Clause, original copyright and header kept, provenance with
  atc.c sha256), `src/atcphy_compat.h`, `src/atcphy_api.inc`,
  `src/atcphy.h` (m1n1 API), `src/atcphy_adt.c` (ADT regions per ATC
  compatible, tunables, eFuse trims), tables moved from `kboot_atc.c` to
  `src/atc_tunables.c`, `3rdparty_licenses/LICENSE.BSD-2.atcphy`, host test
  `tests/atcphy_test.c`. Compiles and links in the m1n1 build; not called by
  any runtime path yet; not run on hardware. Nothing GPL-only was imported.
* **D7 - not the architect's:** importing `atc.c` code under its
  BSD-2-Clause option is a licence decision for the user; see
  [LICENCE_NOTE_atcphy.md](LICENCE_NOTE_atcphy.md). Until answered: facts
  only, no code import.
* **D3 - revised decision (architect, 2026-11-12, supersedes the GpioClx
  decision below):** m1n1 owns the AP GPIO block; the guest gets a filtered
  view limited to the keyboard's pin 195 (configuration and interrupt bits);
  pin 106 belongs to m1n1 (real interrupt if EL2 allows it, polling only as a
  labelled first stage). Reasons: the USB session showed that the port
  controller's I2C transport and the ATC PHY stay in m1n1 (consistent with
  D2: one owner of the PHY), so the only consumer of pin 106 is m1n1, and raw
  guest access to all 212 SoC pins is itself a security defect. The Windows
  port driver is the USB session's UrsCx client; it receives port events and
  alternate-mode notifications through m1n1's versioned mailbox and requests
  PHY modes there. This design consumes the same port-controller state inside
  m1n1 for DisplayPort entry and exit.
* **D3 first decision - SUPERSEDED 2026-11-12** by the revision above
  (kept for the record): the AP GPIO block
  (0x23c100000) gets one owner, a Windows **GpioClx controller driver**,
  described in ACPI as a GPIO controller. Consumers declare standard
  resources: AppleInput's pin 195 as `GpioIo`, the port controllers' shared
  level-low pin 106 as `GpioInt` (consumer: the USB session's port driver).
  A private interrupt interface on AppleInput is rejected. New driver or
  AppleInput's GPIO part split out is an implementation choice; required:
  one GpioClx controller, no second writer of the block. Constraints: staged
  migration whose first stage changes nothing functional for AppleInput (the
  controller claims the block and AppleInput becomes a `GpioIo` consumer in
  the same package, with a recovery artifact keeping today's AppleInput);
  m1n1's identity map of the block is unchanged; the controller driver is in
  the USB session's plan. Open check for whoever writes it: confirm against
  Microsoft's GpioClx documentation that per-pin selection among the block's
  7 interrupt group lines (AIC 190-196) is expressible; no gap is known
  from the sources here.
* **m1n1 `tps6598x_command` defect:** fixed in the owning layer with a
  regression test by the USB session's m1n1 branch (it owns the port
  controller's USB side); not fixed here.
* **Hardware:** TBX-S0 (read-only) only after the architect's signal.

### D3 fact: who owns the AP GPIO block today

The AP GPIO block (`/arm-io/gpio`, `gpio,t8101`, 0x23c100000 size
0x100000, 212 pins, 7 interrupt groups on AIC 190-196) is owned by the
**Windows AppleInput driver (APPL0001)**:

* m1n1 only passes the whole block through to the guest:
  `m1n1_windows/src/hv_apple_input.c:112` (`map_identity(... ap_gpio_base,
  ap_gpio_size)`), called from `hv.c:207`.
* Mu assigns it to APPL0001 as a memory resource:
  `mu/Platform/MacBookAirMid2020Pkg/AcpiTables/J313AppleInput.asl.inc:14-17`
  (`QWordMemory ... 0x23C100000-0x23C1FFFFF`).
* The Windows driver maps it and programs pin 195 (0xc3, SPI enable/reset):
  `drivers/apple-input/windows/src/device.c:7-11` (expected bases),
  `drivers/apple-input/windows/src/gpio.c:15-20` (`AiGpioSetReset` writes the
  pin register), `drivers/apple-input/windows/include/j313_apple_input.generated.h:10-12`.
* AppleInput's own interrupt is not on this block (`Interrupt ... 0x361`,
  `J313AppleInput.asl.inc:22-24`; nub GPIO).

Consequence under the architect's rule (owner stays the same layer, the other
pin is routed through it): HPM pin 106 (level-low, shared by both HPMs) must
be served by the AppleInput driver - either AppleInput becomes a GpioClx
controller for the AP block and the port driver gets a standard `GpioInt`
resource, or AppleInput exposes a private pin-106 interrupt/ack interface.
The AP block's interrupts arrive on its group lines (AIC 190-196), which no
guest driver claims today. (This consequence was overtaken by the D3
revision: m1n1 owns the block and pin 106; AppleInput gets a filtered view.)

## Open decisions

* **D1** ~~Download permission~~ granted 2026-11-12 and done (see Sources).
* **D7** Licence of `atc.c` code: with the user (LICENCE_NOTE_atcphy.md).
* D2, D3, D5, D6 decided (Decisions above); D4 is moot after the D3
  revision (no guest-to-guest interface).

## Offline implementation in this branch

| File | Purpose |
|---|---|
| `drivers/apple-extdisplay/common/include/axd_hpm.h`, `src/axd_hpm.c` | HPM 4CC command sequencer (transport-free, bounded poll, fail-closed), 9-byte interrupt bitmaps, STATUS/DATA_STATUS decoder and status-diff -> normalized events |
| `.../axd_altmode.[ch]` | DP alt-mode policy for two ports and one pipe: pin assignments, PHY modes bracketed by USB stop/start, crossbar, DPTX, target actions, teardown order, arbitration |
| `.../axd_dptx.[ch]` | DCP DPTX remote-port word, link-rate codes, AP-call responder with PHY operations |
| `tools/tb_extdisplay/adt.py`, `extract_contract.py` | stdlib ADT parser and sanitized contract extractor (`/arm-io` ranges translation) |
| `config/j313-tb-extdisplay.json` | J313 contract generated from the live ADT |
| `config/j313-hpm-cd3217-candidates.json`, `tools/tb_extdisplay/hpm_decode.py` | evidence-labelled HPM register map; decoder refuses unverified fields |
| `tools/tb_extdisplay/stage0_hpm_readout.py` | TBX-S0 read-only snapshot tool (write attempts raise before reaching I2C) |
| `tests/axd_extdisplay_test.c`, `tests/test_tb_extdisplay.py` | host tests (ASan/UBSan, `-Wconversion`), contract cross-check against Asahi DT, regeneration from the live ADT |
