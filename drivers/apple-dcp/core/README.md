# Portable DCP core

Tested on the host only, never on hardware. What the tests prove and what not:
`docs/drivers/tb-extdisplay/E2_STATE.md`.

Drives one display pipe of Apple's display coprocessor: start, messages,
memory, link, modes, EDID, frames, stop and recovery. Plain C, no operating
system calls, no register addresses, no machine names. The design is `docs/drivers/tb-extdisplay/E1_OWNERSHIP.md`.

| File | Content |
|---|---|
| `dcp_core` | the public interface: requests, events, start, reset, frames |
| `dcp_core_epic.c`, `_iomfb.c`, `_display.c` | services, callbacks, requests and frames |
| `dcp_dart` | page tables of a DART: find, map, unmap, clean |
| `dcp_frame` | rules for a frame, the swap messages |
| `dcp_base.h` | status codes, byte access, barrier for shared memory |
| `dcp_rtkit` | version handshake, endpoint map, power states, buffer requests |
| `dcp_afk` | endpoint start, ring buffers, EPIC messages, EDID request |
| `dcp_iomfb` | remote calls through shared memory, property transfer |
| `dcp_abi_v13_5.c` | message sizes and numbers of display firmware 13.5 (data) |
| `dcp_modes` | `TimingElements`, `DisplayAttributes`, choice of modes and colours |
| `dcp_edid` | EDID 1.4 and CTA-861 |

Next to it, `../hw` holds what touches the hardware: registers (`dcp_hw`), one
row of data per pipe (`dcp_chips.c`) and the direct backend (`dcp_backend`) that
joins registers, page tables and the operating system's functions into the
`DCP_HW_OPS` of the core.

## How the core works

* It never waits. `DcpCoreInterrupt` empties the mailbox, `DcpCoreRun` advances
  and returns the time of the next deadline.
* Every request ends with exactly one `JobDone`, every accepted frame with one
  `FrameDone` and then one `FrameRetired`. Only then may its memory go.
* A failure of the coprocessor ends in `DcpCoreFailed`; `DcpCoreReset` brings
  it back to `Off`. If a reset or an unmapping is not confirmed, the core is
  `Poisoned`: requests and frames still end, but a frame that the hardware may
  still read gives no `FrameRetired`; all memory stays, no new start.
* A frame retires only when a later picture is confirmed on the screen (the
  blank one at power-off counts), or after a confirmed reset.
* One `DcpCoreRun` does a limited amount of work, also under a flood.
* Power and reset of the pipe belong to the platform (ACPI), not to `../hw`.

## Rules

* Bytes from the coprocessor or the monitor are untrusted. Indexes and sizes
  are read once, checked, then used.
* One bad element never costs the whole mode list.
* The DCP's list decides which modes exist, the EDID only describes the
  monitor. The fixture shows why: its EDID has a 3440x1440 100 Hz timing which
  the DCP does not offer.
* A new firmware version is a new data file. A new chip needs no change here.

## Portability

Per firmware: `DCP_IOMFB_ABI` and `DCP_SWAP_LAYOUT`. Per pipe: `DCP_PIPE_ROW`
and `DCP_HW_ROW` in `../hw/dcp_chips.c`; addresses come from the platform table. Everything else follows from the messages. The number of displays,
endpoints and rings is the caller's.

## Tests

```bash
python3 -m unittest tests.test_dcp_core
```

The fixture `tests/fixtures/tb-extdisplay/monitor-3440x1440.json` holds what
the DCP of a Mac reported for a real monitor (the model of EXP2477) and for a
built-in panel, plus that monitor's EDID. Serial numbers and dates are removed.
`dcp_model_test.c` runs the core against a model of the coprocessor. Each kind of
fault is put at every message, allocation or mapping of one display life; the
build on registers takes every seventh message. It does not combine faults, and
it delays messages only in the named stories (late endpoint, late link answer). `dcp_hw_test.c` tests registers and page tables with
a table walker of its own, and compares the frame message with m1n1's builder.

Limits of this evidence:

* the *values* are recorded, the *byte form* is rebuilt by
  `tools/tb_extdisplay/capture_display_data.py` from Asahi's description;
* the Mac runs newer display firmware than the target;
* the model is written from the same descriptions as the core. It proves order,
  memory rules and recovery, not that the firmware accepts the messages.

## Open until the hardware run

* The answer of `set_digital_out_mode` (A412) and the second answer word of
  `set_power_state` (A472) on this pipe: reported, not judged.
* The pixel clock value: 0, as in the device tree.
* Limits of the pipe: none measured, the firmware's list decides.

A raw recording from the target needs one bench run (E1, unknown U7).
