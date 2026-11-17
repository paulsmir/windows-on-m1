# AppleBcmBt persistent start: design proposal (for review, no code yet)

Status: PROPOSAL, 2026-11-17, after EXP2676.  Requirement from the architect: **a paired
mouse must work after a reboot with nobody arming anything.**  Nothing below is implemented.
After review it becomes a separate package; 0.0.16.0 does not contain it.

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
