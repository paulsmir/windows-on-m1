# TBX E2: state on 2026-12-26, paused

**Written, not verified.** The core start, services, callbacks, frames, the
backend in `drivers/apple-dcp/hw` and the model and hardware tests have never
been compiled as a whole. Before that, 15 of 16 tests of the older parts
(formats, modes, EDID) passed; the failing one, portability, was answered by
moving the chip row to `hw/` and was not run again.

**No recording of IOMFB on `dcpext` exists.** The ledger has no run of
the external coprocessor's display service on this machine either. The tests use a model
written from Asahi and m1n1 sources, and reference bytes made by m1n1's code.
They show that the core follows those sources and survives faults. They do not
show that the real firmware accepts what it sends; only E7 on hardware can.

An independent review read the code. Its critical and important findings are
fixed in the source, also not compiled. Left as they are, on purpose:

* out of memory in callback D451 fails the core and restarts it; how the
  firmware takes a refusal is not known;
* the power words are no longer in the driver. The platform must supply the
  reset method (E1 section 5); it does not exist yet, E7.

## Next steps

1. When `mac-quiet.sh` says GO, through `heavy.py`, make the reference bytes
   (the m1n1 checkout is `.local/m1n1-wt-tbx-v2`), then run the tests:

       python3 tools/tb_extdisplay/make_swap_fixture.py .local/m1n1-wt-tbx-v2 tests/fixtures/tb-extdisplay/swap-13_5.json
       python3 -m unittest tests.test_dcp_core

   `test_registers_tables_and_frames` cannot pass before the first command.
2. Fix what they find. Commit, then the CHANGES row.
3. Second look at the review fixes: power off, nested calls, poisoned core.
4. E2 report to the architect: what the tests prove, and that no recording of
   IOMFB on dcpext exists.
5. E3: new branch from `7b3fdc8e5`, own worktree, disk space first.
