# E1: Windows owns the external display (J313, USB-C DisplayPort)

Status: accepted by the architect on 2026-12-26 (84de5ad17) with conditions, which
section 5b answers. Offline only; nothing here has run.
Follows Pavel's order of 2026-12-25 (plan `.local/DRIVER-PLAN-2026-12-25.md`,
rule 2: the hypervisor does as little as possible). It replaces decisions D2,
D3 and D6 of [DESIGN.md](DESIGN.md) and the instance-page path
([BROKER_EXT_ABI.md](BROKER_EXT_ABI.md), [INSTANCE_PAGE_S1PB.md](INSTANCE_PAGE_S1PB.md)),
which stay as reference material.

Marks: **[HW]** measured on J313, **[SRC]** read in source or ADT,
**[DOC]** Microsoft documentation, **[HYP]** not proven yet.

## 0. The result

1. The Windows GPU driver owns the external display pipe: the `dcpext`
   coprocessor, its mailbox, both DARTs, modes, frames.
2. A Windows Type-C port driver owns everything between the pipe and the
   plug: port controller, ATC PHY, crossbar, USB controller globals.
3. Both speak the hardware's own registers. The same code would run on a
   machine without a hypervisor.
4. m1n1 gets one new thing: four interrupt rows. It does not start, stop,
   configure or serve the external display. Its present USB set-up of port 1
   moves to the port driver (M4); one register mask stays (M5).
5. The largest unproven part is the IOMFB endpoint on `dcpext`. Our hardware
   has only shown it announced (EXP2397). The picture of EXP2477 used the
   iBoot endpoint, which has no per-frame completion we can use for Windows.

## 1. Who owns each block

| Block | Address / line (J313) | Owner | Why, with source |
|---|---|---|---|
| dcpext ASC mailbox and CPU control | 0x271c00000, mailbox +0x8000; AIC 469 | GPU KMD | Swap completion must reach `DxgkCbNotifyInterrupt` from the miniport's own ISR; flips arrive at device IRQL |
| dispext0 registers | 0x270000000, 0x271320000, 0x271344000, 0x271800000 | GPU KMD (hands ranges to DCP) | DCP asks the host to map them by index (Asahi `dcpep_cb_map_reg`) [SRC] |
| dart-dispext0 | 0x271304000; AIC 481 | GPU KMD | Frame buffers are mapped here. Not locked [HW EXP2477]; the ADT marks it `never-lock` [SRC] |
| dart-dcpext | 0x27130c000; AIC 481 shared | GPU KMD | Locked by iBoot [HW EXP2418, EXP2477]: TTBR/TCR are read-only, page tables stay writable. See section 4 |
| Bandwidth scratch and doorbell | 0x23b3d0000, dcpext word 0x18, doorbell word 6 | DCP firmware, address given by the KMD | Asahi `apple,bw-scratch = <&pmgr_dcp 0 5 0x18>`; the panel uses 0x14 [SRC] |
| Power domains and resets | PMGR words, section 5 | ACPI methods, called by the owning driver | Shared parents need a reference count, which ACPI PowerResources give |
| Port controller (HPM1) | I2C0 0x235010000, address 0x3f; AIC 627 | Port driver | Runs USB-PD itself in firmware; the host only reads state and acknowledges |
| Port controller interrupt | AP GPIO 0x23c100000, pin 106; AIC 190-196 | Port driver | AppleInput's interrupt is on the *nub* GPIO (AIC 330), so no line is shared [SRC] |
| ATC PHY 1 | tunables in the ADT `atc-phy1` | Port driver | The PHY may not change mode while DWC3 runs (Asahi `dwc3-apple.c`) [SRC], so one owner must hold both |
| Display crossbar of port 1 | 0x50304c000, domain `ps_atc1_usb` | Port driver | One block per port, in the port's power domain [SRC] |
| DWC3 globals, xHCI lifetime | 0x502280000; AIC 857 | Port driver (URS parent), child = inbox `usbxhci` | Same DWC3 rule |
| dart-usb1 | AIC 861; power gate 0x143 | Port driver, before it creates the xHCI child (decided 2026-12-26, conditions in 5b) | m1n1 programs it only once per boot (M4). A port that powers off and on needs it again. The port driver builds the same 32-bit view from the platform table |
| DP audio stream | `dp-audio1`, power gate 0x46, DMA through SIO | Audio line; KMD supplies the link side | Asahi `dpaudio1`: `dmas = <&sio 0x66>` [SRC]. Section 8 |
| Port 0 (HPM0 0x38, `atc0`) | | nobody in the bench profile | It carries the m1n1 proxy link. A table row, not a rule in code |

### Why the DCP code lives in the GPU driver and not in its own driver

WDDM needs one adapter for both screens: clone, moving windows between
screens and games on the second screen all use one set of allocations. The
vertical-sync report has to come from the miniport's interrupt context. A
separate DCP driver would add a cross-driver call on every flip and every
sync. The DCP code is still a separate library with no Windows types.

## 2. What stays in m1n1

| # | Item | Reason |
|---|---|---|
| M1 | Four level-triggered rows in `hv_irq_routes`: 469 (mailbox), 481 (DART faults), 627 (I2C0), one AP GPIO group (proposal: group 0, 190). **627 is probably not needed**: the port driver polls the I2C bus (E3_PORT.md section 5). Its row stays until E7 has proved that on the machine | Windows needs a GIC, Apple has an AIC. m1n1 opens an AIC line for the guest only if the line has a row, and reopens a level line at end of interrupt only if the row says level (`hv_vgic.c`, `hv_irq_route_level_eoi_target`) [SRC] |
| M2 | CPU start (PSCI), stage 2, timers | Existing; not specific to this driver |
| M3 | Standalone profile only: one stage-2 map of the iBoot page-table region | The assisted profile already maps it: the launcher maps RAM up to 0xa00000000 and removes only 0x9df708000-0x9e1337fff and 0x9e6e20000-0x9ffe1ffff [HW, launch logs]; the tables of both DARTs are at 0x9ffeac000-0x9fff04000. The standalone runtime maps only up to `ram_end` [SRC `hv_autonomous_runtime.c`] |
| M4 | Existing USB code on port 1, to be switched off when E3 is used: at the first enable of line 857 m1n1 resets the xHCI and programs both `dart-usb1` instances (`hv_prepare_j313_xhci_handoff`, `hv_prepare_j313_xhci_darts`) | Not a permanent remainder. It is needed today because the inbox USB driver knows nothing of the DART, and because Windows sees a low memory window that the DART does not. It runs **once per boot** (`static int state`), so it cannot restore the DART after the port loses power. The port driver must take it over |
| M5 | m1n1 hides the 64-bit addressing bit (`HCCPARAMS1.AC64`) of the USB controller when Windows reads it | The DART accepts 32-bit addresses only, and the inbox USB driver would otherwise use memory above 4 GiB [SRC `hv_usb_dma_policy.h`]. A Windows driver cannot change what the inbox driver reads from the register. It is a capability read, not the data path. Possible way out: an address limit in the ACPI IORT table [HYP], to be checked in E3 |

Proposal for M1: use the AIC number as the guest number (469 -> 469). These
numbers are free in the GSIV registry, and a later chip needs only its own
ADT values. The launch contract holds 32 rows; `hv_launch_budget.h` needs the
new owner. Accepted provisionally on 2026-12-26. E7 checks the numbers in its
exact images against the generated AGX rows, the launch contract rows and Mu's
ACPI, and enters them in the registry.

**Not** in m1n1, against the earlier design: DCP start, RTKit, AFK, DPTX,
modes, frames, crossbar, PHY, HPM, the instance pages at 0x300030000 and the
port mailbox at 0x300020000. Existing trap code for them stays unbuilt.

**Honest note on safety.** A driver that writes DART tables can make a device
read or write any memory. The SSD and audio drivers already work this way by
decision. For USB the earlier design refused it (threat D1 of the USB line).
Today's m1n1 view of `dart-usb1` is a translation, not a protection: it maps
all guest memory in the 32-bit view for the device. The port driver would
use the USB line's stricter plan (guest memory below 4 GiB only). What is
lost by moving it is that a faulty Windows driver could also reach m1n1's own
memory. **Decided on 2026-12-26: the port driver owns it**, under the
conditions in section 5b.

## 3. Drivers and files

| Part | Content | Used by |
|---|---|---|
| `drivers/apple-dcp/core` (new, portable C, no Windows types) | ASC mailbox, RTKit, AFK/EPIC, DPTX port, AV/EDID, IOMFB with a per-firmware ABI table, mode list, swap engine, DART t8020 tables | GPU KMD now; the internal panel later |
| `drivers/apple-dcp/core/data` | Chip and firmware rows | same |
| GPU KMD `render-admission/src/display_ext*.c` | Mapping, ISR/DPC/worker glue, VidPN, children, flips | |
| `drivers/apple-typec` (existing, extended) | I2C0, GPIO pin, HPM, ATC PHY, crossbar, DWC3 globals, URS client | |
| `drivers/apple-extdisplay/common` (existing) | `axd_hpm`, `axd_altmode` move to the port driver; `axd_dptx`, `axd_extconn` to the DCP core | |

The core is a non-blocking state machine: `dcp_core_isr` (drain the mailbox
FIFO into a ring), `dcp_core_run` (advance states, no waits), and deadlines
that the caller turns into timers. Reasons: flips come at device IRQL, and
SET_MODE took 0.4 to 0.5 s on our monitor and is allowed 8.5 s. While a command
waits, the core must keep serving the firmware's own calls; EXP2442 failed
until that was so [HW].

Code sources: our m1n1 modules (MIT; `dcp_iomfb_*`, `afk.c`, `rtkit.c`), the
dual-licensed Asahi DCP files (MIT option), Asahi `atc.c` (BSD-2 option,
already imported). GPL-only files (`tipd`, `dwc3-apple.c`,
`pinctrl-apple-gpio.c`) are read for facts only.

### Backends: a part can change owner without a new design

Two seams, both plain C tables of functions:

| Seam | Used by | Backends |
|---|---|---|
| `display_pipe_ops`: start, stop, list modes, set mode, present, power, sync anchor, events | the KMD's WDDM code, for every pipe including the panel | **broker** (the panel today, through m1n1's scan-out page); **dcp** (the core below; external pipe now, panel later); **model** (host tests) |
| `dcp_hw_ops`: mailbox send and receive, DART map and unmap, power and reset, time, buffers | the DCP core | **direct** (registers and ACPI); **model** (host tests); **m1n1** only as a stopgap, if one block cannot move in time |

The port driver has the same split: `port_hw_ops` for I2C, PHY, crossbar,
DWC3 and `dart-usb1`. If the architect keeps `dart-usb1` in m1n1, only that
one entry gets an m1n1 backend.

Rules: WDDM code never asks which backend it has. A backend reports what it
can do (planes, scaling range, formats, idle sync) as data. The choice is made
once at start, per pipe, from the platform table and the switch. Moving the
panel later means replacing its broker backend by the dcp backend; the WDDM
code and the mode logic stay.

### Interface between the two drivers

The port driver publishes a device interface; the KMD opens it through PnP
arrival notification and `IRP_MN_QUERY_INTERFACE`. Every call is at PASSIVE
level; results that need hardware time come back through the event callback.

| KMD -> port | Meaning |
|---|---|
| `GetState(epoch)` | attached, DP mode, pin assignment, lane count, HPD level, flipped |
| `AcquireDp(pipe)` | claim the port for a pipe: route the crossbar |
| `SetLink(rate, lanes)`, `SetDrive(lane, swing, pre)` | carry out the DPTX calls of the DCP firmware |
| `SetActive(on)` | DP lanes on or off |
| `ReleaseDp(epoch)` | KMD has stopped the link; the port may change the PHY |

| Port -> KMD | Meaning |
|---|---|
| `DpAvailable(epoch, lanes)` | PHY is in DP mode and stable |
| `Hpd(epoch, level)` / `HpdIrq(epoch)` | plug state of the monitor behind the hub; short pulse |
| `DpGoing(epoch, deadline)` | cable removed or role change. KMD stops the link and answers `ReleaseDp`; after 200 ms the port continues without it |

`epoch` increases on every attach. A late answer from an earlier attach is
ignored. This is what makes "unplug at any moment" testable.
If the port driver is absent, the GPU driver runs with the panel only.

## 4. Memory and DARTs

* `dart-dispext0`: the KMD builds its own tables (not locked). Stream 0 =
  frames, stream 4 = PIODMA. IOVA range 0 to 0xfc000000 [SRC].
* `dart-dcpext`: keep iBoot's L1 table and L2 tables, add entries. L1 entries
  may point at new L2 tables in Windows memory; m1n1 does the same on this
  locked DART (`dart_get_l2`) [SRC, HW EXP2477]. Before the first write the
  driver checks that TTBR matches the ADT region `pt-region-0`; otherwise it
  refuses to start the pipe.
* Firmware image: iBoot already loaded it (text at 0x800220000, data at
  0x9e2338000). A segment missing in the DART is mapped from the ADT
  `segment-ranges` followed by a coprocessor reset, as `dcp_ext.c` does.
* Page size is 16 KiB in the DART and 4 KiB in Windows. Frame buffers and
  message buffers are allocated and mapped in 16 KiB units.
* Address translation: guest and physical addresses are equal except for one
  low window. Its base, size and backing go into the platform table
  (section 6), so the driver computes the address and needs no hypervisor
  call. Without a hypervisor the window size is 0.
* A buffer leaves the DART only after the swap that replaced it has completed
  and the TLB was invalidated.

## 5. Power, start, stop

Power words belong to the PMGR block, which also holds unrelated devices.
Mu emits ACPI PowerResources for the display and port domains and one reset method per
coprocessor. The drivers contain no PMGR layout. The KMD calls methods
through `DxgkCbEvalAcpiMethod`, so display power follows the monitor and not
the adapter's D-state.

**The reset method, for Mu in E7.** One 32-bit word, `DISPEXT_CPU0`. On T8103 it
is at 0x23B700378: ADT `/arm-io/pmgr`, `ps-regs` entry 5 plus `addr_offset` 15
times 8 [SRC, live ADT]; Linux has the same offset (`power-controller@378`,
`t8103-pmgr.dtsi`). Mu takes the address from the ADT, not from this text.
Sequence of m1n1 `pmgr_reset_device`, plus the read-backs:

1. Read. If bits 7:4 (actual state) are not 0xF, return failure, write nothing.
2. Read, set bit 10 (DEV_DISABLE), write.
3. Read, set bit 31 (RESET), write. Read back: bit 31 must be 1, else go on
   with 5 and 6 and return failure.
4. Wait at least 10 us (`Stall`).
5. Read, clear bit 31, write.
6. Read, clear bit 10, write. Read back: bits 31 and 10 must be 0 and bits 7:4
   must be 0xF, else return failure.

Every write has bits 9:8 (history) as 0, as in Linux `pmgr-pwrstate.c`. No other
bit changes. The method is serialized with the power methods of the same word.
After it the driver itself reads the CPU control register. That the read-back in
step 3 shows the bit on this machine is not measured yet [HYP].

**`RMX` is never switched off.** It is the parent of both `DISP0_FE` (the
internal panel) and `DISPEXT_FE` [SRC, live ADT]. ACPI's reference count does
not know the panel, which m1n1 still drives, so counting alone would black
out the internal screen when the monitor is unplugged. The external pipe's
off-list is `DISPEXT_CPU0` and `DISPEXT_FE` only. The Mu generator emits an
off method only for a domain that `pmgr_closure.py --switchable` allows
(section 5b, d).

| Event | Order |
|---|---|
| First start, or start after a crash | power on -> **reset dcpext first** -> check DARTs -> map -> start CPU -> RTKit -> endpoints -> IOMFB. The reset comes first because a previous owner may have left it running with old addresses |
| Monitor attached at boot | port driver finds DP in the HPM before it creates the xHCI child: PHY mode -> DWC3 -> PIPE -> xHCI -> `DpAvailable` -> crossbar -> DPTX connect -> HPD -> mode list -> `DxgkCbIndicateChildStatus` |
| Attached later | as above, but USB on that port stops first if the PHY mode must change. Devices on the hub disconnect and return once |
| Removed | `DpGoing` -> child reported disconnected -> frames completed without hardware -> DPTX disconnect or 200 ms -> crossbar off -> PHY |
| Monitor off (D3 of the target) | IOMFB power state off; coprocessor may sleep |
| System sleep | all targets off -> IOMFB off -> RTKit sleep -> DARTs saved -> power off. Wake is the start order, then the last mode |
| GPU reset (TDR) | the AGX engine restarts; the DCP pipe keeps the last frame. The pipe is restarted only if it is itself faulty |
| Driver stop, restart, shutdown | same as sleep, plus the reset pulse; the CPU is confirmed stopped and only the driver starts it |
| Bugcheck, reset | see section 5a |

## 5a. Boot owner, handover, crash (architect's three conditions)

**The internal screen is a different pipe.** It has its own coprocessor, DARTs
and power domains (`DISP0_*`), and m1n1 keeps driving it through all of this.
Taking the external pipe is therefore not a display handover; nothing on the
panel's path changes hands. Only two things are shared, and each has a rule:

* power domain `RMX`: never switched off (above);
* the register pages 0x23b3d0000, 0x23b738000, 0x23bc3c000: written only at
  the external pipe's own words. Measured: in all 11 recorded connect and
  frame runs with this guard (EXP2427 to EXP2477) the external pipe ran and
  no watched word on these pages changed [HW]. Those runs used m1n1 code and
  the iBoot endpoint; the first Windows test repeats the guard.

| Block | 1. Owner at boot | 2. Handover, panel stays lit | 3. Windows crashes in between |
|---|---|---|---|
| DCP (`dcpext`) | iBoot loads the firmware. m1n1 and Mu do not start it. Powered, no user [HW census EXP2949] | KMD resets it, then starts it. The panel's `dcp` is a separate processor | It keeps showing the last frame from memory that a crashed Windows no longer reuses. The chip reset stops it |
| DARTs (`dart-dcpext`, `dart-dispext0`) | iBoot's tables; `dart-dcpext` locked | KMD adds entries to the first, installs its own tables in the second, both before the DCP starts. The panel uses `dart-dcp` and `dart-disp0` | Old entries point at frames and message buffers. The driver never frees those while the pipe runs, so a half-finished handover cannot expose reused memory |
| PHY (`atc-phy1`, crossbar) | m1n1 powers it and sets a dummy pipe (`usb_phy_bringup`); Mu starts USB 2/3 for the firmware menu | Port driver takes it before the USB child exists. Not on the panel's path. USB on this port drops once if the PHY mode changes | The link stays as it is or goes dark. The panel is not affected. The next boot starts from the chip reset |
| PMGR | m1n1 at start; its standing image sets SoC performance states and restores them at reset | No handover of the block. ACPI methods change only the listed external and port domains | Words keep their last value. External domains left on cost power, not function. The panel domains are never in any list |
| Type-C controller (HPM1) | Runs its own firmware from power-on and has already negotiated power and DP mode. m1n1 masks its interrupts and unmasks them for unused ports before Windows starts | Port driver reads the state, then clears and unmasks events. Reading does not disturb the contract | It keeps the contract and charging without a host. Unread events wait. Its state survives the chip reset (cold plug depends on this) [HYP for every hub] |

**What follows a crash.** A bugcheck, a shutdown and the watchdog all end in a
SoC watchdog reset, after which iBoot starts again (`hv_psci_reset_system`,
`hv_exc.c`) [SRC]. There is no path where a new Windows starts beside a pipe
left running by the old one, except a chainload without reset, which the bench
rules already forbid. As a second guard the KMD always resets the pipe before
using it. The bugcheck path does nothing to the external pipe: the stop screen
is on the panel, and one more register write at that moment only adds risk.

**The handover itself fails.** Each step has a deadline. On the first failure
the KMD resets the pipe, releases the port, records the step and reports the
monitor as not connected. The GPU driver and the panel continue. A second
failure in the same boot leaves the pipe off until the next start.

**m1n1 build rule.** The optional power-saving code `HV_PMGR_PS_UNUSED` gates
`DISPEXT_*` as unused, and `HV_LEVER_PS_AUTO_ALL` changes the same words. An
image for this driver must not contain the `DISPEXT` group. The current
Makefile check covers only the old `TBX_DCPEXT` flag; E7 moves it to the new
interrupt-row flag. It is a build error there, not a note.

## 5b. The architect's further conditions

**a. Stop and update inside one Windows session.** The order is fixed:

1. No new frames; wait for the last swap or its deadline.
2. Reset the pipe (`DISPEXT_CPU0`) and read back that the coprocessor does not run.
3. Remove every entry the driver added: L2 entries first, then its L1 entries.
4. Invalidate the TLB of both DARTs and wait until it is no longer busy.
5. Only now free frames, message buffers and L2 tables.

If step 2 or 4 is not confirmed, nothing is freed. The memory stays allocated
until the machine restarts, the driver records it, and a new start is refused.
Losing some megabytes is better than a device that writes into reused memory.

| Event | Who removes the entries |
|---|---|
| Driver stop, driver update, disable | KMD, steps 1 to 5 |
| Next start, whatever happened before | KMD: a reset pulse, then proof that the coprocessor's CPU does not run. While it is stopped, every entry of `dart-dcpext` outside the ADT's `segment-ranges` is cleared and the TLB invalidated, and `dart-dispext0` gets new tables. Only then the CPU starts. (Corrected in E2: the DART registers are in the domain under reset, and access to them during the reset is unproven. m1n1 uses the same order; accepted by the architect. The backend checks that the CPU is stopped before its first DART write; if the check fails it writes nothing and does not start.) |
| Bugcheck, restart, power loss | the chip reset stops the pipe; iBoot writes its tables again; then the row above |

**b. GPIO.** The port driver writes only the registers of pin 106 and clears
only its status bit. Five other devices use pins of the same block: Touch ID
(104), wireless (136, 196) and audio (182, 183) [SRC, ADT]. A pin chooses its
group in its own register, so:

* at start the driver reads, without writing, the group and mode of all pins.
  If another enabled pin uses the chosen group, it does not connect the
  interrupt and reads the port controller once per second instead;
* if the line fires while the bit of pin 106 is clear, the handler returns
  "not mine". A level line would then fire for ever, so after 1000 such calls
  in a row the driver disconnects it, records the pin that caused it and
  changes to reading once per second. Hot plug is then slower, not lost.

**c. I2C0.** Only the two port controllers sit on this bus: HPM0 at 0x38 and
HPM1 at 0x3f, both behind one interrupt pin [SRC, ADT]. HPM0 belongs to the
port with the m1n1 link. No other Windows driver has the bus. m1n1 uses it
before Windows starts, and **also while Windows runs if it was built with
`HV_USB_TYPEC_OBSERVE`** (`hv_usb_observe.c` reads both controllers from the
hypervisor tick) [SRC]. Two users would break each other's transfers, so an
image for this driver must be built without that flag; E7 makes it a build
error next to the `DISPEXT` rule. The transfer function takes a port
index and looks up the address in the platform table. A port whose row is not
marked "owned by Windows" gets **no bus access at all, also no read**, because
even selecting a register is a write on the bus. One consequence: the shared
pin can stay active because of HPM0. That is the case of condition b.

**d. Power domains.** `tools/tb_extdisplay/pmgr_closure.py --switchable`
computes from the ADT which domains an owner may switch off: only those that
no other device uses, directly or through a parent, and that have no child
whose user is unknown. A test runs it on this machine's tree.

| Owner | May switch off | Must stay on, with other users |
|---|---|---|
| External pipe | `DISPEXT_CPU0`, `DISPEXT_FE` | `RMX` (panel, camera) |
| Port 1 | `ATC1_USB` | `ATC1_COMMON` (Thunderbolt, PCIe of the port), `ATC1_USB_AON` |
| I2C0 | none | the bus serves HPM0 as well; its parents `SIO`, `SIO_BUSIF` serve keyboard, audio and more |

No domain of the panel, of the proxy port or of storage is in the second
column; the test asserts it.

**dart-usb1.** The port driver maps only memory that Windows owns, below
4 GiB, never m1n1 or firmware ranges; the ranges come from the platform table.
Without a complete and consistent table it does not start. It has its own
switch (`UsbDartOwner`). One profile bit in the platform table names the
owner: m1n1 skips its set-up when the bit names Windows, the driver refuses to
start when it does not. Both check it, so there are never two owners in one
boot. m1n1's set-up stays as the way back until E3 has passed on hardware.

**e. Recordings.** Inventory: U7. **f. Order:** E2, E3, then E4 on a KMD base
that the architect names. **g. Panel:** stays with its broker until the
external display has passed on hardware.

## 6. Firmware (Mu) and ACPI

1. `APPL0002` gets the dispext0, dcpext, DART and page-table ranges and lines
   469 and 481. **All three interrupt lines of the GPU driver arrive as
   message 0 (EXP2272)**, so the ISR reads each source's status register. The
   KMD's resource parser accepts one edge and at most one level line today
   and must learn to match lines by table, before any Mu with new lines ships.
2. `APPL0007` replaces `XHC1` as parent of the USB controller of port 1 and
   gets I2C0, the GPIO block, PHY, crossbar, DWC3 and lines 190, 857 (627 probably not, see M1).
3. A platform table (custom ACPI signature, read through the standard
   firmware-table interface) carries what the ADT knows: PHY tunables and
   fuse trims, `segment-ranges`, page-table regions, pipe-to-port links, the
   low memory window. Built by Mu from the live ADT.
4. All of it sits behind one build flag; with the flag off the tables are
   byte-identical to today.

## 7. Windows functions

Each has its own switch under the service's `Parameters` key (the device key
is emptied at start, EXP3291). Default is off until its test passes.

| Function | Switch | How |
|---|---|---|
| Whole external pipe | `ExtDisplay` | off: no mapping, no new child, driver as today |
| Plug at boot | `ExtColdPlug` | section 5 |
| Plug while running | `ExtHotPlug` | port events; child status at DISPATCH or below |
| Extend, second screen only | `ExtExtend` | 2 sources, 2 targets, all documented topologies |
| Duplicate | `ExtClone` | one source, two paths [DOC]; the allocation is mapped in both DARTs; each path scales on its own |
| All EDID modes and rates | `ExtModes` | list from DCP, cross-checked with EDID; default is the preferred timing |
| Scaling | `ExtScaling` | DCP scales per plane: down to 1/2, up to 4x (Asahi `plane.c`) [SRC]; our panel code uses 2x both ways. Outside that range the mode is not offered |
| Rotation | `ExtRotation` | no DCP rotation found in Asahi [SRC]. Windows asks the driver to rotate in `DxgkDdiPresent` when the Rotate flag is set [DOC]: a GPU copy. U4 |
| 10 bit | `ExtDeepColor` | colour modes from DCP; offered only if link and monitor allow |
| Pointer | `ExtPointer` | software pointer first; second DCP plane needs at least 32x32 on screen [SRC] |
| Full-screen flips, games | `ExtFlip` | swap engine, latest frame wins, completion from DCP |
| Sleep and wake | `ExtSleep` | section 5 |
| GPU reset | `ExtTdr` | section 5 |
| Lid closed | `ExtLid` | Windows policy turns the panel target off; the driver only has to accept a topology without target 0 |
| Audio through the monitor | `ExtAudio` | section 8 |
| Panel: other resolutions | `PanelModes` | the broker already scales a smaller source on the panel; the KMD has the scaled-mode code. E5 completes the list and the way back |

**Vertical sync.** DCP reports completed swaps, not idle refreshes. When
Windows enables sync without new frames, the KMD produces it from a timer
locked to the last completed swap and the mode's period.

**Link limits.** Two lanes at 5.4 Gb/s carry 8.64 Gb/s of pixels. 3440x1440
at 60 Hz needs about 7.7, 4K at 30 Hz about 7.1. 4K at 60 Hz needs about 12.8
and does not fit. At 8.1 Gb/s two lanes carry 12.96, so 4K at 60 Hz would
barely fit if hub and monitor train at that rate; not measured. The driver
filters modes by the trained link, not by these examples.

## 8. Audio

The DCP side (format list, start, stop) belongs to the core and is E6 work.
The samples travel through the SIO coprocessor, which has no Windows driver
yet. So "sound through the monitor" needs a SIO driver from the audio line.
E6 delivers the interface and says so; it cannot deliver sound alone.

## 9. Unknowns, and what settles each

| # | Unknown | Settled by |
|---|---|---|
| U1 | IOMFB on `dcpext` with our firmware | Asahi does it on t8103; our 13.5 ABI runs the panel. First hardware step with `ExtDisplay` |
| U2 | Three interrupt lines on one WDDM adapter | Same test, counters per source |
| U3 | A GPU miniport using another driver's interface | Documentation check in E3; fallback is a shared export library |
| U4 | Rotation: source size for 90/270, meaning of identity-only support | The pages read do not say. E5: WDK headers, then a test on the panel |
| U5 | ACPI PowerResources that write PMGR words | Offline AML evaluation in E2, then hardware |
| U6 | Whether the port driver may own `dart-usb1` (section 2) | Settled 2026-12-26: yes, with the conditions in 5b |
| U7 | Raw recordings of IOMFB traffic on `dcpext` | Inventory done: no raw recording exists. The EXP24xx files hold decoded calls and modes only. Real *values* are available: macOS publishes the DCP's mode list and the EDID of the same monitor model as EXP2477, now a test fixture. The byte form is still rebuilt from Asahi's description. A raw recording needs one bench run |

## 10. Corrections to the plan

1. "Power on before start" is not needed in m1n1 for this pipe.
2. E2 "tested on recorded exchanges" holds for RTKit, AFK and DPTX only as
   far as recordings exist (U7).
3. The "memory protection" item of rule 2 does not apply to USB today (M4,
   section 2).
4. E6 audio depends on a SIO driver of the audio line.
5. Moving the **internal panel** from m1n1 to Windows uses the same core but
   should follow the external monitor's hardware test. It is the only screen
   that works today. Until then the panel keeps its broker.
6. Hot plug interrupts USB devices on the same hub once, whenever the PHY mode
   changes. In the bench profile this includes the guest's network cable.

## 11. Stages

| Stage | Deliverable | Offline proof |
|---|---|---|
| E2 | DCP core, chip table, firmware ABI table | Host tests against a firmware model and available recordings; fault injection at every step |
| E3 | Port driver without m1n1 mailbox | Model of HPM, PHY, DWC3; removal injected after every single step |
| E4 | KMD: resources, ISR, children, topologies, flips | Host tests of each DDI; compile on the builder |
| E5 | Modes, scaling, rotation, 10 bit, panel modes | Every listed mode set and reverted in the model |
| E6 | Sleep, reset, lid, pointer, mixed scale, audio interface | One test per case |
| E7 | Independent review, signed package, Mu image, m1n1 rows, test sheet, way back | Flags off gives the current behaviour |

First hardware checkpoint (after E7, with Pavel): monitor attached before
start, `ExtDisplay`, `ExtColdPlug` and `ExtExtend` on, everything else off.
Pass: the desktop extends at the preferred mode. The receipt names the last
state reached, so a failure points to one layer. Way back: `ExtDisplay=0`,
then the standing GPU package, then the standing Mu and m1n1 images.

## PORTABILITY

* Counts of pipes, ports, lanes and planes are data. No chip or machine name
  in logic.
* Rows per chip: DART type (t8020 here; t6000 and t8110 exist in m1n1),
  mailbox type, stream numbers, crossbar type, PHY type, bandwidth words.
* Rows per firmware: IOMFB method numbers, structure sizes. 12.3, 13.3 and
  14.7 layouts exist in Asahi; ours is 13.5.
* M4 Pro: port controllers, PHY, DCP firmware layout and interrupt controller
  version are **unknown** here. Nothing for it is claimed. It needs its ADT
  and a source for each block first.

## Sources read

J313 ADT; `config/j313-tb-extdisplay.json`; Asahi `t8103.dtsi`, DCP driver,
`atc.c`, `dwc3-apple.c`, `pinctrl-apple-gpio.c`; m1n1 `19cceb9d`; GPU branch
`arch/next-3132`; USB design on `claude/driver-usb-0460ed`; WDK 26100
`dispmprt.h`, `d3dkmddi.h`; Microsoft pages "Supporting Rotation in a Display
Miniport Driver", `DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH`,
`DXGKDDI_QUERYCONNECTIONCHANGE`, `DXGKDDI_SETTIMINGSFROMVIDPN`; experiments
EXP2272, 2397, 2418, 2442, 2443, 2477, 2484, 3291.
