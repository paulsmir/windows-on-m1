# Where the external monitor meets the panel light and package 3138

Written 2026-12-29 from reading, with a run of the tests on a test merge (section 6). Nothing was
tried on the machine, and no branch was merged.

| Line | Read at |
|---|---|
| external monitor, GPU driver | `claude/driver-extdisplay-e4` `d4312ab4` |
| external monitor, m1n1 | `tbx/e7-extdisplay` `da162d21` |
| panel light, GPU driver (contains 3138) | `power/display-power-3138` `d084b528`; final code read again at `power/display-bright-3140` `59937bd09` |
| panel light, m1n1 | `power/display-power-mark` `362cd61d`; final `display/bright-power-mark` `4c6fd17a` merges with `c7d25c8f` without a conflict |
| package 3138 | `arch/next-3138` `77fae758` |

## 1. Result

* **Text:** the branches merge. Only `investigation/CHANGES.csv` collides (both add rows).
* **One real defect** when both switches are on: section 2, point A.
* **One gap:** the external monitor does not go to sleep when Windows turns the displays off by
  the monitor's power state alone: point B.
* **Speakers and USB-C port** cannot be in one m1n1 image yet: see E7_PIN106_FILTER.md.
* **3138** does not meet the external monitor: section 4.

Each line has its own switch, both off by default: `ExtDisplay` (service `Parameters`) and
`Wom1DisplayPower` (device key). With either one off, points A to D cannot happen.

## 2. GPU driver

**A. The panel can light up with an old picture. Needs a fix before both switches are on.**
Order of events: displays off (panel dark), then the monitor becomes the only screen, then
displays on.

1. While the panel is dark, no black picture is sent to it.
2. The monitor becomes the only screen. My code tells the panel's code "no path", but not "your
   source is hidden", so its `SourceVisible` stays true.
3. Displays on: `AdmissionScanoutDisplayPowerShow` sees `SourceVisible` and makes the panel visible.
   No flip comes, because the panel has no path. After 2 s m1n1 lights the panel with the last
   picture. Windows may have given that memory to something else.

**Fixed on this side on 2026-12-29.** `CommitPanel` now also says "hidden" when the panel loses its path and a monitor
has one. The way back needed nothing new; it already compares and says "visible".

The final light code (`59937bd09`) closes the same hole on its side: without a panel path neither the monitor's power
state nor a visible source nor a flip lights the panel, and a new mode drops the picture that was held.

**B. The monitor's own power state was ignored; fixed on 2026-12-29** (E4_DISPLAY.md, point 26: it wakes by the same
four signs as the panel). Before, `DexSetPowerState` answered "done" for an external
monitor and did nothing. The monitor went off only if Windows also sends a commit with
`PathPoweredOff`. If Windows sent only the power state, the panel went dark and the monitor showed
black with its light on. Which of the two Windows sends for this monitor is not known.

**C. Waiting inside a commit.** When the panel changes its source, my commit hides and shows it
through the panel's code. That code takes a lock, and each call may wait up to 300 ms (its one time budget in
`59937bd09`; it was up to 640 ms before). If Windows sets the panel's power state at the same moment, my commit waits
for that call as well. The time comes on top of my own limit for the monitors. `Wom1DisplayExtCommitMs` records the
longest commit.

**D. Duplicate mode does not stall.** Checked because a picture is only finished when every screen
has reported it. A dark panel still accepts each flip and reports it at the next vertical sync, so
the monitor goes on.

Points that fit without work:

| Place | Why it fits |
|---|---|
| `DxgkDdiSetPowerState` | external monitors have numbers from 1 and never reach the panel's code; the panel is number 0 in both lines |
| Callback table | the panel line changes no entry, so my wrappers still wrap the right functions |
| With `ExtDisplay` off | only `StartDevice` is wrapped, so the panel line runs as if my code were absent |
| Adapter power | pipes end first, then the panel's code, which does nothing at this level |
| Panel's interrupt | the blank swap reports nothing to Windows, so my interrupt wrapper sees nothing new |
| `render_admission.h`, `AppleAgxRenderAdmission.vcxproj`, `test_rq1_remove_quiesce.py` | both lines add rows at different places |
| `scanout_windows.c`, `lifecycle.c`, `receipts.c`, `display.c`, `apple_agx_scanout.*` | changed by the panel line only |

## 3. m1n1

| Place | Finding |
|---|---|
| `src/hv_vuart.c` | both lines put a mark into the emulated UART page: speaker guard at 0xF00, mine at 0xF10. No overlap. The next line that wants one should take 0xF20 and write it down |
| `Makefile` | different blocks. `AGX_SCANOUT_DISPLAY_POWER` and my two switches do not exclude each other |
| Speakers | my build refuses `TYPEC_WINDOWS_PORTS` with `APGPIO_FILTER_DENY`, and the guard needs exactly that. See E7_PIN106_FILTER.md |
| Display hardware | the panel's blank swap goes to the panel's own coprocessor. Mine is another one with its own power domains. No shared register in either change |
| Launch limits | the panel line adds no mapping and no interrupt route |

## 4. Package 3138

User-mode D3D12 only: order of optional binds, waiting for occlusion results, a receipt for the end
of a pass. It changes no file of the external monitor and nothing about primaries, modes or flips.
It is already inside `power/display-power-3138`, so one merge brings both.

One consequence for measuring: "GravityMark not below control minus 0.2 %" must be measured against
the package that is standing on that day, with my switch off and on.

## 5. Proposed order

1. The review of E4 and E7 ends; fixes go on top, with A among them.
2. Panel light passes on the machine alone, with `ExtDisplay` off.
3. External monitor passes alone, with `Wom1DisplayPower` off.
4. Merge, B, then one check with both on: displays off, change of screens, displays on.

## 6. Test of the merged trees

Both pairs of branches were merged into scratch copies and tested there. The merged driver was not
compiled for Windows and the merged m1n1 was not built.

| Tree | Tests | Result |
|---|---|---|
| GPU driver `5f8c3a9a` | `test_display_ext`, `test_render_display_power`, `test_scanout_vsync_replay`, `test_rq1_remove_quiesce`, `test_owner_declaration_order`, `test_g3_start_resource_replay` (against the merged m1n1) | pass |
| m1n1 `d9b4354d` | all host tests, one by one | 161 pass, 3 fail: `asc_tx_gate_test`, `hv_autonomous_manifest_test`, `hv_bootstrap_manifest_test`. The same 3 fail in my branch alone |

No test covers point A: each line tests its own half.
