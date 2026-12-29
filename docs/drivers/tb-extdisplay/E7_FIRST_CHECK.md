# E7: the first hardware check of the external monitor

Draft, 2026-12-29. Nothing here has been built or run. It is a plan, not a result.

**Question:** does a monitor that is plugged in while Windows runs get a picture through
our own driver, and does the panel come back when it is pulled?

## What must exist first

E4 alone cannot light a monitor. Missing today:

| Part | What | Contract |
|---|---|---|
| Mu image | tables `APPT` and `APDP`, resources of the port, pipe rows and lines 469 and 481 in `APPL0002`, reset method `DRST` | E3_PORT section 10, E4_DISPLAY section 9 |
| m1n1 image | leaves port, PHY and `dart-usb` alone when the table says "Windows"; the power domains stay on; the interrupt rows | E1_OWNERSHIP sections 2 and 5 |
| Two signed packages | `AppleTypeCPort`, and the GPU driver with E4 on the standing base | E3_PORT, E4_DISPLAY |
| Review | independent reading of the four parts together; the build rules as build errors | architect |

Both images are started from the Mac. Nothing is written to the ESP.

## The check: two starts

The hub stays in the USB-C port all the time, because the guest's network cable is on it.
Only the **monitor's cable at the hub** is plugged and pulled. That changes one thing: the
hub's "monitor there" signal. The PHY mode should already be set by then [HYP]; if it is not, USB devices on the
hub drop out once, and SSH over Wi-Fi must be ready for that.

**Start 1: new images and packages, all switches off, no monitor.**
`ExtDisplay`, `PortOwner`, `UsbDartOwner` = 0.
Pass: everything as before (panel, GPU without an error code, USB and network on the hub),
`Wom1DisplayExtHidden` above 0, no `Wom1DisplayExtPipes`. This proves that the way back works before
anything new runs. If it fails, stop.

**Start 2: the three switches on, no monitor plugged in.**

| Step | Pass | If not, look at |
|---|---|---|
| a. Windows starts | panel, USB and network as before; `Wom1DisplayExtPipes` = 1; `Wom1DisplayExtPort` = 0 | `...Table`, `...Start` (pipe); events of the port driver (port) |
| b. Monitor cable into the hub | within 10 s Windows shows a second screen at its preferred size | no second screen: link or EDID; second screen but black: flips |
| c. A window is dragged across, 60 s | both screens show it, panel not slower to the eye | `...CommitMs`, `...CommitStatus`, counters per source |
| d. Cable out | the window is back on the panel within 5 s, no error, `...Expired` and `...Dead` absent | those two |
| e. Cable in again | as b | as b |

Read once in start 2, without a further run: the no-write bit in the pipe's tables (D6), flips
without planes (D8), the order of mode list and hot-plug message (E2_STATE).

The 10 s and 5 s are limits for this sheet, not measured values.

**Not in this check:** the whole hub in and out, duplicate, second screen only, other sizes,
games, sleep, lid. Each comes later on its own.

## Way back

1. Pull the monitor's cable. The panel never depends on the monitor.
2. `ExtDisplay`, `PortOwner`, `UsbDartOwner` = 0, one restart: the state of start 1.
3. The standing GPU package and the standing port package.
4. The standing Mu and m1n1 images. With these the tables are gone, and the new GPU driver
   behaves like the old one even if it is still installed.

Machine hangs or both screens dark: receipts cannot be read then. Power off, start the
standing images (4), read the receipts over SSH, then 2 and 3.

## What Pavel does

* Has the hub and the monitor that already showed a picture (EXP2477) at the MacBook, and leaves
  the monitor's cable out of the hub until asked.
* Plugs and pulls that cable when asked: in, out, in.
* Says what both screens show at each step.
* Holds the power button if the machine hangs.
