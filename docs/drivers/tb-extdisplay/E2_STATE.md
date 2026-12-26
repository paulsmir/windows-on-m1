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
  late answers, damaged mode list, refused reset with pictures on screen.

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
are fixed, with a test each. The fixes of the second review were not reviewed
again.

## Open until hardware

* Meaning of the answers to A412 (set mode) and A472 (power); they are reported,
  not judged.
* `ClockHz` is 0, as in Asahi. Limits of the pipe: 16384 x 16384 is a guard, not a
  measured value.
* Register access while the reset is held is unproven. The design avoids it.
* Bit 2 of the page table entries: m1n1 sets it only for the firmware's first
  segment; no source says what it means.
* Whether a reset empties the mailbox. The backend empties it.
* The ACPI reset method (E1 section 5) does not exist yet; E7.
* Out of memory in callback D451 restarts the coprocessor; how the firmware
  takes a refusal is not known.
