# GPU parity: remaining levers, ranked (2026-11-18, offline)

Companion of GPU-PARITY-GAP-20261118.md (gap: +2.7..+3.1 ms per HD frame, 84..86 % of macOS; split of the
PERF window: compute work 1.29, render rows 1.13, gaps before compute 0.45, Apple's cross-frame overlap 0.27).
Classes as in GPU_DRIVER_ARCHITECTURE.md: C contract, I infrastructure, O optimisation, D diagnostic.
A lever is listed only with a measured fact behind it. "Bound" = everything of that kind removed; it is not a
prediction.

## 1. Ranking

| # | lever | class | bound, ms per HD frame | evidence | cost | falsified by |
|---|---|---|---|---|---|---|
| 1 | DRAM fast configuration while the GPU works (DRAMFAST) | D first, then C (platform) | 1.3..2.0 | below, 2.1 | one boot, no package (step 1) | gather ratios unchanged with a verified FAST arm |
| 2 | P-core parking / platform power provisioning | C (platform) | CS +9.6 % measured; GM 0 measured | 2.2 | provisioning design, idle-power validation, Pavel's approval | already confirmed for CS; open is only the shipped form |
| 3 | Firmware queue deeper than two (hand-over gaps) | I then O | <= 0.8 | 2.3 | XL (KMD scheduler) | per-job kick stamps showing the gaps are firmware floor |
| 4 | Cross-frame lead (N4c v4: C0 of frame N+1 beside R7 of N) | O on I | 0.27..0.35 | 2.4 | one boot shadow, one boot ABBA | shadow arm: allowed pairs near 0, or tracking cost above the gain |
| 5 | Constant-buffer row loads kept in flight (compiler) | O | <= 0.13 | 2.5 | compiler scheduling work, 1 boot | C1 probe row stays 1.31 after the change |
| 6 | R5 planet pixel shader: store elision / statistics variant | O | <= 0.15 / <= 0.12 | 2.6 | small | R5 3D unchanged |

Order rule: #1 goes first because it is the cheapest experiment with the largest bound and because its result
changes the size of #3..#6 (they are sized against a compute ratio that #1 may move). #2 is not a GravityMark
lever but is the only measured Counter-Strike lever and shares its mechanism with #1.

## 2. Evidence and arithmetic per lever

### 2.1 DRAMFAST: DRAM stays in the slow configuration during every GPU measurement

Facts:
- m1n1 switches the DRAM controller between two configurations and follows only the P cluster: fast when the P
  cluster is at or above 2184 MHz (`mcx-fast-pcpu-frequency`), slow otherwise (bench m1n1 `src/hv_cppc.c`
  cluster_update, `src/mcc.c` mcc_dramcfg_set_fast: DCS DRAMCFG0/1 on all 8 channels). The macOS kernel has the
  same rule (`AppleT8103MemCacheController::_mccSelectDynamicDRAMCFGMode`, static reading, EXP2245 BEFORE).
- In our GPU runs the P cluster is parked: GravityMark arms of EXP2459 show P-cluster mean 612..1057 MHz with
  0..8 of 300 samples at or above 2184 MHz; EXP2460 GM arms 0..2 fast samples; the gather-probe windows of
  EXP2390 / 2392 / 2393 show dram_fast = 0 in 5 of 7, 5 of 6, 5 of 6 and 10 of 12 samples.
- On identical shader code our GPU memory loads are slower than macOS: gathers 1.19 (1 MB) / 1.43 (4 MB) /
  0.99 (16 MB) / 1.32 (64 MB), coalesced 1.41 at 64 MB (EXP2388, reproduced EXP2389..2393). Arithmetic-only
  kernels are at parity or 2..3 % faster (CLKTWIN, EXP2345 against MACOS-20261112).
- Everything memory-touching in GravityMark carries a similar factor: compute jobs 1.13..1.14 against Apple GPU
  spans, flat over the run, in three different kernel chains; R5 3D 1.18 (161 buffer loads and 56 samples in
  the planet shader's loops).
- Excluded at GPU state P6 on identical code: leaf attribute (EXP2392), broker TLB invalidations (0 counted),
  guest-physical placement (EXP2393), GPU clock, core count, code form.
- NOT excluded: the DRAM configuration. The only test (EXP2246, "neutral for GPU") ran with the GPU about 65 %
  in P1 (EXP2265) and is recorded as invalid at P6 (state entry 2026-11-13T11:44Z); state entry
  2026-11-13T14:19Z lists it as not tested. With the fast configuration CPU pointer chasing is 8 % faster
  (EXP2246).
- GravityMark pinned to the P cores showed no gain (EXP2459), but those arms were not fast arms (see above), so
  they do not test this.

Arithmetic of the bound: if the whole memory-side excess goes, compute returns to Apple's work
(-1.29 ms in the PERF window) and R5 3D loses its 1.18 factor (-0.24 ms at 10..70 s, about -0.7 ms after 130 s):
1.3..2.0 ms of 19.3 = 7..10 %, i.e. 90..94 % of macOS. A lower estimate from the probe rows alone: the three
kernels with a priced memory share (k48, C0 and C2 traversals) give 0.05..0.20 + up to 0.31 + up to 0.10 ms
(optwin-codegate2 table 3) = 0.2..0.6 ms = 1..3 %.

Against it (reasons the prior is not high): the 16 MB gather row is at parity in every pairing; the 1 MB row
(inside the 8 MiB system cache) is also slow, which a DRAM timing change should not move; whether macOS was in
the fast configuration during its GravityMark and probe runs is not recorded.

What it costs: step 1 changes nothing in the driver or firmware (a busy thread pinned to one P core holds the
P cluster at its top state; EXP2459/2468/2469 show dram_fast = 1 follows). One boot, about 70 minutes.
If confirmed, the fix is a platform-policy change (class C: the DRAM configuration must follow the GPU as well
as the P cluster), in m1n1 today and in the platform power code later; a force-fast m1n1 flag is step 2.

Falsifier: in arms verified FAST by the receipt (every CPPC line dram_fast = 1, P state >= 8) the gather ratios
against the macOS table stay within 2 % of 1.19 / 1.43 / 1.32 and GM compute work moves less than 2 %.

Preregistration: GPU-PARITY-DRAMFAST1-PREREG.md.

### 2.2 P-core parking (Counter-Strike)

- EXP2468: CPMINCORES1 = 100 for one run: 56.706 / 56.762 against 51.718 / 51.741 (+9.6 %), restored and
  re-measured 51.891. Mechanism confirmed: Windows parks the class-1 cores; harness priority (EXP2460),
  foreground (EXP2467) and the _CPC scale (EXP2469) are refuted.
- GravityMark does not respond to placement (EXP2459 / 2460: about 53 fps with P busy and with P parked).
- Not a driver change. Owner: platform power provisioning (documented vendor settings), delivered with the
  installer; idle power must be validated. Any guest power setting needs Pavel's approval.
- If 2.1 is confirmed, part of the +9.6 % is the DRAM configuration and the provisioning target changes
  (the DRAM rule could then be fixed without unparking). That is why 2.1 runs first.

### 2.3 Firmware queue deeper than two

- Two-plane traced arm (EXP2366 t): gap before each job C0 0.148, C2 0.094, C4 0.077, C6 0.126, R5 0.369,
  R7 0.293 (R5/R7 include their TA) = 1.11 ms; R1 and R3 gaps are dominated by TA and cannot be split.
  Apple's non-busy time is 0.19 ms in the same range. The firmware start floor (about 0.31 ms per frame) is at
  parity (R12), so the removable part is at most about 0.8 ms; identified parts: depth-one launches at R5/R7
  (0.27..0.47, R12/R14) and critical-path detect 0.39.
- Interrupt completion does not shorten detect (EXP2273: firmware/hypervisor notification latency).
  Requeue is in (+1.05 %, EXP2316). Render pairs (K1) are a condition of the 0x116 hang and stay off.
- Lever: the KMD keeps at most two jobs in the firmware; macOS and Asahi queue the frame's jobs ahead. Effort XL.
  No design note exists. Not preparable as "one switch". Sizing first, from the existing hot job ring
  (`Wom1JobTiming971Hot`) with one mid-run snapshot during GravityMark; no new receipt is needed (section 4).

### 2.4 Cross-frame lead (N4c)

- Apple runs the last render's 3D of frame N beside the first compute of N+1: 0.31..0.32 ms at HD in every
  frame (R3, r5-macos-submission), 0.272 in the PERF range. Ours never overlaps (0 of 3097 frames); there is no
  data conflict R7(N) -> C0(N+1) (0 of 4004).
- v1 regressed (EXP2317/2318), v2/v3 were refused on the kept side (EXP2323, EXP2327), v4 (3e07a3bdc) exists
  offline only; its shadow arm never produced a valid reading (EXP2330 hung under K1). EXP2327 suggests the
  tracking itself may cost about 2.5 % FULL (hypothesis, one boot).
- Bound 0.27..0.35 ms = 1.4..1.8 %.

### 2.5 Constant-buffer row loads in flight (compiler)

- Probe row C1: ours 1.31x macOS; the code gate explains it fully: ours waits after every row load (16 x 1),
  Apple keeps up to about 15 in flight (optwin-codegate2). Loads per wait in GravityMark: C0 traversal 1.69
  against 2.41, C2 traversal 1.81 against 2.85, k48 equal.
- Priced for GravityMark at 0.04..0.05 ms in each of k48 and the C0 traversal, with the wait surplus of the
  traversals 0.075 + 0.024 ms: <= 0.13 ms = 0.7 %. EXP2315 (single wait slot) measured -0.048 ms in the C0
  traversal and nothing in k48; the anti-loop decision of 2026-11-10 closes wait-slot variants for k48.
- Below the 1 % noise floor of the PERF comparison on its own. Worth doing as a compiler correctness-of-form
  item only together with other compute work; not a parity lever.

### 2.6 R5 planet pixel shader

- 5860 instructions against Apple's 3494, runs 1.18x (fit R5_3d = -0.11 + 1.183 x Apple). Configuration is at
  Asahi parity (R6). Tried and closed: bindless T5b (-0.029 ms), statistics prolog (-0.031 / -0.010 ms).
- Left: store elision after DiscardResource (<= 0.15 ms, hypothesis from R6), production statistics variant
  (<= 0.6 % FULL, inconclusive EXP2339). The 1.18 itself has no identified owner; 2.1 is its first candidate.

## 3. Closed, not to be reopened without new evidence

GPU clock and core count (CLKTWIN both sides); dispatch structure, group size, barriers (kernel-cost);
`EncoderParams.unk_mask` (EXP2347); leaf data attribute (EXP2392); physical placement (EXP2393); interrupt
completion as an FPS lever (EXP2273); DWM composition for windowed GravityMark (removed, EXP2363..2368);
wait-slot policy for k48 (EXP2315); OV5 / OV8 overlaps (application barriers forbid them); harness priority,
foreground and _CPC scale for CS placement.

## 4. Not determinable offline, and the one measurement that settles each

| unknown | single measurement |
|---|---|
| Does the DRAM configuration move GPU memory-load cost at P6? | DRAMFAST-1 (one boot, prepared) |
| Was macOS in the DRAM fast configuration during its GravityMark and probe captures? | one macOS session: `powermetrics --samplers cpu_power` during GM HD `-temporal 0` and the gather probe (P-cluster frequency residency at or above 2184 MHz) |
| Current FULL score and FHD score on the bench standard | one FULL-profile boot of pkg/next 04fe217c2 with HD and FHD FULL pairs (rides in the DRAMFAST-1 boot for HD) |
| Scene-aligned per-job partition on two planes over the whole run | one traced FULL arm (`Wom1JobDiagnostics=1`, `-times`) on the two-plane line |
| Per-client SLC dataset (DSID) assignment and SGX+0xd06030 gating state against macOS | one m1n1 read receipt of SGX+0xd06030 on our side; the macOS side needs a live read under macOS (deferred by the operator) |
| Size of launch, kick and firmware start inside the 0.45 + R5/R7 gaps | NO package change needed (correction 2026-11-18): the stamps exist in the 64-slot `Wom1JobTiming971Hot` ring (worker pickup, build, kick, firmware progress, completion, notify; `tools/agx_gpu_frame_breakdown.py --kmd-timing`). Missing is only a snapshot taken mid-run during GravityMark on the two-plane line: the recorded ones are post-run or of other scenes (EXP2366 post-f0a: 60 slots, DWM-only tail; kick to firmware progress median 255 us, completion to next kick 202 us - not GM values). One mid-run snapshot in a traced arm = 8 GM frames; added to block C of DRAMFAST-1 |
| Cost of N4c tracking and its allowed-pair rate | one shadow boot of v4 (no K1) |
| What a macOS reference for Counter-Strike is | a decision, not a measurement: the HL1 engine is a 32-bit Windows OpenGL title here; a native macOS build cannot run on macOS 15 (my reading, not verified on the machine). Options: accept "no reference, track against our own unparked figure 56.7", or pick a different cross-platform OpenGL/Direct3D title for the second parity benchmark |
| Idle-power cost of unparked P cores / of DRAM fast held under GPU load | SMC power receipts (PSTR) over a 10-minute settled idle and a GM run, both policies; needs the AppleSmc receipts of the power line |

## 5. Update after DRAMFAST-1 (EXP2722, 2026-11-18)

- Lever 1 (DRAM fast) is bounded, not confirmed: a scene-matched split of the four non-spinner arms gives
  +0.7 % +- 0.5 % for seconds with the P cluster fast; holding DRAM fast for a whole run is worth at most about
  1.3 % in the PERF window and 0.3 % in a FULL run (best estimate 0.5 % / 0.1 %). The spinner arms were slower
  (-3 / -11 % PERF, -25 % FULL) with the cause not separated from the occupation of processor 7. The premise
  "P cores parked in every GPU run" was wrong for these runs (P-fast share 9..46 % PERF, 85 % FULL).
  Step 2 (m1n1 policy op) is not launched. The gather-probe rows were not run and stay untested.
- Ranking now: (1) firmware queue depth / hand-over gaps, <= 0.8 ms; (2) cross-frame lead, 0.27..0.35 ms;
  (3) DRAM held fast, <= 1.3 %; (4) constant-buffer loads in flight, <= 0.13 ms; (5) R5 store elision,
  <= 0.15 ms. Together about 8 % of a 16 % gap: the compute ratio 1.12..1.14 (1.29 ms) has no owner.
- New observation to follow: occupying one P core costs GravityMark 3..25 %, an E core nothing - thread
  placement under CPU contention (arms P4 / P7 / E1 ordered at the bench).
Details: shared note `gpu-dramfast1-analysis.md`.

## 6. Lever "firmware queue depth / hand-over gaps" sized from recorded hot-ring snapshots (2026-11-18)

Source: 14 mid-run `Wom1JobTiming971Hot` snapshots of GravityMark HD (EXP2331, 2332, 2335, 2337, 2347; ring
layout v5, 95 frames; one-plane configuration), decoded per job position. Scripts in the session scratchpad
(not committed). EXP2339 has no mid-run snapshot (my earlier pointer was wrong).

- With the PF1 fold (today's default): R5 and R7 are kicked at depth two in 34/35 and 33/33 frames. The only
  depth-one render is R3, in 20 of 35 frames, always with refusal 55 = a compositor job in between - which the
  two-plane path removed (class e = 0 since EXP2363).
- Firmware-clock gap before a depth-two job: 47..55 us at C0, C2, C4, C6 (and 51..53 us at depth-two renders
  where a stamp exists). That is the hand-over floor: about 50 us x 8 jobs = about 0.4 ms per frame.
  Apple's whole non-busy time is 0.19 ms in the same range.
- Depth-one cost where it still occurs (fold off): complete -> kick 106..123 us, then kick -> firmware start
  about 256 us on an idle GPU. Critical-path detection 8..119 us per frame.
- Not measurable from these stamps: a fresh firmware start for renders without a prelude (R1/R3/R5 under the
  fold, R7): needs the TA start stamp.

Consequence: on the two-plane, fold-on configuration the hand-over that a deeper queue could remove is the
floor itself, about 0.4 ms against Apple's 0.19 ms: the lever's bound is about 0.2 ms (1 %), not 0.8 ms.
My earlier 0.8 ms counted the gaps before R5 and R7 from the EXP2366 estimate, which contain tiler time, not
idle. The mid-run snapshot rider in the R1+R3 checkpoint stays as the confirmation on two planes, but no
design work on queue depth is justified before it.

Ranking after this: cross-frame lead 0.27..0.35 ms; hand-over floor <= 0.2 ms; DRAM <= 1.3 % PERF; constant-
buffer loads <= 0.13 ms; R5 stores <= 0.15 ms - together about 5 % of a 16 % gap. About 2.4 of the 3.1 ms are
GPU WORK time above Apple's (compute 1.29 ms, render rows 1.13 ms), i.e. the memory-path question that CACHE-1
tests is where parity is decided.
