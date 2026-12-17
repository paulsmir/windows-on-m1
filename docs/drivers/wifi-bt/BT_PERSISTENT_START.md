# AppleBcmBt persistent start: design proposal (for review, no code yet)

Status: APPROVED by the architect (2026-11-17 ~21:10Z) with requirements R1–R3 and four
smaller points; **implemented in 0.0.17.0** (commit 48c620549), §12 maps each requirement to
code and tests.  Hardware: not run.  Requirement: **a paired mouse must work after a reboot
with nobody arming anything.**  R2 (persistence at tier 3 = the radio may transmit at any
boot without a per-session yes) is Pavel's decision, pending; tier and persistence stay
independent, and the first persistent run is at tier 1.

## 1. Sources inspected

- `drivers/apple-bcm-bt/windows/AppleBcmBt.c`
  - `BtConsumeArm`: the one-shot `Parameters\Arm`.  It is set to 0, flushed and read back before the first BAR write.
  - `BtStage3..5`, `BtD0Entry`/`BtD0Exit`, `BtPrepare`.
  - The posted-write gate `BarWritesAllowed`.
  - `BtCrumb`: a flushed breadcrumb.
- `tools/bt/bt_param_stage.py`: what the bench stages, and what `clear` removes (BdAddr, CalBlob, CalBfBlob).
- `docs/drivers/wifi-bt/BT1_DESIGN.md` §7 (power/reset/recovery) and §12 (not verified).
- Bench reports EXP2593–EXP2676.
  - Every bench boot needs the arm.
  - The radio appears minutes after boot through a fn1 restart.
- WDF behaviour as recalled (UNVERIFIED here):
  - `EvtDeviceD0Exit` runs on an orderly system shutdown with a Dx target.
  - On power loss or a bugcheck nothing runs.

## 2. Why the one-shot arm exists, and what must survive it

The arm protects against one failure: **a chip-writing start that hangs or bugchecks the
guest and then repeats on every boot.**  It does this at the cost of never starting by
itself.

A persistent start must keep that protection with these properties:

- (P1) **No boot loop.**  A start that did not finish cleanly is attempted at most `N`
  times in a row, then the driver stays off and says so.  Proposed `N` = 2.
- (P2) **No chip write without the platform gates.**  These are the posted-BAR window
  (`BarWritesAllowed`), verified firmware/PTB hashes, and the `Stage` ceiling.  These gates
  stay exactly as they are; persistence only replaces the *consent per boot*.
- (P3) **Evidence survives.**  The previous start's receipts and crumbs are not erased
  (0.0.16.0 `ReceiptGen` stamps make them recognisable).
- (P4) **The bench keeps a one-shot mode** for experiments, selected explicitly.
- (P5) **The radio tier stays what is staged** (`RadioPolicy`).  Persistence does not widen
  it.

## 3. Registry contract (service `Parameters`, as today)

| Value | Written by | Meaning |
|---|---|---|
| `StartMode` | bench / INF | 0 = one-shot (today's `Arm`), 1 = persistent; missing = 0 |
| `Arm` | bench | one-shot consent (mode 0 only), consumed as today |
| `StartPending` | driver | 1 = a chip-writing start began and has not reached its proof point; flushed before the first BAR write |
| `LiveUnclean` | driver | 1 = the radio was live and no orderly D0Exit happened yet; flushed when set |
| `FailedStarts` | driver | consecutive starts that left `StartPending` = 1 or failed cleanly |
| `UncleanExits` | driver | consecutive boots that found `LiveUnclean` = 1 |
| `StartsVersion` | driver | `BT_VERSION_STR` that wrote the two counters; a different package resets them |
| `ResetFailures` | bench / user | one-shot: 1 → counters to 0, consumed like `Arm` |
| `SkipNextStart` | bench | one-shot: 1 → this boot does not start the chip (persistent mode), consumed |

The proof point is `BTS_READY`: setup finished, address set, version read.  Clearing
`StartPending` there means a firmware/ring/setup hang is a *start* failure.  Anything later
is a *runtime* failure, counted through `LiveUnclean`.

## 4. State table (one decision per device start, before any BAR write)

Inputs:

| Input | Values |
|---|---|
| mode | 0 / 1 |
| arm | 1 / other |
| skip | 1 / other |
| reset | 1 / other |
| pend | previous `StartPending` |
| uncl | previous `LiveUnclean` |
| fs | `FailedStarts` |
| ue | `UncleanExits` |
| vmatch | `StartsVersion` matches |
| gates | P2 gates pass |

Order of evaluation (first match wins):

| # | Condition | Action | Writes (each flushed, read back) | Receipt |
|---|---|---|---|---|
| 1 | gates fail | no chip write | — | `BtFailStep` as today (`BTS_MAP`/`BTS_FILES`) |
| 2 | mode 0, arm ≠ 1 | no chip write | — | `BTS_ARM` (today) |
| 3 | mode 0, arm = 1 | start | `Arm`=0 (today) | `StartDecision`=1 |
| 4 | mode 1, reset = 1 | counters reset, continue at 5 | `ResetFailures`=0, `FailedStarts`=`UncleanExits`=0 | `StartDecision` bit 8 |
| 5 | mode 1, !vmatch | counters reset, continue at 6 | `StartsVersion`, counters 0 | bit 9 |
| 6 | mode 1, pend = 1 | count | `FailedStarts`+1, `StartPending`=0 | bit 10 |
| 7 | mode 1, uncl = 1 | count | `UncleanExits`+1, `LiveUnclean`=0 | bit 11 |
| 8 | mode 1, skip = 1 | no chip write, not a failure | `SkipNextStart`=0 | `StartDecision`=2 |
| 9 | mode 1, fs ≥ N or ue ≥ M | **quarantine**: no chip write | — | `BTS_QUARANTINE` (new BtStatus 23), `StartDecision`=3 |
| 10 | mode 1 otherwise | start | `StartPending`=1 **before the first BAR write** | `StartDecision`=1 |

Proposed values: `N` = 2, `M` = 3.  A power cut or another driver's bugcheck also leaves
`LiveUnclean`, so `M` is looser.

During and after a start:

| Event | Mode 1 writes | Notes |
|---|---|---|
| `BTS_READY` reached | `StartPending`=0, `FailedStarts`=0 | proof point |
| clean `BtFail` before READY | `StartPending`=0, `FailedStarts`+1 | a failed start that returned |
| `BTS_RUNNING` (child created) | `LiveUnclean`=1 | one flush per start |
| orderly `D0Exit` (any target) | `LiveUnclean`=0, `UncleanExits`=0 | written before the FLR/quiesce; also on radio off |
| `D0Entry` after Dx with the firmware alive | `LiveUnclean`=1 | resume |

Quarantine is visible:
- `BtStatus` 23 and the counters as receipts.
- The radio is absent in Windows: no child PDO, so Bluetooth shows as unavailable.  It does not show a hidden failure.

Leaving quarantine:
- `ResetFailures`=1 (bench or user tool), or
- a new package version.

No automatic retry timer: a quarantined chip stays off until a person or a new driver
decides.

## 5. What a failed start does, by failure kind

| Failure | Next boot (mode 1) | Evidence |
|---|---|---|
| Firmware boot / RTI hang (guest frozen, forced reset) | `pend` = 1 → `FailedStarts`=1 → one more attempt; a second hang → quarantine | Crumbs (`FwLoadAccess`, `ArmConsumed`), `ReceiptGen` stamps of the hung start |
| Bugcheck during setup | same as a hang | dump + stamps |
| Clean failure (bad firmware hash, setup HCI error) | `FailedStarts`+1 at once; the second consecutive → quarantine | `BtFailStep`/`BtFailCode` with `FailGen` |
| Runtime bugcheck after RUNNING | `UncleanExits`+1; three in a row → quarantine | dump; `LiveUnclean` |
| Power cut / forced reset of a healthy guest | `UncleanExits`+1 | same; reset by the next orderly shutdown |

## 6. Bench one-shot mode

- `StartMode` 0 is today's behaviour exactly.
- The stager gains `--start-mode oneshot|persistent`; the default stays **oneshot** for
  every stage below a proven one.
- `SkipNextStart` lets the bench take one boot without Bluetooth in persistent mode
  without changing the mode.
- `ResetFailures` lets it leave quarantine.
- Experiments (new packages, new stages) run in mode 0.  Mode 1 is set only for a package
  and stage that passed the stage's hardware run.

**Which gate remains in production:**
- the P2 platform gates;
- the start-loop breaker (§4);
- the staged radio tier.

The per-boot human consent goes away.

## 7. Windows-side consequences (UNVERIFIED, to observe)

- With mode 1 the radio exists from boot, as with a built-in adapter.  BthPort, the
  BTHLE devnodes and HID-over-GATT start in the normal order.  That alone may change the
  EXP2676 outcome: the radio is no longer late through an fn1 restart (hypothesis (c) of
  the run sheet).
- The firmware path must be readable at PnP start during boot.
  - A `\??\C:\...` path may not exist yet.
  - Production firmware belongs under `\SystemRoot\System32\drivers\...` or the driver's
    own directory (`IoGetDriverDirectory`), staged by the user's extraction tool.  Vendor
    files never enter the tree.
  - Not verified on this guest.
- The BD address and calibration come from ACPI (Mu) in production, not from the bench
  registry.  Until Mu provides them, `clear` must not remove `BdAddr` from a paired setup
  (run sheet, hypothesis (e)).

## 8. Layer ownership

- Start decision and counters: this driver.
- The platform gates: m1n1 (posted window) and Mu/ACPI (address, calibration in
  production).
- Recovery from quarantine: bench tool / user tool.
- Nothing here changes m1n1 or Mu.

## 9. Tests (with the implementation)

- Host (common `bcmbt_start.c`, a pure decision function):
  - Exhaustive over every input combination of §4: 2·2·2·2·2·2·4·4·2·2 states.  Invariants:
    - never "start" when the gates fail;
    - never start in mode 0 without arm = 1;
    - never start in mode 1 with fs ≥ N or ue ≥ M after the counting rows;
    - `StartPending` is set before any start;
    - a skip is never counted as a failure.
  - Sequence model: random boot sequences (hang/clean fail/success/unclean/orderly) are
    checked against a reference.  No sequence of hangs starts more than N times in a row;
    one success resets.
- Source test (Python):
  - `StartPending` is written and flushed before the first `BtWr`/`BtApply` in Stage 3.
  - `LiveUnclean` is cleared in `BtD0Exit` before `BtDeviceStop`/quiesce.
  - Mode 0 code path is unchanged (`BtConsumeArm` still guards it).
- Stager: `--start-mode`, `ResetFailures`, `SkipNextStart` emitted.  `clear` keeps
  `StartMode` 0.
- Hardware (after review), each one variable:
  1. mode 1, healthy boot ×3 (no arm): BT up each boot, counters 0;
  2. mode 1 with a forced reset of the guest during firmware boot (crumb-timed) twice →
     quarantine on the third boot, `BtStatus` 23, then `ResetFailures` → starts again;
  3. paired mouse after a reboot with nobody arming (the requirement).

## 10. PORTABILITY

The decision function and counters are chip-independent.  Only the proof point
(`BTS_READY`) and the gates are per transport.  The same scheme applies to the Wi-Fi
function and to M2–M5 chips, whose rows are in the chip table.

## 11. NOT VERIFIED

- WDF calls D0Exit on every orderly shutdown and restart (recall).  If it does not,
  `UncleanExits` grows on healthy reboots.  Hardware test 1 shows it.
- Registry flush (`ZwFlushKey`) cost at boot is acceptable (one or two flushes per start).
- The firmware file is readable at boot-time PnP start (§7).
- Windows reconnects a paired LE mouse when the radio exists from boot (to observe; the
  0.0.16.0 receipts will show it).

## 12. Review R1–R3 and points 1–4, as implemented in 0.0.17.0

**R1 — bound to a proven version.**
- `PersistentForVersion` (REG_SZ) is written by `bt_param_stage.py persist --version V`
  after a hardware PASS of V.
- Mode 1 is honoured only when it equals the running `BT_VERSION_STR`.  Otherwise the
  start is decided exactly as mode 0 (Arm needed) and `StartDecision` carries `0x1000`
  (UNPROVEN).
- An in-place driver update therefore never starts by itself until the bench re-stages
  persistence for the new version.
- `StartsVersion` (the counters' version) is separate and only resets the counters.

**R2 — tier is independent.**
- The decision never reads or writes `RadioPolicy`.
- `persist` refuses unless a stage-6 setup with address and calibration is already
  staged.  It never stages the tier.

**R3 — pure function in common/.**
- `common/bcmbt_start.c` holds `bcmbt_start_decide(in, out)` and
  `bcmbt_start_event(state, ev)`, with no OS types.
- `tests/test_start.c` checks three parts:
  - **A:** exhaustive over 15 360 inputs (mode 0/1/2 × proven × gates × arm × skip × reset
    × vmatch × pend × uncl × fs 0..N+1 × ue 0..M+1), with these invariants:
    - no start and no write when the gates fail;
    - mode 0 (or unproven) gives today's output for every input: start iff Arm = 1, Arm
      consumed exactly then, nothing else written;
    - no start in quarantine; every start writes `StartPending` = 1 with counters below
      the limits;
    - each one-shot is consumed exactly when acted upon (Skip/Reset only in persistent
      mode with the gates passing, Arm only on a one-shot start);
    - a skip is never counted;
    - from quarantine, only ResetFailures or a version change lead to a start.
  - **B:** the lifecycle walked from every state through every event sequence up to
    length 6 (1 562 480 sequences).  Stopping anywhere = "D0Exit never ran".
  - **C:** 191 401 boot sequences of up to 8 boots with 5 outcomes each, with these
    invariants:
    - never more than N = 2 consecutive starts that left `StartPending` or failed cleanly;
    - never more than M = 3 unclean boots;
    - quarantine is absorbing without a reset;
    - one healthy start with an orderly exit clears everything.
- Counting happens before the reset: a reset or a new version always leaves counters at 0.
- `StartPending` is written and flushed on **every** persistent start, even when it is
  already 1.  The write and read-back prove the hive is writable before the chip is
  touched.

**Point 1 — where the flushes happen.**
- **Decision.**
  - It runs in `BtStage3` at the former arm point, after `BTS_FILES` and before the
    firmware load and the first BAR write of the start.
  - Every output (one-shots to 0, `StartsVersion`, the four state values,
    `QuarantinedSinceGen`) is written, then one `ZwFlushKey`, then each value is read
    back.
  - Any failure → **no start**: `BtFailStep` 25 (`BTS_PERSIST`), `StartWriteOk` 0.
  - Mode 0 is the same path with only `Arm` (= the old `BtConsumeArm`).
- **`LiveUnclean`.**
  - Set in `BtSelfIoInit` before `BtCreateChild`, flushed and read back.
  - Failure → `BTS_PERSIST`, **no child** (the stack never sees a radio whose run cannot
    be accounted).
- **READY and clean failure.**
  - Applied in `BtD0Entry` after the last staged chip step.
  - A failed write leaves `StartPending` = 1, so the next boot counts this start as
    failed — conservative.
  - `StartLastEvent` records it: event | 0x100 on a write failure.

**Point 2 — a bench fn1 restart is orderly.**
- A device restart is a PnP stop/remove.
- WDF calls `EvtDeviceD0Exit` (target D3Final) before `EvtDeviceReleaseHardware`, and
  the D0Exit event clears `LiveUnclean` there, before the FLR.
- PnP serialises the restart against `EvtDeviceD0Entry`, so a restart cannot cut a start
  in half.  `StartPending` is always resolved (READY or clean failure) before D0Exit can
  run.
- There is no need to tell a restart from a shutdown: both are orderly.  Only a boot on
  which D0Exit never ran (power loss, hang, bugcheck, forced reset) counts as unclean.

**Point 3 — the quarantine receipt survives.**
- `QuarantinedSinceGen` (Parameters) is written once, with the `ReceiptGen` of the start
  that entered quarantine.
- Later quarantined boots never overwrite it.  It is set to 0 only when a start happens
  again.
- Every quarantined boot also gives `BtStatus` 23 and `BtFailStep` 23 (not `BTS_ARM`).
- `StartDecision` gives code 3 + flags, and `StartDecisionGen`.
- The counters stay readable in Parameters.

**Point 4 — inputs read by a start, and when they exist at boot.**

| Input | Kind | Read in | Available at boot |
|---|---|---|---|
| `Stage`, `PollMs`, `FlrMode`, `BootPoll`, `RadioPolicy`, `PassiveScanAllowed` | Parameters DWORD | `BtAdd` | SYSTEM hive (loaded by the boot loader): always |
| `DmaWindowBase/Length` | Parameters DWORD | `BtDmaSetup` (PrepareHardware) | always |
| `PostedBarWindowBase/Length` | Parameters DWORD | `BtStage2` (gate) | always |
| `StartMode`, `PersistentForVersion`, `StartsVersion`, `Arm`, `SkipNextStart`, `ResetFailures`, `StartPending`, `LiveUnclean`, `FailedStarts`, `UncleanExits`, `QuarantinedSinceGen` | Parameters | `BtStage3` decision | always |
| `FirmwarePath` + `FirmwareSha256`, `Board` | Parameters | `BtStage3` (after the decision) | always |
| firmware `.bin`, today `\??\C:\ProgramData\AppleBcm\firmware\bluetooth\…` | file | `BtStage3` (D0Entry) | **UNVERIFIED at boot**: needs the `\??\C:` link and the system volume when PnP starts the device |
| `PtbPath` + `PtbSha256` | Parameters | `BtStage5` | always |
| `.ptb` file, same directory | file | `BtStage5` | as the firmware file |
| `CalBlob`, `CalBfBlob`, `BdAddr` | Parameters REG_BINARY | `BtStage5` | always (bench-staged until Mu/ACPI provides them) |

- If a file is not readable at boot, the start fails cleanly at `BTS_FILES` after the
  decision.  `FailedStarts` + 1; twice → quarantine.
- The tier-1 persistent run is exactly the check of this.  If it shows `BtFailStep` 9,
  the fix is a `\SystemRoot\…` path (a staging change), not a driver change.
- **Staging.**
  - `persist` is the only verb that sets mode 1.  It removes nothing and refuses
    (`BT_PERSIST_REFUSED`, exit 3) unless the guest holds Stage 6, a 6-byte `BdAddr` and
    both calibration blobs.
  - `persist --off` returns to one-shot without removing anything.
  - `stage` (experiments) always writes `StartMode` 0.
  - `clear` writes `StartMode` 0 and deletes `PersistentForVersion` as well as the
    secrets.  A cleared guest can never start persistently with no address.

## 13. Cross-review B1–B6 (drv-usb, 2026-11-17) → 0.0.18.0

0.0.17.0 (48c620549) was **never staged** (NO-GO).  0.0.18.0 replaces its state machine; one-shot mode is unchanged throughout (decision test A2, every input).

**The safety property (one invariant over boots):** in persistent mode, the number of consecutive chip-writing boots that did not end in an orderly exit never exceeds **K = 2**.  The third boot after two bad ones is quarantined.

**Model (`common/bcmbt_start.c`):**
- **Persisted values:** `StartLive`, `BadBoots`, `LiveSeq`, `ShutdownSeq`, `ExitClearSeq`.
- **Decision.**
  - A decision that finds `StartLive` set counts one bad boot.
  - A START writes `StartLive` = 1 and a new `LiveSeq`.  These are flushed and read back **before the first chip write** (B1: no window between READY and RUNNING any more).
  - A re-decision in the same boot (a resume that re-boots the chip) does not count the boot's own live period, and keeps the live marker (B2).
- **Orderly end of the boot's live period** = a D0Exit to D3Final (device removal, stop, restart) or with a system shutdown/restart power action.  It sets `StartLive` 0 and `ExitClearSeq` = `LiveSeq`.
  - `BadBoots` goes to 0 only if this start reached READY without a clean failure.
  - Otherwise this boot counts as bad, once.
  - Sleep, hibernate, radio off and resume write nothing.  The boot is not over, and a later crash in it is counted at the next boot (B3).
- **One counter for every failure place (B3):** pre-READY hangs, post-READY crashes and clean failures all add to `BadBoots`.  Only the orderly end of a healthy boot clears it.

**B4 (D0Exit's write at system shutdown may be lost):**
- The driver registers `IoRegisterShutdownNotification` only for persistent starts.
- `IRP_MJ_SHUTDOWN` writes `ShutdownSeq` = `LiveSeq` (flushed).
- The next decision reports **PrevExit** (StartDecision bits 16..18, device receipt `StartPrevExit`), built from bit 0 shutdown persisted, bit 1 exit clear persisted, bit 2 still live:

| PrevExit | Meaning |
|---|---|
| 3 | orderly |
| 4 | no exit (crash or power loss) |
| 5 | the shutdown notification reached the disk but D0Exit's clear did not: B4 (or a crash between the two) |

- **Fallback, one flag:** `Parameters\ClearAtShutdown` = 1 (`persist --version V --clear-at-shutdown 1`).
  - The shutdown notification first stops the chip exactly as D0Exit(D3Final) does (host off, bus master off, FLR), then ends the live period there.
  - After the notification the chip does nothing, so the boot counts as orderly.  The walk models this.

**B5:**
- Every persistent decision consumes a stale `Arm` (flushed, read back), with StartDecision flag `0x0400`.
- `persist` writes `Arm` = 0 in both forms.

**B6:**
- A start-state value (`Arm`, `SkipNextStart`, `ResetFailures`, the five state values) that is present but unreadable or of another type is **unknown**.
- In persistent mode that means no start and nothing written: StartDecision code 6, `BtFailStep` 25.
- Absence still reads as 0.  An unreadable `StartMode` is one-shot (`StartModeUnreadable` receipt).

**Tests:**
- `test_start.c` checks the decision exhaustively over 36 864 inputs (A1–A9) and walks the points from every state, every point sequence up to length 6.
- `test_start_walk.c` checks the invariant over every sequence of up to 7 boots of 13 outcomes, for ClearAtShutdown 0 and 1.
  - The outcomes cover every crash window: after the decision flush, during the firmware load, clean failure with orderly and crashing ends, after READY, after RUNNING, after the shutdown notification, after D0Exit's clear, sleep plus resume alive plus crash, and resume with a re-boot (crash or orderly).
  - The B4 environment event (D0Exit write lost) is included.
  - Under ClearAtShutdown 0: I1 the safety property; I2 healthy orderly histories always start; I3 PrevExit names the previous end.  Under ClearAtShutdown 1, o8 is also healthy.
  - 15 073 268 boots walked; depth 8 (134 M boots) also passes.
- **RED on 0.0.17.0.**  `start_walk_red_v017.sh` builds the same walk against 48c620549's module with that version's driver order (`start_glue_v017.c`).  The walk fails I1 there with K = 2 and with that version's own limit of 3, and replays the reviewer's sequence (o6 o2 o6 o2 → I1 at the 4th boot).  `run.sh` runs it in every host test.

**Not verified:**
- `WdfDeviceGetSystemPowerAction` reports PowerActionShutdown/ShutdownReset/ShutdownOff in the D0Exit of a system shutdown (recall).  If it reports `PowerActionNone`, an orderly reboot shows PrevExit 4 or 5.  The first P1 restart measures this together with B4.
- The order of `IRP_MJ_SHUTDOWN` versus the registry shutdown (recall: before).  If the notification's write is also lost, PrevExit is 4 after an orderly restart.  The fallback does not help then, and the next variant is a last-chance notification with a file instead of the registry.

## 14. R2 decided (owner, relayed by the architect, 2026-11-17 ~21:16Z)

- **Decision:** "Да, когда проверен" ("Yes, once it is checked").
- **What it allows:** a persistent Bluetooth start at tier 3, once the package has passed cross-review and its receive-only (tier-1) persistent run.
- **Also allowed:** guest-side scripts may toggle the Bluetooth radio and start tests without Pavel at the machine.
- **Order of work, unchanged:**
  1. B1–B6 fixes with the reviewer's re-check (0.0.18.0, pending);
  2. P1, tier-1 persistent;
  3. P2, tier 3 with the mouse.
- **Gate:** tier and persistence stay independent in code.  The P2 gate is now "P1 PASS on the same package and the re-review passed", no longer "Pavel's yes".

## 15. Re-review of 0.0.18.0 (drv-usb) and N1 → 0.0.19.0

- **Verdict:** `review-bt-persistent-start-0.0.18.0.md` (shared notes).  B1, B2, B3, B5 and B6 FIXED; B4 answered.  GO for the attended P1 step 1.
- **N1 (CONFIRMED, fixed in ef342e038 = 0.0.19.0).**  `BtD0Exit` wrote the orderly exit before the chip stop.
  - **Risk:** a stop that stalls (EXP2579 class) would have left the boot marked orderly and hung every following shutdown, uncounted.  m1n1's RST-1 watchdog is only armed on the PSCI reset path.
  - **Fix:** D0Exit stops the chip first (BME off + FLR, or the quiesce write) and writes the exit afterwards.  This is the same order as `BtWdmShutdown`.
  - **Walk:** D0Exit is now modelled as two driver steps (chip stop, then exit write), with outcome o14 = a hang in the chip stop.  The walk is GREEN, and RED on the 0.0.18.0 order (`o14 o14 o14`), checked in `start_walk_red_v017.sh`.
- **Reviewer's notes, no change:**
  - A `same_boot` resume re-decision also consumes a pending SkipNextStart/ResetFailures.  A skip set while the system sleeps therefore applies at the resume.
  - Fast Startup's "Shut down" is a hibernate and never ends the live period, so the next cold boot counts one bad boot.  This cannot quarantine on its own (K = 2).  The bench uses `shutdown /r`, which is not affected.
  - The 0.0.17.0 value names are no longer read.
