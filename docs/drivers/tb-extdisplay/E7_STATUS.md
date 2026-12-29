# External monitor: where it stands, and how to go on

Written 2026-12-29, 20:00 CET, at the pause. The line is stopped until sound is in every start; it is the next one at the bench
after that. Nothing here has run on the machine, and no image is a candidate for the standing pair.

## 1. Commits

| Part | Branch | Commit | State |
|---|---|---|---|
| GPU driver, table code, tests, pages | `claude/driver-extdisplay-e4` | the commit that contains this page | contains package 3137 (`5e3c787c0`) |
| m1n1 | `tbx/e7-extdisplay` | `c7d25c8f` | images built, hashes in E7_FIRMWARE.md section 2 |
| Mu | `tbx/e7-extdisplay` | `28f85ce2` | **not built** |

## 2. What was tested, and what was not

| Check | Result |
|---|---|
| Display tests and removal test, 14 tests | pass, 19:35, on this code |
| Core of the pipe, table, ACPI and Mu tests, 52 tests | pass, 18:56. After that only two test files changed: a lock around `acpiexec`, one more case for the crossbar input |
| Those two files | pass, 19:52, as the control run "nothing changed" of the next row |
| Each fix taken out once | 43 of 43 in the driver and 15 of 15 in the firmware are noticed by a test |
| Windows compile (MSVC, ARM64) | 17:28: 165 objects, driver linked, no warning. **Later one line of logic was removed** in `display_ext_pipe.c`; that state was not compiled |
| All 13 test files of this line together | **not run on this commit**; the run was still waiting when the pause came |
| m1n1 host suite | complete at `da162d21`; at `c7d25c8f` only the five `hv` tests of this work |
| Real hardware, real firmware of the pipe | nothing. The tests run on a model, not on recordings |

## 3. Firmware review, 10 points

| # | Point | State |
|---|---|---|
| 1 | `DpAltMode` missing in the sheet | done: 1 only in start 3 |
| 2 | Way back in the wrong order | done: GPU package first, then Mu; back in reverse |
| 3 | Too many first times in one start | done: three starts, the second with the pipe alone |
| 4 | Step a could pass with a dead pipe | done: reset step and answer in `Wom1DisplayExtPipe1`, both required |
| 5 | m1n1 that gives the port away with a Mu that does not know it | done: `XHC1._STA` asks for the mark itself. The standing Mu cannot, so the kit must pin both hashes |
| 6 | A bad pipe takes the port with it | done: then the port is published alone |
| 7 | Login over Wi-Fi as a gate | done: in start 1 |
| 8 | A refused table stops the panel | done: the rows are hidden by their place |
| 9 | Wrong text about the clock | done |
| 10 | Width at 0xF10; order of the Mu callback | done: 32-bit reads only; comment with the reason |
| | Values without a source | done, E7_FIRMWARE.md section 7. **Open:** bit 31 read back during the reset; if wrong, the pipe stays off |
| | DMA checks and their tests | done, E7_FIRMWARE.md section 6 |
| | Speaker guard and pipe in one image | built and hashed, never started |

## 4. Driver review, 13 points

| # | Point | State |
|---|---|---|
| 1 | A line that is up at the start is never silenced | done in m1n1: only a quiet pipe is given away. The driver relies on that |
| 2 | A failure could not be explained | done: a receipt per pipe, 18 words (E4_DISPLAY.md section 10) |
| 3 | Use after free at removal | done, also for a removal without a stop |
| 4 | Old receipts look new | done: deleted at the start. Without a table they stay, on purpose |
| 5 | Monitor stays black after the same commit | done |
| 6 | `ScanoutCapable` not checked | done |
| 7 | Switching off fails without a timing | done |
| 8 | A start without a stop frees running units | done |
| 9 | `DxgkDdiPresent` not wrapped | done: a picture of a monitor's size is judged and accepted |
| 10 | Flip without planes | done: reported as the panel does, but only once no screen shows the picture |
| 11 | Second plane listed and switched off | done. **[HYP]**: Microsoft's page does not say what it means |
| 12 | Rows matched by order | **done differently:** still by place. The reason is in E4_DISPLAY.md point 5. For the reviewer |
| 13 | Waits without a limit at stop and unload | **left on purpose**, reason in point 36. For the reviewer |

## 5. The meeting with the panel light

| Point | State |
|---|---|
| A. Panel lights with an old picture | fixed on our side and tested with a model of the panel. **Not yet tested with the real code** of the light line (`59937bd09`). By reading, both fit |
| B. Monitor's own power state | done and tested |

## 6. To do, in this order

1. All 13 test files on this commit (`gate.sh` names them; it also commits, so run only its test line).
2. Merge `59937bd09` (KMD `18062ef9f`, becomes package 3140). A trial merge met a conflict only in `investigation/CHANGES.csv`:
   keep the rows of both.
3. Test A with the real light code: `t14.py` adds it to `display_ext_on_test.c`. It has never run, and its text places must be checked
   first, because the file has changed since. Then take the fix out once and see the test fail.
4. Windows compile of the merged tree.
5. Mu images from `28f85ce2` (`TBXE7-mu/build.sh`): the one with everything off must be d911b738; note the hash of the other.
6. m1n1 host suite at `c7d25c8f`.
7. One delta review of both parts.
8. Then signed packages and the kit, then start 1 of E7_FIRST_CHECK.md.

Speakers and the USB-C port cannot be in one m1n1 image before the filter has its row for pin 106 (E7_PIN106_FILTER.md, given to
the sound line). Starts 1 and 2 need only M1, which leaves pin 106 alone. **If sound is in every start by then, the bases of M1 and Mu
must be moved to the standing pair of that day first**; today they are `4e261f5a` and `f9ebe47c`.

Tools, not in the repository: `.local/experiments/TBXE4-tools`, `TBXE7-m1n1`, `TBXE7-mu`. The tools in the first one still
name a temporary folder in their paths.
