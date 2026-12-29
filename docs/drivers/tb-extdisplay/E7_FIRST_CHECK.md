# E7: the first hardware check of the external monitor

Draft, 2026-12-29, corrected the same day after two reviews. The m1n1 images are built offline
(E7_FIRMWARE.md section 2), the Mu image of the reviewed state and the signed packages are not (E7_STATUS.md). Nothing here has run. It is a plan, not a result.

**Question:** does a monitor that is plugged in while Windows runs get a picture through
our own driver, and does the panel come back when it is pulled?

## What must exist first

| Part | What | Contract |
|---|---|---|
| Mu image | tables `APPT` and `APDP`, resources of the port, pipe rows and lines 469 and 481 in `APPL0002`, reset method `DRST` | E3_PORT section 10, E4_DISPLAY section 9 |
| Two m1n1 images | M1: the pipe only (mark 0x54580100). M2: the pipe and the port (0x54580102) | E1_OWNERSHIP sections 2 and 5 |
| Two signed packages | `AppleTypeCPort`, and the GPU driver with E4 on the standing base | E3_PORT, E4_DISPLAY |
| Kit | holds the SHA-256 of both m1n1 images, of the Mu image and of both packages, and starts nothing with another one | below |
| Review | independent reading of the four parts together; the build rules as build errors | architect |

Both images are started from the Mac. Nothing is written to the ESP.

**Mu and m1n1 belong together.** An m1n1 that gives the port away with a Mu that does not know it would show
Windows a USB controller that nobody has prepared. The new Mu reads the mark by itself, so it fits every m1n1. The
standing Mu fits only the standing m1n1. The kit therefore pins the pair, not each file alone.

## Order of installation

The standing GPU driver accepts exactly five memory rows and at most one level-triggered line
(`lifecycle.c`, `interrupt.c`). The new Mu adds three rows and two lines. With the new Mu under the standing driver the GPU
device would not start, and the panel would be left with the basic driver.

1. Standing images. Install the E4 GPU package, check its hash, restart, check the panel and the GPU.
2. Standing images. Install `AppleTypeCPort` with its three switches 0.
3. Only then the new Mu with M1: start 1.

## The check: three starts

The hub stays in the USB-C port, because the guest's network cable is on it. Only the **monitor's cable at the
hub** is plugged and pulled. That changes one thing: the hub's "monitor there" signal. The PHY mode should
already be set by then [HYP]; if it is not, USB devices on the hub drop out once.

| | Mu | m1n1 | `ExtDisplay` | `PortOwner` | `UsbDartOwner` | `DpAltMode` | First time for |
|---|---|---|---|---|---|---|---|
| Start 1 | new | M1 | 0 | 0 | 0 | 0 | the new rows, hidden by the driver |
| Start 2 | new | M1 | **1** | 0 | 0 | 0 | the pipe: reset method, its DARTs, its processor |
| Start 3 | new | M2 | 1 | **1** | **1** | **1** | the port, then the picture |

`DpAltMode` = 0 makes the port treat every monitor as plain USB. Without it start 3 could not show a picture.

### Start 1: everything new is there and off

| Pass | Where |
|---|---|
| `HV: /arm-io/dcpext: processor stopped, mailbox empty`; both DARTs without bit 31 in `error`; lines 469 and 481 `low` | m1n1 log |
| `owner mark 0x54580100` | m1n1 log |
| `EXT: result 1, reason 0` | Mu log |
| `Wom1DisplayExtHidden` = 5, no `Wom1DisplayExtTable` (it is written only for a table that was refused), no `Wom1DisplayExtPipe1` | registry |
| panel, GPU without an error code, USB and network on the hub as before | Windows |
| **Wi-Fi:** the network cable is pulled once, and a login over Wi-Fi works; cable in again | SSH |

If m1n1 finds the pipe not quiet, it does not give it away: the mark is 0 and Windows sees nothing new. That is
safe, and the check stops there: a line that stays up and that no driver serves would keep a processor busy for ever.

The Wi-Fi login is a gate for start 3. If the port driver fails there, the hub has no USB, and Wi-Fi is the only way
in.

The port must stay with m1n1 in starts 1 and 2: once it is given to Windows, the standard USB controller is
hidden, and with `PortOwner` = 0 nobody would serve it.

### Start 2: the pipe alone

One change: `ExtDisplay` = 1. The driver resets the pipe at the start, also without a port, and proves that it is
silent. USB and the network stay on today's path.

| Pass | Where |
|---|---|
| `Wom1DisplayExtStart` = 0, `Wom1DisplayExtPipes` = 1 | registry |
| `Wom1DisplayExtPipe1`: `ResetAnswer` = 1, `ResetStep` = 4, `Dead` = 0, `Failures` = 0, `Stage` = 0 | registry |
| no `Wom1DisplayExtDead`, no `Wom1DisplayExtExpired` | registry |
| panel, GPU, USB and network as before | Windows |

`Wom1DisplayExtPipes` alone proves nothing: it also counts a pipe that could not be stopped.

### Start 3: port and monitor, no monitor plugged in at first

| Step | Pass | If not, look at |
|---|---|---|
| a. Windows starts | panel, USB and network as before; the pipe as in start 2; `Wom1DisplayExtPort` = 0; `Stage` = 4 (port held) or 1 (offered) | events of the port driver |
| b. Monitor cable into the hub | within 10 s Windows shows a second screen at its preferred size; `Stage` = 9 | the stage where it stopped, next table |
| c. A window is dragged across, 60 s | both screens show it, panel not slower to the eye | `...CommitMs`, `...CommitStatus`, counters per source |
| d. Cable out | the window is back on the panel within 5 s, no error, `...Expired` and `...Dead` absent | those two |
| e. Cable in again | as b | as b |

| `Highest` in `Wom1DisplayExtPipe1` | It ended at |
|---|---|
| 0 or 1 | no port: port driver, `DpAltMode` |
| 2 | the pipe's processor did not come up: `LastFailure` |
| 3 | the port was not given to the pipe |
| 4 | no "monitor there" signal |
| 5 | DisplayPort link |
| 6 | mode list or EDID (`Modes`, `EdidBytes`) |
| 7 | Windows knows the monitor and has not used it: `...CommitStatus` |
| 8 | mode set, no picture: flips |

Read once in start 3, without a further run: `ReadOnly` (the no-write bit in the pipe's tables, D6), `NoPlanes`
(flips without planes, D8), the order of mode list and hot-plug message (E2_STATE).

The 10 s and 5 s are limits for this sheet, not measured values.

**Not in this check:** the whole hub in and out, duplicate, second screen only, other sizes,
games, sleep, lid. Each comes later on its own.

## Way back

The order is that of the installation, backwards. **The Mu goes back before the GPU driver.**

1. Pull the monitor's cable. The panel never depends on the monitor.
2. `ExtDisplay`, `PortOwner`, `UsbDartOwner`, `DpAltMode` = 0 **and** m1n1 M1, one restart: the state of
   start 1. The switches alone would leave the hub without USB; then use SSH over Wi-Fi.
3. The standing Mu and the standing m1n1, together. Now the tables are gone, and the E4 driver behaves like
   the old one.
4. The standing GPU package, checked by hash. Before step 3 it would not start.
5. Remove `AppleTypeCPort`. There is no standing package of it.

Machine hangs or both screens dark: receipts cannot be read then. Power off, start the
standing images (3), read the receipts over SSH, then set the switches of 2, then 4 and 5. The E4 driver deletes old
receipts at a start with the new tables, not at one without them, so they are still there.

## What Pavel does

* Has the hub and the monitor that already showed a picture (EXP2477) at the MacBook, and leaves
  the monitor's cable out of the hub until asked.
* Pulls the network cable once in start 1, and plugs it in again.
* Plugs and pulls the monitor's cable when asked: in, out, in.
* Says what both screens show at each step.
* Holds the power button if the machine hangs.
