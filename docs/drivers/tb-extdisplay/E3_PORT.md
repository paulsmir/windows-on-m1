# E3: the USB-C port driver owns its hardware

Status: built and tested offline, 2026-12-26 (section 8). Never installed, never run on
the machine. Follows the accepted
[E1_OWNERSHIP.md](E1_OWNERSHIP.md) (sections 1, 3, 5, 5b). Extends
`AppleTypeCPort` from the USB line (`7b3fdc8e`), which today only follows a
mailbox of m1n1. That mode stays in the driver as the way back.

Marks: **[HW]** measured, **[SRC]** source or ADT, **[DOC]** Microsoft,
**[HYP]** not proven.

## 1. Shape

| Part | Where | Origin |
|---|---|---|
| Port core: decides what happens next | `drivers/apple-typec/core` | new; no Windows types, no addresses, no machine names |
| PHY sequences | `drivers/apple-typec/phy` | our m1n1 `atcphy.c` (Asahi `atc.c`, BSD-2 option, import approved 2026-11-13) |
| I2C transfer, crossbar plan, DWC3 start | `drivers/apple-typec/hw` | our m1n1 modules (MIT) |
| Port controller registers | `drivers/apple-extdisplay/common` `axd_hpm`, `AxdPinAssignment` | exists |
| `dart-usb` tables | `drivers/apple-dcp/core` `dcp_dart` | exists (E2) |
| Machine table `APPT` | `drivers/apple-typec/hw/atc_table` | new; the firmware builds it from the ADT in E7 |
| PHY, USB controller, crossbar, DARTs, port controller of one port joined | `drivers/apple-typec/hw/atc_backend` | new |
| Windows glue: URS, interrupt, worker, interface for the KMD | `drivers/apple-typec/windows` | extended |

The PHY code uses GNU C (`void *` arithmetic, statement expressions), which the
Windows compiler refuses. The port of it is mechanical. Proof: both files run on
the same fake registers through every mode change, and the lists of accesses
must be equal.

## 2. The core compares, it does not follow events

An event can be lost, doubled or late, and a cable can move at any moment. So
the core keeps two things per port:

* **Wanted**: computed from the port controller's status words only;
* **Actual**: what the driver itself has done to the hardware.

`Run` takes the next single step from Actual towards Wanted and returns the
time of the next deadline. A cable pulled halfway only changes Wanted; there is
no table of "event X in state Y".

Wanted = { attached, epoch, PHY mode, flipped, USB host, DP lanes, HPD }

| Controller says | PHY mode | USB host | DP lanes |
|---|---|---|---|
| nothing attached | off | no | 0 |
| attached, we are device | off | no | 0 |
| USB 2 / USB 3 | USB2 / USB3 | yes | 0 |
| DP pin D | USB3 + DP | yes | 2 |
| DP pin C or E | DP | yes, USB 2 only | 4 |
| other DP pins, Thunderbolt, USB4 | as USB without DP | yes | 0 |

A new attach must be stable for 500 ms (Asahi's debounce); a detach counts at
once.

### Order of steps

Down, whenever the PHY mode or orientation must change, or the cable is gone:

1. DP in use: `DpGoing(epoch)` to the KMD; wait for `ReleaseDp` or 200 ms.
2. Crossbar off.
3. USB in use: `Detach` to UrsCx; wait for role None.
4. **Prove that xHCI has stopped**: `USBCMD.RS = 0` and `USBSTS.HCH = 1`.
5. DWC3 clean-up (`SUSPHY`), PIPE to the dummy and USB 3 PHY off while the core still
   runs, then DWC3 into reset. The PIPE clock comes from the PHY, so the reset is last [SRC Asahi].
6. DART: entries stay (they name fixed memory), nothing is freed.
7. PHY off.

Up:

1. PHY to the wanted mode. The power domains are on already (section 10).
2. USB 2 PHY to host while DWC3 is in reset; release the reset; DWC3 core start
   as host; PIPE to USB 3 if the mode has it.
3. DART: write our stream, close all others, then only `PortTypeDfp` to UrsCx.
4. DP: `DpAvailable(epoch, lanes)`, then HPD changes. The KMD claims the port,
   which routes the crossbar.

HPD changes and link-rate changes touch neither USB nor the mode.

### When something does not answer

| Case | Reaction |
|---|---|
| KMD does not release | after 200 ms go on; its later calls carry an old epoch and are refused |
| Windows does not finish the USB removal | **wait, without limit; the PHY stays as it is.** A program may hold a USB disk. Switching the PHY under a running xHCI can hang the machine [SRC Asahi]. DP is then not offered; the state is recorded |
| xHCI not halted after role None | after 60 s the driver stops it itself; asleep after 1 s, because the host sleeps before its parent |
| Windows never creates the USB host | after 5 s `Detach`, then 10 s in which a late host may still come |
| A host appears after it was told to go | told to go again, once |
| PHY step times out | port off, one retry; then the port rests until the next detach |
| I2C fails | keep the last state, retry with 10, 100, 1000 ms; never "nothing attached" because of a failed read |

## 3. What Windows does not tell us

The Microsoft pages for UrsCx do not state [DOC, read 2026-12-26]: whether
`EvtUrsSetRole` comes before or after the USB child is created or removed; a time
limit for it; what a failure does; how parent and child power states relate.

The design needs none of these answers:

* the hardware is ready **before** `PortTypeDfp` is reported, so either order of
  creation works;
* before the PHY is touched the registers must prove that xHCI has halted (step
  4), whatever the order of the callback;
* `EvtUrsSetRole` only records the role and wakes the worker. It never waits.

The 60 s in section 2 are the one place where time replaces proof: if role None comes before
the removal, the removed host's driver still has to stop its controller, and it gets a minute for
that. A controller that runs longer is taken as abandoned [HYP].

One risk stays: a child that still reads registers after it halted, while we go
on to step 5 [HYP]. Test on hardware: 100 unplugs under load with the time from
role None to the last child access. Until then the driver waits 100 ms between
step 4 and step 5.

`PortTypeDfp` and `Detach` that follow each other quickly are not documented
either. The core reports the next one only after UrsCx confirmed the last role.

## 4. One owner per boot

One field of the platform table names the owner of a port: `m1n1` or `Windows`.

| Owner field | Driver |
|---|---|
| Windows, table complete | this design |
| m1n1 | today's mailbox mode, no access to port registers |
| no table, or the port is not in it | mailbox mode too; it needs m1n1's mailbox with its magic number |
| table inconsistent or of an unknown version | no port starts |

m1n1 skips its set-up only when it reads the same field as `Windows`. Switches
in the service's `Parameters`, default off: `PortOwner` (whole design),
`UsbDartOwner`, `DpAltMode`. With `PortOwner` or `UsbDartOwner` off the driver refuses the
`Windows` field, since nobody would own the hardware. The decision is one function,
`atc_choose_mode`, tested for all combinations.

## 5. Interrupts and the shared bus

* The port controllers share GPIO pin 106, level low. Conditions 5b (b) and (c) of
  E1 apply: only this pin is written; 1000 calls that are not ours end in
  reading once per second; a port not marked as ours gets no bus access.
* The interrupt handler only masks and wakes the worker. All I2C runs in the
  worker at PASSIVE.
* A port is a member of the pin from before its controller may use the pin until after it
  was told to stop. Any device of the pin serves all members.
* A pin that is of no use (given up, or another pin uses our interrupt group) is masked and the
  interrupt is reported inactive to Windows, else a level nobody lowers would repeat for ever.
* The pin is open again only after every port on it has read its controller. If 8
  rounds in a row find nothing, a controller that is not ours holds the pin: it stays masked and
  the ports are read once per second. The same if another pin uses our interrupt group.
* **Line 627 (I2C) is not needed.** A transfer is at most 64 bytes and is polled
  with a limit, as in m1n1. This drops one of the four m1n1 rows of E1 (M1).

## 6. `dart-usb`

Two instances, streams 0 and 1. The tables map guest memory below 4 GiB that
the platform table lists as owned by Windows: device address = guest address,
physical address from the low window. Tables are built once and never change, so
no unmapping is needed while Windows runs. A lost power domain needs only the
registers again.

Mu leaves every stream of these DARTs in bypass. The driver closes all streams except
ours. Memory of Windows that the table does not list makes the start fail. The DARTs are
closed at the end of D0 exit, while they surely have power. If one does not confirm that, its
tables are never freed.

M5 stays in m1n1: it hides the 64-bit capability from the USB driver. Without it
Windows would use memory above 4 GiB, which this DART cannot address.

## 7. Interface to the KMD

`drivers/apple-typec/shared/include/apple_port_interface.h`. As in E1 section 3, but simpler
than planned: a request returns its answer directly. The answer is never late, so `Busy` is not
needed; the glue of the KMD turns it into the answer its core expects. Every request carries
`epoch`. A call from inside the callback is refused, not a deadlock. The PHY
carries out link rate only. Lane count follows the mode, and the drive levels
are answered but not programmed, as in Asahi [SRC].

## 8. Tests

* PHY: equal access lists for all mode pairs, both orientations.
* Core against a model of controller, PHY, DWC3, xHCI, UrsCx and KMD. Rules the
  model enforces: no PHY change while xHCI runs or the PIPE is on USB 3; no
  xHCI child without DART, DWC3 and PHY; no crossbar without DP mode; no bus
  access for a foreign port; nothing for an old epoch.
* At every step of the life: unplug, replug, flip, other mode, failed I2C,
  failed PHY step, late or missing answers of UrsCx and KMD.
* Mutation check as in E2: each safeguard removed once.

Done 2026-12-26 (`tests/test_apple_typec_port.py`, `tests/test_atcphy_port.py`,
`tests/test_apple_typec.py`, `tests/test_usb_acpi.py`):

| What | How |
|---|---|
| PHY | access lists equal to m1n1's for all mode pairs |
| I2C, controller, crossbar, DWC3 | same writes as m1n1's modules on one register model |
| Core | 20 kinds of fault at every step, and stories (held disk, late host, sleep, ...) |
| Table, joined hardware part | each contradiction refused; whole life on a register model with rules |
| Windows part (`own_port.c`) | the real file with a model of the kernel calls: lives, sleep with power loss, silent or foreign controller, 3000 random cable changes, two ports that start and stop at random on one pin and one bus, each call that can fail |
| Independent review | nine findings, all settled: seven by code with a test, two by this contract (power domains, 60 s) |
| Safeguards | 115 removed one at a time; those no test noticed are listed below |
| Compiler | ARM64, `/W4 /WX` and the driver rules of `/analyze`: no warnings; Inf2Cat clean |

Removed without a failing test, because nothing goes wrong: clearing the pin's latch before
opening it (one more interrupt).

These are model tests, not recorded proof. They cannot show that the PHY trains a real link or that UrsCx behaves
as assumed. That is E7.

## 9. Open

| # | Question | Settled by |
|---|---|---|
| P2 | Child access after halt (section 3) | hardware |
| P3 | Does UrsCx keep the parent in D0 while the child exists | hardware; the driver has no idle power-down, so only the system sends it to sleep |
| P4 | An address limit in ACPI that would make M5 unnecessary | documentation, then hardware |
| P6 | Is `EvtUrsSetRole(None)` called for a host that Windows never created | hardware; the 10 s rule covers a no |
| P8 | Does an interrupt reported inactive stop a level that nobody lowers, and does the framework activate it again after a sleep | Microsoft's pages do not say; hardware, by a wrong pin in the table |
| P7 | Does a device of UrsCx answer the KMD's interface query | hardware, before E4 uses it |
| P5 | Two lanes or four after a wake of the monitor behind a hub | hardware |

## 10. What E7 has to supply

| Part | Contract |
|---|---|
| Mu: table `APPT` | `drivers/apple-typec/hw/atc_table.h`; from the ADT, with the tuning values and fuse trims m1n1 reads. Fuses only by 32-bit reads |
| Mu: `_CRS` of the port | `tools/usb/gen_port_acpi.py`: xHCI window, xHCI interrupt, shared pin interrupt, then the port's pages. Bus and pins only in the table |
| m1n1 | reads the owner field; with `Windows` it leaves port, PHY, `dart-usb` and pin 106 alone and lets the guest reach those pages; keeps M5 |
| **Power domains** | The driver touches none. Before Windows starts, m1n1 switches on the domains of `atc-phy`, `dart-usb`, `usb-drd`, the crossbar and the I2C bus (today `usb_phy_bringup`) and they stay on. If Mu later gives the device `_PR0`, all of them must be on before D0 entry and until D0 exit has returned. A read in a domain that is off can hang the machine |
| Interrupts | 857 (xHCI) and 190 (pin 106) checked in the exact images and entered in the registry; 627 (I2C) probably not needed, but not freed before E7 has shown it |

## PORTABILITY

Data per chip: PHY generation and register blocks, crossbar generation, DART
format, I2C type, controller profile. Data per machine: ports, addresses, pins,
owner field, memory ranges. Port count is the table's. T6000 and later chips need
their own verified rows; nothing for them is claimed.

## Sources read

m1n1 `19cceb9d`: `atcphy.c`, `atcphy_adt.c`, `tbx_dpxbar*.c`, `i2c.c`, `usb.c`,
`hv_usb_dwc3_seq.c`, `hv_vgic.c`; USB design and driver at `7b3fdc8e`; Asahi
`atc.c`, `dwc3-apple.c`, `tipd` as cited there (GPL files for facts only); WDK
26100 `UrsDevice.h`, `UrsTypes.h`; Microsoft pages `EVT_URS_SET_ROLE`,
`UrsReportHardwareEvent`, `UrsSetHardwareEventSupport`, `UrsDeviceInitialize`,
"USB Dual Role Driver Stack Architecture".
