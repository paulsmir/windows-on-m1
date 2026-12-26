# E3: the USB-C port driver owns its hardware

Status: design, 2026-12-26. Offline only. Follows the accepted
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
5. DWC3 clean-up, DWC3 into reset, PIPE to the dummy, USB 2 PHY off.
6. DART: entries stay (they name fixed memory), nothing is freed.
7. PHY off.

Up:

1. Domain on (ACPI), PHY to the wanted mode.
2. USB 2 PHY to host while DWC3 is in reset; release the reset; DWC3 core start
   as host; PIPE to USB 3 if the mode has it.
3. DART: check or install the tables, invalidate, then only `PortTypeDfp` to UrsCx.
4. DP: `DpAvailable(epoch, lanes)`, then HPD changes. The KMD claims the port,
   which routes the crossbar.

HPD changes and link-rate changes touch neither USB nor the mode.

### When something does not answer

| Case | Reaction |
|---|---|
| KMD does not release | after 200 ms go on; its later calls carry an old epoch and are refused |
| Windows does not finish the USB removal | **wait, without limit; the PHY stays as it is.** A program may hold a USB disk. Switching the PHY under a running xHCI can hang the machine [SRC Asahi]. DP is then not offered; the state is recorded |
| xHCI not halted after role None | wait up to 1 s, then treat as above |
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
| missing, inconsistent, unknown version | does not start |

m1n1 skips its set-up only when it reads the same field as `Windows`. Switches
in the service's `Parameters`, default off: `PortOwner` (whole design),
`UsbDartOwner`, `DpAltMode`. With `UsbDartOwner` off the driver refuses the
`Windows` field, since nobody would own the DART.

## 5. Interrupts and the shared bus

* The port controllers share GPIO pin 106, level low. Conditions 5b (b) and (c) of
  E1 apply: only this pin is written; 1000 calls that are not ours end in
  reading once per second; a port not marked as ours gets no bus access.
* The interrupt handler only masks and wakes the worker. All I2C runs in the
  worker at PASSIVE.
* **Line 627 (I2C) is not needed.** A transfer is at most 64 bytes and is polled
  with a limit, as in m1n1. This drops one of the four m1n1 rows of E1 (M1).

## 6. `dart-usb`

Two instances, streams 0 and 1. The tables map guest memory below 4 GiB that
the platform table lists as owned by Windows: device address = guest address,
physical address from the low window. Tables are built once and never change, so
no unmapping is needed while Windows runs. A lost power domain needs only the
registers again.

M5 stays in m1n1: it hides the 64-bit capability from the USB driver. Without it
Windows would use memory above 4 GiB, which this DART cannot address.

## 7. Interface to the KMD

As in E1 section 3, with two rules from E2: every request carries `epoch` and
returns `Busy`, then one answer; the KMD runs its core after each answer. The PHY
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

These tests cannot show that the PHY trains a real link or that UrsCx behaves
as assumed. That is E7.

## 9. Open

| # | Question | Settled by |
|---|---|---|
| P1 | Order that switches the crossbar route off | Asahi's crossbar driver for facts; m1n1 has only the connect order |
| P2 | Child access after halt (section 3) | hardware |
| P3 | Does UrsCx keep the parent in D0 while the child exists | hardware; the driver holds a power reference meanwhile |
| P4 | An address limit in ACPI that would make M5 unnecessary | documentation, then hardware |
| P5 | Two lanes or four after a wake of the monitor behind a hub | hardware |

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
