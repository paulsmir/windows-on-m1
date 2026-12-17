# DRAMFAST-1: preregistration (offline, 2026-11-18; no hardware run ordered)

RESULT (EXP2722, blocks B and D only): hypothesis REJECTED for GravityMark - the P arms were slower, the
control arms were not slow-only. Analysis and the bound on the lever: shared note `gpu-dramfast1-analysis.md`;
ranking updated in GPU-PARITY-LEVERS-20261118.md section 5.

Class D (measurement). One boot, bench standard unchanged: m1n1 6a9c2435 + Mu MUCPC001 d9fe3a34 + package
pkg/next 04fe217c2 (`.local/experiments/BENCH-M1N1.json`). No driver, firmware, m1n1, Mu or guest-setting
change. Experiment id: assigned by the bench owner at launch.

## Hypothesis

With the DRAM controller in its fast configuration during the whole arm (dram_fast = 1), GPU memory loads on
identical shader code cost what they cost under macOS, and GravityMark's compute work drops accordingly.

Single variable: the DRAM configuration m1n1 holds during the arm, set through the only existing mechanism
(m1n1 follows the P-cluster frequency): a busy thread pinned to P core 7 for the duration of the arm.

## WHY THIS HYPOTHESIS

1. Identical code, slower memory: gather rows ours / macOS 1.19 (1 MB), 1.43 (4 MB), 1.32 (64 MB), coalesced
   1.41 at 64 MB (EXP2388, reproduced to two decimals in EXP2389..2393), while arithmetic kernels are at parity
   (EXP2345 against MACOS-20261112). Leaf attribute, TLB invalidations, placement, clock, core count and code
   form are excluded at P6; the DRAM configuration is the one memory-side state that was never tested at P6
   (EXP2246 ran with the GPU about 65 % in P1 and is recorded as invalid for this question).
2. The state differs in fact: every recorded GPU arm of ours ran with the P cluster parked and dram_fast = 0
   (EXP2459 GM arms: 0..8 of 300 samples at or above 2184 MHz; EXP2390/2392/2393 probe windows: fast in 1..2 of
   6..12 snapshots), and the fast configuration is measurably faster for memory-bound CPU work (-8 % pointer
   chase, EXP2246).
3. The size fits one uniform cause: compute jobs 1.13..1.14 in three unrelated kernel chains, flat over the
   run, and R5's pixel work 1.18; no per-kernel count explains more than a part (kernel-cost report).

## WINDOWS CONTRACT

None is exercised or changed. Windows requests P-cluster performance through _CPC (accepted since EXP2248);
which cores it parks is its own policy. The experiment loads one core through ordinary process affinity
(`Process.ProcessorAffinity`), no power setting.

## AGX / PLATFORM CONTRACT

- m1n1 bench image: `hv_cppc.c` cluster_update() calls mcc_dramcfg_set_fast(1) when the P cluster's selected
  state is at or above `mcx-fast-pcpu-frequency` (2184 MHz = state 8) and (0) below; `mcc.c` writes DCS
  DRAMCFG0/DRAMCFG1 on all 8 channels (fast = ADT dramcfg-data[0], slow = the values iBoot left). Receipt:
  `HV: CPPC ... | P ... ps=N | dram_fast=B` in full.log.
- macOS applies the same rule from the same ADT property (static reading of the kernel, EXP2245 BEFORE).
- Asahi's m1n1 defines the values and never applies them; Asahi is not a reference for this state.
- The GPU firmware and the GPU power state are not touched; the GPU must be in P6 for the measured windows
  (rule of EXP2265).

## TRANSLATION

Arm "P" = `tools/agx_pcore_spin.ps1 -Seconds <arm length + 20> -Affinity 0x80` started 10 s before the
workload. Arm "0" = nothing. Arm "E" = the same spinner with `-Affinity 0x01` (one busy core on the E cluster:
same CPU occupancy and heat, no P-cluster frequency, DRAM stays slow) as the occupancy control.

Arm validity, per arm (rule corrected after the bench owner's review of 446d80883):

- What the receipt proves (m1n1 `src/hv_cppc.c`, report block of cppc_hook): `ps=` and `dram_fast=` are values
  at print time; the dt_ms window before the print is summarised only by `tr=` (cluster transitions), and m1n1
  flips the DRAM configuration at every crossing of state 8. A line with P `tr` above 0 therefore proves
  nothing about its window. The receipt prints only after its 10-s interval on a CPPC register access
  (EXP2468: median window 11.5 s, longest 89.7 s).
- Tool: `python3 tools/agx_dram_fast_arm.py <tag> <arm>/m1n1-cppc.txt --skip-first --fingerprint
  <arm>/fingerprint.txt`. Lines are assigned by window, not by print time: windows of consecutive lines are
  contiguous, so `--skip-first` drops the one line whose window can start before the arm.
- P arm valid = `FAST` (every remaining line dram_fast = 1, P ps >= 8, P tr = 0; the expected shape with a
  saturated pinned core). `FAST_SAMPLED` (transitions present, but the guest's per-second frequency samples show
  a P core at or above 2184 MHz in at least 90 % of seconds) is accepted as a weaker arm and marked as such in
  ACTUAL; a verdict CONFIRMED needs at least one strict FAST arm per block.
- 0 and E arm valid = `SLOW`, or `SLOW_SAMPLED` (all lines dram_fast = 0 and ps < 8, transitions present, P core
  at or above 2184 MHz in at most 10 % of sampled seconds). The strict form is not expected for the 0 arms:
  recorded parked-P windows carry P tr 3..37 (EXP2468 controls: sample share 2.7 % and 5.3 %; EXP2459 GM arms
  0..2.7 %). The share is printed next to each number; a fast share of x % in a 0 arm shrinks a real effect by
  about x %, which the half-excess rule tolerates up to 10 %.
- `MIXED` = discarded, repeated once, never read as evidence. `INSUFFICIENT` (fewer than two whole windows after
  the boundary line) = the arm is too short for the receipt cadence: repeated once with the workload run twice
  back to back under one spinner; it is not a verdict input. Arms are at least 100 s (the GM PERF arm) so that
  several windows fit.
- Check on recorded arms with the corrected rule: EXP2468 prio-pk1 (P unparked, tr = 22) -> MIXED by the
  receipt alone, FAST_SAMPLED with the samples (share 94.7 %); prio-ctl1 -> SLOW_SAMPLED (2.7 %).
- Pre-check at the start of the boot, before block A (the mapping "Windows processor 7 = a P core that drives
  m1n1's P cluster" is an assumption): 40 s of the P spinner alone; require at least two receipt lines with P
  ps >= 8, tr = 0, dram_fast = 1 after the boundary line. If not: stop, read the lines and the fingerprint,
  re-map the affinity (0x10..0x80) or lengthen; no block starts on an unproven spinner. Then 30 s without it and
  one line with dram_fast = 0 (the configuration returns).
- Conditions of the bench owner's acceptance (2026-11-18): (1) the fingerprint passed to `--fingerprint` is cut
  to the same window as the CPPC lines that remain after `--skip-first` (from the print time of the boundary
  line to the last line of the arm), not the whole arm with the spinner lead-in; the probe writes that cut file
  per arm. (2) The pre-check also proves the mapping the tool assumes (`--p-first-core 4`: Windows processors
  4-7 are the P cluster): during the 40 s P spinner the fingerprint must show the high frequency on processors
  4-7 and not on 0-3. If it does not, the spinner affinity and `--p-first-core` are changed together, and the
  pre-check is repeated before any block.
- After EXP2722 (2026-11-18): (1) the pre-check runs with the real workload - one short GravityMark run
  without and one with the spinner - and reports the CPPC print cadence and the P-fast share of the control
  run; the spinner-alone check showed neither that a pegged cluster prints one line per arm nor that the
  control arms are not slow-only. (2) Long windows: the probe stamps each CPPC line with the host receive time
  (`@<epoch_ms> `) and the tool is called with `--load-start-ms --arm-start-ms --arm-end-ms`; a line counts
  when its window lies inside the load, and the counted windows must cover 80 % of the arm.
- Bench facts: one wrapper .ps1 per arm type (the task wrapper forwards no arguments); the probe binary is the
  EXP2393 one by its recorded hash.

Order in the boot (after suite and warm-up, quiet-guest gate before each block):

| block | arms | reads |
|---|---|---|
| A. gather probe (OPTWING1 rows of the EXP2393 probe, pool segment, GM binding form) | 0, P, P, 0, E | G1u / G1du / G1cu at 1, 4, 16, 64 MB; C1; T1; S1 (arithmetic control); GPU P6 share from Wom1GpuPerf around each arm |
| B. GM HD windowed 100k `-temporal 0` PERF | w, 0, P, P, 0, E | fps_frames (`agx_gm_perf.py summary --skip 10 --window 60`), compare = paired blocks |
| C. GM traced PERF (`Wom1JobDiagnostics=1`, same boot) | 0, P | firmware compute work C0/C2/C4/C6 and R5 3D per frame (nb.py) ; in the 0 arm one KMD receipt snapshot mid-run (about 40 s in, the `mid` form of EXP2339) for the hot job ring (lever 3 sizing, see GPU-PARITY-LEVERS section 2.3) |
| D. GM FULL | 0, P | Score, `-times` |
| E. perf gate | standard | post-exp-gate (GM, CS warm r2/r3) - also the first FULL-profile reading of the bench standard |

Bench time: boot and suite 12 min, A 15, B 11, C 4, D 6, E 12, recovery 10 = about 70 minutes.
No package build is needed; the two tools are in this branch. The probe binary is the one of EXP2393
(agx_d3d12_probe with the OPTWING1 step); if it is no longer on the guest it is copied from that experiment's
directory with its recorded hash.

## WHAT IS STILL UNKNOWN

- Whether macOS was in the fast configuration during its GravityMark and probe captures (P-cluster frequency
  was not sampled). If DRAMFAST-1 confirms, this is implied; if it rejects, it no longer matters.
- Whether one saturated core is enough to keep the P cluster at state >= 8 for a whole arm (EXP2459 pinned CS:
  5 of 7 samples; EXP2468 unparked: all). The validity rule decides; nothing is inferred from an invalid arm.
- The P arm also raises the P-cluster frequency for GravityMark's own threads. GravityMark is insensitive to
  placement (EXP2459/2460) and the gather probe is GPU-bound, but P frequency and DRAM configuration are not
  separated by this boot. A positive result is therefore "P cluster at speed", and step 2 (below) separates
  the two.
- Thermal effect of one saturated P core on the GPU state: read from Wom1GpuPerf (P6 share, temperature).

## GPU power state and thermal side (checked in every arm)

- The spinner is a test device, not a product behaviour: it exists only to put the platform into the state under
  test through the mechanism m1n1 already has.
- GPU power state, every arm (the EXP2246 lesson): Wom1GpuPerf is snapshotted before and after each arm
  (`tools/agx_gpu_perf_decode.py --since`); an arm counts only with the GPU in state 6 for at least 85 % of the
  window (GM arms; EXP2347 FULL arm: 94.3 %) and at least 90 % for the gather-probe timed block. The arm table
  in ACTUAL carries P6 share, share below target, temperature range and maximum power next to each number.
- Thermal: one P core at full speed adds package power for about 40 minutes of arm time. The GPU controller can
  answer heat by leaving state 6 or by running "below target"; both are in Wom1GpuPerf (time per state, below
  target share, temperature; recorded GM range without a spinner 45..84 C, EXP2347, and 84..88 C on a warm day,
  EXP2345). A P arm whose P6 share is lower than its neighbouring 0 arms by more than 3 points, or whose
  below-target share exceeds 1 %, is thermally confounded and not a valid FAST arm.
- The E-core spinner arm carries the same occupancy and a comparable heat source without the DRAM change; if the
  E arm moves the numbers, heat or occupancy is the cause and the verdict is not CONFIRMED.
- Arms alternate (0, P, P, 0) so a monotonic warm-up drift shows as a difference between the two 0 arms; a
  difference between the two 0 arms above 1 % makes the block INVALID.

## Expected result, with the reason

- Block A, P arms: gather ratios against the macOS table move toward 1.0 by at least half of their excess
  (1 MB <= 1.10, 4 MB <= 1.22, 64 MB <= 1.16); S1 unchanged within 1 %; the E arm equals the 0 arms within 1 %.
  Reason: the rows are throughput-bound at 4 and 64 MB (dependent = independent cost), i.e. bound by the memory
  system and not by the GPU, and the memory system's timing is the variable.
- Blocks B/C: compute firmware work down 4 % or more (>= 0.45 ms per frame), fps_frames up 2 % or more in both
  P arms against both 0 arms. Reason: compute is 11.8 ms of a 19.1 ms frame and carries 1.12..1.14.
- My prior for "confirmed" is about 40 %: the 16 MB row is at parity today and the 1 MB row lies inside the
  system cache, which a DRAM timing change should not reach.

## Verdict rules (fixed before the run)

- CONFIRMED: in valid arms, at least two of the three excess rows (1, 4, 64 MB G1u) lose half their excess AND
  compute work falls >= 2 % in block C AND the E arm does not show the effect.
- REJECTED: valid FAST arms, every gather ratio within 2 % of the 0 arms and compute work within 2 %. The DRAM
  configuration then joins the excluded list at P6 for good; no second form.
- PARTIAL: gather rows move, GravityMark does not (or the reverse): recorded as such; step 2 is still needed to
  name the owner.
- INVALID: fewer than two FAST arms per block, or GPU P6 share below 85 % in a measured window.

## Failure criteria (stop conditions during the run)

Suite below 119/0, any bugcheck, TDR or reset receipt, a GM err file not empty, quiet-guest gate not reached
in 15 minutes, spinner still running 30 s after its arm (it ends by itself; a leftover process is killed by
exact PID and the next arm waits for SLOW).

## Recovery

Nothing is installed or changed beyond a standard package boot: the standard recover.sh of the experiment
(notifying waiter, 15-minute bound). The spinner changes no setting; a reboot removes it in any case.

## Step 2 (only after CONFIRMED or PARTIAL; not built yet)

m1n1 build flag that holds the DRAM fast configuration independent of the P cluster (one condition in
hv_cppc.c cluster_update plus the launch value), same boot plan without the spinner. That separates the DRAM
configuration from the P-cluster frequency and is the measurement form of the fix. The production rule
(class C, platform policy: DRAM configuration follows GPU activity as well as the P cluster) and its idle-power
check are designed from that result.

## Offline gates of this preparation

- `tests/test_agx_dram_fast_arm.py`: 11 tests on real receipt lines of EXP2468 (print-time state with transitions in
  the window reads MIXED; strict and sampled forms; boundary line; too few windows).
- Tool run on recorded arms: EXP2468 prio-pk1 -> MIXED without the samples and FAST_SAMPLED with them (tr = 22; share 94.7 %), prio-ctl1 -> SLOW_SAMPLED (2.7 %), prio-ctl2 -> SLOW_SAMPLED (5.3 %).
- `tools/agx_pcore_spin.ps1` is not run on hardware yet (PowerShell 5.1 syntax only); its first use is the
  boot's own validity check.
