# TBX E2: display coprocessor core, state on 2026-12-26

Code: `drivers/apple-dcp/core` (portable), `drivers/apple-dcp/hw` (registers,
page tables, chip row). Not part of any Windows driver yet; E4 does that.

## What the tests prove

`python3 -m unittest tests.test_dcp_core` (18 tests, on a Mac, with address and
undefined-behaviour checks):

* formats, mode lists and EDID: against data read from a real 3440x1440
  monitor under macOS;
* the frame message: byte for byte against m1n1's builder, which has shown
  pictures on the internal panel. For the external pipe only the fields that
  differ are checked, with values from Asahi;
* the life of a display (start, connect, EDID, modes, frames, unplug, replug,
  power, stop) against a model of the coprocessor, once with simple memory and
  once with the backend on fake registers and real page tables;
* one fault at a time, at each place of that life: silence, lost or damaged
  message, damaged shared memory, crash, no memory, failed mapping, unmapping,
  reset, refused link, start or swap, unplug. Every request and every frame
  ends once, and no memory is freed that a device may still reach;
* single stories: late worker thread, two callbacks at once, message flood,
  late answers, damaged mode list, refused reset with pictures on screen, a
  mailbox that the firmware does not read (for a while, for ever), a new monitor
  before the old one is forgotten, a callback that never ends.

Each safeguard was also taken out of a copy of the code, one at a time; a test
failed each time. One exception: the check of `HeldSince` in `DcpiExpired`,
because another rule already covers the cases that the tests reach.

## What they do not prove

**No recording of IOMFB on `dcpext` exists.** The ledger has no run of the
external coprocessor's display service on this machine either. The model is
written from Asahi and m1n1 sources by the author of the core. The tests show
that the core follows those sources and survives faults. They do not show that
the real firmware accepts what it sends; only E7 on hardware can.

Also not covered: the Windows compiler, several faults at once, real timing and
several processors at the same time.

## Reviews

Two independent reviews read the code. The second one, after the first fixes,
found an endless interrupt while the core is off, deadlines judged before the
mail was read, a real unplug ignored before a mode set, the mode list of the
previous monitor, and memory freed after an unconfirmed mapping. All findings
are fixed, with a test each.

A re-check of those fixes found four more defects and one older one, all fixed
with a test each (one compile-time check instead of a rule that could not fire):

* a full outgoing mailbox made the core judge a deadline with the answer unread;
* a firmware that never reads its mailbox was never noticed;
* a list of the previous monitor that arrived late was taken for the new one;
* a refused mapping of a register block failed the core;
* a frame that waits behind an endless callback had no time limit (older).

Frames can no longer be mapped before the first reset; that wrote to a DART that
may have no power. All deadlines of one pass are compared with one clock value.
These last changes were reviewed by reading only; all were found right. Four small
points of that review are put in with E4.

## Open until hardware

* Meaning of the answers to A412 (set mode) and A472 (power); they are reported,
  not judged.
* `ClockHz` is 0, as in Asahi. Limits of the pipe: 16384 x 16384 is a guard, not a
  measured value.
* When the firmware reads the data of a new monitor. The core takes it from
  the request for the display on (`REQUEST_DISPLAY`); if a list of the old
  monitor starts even later, it is taken for the new one until the next list.
* Register access while the reset is held is unproven. The design avoids it.
* Bit 2 of the page table entries: m1n1 sets it only for the firmware's first
  segment; no source says what it means.
* Whether a reset empties the mailbox. The backend empties it.
* The ACPI reset method (E1 section 5) does not exist yet; E7.
* Out of memory in callback D451 restarts the coprocessor; how the firmware
  takes a refusal is not known.

## First hardware run (E7): check in this order

1. After the reset, scanout and register DMA have really stopped, and the DARTs stay
   accessible.
2. The completion of a swap means that the older buffer is no longer read: no DART
   fault when it is unmapped straight after `FrameRetired`.
3. The order of mode list and hot-plug message at plug and at replug, logged with
   times.
4. How deep callbacks nest, and the real answer times.
5. The limits for the link and for a mode set, the meaning of the answers to A412 and
   A472, and a second announcement of an endpoint while a command is under way.
