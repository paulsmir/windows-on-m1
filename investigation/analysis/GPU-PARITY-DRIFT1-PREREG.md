# DRIFT-1: preregistration - why GravityMark FULL drops over a long boot (offline, 2026-11-18)

Class D. One boot of its own on the standing pair, accepted package, no change of any kind. Id from the bench.

## Hypothesis

The level shift of GravityMark FULL within one boot (EXP2719: 8372 at 20 min and 8381 at 24 min; 8216 at 44,
8199 at 72, 8162 at 107 min) is caused by sustained heat (H-thermal) or by state accumulated in the guest over
the boot (H-state). The experiment separates the two.

## WHY THIS HYPOTHESIS

1. The loss is a level shift between runs: +1.0..+3.6 % in every 30-s window of the benchmark, not growing
   toward the end of a run (`-times` files of f0a/f0b/f1/f2). Something that persists between runs.
2. Where GPU state exists (eight FULL runs of EXP2366..2380, 12..22 min of boot age) the GPU held its top state
   95.9..97.1 % with 0.1 % below target at up to 92 C and no loss; nothing was recorded beyond 25 min or for
   the CPU, so heat is neither shown nor excluded for the drifting runs.
3. The drifting boot also accumulated: 20+ GPU runs, a Wi-Fi device restart at 30 min, association and radio
   load, three CS runs with Steam. Uptime and these are confounded (r = -0.89 with uptime, n = 5).

## WINDOWS CONTRACT / AGX CONTRACT

Nothing exercised or changed. The firmware's power controller chooses the GPU state; Wom1GpuPerf reports time
per state, time below target, temperature and power (render_gpu_perf.h; the frequency field is not live).

## TRANSLATION

Standing pair, package 30.0.2481.0 + the four switches (read back), Steam not started, Wi-Fi in the state the
standing profile boots with and NOT changed during the boot (no restart, no association change).
1. Cold: the machine has been at the proxy or off for at least 20 minutes before the launch.
2. Settle gate, census. F1 = GravityMark FULL as the FIRST GPU workload of the boot.
3. Load: back-to-back GravityMark HD PERF runs for 40 minutes (memory gate before each; a refused start is
   waited out, not skipped).
4. F2 = FULL directly after the load.
5. Idle 15 minutes, nothing running. F3 = FULL.
Around every FULL: Wom1GpuPerf snapshot within 1 minute before and immediately after
(`tools/agx_gpu_perf_decode.py --since`), pool receipt (SlabContiguous / SlabChunked deltas, ReserveFailures),
census (Available, commit, pools, standby, top processes), P-cluster fingerprint and the m1n1 CPPC lines of the
window, boot age and Available MBytes in the result line, `-times` file.

## Expected, per hypothesis

| reading | F2 against F1 | F3 against F1 | GPU state shares / below target in F2 | guest state at F2, F3 |
|---|---|---|---|---|
| H-thermal (GPU) | -1.5..-3 % | within 1 % (recovered) | top-state share lower or below-target above 0.1 %, temperature higher than at F1 | unchanged |
| H-thermal (CPU) | -1.5..-3 % | within 1 % (recovered) | GPU shares unchanged | P-cluster frequency share at speed lower in F2 than F1 |
| H-state | -1.5..-3 % | still -1.5..-3 % | unchanged | something moved and stayed: chunked-slab share, Available, standby, a process |
| no drift without the standing variables | within 1 % | within 1 % | unchanged | unchanged |

"No drift" means the EXP2719 drift needs what this boot deliberately leaves out (Wi-Fi restart / association,
radio load, Steam). A result outside all four rows is recorded as such.
Reference: F1 is expected inside the band of early runs (8256..8424; EXP2719 early 8372 / 8381).

## Verdict rules, stop, recovery

- F1/F2/F3 are compared only if each is memory-valid (start at or above 4000 MB, ReserveFailures unchanged).
- H-thermal CONFIRMED: F2 at least 1.5 % below F1 and F3 within 1 % of F1. H-state CONFIRMED: F2 and F3 both at
  least 1.5 % below F1. One FULL per point: a difference under 1.5 % is "no drift shown" (the same-boot repeat
  spread of FULL is about 0.1..2 %: 8424 / 8256 in EXP2366, 8372 / 8381 in EXP2719).
- Stop and recovery as every GPU experiment on the standing pair.
- Conditional arm (architect): the same three points on the GPU pair, on another day, ONLY if this boot reads
  H-state - to tell a standing-profile cause from a general one. Not before.

## WHAT IS STILL UNKNOWN

- Whether one F1/F2/F3 triple is enough given the repeat spread; if F2 is between 1 and 1.5 % below F1 the
  boot is repeated once before any conclusion.
- CPU temperature: no receipt exists; only requested CPU states and the guest's frequency counters.
- Whether the macOS reference shows the same behaviour over 100 minutes (its two HD runs at 8 and 18 minutes
  rose, 9946 -> 10073).

Bench time: about 75 minutes (boot + settle 8, F1 4, load 40, F2 4, idle 15, F3 4) plus recovery.
