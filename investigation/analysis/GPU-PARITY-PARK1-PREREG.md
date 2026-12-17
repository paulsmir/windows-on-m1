# PARK-1: preregistration - unpark the P cluster in the guest (offline, 2026-11-18)

Class C (platform configuration: the machine ships no vendor power provisioning; Windows parks the class-1
cores). Owner decision as relayed by the architect, Pavel 2026-11-18: unparking the P cluster in the guest is
allowed. The bench states that decision in its BEFORE. Experiment id from the bench.

## Hypothesis

With the class-1 (P) cores never parked, a single CPU-bound thread runs on the P cluster: Counter-Strike gains
what EXP2468 measured, GravityMark on an idle machine does not change, and a busy thread on one P core stops
costing GravityMark its frame rate.

Single variable: the processor power setting CPMINCORES1 (core parking minimum cores, efficiency class 1) of the
active scheme, 100 instead of its current value. Same boot, before and after. Package 30.0.2481.0 + the four
device switches, read back.

## WHY THIS HYPOTHESIS

1. EXP2468 (2026-11-15), same setting for one run: CS 56.706 / 56.762 against 51.718 / 51.741 (+9.6 %), P parking
   0.00, P cluster at 2865..2892 MHz, DRAM fast; restored and re-measured 51.891. Harness priority (EXP2460),
   foreground (EXP2467) and the _CPC scale (EXP2469) were refuted as the cause.
2. EXP2722: a saturated thread on Windows processor 7 cost GravityMark 3 / 11 % (PERF) and 25 % (FULL), the
   same thread on an E core nothing; nothing of ours is pinned to processor 7 (KMD worker priority 12,
   unpinned). The contention hypothesis - the busy core is the one unparked P core and GravityMark's submitting
   thread shares it - predicts that the cost disappears when all four P cores are available.
3. GravityMark alone does not depend on placement on an idle machine (EXP2459/2460: about 53 fps with P busy
   and with P parked), and DRAM-fast time is worth at most about 1.3 % (EXP2722 analysis).

## WINDOWS CONTRACT

Core parking is a documented processor power setting (CPMINCORES / CPMINCORES1 per efficiency class), meant to
be provisioned by the platform vendor. Changing it with powercfg is the supported mechanism; it alters no
driver and no firmware table.

## AGX / PLATFORM CONTRACT

m1n1 follows Windows' _CPC requests per cluster and switches the DRAM configuration with the P cluster
(fast at or above 2184 MHz). With the P cores unparked the P cluster spends more time at speed, so DRAM-fast
time rises as a side effect; it is recorded, not controlled.

## TRANSLATION - commands (those of EXP2468, script `park-setting.ps1` in `.local/scratchpad-tools-backup`)

- Save and show: `powercfg /qh scheme_current sub_processor CPMINCORES1` and `... CPMAXCORES1`
  (`park-setting.ps1 -Op save`, then `-Op show`): record Current AC / DC Power Setting Index of both.
- Set: `powercfg /setacvalueindex scheme_current sub_processor CPMINCORES1 100`,
  `powercfg /setdcvalueindex scheme_current sub_processor CPMINCORES1 100`, `powercfg /setactive scheme_current`
  (`-Op set100`).
- Read back: the same `/qh` query must show AC = DC = 0x64; plus the counter
  `\Processor Information(0,4..7)\Parking Status` = 0 at idle one minute after the change.
- Restore (if not kept): `-Op restore` - the saved indices, `/setactive`, byte-compare with the saved text
  (`PARKING_SETTING_RESTORED`).

## Where it runs

As a block at the end of CACHE-1 boot 1 (cache on = the reference image 6a9c2435), after the probe rows.
No objection from the probe: it is an ordinary D3D12 process that exits; the memory gate (4000 MB Available
before each GravityMark start, INVALID on a ReserveFailures increase) and the quiet-guest gate cover what it
could leave behind. One condition: the "before" runs of this block are taken AFTER the probe rows too, in the
same state, not borrowed from an earlier boot.

Design A-B-A (architect 2026-11-18): GravityMark's level drifts by about 2 % over a long boot (8372/8381 early
against 8199/8162 later in the EXP2719 boot), which is the size of the effects measured here, and a plain
before/after puts "after" later in the boot. So the setting is restored and the parked state measured again.

Order: census -> A1 (parked): CS gate (warm, r2, r3), GM HD PERF x2, GM FULL x1 -> set100 + read back -> one
minute idle sample -> B (unparked): CS gate (warm, r2, r3), GM HD PERF x2, GM FULL x1, spinner arm P7 (GM HD
PERF with `agx_pcore_spin.ps1 -Affinity 0x80`), settled-idle sample (5 minutes, nothing running) -> restore
with the byte-compare gate -> one minute idle sample -> A2 (parked again): CS gate (warm, r2, r3), GM HD PERF
x2 (FULL only if time allows) -> decision step below. Every result line carries the boot age at the start of
the run; every FULL has the Wom1GpuPerf pre/post snapshot, the pool receipt and the census.
The effect is B against the MEAN of A1 and A2, per measurement. If A1 and A2 differ from each other by more
than the claimed effect, the block is INCONCLUSIVE for that measurement. Per run: P-fast share (fp2-sample fingerprint), Parking Status of processors 4-7, m1n1 CPPC lines
(P state, dram_fast), Available MBytes at start, ReserveFailures delta.

## Expected, with the reason

| measurement | before | after | reason |
|---|---|---|---|
| CS warm r2 / r3 | 51.1..52.8 | 56.2..57.2 (+8..10 %) | EXP2468 |
| GM HD PERF fps by frames | 52.0..54.1 | within +-1.5 % of before | EXP2459/2460; DRAM-fast bound |
| GM FULL | 8256..8424 band | within the band (up to +1 %) | same |
| GM with the P7 spinner | (EXP2722: -3 / -11 %) | within 3 % of the after-control | contention hypothesis |
| Parking Status 4-7 during runs | 0.9..1.0 | 0.0 | the setting |
| P-fast share / dram_fast | 0.1..0.5 PERF | near 1 while a thread is busy | follows the P cluster |
| settled idle, P cluster above state 1 | 0 % of samples (EXP2470/2471) | to be measured | unknown - this is the cost |

## Verdict rules

- CONFIRMED for CS: both warm repeats of B >= +6 % over the mean of A1 and A2, and A1 against A2 within 3 %.
- GravityMark NO REGRESSION: PERF mean of B >= mean(A1, A2) - 2 %; FULL of B >= FULL of A1 - 2 % at comparable
  boot age (a FULL comparison is valid only inside this A-B-A or between runs of comparable boot age).
- Contention hypothesis CONFIRMED: the P7 spinner run within 3 % of the after-control; REJECTED: it still costs
  more than 5 % (then processor 7 or a P core as such matters to something else - the per-thread snapshot of the
  bench's P4/P7 arms is the next read).
- Any value outside every expectation is reported as such, not forced into a verdict.

## Failure criteria, stop, recovery

Stop: bugcheck, TDR or reset receipt; suite below 119/0 if rerun; read-back not 0x64; quiet-guest gate not
reached in 15 minutes. Recovery: `-Op restore` with the byte-compare gate, then the boot's normal recovery.
A failed restore is reported with both texts; the saved file is kept.

## Decision step - keep or restore (its own line in ACTUAL)

Kept (set again after A2, read back) only if CS is CONFIRMED and GravityMark shows NO REGRESSION. If kept, the setting becomes part of the
standing guest configuration and:
- it is recorded in the bench profile record (STANDING.json / BENCH-M1N1.json: `guest_power:
  {CPMINCORES1: 100, set_by: <this id>, saved_previous: <indices>}`) and re-asserted + read back by the stage
  scripts at every boot, like the device switches;
- `investigation/perf-baseline.json` is NO LONGER valid for CS (and must be re-checked for GM): it is
  re-established as its OWN experiment id (PARK-BASE) by the existing rule - mean of the per-boot worst of warm
  r2 / r3 over three boots with the setting on, GM likewise - before any later package is gated; until then
  gates compare within the boot only;
- the idle cost is stated to Pavel with the settled-idle numbers of this block (P-cluster state share and
  frequency at idle, before against after); a battery-proxy measurement needs the power line's SMC receipts and
  is a follow-up, not part of this block.
If restored, nothing else changes.

## WHAT IS STILL UNKNOWN

- Idle power cost of never parking the P cores (only the idle frequency/state share is measured here).
- Whether 100 is needed or a smaller minimum (50 = two cores) gives the same CS result at lower idle cost -
  a later single-variable step, not this block.
- Whether the gain holds for other single-thread-bound titles; CS is the only one measured.
