# GravityMark gap to macOS: independent review (2026-12-04)

Author: the independent review session (branch `claude/gpu-gap-review-345755`). Offline only: existing logs, no
hardware run. M = measured by me today from the named file; I = inferred; H = hypothesis.

Working rules of this note:
1. After a context reset, re-read sections 3.x, 11-16 and the latest ledger section (72, 73) before writing any
   statement about where the gap is, what was compared with macOS, or what has no owner. Section 71.5 was written
   without doing so and had to be withdrawn.

## 1. Result in five lines

1. Score gap 8907 vs 10117 = 1210 points (12.0 % of macOS). It has three parts: a start stall inside the scored
   window (about 185 points), GPU work that is slower in every scene by a near-constant ratio (about 965 points) and
   time between jobs (about 60 points).
2. Steady-state frame gap +1.50 ms = compute +0.82 + render +0.59 + other +0.08 (M). The table closes on both sides.
3. The existing claim "+1.43 ms compute = C0 0.55 / C2 0.49 / C4 0.32 / C6 0.07" is too high today: measured
   C0 +0.33 / C2 +0.17 / C4 +0.25 / C6 +0.07 = +0.82 on 30.0.3040.0. The "unmeasured 0.84" in C2/C4/C6 is 0.49.
4. Render owns 40 % of the steady gap and has no active work: R5 +0.33 is as large as all of C0, R7 +0.14, R3 +0.10.
   The line found R5 on 2026-11-10 ("R5 3D, proportional 18.5 %, no lever") and has not returned to it.
5. Not owners (M): GPU clock (97.0 % of the run at the top state), time between jobs (+0.08 ms), CPU load
   (GravityMark is GPU-bound), scene ramp (ratio is flat over the whole run).

## 2. Sources

- Ours, standing build 30.0.3040.0 (EXP3086, promotion boot):
  - FULL runs f1 / f2: `EXP3086-crows/evidence/gate/gm-gm3086f{1,2}/gm3086f{1,2}-times.txt` and `-out.txt`
    (score 8907 / 8904, 53.3 fps), `gpuperf.txt`, `gp1c-tables.txt`.
  - PERF runs p1 / p2 with UMD trace: `gm-gm3086p{1,2}/gm3086p{1,2}-umd.log`.
- macOS 15.7.8, same machine:
  - FULL runs: `EXP2831-macos/out-20261120T095839Z/F{1,2,3}-times.txt` and `-out.txt` (10117 / 10096 / 10111).
  - Per-encoder capture: `MACOS-20261105-metal-timing/split-hd.csv.gz` (score 10073 with the capture on, so it does
    not disturb the run); unsplit per-frame capture `hd.csv` (9946).
- All paths are under `.local/experiments/` (untracked).
- Tools: `tools/agx_gpu_frame_breakdown.py` (parse / timeline), `tools/agx_startup_breakdown.py`; my reader
  `gap_groups.py` is in the shared notes folder of the architect session (not tracked: it reads untracked data).

## 3. Top-down budget

### 3.1 Whole run, from GravityMark's own per-frame times (M)

GravityMark counts the frames finished in a fixed 167.1 s window; the scene is a function of benchmark time.

| Quantity | ours f1 | macOS F1 |
|---|---|---|
| Score | 8907 | 10117 |
| Frames of 100 ms or more | frame 2: 2.897 s, frame 3: 0.824 s (sum 3.72 s) | frame 4: 0.234 s |
| Mean frame time, 1 s bins from second 6 on | 19.08 ms | 17.22 ms |

- 5 s bins aligned by benchmark time: ours / macOS = 1.065 .. 1.17 in every bin from 5 s to 165 s (mean 1.11,
  frames of 10.7 ms to 25.8 ms). The gap is a ratio, the same in light and heavy scenes.
- Regression over 161 one-second bins: ours = 0.47 ms + 1.081 x macOS, r = 0.994.
- Start stall: we lose 3.72 s of the 167.1 s window in the first two benchmark frames; macOS loses 0.23 s.
  Net 3.49 s = 2.1 % of the window = about 185 points (I: 3.49 s x 53.3 fps).
- Check: steady ratio 1.109 x stall factor 167.1 / 163.4 = 1.134; score ratio 10117 / 8907 = 1.136.

### 3.2 Steady state by job, same benchmark window 14-84 s (M)

Ours p1 (p2 within 0.01 ms on every row). Compute = firmware exact time; render = KMD-bounded span (contains its
kick). Apple = per-encoder time with overlap charged to the earlier encoder. Groups follow the frame's order
C0 R1 C2 R3 C4 R5 C6 R7 (Apple encoders 0-9, 10, 11-13, 14, 15, 16-17, 18-19, 20).

| Group | ours | macOS | delta |
|---|---|---|---|
| C0 | 5.94 | 5.60 | +0.33 |
| C2 | 2.51 | 2.33 | +0.17 |
| C4 | 2.11 | 1.86 | +0.25 |
| C6 | 0.70 | 0.64 | +0.07 |
| compute | 11.25 | 10.43 | +0.82 |
| R1 | 2.10 | 2.09 | +0.01 |
| R3 | 2.03 | 1.93 | +0.10 |
| R5 | 1.80 (3D 1.61) | 1.46 | +0.33 |
| R7 | 0.48 (3D 0.30) | 0.33 | +0.14 |
| render | 6.41 | 5.82 | +0.59 |
| other (frame minus jobs) | 0.43 (compute kick 0.17) | 0.35 | +0.08 |
| frame | 18.09 | 16.59 | +1.50 (ratio 1.090) |

- Windows 14-44 s and 44-84 s give the same split: compute +0.85 / +0.80, render +0.59 / +0.59, other +0.17 / +0.03.
- Caveat: the macOS capture is from 2026-11-05 (10073) and the FULL reference from 2026-11-20 (10117); this window
  shows ratio 1.090 where the FULL files show about 1.10 for the same seconds. The split is good to about 0.1 ms.

### 3.3 Shares of the score gap (1210 points)

| Part | Share | Points | Basis |
|---|---|---|---|
| (a) compute kernel time | 44 % | about 530 | I: 0.82 / 1.50 of the steady part |
| (b) render pass time | 31 % | about 380 | I: 0.59 / 1.50 of the steady part |
| (c) GPU idle between jobs | 4 % | about 55 | I: 0.08 / 1.50 of the steady part |
| (d) start stall in the scored window (CPU / driver) | 15 % | about 185 | M (times files) |
| (e) unknown | 5 % | about 60 | residual of the 1210 |

- GPU clock (M, f1 `gpuperf.txt`): top state 97.0 % of 168.5 s; the 2.9 % at state 1 is the load phase and the
  stall; "below target" 0.1 %. Temperature 39-74 C. Not an owner.
- CPU (M, EXP3085 run.log CPUSUM): 4-20 % per core during the run. Not an owner.
- Present path: not measured here. GravityMark counts rendered frames, so displayed-frame loss (plan row B24) does
  not enter the score.

### 3.4 The gap is job-specific, not common to the GPU (I, from 3.2)

- R1 runs at parity (2.10 vs 2.09 ms) and it is the heaviest render pass. A cause common to all GPU work (clock,
  memory path, firmware configuration, power-on registers) would slow R1 too. It does not.
- Per-job excess ranges from 0 % (R1) through 5-7 % (R3, C0, C2) and 10-13 % (C6, C4) to 23 % (R5) and 44 % (R7).
  The flat whole-frame ratio of 3.1 is a sum of unequal job-specific excesses, not one slowdown.
- Consequence: the remaining owners are per-shader code and per-pass set-up, pass by pass.

### 3.5 What the passes are (M, p1 command stream of one frame)

- R1: two indirect draws, pipeline tag e17b536e. R3: one indirect draw, 5cf5ea58.
- R5: four indirect draws after C4's single dispatch: 52669b33, bf31f405, e22a5191, 10f243e9 (max count 120000).
- R7: six direct draws after C6: 42322fdf, fa88b38b, 59351205 x4.
- R5 and R7 each spend 0.18-0.19 ms before their 3D stage (span minus 3D); for R7 that is the whole excess, for R5
  about half (3D 1.61 vs Apple's whole encoder 1.46).

### 3.6 The start stall by cause (M, p1, the two scored frames, 4.2 s)

- 38 buffers, 612 MiB created inside the scored window: allocation 1.63 s (2.7 ms per MiB), GPU address bind
  0.69 s (1.1 ms per MiB).
- The rest sits in two Execute calls (replay 1.19 s and 0.68 s). The copy commands themselves are cheap (2760 texture
  copies in 57 ms); the time is again memory work inside them: one scene escape 0.41 s, paging waits 0.25 s,
  buffer creation 0.17 s, 334 level uploads 0.11 s.
- So the stall is the cost of creating and mapping memory in the KMD pool and broker, the area the line studied on
  2026-11-10/11 (slab path 5.6 ms per 2 MiB; six variants rejected or parked). The stall was 4.44 s + 0.64 s then
  and is 2.90 s + 0.82 s now.

## 4. Check of the existing arithmetic

- `ROW1-WORK-DEFICIT.md` (2026-11-26) lists compute +1.43, render +0.92, launch / detect +0.6 and cross-frame
  overlap +0.32. That is 3.27 ms against its own frame gap of 2.37 ms. Its Apple jobs add up to 17.10 ms of a
  17.71 ms frame, so Apple has 0.61 ms outside jobs too: the +0.6 row is not a difference, and the overlap row is
  already inside the per-encoder times.
- Today's numbers: other +0.08 (not +0.6), compute +0.82 (not +1.43), render +0.59 (not +0.92).
- Part of the compute change is real progress: C-ROW returned 0.21-0.23 ms (EXP3085), so compute was about +1.05
  before it by my method, not +1.43. C0 +0.55 -> +0.33 fits.
- `BUDGET-CORRECTION-2026-12-04.md` says "unmeasured about 0.84: C2 0.49, C4 0.32, C6 0.07". Measured today:
  C2 +0.17, C4 +0.25, C6 +0.07 = 0.49. C2 is a third of the claim.

## 5. Ranked causes

| # | Cause | Evidence | Smallest experiment | Expected gain |
|---|---|---|---|---|
| 1 | Compute code generation, C0 (traversal x5, k48, k49) | M: +0.33 left. Transplants measured 0.593 code-owned; C-ROW returned about 0.22 | The line's own queue (MT-CF, traversal) | up to 0.33 ms, about 210 points |
| 2 | Render pass R5 (+0.33) and R7 (+0.14) | M: 3.2, 3.5. R5 3D 1.61 vs Apple's whole encoder 1.46; R7 3D 0.30 vs 0.33, so R7's excess is before the 3D stage | Offline first: match R5's four pipelines (3.5) to the Metal oracle and compare the fragment and vertex code; then an Apple shader transplant for the heaviest one (needs the replace path extended from compute to render shaders) | up to 0.47 ms, about 300 points |
| 3 | Compute C4, one kernel (bdb1944a = m164) | M: +0.25 | The line's C4 transplant (in preparation) | up to 0.25 ms, about 160 points |
| 4 | Start stall in the scored window | M: 3.72 s vs 0.23 s. In p1 the same two frames hold resource creation: allocation and bind of 64-256 MiB buffers, paging waits, 334 level uploads, 3126 texture copies | Offline: `agx_startup_breakdown.py` on the two scored frames; then one fix per bucket | up to 3.5 s, about 185 points |
| 5 | Compute C2 (+0.17), C6 (+0.07) | M | After 1 and 3; SPLIT_TAGS on the top C2 kernels | up to 0.24 ms, about 150 points |
| 6 | R3 (+0.10) | M | With 2 | about 65 points |
| 7 | Time between jobs | M: +0.08 | none | not worth a run |

## 6. Where I disagree with the existing line

1. It works only on compute. Render is 40 % of the steady gap and has no owner. R5 alone equals what is left of C0.
2. Its compute prize is overstated. +0.82 is left, not +1.20 (1.43 minus C-ROW). The "0.84 unmeasured" is 0.49.
3. C4 before C2: C4 is one kernel and +0.25; C2 is many kernels and +0.17. The line's order (C4 transplant next) is
   right; its C2 estimate is not.
4. The start stall was priced by the line on 2026-11-10 (247 frames) and parked on 2026-11-11 after the pool-ladder
   reject; plan rows B1 and B22 file it as load time. It is inside the scored window and still worth about 185
   points, more than C-ROW returned (+111). It should be an open score row with an owner.
5. I withdraw my own first hypothesis (time between jobs, our eight submissions against Apple's one command
   buffer): measured +0.08 ms. Apple has 0.35 ms outside its encoders, we have 0.43.

## 7. Not verified

- Which draws and shaders form R5 and R7, and whether Apple's R5 / R7 encoder times hide TA work that runs beside
  the compute before them (the line's earlier reading: 0.18-0.19 ms each).
- The split of the stall between allocation, bind / paging, uploads and shader variants on the scored frames
  (my closing-receipt attribution of p1: map / residency 1.0 s, paging wait 0.77 s, buffer creation 0.53 s,
  level upload 0.52 s, scene escape 0.45 s; rough).
- Whether macOS creates the same resources in its first frame or earlier.
- The (e) residual and the 0.47 ms intercept of the regression; no job-level counterpart was found for it.

## 8. Phase 3: what I did not fix, and why

- No fix is implemented in this review. The three largest owners are each either already being worked or need
  work that does not fit one offline pass:
  - Compute code generation (C0, C4): fixable in our compiler, and the GPU line is doing it; a second
    implementation on the same passes would duplicate it.
  - R5 / R7: fixable in our layers (shader code and pass set-up), but the cause is not named yet; the next step is
    the offline comparison of 3.5 against the Metal oracle, then one transplant experiment.
  - Start stall: fixable in our layers (KMD pool, broker), but six pool variants were already measured and parked;
    a seventh without a new cause would break the anti-loop rule. The new fact here is only its current size.
- What changes for the plan: the order of work, not a patch. See the recommendations sent to the architect.

## 9. One candidate handed over (hypothesis, not implemented)

- Fact (source, gpu/sched-row a31c66ccc, `drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py`): C-ROW
  and its probe are selected only when `nir->info.stage == MESA_SHADER_COMPUTE` (two sites, lines 1375 and 1418).
  Vertex and fragment shaders never get the row-load order that returned 0.21-0.23 ms on compute.
- Fact: the capture corpus `EXP1969-no-wait/evidence/shader-capture` holds 10 vertex and 11 fragment shaders,
  including R5's fragment shaders 52669b33, bf31f405, 10f243e9 and R3's 5cf5ea58, R1's e17b536e, R7's 59351205.
- H: R5's shaders read per-instance rows from buffers in the interleaved address / load form, and C-ROW would
  return part of R5's +0.15 ms 3D excess.
- Why I did not build it: `tests/dxil_agx_cost_fixture.c` compiles only compute through the AGX backend (a graphics
  stage prints NIR counts only), so the row-gap count of a render shader cannot be tested offline today. A change
  without a RED / GREEN test does not go to hardware.
- Smallest falsifier, in order: (1) extend the fixture to run the AGX backend on the captured s0 / s4 shaders and
  count row gaps in the six pipelines above; zero gaps kills H with no hardware. (2) If gaps exist: stage selector
  for C-ROW (default compute only, byte-identical), one boot, arms off / on, read jobsplit3
  `render_span_ms_per_frame` (off-arm spread in EXP3085: 0.02 ms); KEEP at a gain of at least 0.05 ms with no
  render group worse.

### 9.1 Honest size of that hypothesis (2026-12-04, from the tables of 3.2 and the Apple capture)

- Render excess +0.59 ms = pre-3D phase of R5 (0.19) and R7 (0.18) + R5 3D (at most 0.15) + R3 (0.10) + R1 (0.01);
  R7's 3D is not slower than Apple's whole encoder (0.30 vs 0.33).
- The pre-3D phase is not shader time C-ROW could return. In Apple's capture the R5 and R7 encoders start before
  the preceding compute ends (encoder 16: raw 3.96 ms, own 2.51 ms, so it starts 1.45 ms early; encoder 20: raw
  1.11, own 0.39, 0.72 ms early) (M). Apple runs their vertex / tiling phase beside the compute; ours runs after
  it. What our 0.18-0.19 ms is made of (tiling work, or the wait for the 3D start after the compute's
  completion) is NOT established; the line's waiver test for R7 (EXP2294-2297) was neutral, which argues for the
  wait rather than the tiling work (H).
- So C-ROW on graphics stages can reach at most R5 3D + R3 = 0.25 ms, and only the row-load share of it. A return
  near the 0.05 ms KEEP line is the realistic expectation. The fixture count is still the cheap falsifier.
- The larger render item is the 0.37 ms pre-3D phase; it needs its own discriminator (firmware stamps of TA end
  and 3D start for R5 and R7 against the compute end), which existing `measure-gpu-stages` rows may already hold.

## 10. Start stall: second pass (architect's Task B, text only, 2026-12-04)

### 10.1 The score does integrate the stall (M)

- The score is the number of frames in the 167.1 s window: the last frame index of each times file equals the
  printed score (`gm3086f1-times.txt` last index 8907, "Score: 8907"; `gm3086f2` 8904 / 8904; macOS F1 10117 /
  10117). Frames 2 and 3 carry benchmark-clock stamps inside that window (frame 1 at 9.988 s, frame 3 ends 13.709 s
  in f1), so the stall costs frames one for one. 3.49 s x 53.3 fps = about 185 points.

### 10.2 The stall did not grow with C-ROW (M, frames 2 + 3 of the times files)

| Run | Package | Frame 2 | Frame 3 | Sum |
|---|---|---|---|---|
| EXP3042 f1 | 30.0.3022.0 | 3.262 | 0.839 | 4.10 s |
| EXP3042 f2 | 30.0.3022.0 | 3.052 | 0.799 | 3.85 s |
| EXP3065 f1 | 30.0.3022.0 | 2.722 | 0.918 | 3.64 s |
| EXP3086 f1 | 30.0.3040.0 | 2.897 | 0.824 | 3.72 s |
| EXP3086 f2 | 30.0.3040.0 | 2.783 | 0.837 | 3.62 s |

C-ROW's extra launch compile (+1.5-2.0 s summed over worker threads) is not in the scored frames.

### 10.3 The four candidate causes, checked against sources

| Candidate | Verdict | Proof |
|---|---|---|
| Per-page GPU mapping calls with a flush per page | REAL, small: the bind part, 1.1 ms per MiB = 18 us per 16 KiB page, 0.69 s of the scored stall | Plan row B1 (one broker call per 16 KiB leaf; batched form half built). State file 2026-11-11: bind does not fall with fewer physical runs |
| Stage-2 faults in m1n1 on first touch | NOT SUPPORTED | `m1n1_windows/src/hv.c` hv_init: HCR has VM, IMO, FMO, TWI, TSC, TEA, AMO, TID3 only; no TLB, cache-op or DC ZVA trap. Whether guest RAM is mapped up front in stage 2 I did not read (hv_pt code); the line's kernel reading found the cost inside Windows, per chunk |
| Our own zeroing on top of Windows' | REAL, small | State file 2026-11-10: zeroing about 0.2 ms per MiB against 2.7 ms per MiB allocation |
| MDL probe-and-lock per chunk | NOT THE PATH | The pool uses MmAllocatePagesForMdlEx with required contiguous 64 KiB chunks, not probe-and-lock |

- Owner already established by the line with primary sources (kernel listing 2026-11-10, pool probe EXP2333):
  when no free 2 MiB page is left, a slab is 32 separate contiguous searches in Windows, 4.5-7.5 ms per 2 MiB.
  Each launch gets about 750 fast slabs (1.5 GiB); everything after that, including the scored frames, is chunked.
- What the parked variants changed, so none is repeated: cached instead of write-combined pages (not the cost,
  a1/b = 1.00); reuse of the previous pages (no effect); deferred backing (262 MiB never referenced, under the
  550 MiB line); allocate-ahead and prefill (stall the paging worker on the shared queue); 256 KiB rung (13.25 ms
  per slab at launch scale, rejected EXP2336); prefer-contiguous without require (no usable granule).
- One new idea tested on existing numbers and killed: a larger spare-slab limit (SpareLimit 64) could only help if
  the pool returned slabs to Windows and took them again inside one launch. It does not: 1463 new slabs per
  launch against a peak of 1547 held (state file 2026-11-11), so there is no churn to save (I).

### 10.4 Verdict for the stall

- No new cause. The allocation part (1.63 s of the scored 4.2 s, about 85 points) is the Windows contiguous search
  for 16 KiB-aligned runs once the free 2 MiB pages are used up. It is a property of the 16 KiB GPU page on a
  4 KiB guest and has no cheap lever left.
- The single largest part with a known design is the bind part: B1 batched mapping. If it removes 80 % of the
  0.69 s: about 0.55 s = about 30 points (I). Small; worth doing as load time for every application, not as a
  score item.
- macOS's 0.234 s frame: not established. Hypothesis: the same resources are created there on demand-zero memory
  with 16 KiB native pages, so no contiguity search and no per-leaf broker call exist.
- I therefore withdraw rank 4 of section 5 as a score lever: about 185 points are lost there, about 30 are
  reachable by a known design.

### 10.5 Two windows side by side

- My window is benchmark seconds 14-84. The agx_gm_perf window is anchor + 10 s for 60 s, and the anchor is the
  present after the stall (3.3 s after the benchmark start in p1), i.e. benchmark seconds 13.3-73.3. The two
  overlap on 59 of 60 seconds. A same-package table for both windows needs one reader run in the next gap
  (`gap_groups.py ... 13.3 73.3`); not done yet.
- The line's +1.43 came from EXP2974 (package 2975 = 2883 + receipts, traced arm at 20.08 ms per frame) against
  the same Apple capture. So the difference between +1.43 and +0.82 is mostly package and trace state, not window.
- Done 2026-12-04 12:36Z (package 30.0.3040.0, EXP3086 p1 / p2, same reader, measured):

  | window (benchmark s) | ours ms | Apple ms | gap | compute | render | other |
  |---|---|---|---|---|---|---|
  | 14-84, p1 | 18.089 | 16.592 | +1.497 | +0.819 | +0.593 | +0.085 |
  | 14-84, p2 | 18.085 | 16.592 | +1.493 | +0.823 | +0.586 | +0.083 |
  | 13.3-73.3, p1 | 17.699 | 16.214 | +1.485 | +0.804 | +0.607 | +0.074 |
  | 13.3-73.3, p2 | 17.698 | 16.214 | +1.484 | +0.809 | +0.605 | +0.070 |

  Per group in 13.3-73.3 (p1): C0 +0.319, C2 +0.171, C4 +0.245, C6 +0.069, R1 +0.011, R3 +0.112, R5 +0.338,
  R7 +0.146. The window does not change the budget: every group moves by at most 0.012 ms.

## 11. The pre-3D phase of R5 and R7, and the overlap lever (2026-12-04, second gap)

### 11.1 What the phase is (measured, EXP3086 p1, 14-84 s, 3853 frames)

- KMD view (previous job's completion seen -> mapped TA end): R1 1.360, R3 1.075, R5 0.183, R7 0.180 ms. The rest of
  each render span is its 3D time (R1 0.743, R3 0.959, R5 1.613, R7 0.295); nothing is left over.
- Firmware view (previous compute's end stamp -> this render's TA end stamp, same timebase, single-frame presents,
  n 2815): R5 median 0.219 (p10 0.212, p90 0.261), R7 median 0.312. A compute job's start after the previous
  render's end takes 0.037-0.047 ms in the same view. So of R5's phase about 0.04 ms is the start latency and about
  0.18 ms is the TA stage itself; R7 the same order.
- The renders are in the KMD long before: R5 is submitted about 2.1 ms before C4 completes, R7 about 0.77 ms before
  C6 completes. The phase is therefore not CPU or submission time: it is TA work that waits for the compute to end.
- Not established: how the 0.18 ms splits into the TA queue wake-up and vertex/tiling work. The render rows of
  measure-gpu-stages carry no fresh TA start stamp (words 0 and 2 repeat stale values); one receipt would settle it.

### 11.2 What Apple does (measured from the same split capture, 4219 frames)

- Encoder 16 (R5) starts 0.008 ms BEFORE compute 15 (C4) starts, in 100 % of frames, and ends 1.40 ms after C4 ends.
  Encoder 20 (R7) starts with compute 18 (C6) in 99 % of frames and ends 0.39 ms after C6's end.
- Encoders 10 (R1) and 14 (R3) never start early: 0.036 / 0.033 ms after the previous compute's end, 0 % early.
- The capture splits every encoder into its own command buffer (mtlsplit.m), so this is not an effect of one command
  buffer per frame: Apple's driver starts an independent render beside the preceding compute and holds a dependent one.

### 11.3 The lever already exists in the GPU line: it is OV5 (I add no new design)

- `render_job_window.h` TaIndependent / Wom1Ov5TaWaiver: a render whose vertex work the UMD proves independent of the
  preceding compute is kicked with no TA wait on the compute stamp; its 3D waits on that stamp. Built, on hardware.
- R7: eligible; stable; A/B/B/A EXP2294-2297 gave +0.02 % / -0.28 %: KEEP-OFF (GPU_CURRENT_STATE 2026-11-09).
- R5: refused. First by the prelude rule and a vertex-buffer range conflict (OV6b), then in EXP2974 by reason 13
  (PF1 fold); the line bounded the lever at 0.22 ms and did not run OV6D (GPU_CURRENT_STATE 2026-11-26).
- My numbers agree with that bound and make it smaller: at most 0.18 - 0.04 = 0.14 ms for R5 and the same for R7
  (0.28 ms if both fired in every frame, about 1.5 %); R7's half is already measured as zero.
- So the overlap is not a better lever than C-ROW on graphics stages; both are small. What it would take for R5 is
  known and belongs to the GPU line: an R5 admission that survives the PF1 fold (reason 13). No request from me.
- See section 12 for the C-ROW side: rejected for R5 / R7.
- One thing I cannot explain and do not pursue (anti-loop): Apple overlaps R5 in every frame, our UMD finds a
  vertex-stage conflict for the same pass. Either GravityMark's Metal path binds different buffers, or our range
  verdict is coarser than Metal's hazard tracking. The line's OV6b receipt is the instrument for that.

## 12. C-ROW on graphics stages: REJECTED for R5 / R7 (2026-12-04, offline, no hardware)

- Method: branch `claude/gpu-gap-crow-graphics` from a31c66ccc; a 22-line stage selector in
  `native-asahi-latency-schedule.py` (`agx_win32_sched_row_stage`: compute as promoted, fragment / vertex only with
  APPLE_AGX_SCHED_ROW_GFX=1); the existing fixture path `--fs-backend --soft-fault-loads --print-selected` on the 11
  captured fragment shaders (EXP1969 capture), row gaps counted by `tests/test_sched_row.py row_gaps`.
  Stand-in shape, not the production shape. Vertex shaders: the fixture has no vertex backend path; not compiled.
- Result per pass (instructions / long-latency loads / row gaps off -> on):
  - R5: 52669b33 22 / 0 / 0 -> 0; bf31f405 7 / 0 / 0 -> 0; 10f243e9 9 / 0 / 0 -> 0 (e22a5191 not in the capture).
  - R7: fa88b38b 13 / 0 / 0 -> 0; 59351205 10 / 0 / 0 -> 0 (42322fdf not in the capture).
  - R1: e17b536e 1 / 0 / 0 -> 0.
  - R3: 5cf5ea58 346 / 33 / 21 -> 1, kept by the keep rule (threads 1024, instructions and registers unchanged).
  - 71405b87 (10700 instructions, not a steady-frame pass): gaps 109, C-ROW compile not kept. 8b9d6946: the stand-in
    path aborts in NIR divergence analysis (fixture gap, not examined).
- With the selector unset every fragment binary equals the a31c66ccc one; the kill switch equals it too (11 of 11
  that compile). The 82 compute kernels were not re-run: the compute branch of the selector is the old expression.
- Verdict: R5's and R7's fragment shaders have no load at all, so the row pass has nothing to rewrite. By the rule
  fixed in advance the hypothesis is rejected for R5 / R7 and I stop: no BEFORE, the selector is not committed.
- What this says about R5: its 1.61 ms of 3D is not shader instruction time (7-22 instructions per pixel). The
  excess of +0.15 ms against Apple must sit in what the 3D stage does around the shader (coverage / overdraw,
  varyings, tile load and store); not examined.
- CORRECTION 2026-12-04 (same day, after reading GPU_CURRENT_STATE 2026-11-10 R8): the verdict above overreaches
  for R5. R5 has four draws and only three of their fragment shaders are in the capture; the fourth (tag e22a5191)
  was not compiled. The line's R8 note attributes R5's 3D excess to "the planet PS" being heavier in DXIL than in
  Metal. If e22a5191 is that shader, it may hold loads and row gaps. So: C-ROW is rejected for the three captured R5
  shaders and for R7's two; for R5's fourth shader it is NOT TESTED. A capture of e22a5191 is needed first.
- Left over: R3's shader does lose 20 of 21 gaps. R3's whole excess is 0.10 ms of a 0.96 ms 3D stage, so a
  realistic gain is below the 0.05 ms KEEP line. I do not request a run for it.

## 13. Task C: why our UMD refuses R5's TA overlap while Apple overlaps it (2026-12-04, text only, no shell)

Sources read: `drivers/apple-agx/d3d12/agx_d3d12_job_barriers.h` (lines 1-857: AgxD3d12JobRenderTaRefusal,
AgxD3d12JobFoldRefusal, the OV8 verdicts), `drivers/apple-agx/mesa/winsys/agx_win32_expand_ahead.h` (PF1),
`render_job_window.h` (TaIndependent), OV6 / OV6b / OV8 notes, GPU_CURRENT_STATE updates 2026-11-08 .. 11-10 and
11-26. Not read: the EXP2974 and EXP2294-2297 ledger entries themselves and any log (no shell); lines 858-1364 of
the barriers header; the fold's writer checks in the generated agx_batch.c.

### 13.1 Verdict: the refusal is real, but it is a dependency our own design creates, not one GravityMark states

- The refusal is reason 13 and it is checked first (`AgxD3d12JobRenderTaRefusal` returns
  AGX_D3D12_JOB_REFUSAL_FOLDED before any range is looked at). It is not a range verdict at all, so it is not a
  coarse-range artefact (whole heap, whole buffer, descriptor table).
- What reason 13 means (expand_ahead.h, PF1, default on since EXP2335): R5's draws are counted ExecuteIndirect. On
  AGX they need a compute kernel that expands the argument buffer into the vertex stream. PF1 puts that kernel into
  the open application compute batch, as its last dispatches. For R5 that batch is C4. R5's TA reads the stream
  that C4's tail writes, so R5's TA truly cannot start before C4 ends. The header says so: "No D3D12 range shows
  that dependency, so neither may lead or overlap the other".
- Before PF1 the same pass was refused with reason 9: the kernel was R5's own compute prelude, which queues behind
  C4 on the compute queue, and the TA waits for it. Same dependency, different place.
- So on our stack TA(R5) depends on C4 by construction. In D3D12 terms GravityMark orders only the 3D stage: the
  line's EXP2298/2299 receipts show the app's own UAV barrier between C4 and R5, and its R3 report says the Metal
  port has the same fragment-stage edges (the same ping-pong RGBA16F surfaces).

### 13.2 How Metal can start encoder 16 with compute 15

- Metal has no counted multi-draw. The Metal port issues plain indirect draws, which the hardware's vertex stream
  takes natively; no compute kernel stands between the arguments and the TA. So Apple's TA needs only the argument
  buffer, and Apple starts it with compute 15 in 100 % of frames: the arguments are therefore not written by
  compute 15 (INFERRED from the timing; Metal holds R1 and R3, which do depend on their compute).
- PF1 folds when the open compute batch "wrote the arguments/count, or writes the render target" of the draw. With
  the inference above, the condition that fires for R5 is most probably the render-target one: C4 writes the
  surface R5 then draws into. That is a 3D-stage edge. The fold turns it into a TA-stage edge. NOT VERIFIED: which
  of the two conditions fires for R5 needs the fold's writer check on a log (see 13.5).
- What the TA actually needs, then: the expanded vertex stream, i.e. the argument and count buffers as they are
  after the compute batch that wrote them, which is an earlier batch than C4.

### 13.3 Is there a small finer rule? No.

A finer verdict cannot help: the kernel sits in C4 and the firmware releases a waiting stage only on a whole job's
stamp. To let TA(R5) run beside C4 the expansion must be finished before C4 starts, or not exist. Three ways:

| way | what changes | cost | net |
|---|---|---|---|
| A. expansion as its own compute job E submitted before C4 (IE1a with a new order), R5 kicked with the OV5 contract (TA waits on E, 3D on C4) | UMD submit order, one new job per frame | one more job: start latency 0.04 + detect 0.05 ms measured per job | <= 0.14 - 0.09 = 0.05 ms |
| B. no kernel: a counted draw whose count is known issued as a native indirect draw | UMD draw path; needs MaxCommandCount and the count source of R5's signature | none per frame; returns the kernel time too | <= 0.14 + R5's kernel time (0.09 ms in the line's R8 split) |
| C. fold R5's kernel into the batch that wrote its arguments (an earlier batch) by looking ahead in the command list | UMD replay becomes two-pass | large design change | <= 0.14 ms |

- A is safe and small but nets about nothing. C is not small. B is the only one with a real return, and it is not
  provably safe from what I have read: it is legal only if the draw count is fixed when the draw is recorded
  (no count buffer, or MaxCommandCount = 1 with a count the driver can bound), and I have not seen R5's command
  signature. So I give no design text and no invariant: there is no rule I can call provably safe today.
- Invariant a test would pin if B is ever taken: "a render batch that holds no expansion kernel of its own and is
  linked to no folded compute batch carries prelude bits 0, and its TA verdict is then decided by ranges only".

### 13.4 A side result for the compute budget (INFERRED, not measured by me)

- The expansion kernels are work Apple does not have. The line measured them as three render preludes, 0.195 ms per
  frame (R1 0.063, R3 0.040, R5 0.092; R8 report 2026-11-10). Since PF1 they run at the tail of the preceding
  compute batch, so they are now inside our C0 / C2 / C4 exact times.
- If all three fold, about 0.2 ms of my compute excess of +0.82 ms is this kernel work, not slower kernels:
  C4 +0.25 would hold R5's 0.09, C0 +0.33 would hold R1's 0.06, C2 +0.17 would hold R3's 0.04.
- Check from an existing log: measure-d3d12-counted-fold (seals and folded kernels per present) on EXP3086 p1.

### 13.5 What one gap would settle (reads of existing logs, no run)

1. counted-fold rows of EXP3086 p1: kernels folded per frame and into which batch.
2. R5's ExecuteIndirect: MaxCommandCount, count buffer present or not, which batch last wrote the argument range.
3. EXP2974 ov2-refusal value 26 (the no-prelude verdict with sized vertex buffers): is the range verdict for R5
   0 or 10 once the fold is set aside.

Caveat on 13.2, RESOLVED by reading (2026-12-04, text only): the pinned Asahi source
(`.local/reference/mesa/src/gallium/drivers/asahi/agx_state.c`, agx_draw_vbo, the `if (indirect)` branch) encodes a
single indirect draw as `agx_grid_indirect(agx_indirect_buffer_ptr(...))` into `agx_vdm_draw`: the vertex stream
reads the argument buffer itself, no compute kernel. So a native path exists for ONE indirect draw.

### 13.6 Way B is much narrower than 13.3 says (read after the message to the architect)

- `agx_win32_indirect_stream_emit.h` (comment at agx_win32_stream_threads, RC67 / EXP1989): GravityMark's counted
  ExecuteIndirect has MaxCount 60000 and about 150 executed records per call, the count living in GPU memory.
- A native indirect draw covers one record. A call with a GPU-side count of about 150 out of 60000 cannot become
  native draws: the count is not known when the draw is recorded, and 60000 native draws per call is not an option.
- So way B as written ("no kernel") does not apply to such a call. Which of R1 / R3 / R5 use this signature is not
  read yet (item 13.5-2). Way B survives only for a pass whose signature has MaxCommandCount 1 and no count buffer.
- What Metal does instead for the same scene (indirect command buffers, instancing, or a per-record loop on the
  CPU) is NOT KNOWN to me; the Apple capture gives times only. Without that, "Apple has no expansion work" in 13.2
  and 13.4 is an inference from encoder 16 starting with compute 15, not a read fact.

## 14. NOT COVERED in this note (do not read any of these as checked)

- Vertex shaders of any pass: never compiled through the backend (no fixture path).
- R5's fourth fragment shader (e22a5191) and R7's 42322fdf: not in the capture, not compiled.
- Fragment shader 8b9d6946: the fixture aborts; not examined. Its pass is not identified.
- All fragment compiles are the stand-in shape, not the production shape; no guest receipt was compared.
- The 82 compute kernels were not re-run with the trial selector (it was not committed).
- The split of the 0.18 ms pre-3D phase into TA wake-up and vertex / tiling work: no TA start stamp.
- Which PF1 condition folds R5 (arguments / count, or render target): inferred, not read from a log.
- R5's command signature (MaxCommandCount, count buffer) and the writer of its argument buffer: not read.
- The EXP2974, EXP2294-2297 and EXP2298/2299 ledger entries and receipts: I used the GPU_CURRENT_STATE summaries.
- The 0.2 ms of expansion kernels inside C0 / C2 / C4 (13.4): the line's November numbers, not measured on 3040.
- Task D (R5 render pass configuration against Apple's encoder 16: attachments, load / store, samples, tile size,
  draws, partial renders, background / end-of-tile programs): not started; it needs the two captures and a shell.
- Apple side: one capture from 2026-11-05 (macOS, split mode). I never checked it against a second Apple run, and
  the split itself adds time to Apple's frame (the line's R8 note).
- Start stall (section 10): stage-2 page-table code not read; B1's 0.55 s is inferred.
- GPU clock: residency read for one run (f1) only.
- Sections 13-14 and the correction in section 12 are not committed yet (no git while the bench measures).

## 15. Gap after EXP3089 (2026-12-04, 14:47Z on): R5's writers, the placement option, option B, Task D

Labels: M = measured from a log or by running a tool this session, R = read in source, I = inferred.
Logs: EXP3086 p1 UMD log (package 3040), EXP2974 r6 traced UMD log, Apple split-hd capture.

### 15.1 Command signatures and counted draws (M)

- Two command signatures in the process: {1 argument, DISPATCH, stride 16} and {1 argument, DRAW_INDEXED, stride 20}
  (`measure-d3d12-command-signature`).
- Every counted draw of the run: indexed, MaxCommandCount 120000, count buffer PRESENT (32598 of 32598
  `measure-d3d12-execute-indirect` kind 2 rows; the other 344588 rows are DispatchIndirect, max 1, no count).
- Per frame, in record order: C0 = 128 dispatches + 46 indirect dispatches; R1 = 2 counted draws (e17b536e twice);
  C2 = 38 + 28; R3 = 1 counted draw (5cf5ea58); C4 = 1 dispatch (bdb1944a); R5 = 4 counted draws (52669b33,
  bf31f405, e22a5191, 10f243e9); C6 = 6 dispatches; R7 = 6 direct draws. Seven counted draws per frame.
- Pass shapes from the submit notes (M, 64 of 64 frames in each table): R1 4096x4096, clears depth, no load;
  R3 one draw, clears depth and four colour targets; R5 several draws, clears nothing, LOADS depth and colour 0;
  R7 several draws, clears depth, stencil and colour 0.

### 15.2 Folded kernels (M)

- `measure-d3d12-counted-fold`, 3346 present rows after present 800: 2815 rows are {3 seals, 7 kernels, 3 NOT_WRITER
  refusals, 0 other refusals}, the other 531 are exactly double (two frames per present). So every frame folds all
  seven expansion kernels: 2 into C0 (for R1), 1 into C2 (for R3), 4 into C4 (for R5). All 32598 counted-path rows
  report path 3 (GPU stream), fallback 0, fold outcome 1.
- Their GPU time is not stamped separately (they are dispatches inside the compute job). The line's 0.195 ms
  (R1 0.063, R3 0.040, R5 0.092) stays the only figure, from the prelude era. The "C4 exact vs counted-fold" check
  does not fall out of any reader: NOT DONE.

### 15.3 Who last writes R5's argument and count buffers: not C4 (M + R)

- bdb1944a, C4's only application dispatch, compiled in the fixture from its capture: its only store is one
  `bindless_image_store` to a 2D float image. It writes no buffer (M). So C4 cannot write an argument or count buffer.
- The fold admits a draw when the open compute batch wrote its arguments or count, or writes a target of the bound
  framebuffer (R, `agx_win32_fold_candidate`). R5's first draw is admitted with C4 open, so the clause that fires
  is the TARGET one: C4's image is R5's colour 0, which R5 loads (15.1). This confirms 13.2's inference.
- The three NOT_WRITER refusals per frame are R5's draws 2 to 4 (I, from the code: after draw 1 the recorded writer
  of the target is R5 itself, so the target clause no longer holds, and the argument/count clauses never held).
  They fold anyway through the sealed link (PF1c).
- No "Flush writer due to: Indirect stream arguments/count" note exists in the steady tables (M): at R5's draws no
  open batch is the writer of any argument or count buffer. Their last writer was submitted earlier: C0 or C2.
  Which of the two the log cannot say (no resource identity in these rows): NOT MEASURED, and not needed for a
  move to C2's tail.
- Same reading for R1 and R3: admitted with C0 / C2 open; by which clause is not visible.

### 15.4 Item 6(c): the EXP2974 range verdict for R5 is not what 13.5 hoped

- The traced log holds `measure-d3d12-r6-admission` buckets only. Position 2 (R5): admitted 3, reasons 9 / 10 / 11 /
  6 all 0, "other" 4664 of 4672; the no-prelude buckets are identical (M). R1 and R3 the same; R7 admitted 4664.
- CORRECTION to 12 and 13.1: "reason 13" was never read from a receipt. The real verdict's "other" is 13 by the code
  (the fold flag is checked first, and 15.2 shows the fold happens). I.
- The no-prelude verdict is computed without the fold flag (R, `AgxD3d12JobRenderTaRefusal(j, 0)`), so its "other"
  is not 13. Of the remaining codes 1 and 2 are excluded by R7 being admitted in the same executions, which leaves
  12: a global UAV barrier after the compute batch with UAVs on both sides (I, by elimination). This is the app's
  own barrier between C4 and R5 that the line found in EXP2298/2299.
- So with the kernel moved away, R5 is still refused, by reason 12; and the range verdict behind it (10 or 0 after
  OV6c) has never been observed, because 12 is tested before the ranges.

### 15.5 The placement option (fold R5's expansion into C2): legal, three gates deep, <= 0.14 ms

Design text.
- What moves: R5's four expansion kernels leave C4's tail and become the last dispatches of C2 (after C2's own
  kernel for R3). C4 then holds bdb1944a alone.
- Why it is legal: the kernels read only R5's argument and count buffers and the index buffer state; none is
  written by C4 (15.3). C4 does not read the stream.
- Invariant (deterministic, a unit test pins it): a stream expanded ahead is used by its draw only if no batch
  recorded a write to that draw's argument range, count range or index buffer between the expansion and the draw;
  otherwise the draw expands again exactly as today. The expansion is placed after the last writer's batch, never
  before.
- What it needs in the driver, all UMD:
  1. Lookahead in the replay. C2 is flushed when C4's dispatch is replayed, before R5's draws are seen. The owner
     replays a recorded list, so it can scan ahead from a Dispatch to the next pass's counted draws and issue
     their expansion first; it needs R5's index-buffer and signature state before R5's commands are replayed.
     This is the large part. Its CPU cost per frame is NOT SIZED.
  2. The fold mark must name the pair. Today both batches of a fold carry a mark and refuse OV5 against any
     neighbour. R5 would be marked with C2, and must stay refusable against C2 only. Expected receipt change:
     R5's real verdict leaves 13.
  3. Reason 12 must become a range test. A global UAV barrier orders UAV accesses; if R5's vertex-stage ranges and
     C4's write ranges are exact and disjoint, the TA cannot see C4's writes. C4's writes are one image (15.3).
     Expected: 12 -> 0 or 10.
  4. If 10 appears, it is OV6b's question again (a vertex-stage root UAV binding against a whole resource).
  5. Then OV5 itself: the KMD waiver is off (KEEP-OFF after EXP2294-2297) and carries the EXP2214 reset history.
- Prediction: R5's pre-3D phase 0.18 (KMD view) to 0.22 ms (firmware view) minus 0.04 ms start latency = at most
  0.14 ms per frame (M bound, 0.8 % of the frame), minus the replay cost of step 1. No kernel time is removed; it
  moves from C4 to C2. R1 and R3 are not helped: Apple does not overlap them either (0 % early starts, 11).
- Offline proof it needs: (a) unit test of the invariant on a synthetic list C(writes args) R C(writes target) R,
  RED = kernel in the second compute batch, GREEN = in the first; (b) the job-barrier tests for steps 2 and 3;
  (c) one receipt-only traced run showing R5's verdict 0 before any waiver run.
- My recommendation: do not start it now. Five steps for at most 0.14 ms, behind a lever (OV5) whose only measured
  A/B was neutral. It ranks below C4 and C0 codegen.

### 15.6 Option B (native indirect draw, no kernel): not available in GravityMark

- All seven counted draws carry a count buffer and MaxCommandCount 120000 (15.1, M). A native indirect draw can
  replace only a draw whose record count the driver knows when it records the draw. None qualifies.
- So the kernels' time (0.195 ms, the line's old figure) cannot be removed this way. What remains open is whether
  the kernels themselves can be cheaper; I have not read their cost model.
- How the Metal port draws the same asteroids without a counted multi-draw is still unknown: needs the Metal call
  trace (pending instrument).

### 15.7 Task D: R5's pass configuration against Apple's encoder 16

- The comparison cannot be made from the two captures. The Apple capture (mtlsplit) records kind, command buffer,
  encoder index and GPU start / end only: no attachments, formats, load / store actions, draws or tile data.
- Our side (M): 1280x720, 1 sample, 8 bytes per sample, 32x32 tiles; four counted indexed draws; clears nothing;
  loads depth and colour 0; depth bound; TVB overflow count 0 in all 18883 rows (no partial render).
- Apple side, the one structural fact the capture gives (M, 10042 frames): the R5 work is TWO encoders. Encoder 16
  spans 3.93 ms (median, including its overlap with compute 15); encoder 17 is a separate pass of 0.071 ms that
  starts 0.037 ms after 16 ends. On our side the same slot is one batch.
- Largest candidate difference I can name, NOT PROVEN: our R5 starts its 3D stage by loading two full attachments
  (depth and RGBA16F colour) per tile. Whether Apple's encoder 16 loads the same two is unknown.
- How to test it: our side with one receipt, by emitting the existing render trace row (ZLS control, background
  and end-of-tile programs; today only for multisampled passes) for R5 in a diagnostic run. Apple's side needs the
  Metal call trace or a GPU frame capture: load / store actions and attachments of encoders 16 and 17.

### 15.8 Additions to the NOT COVERED list (14)

- GPU time of the seven folded kernels on 3040, per batch.
- Which of C0 / C2 last writes each counted draw's argument and count buffers.
- R5's range verdict (10 or 0) once reason 12 is set aside.
- CPU cost of a replay lookahead.
- Apple's pass configuration for encoders 16 and 17, and what encoder 17 is.
- Fragment shaders e22a5191 (R5) and 42322fdf (R7): still not captured.

## 16. Expansion-kernel cost model (Task B) and C0 per-kernel attribution (Task A), 2026-12-04, between 14:54:43Z and 15:01:41Z (date -u)

### 16.1 Expansion kernel: model and the prediction registered before KIT-STHR

- Source (R): one CDM launch per counted draw, 32 threads per group, grid = threads ? threads : capacity + 1,
  capacity = min(MaxCount, power of two >= 16384 and >= 4 x largest reported count). The policy (rc89) dates from
  2026-10-28, before the line's prelude figures of 2026-11-10. An idle work-item runs about 12 instructions and no
  store; a record work-item copies the USC template byte by byte and writes the VDM words; every launch ends with
  the full CDM barrier.
- Model (I): time per call = L + groups x g + records x r.
- Calibration: the line's three prelude figures fit a + n x b with b = 0.017..0.023 ms per call and
  a = 0.017..0.025 ms per prelude batch (I). The seven folded kernels then cost 0.12..0.16 ms per frame: the
  ceiling of any saving. Whole-GPU throughput from C4 is about 1.5e6 thread-instructions per microsecond (M,
  3180e6 static thread-instructions in 2.105 ms), so neither the 16235 idle items nor ~150 records explain 20
  microseconds per call. L or g carries it; the source cannot say which.
- Prediction sent to the architect inside that window, before the kit ran: saving central 0.02 ms per frame, range 0.005..0.06, hard bound 0.16;
  t256 = t1024 within noise; split C4 4/7, C0 2/7, C2 1/7; C6 and renders unchanged. The line's range is
  0.02..0.12. If the saving is below 0.02 the cost is the launch, and the lever is fewer launches (seven -> three).
- NOT VERIFIED: records per call and the capacity in use (no receipt carries the feedback words).

### 16.2 C0 is a chain of launches, not a throughput load (M)

- Per frame C0 = 128 launches (46 of them indirect), 48 distinct kernels; C2 = 38 launches (28 indirect), 27 kernels;
  C4 = 1; C6 = 6. CORRECTION to 15.1: "128 dispatches + 46 indirect" double-counted; the 128 include the 46.
- Static direct work (groups x block x instructions): C0 250e6, C2 0.3e6, C4 3180e6, C6 283e6 thread-instructions,
  against exact times 5.935 / 2.507 / 2.105 / 0.703 ms. C0 does a twelfth of C4's work in almost three times the
  time; C2 does next to nothing in 2.5 ms. Neither is bound by instruction throughput.
- Split-replay arm EXP3085 auto1 (same compile as 3040; C0 cut before each of 8 tracked launches; job exact, n 2929):
  first 89 launches 2.769 ms (31 microseconds each); 7aa43c6c launches 1-4: 0.026 / 0.093 / 1.371 / 0.385;
  its 5th launch plus 21 more 0.393; 97efffb3 alone 0.808; b1db88bf alone 0.254; 520e6881 plus 10 more 0.430.
  The nine jobs sum to 6.53 ms, 0.47 above the line's merged C0 figure for this arm (6.056): the split adds a
  per-job cost, so these are shares, not absolute times.
- So about 2.8 ms of C0 sits in four launches (two of 7aa43c6c, 97efffb3, b1db88bf) and about 2.8 ms in 89 small ones.
- Apple's C0 by encoder (M, own time): 0.518 / 0.848 / 0.000 / 1.322 / 2.761 / 0.146 ms, blits ~0. Which of our
  launches belong to which encoder is not known (needs the Metal call trace).

### 16.3 The heavy kernels against Apple's code (M for the counts, I for the pairing)

Ours compiled in production shape from the EXP1969 captures (828 / 827 / 1413 instructions against 801 / 804 / 1118
on the 3040 receipts: the captures are of an older run configuration, close but not identical).

97efffb3 and b1db88bf pair with an Apple family of eight variants (m196, m201-m204, m206-m208): one loop, three
atomics and ten stores in the loop on both sides. Loop body:

| | instrs | ALU | device loads | stores | waits | if | pop | mov | select |
|---|---|---|---|---|---|---|---|---|---|
| ours 97efffb3 | 186 | 48 | 9 | 10 | 15 | 14 | 15 | 50 | 12 |
| ours b1db88bf | 191 | 50 | 11 | 10 | 17 | 15 | 16 | 46 | 11 |
| Apple (8 variants) | 140-142 | 51-53 | 8 | 9-10 | 11-12 | 10 | 10 | 15 | 10 |

- Whole shader: ours 828 instructions, 70 loads, 71 waits; Apple 773-904, 50-77 loads, 34-48 waits. Registers: ours
  111-127 half-registers, Apple r59-r67: the same pressure.
- What remains in these two after C-ROW is therefore NOT arithmetic, NOT register pressure and only slightly memory
  (+1..3 loads, +3..5 waits per iteration). It is register moves (+31..35 per iteration, three times Apple's) and
  control flow (+4..5 if, +5..6 pop). The moves come in runs of consecutive register-to-register copies, the shape
  of parallel copies at a merge or loop back-edge (I, from the listing; not traced to the pass that emits them).
- Bound (I): if loop time followed instruction count, removing the whole excess would return at most
  0.808 x (1 - 142/186) + 0.254 x (1 - 141/191) = 0.19 + 0.07 = 0.26 ms; the moves alone at most 0.18 ms.

7aa43c6c: no confident pairing. The nearest Apple functions by signature (m211, m205) have a main loop of
800-890 instructions with 480-560 ALU, 14 threadgroup loads, 19-34 waits, 37-41 if; ours has one loop of 706
instructions with 239 ALU, 45 threadgroup loads, 53 waits, 65 if, 25 else. If these are the counterpart, ours does
less arithmetic and far more shared-memory round trips and branches: memory pattern plus control flow. I.

### 16.4 Comparison with the GPU line's C0 figures (read only after 16.2-16.3 were done)

- Agreement: the same kernels carry C0 (traversal 7aa43c6c, k48 = 97efffb3, k49 = b1db88bf). The line measured
  them by transplanting Apple's code: k48 0.189, traversal 0.3185, k49 0.0858 = 0.593 ms before C-ROW; C-ROW
  returned 0.107 on k48 and about 0.02 on the others. Left: k48 ~0.08, k49 ~0.08, traversal ~0.30.
- My bound for k48 + k49 (0.26) is above their measured remainder (~0.16): consistent, and it says loop time does
  not follow instruction count one to one.
- Disagreement 1: the line's open levers on these kernels are load order, CSE and overwrite distance (ORDER, L1,
  WAR). The loop bodies say the remaining difference in k48 / k49 is copies and branches. No note of the line that
  I searched (BUDGET-CORRECTION, CORDER-GAP, BEFORE-CWAR) names moves or copy coalescing.
- Disagreement 2: traversal is their largest remainder (~0.30) and the one kernel where I could not pair Apple's
  code; they could (the transplant ran). Its difference looks like shared-memory traffic, not ordering.
- Disagreement 3: half of C0 (89 small launches, 31 microseconds each, 2.8 ms) is in nobody's table. Apple's
  per-launch cost for the same part is unknown.

### 16.5 Candidate lever and its proof (design text, not implemented)

- Lever: fewer register copies in loop bodies: coalesce loop-carried values at the back-edge and merge points in
  the backend's out-of-SSA / register allocation, for compute kernels.
- Offline proof: fixture count of `mov` inside the loop body of 97efffb3 and b1db88bf, RED = 50 / 46, GREEN target
  <= 20, with the instruction count of the body falling by the same amount and no new spill; binary identical for
  kernels without loops.
- Prediction: 0.03..0.18 ms per frame on C0 (k48 + k49 only), the low end if the loop is bound by its loads.
  The split arm reads it directly (97efffb3 and b1db88bf are already tracked tags).
- Not known: which pass emits the copies; whether the allocator can coalesce them without raising pressure above
  the occupancy steps (k48 is at 832 threads, below 1024).

## 17. The copy runs traced and a default-off fix (assignment 1), the small launches (assignment 2), 2026-12-04

### 17.1 CORRECTIONS to section 16

- 16.3 / 16.5 said the extra moves look like parallel copies at a merge or back-edge. WRONG. They are vector
  assembly for stores (17.2). Not out-of-SSA copies, not live-range splits, not the RC122 pack.
- 16.3's loop-body table used the EXP1969 captures with swapped root-view masks (828 / 827 instructions). With the
  masks of the 3040 receipts (uav 1f, cbv 3) the fixture reproduces 3040 exactly: 801 / 804 / 1118 instructions,
  code 5400 / 5398 / 8026. Loop bodies of the 3040 compile: 97efffb3 172 instructions, b1db88bf 177 (Apple 140-142).
- 16.4 "Disagreement 3: the 89 small launches are in nobody's table" is WRONG: see 17.5.

### 17.2 Origin table (M: static classification of the 3040 compile's loop bodies)

| loop body | mov total | assembling a stored vec4 from loop-invariant scalars | from loop-variant scalars | uniform / immediate | other (wave sysvals etc.) |
|---|---|---|---|---|---|
| 97efffb3 (172 instrs, 10 stores) | 45 | 30 | 4 | 2 | 9 |
| b1db88bf (177 instrs, 10 stores) | 41 | 27 | 3 | 2 | 9 |
| 7aa43c6c (560 instrs, 6 stores) | 30 | 0 | 7 | 1 | 22 |

- Mechanism (R, pinned Asahi `agx_compile.c`): `agx_emit_store` calls `agx_recollect_vector`: the stored value is
  rebuilt from its scalar channels by a collect AT THE STORE. `agx_register_allocate.c` lowers a collect to parallel
  copies unless the destination can take the sources' registers. Here the channels are defined before the loop and
  are stored again every iteration, so they stay live and the collect must copy: four moves per store per iteration.
  The allocator's collect affinity did its part (the channels already sit in contiguous aligned registers).
- NIR (M): each iteration builds seven `vec4` of values defined before the loop (one is a transposed 3x4 matrix) and
  two of loop-variant values.
- Upstream Asahi at the same point (R): the same code, no loop-invariant hoisting in its pipeline (`nir_opt_licm`
  exists in the pinned NIR and is not called by the Asahi compiler or driver). Upstream would emit the same moves.

### 17.3 The smallest change, written and measured (default off)

Patch against a31c66ccc: `investigation/analysis/patches/VECLICM-a31c66ccc.patch` (one file,
`drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py`), test
`investigation/analysis/patches/VECLICM-test_vec_licm.py` (goes to `tests/test_vec_licm.py`). Switch
`APPLE_AGX_VEC_LICM=1`, compute only, anything else = off.
- NIR half: stock `nir_opt_licm` with a filter, after the last sink / move: hoist a vecN only if every use is the
  value of a `store_agx` and no channel is read by itself inside the loop.
- Backend half: a store inside a loop whose value is a vecN defined outside that loop uses that vecN's own vector
  instead of the recollect. (The NIR half alone changes nothing: verified, the moves stay.)
- Safety: a vecN is pure, so hoisting cannot fault or change a result; the store reads the same four values.

RED / GREEN on the fixture (M, 3040 compile):

| kernel | instrs off -> on | loop body | loop mov | GPRs | threads | spills |
|---|---|---|---|---|---|---|
| 97efffb3 | 801 -> 777 | 172 -> 143 | 45 -> 17 | 127 = | 832 = | 0 = |
| b1db88bf | 804 -> 780 | 177 -> 148 | 41 -> 13 | 111 = | 896 = | 0 = |

- The loop bodies land on Apple's size (140-142). Risk to k48's 832-thread step: none on the fixture, GPRs unchanged.
- Test: without the patch 3 failures (35 / 31 register moves in the loop against the limit 20), with it 4 of 4 pass.
- Sweep of all 82 captured compute kernels (M): switch off is byte-identical to a31c66ccc for 82 of 82; the offline
  compile equals the 3040 receipt for 79 of 82. Switch on changes 17: 12 better (ten record-writing kernels at -24
  or -28 instructions, among them 65b3a258, 369f607b, 9f0d0b9d, 1f20788f; sum over all 17: -266), 4 WORSE:
  bdb1944a (5 fewer instructions but GPRs 207 -> 223 and threads 512 -> 448), 520e6881 +10, 7aa43c6c +5,
  fc968f7a +2.
- So the switch must NOT become a plain default. Integration needs the per-function keep rule the tree already has
  for RC122 packing and C-ROW (keep the candidate only with fewer instructions at no occupancy, spill or scratch
  cost). The test pins this (bdb1944a loses an occupancy step, traversal gains instructions).
- Prediction for hardware (I): k48 0.808 ms and k49 0.254 ms run a body 17 % shorter; 0.03..0.18 ms per frame on C0
  (unchanged from 16.5; the low end if the loop is bound by its loads), plus whatever the ten other kernels return.
  Readable directly on the split arm (97efffb3 and b1db88bf are tracked tags).
- NOT DONE: no hardware run; the keep rule is not written; why traversal and 520e6881 grow is not traced; the patch
  lives as a file here because this session may not write into the a31c66ccc worktree.

### 17.4 The small launches: what the per-launch time is (M where marked)

- The first 89 launches of C0 are not small: they include one 1563-group kernel and three kernels launched 9-10
  times at 784-1568 groups of 256 threads (radix-sort passes). 31 microseconds is their mean, not a floor.
- Our floor (M, EXP3085 auto1): a job holding one direct 16-group launch takes 26 microseconds in all; a job of 22
  launches (one traversal launch and 21 small indirect ones) takes 393, so a small launch costs at most about 17
  microseconds inside a job. The expansion kernels gave 17-23 microseconds per call (16.1, prelude era).
- Apple (M by the GPU line's stored analysis of its per-dispatch capture, `.local/night-20261110/r8-work-deficit/
  out-splitd-e7.txt`; the raw capture is no longer on disk): encoder 7 holds 57 dispatches, 39 of them below 20
  microseconds at 11.7 microseconds each; encoder 11 holds 34, 23 of them small at 13.0 each. Those times are
  with every dispatch in its own command buffer.
- So a floor of the same order exists on BOTH sides: about 12-13 microseconds on Apple, at most about 17 on ours.
  A difference of up to 4-5 microseconds per small launch times ~130 small launches would be 0.5 ms; that cannot
  all be real, because the heavy kernels' measured deficits already cover C0's gap. The two budgets over-cover
  each other and I cannot split them from existing data.
- Where the floor sits on our side (R): `agx_launch_internal` writes `agx_cdm_barrier` after every launch; on G13G
  the full word with every unknown bit set.

### 17.5 This ground is already covered by the GPU line (found while reading for 17.4)

- EXP2036 (2026-10-28): a lean barrier (only the batch-start bits) between application dispatches: neutral, images
  correct.
- GPU-COLD-3 / EXP2862 BEFORE: a per-dispatch constant of about 4 microseconds fitted on C2 (+0.18 ms over 44
  dispatches); Apple gains 0.46 / 0.43 / 0.09 ms on C0 / C2 / C6 when consecutive dispatches share an encoder.
- EXP2862 (2026-11-21, BAR1): omitting the barrier between application dispatches hung the GPU in the first frames
  (ordering between dependent dispatches is what the barrier provides); the mode was removed.
- So the per-launch floor is known, located and has two hardware verdicts. I have no new lever here: a barrier
  that orders without draining would need the meaning of the unknown barrier bits, which only a macOS control
  stream trace could give. It does not outrank the copies.

## 18. Answers to the architect's two follow-ups (2026-12-04, shell closed from 15:27:00Z for EXP3090)

### 18.1 Did my move counts include the xor swaps? No, and they are a different site (M)

- 3040 compile of 97efffb3: 24 xor (eight three-xor swaps), all between code offsets 0x318 and 0x3a2. The loop is
  0x1020-0x1450. So the swaps run once per thread, before the loop; none is inside it. b1db88bf: 9 xor at
  0x35a-0x38a, loop 0xff4-0x1442, none inside. 7aa43c6c: no xor at all.
- Apple's m196 and m208: 0 xor.
- My loop counts are plain `mov` only: 45 / 41 per iteration, 79 / 74 in the whole shader. The VECLICM patch leaves
  the 24 / 9 xor untouched (whole-shader mov 79 -> 55 in 97efffb3).
- So there are two separate defects in k48: the line's join-phi swaps (once per thread, K48-REGION3) and the store
  vector assembly (every loop iteration, 17.2). They do not overlap. Which is worth more depends on the loop's trip
  count, which no receipt gives.
- Not verified by me: the line's origin for the swaps (parallel-copy lowering after RA) and its nir_opt_loop note.

### 18.2 Is the full barrier between application dispatches required by the encoding or by dependency?

Source (R):
- `agx_launch_internal` (pinned Asahi `agx_state.c`) writes `agx_cdm_launch` then `agx_cdm_barrier` for every
  launch, unconditionally. Asahi does exactly the same between dispatches of one batch: no dependency analysis.
- The reason given in `libagx_dgc.h` is cache coherency, not ordering and not encoding: blits need the PBE cache
  flushed and the texture cache invalidated between dispatches, the meaning of the bits is unknown, so all are set
  "to be safe".
- Nothing in the stream format ties a barrier to a launch: it is a word of its own. Two hardware facts agree: a
  different barrier word decodes and renders correctly (EXP2036 lean bits), and a stream without barriers between
  dispatches was accepted and ran before it hung (EXP2862).

What the hardware verdicts do and do not show:
- EXP2862 removed the barrier between DEPENDENT dispatches (GravityMark records an application UAV barrier after 172
  of 174 dispatches). Its hang therefore does not separate "the firmware needs a barrier" from "dependent kernels
  ran out of order and addressed garbage". Not discriminated.
- EXP2036 shows the lean bits still cost the same: whatever drains is in the bits both words share, or in any
  barrier word at all.

So the honest answer: by source the barrier is a coherency precaution; whether ordering needs it is what no
experiment has isolated.

Design text: dependency-aware barrier (not implemented)
- Rule: the barrier after application launch N may be left out only if launch N+1 has a direct grid, neither is a
  driver launch, and the exact byte ranges N writes are disjoint from everything N+1 reads or writes (the job-range
  tracker's notion, applied per dispatch). Every other barrier stays full, as does the last one of the stream.
- Invariant a test pins: "a barrier is omitted only between two launches whose recorded access sets are disjoint;
  an unplaceable access on either side keeps it".
- Offline step that must come first: count, per frame, the consecutive application-dispatch pairs that are
  disjoint by exact ranges. The 3040 receipts cannot give it (dispatch rows carry no resource identity); it needs
  the range tracker extended to per-dispatch sets as a receipt, or the ACCESS-set data if it kept ranges.
- Expected size (I): GravityMark's compute is chains (a 12-pass radix sort, indirect chains) and the app itself
  marks 172 of 174 dispatches as ordered. If one pair in five to ten is truly independent, the rule returns
  17-35 pairs x 3.4-5 microseconds = 0.06..0.17 ms per frame over all compute jobs. It cannot reach 0.3-0.45 ms:
  that figure needs every dispatch undrained.
- One hardware checkpoint decides the open question: omit the barrier only for provably independent pairs. A hang
  means the firmware needs a barrier regardless (encoding side): close the line. No hang gives the gain directly.

Why Apple gets the full 3.4 microseconds per dispatch and we cannot by this rule
- Apple runs the same dependent chains inside one encoder and still gains on every dispatch. So Apple orders
  dependent dispatches without the cost we pay: a cheaper barrier word, or none plus hardware ordering. The lean
  word tried in EXP2036 is not it.
- Only Apple's own control stream can say which. The instrument exists in the tree's history: the m1n1 line's macOS
  hypervisor GPU trace (trace_macos15_gpu.py, EXP2890-2892, not run to completion). One capture of a GravityMark
  compute encoder's CDM stream, decoded for the words between launches, is the offline proof this lever needs.
  With it, 0.3-0.45 ms on C0 is reachable in principle; without it the lever is the 0.06..0.17 ms rule above.

### 18.3 Ranking after 17 and 18 (my view)

1. VECLICM under the keep rule: written, RED/GREEN done, needs integration and one split-arm run.
2. Per-dispatch disjointness count (receipt-only), then the one-checkpoint barrier experiment.
3. macOS CDM stream capture: the only path to the full per-dispatch gain.

## 19. Task E: is there one common factor? First pass, text only (2026-12-04, shell closed for EXP3090)

Nothing in this section was re-measured today; every figure is one already in this note or in a named file.
M = measured earlier and cited, R = read, I = inferred. The checks that need the shell are listed in 19.5.

### 19.1 What already speaks for and against a multiplier

For:
- Whole frame, FULL runs, 161 one-second bins (3.1, M): ours = 0.47 ms + 1.081 x macOS, r = 0.994. About 1.4 ms of
  the gap grows with the scene's load and about 0.5 ms is constant. A sum of fixed per-frame costs (launches,
  expansion kernels, the missing TA overlap) would be a constant with slope 1. Most of the gap is not that.
- A global factor has been found here before and was large: the system-level cache was off in our boot path until
  2026-11-07 (EXP2242/2243, +8.5 % GravityMark). So "one setting that slows everything" is a proven class on this
  platform, not a speculation.

Against:
- The per-group excess is not uniform (3.2, M): R1 +0.6 %, R3 +5 %, C0 +6 %, C2 +7 %, C6 +11 %, C4 +13 %, R5 +23 %,
  R7 +43 %. R5 and R7 are explained by a fixed 0.18-0.22 ms each before their 3D stage (9.1, 11); R7's 3D stage is
  faster than Apple's whole encoder (0.30 vs 0.33).
- Code changes alone moved the compute groups: C-ROW returned 0.225 ms (C0 -0.133, C2 -0.093, the line's C-1
  table). A multiplier would not respond to load order.
- A slope also follows from slower code: a kernel that executes 6 % more instructions per unit of work is 6 %
  slower in every scene. Slope alone cannot separate "multiplier" from "proportional code deficit".

So the frame-level regression is necessary but not sufficient evidence, and R1 alone is not sufficient against.

### 19.2 Why R1 could be exempt from a real common factor (I)

- R1 is the 4096 x 4096 depth-only pass: two counted draws, a one-instruction fragment shader, no colour target,
  clears depth and loads nothing (15.1, 12). Its time is vertex work, tiling and depth rasterisation.
- Every group with an excess runs shader code that reads memory: compute kernels over buffers, and R3 / R5 with
  real fragment shaders and attachment loads.
- So R1's parity excludes a factor that scales the whole GPU (clock, voltage, firmware throttle). It does not
  exclude a factor on the path shader memory reads take: device loads, texture sampling, the caches behind them.

### 19.3 Power, clock and memory state: what was compared and what never was (R, GPU_CURRENT_STATE and memory notes)

Compared, with result:
- GPU clock: top state 1278 MHz equals macOS; 97.0 % of the run at the top state on 3040 (3.3, M).
- Firmware thermal ceiling: lowers the target only at its own 88-93 C; cold runs never get there (EXP2853 notes).
- System-level cache: was off, enabled 2026-11-07. DRAM configuration: follows the P cluster since then.
- GPU memory latency probe after the clock artefact was removed (EXP2266): same line 64 vs 65-92 ns, 256 KiB
  130 vs 120 ns, 64 MiB 417 vs 452 ns: parity.
- Excluded one by one: guest VMID, map TLBI, leaf memory attribute, UAT attribute, SLC quota per device,
  job fields, lean barrier bits.

Left open in those same notes, never closed as far as I have read:
- The same probe at a 16 MiB footprint: 351 ns ours vs 181 ns macOS (EXP2266 "residual"). Twice as slow in the one
  range between cache and DRAM.
- "Same address in every lane": about 228 ns ours vs 65-92 ns macOS (EXP2262), referred to code generation.
- The firmware's performance-controller parameters from init data (ramp, targets) against macOS: named as open on
  2026-11-08, no comparison found.
- The CPU side under the benchmark: macOS keeps the P cluster asleep at 600 MHz and works on the E cluster;
  Windows keeps P cores at 2988 MHz (EXP2853). The thermal effect of that was measured. Its effect on what the
  GPU shares with the CPU (the 8 MiB system cache, memory bandwidth, DRAM configuration mode) was not: every
  latency probe ran alone, not beside GravityMark's own CPU load.
- macOS power captures on disk (MACOS-20261112-clktwin, MACOS-20261113-optwin) are powermetrics samples of other
  workloads; I found no GPU residency capture of macOS under GravityMark itself.

### 19.4 C4 as the probe, and what existing transplants say

- Apple's encoder 15 is the same single launch as our C4's one application dispatch (15.1; Apple own time 1.857 ms
  in the 14-84 s window, M). So Apple's time for this kernel on macOS is already on disk, same scene window.
- Ours: C4 exact 2.105 ms, which also holds R5's four expansion kernels (15.2); with the line's old figure 0.09 for
  them the kernel itself is about 2.01 ms: +8.5 % (I).
- The line's figure for the same kernel: 1.06x executed instructions. If time followed executed instructions,
  code would own about 6 of the 8.5 %, leaving 2-3 % for anything global (I, two inferred figures stacked).
- What the C4 transplant kit must log to read N directly:
  1. C4's job exact time per frame with Apple's binary, in the 14-84 s benchmark window (and 13.3-73.3);
  2. the same with our binary, same boot (the deficit D);
  3. the job must hold the kernel alone: run those arms with the expansion fold off, or subtract a measured
     kernel time (KIT-STHR will not give it; a fold-off control arm does);
  4. grid and thread-group size of the launch from the dispatch row, to show equal work;
  5. GPU state residency for the arm (top state share), so a clock difference cannot hide in N.
  Then N = (Apple binary on our stack) / 1.857 - 1, read from one kernel with no code difference at all.
- Existing transplants do not settle it. Per launch they hint at a positive N: k48 with Apple's code on our stack
  is about 0.73 ms (0.915 before C-ROW minus D 0.189) against 0.65 ms in Apple's per-dispatch capture; traversal
  about 1.6 against 1.4. But those Apple figures are whole-run means from a different capture mode, not the same
  window. In aggregate they hint the other way: the three deficits sum to 0.593 ms where C0's whole gap to macOS
  was 0.46-0.55 ms, which would make Apple's code on our stack faster than on macOS. The two readings contradict
  each other, so neither is an estimate of N.

### 19.5 The one measurement, and the checks before it

The measurement: Apple's own C4 binary on our stack, job alone, against Apple's 1.857 ms for the same launch.
- Global multiplier: N = 6-12 %, close to the other compute groups, and our own binary only a little slower than
  Apple's on the same stack (D small).
- Sum of small causes: N within about 2 % of zero, and the whole C4 excess is D plus the expansion kernels.
- A middle result (N 3-5 %) means both, and sizes each.

Checks on existing logs first (shell, in the next gap, after the patch v2 sweep):
1. Per-group regression over one-second bins, ours against Apple by benchmark time, for all eight groups: slope
   and intercept each. A multiplier predicts one common slope on every group that reads memory and intercepts
   near zero; small causes predict slope 1 with a group-specific intercept. R1's slope is the control.
2. Correlate the per-group (and split-arm per-kernel) slope with memory traffic per thread: device loads and
   stores per executed thread from the compiled code, weighted by grid; and with launch count.
3. Read the macOS power captures and our GP1c tables for anything comparable under load.

## 20. VECLICM v2: backend-only, under the keep rule, default on (2026-12-04, gap 15:55-16:00Z)

Files in `investigation/analysis/patches/`: `VECLICM-v2-a31c66ccc.patch` (git format-patch of my branch
`claude/gpu-gap-veclicm`, one commit on a31c66ccc: script, `tests/test_vec_licm.py`, `tests/data/vec_licm_fnv.json`),
`VECLICM-v2-po1-63c93bcff.patch` (the same change as a diff on the PO1 standing source), `veclicm_v2_apply.py`
(the anchor-checked editor that produced both), and the two receipt sets as JSON. v1 files stay for the record.

- Form: NIR is not touched. A store inside a loop whose value is a 32-bit vecN of channels that are constants or
  defined outside that loop and not read by anything else inside it is a candidate. Candidates are counted in every
  compile. Only a compile with the new target bit builds the vector once at the end of the block before the loop.
- Keep rule, in `agx_win32_compile_function`, after the ladder, C-ORDER / C-ROW and O1, before the RC122 pack:
  compile the chosen variant with the bit; compare both sides as they end up after RC122; keep only with fewer
  instructions and no cost in threads, GPRs, spills, fills or scratch.
- Order of the three rules and why it is deterministic: C-ROW fixes the schedule, this fixes the store form on that
  schedule, RC122 packs the result. Each step reads only the previous step's result and the process switches.
- Switch: default on; `APPLE_AGX_VEC_LICM=0` exactly is the kill switch; no receipt, no diagnostic.

Results (M):
- a31c66ccc + v2, 82 captured compute kernels: kill switch byte-identical to a31c66ccc 82 of 82; default changes
  12, all with fewer instructions at equal threads, GPRs and spills; 70 identical, among them bdb1944a, 7aa43c6c and
  fc968f7a. 520e6881 now improves (1212 -> 1188); v1 made it worse.
- 97efffb3 801 -> 777 (code 5400 -> 5256), b1db88bf 804 -> 780; threads 832 / 896 and GPRs 127 / 111 unchanged.
- PO1 standing source 63c93bcff (gpu/po1-standing) and ba0fc0e11: the editor applies with every anchor found once.
  Built and swept on 63c93bcff: the same 12 kernels change, all better. Their binaries differ from the a31c66ccc
  set (PO1 itself changes 51 of the 82 compiles), so the kit must use the PO1 receipt set
  (`VECLICM-v2-receipts-po1-63c93bcff.json`: instructions, code bytes, threads, GPRs, binary hash per kernel).
- Test: 4 of 4 pass on both sources. On PO1 the "kill switch = tree without the feature" pin is taken from the
  kill-switch compile itself; the independent proof of that equality is the a31c66ccc run.
- Compile cost: three extra compiles for a function with a candidate store, none for the others. Summed over the
  82 kernels on this host: 1.8 s (a31c66ccc), 2.0 s (v2, kill switch), 1.9 s (v2, default), process start
  included: the addition is inside the measurement noise here. Not measured on the guest.
- Existing tests that fail with the new default, for integration to update (5 tests, 18 subtest failures):
  `test_sched_row` (`test_default_is_the_full_crow_compile_and_the_skip_is_byte_identical`,
  `test_all_gm_compute_compiles_keep_rule`), `test_d3d12_shared_load_cse` (`test_off_is_byte_identical_...`,
  `test_real_kernels_drop_rereads_without_cost`), `test_d3d12_latency_schedule`
  (`Projection.test_context_fields_are_appended`). The first four pin default binaries; the last pins the context
  struct's tail. I did not change them.
- NOT DONE: hardware; the full host suite; a CHANGES.csv row (nothing is integrated).

## 21. Task F1: what Apple's user driver writes after a compute dispatch (2026-12-04, gap 15:58-16:05Z)

Source: Apple's G13 user driver as shipped on this host (macOS 27.0.1, build 26A434; the M1 driver bundle is part
of every Apple-silicon system). Read from the host's system cache with the system's own `dyld_info -disassemble`;
symbol names are present. Not the J313's macOS 15.7.8 build: anything here could differ there. The disassembly and
the address-level record stay untracked under `.local/reference/agxmetal13_3-host-macos27/`. Behaviour below is
described in my words. CA = confirmed in assembly, I = inferred. No J313 user-driver binary is on disk.

- The dispatch path ends by looking at the encoder's dispatch type (CA). The field is the one the encoder's
  `dispatchType` getter reports as concurrent when it equals 1; it is fixed when the encoder is created.
  - Serial encoder (Metal's default): one barrier word after every dispatch, unconditionally. There is no
    dependency tracking on this path.
  - Concurrent encoder: nothing between dispatches. Ordering is then the application's own memory-barrier calls
    (CA for the scope form: the memory-barrier entry calls the same barrier encoder).
- The barrier word (CA): 0x60000160, or 0x60001560 when a per-context flag is set. The flag is accumulated per
  dispatch from the kernel's resource-usage masks intersected with the context's bound-resource masks, and cleared
  after each barrier. So bits 5, 6 and 8 always, bits 10 and 12 only when a kernel since the last barrier used a
  certain class of bound resource. Which class: not read.
- The word 0x600fffff that Asahi and we write (all twenty low bits) does not occur in the driver. Every one of the
  124 places that builds such a word uses the 0x160 or 0x1560 pattern for barriers.
- Against our earlier experiment: EXP2036's lean word was 0x60000168, Apple's 0x160 plus bit 3 (the USC cache
  invalidate in Asahi's naming). Apple never sets bit 3 in a compute barrier.

Consequences (I):
- Section 18.2's question is answered for Apple's side: the barrier is neither an encoding requirement (a concurrent
  encoder runs without it) nor dependency-tracked by the driver (a serial encoder always gets it). The dependency
  knowledge is the application's, expressed by the encoder type and explicit barriers.
- Whether GravityMark's Metal port uses a concurrent encoder is an application fact, not readable from the driver.
  If it does, Apple's per-dispatch gain is that promise, and our equivalent is D3D12's own rule (no UAV barrier
  between two dispatches means they may overlap): the 18.2 design, sized by the app's 172 of 174 barriers.
  If it uses the serial default, the only difference left between Apple's stream and ours is the barrier's bits,
  and the single untested variable is bit 3.
- The lean-barrier switch and its bits override are still in the PO1 source (`agx_win32_cdm_barrier.h`: modes 1
  and 2, `APPLE_AGX_D3D12_LEAN_CDM_BITS`; the omit mode is closed). So "Apple's exact word between application
  dispatches" is a configuration-only experiment. Not requested by me; the kits currently clear these words.

Not read yet: the two masks behind the wider word; the newer encoding variant of the same class (more words at the
end of a command scope); the virtual-substream path; the coalescing resource tracker (present, only a debug caller
found); F2 (framebuffer / store-action / render-pass restart functions located, not read); F3 (an indirect
threadgroup-optimisation kernel is inserted by the driver for indirect dispatches: located, not read); F4.

Addendum (16:05Z, CA for the call structure, conditions not read):
- An indirect dispatch has two forms in Apple's driver. The plain one encodes the indirect parameters and enqueues
  the user kernel. The other first runs a small driver kernel of its own (a "threadgroup optimisation" kernel built
  once per device), with barriers around it, and then the user kernel. So on Apple an indirect dispatch can be two
  launches and up to three barrier words where ours is one launch and one barrier. GravityMark issues 74 indirect
  dispatches per frame (16.2). When Apple takes the second form is not read yet; it matters for every per-launch
  comparison in 17.4 and for F3.

Addendum 2 (16:07Z), the three points the experiment needs (same source and caveat as above):
- (a) What selects the wider word. The per-dispatch flag is set when the kernel's 128-bit slot mask intersects a
  second 128-bit mask. The same per-program mask is read only in texture paths elsewhere in the driver (texture
  blits, tile-pipeline resource binding, render state), and 128 is Metal's texture-slot count: it is a TEXTURE
  mask (I). Buffer-only kernels get 0x160. Whether the mask means textures read, written or either: not determined.
  A rule for us that cannot be laxer than Apple's: 0x1560 after any kernel that reads or writes a texture or image,
  0x160 after a buffer-only kernel.
- (b) End of a compute pass (CA): at most one more ordinary barrier (same two words), then one fixed word
  0xA0000000 and the stream terminator. No wider flush at the end of the encoder. For a concurrent encoder the
  pass start also creates a resource tracker that the buffer and texture binding calls feed; what it decides is
  not read.
- (c) Where Apple sets more bits. A third word, 0x600001fe (bits 1 to 8, so including bit 3), is written only by
  explicit strong barriers: the protected-content barrier, Metal 4 queue-stage barriers, and resource-alias
  barriers. Blit and sparse-texture paths use words with bits 1, 8 and 14 or 15. Nothing found writes bits 0, 9,
  11, 13 or 16 to 19. Limit of the method: I searched immediate constants; a word assembled by OR would be missed.
- So dropping bits 0-4, 7 and 9-19 between two application dispatches is what Apple's serial compute path does
  everywhere, and bits 10 and 12 are Apple's own answer for kernels that touch textures.

## 22. Task F3, first scouting of Apple's user driver (2026-12-04 16:08Z; same source and caveat as 21)

CA = confirmed in assembly for the call structure; semantics I unless said.
- Indirect dispatch, the two forms of 21's addendum: the form with Apple's own helper kernel is taken only when a
  per-pipeline flag is set and several context conditions hold (not in a virtual substream, two pipeline counters
  zero, and others); otherwise the plain form. So it is a per-kernel property decided at compile time, not
  something every indirect dispatch pays. Which kernels get the flag: not read.
- Direct dispatch: the enqueue path calls a "direct threadgroup size optimisation" that does arithmetic on the three
  threadgroup dimensions against multiples of 32 threads and two thresholds (96 and 16). Apple's driver can launch
  a kernel with a different hardware threadgroup size than the application declared. What exactly it computes is
  not worked out. For GravityMark the main kernels already declare 64, 128 or 256 threads per group or 8x8 / 16x16,
  all multiples of 32, so this is probably not a lever there (I); it matters for kernels with small groups.
- Executing an indirect command buffer in a render pass: the function emits small state-load programs, vertex
  program arguments and render state. It does not enqueue any compute kernel. So on Apple the draws of an indirect
  command buffer run from commands already encoded in the hardware's form; nothing like our expansion kernel runs
  at execute time. Whoever filled the buffer (the CPU, or the application's own compute kernel) did that work.
- Whether GravityMark's Metal port draws its counted batches through an indirect command buffer is an application
  fact. If it does, the "expansion" on Apple is part of the application's own culling kernel and costs no launch,
  which is consistent with 13.4 (the expansion kernels are work Apple does not have).
- NOT read: the encoder that writes an indirect render command (what one command occupies), the range / count
  handling at execute time, and all of F2 and F4.

## 23. Task E item 1: per-group regression against Apple over the scene (M, 2026-12-04 16:09Z)

Reader `gap_group_regression.py` (shared notes folder). Ours EXP3086 p1 and p2 (package 3040), Apple split-hd; window
14-84 s of benchmark time in one-second bins; each bin's mean job time ours against Apple's for the same second.
The bins line up only with a shift: Apple's time = ours - 1.0 s gives r = 0.976 for the frame sum (p2 0.972);
without the shift the fits are meaningless (r 0.6). Bins are weighted equally, so the means are heavier-scene
means and differ from 3.2.

| group | Apple | ours | ratio | slope | intercept ms | r | p2 slope / intercept |
|---|---|---|---|---|---|---|---|
| C0 | 6.02 | 6.46 | 1.073 | 1.083 | -0.06 | 0.972 | 1.084 / -0.07 |
| C2 | 2.80 | 3.02 | 1.078 | 0.991 | +0.24 | 0.991 | 0.993 / +0.24 |
| C4 | 1.86 | 2.12 | 1.144 | 1.088 | +0.10 | 0.997 | 1.102 / +0.08 |
| C6 | 0.64 | 0.70 | 1.098 | 0.56 | +0.34 | 0.78 | 0.60 / +0.32 |
| R1 | 2.20 | 2.20 | 0.997 | 1.242 | -0.54 | 0.964 | 1.257 / -0.58 |
| R3 | 2.19 | 2.26 | 1.029 | 0.884 | +0.32 | 0.970 | 0.898 / +0.28 |
| R5 (span) | 1.71 | 2.09 | 1.225 | 1.234 | -0.02 | 0.979 | 1.263 / -0.06 |
| R5 (3D only) | 1.71 | 1.90 | 1.113 | 1.218 | -0.18 | 0.980 | 1.247 / -0.22 |
| R7 (span) | 0.34 | 0.48 | 1.395 | 0.07 | +0.46 | 0.16 | none |
| compute | 11.32 | 12.31 | | 1.010 | +0.88 | 0.985 | 1.019 / +0.77 |
| render | 6.45 | 7.02 | | 0.986 | +0.67 | 0.927 | 0.990 / +0.64 |

Reading:
- There is no single multiplier. Slopes run from 0.88 to 1.24 and the intercepts differ in sign.
- Groups whose excess grows with the scene (slope above 1, intercept near zero): C0 (about 8 %), C4 (about 9 % plus
  0.1 ms) and R5 (about 22 %, and it is the 3D stage that carries it).
- Groups whose excess is a constant: C2 (+0.24 ms, slope 0.99), R3 (+0.3 ms, slope below 1), R7 (+0.46 against
  0.34, uncorrelated with the scene), C6 (range too small to say more than "constant").
- R1 is NOT at parity scene by scene: slope 1.24 with intercept -0.54. Ours is faster than Apple in light scenes and
  slower in heavy ones, and the two cancel in the mean. So 3.4's "R1 runs at parity" holds only for the average.
  CORRECTION to 3.4 and 19.2 accordingly: R1 cannot be used as a control that is free of any scene-proportional
  factor.
- Compute as a whole looks like a constant (+0.8..0.9 ms, slope 1.01) because C2, whose time swings most with the
  scene (0.4 to 4.2 ms), has slope 0.99 and dominates the variance.
- CORRECTION to 11 and 9.1: R5's excess is not "a fixed 0.18 ms before 3D plus a small 3D excess". Scene by scene
  its 3D stage grows 22-25 % faster than Apple's whole encoder, starting 0.18-0.22 ms lower. R5's 3D stage is the
  largest proportional item in the render half (about 0.35 ms at the mean).
- Limits: a slope from binned data with r of 0.97-0.99 is biased low by a few per cent; one Apple capture; the
  one-second shift is fitted, not explained.

What this says about the common-factor hypothesis: against a universal one. The proportional excess sits in C0, C4
and R5's 3D stage; C2 and R3, which also read memory heavily, show none. That pattern fits kernel- and pass-specific
code (the two loop kernels and traversal in C0, the C4 lighting kernel, R5's fragment shaders) better than a
memory-system or power factor.

## 24. R5's 3D stage: which shader carries it, and Apple's counterpart (2026-12-04 16:13Z)

Fragment-stage compile statistics on 3040 (M, `measure-d3d12-shader-stats` of EXP3086 p1):

| pass | shader | instructions | half-registers | threads in flight | loops | code bytes |
|---|---|---|---|---|---|---|
| R5 | 428487dae22a5191 | 5860 | 231 | 448 | 37 | 40244 |
| R5 | 2ba868de52669b33 | 19 | 14 | 1024 | 0 | 214 |
| R5 | b32725b310f243e9 | 6 | 14 | 1024 | 0 | 146 |
| R5 | bdb05defbf31f405 | 4 | 15 | 1024 | 0 | 8 |
| R3 | 9fa121805cf5ea58 | 228 | 87 | 1024 | 0 | 1596 |
| R7 | 33ec132642322fdf | 24 | 16 | 1024 | 0 | 244 |
| R7 | fa88b38b / 59351205 | 12 / 9 | 16 | 1024 | 0 | 50 / 32 |
| R1 | e17b536e | 0 | 0 | 1024 | 0 | 0 |

- CORRECTION to 10.5, 12 and 14: R5 is not "7-22 instruction shaders". Its fourth shader, the one I could not
  compile for lack of a capture, is a 5860-instruction fragment shader with 37 loops that fills the register file
  (231 half-registers) and therefore runs at 448 threads in flight instead of 1024. It is the pass. The other three
  are trivial. The receipts held this all along; I had only looked for captures.
- R7's missing shader 42322fdf is trivial (24 instructions): R7 has no shader question.

Apple's counterpart (M for the counts; pairing I, taken from the earlier oracle note "planet PS likely m245"):
- m245: 3494 instructions; registers up to r127 (the whole file) with 31 stack stores and 31 stack loads; 52 texture
  samples; 137 device loads; 24 sines; 19 loops; about 1570 32-bit float operations and 139 16-bit ones.
- So against Apple ours is 1.68 times the instructions and about twice the loops, and Apple also runs out of
  registers but answers with stack spills. Half precision is used by Apple in under a tenth of its float work:
  not the main difference.
- A 22-25 % slower 3D stage (23) from a shader with 68 % more static instructions is plausible without any other
  cause; it is the same kind of proportional, code-owned excess as C4. The pass set-up (two attachment loads) can
  explain only a constant, and 23 shows R5's constant is negative. So for R5 the shader comes first, pass set-up
  second.

What must be captured on our side to compare instruction class by instruction class:
1. The DXIL of 428487dae22a5191 under the HD 100k configuration (the capture set on disk is the 50k run: it holds
   71405b87, the 50k variant of the same shader, not this one).
2. With it, the fixture's selected listing of the 3040 compile: counts of texture samples, sines, loops with
   their trip structure, device loads, and the register pressure point; and whether the 37 loops are real or the
   single-pass loops the DXIL translation emits.
3. The same receipt row for the pass's vertex shaders is already on disk; not needed.
NOT DONE: no listing of our shader read; the pairing with m245 not confirmed by signature; nothing about pass
set-up read from Apple's driver yet (F2 proper).

## 25. The planet fragment shader class by class, ours against Apple's m245 (2026-12-04 16:15Z)

CORRECTION to 24: "never captured" was wrong. Offline dumps of both R5 / R7 pixel shaders exist
(`.local/night-20261110/t6-invariant-loads/dumps-base/<hash>-s4-r0.dump`); the planet shader's dump ends with the
same statistics as the 3040 receipt (5860 instructions, 231 half-registers, 448 threads, 37 loops; code 40242 vs
40244 bytes). Counts below are from the last listing in that dump (M) and from the oracle's m245 (M). The pairing
is I: both are the one very large fragment shader of the frame, and both contain exactly 11 log2 (the pow calls).

| class | ours 428487dae22a5191 | Apple m245 | difference |
|---|---|---|---|
| all instructions | 5860 | 3494 | +2366 |
| multiply | 1189 | 800 (72 of them 16-bit) | +389 |
| multiply-add | 980 | 583 | +397 |
| add | 529 | 315 (60 of them 16-bit) | +214 |
| float select | 440 | 273 | +167 |
| integer select, integer add | 120, 223 | 31, 124 | +188 |
| reciprocal, reciprocal square root | 198, 114 | 78, 70 | +164 |
| sines (pairs of the two sine steps) | 64 | 24 | +40 sines, about +190 instructions with their floor / round / convert |
| exp2, log2 | 22, 11 | 37, 11 | -15 |
| texture samples | 79 | 52 | +27 |
| device loads, waits | 187, 208 | 137, 123 | +50, +85 |
| register moves and immediates | 538 | 220 | +318 |
| xor (register swaps) | 75 | 16 | +59 |
| control flow (if / else / pop / jumps / while) | 563 | 298 | +265 |
| loops | 37 | 19 | +18 |
| stack stores + loads | 0 | 62 | -62 |

Where the 2366 extra instructions come from, by who can reach them:
- The application's shader source (HLSL against Metal), about 800-1000 (I): 64 sines against 24, 79 texture samples
  against 52, 198 reciprocals against 78, and the arithmetic around them. The 64 : 24 sine ratio is the same 8 : 3
  the earlier oracle note found for the C4 kernel (32 against 12), so it is a property of how the two source
  versions are written, not of one shader. No compiler change on our side removes a texture sample or a sine the
  source asks for.
- The compiler's back end, about 460 (M for the counts): 318 more moves and immediates and 59 more swaps. With
  231 half-registers our allocator shuffles values; Apple, also out of registers, spills 31 values to the stack
  and keeps the rest still. Another 85 waits (ours is close to one wait per load; Apple groups them).
- Control flow, 265 and twice the loops: could be either side. Apple has more exp2 (37 against 22), which suggests
  Apple's compiler unrolled or duplicated bodies that ours keeps as loops; whether our 37 loops are real loops or
  the single-pass loops the DXIL translation emits is not checked.
- Half precision: 139 of Apple's roughly 1700 float operations. Not the main difference.
- The remaining arithmetic (about 500-700) cannot be assigned without comparing the two sources.

33ec132642322fdf (R7): 26 32-bit values, 9 texture samples in the dump's listings, no loops, no branches; 24
instructions on 3040. Nothing to gain there; R7's excess is the constant of 23, not a shader.

What settles the application-against-compiler split: the oracle holds the Metal library's intermediate code for
m245; counting sines, samples, pow and loops there against our DXIL-level counts (64 sines; the dump's own line
says 203 texture-related operations before lowering) gives the source-level difference directly. NOT DONE.
Limits: the dump is from 2026-11-10 and an older compiler, although its statistics equal today's receipt; our
listing is the fixture's fragment shape; pairing not proven.

## 26. Source level against compiled code: the static counts are not the work (2026-12-04 16:17Z)

The oracle's Metal library code (one function per file, M): the largest fragment function (`lib236`, 243 kB) is
the planet shader; the kernel with one texture write, five texture reads and the same sine helper (`lib153`) is the
C4 kernel. Calls as written in Apple's source-level code, against instructions in Apple's compiled code and ours:

| planet shader | Metal source code (static) | Apple compiled (m245) | ours compiled |
|---|---|---|---|
| sine + cosine calls | 4 + 4, scalar, half precision | 24 evaluations | 64 evaluations |
| texture samples | 30 | 52 | 79 |
| pow | 8 scalar + 2 three-component | 11 log2, 37 exp2 | 11 log2, 22 exp2 |
| reciprocal square roots | 30 | 70 | 114 (+ 44 square roots in NIR) |
| divides | 62 | 78 reciprocals | 198 reciprocals |
| branches / loops | 107 branches | 19 loops | 37 loops |

C4 kernel, Metal source: 4 + 4 sine / cosine calls (the same scalar half-precision helper), 14 texture samples +
5 reads, 4 scalar + 1 three-component pow, 15 reciprocal square roots. The earlier oracle note has 12 sine
evaluations in Apple's compiled kernel and 32 in ours.

Reading:
- Apple's own compiled code holds 3 times (planet) and 1.5 times (C4) the sines its source has, and 1.7 times the
  texture samples. Ours holds 8 times and 4 times the sines. So BOTH compilers duplicate source code (inlining a
  helper at several call sites, unrolling loops); ours, or dxc before it, duplicates more.
- The 8 : 3 ratio in two unrelated shaders is then explained without any source difference: one shared helper
  with 8 calls, instantiated 8 / 3 times more often on our side in both. That is the signature of a different
  unrolling or inlining decision on the same source structure, not of more sines being asked for (I; the two
  static counts are M).
- CORRECTION to 25: I attributed 800-1000 extra instructions to "the application's source asks for more". Not
  supported. Duplicated code that both sides execute the same number of times costs code size, not time. Static
  instruction counts (5860 against 3494) therefore do not give the work ratio, and my "a fifth to a third is
  compiler-reachable" has no basis. The line's own figure for C4 says the same: executed instructions 1.06 times
  Apple's with a static ratio near 1.8.
- What the static tables still show reliably: back-end differences that execute every time they are reached
  (moves and swaps at full register pressure, one wait per load), and the 448-thread occupancy step.

So the ceiling a driver can recover in C4 (+0.25 ms) and R5's 3D stage (+0.35 ms) cannot be read from static
counts. It needs EXECUTED counts on both sides for the planet shader, the way the line did for C4:
1. Dynamic instruction count per pixel of our compile (an instrumented offline run or a counting interpreter over
   the listing with the loop trip counts) against the same for Apple's listing.
2. The loop trip counts on both sides (are our 37 loops the same loops unrolled differently).
3. Then: executed-instruction ratio near 1.0-1.1 means the 22 % is latency, occupancy and memory behaviour of our
   compile (driver-reachable in principle); a ratio near 1.2 means the work itself differs.
NOT DONE: our DXIL was not read (no DXIL disassembler on this host; the dump is NIR); trip counts; executed counts.

Addendum to 26 (16:19Z). The GPU line's C4 method (its note GPU-COLD-3 section 3b, listings under
`.local/night-20261110/r17-shader-rows/` and the oracle): not a runtime count. It re-rolls our unrolled copies to
one body per trip (dxc fully unrolled a constant 6-trip loop that Apple keeps as a loop) and multiplies body size by
the constant trip count on both sides: 2053 against 1913 executed, 1.07 times, where the static ratio is 1.8.
It warns that this works only for constant trip counts; the planet shader's ray-march loops are data-dependent, so
there only per-iteration bodies can be compared.
- Apple's side of that comparison, measured now (M, m245): 19 loops. Twelve are small inner bodies of 34 to 47
  instructions with exactly one wait and one move each; five are 182 to 273 instructions; two enclose the rest
  (821 and 1322 instructions).
- Ours: not measured in the same way yet. The dump's listing is in the fixture's block form; the body sizes of our
  37 loops need the address-form listing. The line's older datum for the same bodies: Apple 45 instructions and
  1 wait against ours 67 and 3 waits at the time. If that still holds, the per-iteration ratio is about 1.5 in the
  innermost loops, far above the 1.22 of the pass, which would make the inner bodies the place to look.
  NOT VERIFIED on today's compile.

## 27. Planet shader: pairing confirmed, per-iteration ratio, and what Apple spills (2026-12-04 16:42Z)

Ours: the address-form listing `.local/night-20261110/t6-invariant-loads/sel/428487dae22a5191-s4-r0.txt` (5853
instructions; today's receipt 5860). Apple: m245 from the oracle. All counts M.

Pairing by signature: CONFIRMED. Both shaders have innermost loops whose body holds exactly two sine evaluations,
one texture sample and one wait; both have two large outer loops; both have 11 log2.

Loop structure:

| | ours | Apple m245 |
|---|---|---|
| innermost ray-march loops | 32, bodies of 38-51 instructions (mean 46.8) | 12, bodies of 34-47 (mean 40.8) |
| moves per innermost body | 2 (5 in four of them) | 1-2 |
| waits per innermost body | 1 | 1 |
| middle loops holding two inner loops | 2 (210 and 267 instructions) | 4 (182-273) |
| outer loops | 2 (1922 and 2875 instructions, 16 inner loops each) | 2 (821 and 1322, 6 inner loops each) |
| code outside all loops | 994 | 1126 |

- 32 : 12 inner loops is the 8 : 3 of the sines (two per body). Our code holds the same inner loop more often
  because a middle loop that Apple keeps as a loop is unrolled on our side. This confirms 26: duplication, not work.
- Per-iteration ratio of the innermost body: 46.8 / 40.8 = 1.15. The line's older figure (67 against 45, three
  waits) no longer holds; today's bodies have one wait like Apple's.
- The pass runs 22-25 % slower scene by scene (23). An inner body 15 % longer explains most of it if the pixel's
  time is dominated by ray-march steps (I). The rest would be the code around the inner loops, where ours has the
  register shuffling described below, and the lower thread count.
- What a runtime count would need: the per-pixel trip counts of the outer, middle and inner loops, the same on both
  sides if the algorithm is the same. No instrument of ours gives them. An offline alternative: a counting
  interpreter over our listing fed with one frame's inputs; not available either.

What Apple's allocator does at full register pressure (M):
- Apple uses the whole register file (up to r127) and has 31 stack stores and 31 stack loads. 27 of the stores are
  outside all loops, 4 in the outer loop body. 16 of the loads are outside all loops, 15 in the outer loop body.
  NONE is inside a middle or inner loop.
- The stored values are mostly three-component vectors and half-precision pairs: values computed before the
  loops, parked on the stack, and reloaded in the outer body where they are needed.
- Register traffic inside loops, Apple against ours: swaps (xor) 15 against 75; register moves 45 against 227.
  By depth, ours: 60 swaps and 143 moves in the outer bodies, 15 and 70 one level in, 14 moves in the innermost;
  Apple: 3 and 29, 8 and 8, 4 and 8.
- Guidance for an allocator variant: choose spill candidates among values that are live across a loop but not used
  inside it, store them once before the loop and reload after or at the use in the outer body; never place a spill
  or a shuffle inside the middle and inner loops. Apple pays 62 stack operations, almost all executed once per
  pixel or once per outer iteration, and in exchange has almost no shuffling in the loops. Ours pays no spill and
  shuffles on every outer and middle iteration.
- Not shown by this: whether spilling also lets Apple run more threads; Apple is at r127, so not obviously.

## 28. Task F4, cheap read: what SGX+0xd06030 is (2026-12-04 16:44Z)

Source: the J313's own macOS 15.7.8 kernel collection, already extracted and annotated on disk
(`.local/reference/macos-kernelcache-j313-15.7.8/extracted/kcdis/agx.ann`): the right version for this machine.
CA = confirmed in assembly.

- The register is not a cache or page-walker control. It belongs to the block Apple's kext calls the "fender", and
  the only two functions that touch it are the G13 fender class's "disable dynamic gating" and "enable dynamic
  gating" (CA): disable reads the register and sets bit 2; enable clears bits 1 and 2. It is a dynamic clock- or
  power-gating switch.
- The Asahi kernel driver names the same address range (base + 0xd00000, 0x1c000 long on this chip) "Fender" and
  hands it to the firmware as a mapping; it never writes 0xd06030 itself (R). Its only fender parameter is an
  idle-off delay passed in the firmware init data (default 40 ms). No reference to the register in our drivers or
  in the compact GPU state file.
- Who calls the two functions, and so which state macOS leaves the register in while the GPU works, is NOT read:
  the calls are virtual. Neighbouring functions of the same class deal with power transitions, a sleep timer, an
  idle-off delay and a "performance state override".
- Reading for the gap: a gating switch could cost wake-up latency after an idle gap, not throughput inside a job.
  It does not fit a proportional excess (23). At most it belongs with the constant per-job costs. Reading the
  register once on our side at the proxy and again under load is a cheap, read-only receipt; I have not asked for it.

## 29. Task F2, scouting of Apple's render-pass set-up (2026-12-04 16:45Z; source and caveat as in 21)

CA = confirmed in assembly for call structure; the rest I or M as marked.
- "One Metal encoder becomes two firmware jobs (16 + 17)" is a misreading on our side, mine included: the capture
  hook gives every APPLICATION encoder its own command buffer, so encoders 16 and 17 are two render encoders the
  Metal port itself creates. It is an application-level difference from the D3D12 port's single pass, not a driver
  split (R, the hook's source).
- The driver can restart a render pass by itself (CA): on a memory barrier inside the pass, on a tile dispatch, when
  a resolve texture is set, on its software end-of-tile path, and from the render-state emission and mesh-draw retry
  paths. None of these is an ordinary load of depth and colour.
- End of pass (CA): the function uses fast-clear blit programs and macroblock dimensions of the attachments, so
  Apple's attachments carry the lossless-compressed layout with fast-clear metadata.
- Checked on our side because of that (M, `measure-d3d12-texture` rows of EXP3086 p1): all six 1280x720 textures of
  the run are GPU-tiled AND lossless-compressed with the compressed modifier; 27 of 56 textures are compressed. Two
  4096x4096 textures are uncompressed, one 4096x4096 is compressed. So our main render targets are compressed like
  Apple's: no gap there. Which pass uses the two uncompressed 4096x4096 textures is not read.
- Not read: the function that fills the render command's load / store and depth fields, the background and
  end-of-tile program variants, the depth read-write workaround state. So "what a depth + colour load costs at
  Apple" is still open. By 23 it cannot be large for R5 (its constant part is negative); it could matter for the
  constant excesses of R3 (+0.3 ms) and R7.

## 30. The ray-march body, instruction by instruction: six loop-invariant instructions per iteration (2026-12-04 16:48Z)

One matched innermost loop body from each side (ours 38 instructions, Apple 34; the shadow-sampling loop: two
sines, one array-texture sample, one wait). M unless marked.

Differences, ours against Apple:
- The array layer of the sample: ours runs round-to-even, clamp at zero, convert to integer, clamp at the layer
  count (4 instructions) on a coordinate that does not change inside the loop, plus a register copy of the result;
  Apple converts once per iteration with one instruction and no clamp.
- The radius of the sample point: ours multiplies by 2.0 and by two further values that do not change in the loop,
  one after the other (5 instructions for what Apple does in 3).
- Apple compares the sample itself (one add and one select); ours uses the comparison sampler (one add). Ours is
  shorter there by one.
- Apple does the two fractional parts in 16-bit arithmetic; the count is the same.

Counted over all innermost loops with reaching definitions (static analysis of the two listings):
- ours: 6.1 loop-invariant instructions per body on average (32 round-to-even, 32 float-to-integer, 64 selects,
  69 copies, 3 multiplies over 33 loops); body 45.7 -> 39.6 without them.
- Apple: 2.1 per body (copies, a few reciprocals); body 55.0 -> 52.9 (this count includes Apple's one large
  225-instruction loop; the twelve ray-march bodies average 40.8).
- So without its loop-invariant instructions our ray-march body would be Apple's size. The 15 % per-iteration
  excess of 27 IS this: the array-layer round and clamp recomputed in every iteration of 32 loops.
- Where it comes from (I): the texture lowering emits the layer rounding and clamping next to each sample, inside
  the loop; nothing in the pipeline moves loop-invariant arithmetic out (17.2: no loop-invariant hoisting in
  Asahi's pipeline or ours). The line's earlier invariant study (T6) covered loads only and found them too few;
  arithmetic was not in its scope.

Prototype (default off, NOT a candidate; `patches/ALULICM-prototype-on-8db9ad5d.patch`, my worktree restored):
stock `nir_opt_licm`, arithmetic only, innermost loops only, one level out.
- Fixture, planet shader from the HD 100k capture, fragment stand-in shape (10647 instructions, 255 half-registers,
  104 spills: NOT the production compile of 5860 / 231 / 0): innermost body 49.9 -> 46.9, total instructions
  10647 -> 11547, spills 104 -> 113. A first unrestricted version (hoist out of every loop) blew up to 17846
  instructions and 663 spills.
- So in this shape the hoist takes 3 of the 6 instructions per iteration and pays with more code and spills
  outside the loops. Whether it pays in the production shape (231 half-registers, no spill) cannot be said from
  the stand-in: the fragment production shape exists only in the line's own harness.
- A narrower form is the obvious next step: hoist only the layer-index chain of a sample whose coordinate is
  loop-invariant, sharing one hoisted value between loops that use the same coordinate and texture.

Prediction (I): if the ray-march loops dominate the pixel, removing 6 of 46 instructions per iteration is up to
13 % of R5's 3D stage, about 0.25 ms per frame at most; realistically 0.1-0.2 ms. Offline proof needed first: the
production-shape listing with the narrow hoist, innermost bodies at 40 or below, half-registers not above 231,
threads not below 448.

## 31. The shadow-sampling loop as a list of compiler differences, and the same loop in C4 (2026-12-04 16:49Z)

The innermost loop of the planet shader and of the C4 lighting kernel is the same helper: a spiral of shadow
samples (two sines, one array-texture sample, one wait per iteration). M for counts, R for the owning pass.

| # | what Apple's code does | what ours does | instructions per iteration | owner on our side |
|---|---|---|---|---|
| 1 | converts the array layer to an integer, one instruction, no clamp | round to even, clamp at 0, convert, clamp at layer count - 1, then a 16-bit copy of the result; the coordinate does not change in the loop | 5 ours against 1; all 5 can leave the loop | emitted beside every sample by the texture lowering (Asahi's `agx_nir_lower_texture`, plus our D3D layer-clamp pass before it); missing piece: nothing hoists loop-invariant arithmetic |
| 2 | copies one uniform into a register for the sample | the same | 1 against 1 | none |
| 3 | sample radius: reciprocal square root, two multiplies | reciprocal square root, then four multiplies (by the loop value, by 2.0 and by two values fixed in the loop) | 5 against 3; 2 could go by multiplying the fixed factors once outside | NIR does not regroup float products; needs the fixed factors combined and hoisted, legal only where the source allows regrouping |
| 4 | samples, then compares and counts (add + select) | comparison sampler, then add | 1 against 2: ours is shorter | none |
| 5 | the two fractional parts in 16-bit arithmetic | in 32-bit | equal count | none |

- Net for the matched body: ours 38, Apple 34; with rows 1 and 3 taken ours would be 31.
- The clamp of row 1 is required by Direct3D for an out-of-range array index, so it cannot be dropped; it can be
  computed once per loop entry instead of once per iteration.

C4 kernel (ours: the line's listing of 806ee7b1bdb1944a, 3479 instructions; Apple m164):
- The same structure: ours 16 sine loops of 45-51 instructions and 3 other inner loops; Apple 6 sine loops of
  41-46 and 3 others. 16 : 6 is again 8 : 3.
- Loop-invariant instructions per inner body: ours 4.9 on average (16 round-to-even, 16 float-to-integer, 32
  selects, 29 copies over 19 loops), Apple 1.0. Mean inner body ours 48.0, without them 43.1; Apple 43.6.
- So C4's per-iteration ratio is 48.0 / 43.6 = 1.10, and it is the SAME defect as in the planet shader: the layer
  round and clamp inside the shadow loop. C4's measured excess is 9-13 % and proportional (23): the one finding
  covers both proportional items, C4 and R5's 3D stage.
- Waits and load grouping, the question about the 6 % the executed count leaves open (whole kernel): loads and
  samples per wait 2.08 ours against 2.06 Apple, the same grouping. Instructions between the first pending load
  and its wait: ours mean 8.8, median 6; Apple mean 5.0, median 1. Apple waits right after issuing; ours keeps
  working before the wait, which is what the latency scheduler is for. Nothing here says Apple's order is
  better. For the planet shader: 1.72 against 2.10 per wait, ours groups less.
- The 1.06-1.07 executed ratio of the line and my 1.10 per-iteration ratio do not conflict: the line re-rolled
  whole unrolled copies and counted bodies of the 6-trip loop, I count the innermost loop only.

One fix, two groups (I): hoisting the layer chain out of the shadow loops is worth up to about 10 % of C4's kernel
(about 0.2 ms) and up to 13 % of R5's 3D stage (about 0.25 ms), if those loops dominate their jobs. Upper bounds,
not measurements.

## 32. LAYER-LICM written and measured on the C4 kernel (2026-12-04 16:55Z)

Code: my branch `claude/gpu-gap-layerlicm`, two commits on the PO1 standing source 63c93bcff: VECLICM v2
(62b97fa68) and LAYER-LICM on top (b97316db6). Files in `investigation/analysis/patches/`:
`LAYERLICM-on-po1-veclicm.patch` (git format-patch of the second commit: script, `tests/test_layer_licm.py`,
`tests/data/layer_licm_fnv.json`), `layerlicm_apply.py` (the anchor-checked editor), `LAYERLICM-receipts-po1.json`.

Form (back end only, NIR untouched):
- When an innermost loop is about to be emitted, its body is scanned for array-layer chains: an `fround_even` whose
  operand is defined outside the loop, followed through fmax / fmin / f2u32 / umin / the 16-bit split / u2u32 while
  every other operand is defined outside the loop, is a constant, or is a preamble load. Constants and preamble
  loads inside the loop that feed the chain are taken with it. The scan runs in every compile and counts
  candidates.
- Only a compile with the new target bit emits the marked instructions at the end of the block before the loop.
- The clamp is moved, not dropped. Nothing is shared between loops: each loop gets its chain before it, and the
  value lives across that one loop only.
- Factor regrouping (difference 3 of section 31) is NOT in this patch.

Keep rule (in `agx_win32_compile_function`): after the latency ladder, C-ORDER / C-ROW, O1 and VECLICM, before the
RC122 pack; both sides compared as RC122 leaves them; kept only with a LOWER depth-weighted count of instructions
inside loops (an instruction counts once per loop that encloses it) and no cost in threads, half-registers,
spills, fills or scratch. Order and determinism: C-ROW fixes the schedule, VECLICM the store form, LAYER-LICM the
place of the layer chains, RC122 packs; each step reads only the previous step's result and the switches.
Switch: default OFF; `APPLE_AGX_LAYER_LICM=1` exactly enables; anything else is the standing compile.

Why depth-weighted and not "fewer instructions": the chain moves from the inner loop into the enclosing loop's
body, which is still inside a loop, and the total rises by one instruction per loop. A plain in-loop count went UP
(3237 -> 3253) while the inner bodies shrank; the weighted count falls (4433 -> 4387).

C4 kernel 806ee7b1bdb1944a, production shape (M):

| | off | on |
|---|---|---|
| instructions | 3450 | 3466 |
| half-registers / threads / spills | 207 / 512 / 0 | 207 / 512 / 0 |
| mean innermost loop body | 48.3 | 44.9 (Apple 43.6) |
| loop-invariant instructions per innermost body | 5.21 | 1.84 (Apple 1.0) |
| code bytes | 23978 | 24074 |

- The remaining 1.84 per body are register copies (a uniform into a register for the sample, as Apple also has).
- The 512-thread step holds: half-registers unchanged at 207.
- Test `tests/test_layer_licm.py` with VECLICM's: 8 of 8 pass. RED is the off column (5.21 against the limit 2.0).
- Sweep of the 82 captured compute kernels: switch off byte-identical to the build without LAYER-LICM 82 of 82;
  switch on changes exactly one kernel, 806ee7b1bdb1944a (instrs 3466, code 24074, threads 512, half-registers
  207, binary hash 7929371b). The other 81 either have no such chain in an innermost loop or were not kept.
- Compile cost: four extra compiles for a function with candidates, none otherwise; summed over the 82 on the
  host 2.0 s without the patch, 2.2 s off, 2.0 s on: inside the noise.
- Planet shader: in the fixture's fragment stand-in shape (10649 instructions, 255 half-registers, 104 spills) the
  switch changes nothing: at that pressure the variant is not kept. Not a verdict on the production shape (5860 /
  231 / 0), which only the line's harness compiles.

Prediction for hardware (I): C4's inner bodies 7 % shorter; if the shadow loops dominate the kernel, up to about
0.15 ms per frame on C4 exact (2.1 ms), realistically 0.05-0.15. Readable directly as C4's job time, the kernel
being alone in its job apart from the folded expansion kernels.
NOT DONE: hardware; the fragment production shape; the full host suite; a CHANGES.csv row; the existing pinned
tests were not rerun against this branch (the switch is off by default, so they should be those of VECLICM v2).

## 33. LAYER-LICM on the planet shader in production shape: rejected by its own keep rule (2026-12-04 16:58Z)

Harness: the line's r20 builder does not apply to today's fixture source (its fourth source patch finds no anchor).
Instead I lifted, locally and uncommitted, the two checks by which the fixture's own `--production` mode refuses a
fragment shader (`patches/fixture-fragment-production-lift.patch`, two lines). With `--production --soft-fault-loads
--root-views=7,1 --fs-backend` on my branch (63c93bcff + VECLICM v2 + LAYER-LICM) the planet shader compiles at
5861 instructions, 231 half-registers, 448 threads, 0 spills, 37 loops, 40254 code bytes; the guest receipt on 3040
is 5860 / 231 / 448 / 0 / 37 / 40244. One instruction and ten bytes apart, on a different source revision: close
enough to measure a variant, not proven identical to the line's harness.

Result (M), candidate compile against the plain one, both as RC122 leaves them:
- candidates 192 (32 loops, 6 chain instructions each);
- depth-weighted instructions in loops 6819 -> 6719; all instructions 5861 -> 5890;
- half-registers 231 -> 239, threads 448 -> 384, spills and fills 0.
The variant costs an occupancy step, so the keep rule rejects it and the shipped binary is unchanged (same hash
with the switch on). The rule did its job; the lever is not delivered for the planet shader in this form.

Answer to the C4 question (M, NIR of the kernel): of its 25 layer rounds, 14 sit two loops deep with a coordinate
defined one loop out, 2 sit three deep with the coordinate two deep, 7 are at the depth of their coordinate, 1 is
outside loops. So in C4 the coordinate is computed in the enclosing loop's body: one level of hoist is all there
is. And Apple has NOT hoisted its conversion: in the matched body it sits inside the loop, as one instruction with
no clamp. Apple's "1.0 per body" are other things (a reciprocal, a swap).

Design for the planet shader (not written):
- Why the per-loop form costs registers here: each hoisted chain result is a new value live across its loop while
  the float coordinate it came from stays live too (other loops still need it). With 231 of 232 half-registers
  there is no room.
- Form A, share per coordinate: build the chain once, right after the coordinate's own definition, and let every
  loop that samples with that coordinate and texture use the one result. If the coordinate is then used only as a
  layer, it dies there and the pressure falls by one half-register instead of rising (the result is 16 bits where
  the coordinate is 32). Needs the consumers to refer to one shared value, which the back end cannot do without
  changing what NIR names; so this form belongs before the back end: in the texture lowering, emit the chain at
  the coordinate's definition when that dominates the sample, keyed by coordinate and texture. To keep the
  per-function keep rule it needs a second NIR per variant, or a rule at shader level.
- Form B, Apple's way with the pressure: park the long-lived value on the stack before the loops and reload it in
  the outer body (27). That is the allocator work the line is doing as PS-RA; LAYER-LICM would then fit under it.
- I would try A first: it removes the instructions without asking the allocator for anything.

Addendum to 33 (16:59Z): the count that decides form A (M, the planet shader's NIR in the line's dump).
- 49 layer rounds over 17 distinct coordinates: 16 coordinates are rounded three times each (twice inside inner
  loops one level deeper, once at the coordinate's own level), 1 once.
- Every one of those coordinates has exactly three uses, and all three are layer rounds. The float coordinate is
  used for nothing else.
- The three rounds of one coordinate are the same computation on the same operand. They are not merged today, so
  none of them dominates the others (the one at the coordinate's level comes after the loops or in a sibling
  branch).
- Consequence for form A: one chain per coordinate, placed at the end of the block that defines the coordinate,
  replaces three. The coordinate then dies at that point, so the register cost is negative: a 32-bit value is
  replaced by the chain's 16-bit result. 49 chains become 17, and none stays in an inner loop.
- It can still be done in the back end without touching NIR (design, not written): keep a table keyed by the
  coordinate and the chain's other operands; the first chain met for a key is emitted at the end of the
  coordinate's defining block and its results are remembered; every later chain with the same key emits only a
  copy of the remembered result into its own name, which the back end's copy propagation removes. That keeps the
  candidate compile a pure function of a target bit, so the per-function keep rule stays as it is.
- Expected in production shape (I): inner bodies 45.7 -> about 40 (the four chain instructions and the 16-bit copy
  leave every inner loop), half-registers at or below 231, threads 448 or better. To be measured.

## 34. Why Apple needs one instruction for the array layer (2026-12-04 17:01Z, last shell command 17:00:33Z)

(1) Apple's instruction (M, oracle listings m245 and m164):
- Every array sample's layer is produced by `convert f_to_u16, <16-bit dest>, <float coordinate>, rtz`: a float to
  unsigned 16-bit conversion that rounds TOWARD ZERO. 21 such conversions in the planet shader, 10 in the C4
  kernel. No round, no clamp, before or after.
- They come in threes per coordinate (for example three conversions of the same register at one site in the outer
  body and two in inner loops), matching our three rounds per coordinate (33). So Apple has not hoisted anything:
  it simply emits one instruction where we emit five.
- The 16-bit result sits in the register next to the two coordinates of the `texture_sample`, which is how the
  sample takes its layer.

(2) Does Apple ever clamp: no. All 31 conversions are of run-time values (the cascade or layer index is computed
in registers); none is followed by a comparison or select on the layer. There is no clamp anywhere in the two
shaders.

Where the difference comes from (R, I):
- In Metal's shading language the array index of a sample call is an unsigned integer argument. The conversion
  from float is the application's own cast in its shader source, which truncates: that is the `rtz`. Rounding to
  nearest is not Metal's job at this site, and the driver adds no clamp, so an out-of-range index is either
  clamped by the hardware or simply not defined on Metal. Which of the two: not known from the code.
- In Direct3D the array index is the third component of the float coordinate; the API defines it as rounded to the
  nearest integer and clamped to the last layer. That work falls to the driver unless the hardware does it.

(3) Asahi (R, `agx_nir_lower_texture.c`): it emits round-to-even, then `fmax(x, 0)` before the conversion, then
`umin` with the layer count, then keeps the low 16 bits. Its comments give the reasons: the `fmax` is there
"to avoid undefined behaviour when constant folding", stated as load-bearing on x86 builds, i.e. a property of the
compiler's own host arithmetic, not of the GPU; the `umin` is "for out-of-bounds handling", with no statement that
the hardware fails to clamp; a flag exists to skip the clamp. The conversion itself is emitted with round toward
zero; the back end's conversion instruction takes a rounding mode operand (our own listing has `rte` on another
conversion).

(4) Our D3D pass in front (R): it supplies the last-layer value from the preamble instead of a descriptor read;
the chain shape (round, max with 0, convert, min, 16-bit split) is Asahi's.

What follows for Direct3D, by how much is provable today:
- Provable without any hardware fact: round-to-even followed by a truncating conversion is the same as ONE
  conversion in round-to-nearest-even mode. Five instructions become four with no change of result.
- Needs one hardware fact each:
  a. if the float-to-unsigned conversion of a negative value gives 0 on the GPU, the `fmax` is redundant there
     (it stays for the compiler's constant folder only): four become three;
  b. if the texture unit clamps an out-of-range layer to the last one, the `umin` is redundant: three become two
     (conversion + 16-bit copy), and with a direct 16-bit conversion, as Apple does, ONE.
- So the floor is Apple's single instruction, reached only if both a and b hold; without them the floor is the
  rounding-mode merge (4) or LAYER-LICM's hoist and sharing.

The probe that settles a and b (for the GPU line; read-only for the driver, one shader):
sample a small array texture whose layers hold distinct constants, with the layer coordinate set to -1.0, -0.4,
0.5, 1.5, 2.5, 3.5, layers - 0.6, layers, layers + 10 and a large value, in two compiles: the standing lowering and
one that emits only the conversion (round-to-nearest-even mode, no max, no min). Equal outputs on every input =
both a and b hold. A difference only for negative inputs = b holds, a does not; only above the last layer = a
holds, b does not. Record what the unclamped compile returns in each case (layer 0, last layer, border, or
garbage): that is the hardware's behaviour.

Unknown after this reading: the hardware's behaviour for an out-of-range layer and for a negative conversion.

Addendum (text only, after the 17:09Z stop; not yet committed when written): can the chain fold because the
coordinate is an integer in disguise? No, for the planet shader (M, the line's NIR dump, read around one of the 17
coordinates):
- The coordinate is `ffma(A.w, t, B.w)`: the fourth component of one vector loaded from a buffer, times a
  run-time float, plus the fourth component of a second loaded vector. The two vectors are consecutive rows of
  per-cascade data (the first three components of the same pair produce the sample's x, y and depth the same way).
  It is the last row of a matrix-style transform, not a converted integer.
- The earlier count already listed "ffma" as the producer of all the coordinates shown. So integer-valued is NOT
  provable, a bound is not provable either (the operands are data), and `fround_even(u2f(x))`-style folding does
  not apply. Apple's shader has the same shape: it converts a float register by truncation.
- C4's kernel uses the same helper; its coordinate's producer was not read separately (I).
- So no provable reduction beyond the rounding-mode merge (5 -> 4). The layer chain's cost is removed by sharing
  (LAYER-LICM v2) or by the hardware facts of the probe, not by algebra.

## 35. EXP3090 KIT-STHR against my prediction of 16.1 (result relayed by the architect, 2026-12-04)

- Result (architect's relay, not read from the logs by me): DROP. t256 +0.0727 and t1024 +0.0280 ms per frame
  against off 10.9532 (pooled CI [0.0392, 0.0614]); C0 and C2 worse. A smaller grid is SLOWER.
- My prediction: a saving of 0.02 ms (range 0.005 to 0.06), t256 equal to t1024. WRONG in sign and wrong on the
  equality; the line's prediction (0.02 to 0.12 saved) was wrong in sign too.
- What survives of the model: the idle groups cost nothing measurable (g about 0). What it missed: the stride loop
  inside the kernel costs more than the idle groups saved, and more at the smaller grid.
- Consequence: the expansion kernels' cost is the launch with its barrier and the per-record work. The only lever
  left there is fewer launches (one per pass).

## 36. LAYER-LICM v2 and the fixture lift's validation (2026-12-04, gap from 17:56Z)

Fixture lift at a31c66ccc, the source of the guest receipts (M): planet shader 5861 instructions, 4680 ALU, 231
half-registers, 448 threads, 40254 code bytes against the receipt 5860 / 4681 / 231 / 448 / 40244; the small R7
shader 25 instructions and 262 bytes against 24 and 244. NOT exact: one instruction and 10-18 bytes apart on the
receipts' own source. So the lift is close but is not the faithful fragment production shape; the line's r20
harness links fragment-epilogue and sample-intrinsic pieces the fixture's production mode does not have. Usable for
comparing two variants of one shader, not for predicting receipts.

LAYER-LICM v2: branch `claude/gpu-gap-layerlicm`, commit 781adfcf0 on top of b97316db6 (63c93bcff + VECLICM v2).
`patches/LAYERLICM-v2-on-po1-veclicm.diff` is the whole of LAYER-LICM (v1 + v2) against the VECLICM commit.
- The chains of the whole function are found once from the NIR. Chains are grouped by coordinate and HEAD: the
  leading members whose other operands are constants (round, max with zero, convert).
- Why only the head is shared: the three chains of one coordinate clamp against three different per-texture
  layer counts (M: for one coordinate the preamble slots are 86, 92, 96), so the clamp and the 16-bit split differ.
- Two forms, tried in a fixed order under the same keep rule (depth-weighted in-loop count lower; no cost in
  threads, half-registers, spills, fills, scratch), the first kept wins:
  1. shared head: the leader's head is emitted once at the end of the block that defines the coordinate, the
     followers' heads become copies that copy propagation removes, the tails stay at each sample;
  2. per loop (v1): every chain whole at the end of the block before its innermost loop.
- Switch and place in the order unchanged: default off, `APPLE_AGX_LAYER_LICM=1`; after VECLICM, before RC122.

Results in production shape (M; planet shader through the lift), switch off -> on:

| | C4 kernel 806ee7b1bdb1944a | planet shader 428487dae22a5191 |
|---|---|---|
| form kept | 2 (per loop); form 1 costs the step: 207 -> 215 half-registers, 512 -> 448 threads | 1 (shared head); form 2 costs the step: 231 -> 239, 448 -> 384 |
| instructions | 3450 -> 3466 | 5861 -> 5765 |
| half-registers / threads / spills | 207 / 512 / 0 unchanged | 231 / 448 / 0 unchanged |
| mean innermost body | 48.3 -> 44.9 (Apple 43.6) | 45.7 -> 42.8 (Apple 40.8) |
| loop-invariant per innermost body | 5.21 -> 1.84 | 6.1 -> 3.2 |
| binary hash on | 7929371b (the same binary as v1) | 078b95b5 (lift shape, not a receipt value) |

- Planet shader: what stays in the inner loops is each sample's own clamp and 16-bit copy (2 instructions) and the
  uniform copy for the sample. The 49 heads became 17.
- Sweep of the 82 compute kernels: switch off byte-identical 82 of 82; switch on changes one kernel, the C4 kernel,
  with the v1 binary. Tests: 8 of 8.
- Compile cost: up to eight extra compiles for a function with chains (four per form), none otherwise; host sums
  2.0 / 1.9 / 2.1 s for the 82.
- Predictions (I, upper bounds if the shadow loops dominate): C4 about 7 % of its inner-loop work, up to 0.15 ms;
  planet shader 6 % shorter inner bodies, up to about 0.12 ms on R5's 3D stage.
NOT DONE: hardware; a pinned test for the fragment shader (needs a faithful fragment production path in the
tree); the full host suite; CHANGES.csv; the rounding-mode peephole (next).

## 37. ROUND-CONVERT as its own switch, and a correction to 34 (2026-12-04 18:05Z)

CORRECTION to 34: I called the merge of round-to-even with the truncating conversion "provable without any
hardware fact". It is not. The arithmetic identity holds (rounding is monotonic and keeps zero, so
`f2u(fmax(round(x), 0))` equals `fmax(x, 0)` converted in round-to-nearest-even mode), but it relies on the convert
instruction honouring that mode for float to integer. In Apple's compiled code (M, all 202 compute functions of the
oracle plus the planet shader) every float-to-integer conversion truncates (168 + 135 + 29 and 19 + 6 uses) and
round-to-nearest appears only on integer-to-float. The reference disassembler says the same about the field:
decoded from observed values only. So this is a THIRD hardware fact for the probe:
  c. the conversion honours round-to-nearest-even for float to unsigned.
Add to the probe of 34 a third compile: only the rounding changed (round removed, conversion in the new mode, max
and min kept). Inputs 0.5, 1.5, 2.5, 3.5 and layers - 0.5 decide it.

The switch (branch `claude/gpu-gap-layerlicm`, commit recorded in the message; `patches/ROUNDCONVERT-on-layerlicm-v2.patch`):
- `APPLE_AGX_ROUND_CONVERT=1` exactly, default off, a process switch outside the keep rule (it can only remove an
  instruction), back end only.
- Applies when the rounded value's only use is the conversion, directly or through one maximum with a constant
  zero whose only use is the conversion.
- C4 kernel, production shape (M): 24 round-to-even instructions -> 0; 24 conversions in round-to-nearest-even
  mode; instructions 3450 -> 3426; 207 / 512 / 0 unchanged. With LAYER-LICM also on: 3466 -> 3442, loop bodies as
  LAYER-LICM's (44.9).
- Sweep of the 82: one kernel changes (the C4 kernel: 3426 instructions, 23834 code bytes, hash 00b4f887).
- Tests: `tests/test_round_convert.py`, with the two others 12 of 12.
- It must not ship before fact c is established: if the hardware ignored the mode, layers with a fractional part
  of one half or more would select the layer below.

## 38. Render-command fields (item b): what the driver read gives and one check on our side (2026-12-04 19:06Z)

Apple's driver (macOS 27 build, CA for structure):
- The per-pass hardware values are 18 64-bit "render registers" kept in the framebuffer object and copied into
  the command at submission; two sets exist and the depth-store bit of the pass selects between them. The function
  that copies them only patches depth addresses for the case where a pass reads and writes depth through a bounce
  buffer.
- Store actions are finalised per pass from four attachment masks (stored, resolved, two more) with bit 8 = depth
  and bit 9 = stencil: an attachment whose store action is still "unknown" at the end is resolved there, and a
  depth or stencil resolve patches one register and sets one control bit. So on Apple what is stored at the end of a
  pass is exactly what the application's store actions ask for.
- The values themselves (the 18 registers) are built in the framebuffer constructor, 4208 lines, NOT read.
- Nothing in what I read is a driver-side trick for an ordinary depth + colour load.

Our side, one concrete difference this points to (R, our DDI):
- `DiscardResource` is an empty function with no receipt, and our DDI table has no render-pass begin / end entry.
  So we never drop a store: every attachment of every pass is written back at the end. Whether GravityMark's
  Direct3D path calls DiscardResource at all is not known - there is no receipt for it.
- Where a dropped store could matter in this frame (I): R5 loads depth and stores it again, and R7 then CLEARS
  depth, so R5's depth store is dead work; R7's own depth and stencil stores are dead if nothing samples them
  before the next frame's clear. A Metal port normally marks such attachments "don't care"; whether this one does
  is an application fact.
- Asahi has the mechanism (a resource invalidation that removes the store from the batch that would write it).
- Size: unknown, and probably small. R5's constant part is negative (23), which speaks against a large fixed
  store cost there; R7's 3D stage is already shorter than Apple's whole encoder.
- Cheapest next step: a receipt-only count of DiscardResource calls per frame with the resource's format and size.
  If it is zero the item is closed; if not, wiring it to the existing invalidation is a small change with a clear
  correctness rule (contents undefined by the API).

Item (b) is therefore NOT answered for the constants of R3 (+0.3 ms) and R7: the read found no driver-side
difference, only this possible application-declared one. R7's constant is its pre-3D phase (9.1), which the
barrier and overlap work addresses, not pass set-up.

## 39. Fender dynamic gating (item c): the kernel driver never calls the switch (2026-12-04 19:08Z)

Question: in which state does macOS leave the gating register (SGX + 0xd06030)?

Read in the J313 kernel driver, 15.7.8 (CA):
- Only two functions touch offset 0x6030 of the fender block: the "disable dynamic gating" one (sets bit 2) and
  the "enable" one. No other code in the listing names that offset.
- Each of the two is referenced by exactly one pointer in the whole kernel image: one slot of the fender
  controller's virtual table (slots 10 and 11). There is no direct call to either.
- Virtual calls in this image carry a per-slot 16-bit tag. The tags of these two slots (and of the four slots
  after them, among them the performance-state override) occur at NO call site in the AGX listing. The method
  is checked: nine of the ten other slots of the same table do have call sites with their tags.

Result: the kernel driver on this machine never switches dynamic gating on or off at run time. The register
keeps whatever the reset value, the boot chain or the GPU firmware gave it. So "macOS disables / enables gating
around work" is not a difference between the systems, and this is not a candidate for the gap.

Not verified: a caller in a kernel extension outside the AGX listing (none is expected to hold this object);
the register's actual value under macOS (needs a read on the machine in macOS, not requested).

## 40. Render registers, one pass over the constructor's register block: no differing field (2026-12-04 19:09Z)

Read (CA, Apple user driver, the part of the framebuffer constructor that fills the 18 registers):
- register 0: depth / stencil control flags. Two bits are set when the depth attachment has a compression
  (metadata) buffer, two more when the stencil attachment has one, on top of the load / store bits.
- register 1: (width - 1) and (height - 1) << 15.
- registers 2-5: depth and stencil addresses, each twice (load and store).
- registers 6-9: depth and stencil strides. Registers 10-13: the metadata addresses, twice each.
  Registers 14-17: metadata strides.
This is the same set Asahi's render command carries (depth / stencil base, stride, compression base and stride,
control word, pixel count) and that our command builder writes.

The one field that could have differed is compression, so I checked it on our side (M, texture receipts of the
EXP3086 GravityMark run, layout-facts byte): the 1280x720 depth target, the 4096x4096 two-layer depth target and
the 1280x720 colour targets are all created tiled AND losslessly compressed. Our passes therefore load and store
compressed attachments as Apple's do. Not compressed: a 2560x1440 sampled-only texture and the block-compressed
/ small textures, as expected.

Verdict for item (b): one full pass, no concrete differing field. Per the stop rule I end it here. What stays
open is only the application-declared part of sec 38 (dropped stores), which needs the DiscardResource receipt.
Not compared: the numeric value of our control word against Apple's flag bits (no receipt of it at hand).

## 41. C0 heavy kernels paired with Apple's: per-iteration bodies are at parity (2026-12-04 19:13Z)

Ours: host fixture on the PO1 standing source + VEC-LICM v2, defaults (M). Apple: the oracle listings (CA).
"Body" = instructions between a loop's head and its back jump, static count.

Pairing by signature (counts of opcode classes over the whole kernel):

| ours | Apple | what matches |
|---|---|---|
| traversal 97ae4b027aa43c6c (1118) | m183 (1096); sibling m185 (1188) | atomics 6/6, device stores 6/6, group barriers 2/2, rsqrt 3/3, rcp 2/2, shuffle 2/2, find-first-set 2/2, device loads 54/53, multiply-adds 273/263, one loop |
| a8260e4297efffb3 (777) | m207 / m203 (777 / 803) | one loop, device stores 10/9, atomics 3/3, multiply-adds outside the loop only |
| 6cf11e8ab1db88bf (780) | m208 / m196 (772 / 796) | same family, body 142 |
| de951f8f520e6881 (1188) | m205 (1187) | loop nest of the same shape (6 vs 5 loops), group atomics 6/6, stack use on both, device stores 10/9 |

CORRECTION to my earlier pairing: m211 / m205 are NOT the traversal kernel; they are the de951f8f family. With
that, "45 vs 14 threadgroup loads" is withdrawn: against the right counterpart it is 45 vs 43 inside the loop.

Per-iteration bodies, ours vs Apple:

| kernel | body | device loads | group loads | waits | moves + immediates | highest register |
|---|---|---|---|---|---|---|
| traversal | 561 vs 602 | 21 vs 18 | 45 vs 43 | 28 vs 16 | 52 vs 67 | r39 vs r50 |
| 97efffb3 | 144 vs 140 | 9 vs 8 | 2 vs 1 | 15 vs 12 | 22 vs 15 | r63 vs r58 |
| b1db88bf | 149 vs 142 | 11 vs 8 | 3 vs 0 | 17 vs 12 | 18 vs 15 | r55 vs r59 |
| de951f8f outer body | 850 vs 855 | 56 vs 55 | 25 vs 14 | 58 vs 34 | 65 vs 71 | r63 vs r74 |

Reading:
- After VEC-LICM the three heavy C0 kernels and de951f8f execute the same number of instructions per iteration as
  Apple's, within 5 %, and ours use no more registers (so no fewer threads in flight). The earlier "777 / 780 vs
  140" compared a whole kernel with a loop body; that comparison is withdrawn.
- So C0's proportional excess (about 8 %) is NOT explained by static instruction count of these kernels. What is
  left to compare is not a count: the static number of wait instructions (ours 1.3 to 1.7 times Apple's), i.e.
  where loads are issued relative to their use, the 128 launches themselves, and data-dependent trip counts.
  A static wait count is not an executed count: several of ours sit on alternative branches.
- One-time part of the traversal kernel: we store 79 words into group memory before the loop, Apple 27. Apple
  reads part of that state as bytes (three 8-bit components per load); ours as 32-bit words. Outside the loop,
  once per thread, so small.
- de951f8f: one launch per frame, C0 launch 117 of 128, directly after 97efffb3 (115) and b1db88bf (116).
  Traversal: launches 89-93.

Not done: the instruction-by-instruction diff of the bodies (next, by file reads); executed counts.

### 41a. Memory round trips per body (2026-12-04 19:13Z)

A "round trip" here = a group of device loads followed by the waits that collect them, counted statically over
the body (a run of adjacent waits counts once). Ours vs Apple (M / CA):

| body | device loads | waits | round trips | loads collected per wait |
|---|---|---|---|---|
| traversal | 21 vs 18 | 28 vs 16 | 12 vs 10 | ours 1 (two pairs); Apple 4 pairs and 2 triples |
| 97efffb3 | 9 vs 8 | 15 vs 12 | 7 vs 8 | 1 on both |
| b1db88bf | 11 vs 8 | 17 vs 12 | 8 vs 8 | 1 on both |
| de951f8f outer | 56 vs 55 | 58 vs 34 | 31 vs 26 | ours 1 (one pair, one of 6); Apple 19 pairs |
| de951f8f inner (147 / 157) | 9 vs 8 | 9 vs 5 | 6 vs 4 | - |

What differs concretely: Apple issues two or three loads on the SAME wait slot and collects them with one wait;
ours gives nearly every load its own wait. In the two iteration kernels this changes nothing (8 vs 8 round
trips). In the traversal kernel and de951f8f ours has about 20 % more static round trips (12 vs 10, 31 vs 26,
6 vs 4). Static only: which of them execute per iteration depends on the branches taken.

This is the one per-iteration difference found in C0's heavy kernels, and it is in the area the latency
schedule already works on. I do not claim a size for it.

## 42. C2's constant: Apple's threadgroup-size optimisation, what it computes, and why it does not act here (2026-12-04 19:16Z)

Read in Apple's user driver (CA for structure; the meaning of two per-program numbers is I):

- Direct dispatch. Before a launch the driver may ENLARGE the threadgroup (the local size) of a kernel. Loop:
  stop when the group has a multiple of 32 threads and at least ceil(T / L) threads; otherwise grow one axis of
  the local size (to the next step that makes the product a multiple of 32, or by the axis' lowest set bit),
  only if the grid has at least that many groups along the axis, only up to a per-program cap, and only if the
  fill ratio does not get worse. L is 96, or 16 in one mode. T and the cap are two numbers of the compiled
  program (I: its thread budget and its largest allowed group). The grown local size replaces the application's
  in the launch arguments; the kernel recovers the application's ids with precomputed divide constants.
- Indirect dispatch. The grid is not known on the CPU, so the same decision is made by a small DRIVER kernel on
  the GPU: per indirect dispatch it gets the application's argument-buffer address, the local size, the two
  program numbers and L, and writes 24 bytes that the real launch then reads instead of the application's
  buffer. Serial encoder: one driver-kernel launch plus barrier per indirect dispatch. Concurrent encoder: up to
  96 indirect dispatches are batched behind one driver-kernel launch.
- It is taken only if the program carries a flag (one byte of the compiled variant), no debug / capture mode is
  on, and two other program words are zero. Otherwise the indirect launch reads the application's buffer directly.
- If the local size product exceeds the pipeline's limit the dispatch is dropped.

Does it act on GravityMark? Local sizes of our kernels, from the captured shaders (M, fixture):

| job | launches | local sizes (launch counts) |
|---|---|---|
| C0 | 128 | 256x1x1: 65, 128x1x1: 16, 64x1x1: 10, 1x1x1: 8, 32x1x1: 3, 512x1x1: 3, 16x1x1: 1, 16x16x1: 1, 1024x1x1: 1, no capture: 20 |
| C2 | 38 | 256x1x1: 18, 128x1x1: 6, 64x1x1: 4, 1x1x1: 5 (each a direct launch of ONE group), 1024x1x1: 1, no capture: 4 |
| C4 | 1 | 8x8x1 (14400 groups) |
| C6 | 6 | 8x8x1: 3, 16x16x1: 2, 256x1x1: 1 |

Every local size but the single-thread ones is already a multiple of 32 and at least 64 threads, and the
single-thread kernels run one group, where the grid forbids growth. So under the rule as read the optimisation
changes NOTHING in this frame, provided T is at most 96 x 64 (I; T not identified). Most C2 kernels also use
group memory, which (I) excludes them from re-shaping anyway.

Answer: Apple does re-shape dispatch sizes, on the CPU for direct and on the GPU for indirect dispatch, and we
have no such path - but for GravityMark's local sizes it is a no-op, so it does not explain C2's +0.24 ms.
With 38 launches that constant is 6.3 us per launch; what remains is the per-launch cost itself (the barrier
question) - the same suspect as for C0's 128 launches.

What our side would log to close it without Apple: per C2 launch the grid actually dispatched (the existing
indirect-arguments receipt, for the 28 indirect ones), to see how many launch one group or zero groups; and the
launch-to-launch interval inside C2 from the existing timestamps. Not read: the driver kernel's own code; the
identity of T and of the cap; the "16" mode.

## 43. Traversal body, the concrete list; a wait after device stores that Apple does not take (2026-12-04 19:17Z)

Traversal loop, ours (561) vs Apple m183 (602), by class (M / CA):
multiply-adds 96 / 97, selects 67 / 73, multiplies 38 / 37, group loads 45 / 43, conditionals 38 / 37,
adds 31 / 27 - the arithmetic is the same shader. Apple spends MORE on 52 bit-ands, 45 immediates and 12 reads
of a special register (ours 6, 22, 0); ours spends more on moves (30 / 22) and else-branches (19 / 5).
Nothing here is ours to win.

Memory operations in the loop, in order:
- Both walk the same chain of dependent loads from the node buffer: ours 9 round trips for that section,
  Apple 8. Apple always uses ONE wait slot and puts 2-3 loads behind one wait; ours alternates two slots and
  emits both waits. Equivalent in round trips, 12 more wait instructions on our side.
- Device loads 21 / 18: the three extra ones are loads from a second buffer that Apple reaches through an
  address held in registers with a constant offset.
- Atomics: 6 / 6, each followed by its wait on both sides.
- Device stores: 6 / 6. OURS WAITS AFTER THEM (two stores groups, 3 wait instructions in the body).
  APPLE NEVER DOES: its stores are followed directly by the next operation on the same slot.

Checked over the whole oracle (CA, 201 Apple kernels): 1005 device stores; waits that collect only a store: 3.
Stores are otherwise collected only incidentally by a wait that also collects a load (130) or an atomic (45).
Ours (M): each of the four C0 kernels of sec 41 has exactly 3 waits whose only pending operation is a store,
and in the three loop kernels they sit inside the per-iteration body.

So Apple's compiler treats a device store as not needing a wait before its slot is reused or the block ends;
ours (the wait placement inherited from Asahi's compiler, our scripts add none) closes every store with a wait.
What that costs is a HARDWARE FACT I do not have: if a wait on a slot with a pending store blocks until the
store is acknowledged, we pay one store round trip per iteration that Apple does not; if it returns at once,
it costs one instruction. Candidate name: STORE-NOWAIT - drop a wait whose only pending operations are stores.
Correctness evidence is Apple's own code (1005 stores without one); the size needs a measurement.
Smallest check: one synthetic kernel, a loop of N iterations with one device store each, compiled with and
without the wait after the store, timed on hardware. Not written yet.

### 43a. Why the wait is there, and Apple's evidence that it is not needed (2026-12-04, before the 19:22Z stop)

Where ours comes from (R, the projected compiler's wait pass): the default pass gives every asynchronous
instruction a slot and DRAINS every slot with something pending at the end of each block. A device store has
no destination register, so nothing later in the block ever forces a wait for it; it is closed only by that
end-of-block drain. Two opt-in switches already exist in that pass (single slot; cross-block state without the
drain) - whether they were measured is the GPU line's knowledge, not mine.

Apple's code answers the two safety questions (CA, m183 loop):
- Are a store's source registers read later, so that they must stay untouched? No: directly after a four-word
  store Apple overwrites one of its source registers with an immediate, with no wait between; after another
  store it overwrites both the stored value's register and the index register before the next wait.
- Is the slot busy until the store completes? No: the next operation on the same slot follows without a wait.
So a device store consumes its operands when issued and needs no wait of its own.

STORE-NOWAIT, precise form: at the end-of-block drain, skip a slot whose pending operations are all device
stores (keep the drain for loads, atomics, texture operations; keep the barrier rule and the 8-pending limit).
Expected static effect on the four C0 kernels: 3 waits fewer each, in the per-iteration body of the three loop
kernels. Size on hardware: unknown, needs the measurement of sec 43.

### 43b. Scope over all 82 captured compute kernels (M, fixture, PO1 + VEC-LICM v2)

637 device stores; 309 waits whose only pending operation is a store, in 67 of the 82 kernels (2 to 4 in most,
26 / 26 / 36 in three). Apple, 201 kernels: 1005 stores, 3 such waits. Waits that collect loads: ours 1080 for
1264 loads (0.85 per load), Apple 1369 for 2260 loads (0.61 per load).

## 44. Apple's wait-slot rule, read from the listings (2026-12-04, during EXP3092, file reads only)

Read completely: the loop of m207 (140 instructions) and the load section of m183's loop. NOT read: m205, m208
(their counts are from the scripts of sec 41a only). Everything below is CA for the places named.

What Apple's code does:
1. Slot 0 is the default for every load, store and atomic. In m183's loop every operation is on slot 0.
2. Loads issued back to back whose first consumer is the same instruction (or the same following block) share
   the slot and get ONE wait (m183: pairs and triples of node loads; m207: none, its loads are a dependent chain).
3. Slot 1 is used when an operation has to be collected while an EARLIER operation on slot 0 is still pending and
   not yet needed. m207: a load is issued on slot 0; seven instructions later an atomic whose result is needed at
   once goes to slot 1 and is waited immediately; the load stays pending and is waited ten instructions later.
   Apple does not drain the pending load early to serve the atomic.
4. Where the wait sits: if the first consumer is in the same block, directly after the last load of the group
   (= directly before the consumer). If the first consumer is in a block entered by a conditional jump, the wait
   is the last instruction before that jump. Seen 8 times in the two loops, no counter-example.
5. Pending loads ARE carried across block edges: across a short if / pop pair (m207) and out of a conditional
   block into the block after its pop (m183). There is no drain at every block end.
6. Before the loop's back jump both loops have a wait on slot 0; in both an atomic is pending there, so
   whether a pending LOAD would be carried over the back edge cannot be decided from these two.
7. Eager waits: one case. m183 waits a triple of loads before the conditional jump into a block that at once
   issues three more independent loads and waits again; all six could have shared one wait. So Apple's waits follow
   block structure (rule 4), not a global minimum.
8. Stores never get a wait (sec 43). Atomics always do, also those with no result.

As an algorithm after register allocation, under our unchanged hazard rule (a wait before any read or overwrite
of a pending register, before barriers, at 8 pending):
- For each asynchronous operation with a destination compute its need point: the first instruction that our
  hazard rule would stop at for its registers, or the end of its block.
- Walk the block. An operation joins slot 0 if slot 0 is empty or every operation pending on it has the SAME
  need point; otherwise it takes slot 1 under the same test; if neither fits, wait the slot whose need point is
  nearer and reuse it.
- Emit one wait per slot at its need point. Stores take slot 0 and never create a need point (STORE-NOWAIT).
This is the GPU line's sketch with one sharpening: "same need point", not "before the same wait point" - Apple
does not let an early consumer drain a later-needed load (the known downside of the all-on-slot-0 mode).
Rules 4-5 (cross-block carrying) need the cross-block state that exists as an opt-in; the block-local form
above does not need it.

What it would produce (static):
- Traversal loop, counted by hand on the listing of sec 43: wait instructions 28 -> 21 (seven adjacent
  "wait a; wait b" pairs become one), -> 19 with STORE-NOWAIT (Apple 16). ROUND TRIPS STAY 12. Apple's 10 come
  from which loads are issued together (one more dependent single load on our side and the two extra loads
  from the second buffer), i.e. from load placement, not from slot assignment.
- de951f8f outer / inner: not derivable by hand; the script count follows at the next GAP OPEN. Expectation
  from the same reasoning: waits down, round trips unchanged (31 and 6).
So the slot rule is clear enough to write, but on its own it removes wait INSTRUCTIONS that already sit next to
each other; it does not remove a memory round trip. I expect its effect to be small. The round-trip difference
(12 vs 10, 31 vs 26) is a scheduling question: issuing independent loads together before the first wait.

Cannot be decided from listings: executed counts per iteration; what an adjacent second wait costs; whether a
pending load survives the back edge on Apple; the hardware cost of a wait behind a pending store.

## 45. STORE-NOWAIT safety cases from Apple's listings, state after file reads (2026-12-04, during EXP3092)

Settled (CA, m207 whole loop, m183 loop tail):
- More than 8 stores in a row: m207's loop issues TEN device stores back to back on slot 0 with no wait between
  them. So the 8-pending limit does not bind device stores inside a block on Apple (or the hardware limit is
  larger). Our 97efffb3 has the same ten stores; our overflow rule would put a wait before the ninth.
- Back edge: both loops end with a wait on slot 0 directly before the back jump (after the loop condition).
  In m207 the store branch and the atomic branch are alternatives, so on the store path that wait has only the
  ten stores pending. Apple therefore never carries stores over the back edge in these loops: at most one
  iteration's stores are pending. Confounded: the same wait also serves the atomic of the other branch, so
  "Apple drains stores per iteration on purpose" is I, not CA.
- Source registers and slot reuse after a store: sec 43a.
- Kernel end: m207 ends with pops and stop, no wait; nothing was pending there, so not informative.

NOT settled by reading (needs one script pass over the oracle at the next GAP OPEN):
- a store followed by a load from the same buffer with no wait between (no site in the two loops: their stores
  and loads use different buffers);
- a store pending at a threadgroup barrier;
- where Apple's 3 store-only waits are (my guess, I: loop-end waits like the one above).

Patch shape that follows from this (to write after the keep-rule review):
- value 1, conservative: at a block end do not drain a slot whose pending operations are all device stores;
  carry the pending-store count across blocks; drain before a loop back edge, at barriers, and when the count
  would pass 8. On the C0 loop kernels the back-edge drain coincides with a wait that is already there.
- value 2, Apple form: as value 1 but stores do not count toward 8 (ten in a row as in m207).
- device stores only; stack and image stores untouched; off = byte-identical.
Also to run first in that gap: the cross-block opt-in on 97efffb3 / b1db88bf / 97ae4b027aa43c6c, counting
store-only waits, to see whether the earlier neutral result ever applied to these kernels.

## 46. Gap 20:00Z: keep-rule commit checked; the cross-block switch already removes the store waits; Apple's store cases (2026-12-04 20:02Z)

Keep-rule commit c27577ede (GPU line, VEC before C-ROW), fixture built from my own worktree at that commit (M):
- Four arms over the 82 kernels: default, VEC killed, C-ROW killed, both killed. Default is never worse than a
  kill arm in instructions, threads, half-registers or spills: 0 of 82.
- VEC changes 12 kernels, equal entry by entry to the line's pin. de951f8f: 1187 / 8112 / d1eb9a93 by default
  and with C-ROW killed; 1212 with VEC killed. C-ROW changes 35 kernels.

The existing cross-block wait opt-in on the C0 kernels (M, same fixture, counts by my linear scan):

| kernel | stock: instrs / waits / store-only waits | cross-block opt-in | single-slot opt-in |
|---|---|---|---|
| 97efffb3 | 777 / 70 / 3 | 772 / 65 / 0 | 750 / 43 / 2 |
| b1db88bf | 780 / 74 / 3 | 774 / 68 / 0 | 761 / 55 / 2 |
| traversal 7aa43c6c | 1118 / 54 / 3 | 1111 / 47 / 1 | 1104 / 40 / 2 |
| de951f8f | 1187 / 85 / 3 | IDENTICAL BINARY (falls back) | 1159 / 57 / 2 |

So the cross-block opt-in DOES apply to the three loop kernels and removes their store-only waits; it does not
apply to de951f8f (its fixed point does not converge and the whole kernel falls back). Consequence: the
earlier hardware result of that opt-in (the line's ledger: correct, +0.08 %, noise, old stack, one run per
arm) already covered "no wait after stores" in the three kernels where C0's time is. STORE-NOWAIT is a subset
of it. That lowers what STORE-NOWAIT can be worth: I no longer expect it to own a visible part of C0.
The opt-in also drops waits of result-less atomics (3 -> 1); Apple keeps those.

Apple's store cases, linear scan over the 201 kernels (CA for the sites, "pending" is along listing order):
- stores pending on one slot between two waits: up to 26 (m197). The 8 limit does not bind stores.
- threadgroup barriers reached with a store pending and no wait before: 28 of 579 (first sites m038 +0x462,
  m042 +0x1de). Apple does not wait stores before a barrier.
- kernel end reached with a store pending: 133 of 297 stops. No wait before stop.
- load from the same buffer as a still-pending store, no wait between, same slot: 47 sites (m139: store at
  +0x2640, load at +0x269a, same uniform pair; m080 four times through the same register pair). Whether the
  addresses coincide is not visible.
- the store-only waits of sec 43 (5 by this scan): each directly follows a stack load, a group load or a
  texture sample - they are waits for THOSE operations, which my scan did not track. So Apple has no wait that
  exists for a device store.
Rule on Apple: a device store never causes a wait - not at a block end, a barrier, a later load of the same
buffer, the ninth store, or the end of the kernel.

## 47. STORE-NOWAIT written: Apple's form only (2026-12-04 20:09Z)

Branch `claude/gpu-gap-storenowait`, commit 5ddb85d8db0891b28384d9bcbabd9dccfbfa1b71, on the GPU line's c27577ede. Patch and sweep:
`patches/STORENOWAIT-on-c27577ede.patch`, `patches/STORENOWAIT-sweep-c27577ede.json`.

Switch: `APPLE_AGX_STORE_NOWAIT=2` exactly, default off, the stock wait pass only. A device store is not
counted as pending, so it causes no wait of its own (no block-end drain, no overflow wait, no barrier wait for
it). The slot choice stays the stock one - a slot holding stores stays taken until its next wait. Loads,
atomics, texture, stack and image operations are untouched.

Offline result over the 82 compute kernels (M, fixture):
- unset, and the values 0 / 1 / 3 / 22 / on: byte-identical to c27577ede, 82 of 82;
- on: 67 kernels change, none gains an instruction, a half-register or a spill or loses a thread; every
  removed instruction is a wait: waits 1606 -> 1295, instructions 35767 -> 35456; waits whose only pending
  operation is a store 309 -> 4 (linear scan; the 4 left belong to operations the scan does not track);
- C0 loop kernels: 97efffb3 777 -> 774, b1db88bf 780 -> 777, traversal 1118 -> 1115, store waits 3 -> 0 each;
  de951f8f 1187 -> 1184;
- most stores pending on one slot between two waits, listing order: 23 (Apple's own maximum: 26).
Test `tests/test_store_nowait.py` (3 tests: off is the default compile; the loop kernels lose exactly their
three store waits and nothing else; the 82-kernel set against `tests/data/store_nowait_fnv.json`). Run together
with the existing single-slot, cross-block, VEC and C-ROW suites: 19 tests, OK.

Value 1 (a form that keeps the 8-pending bound for stores) is NOT in the patch. Two block-local attempts - a
count carried across blocks with no wait credited, and a drain once per loop iteration - made 8 to 9 kernels
worse and removed fewer waits (1606 -> about 1470). A sound bound needs cross-block dataflow, which is what the
existing cross-block opt-in already is. So the bounded arm of an experiment is that opt-in, not a new value.

Standing of this candidate: a subset of the cross-block opt-in, whose one old measurement was neutral (sec 46).
I do not expect a visible gain. It is worth a hardware arm only together with a fresh measurement of that
opt-in on the current stack. Not done: full host suite, fragment shaders, CHANGES row, any hardware run. The
hardware fact it rests on (a store needs no wait, more than 8 may be pending) is Apple's code, not our bench.

## 48. Start stall, independent pass from the EXP3086 receipts (2026-12-04 20:14Z)

Sources: user-mode receipt logs of the traced runs p1 and p2, frame times of the untraced FULL run f1, the pool
source (`render-admission/src/pool_windows.c`), the upload path (`mesa/winsys/agx_d3d12_windows.cpp`). The old
notes were read AFTER the timeline was built. M = from these logs, R = read in source, I = inferred.

### Size
FULL f1 (M): frame 2 takes 2.897 s, frame 3 0.824 s, together 3.72 s; macOS 0.234 s. At about 53 frames per
second that is the 185 points. Traced runs are 0.3-0.5 s longer (p1 3.327 + 0.868, p2 3.071 + 0.905).

### Timeline of the two frames (M, p1; p2 in brackets). Everything is on ONE thread, the application's render thread: every one of the 13,324 receipts in the window carries the same thread id.

Frame 2 (3.327 s [3.071]):
| part | seconds | what it is |
|---|---|---|
| physical allocation for 32 [30] new buffers, 571 [566] MiB | 1.555 [1.373] | kernel driver takes pages from Windows; 2.72 ms per MiB |
| GPU address binding of the same buffers | 0.617 [0.619] | of it 0.306 [0.314] is waiting for the paging fence at creation (11 waits of 10-88 ms), 0.138 before the map call |
| one scene set-up call for the 1280x720 scene | 0.412 [0.455] | a single driver escape |
| texture level uploads, 334 levels, 25 [20] MiB | 0.108 | CPU path, see below |
| everything else | 0.64 | about 7,700 small calls: 5,900 copy records 0.14, resource bookkeeping 0.14, five C++ exceptions 0.06, the rest below 0.03 each |

Frame 3 (0.868 s [0.905]):
| part | seconds |
|---|---|
| texture level uploads, 1178 levels, 95 [100] MiB | 0.410 |
| 4 buffers, 33 MiB: allocation + binding | 0.115 |
| second scene set-up (128x128) | 0.036 |
| everything else | 0.31 |

So the "1.3 s unexplained" beside allocation and binding is: scene set-up 0.41, texture uploads 0.11 + 0.41,
and about 0.6 + 0.3 s of many small calls. No shader or pipeline compile of any size falls in the window
(5 records, under 0.06 s together). Kernel versus user split inside each part is not in these logs.

### Why allocation is slow exactly here (M, whole launch of p1)
| launch time | buffers | MiB | allocation | ms per MiB |
|---|---|---|---|---|
| 0 - 4.4 s | 25 | 1486 | 0.27 s | 0.18 |
| 4.4 - 8.6 s | 8 | 656 | 0.80 s | 1.22 |
| stall frame 2 | 32 | 571 | 1.56 s | 2.72 |
| after | 26 | 50 | 0.07 s | - |
The first 1.5 GiB of a launch cost 0.18 ms per MiB, which is little more than zeroing. After that the price
is 7 to 15 times higher. The stall's buffers are simply the ones created after the cheap 1.5 GiB are gone.
A launch creates 2.8 GiB in 92 buffers. Whether it releases any before the stall is NOT visible here: the user-mode
log has no release receipt. The old pool study (slabs held 1516..1556 through a run) says it keeps them.

Source of the two prices (R): a 2 MiB slab is first asked from Windows as one large page from its ready
cache (fails when that cache is empty), otherwise as 32 separate 64 KiB aligned contiguous chunks, each a
separate contiguous-memory search inside Windows. The old probe put that at about 175 us per chunk, which is
the 2.7 ms per MiB seen here. Zeroing is 0.2 ms per MiB and is not the owner.

### What the hardware needs, and what we ask for (R / I)
- The GPU page is 16 KiB. A GPU page must be four guest 4 KiB pages that are adjacent and 16 KiB aligned in
  real memory. That is the whole hardware requirement (I from the page size; I did not find a 4 KiB mode).
- We ask Windows for 64 KiB aligned 64 KiB chunks, 32 per slab, with "contiguous chunks required". The 64 KiB
  is our granule, not the GPU's. With "required" the cost is per chunk, so 16 KiB chunks would cost four times
  more, not less; the old 256 KiB rung cost twice as much at launch scale. The path "do not require, take
  what is naturally aligned at 16 KiB" was probed once, 8 calls, and judged at 64 KiB acceptance only.
- Slabs go back to Windows 2 s after the last reservation; at most 64 slabs (128 MiB) are kept. Both are
  compile-time constants, there is no registry value for them.

### macOS in its 0.234 s
Not read in the driver in this pass. What is certain (platform fact): macOS on this machine runs 16 KiB
pages, the GPU page size, so every free page is a GPU page and there is no contiguity search at all - the
slow path we pay does not exist there. Inferred, not verified: buffer memory is zero-filled on first use
rather than at creation, and a buffer-to-texture upload is a GPU copy with no CPU pass over the texels.
What would settle the last two: the allocation path in the kernel driver (resource creation and its
"prepare" at first use) and the blit encoder's buffer-to-texture path in the user driver.

### Texture uploads (M / R)
120 MiB of texture levels are uploaded in the two frames at 230 MiB per second: a 1024x1024 level takes
4.3 ms. Per level the CPU copies the source out of the mapped upload buffer, re-arranges it into the GPU's
tiled layout, copies the result into a ring buffer, and only then issues a GPU copy. Three passes over the
data, 0.52 s of the stall, about 27 points. This path was already tuned once (the staging copy).

### Which parts are ours to change, by size
1. Allocation, 1.4-1.6 s (about 75-80 points). The price is Windows' per-chunk search once its large-page
   cache is empty. Parked with data: conversion, reuse direction, deferred backing, allocate-ahead, prefill,
   chunk ladder. Not in that list as far as I can read:
   a. RETENTION: keep the slabs of the last launch for minutes instead of 2 s (bounded, dropped at Windows'
      low-memory signal as today). The next launch then needs no Windows call for them.
   b. a standing reserve taken at driver start, when large pages are plentiful, for the first launch.
   c. memory that never belongs to Windows (kept by the hypervisor, contiguous by construction).
2. Texture uploads, 0.52 s (about 27 points): fewer CPU passes, or a GPU-side re-arrangement.
3. Scene set-up, 0.41-0.45 s (about 22 points): one call; its inside is not in these logs.
4. Paging-fence waits at creation, 0.31 s (about 16 points): the Windows contract asks for the fence only
   before the first submission that uses the buffer (old note S3; its status is not known to me).
5. Small calls, about 0.9 s over both frames: no single owner in the receipts.

### Cheapest single experiment
RETENTION, because it tests the largest part with the smallest change and a sharp prediction.
- Change: two registry values in the kernel driver for the two constants (slabs kept, release delay);
  defaults unchanged. Treatment: keep up to 1600 slabs for 120 s.
- Kit, one boot: launch 1 (control, cold pool), then launch 2 inside the delay (treatment), then launch 3
  after the delay expired (control again). Same traced build for all three.
- Prediction for launch 2: allocation inside frame 2 falls from about 1.4-1.6 s to at most 0.25 s (zeroing
  only: 571 MiB x 0.2 ms), frame 2 falls by at least 1.1 s, no Windows slab call during the launch.
- KEEP if allocation in frame 2 is at most 0.4 s and frame 2 is at least 1.0 s shorter than both controls.
  DROP if allocation stays above 0.8 s (then the price is not the Windows call but something retained slabs
  also pay, and the whole "pool" reading of the stall is wrong).
- What it does not answer: the first launch after boot (needs b or c), and memory pressure behaviour.

### 48a. Two follow-ups: the scene set-up call, and macOS' memory path (2026-12-04 20:16Z)

Scene set-up call, 0.41-0.45 s (R, kernel driver source): the call grows the per-process tile buffer window
toward its target in blocks of 128 KiB. Each block leases two 64 KiB granules from the same pool and is
mapped on its own. The old record for this frame is a growth from 32 to 1043 blocks, i.e. about 126 MiB; that
count is not in today's logs. If it still holds, 0.41 s is about 3.2 ms per MiB - the same price as the
buffer allocation of the stall. So this part is very likely (I) the pool's slow path a second time, and the
allocation-related share of frame 2 is about 2.0 s, not 1.6 s. A retention run would show it: the scene
call should fall together with the buffer allocation.

macOS (R, IOGPU family code of the J313 kernel, symbols and one function read):
- Resource memory is created by a "system memory with options" constructor that builds ordinary kernel
  buffer memory descriptors (pieces of at most 1 GiB); it adds one option bit (thread safety) to options the
  caller passes. No contiguity request appears in it.
- The family has separate "wire" / "unwire" methods for system memory and group memory, a scheduler method
  "free to wire system memory", wired-memory accounting, and "prepare memory" (quick and slow variants) on the
  memory object and on the command descriptor.
- Reading (I, from that structure, not traced end to end): memory is created unwired and is wired when a
  command first uses it, in 16 KiB system pages that are GPU pages as they are. Creation of 612 MiB is then
  bookkeeping; the cost moves to first use and is spread over the frames that touch the buffers.
- Not read: the option bits the AGX driver passes (pageable / purgeable), where zero-fill happens, the
  buffer-to-texture path.

Consequence for us: the structural difference is the page size, as recorded before. What macOS' design adds
is WHEN the cost is paid: at first use, per page touched. Our equivalent would be backing a buffer's pages at
first use instead of at creation. CORRECTION (20:22Z): I first wrote here that the note of 2026-11-11 closed
"deferred backing" because "only 262 MiB of 550 MiB are never referenced". That misread it: 262 MiB is the
never-referenced part of the WHOLE launch (2756 MiB reserved), and 550 MiB was the threshold of the rule.
Whether later backing helps the two scored frames is answered with data in sec 49 (e): it does not.

## 49. Allocation part of the start stall as a production design (2026-12-04 20:20Z)

Read first (state file and ledger digests of 2026-11-10 / 11): the six parked variants and one declined idea.
| variant | what was run | verdict on record |
|---|---|---|
| cache-attribute conversion | probe, cached vs write-combined arms | not the cost (ratio 1.00) |
| reuse direction (Windows hands the same pages back) | same probe | not the cost |
| deferred backing | census of never-referenced bytes: 262 of 550 MiB | closed |
| allocate-ahead on a thread | = prefill, see next row | "not a free branch" |
| prefill (background worker) | three hardware runs; last one: allocation 3.23 -> 2.08 s, bind paging 2.24 -> 3.54 s, stall 8.29 -> 8.15 s | work moved, did not shrink |
| chunk ladder (256 KiB chunks) | one boot: 13.25 ms per slab against 5.6-6.4 | rejected |
| larger permanent cache | never run; declined: helps a relaunch only, holds gigabytes idle | - |
Kernel reading on record: with "contiguous chunks required" Windows runs one contiguous search PER CHUNK and one
whole-TLB invalidation broadcast per chunk; without "required" it converts once per call.

Cost model from sec 48 (M): 0.18 ms per MiB while Windows has ready 2 MiB pages (about 1.5 GiB per launch),
then 1.2 to 2.7 ms per MiB. A launch needs 2.8 GiB. Frame 2 of the FULL run is 2.90 s; its allocation is about
1.4 s, plus the scene call 0.41 s if that is slab-bound (sec 51).

All four options are owned by the kernel driver's pool. Common invariants: a granule handed out is four
adjacent, 16 KiB aligned guest pages below the hypervisor's physical limit, zeroed before it reaches user mode;
growth stops and memory is returned at Windows' low-memory signal as today; no path may hold the pool lock
across a Windows allocation on behalf of another process' paging.

(a) Boot-time reserve: take N MiB of 2 MiB slabs shortly after start, hold them, return under pressure.
- What Windows offers: the MDL allocator with the "ready large pages only" flag (what our fast path uses;
  25 us per slab); the contiguous-memory allocators (one search per block; the record has one 1 GiB block
  granted in 374 ms on some boots and refused on others); the low / high memory condition events we already
  use. Other integrated-graphics drivers do not do this: either Windows' video memory manager allocates
  ordinary 4 KiB pages for them, or the firmware reserves memory before Windows starts and the driver reports
  it as dedicated memory. The second form is the recognised one for memory Windows never owns. (General
  knowledge of the driver model, not re-read in the WDK today.)
- The open fact that decides (a): a launch finds only about 1.5 GiB of ready large pages. If we take them at
  boot, does Windows produce more by the time an application starts? If yes, a reserve of 1.3 GiB covers the
  expensive part of the first launch. If no, a boot reserve only moves which 1.5 GiB are cheap, and the rest
  would have to be built by the slow path while idle (about 3.6 s of processor time once, and 1.3 GiB held).
- Failure / pressure: reserve is a cache, never a promise; dropped whole at the low-memory signal.
- Smallest experiment: registry value "reserve slabs" (default 0). One boot with 650 slabs taken 30 s after
  start with the ready-large-page flag only. Read at the first launch: slabs served fast / chunked.
  Prediction if Windows refills: chunked slabs of the launch 690 -> under 100, frame 2 allocation 1.4 -> at
  most 0.3 s, frame 2 about 2.9 -> 1.8 s or less. If it does not refill: all numbers unchanged, and (a) is
  closed in this form.

(b) Background pre-grow (a worker keeps free slabs ahead of demand).
- This is the prefill. It ran on hardware three times, the last time with the paging worker on its own queue:
  the allocation left the render thread and the paging worker became slower by about the same amount. The
  recorded mechanism (hypothesis there) fits the kernel reading: 32 broadcast TLB invalidations per slab hit
  every other thread while the load runs.
- So the search cannot be hidden behind the application's load phase on this guest: it taxes the load itself.
  Prediction for another plain run: frame 2 within 0.2 s of today. No experiment proposed.
- It becomes new only (1) while no client is rendering (that is (a) built by the slow path), or (2) after the
  per-slab price is made small by (c).

(c) Relaxed contiguity: ask without "required", keep what is naturally aligned.
- The old probe arm of this kind cost 440 us per 2 MiB (0.22 ms per MiB, zeroing included) and found NO usable
  granule - but it tested 64 KiB granules in the ORDER of the page list. The hardware needs 16 KiB groups, and
  the order of the list does not matter: the pool can sort the page numbers and take every complete aligned
  group of four as a granule.
- Yield: unknown, and I will not guess a number. For it: 64 KiB aligned free runs are plentiful at that point
  (the slow path finds 32 per slab, 22,000 per launch). Against it: an unconstrained request is served from
  Windows' free lists in their own order, which for recently freed pages is scattered.
- Misaligned remainder: an MDL cannot be freed in part. Either the whole MDL is freed when the yield is under
  a threshold (and the slab falls back to today's path), or the remainder stays allocated but unused and is
  charged to the pool's budget. With yield y the price is 0.22 / y ms per usable MiB and (1 - y) of the memory
  is waste.
- Cost in the driver: the granule becomes 16 KiB (four times the bookkeeping and mapping entries; binding
  cost per MiB may rise) or stays 64 KiB with set-based acceptance at a lower yield.
- Smallest experiment (receipt only, no behaviour change, the old probe's slot): at the first slab that falls
  to the chunked path, allocate 8 x 2 MiB (i) with no contiguity flag and (ii) with "prefer contiguous"; sort
  the page numbers; report complete aligned groups at 16 KiB and at 64 KiB, and the time; free.
  Rule: 16 KiB yield at least 0.8 at no more than 0.5 ms per MiB -> worth building; then frame 2 allocation
  1.4 -> at most 0.4 s. Yield under 0.5 -> (c) is closed.

(d) Retention constants as registry values.
- Helps a relaunch only; as a product default it is the declined "larger permanent cache".
- As an experiment it is the cheapest check of the model itself and of the scene call (sec 48, 51):
  second launch inside the delay, frame 2 allocation at most 0.25 s.

(e) Deferred wiring, as macOS does: create a buffer unbacked, back it when a command first names it.
- The GPU cannot fault a page in, so "first use" means the whole buffer before the first submission that
  names it - not page by page as on macOS.
- Data (M, the old first-reference census launch, re-read from its log): 40 new buffers, 631 MiB, are born in
  the stall gap of that launch. 572 MiB of them (91 %) are named by a GPU batch INSIDE the same gap, 28 MiB
  within the next second, 31 MiB never. Largest: two 129 MiB buffers, first named 1.2 and 2.2 s after birth,
  both still inside the gap.
- So deferred wiring would move 28 MiB by one frame and save 31 MiB: about 0.1 s of frame 2 at today's price.
  It does not help the stall. What my sec 48a point 3 implied is settled: the pages are needed in frames 2-3.
- Its real value is elsewhere: memory never named over a whole launch (290 MiB in that census, 9 %) would
  never be backed. That is a memory saving, not a score item. No experiment proposed for the stall.

Outside the pool, for the owner's decision rather than an experiment: memory reserved by the boot chain before
Windows starts (contiguous by construction, no search ever, reported as dedicated memory). It costs that much
RAM for everything else, permanently; 1.3 GiB would cover exactly the part of a launch that is expensive today.

Order I recommend: the (c) probe first - it is pure measurement and the only option that could remove the
price at its source without holding memory. Then the (a) refill check. (d) only if a model check is wanted.
macOS informs none of them further: it has no search to avoid (sec 48a).

## 50. Texture uploads: where the passes come from, and what Asahi does

Ours (R, `level_upload` in the user driver), per level:
1. copy the level out of the application's mapped upload buffer into a heap buffer. That mapping is
   write-combined, so this is an uncached read. The copy was added because re-arranging straight from the mapping
   did scattered uncached reads.
2. re-arrange the texels into the GPU's tiled layout, heap to heap.
3. copy the tiled level into the level ring, a CPU-visible GPU buffer (write-combined, sequential).
4. GPU copy from the ring into the texture.
At 4.3 ms for a 1 MiB level, steps 2 and 3 cannot be the bulk (cached passes over 1 MiB take a fraction of a
millisecond on this CPU). The uncached read of step 1 is the likely owner (I; not timed per step).

Asahi (R, local Mesa and kernel sources):
- OpenGL driver: the application writes into a malloc'ed staging area; at unmap ONE pass re-arranges it straight
  into the texture's own CPU mapping. No ring, no GPU copy. If the texture is busy it uses a staging texture
  and a GPU blit instead.
- Vulkan driver: buffer-to-image copies are done on the GPU (a meta copy that reads the buffer through a linear
  view), no CPU pass at all.
- Kernel driver: buffers are mapped write-combined by default and CACHED when user space asks for a
  "writeback" buffer; the Vulkan driver asks for that for host-cached memory types, query pools and scratch.
  So cached CPU mappings of GPU buffers are in normal use on this hardware.

Smallest change that removes a pass, in order of expected effect:
- give buffers the CPU reads (upload sources read by us, readback heaps) a cached mapping, as Asahi does for
  writeback buffers; step 1 then disappears. This touches the pool's cache-type rule (every page is allocated
  write-combined today), so it is not small in the kernel driver.
- or keep the mappings and move the re-arrangement to the GPU for uploads (the Vulkan driver's way): steps 1-3
  disappear, one GPU job per batch of levels.
- cheapest code change, smallest effect: re-arrange from the heap copy directly into the ring (drop step 3).
Before any of them, one receipt-only timing of steps 1 / 2 / 3 for the 1 MiB levels decides which.
Prediction: step 1 is at least 70 % of the 4.3 ms.

## 51. Scene set-up call: what it does

(R) One call grows the process' tile buffer window by a step of 128 KiB blocks. Per block: two pool leases (each
takes and releases the pool lock; a lease can make the pool fetch a new slab from Windows; a slot that is not
known clean is mapped and zeroed), then eight page-table updates, one per 16 KiB page. With the recorded growth
of about 1011 blocks that is about 2000 leases and 8100 single-page updates in 0.41 s.
Two candidate owners, not separable from the user-mode log: (i) about 63 new slabs on the slow path, 0.35 s at
5.5 ms each; (ii) 8100 page updates if each is its own call into the hypervisor - 0.41 s would be 50 us each.
The retention run separates them: (i) vanishes with retained slabs, (ii) does not. The kernel driver's own
counters (slab time, lease zeroing, mapped pages) before and after the frame would too, without any change.

### 49a. Reconciled with the GPU line's history digest (2026-12-04, time = commit time)

The line's list of the six closed variants matches the table of sec 49. Three points it adds:
- The parking rule of the slab part: it reopens only on "a new primary-source fact about how Windows serves
  chunk requests, not by another size or flag trial". Measured against that rule, my option (c) is partly a
  flag trial. What is new in it is not a Windows fact but ours: the old arm without "required" was judged by an
  acceptance test stricter than the hardware (64 KiB groups, in list order) - the hardware needs 16 KiB groups
  in any order. The architect decides whether that passes the rule; I state it so it is not slipped past it.
  Option (a)'s question (does Windows refill its ready large pages once we hold them) IS a fact about how
  Windows serves the request, and is unmeasured.
- Chunk size below 64 KiB with "required": the line found no such run; the state file cites one early
  experiment (16 KiB chunks cost the same per chunk) as a study reading that was not re-read. Either way
  "required" at 16 KiB is not what (c) proposes.
- For the scene call (sec 51): the line's record has two hypervisor calls per 16 KiB page on the binding path
  and a backlogged item to make it one call per run. That supports candidate (ii) there (8100 pages, two calls
  each) as a real possibility next to the slab candidate. The paging-fence item (move the wait to first
  submit) was never started; its bound on record is about +0.3 % of the score.

## 52. Start-stall patches P1-P4 and KIT-STALL (2026-12-04 20:31Z)

Branch `claude/gpu-gap-stall`, on 63c93bcff, four commits, one file of patches:
`patches/STALL-P1-P4a-on-63c93bcff.patch`. None changes behaviour at defaults. Not compiled with MSVC (none
here): the code keeps to constructs the same files already use; the builder gate is the first compile.

| patch | commit | switch | files |
|---|---|---|---|
| P1 probe v2 | d7c9999b7 | existing `Wom1PoolAllocProbe`=1 | render_pool_demand.h, render_pool_probe.h/.c, pool_windows.c, receipts.c (comment), agx_pool_alloc_probe.py, tests |
| P3 retention | 996968480 | `Wom1PoolCacheSlabs`, `Wom1PoolCacheHoldMs` | pool_windows.c, pool_headroom_test.c, test |
| P2 boot reserve | 0fced2703 | `Wom1PoolReserveSlabs`, `Wom1PoolReserveDelayS` | pool_windows.c, pool_headroom_test.c (stub), test |
| P4a upload timing | 6b838fa06 | none (trace receipt) | agx_d3d12_windows.cpp, test |

P1 - relaxed-contiguity probe.
- What: the existing one-shot allocation probe gets two arms that ask Windows for no chunks (no contiguity flag;
  "prefer contiguous" again) and, for EVERY arm, two new numbers per MDL: complete aligned groups of four frames
  (16 KiB) and of sixteen (64 KiB) found in any order. Receipt version 2, 14 arms x 11 fields, 1296 bytes.
  The decoder prints `POOL_PROBE_YIELD` lines with yield and ms per MiB.
- Context: as the old probe - called from the slab constructor with the pool fast mutex held (APC level) at the
  first slab that fell to the chunked path; the allocator and the free call are legal there (they allow
  dispatch level). The new work is a heap sort of 512 numbers per MDL in the probe's own heap buffer: no
  allocation, no recursion, nothing mapped. The probe now makes 112 allocations of 2 MiB under the lock, about
  a second, once, only in a boot armed for it.
- Failure paths: a refused or short MDL counts in Calls and the times only; the receipt is still written.
- Pure logic and its test: `AdmissionPoolSortFrames` / `AdmissionPoolCountGroups`, host test RED (link error)
  then GREEN: groups found in scattered order; a 2 MiB run listed backwards gives 128 / 32 where the in-order
  test gives none; one missing frame loses exactly its 16 KiB and its 64 KiB group; bad input gives 0.
- Feeds: option (c). Rule as fixed: 16 KiB yield >= 0.8 at <= 0.5 ms per MiB -> build; < 0.5 -> closed.

P3 - retention as registry values.
- What: empty slabs kept (default 64, 1..4096) and how long an unused cache is held (default 2000 ms, up to
  600 s). Read once at pool start (passive level). The idle drop and the spare limit use the two values.
- Unchanged: the early reclaim when the high-memory signal clears and every low-memory rule, so a held cache
  still goes under pressure.
- Test: source test (defaults are today's constants, clamps, the values are the ones used); the existing pool
  harness gained a case - with a five times longer hold the idle cache survives the old delay and is dropped at
  the new one. 13 pool tests OK.
- Feeds: option (d), the model check: second launch inside the hold, frame 2 allocation at most 0.25 s, and
  the scene call falls with it if it is slab-bound.

P2 - boot reserve.
- What: once per boot, `ReserveDelayS` (default 30) after pool start, take up to `ReserveSlabs` (default 0 =
  off, at most 2048) slabs with the FIRST slab attempt only: ready large pages, about 25 us each, never the
  chunked search, never large-page construction. They join the cache as empty spares.
- Context: the pool's existing periodic work item (passive level, delayed work queue). Windows is called
  without the pool lock, as the prefill does; the lock is taken only to decide once, to adopt and to account.
  The item is inside the work-pending count, so pool stop drains it.
- Failure paths: a refused page ends the reserve; so do the low-memory signal, pool stop and a full cache.
  Nothing is an error. Adoption obeys the spare limit, so the reserve needs P3's cache size at least as large;
  the cache ages from the end of the reserve, so P3's hold must cover the time until the launch.
- Receipt: no new fields. In the existing pool receipt: slabs adopted (the prefill counter, otherwise 0 with
  the prefill off), time (prefill time), and one more fast miss if a ready large page was refused.
  The refill question is answered by the same receipt's fast / chunked slab counters over the next launch.
- Test: source test (off by default, one attempt, Windows call outside the lock, low-memory and stop checks,
  cache ageing reset); the production slab still makes both attempts.
- Not verified: that the periodic work item runs in an idle boot before any pool activity. It is armed on
  pool unlock; the desktop compositor's allocations should arm it. The kit reads the adopted count BEFORE
  launch 1; zero there means the trigger did not fire and the arm is void.
- Feeds: option (a). Prediction if Windows refills its ready pages: chunked slabs of launch 1 from about 690
  to under 100, frame 2 allocation 1.4 -> at most 0.3 s.

P4a - upload step timing (user driver).
- What: `measure-d3d12-level-upload-time {size, KiB, us copy-out, us re-arrangement, us ring copy}` for levels
  of at least 256 KiB, next to the existing row. Four counter reads per level. The drain of a full ring lies
  between two timing points and is in none of the three.
- Feeds: sec 50. Prediction: copy-out is at least 70 % of the 4.3 ms per 1 MiB level.

P4b - the scene call's two owners: NO new code. A per-call split needs two more numbers in the per-process
receipt (its tile-buffer tail is four full words), i.e. a layout change with a test shim and decoders I cannot
see from here; I do not make that blind. The kit separates the owners with what exists: scene call time (user
receipt), blocks grown (per-process receipt), pool slab counters and lease zeroing (pool receipt), mapped pages
(private statistics), each read before and after a launch - and launch 2 runs with no slow-path slab at all.

KIT-STALL - one boot, three GravityMark launches, traced build.
Registry for the boot: `Wom1PoolAllocProbe`=1, `Wom1PoolCacheSlabs`=1600, `Wom1PoolCacheHoldMs`=300000.
(`Wom1PoolReserveSlabs` stays 0 in this kit: a reserve taken at boot would change what launch 1 finds and
spoil both the probe and the control. The reserve gets its own boot, KIT-STALL-R, same reads, with
`Wom1PoolReserveSlabs`=650.)
- Before launch 1: pool receipt (slabs held, adopted, fast misses, chunked), probe value absent.
- Launch 1 = control and P1: cold pool. Reads: frame times (frames 2, 3); per frame-2 window from the trace:
  buffer allocation and binding sums, paging waits, scene call, upload-time rows; after exit: pool receipt,
  the probe receipt decoded (`POOL_PROBE_YIELD` for arms 12, 13, 9), per-process receipt.
  Caveat to state in the BEFORE: the probe fires at the first chunked slab of launch 1 and holds the pool lock
  for about a second; that second lands in launch 1's load phase (first chunked slab comes at about 1.5 GiB,
  before the benchmark starts), not in frame 2 - check that the probe's trigger count is below the stall's.
- Launch 2 = retention, started within 300 s of launch 1's exit. Same reads. Predictions: no chunked slab in
  the launch; frame 2 allocation at most 0.25 s (KEEP at <= 0.4 s and frame 2 at least 1.0 s shorter than
  launch 1; DROP above 0.8 s); scene call: falls below 0.1 s if slab-bound, stays near 0.4 s if it is the
  page updates.
- Wait until the hold has expired (pool receipt shows the cache dropped), then launch 3 = second control.
  Frame 2 within the control band of launch 1.
- Validity: high-memory signal set throughout (else the early reclaim drops the cache and launch 2 is void:
  visible as a cache drop in the pool receipt between launches 1 and 2).

## 53. CPU mappings of GPU buffers: our rule, Asahi's "writeback" class, what could be cached (design text, 2026-12-04 20:32Z)

Our rule as it stands (R, kernel and user driver source):
- Every page of the pool is allocated from Windows as write-combined, the kernel's own view of it is
  write-combined, and the user-mode view of the pool window is mapped write-combined. A CPU-visible allocation
  is reported to Windows with the default (write-combined) mapping, with the recorded reason "mostly CPU
  write-only; never Cached for write-only" (an early experiment's comment).
- Windows ties the cache type of a mapping to the cache type the pages were allocated with, so the choice is
  made per slab at allocation time, not per view.
- Where reads or scattered writes through such a view hurt, the code works AROUND the view instead of changing
  it: batch pools and the encoder are recorded into an ordinary cached "shadow" and copied into the buffer just
  before submission (recorded reason: single scalar stores into the write-combined view were about 65 times
  slower than into cached memory for an emulated client); the level upload copies its source out first
  (sec 50); the overlay path reads its source in one wide pass. Firmware-shared memory mapped this way could
  not even take an atomic increment.
- So the rule is "write-combined everywhere, plus a private cached copy wherever the CPU reads or writes in
  small pieces". Each copy is one more pass over the data.

Asahi's classes (R, local kernel and Mesa sources):
- Kernel-owned objects: cached. User objects: write-combined by default, CACHED when created with the
  "writeback" flag.
- Who asks for writeback: the Vulkan driver for memory types the application may read back (host-cached),
  for query pools and events (the GPU writes, the CPU reads), the shared scratch and debug-print buffers.
  The OpenGL driver never asks; it reads textures back through its own detile-to-malloc path.
- So on this hardware the GPU writing into, and reading from, memory the CPU maps cached is ordinary
  practice, with no flush call around it in what I read. That the CPU's caches and the GPU see the same
  memory without explicit flushing is therefore very likely (I; not a statement I found written down).

Which of our buffer classes could be cached without breaking what the GPU sees:
- The ordering rule to keep: data the CPU wrote must be in memory before the submission that reads it, and
  data the GPU wrote must be what the CPU reads after the completion it waited for. With a write-combined view
  the first needs a store barrier (we issue one); with a cached view on coherent hardware it needs nothing
  more, and the second holds as it does for Asahi's query pools.
- Candidates, in order of expected value:
  1. buffers the CPU READS: readback heaps, query result buffers, any buffer a copy-to-buffer writes for the
     application. Today every such read is uncached.
  2. upload sources that our own driver reads (the level upload, staged uploads): cached would remove the
     copy-out pass of sec 50.
  3. buffers recorded through a shadow today: cached would remove the shadow copy; smallest gain, since the
     shadow is already cheap.
- Not candidates: GPU-only buffers (no CPU view), scan-out, and firmware-shared regions (a co-processor is on
  the other side; nothing I read says it shares the CPU's caches).
- What it costs in the kernel driver: a second slab kind allocated cached (the old probe measured the same
  price for cached and write-combined slabs), a per-allocation class bit that selects the slab kind and the
  view's protection, and the rule that a page is zeroed and used through the same cache type for its whole
  life in a slab (the recorded hazard: lines dirtied through a cached view written back after the GPU wrote).
- Unknowns to settle before any of it: that coherence statement on OUR stack (one test: GPU writes a
  pattern into a cached-mapped buffer the CPU has just read, CPU reads again after completion); and whether
  Windows accepts a cached CPU-visible allocation in the pool segment with our window mapping.
- Order: P4a first. If the copy-out pass is not the bulk of the upload cost, class 2 is not worth it and the
  case rests on class 1 alone, which is not a GravityMark item.

## 54. Bench-hour items: extra round trips, frame 2's small calls, paging-fence waits (2026-12-04 20:36Z)

### 54.1 Where ours takes more memory round trips than Apple
Method: for every device load of a loop body, which earlier loads its address depends on (register taint in
listing order, both branches merged; M ours, CA Apple), then the two bodies matched load by load.

Traversal 97ae4b027aa43c6c against m183 (12 vs 10). Both walk the same chain of depth 4. The two extra trips:
- A, a second scalar load behind a test. Ours reads one word of a record from the second buffer (index
  x * 228 + 193), waits, tests it, and only if the test passes reads the word two places further (+ 195) and
  waits again. Apple reads the record as ONE four-word load and tests the components. This is the
  application's short-circuit "a && b" kept as two conditional scalar loads on our side and flattened into a
  wider load on Apple's. Reachable: load the second word together with the first (same wait), or both as one
  wider load. Legal when the load cannot fault harmfully (our production compile already runs with soft
  faults) and nothing stores to that buffer between the two points (none does in this loop).
- B, a third row issued late. Ours loads three rows of one node at index r + 5, r + 6, r + 7. Rows 5 and 6 are
  issued together; the result of row 6 is consumed at once (so its wait comes immediately), and row 7 is issued
  twelve instructions later into registers that overlap the index register, with its own wait. Apple issues
  the three rows back to back behind one wait. The address of row 7 depends on nothing that the first two
  return. Reachable, and it is a scheduling choice made before register allocation: issue every load whose
  address is ready before the first wait of the group. Legal under the same no-intervening-store condition;
  it needs three free destination groups at once (Apple's code uses r36-r50 there; ours tops out at r39 in
  this kernel, so registers are available).
  Per iteration B costs one full round trip on the path that reaches the leaf test; A costs one on the path
  where the first mask test passes. Executed frequencies are not in the listings.

de951f8f against m205 (outer 31 vs 26, inner 6 vs 4). The fifteen paired loads of the long middle section are
identical on both sides. The differences:
- the B pattern again: after one dependent load Apple issues five loads together; ours issues three, then
  two more thirty instructions later with their own wait (their addresses depend only on the same earlier
  load). One extra trip per inner iteration. Reachable, same transformation.
- two single loads from the second buffer inside the inner loop (own wait each) that have no counterpart in
  Apple's inner loop; Apple has a pair of loads through a register-held address BEFORE the loop instead. That
  reads as loads whose address does not change in the inner loop, kept inside on our side and hoisted on
  Apple's (I; I did not prove invariance of the two indexes). Reachable if invariant and nothing stores to
  that buffer in the loop; this is the invariant-load work the GPU line already has a study of.
- one pair that Apple issues together and ours issues as two singles eight instructions apart. Same as B.
So in both kernels every extra round trip is either "independent loads not issued together" (scheduling,
reachable) or "a conditional / in-loop scalar load that Apple's code has widened or hoisted" (reachable under
a no-store, no-harmful-fault condition). None is a data-layout difference in the application's source.

### 54.2 Frame 2's small calls (0.64 s in p1)
The time is not in the many calls. Split by interval length between consecutive receipts (M):
| intervals | count | seconds |
|---|---|---|
| under 0.1 ms | 7106 | 0.074 |
| 0.1 - 1 ms | 154 | 0.064 |
| 1 - 8 ms | 73 | 0.163 |
| over 8 ms | 14 | 0.333 |
The 5,900 copy records together are 0.09 s (15 us each): nothing to batch there. Half of the bucket is 14
single gaps of 8 to 61 ms: two before resource-size queries (61 and 39 ms), one before the first texture copy
(49 ms), three before a batch is closed (17-24 ms each), one pipeline creation (49 ms), the rest 8-13 ms.
An interval ends at a driver receipt and starts at the previous one, so it contains whatever the application
and the Direct3D runtime did in between; the user-mode log cannot split that. No per-resource cost of a size
that batching would remove shows up.
Exceptions: five in frame 2, 240 in the whole launch against 242 pipeline creations - one per pipeline. The
record names a `_com_error` thrown inside the Direct3D 12 runtime library (stack frames tagged with its name)
carrying 0x887E0002, immediately before our shader / pipeline receipts. From memory, not looked up, that code
is the runtime's "driver version mismatch". Reading (I): for every pipeline the runtime tries its stored
pipeline cache, rejects the entry for our driver's identity, throws internally and falls back to a fresh
compile. The throw itself is small; the consequence is that no pipeline is ever served from the runtime's
cache, in frame 2 (five compiles, about 0.09 s with their gaps) and through the whole load. Worth one look
by the GPU line at what identity our driver reports to the runtime's cache.

### 54.3 Paging-fence waits at creation (0.31 s, 11 waits)
What waits for what (R, user driver): binding a new buffer does three things on the application's thread.
1. Make the allocation resident and, if Windows returns a paging fence, wait for it (inside the "before map"
   time, 0.14 s in frame 2). Recorded reason: mapping a not-yet-resident allocation made Windows write invalid
   page-table entries that it never re-sent.
2. Map the GPU virtual address. Windows queues the page-table build and returns a paging fence.
3. Wait for that fence (the 11 waits, 0.31 s). The thread sleeps while Windows' paging worker runs our
   page-table build for the buffer (about 1 ms per MiB).
Must creation block on 3? No. The fence only has to be passed before the first submission that names the
buffer (the Windows header rule quoted in the old S3 note); the wait can move there: remember the fence on the
buffer, and before a submission wait for the highest fence among the buffers it names that is not yet
completed. Step 1 stays where it is (its reason is about the order of residency and mapping).
What it buys: the page-table build then runs on the paging worker while the application thread creates the
next buffer. Since 91 % of the stall's buffers are used inside the same gap (sec 49 e), the work is not
avoided, only overlapped: at best the 0.31 s, less where the worker and the next allocation meet on the pool
lock (the recorded lock order has the paging worker taking the pool lock too).
Failure path to design: a failed fence is seen at first use, not at creation, so the error must be raised
there; destroying a buffer before its fence completed must wait for the fence first.

## 55. LOAD-GROUP on hold; deferred fence wait, design and insertion points (2026-12-04, during EXP3093, file reads only)

### 55.1 LOAD-GROUP is not new: CORRECTION to the "reachable, write it" reading of 54.1
Found while reading the scheduler script for insertion points. Both forms exist as switches, and one has
hardware verdicts (state file, entries of 2026-12-02 and 2026-12-04):
- Form B (issue independent loads before the wait) is C-ORDER, opt-in. Fixture on record: traversal
  independent-load rounds 12 -> 2, waits 54 -> 46 - the same 12 I counted. Hardware: KIT-CORDER traversal
  -0.0242 ms per frame, CI [-0.0335, -0.0138], frame rule not met -> DROP; KIT-CROW, C-ORDER on the traversal
  as an increment: -0.0257 ms, frame +0.0013. Recorded reading: serial load rounds are not the main traversal
  owner (0.024 of the 0.3185 ms transplant gap).
- Form A (speculative load across a guard) is SPEC1, with the soft-fault proof on record, behind a keep rule.
- Also on record: 15 staggered waits cost 0.020 ms on the other kernel; traversal wait exposure excluded; and
  the decision to stop testing individual compiler forms.
So 54.1's mapping is correct as a description, but it describes ground already covered, and its price is
known: about 0.025 ms per frame for the traversal. The sentence in my task that a round trip "has real time
behind it" does not survive those measurements. I wrote no code. Proposed instead, one fixture command at the
next gap: static round trips of the traversal loop and of de951f8f (outer, inner) under default, C-ORDER,
SPEC1 and both, against Apple's 10 / 26 / 4 - to see whether anything of A / B is NOT covered by the two.
LESSON for me: before calling a compiler form "reachable", read the switch list at the top of the scheduler
script; it is the index of what was already built and measured.

### 55.2 Deferred fence wait (user driver), design
Where it lives (R): the bind and submit logic is a small host-testable module with callbacks,
`mesa/winsys/agx_win32_gpuva.c` / `.h`. Today:
- `AgxWin32GpuvaBind`: reserve the address, call Map; if Map returns a paging fence, call WaitPaging at once;
  failure there makes the space terminal ("a pending page-table update has uncertain ownership").
- `AgxWin32GpuvaSubmit`: check the references, MakeResident for the set, wait ITS paging fence, validate,
  submit.
- `AgxWin32GpuvaUnbind` / `UnbindAfter`: free the address (only with nothing in flight, or after a fence).
- `AgxWin32GpuvaMapRange` (reserved textures): maps and waits; untouched by this change.

Change, all inside that module plus one flag from the device:
- `AGX_WIN32_GPUVA_SPACE` gains `DeferBindWait` (the switch), `PagingDone` (highest paging fence this space
  has waited for) and two counters (`DeferredBinds`, `DeferredWaits`). `AGX_WIN32_GPUVA_BO` gains
  `PagingFence` (the fence of its page-table build; stays set, it is compared against `PagingDone`).
  Paging fences of one paging queue only grow, so having waited for F covers every fence up to F.
- Bind with the switch on and a fence returned: store the fence in the buffer, count it, do NOT wait.
  With the switch off: exactly today's code.
- Submit, before MakeResident: take the highest `PagingFence` among the referenced buffers; if it is above
  `PagingDone`, WaitPaging for it; on success `PagingDone` = that fence; on failure the space becomes terminal
  and the submission is refused through the existing refusal path - the error is raised at first use.
  The references are const in this function, which is why the buffer's fence is compared, not cleared.
- New `AgxWin32GpuvaSettle(space, bo)`: the same wait for one buffer. Unbind and UnbindAfter call it first, so
  an address is never freed under a pending build. The buffer-destroy path of the winsys must call it before
  the allocation is destroyed, and any path that hands a buffer's GPU address to the kernel outside Submit
  (private escapes, presentation) must settle first. Those callers are to be listed with one search at the
  next gap; until each is covered the switch must not be on by default.
- Step 1 (MakeResident before Map, and its fence wait inside the Map callback) is untouched.
- Switch: environment variable read once when the device creates the space, exactly "1"; default off.
- Receipt: with the switch on, the existing paging-wait receipt is emitted for every wait, not only those of
  10 ms or more; its site field already tells a wait at bind from a wait at submission. The reader sums per
  frame. The two counters go into the same row.
- Pure unit test, in the module's existing host harness with mock callbacks: off = today's call order; on:
  bind does not call WaitPaging; the first submission naming the buffer waits exactly once for the highest
  fence and a second submission does not wait again; a submission naming only earlier buffers waits only up
  to theirs; a failed wait makes the space terminal and refuses the submission; unbind of a never-submitted
  buffer waits first.

Experiment: a fourth launch in KIT-STALL, not a boot of its own. It is a per-process variable, so it can sit
next to a control in the same boot: launch 3 (cold pool, switch off) against launch 4 (cold pool, switch on),
with launch 1 as the band. Retention stays the only variable of launch 2. Prediction for frame 2: waits at
bind 0.31 s -> 0; waits at submission appear, at most 0.31 s in sum; frame 2 shorter by 0.1 to 0.31 s.
KEEP at frame 2 at least 0.15 s shorter than launch 3 with no error; DROP below 0.05 s.
Record note: an older ruling parked the bind part ("no package and no boot for the bind part now") and the
item was never started; the architect's order of today supersedes it.

State of the code at the end of the bench hour: the module change (header fields, Bind, Settle, Unbind,
UnbindAfter, Submit) is written as text edits in my branch worktree `claude/gpu-gap-stall`, NOT compiled, NOT
tested, NOT committed. Still to do at the next gap, in this order: the pure test in the module's host harness
run RED against the old source and GREEN against the new; the flag from the environment where the space is
created; the receipt threshold; the list of callers that must settle (buffer destroy, private escapes,
presentation); commit.

## 56. The traversal transplant: what differs between our binary and m183 that nobody has counted (2026-12-04, during EXP3093, file reads only)

The fact to explain (the line's record): Apple's m183 binary run on OUR stack is 0.3185 ms per frame faster
than our compile of the same shader, although ours has fewer instructions per iteration, no more registers,
the same thread tier, and its rounds and waits are worth 0.02-0.03 ms. The line's cut series found the
difference spread EVENLY over the three regions of the kernel (about 0.03 each at one launch position) and
concluded: it "fits a per-kernel property or a per-instruction cost that is the same in every region".

Read first: the line's two notes on the transplant mechanics and on the compiler forms, so that nothing below
repeats a tested form. Tested and small or excluded on record: instruction count per region, thread tier,
slot merge, test-before-wait, three register renames, address-register reuse while a load is pending
(dropped as an all-on arm), independent-load rounds, shared-store count (0.022), in-loop load forms (< 0.05),
region-1 wait exposure (0.014), barrier form.

Remaining differences, ranked by how much time each could plausibly carry:

1. REGISTER-CACHE HINTS, the "discard" bit on last uses. (R + CA; the effect is a hypothesis.)
   - Every operand in the hardware encoding has two hint bits, "cache" and "discard". Apple's m183 sets
     "discard" on almost every last use and "cache" on most results, all through the loop (CA, listing).
   - The Asahi compiler sets both in a pass after register allocation. For "discard" that pass has an explicit
     bail: it marks a last use ONLY in a block that is not divergent, with the comment that handling
     divergent blocks "would require physical CFG awareness. Just bail for now, skipping this pass won't
     affect correctness" (R, reference Mesa source; the pinned compiler's block structure carries the same
     fields, the call itself is to be confirmed at the gap).
   - The whole body of this kernel sits under one top-level `if` followed by masked control flow, so every
     block of regions 1, 2 and 3 is divergent: our binary should carry NO discard hint anywhere that matters.
     Our listings show the cache mark on operands and no discard mark in the 500 loop lines I read (the
     listing printer's symbol for discard is to be confirmed with the other disassembler at the gap).
   - Why it ranks first: it is the only difference found that is (a) per instruction, (b) present in every
     region alike, (c) invisible to every count made so far, and (d) carried along unchanged by every
     "our form inserted into Apple's code" mutation, which would explain why those returned a fifth or less.
     The compiler's own comment says what the bit is for: letting the hardware drop dead values from its
     register cache. Without it the cache fills with dead values; what that costs per instruction is unknown.
   - Against it: C-ROW, compiled by our compiler without these hints, gained more on the other kernel than
     the transplanted segment did. So the hints are not needed for THAT gain; they are a candidate for the
     remainder.
2. CONTROL-FLOW FORM. Apple: one nest of 15 tests, each `if ; jump-if-none` straight to the loop end, 5 else,
   1 loop test. Ours: the same tests in groups, each group closed by else / pop pairs and a break test (19
   else, 6 loop tests), and only the first two tests of a group have a jump-if-none. The line built the blob
   for this (Apple's body plus our bookkeeping, +36 control-flow instructions per trip) and never ran it.
3. GROUP-MEMORY TRAFFIC. Per plane test ours loads 12 + 16 bytes (two 32-bit vectors) with the address taken
   from a uniform register; Apple loads 3 + 16 bytes (the first vector as bytes) at an immediate address.
   Fifteen tests per trip: 420 against 285 bytes. Before the loop ours stores 79 words, Apple 27. Whether the
   footprint (548 bytes declared on our side) changes how many groups run at once is not known to me; the
   record has both binaries at the same thread tier. Partly bounded already (stores 0.022, load forms < 0.05).
4. NARROW OPERATIONS. Apple keeps flags in 16-bit half registers and masks them with bit-ands; ours selects on
   32-bit registers. A latency class per operand width is a hardware fact nobody here has.
5. PREAMBLE / UNIFORMS. Apple's binary carries its own uniform-computing prologue (12 uniform stores); ours
   reads group-memory addresses out of uniforms on every access. The other kernel's "outside the body"
   reading was rejected on record; low.
6. EXECUTED TRIP COUNT. Same algorithm, same buffers, a lane leaves a test the same way on both sides (the
   line's note says so for the nest); I see no way the node count per lane differs. Not measurable from
   listings; lowest.
Not differences: local size (same shader), stack (none on either side), occupancy tier (both 1024).

The hybrid that separates the top two, on the existing replace path, bit edits only (no instruction moves, no
branch re-targeting):
- m183-ND: Apple's m183 with every "discard" bit cleared. If discard is a pure hint this cannot change the
  output (the output gate checks it, fail closed). Reading: m183-ND slower than m183 by a large part of
  0.3185 -> the hints own it. Unchanged -> rank 1 is dead.
- m183-NCD: also every "cache" bit cleared - the bound for the whole hint mechanism.
- MT-CF1 (already built): the control-flow bookkeeping.
Arms of one boot: off | m183 | m183-ND | m183-NCD | MT-CF1 | off. Prediction is a fork, stated before data:
if the hints own the gap, ND recovers at least half of 0.3185 and MT-CF1 under 0.04; if control flow owns it,
the reverse.
Two checks before any of this is built, one command each at the next gap: count the cache and discard bits
of OUR traversal binary with the same disassembler as Apple's (expected: discard about zero inside the
kernel body); confirm that the pinned compiler runs the hint pass with the divergent-block bail.
If rank 1 holds, the fix is in the layer that owns it - the compiler's hint pass: last-use marking with
liveness over the PHYSICAL control flow (masked execution falls through from a block into the next one in
layout), the same correction the cross-block wait pass needed. Whether a wrong discard is a correctness
hazard or only a lost hint is not known; the m183-ND arm does not need to know, a compiler change does.

## 57. What the discard hint does, and the compiler fix as design text (2026-12-04, during EXP3093, file reads only)

What the hint is known to do (R, the reference disassembler project's architecture notes, section
"Register Cache"; that text is reverse engineering and says so):
- The GPU keeps recently used general registers in a register cache in front of the register file.
- "cache" on a source or destination: the value will be used again; values without the hint are preferred
  for eviction. It should only change performance.
- "discard" on a source: after the operands are read the value is invalidated in the cache WITHOUT being
  written back to the register file.
- Its warning: discard makes later reads undefined, and "should probably not be used within conditional
  execution, as inactive threads within the SIMD-group may contain data that has not been written back to
  the register file that would probably also get discarded"; behaviour under partial or full masking was not
  tested by its author.
That warning is the origin of the Asahi pass's bail in divergent blocks.

WHY it would cost per instruction (I, from the two statements above): a value that is dead but not
discarded stays in the cache until it is evicted, and eviction writes it back to the register file. So every
temporary our code computes inside masked control flow ends in a register-file write that Apple's code never
makes, and until then it occupies a cache entry that a live value could have used. Nearly every instruction
produces such a temporary. That is a cost per instruction, the same in every region, independent of loads,
waits and instruction count - the shape the cut series found. Capacity of the cache and the price of one
write-back are not in any source I have.

What Apple's code shows about safety (CA): m183 uses discard all through its masked loop, inside the nest of
tests. So discard under masking is used in production code; the question is only WHICH last uses are safe.

The fix, in the compiler's hint pass (owner: the post-allocation hint pass; no other layer):
- Today: a source gets discard when the register is dead after the instruction by liveness over the control
  flow graph, and only in blocks without masking.
- The hazard under masking, concretely: registers are assigned per control-flow path, so a register R can
  hold value v for the threads inside an if-body while the threads that skipped the body still hold an older
  value w in the same R that they need later (in the else part, after the join, or in the next loop trip).
  On the control flow graph w is not live inside the if-body; physically those threads are parked there with
  w in R. A discard of R at v's last use would drop w for them.
- Safe rule: discard R at an instruction only if R is dead for EVERY thread of the group, active or parked.
  A parked thread resumes at a later point in LAYOUT order (the else part, the pop, the code after the
  region) or at a loop head through the back jump. So compute the post-allocation liveness a second time
  over the PHYSICAL flow: every control-flow edge plus an edge from each block to the block laid out after
  it. A register not live-out of the instruction in that liveness is dead for parked threads as well, because
  any point where a parked thread can resume is reachable along those edges.
- Scope: blocks without masking keep today's rule and stay byte-identical; masked blocks get discard by the
  physical rule instead of none. The cache hint is untouched.
- Why this is the right over-approximation: it is the same statement the cross-block wait pass had to adopt
  after its first version miscompiled masked control flow ("the block laid out before this one also runs
  into it"); a register's pending write there, a register's parked value here.
- Not covered by the rule and to be checked on hardware before any default: what a discard does when the
  instruction itself runs with some threads masked (the reference notes call it untested). Under the rule
  the discarded register is dead for those threads too, so even "discard drops their copy" is harmless; the
  open case would be a hardware that does something else entirely, which Apple's own masked discards speak
  against.
- Switch: default off; a per-function keep rule is not meaningful here (the instruction stream is unchanged,
  only hint bits differ: same count, threads, registers) - it is judged by time on hardware only.
- Tests: pure, on the pass: a then/else pair where the then part's temporary shares a register with a value
  the else part reads - no discard in the then part (RED with a naive "last use on the graph" rule, GREEN
  with the physical rule); a loop where a continuing thread's register is needed next trip - no discard;
  a temporary dead on every later layout path - discard set; unmasked blocks unchanged. Then the 82 sweep:
  off byte-identical, on = hint bits only (instruction and byte counts equal).
The m183-ND arm (discard bits cleared in Apple's binary) needs none of this: by the same notes removing a
discard only costs performance, so it is safe to run and it is the measurement that decides whether the
compiler change is worth building.

## 58. Hint marks counted; the two hint-edited blobs (2026-12-04 21:23Z)

Count, same disassembler for both sides (the reference disassembler over the listing bytes), M:

| pair | ours: discard per 100 instrs, whole / in loops (count) | Apple: whole / in loops (count) |
|---|---|---|
| traversal 7aa43c6c vs m183 | 0.0 / 0.0 (0 of 1118) | 67.7 / 75.1 (742 of 1096) |
| 97efffb3 vs m207 | 0.0 / 0.0 (0 of 777) | 68.9 / 34.3 (535 of 777) |
| b1db88bf vs m208 | 0.0 / 0.0 (0 of 780) | 69.2 / 35.9 (534 of 772) |
| de951f8f vs m205 | 0.0 / 0.0 (0 of 1188) | 59.0 / 66.5 (700 of 1187) |
| C4 bdb1944a vs m164 | 0.1 / 0.0 (2 of 3479) | 66.2 / 69.3 (1266 of 1913) |
| planet PS vs m245 | 1.4 / 0.0 (81 of 5853) | 62.4 / 59.3 (2181 of 3494) |

Inside masked control flow our code has no discard mark in any kernel; the few it has are in unmasked entry
blocks. Apple's rate is high and uniform, compute and fragment alike. Cache marks are set at a similar rate on
both sides (ours 60-100 per 100 instructions, Apple 78-105), lower on ours inside the two small iteration loops
(20 against 47). The GPU line confirmed from the pinned source that the pass runs unmodified with the bail in
masked blocks, and that no experiment ever varied these bits.

Blobs for the hint kit, under `.local/gap-review-hints/` (untracked), from the line's transplant blob of m183
(sha256 f8c9793d..., verified): 7392 code bytes, 1088 instructions, none undecodable, nothing after the code.
- m183-ND, every discard cleared: 516 instructions, 742 bits (one per mark);
  sha256 08e413b70e6fe2ec035ce069202b23acfcdca6ba9f44e7fbe5ee117a0021ce2b, code fingerprint f291fd33.
- m183-NCD, cache marks cleared too: 751 instructions, 2309 bits;
  sha256 0202384b60c1e9cd095c3e859f34596814c3799ecc99aae4024031fe09c1a842, code fingerprint 873ef49f.
The tool knows no bit position itself: per instruction it searches for bit flips that the reference
disassembler shows as "this operand lost that mark and nothing else changed" (same instruction form, same
length, only operand type fields changed, unknown bits unchanged). Resulting map: a source operand's type field
has low bits 01 plain / 10 cache / 11 discard; a destination's cache mark is bit 7.
Gate, passed twice: the tool's own (listings with marks stripped identical, 1088 lines) and the reference
disassembler's own listings - ND equals the original with the discard marks removed and nothing else; NCD the
original with both kinds removed and nothing else.
Caveat for NCD: the implicit destination of the mask-stack pop and of the special-register read carry a
"cache" bit only by the disassembler's model; the kit's output gate is the hardware check.

## 59. Deferred fence wait written (2026-12-04 21:27Z)

Branch `claude/gpu-gap-stall`, two commits on top of P4a: 1b47d7aac (core) and 876c90a55 (wiring).
Patch `patches/STALL-DFW-on-6b838fa06.patch`. Not compiled with MSVC. Default off.

- Core (`mesa/winsys/agx_win32_gpuva.c/.h`): as designed in 55.2. With the flag set Bind stores the fence on the
  buffer and does not wait; Submit waits once, before MakeResident, for the highest fence among the buffers it
  names that no earlier wait covered; `AgxWin32GpuvaSettle` does that for one buffer; Unbind and UnbindAfter
  settle before freeing the address; a failed wait makes the space terminal and refuses.
- Wiring: the flag is `APPLE_AGX_D3D12_DEFER_BIND_WAIT=1` exactly, read where the Direct3D 12 owner configures
  the space (next to the submission-window setting). The buffer-destroy path of the winsys now settles BEFORE
  the allocation is destroyed - found while wiring: that path destroys the allocation first and frees the
  address afterwards, so the settle inside Unbind alone would have come too late. With the flag off the settle
  is a no-op.
- Receipt: `measure-d3d12-defer-bind {binds that did not wait, waits made later, highest fence waited}` per
  owner submit, only with the flag on. DEVIATION from the order ("time waited at creation vs at submission"):
  the module has no clock and the runtime's paging-wait receipt does not know the flag; with the flag on that
  receipt's site label is no longer reliable (the bind's label is consumed by the next wait). The time is read
  instead from what already exists: the bind part of the buffer-creation receipt (must fall) and frame 2.
- Tests: `tests/test_gpuva_deferred_fence.py`. Bookkeeping test with mock callbacks: RED against the old module
  (does not compile: no such flag), GREEN against the new - off = today's call order; on = no wait at bind, one
  wait for the highest needed fence before MakeResident, no second wait, a submission naming only the first
  buffer waits only to its fence, Settle waits exactly once, Unbind waits before the free, a failed wait is
  terminal and never reaches submit. Wiring test on the sources. Two test harnesses that built the buffer struct
  positionally got the new field. Module suites run with it: 24 tests OK (2 skipped), one unrelated harness
  already fails on the base commit.
- NOT verified, and the reason the flag must stay a test-launch switch for now: every other path that hands a
  buffer's GPU address to the kernel outside Submit. Checked by reading: buffer destroy (covered), address free
  (covered), reserved-texture mapping (waits itself). Not checked: private escapes that carry addresses,
  presentation, any kernel-side copy that reads through the GPU mapping.
- Experiment: launch 4 of KIT-STALL (cold pool, flag on) against launch 3 (cold pool, flag off), as in 55.2.

### 58a. Hint marks over the whole corpus (2026-12-04 21:27Z, M)
All 82 captured compute kernels of ours (fixture at the keep-rule commit): 35,767 instructions, 123 discard
marks = 0.34 per 100, in 28 kernels (unmasked entry blocks); cache marks 78.5 per 100.
All 201 Apple kernels of the oracle: 62,739 instructions, 37,200 discard marks = 59.3 per 100; 12 kernels
have none; cache marks 83.8 per 100.

## 60. DISCARD-MASKED written; and what Apple marks that a safe rule refuses (2026-12-04 21:32Z)

Branch `claude/gpu-gap-discard`, commit 4e4a6e5bfd178f1adb6e80a5f2e26cd5a7576df1, on 63c93bcff; patch
`patches/DISCARDMASKED-on-63c93bcff.patch`. Switch `APPLE_AGX_DISCARD_MASKED=1` exactly, default off. The hint
pass file joins the projected compiler files (script, Windows build list, projection test).

CORRECTION to the rule of sec 57. "Liveness over the control flow graph plus layout edges" is NOT safe: a write
in a later block removes the register from that liveness, but a thread parked ACROSS that block never executed
the write and still holds the old value. The rule implemented is stricter: in a masked block a last use gets
discard only if the register is in the live-in set of NO block laid out after this one and of NO loop header
(no kills applied along the way). Unmasked blocks keep the upstream rule.

Result over the 82 compute kernels (M, fixture):
- switch unset, and the values 0 / 2 / 11 / on: byte-identical to the base commit, 82 of 82;
- on: 77 kernels change; in all 82 the difference is discard bits only - instruction count, code bytes,
  threads, half-registers, cache marks and the listings with marks stripped are identical;
- discard marks: 123 -> 7648 of 36,065 instructions = 21.2 per 100.

| kernel | safe rule, per 100 | naive last use, per 100 (scratch build, NOT in the patch) | Apple, per 100 |
|---|---|---|---|
| traversal 7aa43c6c | 11.3 | 77.5 | 67.7 |
| 97efffb3 | 18.1 | 66.3 | 68.9 |
| b1db88bf | 12.4 | 64.1 | 69.2 |
| de951f8f | 8.6 | 62.9 | 59.0 |
| C4 bdb1944a | 5.7 | 84.7 | 66.2 |
| all 82 | 21.2 | 66.8 | 59.3 (Apple's 201) |
(The planet fragment shader is not in this table: the fragment lift fixture was not rebuilt on this branch.)

Reading. The safe rule reaches a third of Apple's rate over the corpus and a tenth to a quarter in the heavy
kernels. The NAIVE rule - plain last use on each path, no thought for parked threads - lands on Apple's rate,
kernel by kernel. So Apple marks what the safe rule refuses, and marks about as often as if masking did not
matter. Three explanations, not separable offline:
1. the hardware applies a discard only to the threads that execute the instruction (then the naive rule is
   safe for any allocator);
2. Apple's register allocator never lets a value share a register with a value a parked thread still needs
   (then the naive rule is safe for Apple's allocation and UNSAFE for ours, whose allocator shares registers
   across control-flow paths);
3. a parked thread's registers are written back when the mask changes, so nothing of theirs is in the cache.
What refuses most marks under the safe rule: a register that some later block reads before writing - with our
allocator's reuse of low registers that is nearly every register in a long kernel.
Consequences:
- The compiler change as written is safe by construction but can deliver at most a fraction of the effect; the
  kit arm that prices the WHOLE effect is m183-ND.
- If m183-ND shows the hints matter, the question that decides the compiler work is (1) versus (2) / (3), and
  that is a hardware question with a small test: one kernel, a value parked across an if-body in which the same
  register is defined, used and discarded for the other threads; read the parked threads' value afterwards.
  If it survives, the naive rule is safe and the full rate is reachable with a two-line change.
- A middle rule (refuse only when a definition placed BEFORE the instruction can reach the later use) would
  recover part of the difference without any hardware fact; not written.
Tests: `tests/test_discard_masked.py` - the rule's text (guard, table built from loop headers and later
blocks), off = default compile, on changes nothing but bits on all 82. NOT written: the compiler-level
then/else case from the order (the pass has no host harness of its own); the rule is checked on its source
and on whole kernels. With the projection suites: 19 tests OK, 1 skipped.

## 61. Value 2, the directed hardware test, the middle rule (2026-12-04, code 21:36Z, text during EXP3094, file reads only)

### 61.1 Value 2 = the naive rule, diagnostic builds only (written)
Branch `claude/gpu-gap-discard`, commit 223868159675ff9f1df455e77d707eca67ef020e on top of 4e4a6e5bf; patch
`patches/DISCARDMASKED-v2-on-63c93bcff.patch` (replaces the first patch; both commits in it).
- `APPLE_AGX_DISCARD_MASKED=2` exactly: every last use on the control flow graph gets discard, masked or not.
- The value exists only inside `#ifdef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD`, the define the build script sets
  for the shader-replace diagnostic class and the standing recipe never sets (the line's absence check covers
  that define). In any other build "2" is an unknown value = off.
- CHANGE after the line's answer (text edits during EXP3094, NOT compiled, NOT tested, NOT committed): the
  guard becomes a define of its own, `APPLE_AGX_DIAG_DISCARD_NAIVE`, set by the closure script from
  `AppleAgxDiagDiscardNaive=true`, and value 2 prints one marker line, "measure-d3d12-discard-naive 1", once,
  when it is selected. Reason given by the line: under the replace define every replace package would carry
  the naive rule and the absence check could not tell the two classes apart. The line adds an absence-check
  feature on that marker. Commit 223868159 and the v2 patch carry the OLD guard and are not to be used.
- DONE at the gap of 22:36Z (M): commit 7a7add23bce528b3cbed2bef1bfc1f5214386be3 on `claude/gpu-gap-discard`;
  patch `patches/DISCARDMASKED-v3-on-63c93bcff.patch` (all three commits; the v2 patch file is removed), sweep
  data `patches/DISCARDMASKED-v3-sweep.json`. Tests 12 OK. Two fixtures of that commit, one built with the
  define and one without, 82 kernels each:
  - switch unset: byte-identical to the base commit in both builds, 82 of 82;
  - value 2 in the build WITHOUT the define: byte-identical to off, no marker line, 82 of 82; the marker
    string is not in that binary (0 occurrences) and is in the guarded one (1);
  - value 1: same binary output in both builds, 82 of 82; discard bits only, 82 of 82; 7648 marks = 21.2 per 100;
  - value 2 in the guarded build: 78 kernels change; discard bits only in 82 of 82 (instruction count, code
    bytes, threads, half-registers, cache marks, listings with marks stripped all equal); 24,088 marks of
    36,065 instructions = 66.8 per 100; the marker line printed in 82 of 82 runs and in no other run.
- Still to write, with the diagnostic package (the line's request): value 2 reported through the receipt path
  into the user-driver log per compiled shader, since a driver inside GravityMark has no visible stderr.
- Host path for the probe shaders, proven on an existing builder-compiled compute shader (M): the fixture
  reads the DXIL program part, which is what the driver's captures hold; a small extractor takes it out of the
  compiler's container file; the guarded fixture then gives the value-1 and value-2 listings (root-view masks
  as arguments). So the listing gate of 61.2 is one command per shader once the builder's bytes exist. They did
  not exist during this gap; the gate is NOT passed.
- Value 1 is unchanged: same table, same rule. The parked table is built only for value 1.
- Tests: the source test now also pins that the value-2 line sits inside the guard and occurs once; the
  projection suites with it: 12 tests OK.
- NOT done: the 82 sweep of the COMMITTED value 2. It needs a fixture compiled with the define; the stop time
  came first. The scratch build of the same one-line rule (sec 60) gave 78 kernels changed, 82 of 82 discard
  bits only, 66.8 per 100. To repeat on the commit at the next gap, one fixture build and one sweep.

### 61.2 The directed hardware test (design; the listing gate is NOT passed yet)
What must be on the chip at one moment: threads of one group parked with a value w in register R that exists
only for them, while the other threads of the group execute an instruction that reads R as a last use with the
discard mark, R holding their own temporary.

When our allocator produces that (I, from how it works): it never shares a register between two values that
are live together ON THE GRAPH. A value needed after the join by everybody is live inside the if-body, so it
is never shared there. The sharing case is a value that is dead on the graph inside the body but alive for
the parked threads: defined before the `if`, read ONLY in the else part. In the then part it is dead on the
graph, its register is free, and the then part's temporaries take it. The loop case is the same thing in time:
a thread that executes `continue` holds its new loop value in the loop variable's register for the next trip,
while for the threads that run the rest of the body the incoming loop value is dead (they overwrite it without
reading it), so the rest of the body may reuse that register.

Three things the compilers will do to a naive shader, and the counter for each:
- flatten a small `if` into selects (both the HLSL compiler and ours) -> a buffer store inside EACH branch
  (stores are not flattened) and `[branch]`;
- sink the definition of w into the else part, its only user (our compiler moves pure computations to their
  use) -> w is the result of a small loop whose trip count is a run-time constant; a loop result cannot be
  sunk. Second variant: w is loaded from a writable buffer before the `if`;
- fold everything -> every constant comes from root constants.

```hlsl
// DISCARD-IF. Group of 64, threads alternate. Root constants K0 = 3, K1, K2 arbitrary odd numbers.
cbuffer C : register(b0) { uint K0, K1, K2; };
RWStructuredBuffer<uint> O : register(u0);        // 2 words per thread
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    uint w = K1 + i;
    for (uint j = 0; j < K0; j++)                 // w cannot be sunk below the branch
        w = w * 5u + (i ^ j);
    [branch] if ((i & 1u) != 0u) {                // odd threads run this; even threads are parked with w
        uint t = (i ^ K2) * 0x9E3779B1u;          // temporaries: defined, used, last use in here
        uint u = (t >> 7) + (t << 3);
        uint v = (u ^ K1) * 0x85EBCA6Bu;
        O[2u * i] = v ^ (u >> 11);
    } else {
        O[2u * i] = w * 3u + 1u;                  // the parked threads read w after the then part
    }
    O[2u * i + 1u] = i ^ K2;                      // every thread: proves the group ran to the end
}
```
Expected, per thread: word 1 = i ^ K2 for all. Word 0, odd i: the three-line hash. Word 0, even i:
w*3+1 with w from the loop. The host program computes the same C expressions and compares all 2 * N words.
A failure of explanation (1) shows as wrong word 0 on EVEN threads only, odd threads correct.
Control variant DISCARD-IF-C: the same shader with the roles exchanged (w read only in the THEN part, the
temporaries in the else part). The then part is laid out first, so w's use is over before the temporaries
exist: correct under every explanation. It separates "discard under masking is broken" from "the test is
broken".

```hlsl
// DISCARD-LOOP. K0 = 8 trips; bit j of the thread index decides who continues in trip j.
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    uint x = i * 7u + K1, acc = 0u;
    for (uint j = 0; j < K0; j++) {
        [branch] if (((i >> j) & 1u) != 0u) {
            x = x * 5u + j;                       // new x: needed in a later trip, by these threads only
            O[16u * i + j] = x;
            continue;                             // parked for the rest of the body
        }
        uint t = (acc ^ (j * K2)) * 0x9E3779B1u;  // rest of the body: x is not read here
        t = (t >> 5) ^ (t << 9);
        acc += t;
        O[16u * i + j] = t;
        x = acc ^ j;                              // the old x is overwritten without being read
    }
    O[16u * i + 8u] = x;  O[16u * i + 9u] = acc;
}
```
Expected: the host runs the same loop per thread. Thread 0 never continues, thread 255 always does, the others
mix; with 64 threads per group and two groups dispatched (i = 0..127) every trip has both kinds in one group.
A failure shows as a wrong x chain in threads that continued in trip j and read x in trip j+1.

THE GATE IS THE LISTING, and I cannot pass it on this machine: there is no HLSL compiler on the host, and the
offline compile fixture takes the shader bytes the driver sees. Needed once from the builder: the three
shaders compiled by the same tool the probe's precompiled DXIL steps use (the C44A family, embedded headers),
the bytes dropped under `.local`. Precompiled bytes rather than a run-time compile, so that the fixture and the
guest compile identical input. Then, per shader, at a gap:
1. listings at value 1 and value 2. They must be the same instruction stream; the differing operands are
   exactly the discards the safe rule refuses.
2. PASS condition for the gate, three listing lines to be recorded as the proof: (a) the instruction before the
   branch (or in the continue block) that writes R with w; (b) inside the then part (or the rest of the loop
   body) an instruction that WRITES R and a later one that reads R with the discard mark at value 2 and without
   it at value 1; (c) the instruction in the else part (or the next trip) that reads R, with no write of R
   between (a) and (c) on the parked threads' path.
3. if no register satisfies (a)-(c), change the shader and repeat: more temporaries in the body (pressure
   toward the low registers), or w defined later. Levers known in advance: the count of temporaries, the
   width of w (a 4-component w occupies four registers), the buffer-loaded variant of w.
A weaker result is possible and must be said if it happens: the allocator may refuse to give the shape in a
small shader. Then the fallback is a captured kernel of the corpus in which value 1 and value 2 differ at an
operand satisfying (a)-(c) - found by the same listing comparison, no new shader - with the image / buffer
check of that workload as the output check.

Reading of the hardware result (fixed before data): all three shaders correct at value 2 -> explanation (1) or
(3), the naive rule is safe for our allocator, the full rate is open. DISCARD-IF or DISCARD-LOOP wrong on the
parked threads with the control correct -> explanation (2); then the middle rule below is the ceiling without
an allocator change. Control wrong as well -> the test or value 2 itself is broken, no conclusion.
A caveat that limits a PASS (I): the hazard needs w to sit in the register cache, not yet written back, when
the discard executes. Nobody knows the cache's size or write-back policy. The shaders keep w's last write
close to the branch for that reason, and the broad net stays necessary: a PASS of three shaders is evidence,
not proof.

The broad net at value 2 (R, the ledger and the probe source): the default suite step family that caught the
first cross-block wait version in EXP2123 is C19A-D - cube-map sampling in a graphics pipeline, wrong colour
channels in 388 of 4096 pixels - plus GravityMark itself (device removed after 30 s in that run). Those two
are what found a masked-control-flow miscompile last time; the rest of the 119-step suite passed with the bug
in. So: the full suite and one GravityMark HD run with the image check, both at value 2. Other steps with
loops over per-thread data exist (a loop over materials in the binding-tier step, the clock-twin kernel); I
have read only their header comments and do not claim they share registers.

### 61.2a The listing gate, passed for two of the three shaders (2026-12-04 22:57Z, M)
Input: the builder's dxc containers under `.local/gap-review-hints/probe/` (sha256 prefixes discard_if
d5c8e291d84e280c, discard_if_c a3b4e48a6b227afb, discard_loop f94573aac2ab7a87; no compiler messages). Listings
at values 0 / 1 / 2 from the guarded fixture are kept next to them (`*.v0.txt`, `*.v1.txt`, `*.v2.txt`). In
the listings `^` is the discard mark, `$` the cache mark. Values 1 and 2 give the same instruction stream in
all three (36, 36, 42 instructions); they differ in 10 or 11 operands.
THE ROLES ARE EXCHANGED against 61.2: our compiler lays out the EVEN threads' part first in both if shaders.
- discard_if_c is the HAZARD shader (binary fingerprint at value 2: 4d207205). Proof lines, value 2:
  (a) `28: imadd r2, ^r2.sx, 5, ^r4.sx` - w is left in r2 by the loop before the branch;
  (b) `5c: xor $r2, u8, $r1` writes r2 for the even threads inside the first part, and
      `72: imadd $r2, ^r2.sx, u12.sx, ^r3.sx` reads it with the discard mark (value 1: `r2.sx`, no mark;
      the same at 80 and 90);
  (c) `ae: imadd r2, ^r2.sx, 3, 1` - the ODD threads, parked across 5c..a6, read w from r2 in the else part;
      nothing on their path writes r2 between 28 and ae.
  Expected: even i word 0 = the three-line hash; odd i word 0 = w*3+1; word 1 = i ^ K2 for all. A failure of
  explanation (1) shows on the ODD threads' word 0.
- discard_loop is a HAZARD shader (value 2: f12eb05b). Proof lines:
  (a) x lives in r2: `8: imadd r2, r1.sx, 7, u7.sx` before the loop, `a2: xor r2, r4, r5` and
      `b0: imadd r2, ^r2.sx, 5, r5.sx` inside;
  (b) in the part laid out first (threads whose bit j is clear) `66: imul $r2, u8.sx, $r5.sx` writes r2 and
      `6e: xor $r2, ^r2, $r4`, `7c`, `8c`, `9a` read it with the discard mark (value 1: no mark on r2 there);
  (c) `b0`, the else part of the SAME trip, is where the threads whose bit j is set read x from r2.
  So the parked value is read later in the same trip, not in the next one as 61.2 described; the hazard is
  the same. Expected output as in 61.2 (the host runs the same loop).
- discard_if is, as compiled, the CONTROL (value 2: 8dc2c4d1): the part that reads w (`5c`) is laid out first,
  the hash part writes r2 afterwards; no parked thread holds anything in r2 or r3. Correct under every
  explanation.
For the probe exe: three steps with the same root signature (3 root constants at b0, one buffer at u0), two
groups of 64 (i = 0..127), K0 = 3 for the two if shaders and 8 for the loop, K1 and K2 odd; every word compared
with the host's value; the step prints the first wrong thread and its parity. Precompiled bytes, so that the
guest compiles what was listed; the step must also confirm the driver's compiled fingerprint at value 2
(4d207205, f12eb05b, 8dc2c4d1) - a different binary means the hazard is not proven for that run.
NOT verified: the fixture's `--production` path equals the guest's compile of these bytes only if the
standing switches match; the fingerprint check is what closes that.

### 61.2b The planet fragment shader in the hint table (2026-12-04 23:10Z, M)
Shape: the lift shape of the shared register table (cost fixture with the two-line fragment production lift
applied uncommitted, `--production --soft-fault-loads --root-views=7,1 --fs-backend`), fixtures of 63c93bcff
and of 7a7add23b (guarded build). Base fingerprint ed1e489d on both = the table's base row; 5853 decoded
instructions (the receipt counts 5861), 40,254 code bytes, 448 threads, 231 half-registers.

| planet PS 428487da | discard marks | per 100 | binary |
|---|---|---|---|
| switch unset | 79 | 1.3 | ed1e489d = base |
| value 1, safe rule | 343 | 5.9 | 5f7c049d |
| value 2, naive rule (guarded build) | 5074 | 86.7 | 6607bec5 |
| Apple m245 | 2181 of 3494 | 62.4 | - |

Values 1 and 2 change discard bits only here too: instruction count, code bytes, threads, half-registers, the
5605 cache marks and the listing with marks stripped are identical to base. Reading: the fragment shader is
where the safe rule does least (5.9 against 21.2 over the compute corpus) - one long kernel with nested loops,
so almost every register is live into some later block or loop header. If the hint matters for this shader,
value 1 cannot show it; only m183-ND-style evidence or the naive rule can.
(Sec 58 counted 81 marks for this shader on another source commit; 79 here, same shape otherwise.)

### 61.3 The middle rule (design text only)
Statement. At the moment an instruction I in block B executes, every thread of the group that is NOT executing
B is parked, and it will resume at the target T of a control-flow edge S -> T that it took when S executed.
S was laid out before B (it already ran). T is either laid out after B (the thread skipped forward over B:
else part, join, loop exit), or T is a loop header at or before S (a continue; the thread resumes when the
running threads jump back). The parked thread reads R later only if R is in the live-in set of ITS T. So:

    discard R at I, I in masked block B, is refused iff there is an edge S -> T with layout(S) < layout(B),
    and ( layout(T) > layout(B)  or  T is a loop header with layout(T) <= layout(S) ), and R in live-in(T).

Otherwise the last use gets discard. Unmasked blocks keep the upstream rule.
Why it is sound without any hardware fact: it assumes the worst case of explanation (2) - a discard drops the
parked threads' copy - and refuses exactly when some parked thread can still read R. It uses only the
allocator's own graph liveness and layout positions; no kills are applied (the error of sec 57). The
fall-through of the wait-pass lesson is covered: the threads of a then part that "run into" the else part are
parked for the join, an edge that spans the else part.
Why it marks more than value 1: value 1 refuses when R is live into ANY later block or ANY loop header.
The middle rule drops two classes: (a) later blocks that no parked thread can be waiting for - all their
incoming edges start at or after B, so whatever they read was written after I; (b) loop headers for which no
jump back has been taken before B in layout - in a loop whose only back jump is the bottom one, the threads
that reach the header next are the ones still running, and for them graph liveness already decides.
Conservative on purpose: a back jump from before B counts even if B lies after that loop.
Expected rate: NOT measured, and I will not put a number on it from reading. Bounds: at least value 1's
(21.2 per 100 over the corpus, 5.7 to 18.1 on the five kernels), at most the naive rule's (66.8; 62.9 to 84.7).
Where I expect it to land, as a prediction to check: high in straight masked code and if / else chains
(class a is most of what value 1 refuses there), low inside loops that use `continue` or early exits before
the block - which is the body of the traversal and of de951f8f. So the two heaviest kernels may gain least.
Measurement, at a gap, before any code is kept: a scratch build of the rule as value 3 behind the same guard,
the five kernels and the 82, three columns next to the table of sec 60.
MEASURED at the gap of 23:09Z (M; scratch build of exactly the statement above as value 3, NOT committed, the
branch is unchanged; guarded fixture, same sweep as sec 61.1). MY PREDICTION WAS WRONG: it gains most where I
expected least.

| kernel | value 1 safe | middle rule | value 2 naive | Apple |
|---|---|---|---|---|
| traversal 7aa43c6c | 11.3 | 67.1 | 77.5 | 67.7 |
| 97efffb3 | 18.1 | 63.4 | 66.3 | 68.9 |
| b1db88bf | 12.4 | 61.4 | 64.1 | 69.2 |
| de951f8f | 8.6 | 56.4 | 62.9 | 59.0 |
| C4 bdb1944a | 5.7 | 28.7 | 84.7 | 66.2 |
| all 82 | 21.2 | 54.0 | 66.8 | 59.3 (Apple's 201) |
(discard marks per 100 instructions; the planet fragment shader is not measured for the middle rule.)
- Same instruction stream at all values, 82 of 82. Mark sets are nested in every kernel: value 1 inside the
  middle rule inside value 2, 82 of 82.
- On the probe shaders the middle rule refuses every hazard discard found in 61.2a (r2 at 72 / 80 / 90 of
  discard_if_c; r2 at 6e / 7c / 8c / 9a of discard_loop). It is weak on these tiny shaders (2 of 13 and 6 of
  15 marks) because of the conservative clause for loops laid out before the block.
Reading. A rule that needs NO hardware fact reaches Apple's rate on the four C0 kernels (56-67 against 59-69)
and 54 against 59 over the corpus. So the hardware question (1) versus (2) no longer decides whether the full
rate is reachable; it only decides the last 13 points and C4. And the closeness to Apple's own numbers fits
explanation (2) - Apple discards wherever no parked thread can read the register - better than "the hardware
masks discards", under which Apple would have no reason to stay below the naive rate. That is an inference
from rates, not a proof.
What stands between this and a package: the rule exists only as a scratch edit; its soundness argument is
mine and unreviewed; no hardware run. The directed probe stays useful as the check of the rule's ASSUMPTION
from the other side: at the middle rule both hazard shaders must be correct under every explanation.
Possible refinement: count a jump back only for loops that contain the block.
REFINEMENT MEASURED (23:14Z, M, scratch, not on the branch; diff `patches/DISCARDMIDDLE-refined-scratch-on-7a7add23b.diff`). A jump back S -> H
counts for block B only while B is inside that loop: layout(B) <= the position of the LAST block that jumps
back to H. After the loop's last block every thread that waited for H has resumed. (Loops are contiguous in
layout; that is an assumption of the refinement and must be asserted in code.)

| kernel | value 1 | middle | middle, enclosing loops only | value 2 naive | Apple |
|---|---|---|---|---|---|
| traversal 7aa43c6c | 11.3 | 67.1 | 67.1 | 77.5 | 67.7 |
| 97efffb3 | 18.1 | 63.4 | 63.4 | 66.3 | 68.9 |
| b1db88bf | 12.4 | 61.4 | 61.4 | 64.1 | 69.2 |
| de951f8f | 8.6 | 56.4 | 59.1 | 62.9 | 59.0 |
| C4 bdb1944a | 5.7 | 28.7 | 71.1 | 84.7 | 66.2 |
| planet PS 428487da (5853 instrs) | 5.9 | 18.6 (1090) | 76.7 (4487) | 86.7 | 62.4 |
| all 82 compute | 21.2 | 54.0 | 60.6 | 66.8 | 59.3 |
- Nested sets in 82 of 82: value 1 in middle in refined in naive; same instruction stream everywhere.
- Probes at the refined rule: discard_if_c keeps 9 of 13 marks and refuses r2 at 72 / 80 / 90 (the hazard) and
  at 28; discard_loop keeps 8 of 15 and refuses r2 at 6e / 7c / 8c / 9a (the hazard); the control keeps 12 of
  13. So the refined rule refuses exactly the hazard reads and little else.
With the refinement the rule is at Apple's rate over the corpus (60.6 against 59.3) and above it on C4 and
the fragment shader, without any hardware fact.

CORRECTION (23:15Z), found while writing the safety argument for the architect: the statement of 61.3 and
both measured forms above MISS A CASE and are not safe as measured. "S was laid out before B" is false for a
thread that left a loop in an EARLIER trip: it broke out, or failed the loop test, in a block laid out at or
after B, and it waits for its target outside the loop while B runs again in the next trip. Added clause:
for every loop that contains B, every edge from a block of that loop to a target laid out after the loop's
last block counts, wherever its source lies. Remeasured with the clause (scratch,
`patches/DISCARDMIDDLE-final-scratch-on-7a7add23b.diff`): traversal 67.1, 97efffb3 63.4, b1db88bf 61.4,
de951f8f 59.1, C4 70.2, planet PS 75.7 (4431 of 5853), all 82: 60.2 (21,729 marks). Nested sets and same
instruction stream still hold, 82 of 82; probes keep 9 / 8 / 12 marks and refuse the hazard reads.
The complete rule: in a masked block B a last use of R gets discard unless R is live into the target T of an
edge S -> T that some parked thread may be waiting on, which is one of:
 (1) S before B and T after B in layout (skipped forward over B in this trip);
 (2) T a loop header, S at or after T and before B, B not after that loop's last block (continued; waits for
     the next trip);
 (3) S anywhere in a loop that contains B, T after that loop's last block (left the loop in an earlier trip).
LESSON: I measured and reported a rule before trying to prove it; the proof attempt found the hole in a
minute. The argument goes first.

### 61.4 The edge rule written as value 3 (2026-12-04 23:18Z)
Branch `claude/gpu-gap-discard`, commit 3277eefa58dda648eac309bb104ad65114cd860c on top of 7a7add23b; patch
`patches/DISCARDMASKED-v4-on-63c93bcff.patch` (all four commits; replaces v3), sweep data
`patches/DISCARDMASKED-v4-sweep.json`. `APPLE_AGX_DISCARD_MASKED=3` exactly, default off, under no define.
Values 1 and 2 are unchanged.
- Code: one function builds, per block, the union of the live-in sets of the targets of the three edge kinds
  of 61.3. Fail closed: a jump back to a block that is no loop header, or an edge that enters a loop's layout
  range from outside other than at the header, makes the function use value 1's table instead.
- Tests: the source test pins the three conditions (and that there are no others), the two layout checks and
  the fallback; compile test: value 3 changes hint-insensitive shape nowhere in 82 kernels, changes more than
  60 kernels, differs from value 1 on the three named kernels. 13 tests OK with the projection suite.
- Sweep (M), base fixture against a guarded fixture of this commit, 82 compute kernels: unset = base, 82 of 82;
  values 1, 3, 2 = discard bits only in 82 of 82 each (stripped listing, instruction count, code bytes,
  threads, half-registers, cache marks); marks 7648 / 21,727 / 24,088 = 21.2 / 60.2 / 66.8 per 100; every mark
  of value 1 is one of value 3, every mark of value 3 one of value 2, 82 of 82. Per kernel as in the corrected
  table of 61.3 (traversal 67.1, 97efffb3 63.4, b1db88bf 61.4, de951f8f 59.1, C4 70.2).
- Planet fragment shader (lift shape): unset = base; value 3: 4431 marks = 75.7 per 100, binary aa950b05,
  discard bits only (full check); nested with values 1 and 2.
- Against the scratch build of 61.3: same binary in 80 of 82 kernels, 2 marks fewer in total. Cause (I): the
  committed code treats a header without a jump back as a one-block loop, which adds its own successors'
  live-in for that block - stricter, never looser.
- Probe shaders at value 3: discard_if_c 9 marks (7e488185), discard_loop 8 (9c03c6b3), control 12 (a38f4b51);
  the hazard reads of 61.2a carry no mark.
NOT verified: a second reader of the three edge kinds; that parked threads resume only at block starts;
MSVC; hardware.

### 61.5 Value 3 after two reviews: patch v5 (2026-12-04 23:23Z)
Reviews: the architect read the three edge kinds and asked for kind (3) in its general form and for checks
that fail loudly; the GPU line read the backend's control flow (pinned source) and found no resume point that
is not the target of an edge, no `continue` in the backend, and two items to confirm in code.
Branch `claude/gpu-gap-discard`, commit 746a1067bbf5001ba68153389123c720fba625b5; patch
`patches/DISCARDMASKED-v5-on-63c93bcff.patch` (replaces v4), sweep `patches/DISCARDMASKED-v5-sweep.json`.
Changes against 61.4:
- Kind (3) general: source and block in one loop, target outside that loop on EITHER side, wherever the source
  lies. Marks it removes over the 82 kernels: 0 (M, scratch build with the old form of the clause next to the
  new one) - as the line predicted, such an edge does not occur; the clause stays.
- Edges = successor lists PLUS every jump an instruction names (break, break_if, jmp_exec any / none).
  FOUND by making the check an assert: in 9 of the 82 kernels an instruction jumps back to a loop header that
  has no successor entry for it (the jump back at the end of a body that always breaks; block 123 to header 7
  in the first case). My first version refused those functions; taking the named jump as an edge of its own is
  the conservative reading and needs no refusal. Effect: 78 marks fewer in 2 kernels (21,651 against the
  scratch rule's 21,729); the new marks are a subset of the scratch rule's in 82 of 82.
- Checks per function: a jump back goes to a loop header; two loops are nested or apart; a loop is entered at
  its header only. A failure prints "measure-d3d12-discard-edge-refused 1", trips an assert, and without
  asserts falls back to value 1's table. In the sweep: 0 refusals in 497 runs, with asserts active.
  DEVIATION from "fail the compile": in a build without asserts the function falls back and prints; it does
  not abort a shader compile inside a game. The marker makes it countable.
- The two confirmations (R, reference source of the pinned compiler):
  (a) the pass runs at agx_compile.c 3457, after agx_opt_empty_else (3447), agx_opt_break_if (3448) and
      agx_opt_jmp_none (3449). break_if removes the if, the break and the pop and inserts one break_if in the
      block after; empty_else removes the else instruction. Neither touches a successor list, so the edges are
      those the builder made; the moved break is still named by its instruction and counted as an edge.
  (b) fragment exports: lower_exports rewrites each export's source to its fixed register (its comment:
      for correct last-use tracking later), so the post-allocation liveness keeps the register live up to the
      export; the last read of an exported register is the export itself, which encodes nothing. No discard
      can fall on an exported value. Read, not tested separately; the planet shader's bits-only result holds.
- Threads that never resume (halt, fragment kill, sample mask): they wait on no edge and read nothing later;
  the line reads kill as a write of the sample mask with the lane still executing the same control flow, so
  it is an ordinary thread for this rule. Helper lanes of a 2x2 block: same control flow as real lanes,
  covered by liveness like them. Not read by me in the hardware notes; the line's reading.
- Tests 13 OK (source test now pins the edge list, the general clause, the three checks, marker and assert).
- Sweep (M): unset = base 82 of 82; values 1 / 3 / 2 discard bits only 82 of 82 each (full check);
  7648 / 21,651 / 24,088 marks = 21.2 / 60.0 / 66.8 per 100; nested 82 of 82. Five kernels unchanged from 61.4
  (traversal 67.1, 97efffb3 63.4, b1db88bf 61.4, de951f8f 59.1, C4 70.2). Planet shader: 4431 marks, 75.7,
  binary aa950b05, bits only, nested. Probes: 9 / 8 / 12 marks (7e488185, 9c03c6b3, a38f4b51); the hazard reads
  (r2 at 72, 80, 90 and at 6e, 7c, 8c, 9a) carry no mark.
NOT verified: MSVC; hardware; the check "break target = the enclosing loop's break block" is not coded (the
break's target is taken as an edge whatever it is, which the rule does not need to be a particular block).

### 61.6 Jump list completed after the line's check: patch v6 (2026-12-04 23:27Z)
The line compared my jump list with the opcode table of the pinned compiler: twelve opcodes carry a target,
I had five. Commit 3e569738b7a6bc2c7fbf00f49915b07ab9d4da9b on `claude/gpu-gap-discard`; patch
`patches/DISCARDMASKED-v6-on-63c93bcff.patch` (replaces v5), sweep `patches/DISCARDMASKED-v6-sweep.json`.
- All twelve are in the list: break, break_if (2), jmp_exec any / none / none_after, if (2), else (2),
  while (2). The test reads the pinned opcode table and fails if a fifth declaration with a target appears.
- jmp_exec_none_after: counted at its real destination, the block laid out after its target (M: its target
  is its OWN block in the kernels checked, so the destination is the next block).
- if / else / while: FOUND by the assert (65 kernels refused at first): their target field is unset on most
  and names the instruction's own block on others; only the if's is filled by instruction selection. The
  field adds an edge only when it names another block; their flow is in the successor lists. A jump of the
  other six kinds without a target still refuses the function.
- Result (M): same binary as v5 at value 3 in 82 of 82 kernels - the seven added opcodes change no mark.
  Everything else as 61.5: 21.2 / 60.0 / 66.8 per 100, discard bits only and nested sets 82 of 82, planet
  shader 75.7 (aa950b05), probes 7e488185 / 9c03c6b3 / a38f4b51, 0 refusals in 497 runs, tests 13 OK.
- The string "measure-d3d12-discard-edge-refused" is compiled into EVERY build that carries the patch (value
  3 is under no define): a feature marker, present by design in a standing build; only
  "measure-d3d12-discard-naive" is the diagnostic-class marker that must be absent there.
Tests when it is written: source test of the edge condition; the 82 sweep (discard bits only; marks of
value 1 a subset of value 3, value 3 a subset of value 2 - a set inclusion that any error in the rule's
direction breaks).

## 62. The remaining full barrier words after KIT-BAR3, class by class (2026-12-05, gap from 01:08Z)

Asked by the architect after EXP3098 (lean word 0x60001560 between application dispatches = KEEP; 174.2 lean and
60.9 full words per present). Sources: our barrier header and its projection at 63c93bcff
(`mesa/winsys/agx_win32_cdm_barrier.h`, `mesa/scripts/native-asahi-lean-cdm-barrier.py`); the b1 arm's user-driver
log of EXP3098 (`measure-d3d12-cdm-barriers`, `-cdm-jobs`, `-cdm-kinds`); Apple's G13 user driver of this host
(same source and caveat as section 21: macOS 27.0.1, not the J313's 15.7.8); the GravityMark 1.89 macOS app
installed on this host (selector strings of its engine library only). Address-level records stay untracked in
`.local/reference/agxmetal13_3-host-macos27/FINDINGS-F1.md`. M = measured, R = read, CA = confirmed in assembly,
I = inferred.

### 62.1 Where our full words are (M, b1 arm; 4808 of 4822 submits carry exactly this frame)

Per submit: 153 lean, 53 full (the kit's 174.2 / 60.9 are per present; about 1.15 submits per present).
206 launches in four compute jobs: 173 application dispatches and 33 driver launches.

| job | launches | app | driver launches (precompiled program number x count) |
|---|---|---|---|
| C0 | 149 | 128 | 0x13 x15, 0x14 x4, 0x3e x2 |
| C2 | 44 | 38 | 0x40 x1, 0x13 x3, 0x14 x1, 0x3e x1 |
| C4 | 6 | 1 | 0x40 x1, 0x3e x4 |
| C6 | 7 | 6 | 0x40 x1 |

Program numbers (I, not read from the 3042 build's generated enum): 0x13 / 0x14 = the two buffer-copy kernels
(they have these numbers in an older generated header of the same pinned Mesa); 0x3e = our indirect-stream
expansion kernel (seven per frame, split 2 / 1 / 4 like the counted draws of R1 / R3 / R5); 0x40 = one of our two
timestamp-query kernels (our four kernels follow Mesa's 62).

So the 53 full words per frame are:

| class | position | per frame |
|---|---|---|
| A | after a buffer-copy kernel (upload-ring copies kept in the compute job) | 23 |
| B | after a counted-draw expansion kernel | 7 |
| C | after a timestamp kernel at the head of C2, C4, C6 | 3 |
| D | after an application dispatch that is followed by a driver launch or ends the stream | 20 |

D = 173 dispatches - 153 lean pairs. At most 4 of the 20 are stream ends; by the fold's rule only C6 ends on an
application dispatch (I), so about 19 sit directly before a copy, expansion or timestamp kernel.

### 62.2 What Apple's driver writes at the corresponding positions

- Class D, dispatch before the end of a pass (CA, section 21 addendum 2b): the ordinary word (0x60000160, or
  0x60001560 after a kernel that used textures), then one fixed word 0xA0000000, then the terminator. No wider word.
  0xA0000000 is control-stream block type 5; Asahi's list ends at type 4 and neither Asahi nor we write it.
  What it does: not known.
- Class D, dispatch before a driver kernel, and the driver kernel's own barrier (CA for the call structure): the only
  driver kernel Apple inserts into an application compute pass is its indirect-dispatch helper; the helper's inserter
  calls the ordinary barrier encoder twice and its caller once more. That encoder can write only the two ordinary
  words. So around its own helper kernel Apple writes 0x160 / 0x1560, never more.
- Class A, buffer-to-buffer copy (CA): Metal's blit copy is a compute kernel in Apple's driver too. The copy is
  split into up to three launches (head, aligned body, tail). Barriers:
  - current path: a mode byte of the blit context selects. Mode 1: an overlap tracker compares the copy's source
    and destination address ranges with the earlier copies of the pass; only if it reports a dependency is one
    ordinary barrier written BEFORE the copy; nothing after it. Any other mode: no check, one ordinary barrier
    AFTER the copy's launches. Which mode a blit encoder gets: not read.
  - older path: the same tracker; on a dependency the fixed word 0x60000160 before the copy.
  - No word between the up-to-three launches of one copy.
  So Apple orders copies by address-range overlap and never writes more than 0x1560 for them.
- Class B, counted indirect draws: Apple has no expansion kernel here. Its indirect-command-buffer execution
  calls no compute launch (CA, section 22). Position does not exist on Apple: nothing.
- Class C, timestamps: the encoder's counter-sampling method is a short stub that jumps elsewhere; where it lands
  and whether a kernel or barrier is written: NOT READ.
- Nowhere: 0x600fffff (section 21). The widest compute barrier word in the driver stays 0x600001fe, written only by
  the three explicit strong barriers of 21 addendum 2c, none of which is on these paths.

### 62.3 Serial or concurrent for GravityMark: decided from binaries (R + CA)

- App side (R): the engine library of GravityMark 1.89 on this host holds the selector `computeCommandEncoder` and
  no selector containing "DispatchType" and no `computeCommandEncoderWithDescriptor:`. The main executable has
  none either. It also holds `memoryBarrierWithResources:count:`, `dispatchThreadgroups...` (direct and indirect),
  `executeCommandsInBuffer:indirectBuffer:indirectBufferOffset:`, `copyFromBuffer:...toBuffer:...` and
  `sampleCountersInBuffer:atSampleIndex:withBarrier:`.
- Driver side (CA): the plain creation method stores 0 in the dispatch-type field of the encoder configuration; the
  method with a dispatch type stores 1 only when asked for the concurrent type.
- So GravityMark's compute passes are SERIAL on Apple: one ordinary barrier word after every dispatch, exactly the
  count we now write lean. Section 21's open branch ("if it uses a concurrent encoder ...") is closed: Apple gets
  no saving from omitted barriers in this benchmark. A macOS session is not needed for this question; a Metal
  capture would only confirm it.
- Limits: a selector built from pieces at run time would not show in strings (no sign of it); the app's selector
  list says what it can call, not what it calls per frame (whether its per-frame uploads are blit copies or direct
  writes into shared buffers, and whether its counted draws use the indirect command buffer, need the trace).

### 62.4 What follows for us, and what is not proven

- Every class of position where we still write 0x600fffff has an Apple counterpart of at most 0x1560, or no
  counterpart at all. The texture rule of 21 addendum 2a (0x1560 after a kernel that touches textures, else 0x160)
  is the only widening Apple applies.
- Size (I): EXP3098 saved 0.185 ms per frame for 174.2 words per present, 1.06 microseconds per word. If the
  remaining 60.9 cost the same each, the ceiling is about 0.065 ms per frame; at the kit's 0.05 KEEP threshold.
  The per-word cost after a tiny copy kernel may differ from the cost after an application kernel: not measured.
- NOT PROVEN:
  1. that the ordinary word is enough at the END of a stream when the next job is a render that reads what the
     compute wrote. Apple writes 0xA0000000 there and we do not know its meaning; EXP3098's suite covered only
     dispatch-to-dispatch words. This is the risky class (4 per frame) and the smallest.
  2. that the ordinary word is enough before the expansion kernel's output is fetched by the render's vertex
     stream (class B has no Apple counterpart, so no Apple evidence either way).
  3. the program numbers of 62.1 (inference from counts and an older header).
  4. the J313's macOS 15.7.8 driver may differ from this host's build.
  5. class C on Apple.
- If the architect wants an experiment, the split by risk is: (i) classes A, C and the D words before a driver
  kernel inside a stream (about 45 per frame, Apple evidence CA for A and D); (ii) class B; (iii) stream ends, with
  or without the 0xA0000000 word, last and alone. The existing switch cannot express this: mode 1 keys on
  "both launches are application dispatches". A per-class mask would be new code in the barrier header, same
  in-place rewrite mechanism. Not written.

## 63. C4 and R5's 3D stage: one candidate each for the load-scaled excess (2026-12-05 01:17Z)

Asked by the architect. Nothing new was built: both candidates are already written and measured offline (sections
31-36); this section sizes them against the regression of section 23 and adds two facts read today. No hardware.

Excess to explain (M, section 23): C4 slope 1.09-1.10 plus +0.08..0.10 ms constant (ours 2.12 against 1.86 ms);
R5's 3D stage slope 1.22-1.25 with a negative constant (about 0.35 ms proportional at the mean).

### 63.1 C4

- Candidate: LAYER-LICM v2, per-loop form (branch `claude/gpu-gap-layerlicm`, commit 781adfcf0;
  `patches/LAYERLICM-v2-on-po1-veclicm.diff`; switch `APPLE_AGX_LAYER_LICM=1`, default off, under the keep rule).
- Source backing (M): the shadow-sampling loop is where both sides spend the kernel; our inner body is 48.3
  instructions against Apple's 43.6 (ratio 1.108, the measured slope is 1.09-1.10). The difference is the array-layer
  round and clamp recomputed in every iteration (Direct3D needs the clamp; Apple converts with one instruction and
  no clamp). The switch moves it before the loop: 48.3 -> 44.9, half-registers 207 and threads 512 unchanged,
  one kernel of the 82 changes.
- Predicted size (I): the body gets 7.0 % shorter. If kernel time follows executed inner-loop instructions: about
  0.13 ms of C4's 1.9 ms loop-proportional time; registered range 0.05-0.15 ms on C4 exact. Residual after it:
  44.9 / 43.6 = 3 %, of which 2 instructions per body are the factor regrouping of section 31 row 3 (not written).
- Excluded today (M, Apple's listing of the C4 kernel): register pressure is NOT the cause. Apple's kernel uses
  registers up to r106 (at least 214 half-registers) with no stack operation; ours uses 207. We are not at a lower
  thread count because of a worse allocation here.
- The constant +0.08..0.10 ms has its own explanation (I, from 62.1 and 16.1): C4's job holds five driver launches
  that Apple's encoder does not have, the four folded expansion kernels of R5's counted draws and one timestamp
  kernel. At 16.1's 0.017-0.025 ms per folded kernel the four cost 0.07-0.10 ms. So C4's constant is R5's
  expansion work booked on C4, not the lighting kernel. Its lever is section 35's (one expansion launch per pass
  instead of four); not written.

### 63.2 R5's 3D stage

- Candidate: LAYER-LICM v2, shared-head form, on the planet fragment shader (same commit and switch; the keep rule
  picks this form for the shader because the per-loop form costs a thread step).
- Source backing (M): the planet shader's innermost loops are the same shadow helper; ours 45.7 per body against
  Apple's 40.8 (ratio 1.12). The shared head brings it to 42.8 with 231 half-registers and 448 threads unchanged
  (49 round-and-convert heads become 17; each sample's clamp and 16-bit copy stay in the loop).
- Predicted size (I): bodies 6.3 % shorter; up to 0.12 ms of the 1.9 ms stage, registered range 0.03-0.12 ms. That is
  at most a third of the 0.35 ms.
- What is left and whether binaries can name it:
  - 42.8 against 40.8 per body: the clamp and copy. Removable only with the hardware facts of the probe in 34 / 37
    (does the texture unit clamp the layer, does the conversion honour its rounding mode). With all three the body
    reaches Apple's; up to a further 0.09 ms (I).
  - Register traffic outside the innermost loops: ours 60 swaps and 143 moves in the two outer bodies, Apple 3 and
    29 (section 27); Apple pays 62 stack operations instead, none inside a middle or inner loop. This is allocator
    work (the line's PS-RA). Its SIZE cannot be named from binaries: it depends on how often the outer and middle
    bodies run per pixel, and no instrument on either side gives trip counts.
  - Thread count: Apple's shader fills the register file to r127; ours stops at 231 half-registers. Not our
    handicap by this count (I: Apple's thread table is not known to me).
  So for the two thirds that LAYER-LICM does not reach I can name the owner (allocator traffic in the outer
  bodies) but not a size, from binaries alone.

### 63.3 One arm, both groups

Both candidates are one switch, so one arm reads both: `APPLE_AGX_LAYER_LICM=1` against off on a build that
carries commit 781adfcf0 (not integrated; the line would have to take the patch). Prediction registered here:
C4 exact -0.05..-0.15 ms, R5 3D -0.03..-0.12 ms, nothing else moves. The moved code is unchanged arithmetic, so
the correctness gate is the suite's array-texture steps plus GravityMark's image check.
NOT DONE / NOT PROVEN: hardware; the planet shader's numbers come from the fixture lift, which is one instruction
off the guest receipt (36); no pinned test for the fragment path; the pairing "kernel time follows inner-loop
instructions" is an assumption (the line's executed-count ratio for C4 was 1.06-1.07); the 0.017-0.025 ms per folded
kernel is 16.1's model, which was wrong in sign on KIT-STHR's grid question (35) though not on the per-launch cost.

## 64. Does time follow instruction count? Past results against two static predictors (2026-12-05 02:56Z)

Asked by the architect after EXP3099 (VEC-LICM DROP). Sources: `l1-summary.txt` of EXP3084 and EXP3099, the ledger
entries of EXP3083 / EXP3085 / EXP3089, GPU_CURRENT_STATE for EXP2324 (cut ladder), EXP3023 (k48 mutations on Apple's
binary), EXP3048 (transplants); static counts made today with the fixture on the 3042 source (`APPLE_AGX_SCHED_ROW=0`
for "before C-ROW", `APPLE_AGX_VEC_LICM` for VEC) and on the oracle listings, one counting script for both sides.

Answer: (b) with a partial (a). No static predictor fits the SIZES. Instruction count is refuted as a predictor for
the C0 kernels. One static feature fits the sign and the zero / non-zero of every counted result and the sizes
within a factor of three: the number of device-load ISSUE RUNS.

Definition. Issue run = a maximal run of adjacent device-load instructions. Break = a second or later run inside
one group of loads collected by the same wait(s), i.e. another instruction sits between two independent loads.

### 64.1 Static counts (M), whole kernel: device loads / issue runs

| kernel | ours before C-ROW | ours 3042 | Apple twin |
|---|---|---|---|
| k48 97efffb3 | 69 / 69 | 69 / 42 | m207 73 / 39 |
| k49 b1db88bf | 71 / 71 | 71 / 55 | m208 74 / 39 |
| traversal 7aa43c6c | 54 / 54 | 54 / 54 (C-ROW leaves the listing identical) | m183 53 / 22 |
| de951f8f | 88 / 88 | 88 / 58 | m205 87 / 43 |
| C4 bdb1944a | 92 / 91 | 92 / 91 (identical) | m164 62 / 28 |
| planet fragment shader | - | 187 / 162 (C-ROW is compute only) | m245 137 / 61 |

Apple's compiler issues the loads of a group back to back: breaks 0, 0, 0, 1, 1, 1 in the six listings. Ours at
3042: 4, 5, 22, 8, 55, 78. VEC-LICM and PO1 change neither loads nor runs in the four C0 kernels (M).

### 64.2 Results against the two predictors (ms per launch unless marked)

"Run rule" = dT / T = 0.375 x (change of runs / runs), the factor fitted on row 1 only.

| # | result | instructions | runs | measured | instruction rule | run rule |
|---|---|---|---|---|---|---|
| 1 | C-ROW k48 (EXP3084) | 0 | -27 of 69 | -0.1069 (0.7299 -> 0.6229) | 0 | fitted |
| 2 | C-ROW k49 | -6 | -16 of 71 | -0.0079 (0.2610 -> 0.2531) | ~0 | -0.022 |
| 3 | C-ROW traversal | 0 | 0 | +0.0004 | 0 | 0 |
| 4 | C-ROW de951f8f | 0 | -30 of 88 | -0.013 same boot (neutral); -0.087 / -0.096 promotion boot (INVALID) | 0 | -12.8 % of its time |
| 5 | VEC k48 (EXP3099) | body 172 -> 144 | 0 | -0.0010 | up to -0.025 (loop + pre-loop = 0.155 of 0.794, EXP2324) | 0 |
| 6 | VEC k49 | body 177 -> 149 | 0 | -0.0015 | same order as row 5 | 0 |
| 7 | VEC de951f8f | body 874 -> 850 (-2.7 %) | 0 | -0.0128 / -0.0180 | -2.7 % | 0 |
| 8 | PO1 (EXP3089), frame | 0 in the four | 0 | +0.0023 | 0 | 0 |
| 9 | m183 for our traversal (EXP3048), frame | body 602 vs 561: Apple LONGER | -32 of 54 | -0.3185 of about 1.81 | Apple slower | -0.40 |
| 10 | EXP3023 M2: an add before each load in Apple's k48, 30 sites | +30 | +30 breaks | +0.0941 | - | 0.0031 per break; row 1 gives 0.0040 |
| 11 | EXP3023 M4a / M4b: extra instructions in / before the loop | more | 0 | NONE | slower | 0 |
| 12 | EXP3023 M1: wait split | 0 | 0 | NONE | 0 | 0 |
| 13 | EXP3023 M3: cache and discard marks removed | 0 | 0 | +0.0207 of 0.5416 | 0 | 0 |

- Instruction rule: wrong in rows 1, 5, 6, 9, 11 (zero where 15 % was measured; 25 times too large in row 5;
  wrong sign in row 9). Right only in row 7.
- Run rule: right sign and right zeros in rows 1-6 and 8-12. Sizes: row 2 over by 2.8 times, row 9 over by 1.26,
  row 4 between its two readings. Rows 1 and 10 price one break in k48 independently at 0.0040 and 0.0031 ms.
- Residuals the run rule leaves: row 7 (-0.015, unexplained); row 13 (the hint term, 3.8 % of k48, a separate and
  smaller effect); Apple's binary against ours AFTER C-ROW: k48 0.6229 vs 0.5416 = 0.081 where 3 runs predict
  0.017; k49 0.2531 vs 0.1759 = 0.077 where 16 runs predict 0.028 (cross-boot). About 0.11 ms on k48 + k49 is
  explained by neither count.
- My own miss: rows 11 and 12 were on record since 2026-11-27 and already said that added instructions cost
  nothing in k48. VEC-LICM's null was predictable from them; 17.3 and 20 did not weigh them.

### 64.3 Predictions

- LAYER-LICM on C4: loads 92, runs 91 with the switch off and on (M, fixture). Run rule: 0.00. The range registered
  in 63.3 (C4 -0.05..-0.15, R5 3D -0.03..-0.12) rests on the instruction rule alone and is WITHDRAWN as my
  expectation. What still speaks for it is one point each way: row 7, and the cross-system ratio (our inner body
  48.3 vs 43.6 = 1.108 against a slope of 1.09-1.10). C4's hot loop holds no device load (one texture sample and
  one wait per iteration on both sides), so the run rule has nothing to measure inside it, and no past result
  tests an instruction-only change in a direct full-grid kernel. A LAYER arm is therefore a test of that regime,
  more likely near zero than in the old range. Not worth a kit of its own; a spare arm at most.
- DISCARD value 3: instruction stream unchanged, so both rules say 0. The only measurement of the hint term is row
  13: removing cache AND discard marks from Apple's k48 cost 0.0207 ms (3.8 %). Ours already carries cache marks
  and value 3 sets fewer discard marks than Apple. So k48 at most -0.02; pro rata over the four heavy C0 kernels
  at most about -0.11 (I); expected well below that, likely under the 0.05 keep line. The existing m183 blobs with
  the marks cleared are the cheaper way to size it before a compile-wide kit.
- What the run rule ranks first instead: the breaks C-ROW does not remove. Above Apple's count: traversal 32
  (measured gap 0.3185; C-ORDER's rounds returned 0.024 of it), C4 63, planet fragment shader 101, k49 16,
  de951f8f 15, k48 3. Why C-ROW leaves traversal and C4 identical (keep rule refusing, or the form not matching)
  is not traced; that is an offline question. C-ROW on the planet shader was "not tested" in section 12; the
  fixture lift now compiles it and shows 78 breaks.

NOT VERIFIED: every count is static, not executed (C4's and the planet shader's breaks sit in outer bodies, their
hot loops have none, so no size follows); thread populations of the indirect C0 kernels are in no receipt; rows
9, 10 and the after-C-ROW comparison are cross-boot; the C-ORDER arms were not counted; "before C-ROW" is the 3042
source with the switch off (k48 801 instructions as the receipts, k49 810 vs 804), not the 3022 package.

### 64.4 Why C-ROW leaves C4 and the traversal unchanged, and an arm that needs no build (2026-12-05 02:57Z)

Traced with the fixture's keep receipt on the 3042 source (M):

- C4 (bdb1944a): the C-ROW compile exists and is REFUSED for instruction growth: 3450 -> 3458 (+8, 0.23 %), waits
  and threads unchanged. C-ROW alone allows no growth; rows 5, 6 and 11 of 64.2 say that growth of this size
  costs nothing while the breaks it removes do.
- Traversal (7aa43c6c): C-ROW alone changes nothing countable (waits 54, instructions 1120, not kept). With C-ORDER
  the variant has waits 54 -> 46 and 1112 instructions and is still not kept; which clause refuses it (registers,
  by the rule's text) is not traced.
- The row pass moves only a fill of at most two instructions (its gap constant), so longer fills between
  independent loads stay.

C4 with the existing diagnostic switches `APPLE_AGX_SCHED_ORDER=1 APPLE_AGX_SCHED_ORDER_TAGS=bdb1944a` (C-ORDER
plus C-ROW, kept under C-ORDER's 1/32 allowance): 3447 instructions, 207 half-registers and 512 threads unchanged,
waits 103 -> 96, issue runs 91 -> 47 (Apple 28), breaks 55 -> 13. The tag list limits it to this kernel (another
tag gives the standard listing, hash-checked). The three innermost shadow loops are unchanged (46 instructions,
one wait each). C4 was in no arm of EXP3083: its C-ORDER arms were tagged to k48, k49, traversal and de951f8f.

So one arm on the STANDING 3042 package, no build, reads the run rule on a direct full-grid kernel: those two
variables on against off, C4 exact. Prediction: the run rule's arithmetic gives -18 %, which cannot be right
because the breaks sit outside the hot loops; I register 0.00..-0.17 ms (the upper end is C4's whole proportional
excess against Apple) and "nothing else moves". Below 0.02 the run rule does not carry over to C4 and C4's excess
is the hot loop's own; above 0.05 the no-growth clause of C-ROW's keep rule is the next thing to change.
NOT VERIFIED: that package 3042 honours both variables (they were diagnostic switches at 3035; not checked in the
3042 binary); the guest compile against this fixture compile; any hardware.

## 65. Traversal: why 54 loads are 54 runs and Apple's 53 are 22 (2026-12-05, during EXP3100, file reads only)

Asked by the architect. Read: our 3042 traversal listing as compiled for section 64 (1118 instructions, all of it)
and Apple's m183 listing up to the end of its second region (the loop part of m183 was NOT re-read today; its
counts are the script's, section 64.1). No shell: one command of mine ran at 03:22:03Z, after the 03:17:00Z stop
(a clock read and a text search of one scratch file); nothing after it.

### 65.1 Item 1 (C-ORDER compiles of EXP3083 against the run rule): NOT DONE, needs the shell

The compiles of EXP3083 are of source 044a96b5d; on the 3042 source the traversal's C-ORDER variant is not kept,
so the fixture I have prints the standard listing. What the records say: C-ORDER merged wait rounds (traversal
12 -> 2, k49 14 -> 11, k48 1 -> 0) for -0.024 / -0.002 / -0.005; it left the index adds between the loads, which is
the reason C-ROW was written afterwards. So it probably did not cut runs, but that is not counted. At GAP OPEN:
build the fixture at 044a96b5d, count runs in the four tagged compiles. If runs fell materially there, the run
rule is refuted and I will say so.

A second test of the rule that needs no build is already on record and goes AGAINST it in part: the cut series
(EXP3070 / EXP3076) found the transplant's gain spread evenly over the kernel's three regions (EXP3076 at one launch
position: first cut 0.0296, second cut 0.0612, full 0.0902; read as cumulative that is 0.030 / 0.032 / 0.029). Region 2 holds 3 of our device-load runs against Apple's 3 loads in 2 runs. One run
cannot carry a third of the gap. So in the traversal the run rule can own at most regions 1 and 3, about two
thirds of 0.3185; region 2's third is something else (its visible difference is group-memory traffic: scalar
indexed stores against Apple's vector stores, and the stores were priced at 0.022 by EXP3055).

### 65.2 Item 2: what Apple does (CA, m183 regions 1 and 2)

Apple's runs there: 1, 3, 4, 7, 3, 4, 4, 3 loads (region 1), 2 and 1 (region 2). Four things make them:

1. Index adds sit ABOVE the first load of the group, and usually above the conditional jump that guards the
   block: the adds run for every thread, the loads only inside the guarded block. No load is speculated across a
   branch in these regions.
2. For a computed 64-bit base Apple uses the load form "register pair + immediate index" (offsets 8, 9, 10, 11
   from one pair): no add at all. Ours always passes the index in a register, so every constant offset is an add.
3. A value needed for several addresses stays in a register (the instance index extracted once from the header
   word). Ours re-reads it from group memory and multiplies again in front of the load, twelve times.
4. All independent loads of a block go out in one run even when their consumers are far apart; results are parked
   in registers (Apple reaches r41 in region 1, ours r31) and the group stores come after the run.
Not seen: wider loads replacing several, loads issued on both sides of a branch.

### 65.3 Item 2: our 54 single-load runs by the reason each does not join its neighbour (R, by hand)

Of the 53 places where one run ends and the next begins:

| class | count | where |
|---|---|---|
| A. address ready, one or two pure adds between two loads of one wait group (C-ROW's own form) | 20 | region 1: 12; loop: 8 |
| B. address ready, same block, but the load is placed after a wait, after group stores, or behind a group-memory re-read + multiply of the instance index | 12 | region 1: 9; region 2: 1; loop: 2 |
| C. true dependency: the address comes from the previous load's result | 5 | 1 in region 1, 4 in the loop's node chain |
| D. block boundary: the load is guarded by a test, or follows a join | 16 | - |

Removing A and B leaves 22 runs, exactly Apple's count, without speculating any load. So Apple's grouping is what
is reachable inside blocks; classes C and D are not differences between the two compilers.

### 65.4 Item 3: the smallest change

Class A is the largest non-dependency class, and it is the form C-ROW already rewrites. C-ROW exists, is on for
this kernel, and its result is refused: the receipt gives "kept 0, waits 54 -> 54, instructions 1120 -> 1120".
So the refusing clause is not instructions, waits or threads. HYPOTHESIS (I, not checked - the receipt does not
print registers): it is the register clause. The kernel's register peak (r39) is inside the loop at a pair of
class-A loads; lifting their two adds above the first load needs one more register exactly there; the keep rule
judges the whole function, so one block at the peak vetoes the rewrite in the nineteen other places.

Change: apply the row rewrite per block under the same keep rule - leave out the blocks whose rewrite raises the
function's register count, keep the rest. Nothing new in the scheduler; the keep rule's clauses stay as they are.
- Predicted runs: 54 -> 35..37 (class A's 20, less the one or two pairs at the peak); loads, waits and threads
  unchanged, registers not above today's by construction.
- Time, RULE-BASED: 0.375 x 18/54 of about 1.81 ms = -0.23 ms per frame. That is the rule's arithmetic and is too
  high: by 65.1 at most two thirds of the 0.3185 gap sits where runs differ, class A is 20 of the 32 runs, and the
  line measured our in-loop load forms on Apple's binary at under 0.05. My registered range: -0.03..-0.14.
- Difference from SPEC1: SPEC1 moves a guarded LOAD above its branch (class D); this moves no load across a
  branch. Difference from C-ORDER: C-ORDER chooses which loads go before a wait (rounds, class B in part) and
  splits memory chains; this leaves every load and wait where it is and moves only adds. It is the SAME lever as
  C-ROW, not a new one - and it is not closed, because C-ROW's form has never run on the traversal (EXP3084's
  traversal rows are zero since the compile was not kept).
- Class B (12) is the second step, not this one: its largest part is the instance index re-read from group
  memory in front of the load, which belongs to the existing shared-load CSE across blocks, not to scheduling.

NOT PROVEN: the register-clause hypothesis (first thing to read from the fixture at GAP OPEN: registers of the
refused variant, and which block holds the peak); the class counts are by hand from one listing, not by script;
Apple's loop part not re-read; item 1; whether the per-block form costs compile time beyond one extra compile;
any hardware.

## 66. Items 1 and 2 answered from the fixture; C-ROW per block written (2026-12-05 04:26Z)

### 66.1 Item 1: the C-ORDER compiles of EXP3083 did NOT cut runs - no refutation (M)

Fixture built from 044a96b5d, each kernel with and without `APPLE_AGX_SCHED_ORDER=1` + its tag:

| kernel | instructions | waits | device loads / issue runs | measured in EXP3083 |
|---|---|---|---|---|
| k48 | 801 -> 787 | 70 -> 68 | 69 / 69 -> 69 / 69 | -0.0051 |
| k49 | 810 -> 803 | 74 -> 70 | 71 / 71 -> 71 / 71 | -0.0019 |
| traversal | 1118 -> 1110 | 54 -> 46 | 54 / 54 -> 54 / 54 | -0.0242 |
| de951f8f | 1212 -> 1212 | 85 -> 84 | 88 / 88 -> 88 / 88 | invalid in that kit |

C-ORDER merged waits and removed a few instructions; every load stayed its own run. The run rule predicts zero
for all four and the measured changes are 0.7 %, 0.7 % and 1.3 % of the kernels' times. The rule is not refuted
by this kit. Side reading: eight waits fewer in the traversal are worth 0.024 ms, so waits are a small term.

### 66.2 Item 2: the refusal reasons, read from the keep rule's inputs (M, a6d58b5c2 with a temporary print)

- Traversal: the C-ROW compile differs, waits 54 / 54, instructions 1120 / 1120, threads 1024 / 1024,
  half-registers 87 against 79. The register clause alone refuses it. Hypothesis of 65.4 confirmed.
- C4 (bdb1944a): half-registers 207 / 207, threads 512 / 512, instructions 3458 against 3450. The no-growth
  clause alone refuses it.

### 66.3 C-ROW per block

Branch `claude/gpu-gap-crow-block`, one commit 2884cabb3b12b5e287cb7a06d8724ea9c26729de on a6d58b5c2; patch
`patches/CROWBLOCK-v1-on-a6d58b5c2.patch` (sha256 61b305f45a5a21b4f8695b5ca56e92e7e0603b2fff29829be3e782729d7ca1e6),
sweep `patches/CROWBLOCK-v1-sweep-a6d58b5c2.json` (sha256 aabddc9828d8e954b1224f99faff05de3deccaa5245025f0d137632c174c88be).
One script (`native-asahi-latency-schedule.py`), new `tests/test_sched_row_block.py`, one pin moved in
`tests/test_d3d12_latency_schedule.py` (three fields appended to the compiler context).

- Switch: `APPLE_AGX_SCHED_ROW_BLOCK=1` exactly, default off, read once. Acts only when the whole-function C-ROW
  compile of a compute function was refused.
- Rule: start with no block rewritten; add the rewritten blocks one at a time in block order; a block stays only
  if the compile with it holds every clause of the existing keep rule (threads, spills, fills, scratch, waits,
  half-registers, instructions). The result then goes through the unchanged rule, the RC122 comparison included.
  At most 256 row-pass visits per function can be masked; a function with more is left to the old rule.
- Cost: one extra compile per rewritten block, only for refused functions. Host, all 82 kernels: 1.7 s -> 2.3 s
  in total, C4 alone 0.56 s. Not measured on the guest.
- No receipt of its own: the existing order-keep receipt shows "kept 1" for a per-block result.

Sweep over the 82 captured compute kernels (M):
- switch unset = unpatched a6d58b5c2 byte for byte, 82 of 82; value "2" = unset, 82 of 82.
- switch on changes 6 kernels, none worse in any field (instructions, code, half-registers, threads, spills,
  fills, scratch, waits, loads all equal; runs lower):

| kernel | runs off -> on | instructions | half-registers | threads |
|---|---|---|---|---|
| traversal 7aa43c6c | 54 -> 35 | 1118 | 79 | 1024 |
| C4 bdb1944a | 91 -> 55 | 3450 | 207 | 512 |
| 9f0d0b9d | 75 -> 47 | 860 | 127 | 832 |
| 9726b186 | 46 -> 36 | 1149 | 127 | 832 |
| ff3ed609 | 6 -> 5 | 229 | 39 | 1024 |
| b1f151e3 | 7 -> 6 | 241 | 39 | 1024 |

- k48, k49 and de951f8f do not change: their whole-function C-ROW compile is already kept, so the per-block path
  is never entered. The other 73 are unchanged as well.
- Issue runs summed over the 82 (1264 device loads): kill switch 1250, default 973, switch on 878.

Tests: the new test fails on the unpatched script (2 failures: rule text; the traversal keeps 54 runs) and passes
with the patch (4 of 4). `test_d3d12_latency_schedule`, `test_sched_row`, `test_sched_order`: 23 of 23 pass.
It pins: off and any value but "1" = default for all 82; on = nothing worse and runs never higher for all 82;
traversal <= 37 runs and C4 <= 60; the three whole-kept kernels unchanged; default runs <= kill-switch runs.

Prediction for the BEFORE (registered in 65.4, unchanged): traversal -0.03..-0.14 ms per frame; the run rule's own
arithmetic for 19 of 54 runs is -0.24 and is an upper bound I do not believe, because the cut series puts a third
of the transplant gap in region 2, where the runs differ by one. C4 now changes in the same arm (91 -> 55): by
64.4 its registered range is 0.00..-0.17, breaks outside the hot loops. The arm therefore reads two kernels; they
are separable by job (C0 against C4). 9f0d0b9d and 9726b186 are C0 / C2 kernels I have not placed in the frame.

NOT DONE / NOT PROVEN: MSVC compile (three thread-local objects and a memcpy added in existing files); the full
host suite; a CHANGES.csv row; the guest compile against the fixture compile; compile time on the guest; which
jobs launch 9f0d0b9d and 9726b186; any hardware. Class B is not started, as ruled.

## 67. C-ROW per block on the 3048 commit: reference replay and FNV prediction set (2026-12-05 05:37Z)

The GPU line's 3049 merge was not on any local branch at 05:35Z, so there was nothing to compare yet. I made the
reference it can be compared with: 2884cabb3 cherry-picked on 687f373f5 (3048), no conflict
(`claude/gpu-gap-crow-block-3048`, 455e9ddefc688cc16926b1a3f814955ab8308c9a). Blob ids of the three files:

- `drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py` f80848993d1ae3807a955c1cfd864e83344eabcf
- `tests/test_sched_row_block.py` 70d57abfd9e93e1d28f34a3f7b7dd481fe9a1d8c
- `tests/test_d3d12_latency_schedule.py` 024319330cc7ca6e8fc27eb63b325efda354e561

A 3049 merge with the same three blob ids is my patch exactly; no recount is needed in that case.

Host fixture sweep of the replay, 82 kernels (M, `patches/CROWBLOCK-v1-sweep-687f373f5.json`):

- switch unset = unpatched 687f373f5 for 82 of 82 (binary FNV); value "2" = unset for 82 of 82;
- switch on changes the same 6 kernels, none worse: traversal 54 -> 35, C4 91 -> 55, 9f0d0b9d 75 -> 47,
  9726b186 46 -> 36, ff3ed609 6 -> 5, b1f151e3 7 -> 6; runs total kill 1250, default 973, on 878;
- every field of every kernel (instructions, code, threads, registers, spills, fills, scratch, loads, waits, runs,
  FNV) in the three modes equals the sweep on a6d58b5c2: 3048's own changes do not move any compute compile.

Tests on the replay: `test_sched_row_block`, `test_d3d12_latency_schedule`, `test_shader_binary_receipt`,
`test_discard_masked`: 21 of 21 pass.

FNV prediction set for the chk-off / chk-rb pair: `patches/CROWBLOCK-v1-fnv-on-687f373f5.tsv` (kernel, code
bytes, FNV off, FNV on, runs off, runs on, changed). Expected on hardware: 76 kernels with the same FNV in both
arms, 6 with a different one (traversal 91b74ac6 -> 05be9b72, C4 4627118d -> 824dd1ea).

NOT PROVEN: that the guest compile equals this fixture compile (the fixture uses `--soft-fault-loads` and the
captured root views). The chk-off arm is the check: if its receipts do not match the fnv_off column on the
unchanged kernels, the fnv_on column is not a valid expectation and only "6 differ, 76 equal" stands. The
fixture's "code" column is the COST field; I did not check it equals the receipt's bytes field. MSVC, the full
host suite and the CHANGES row are still the line's.

## 68. EXP3103 aNCD gate FAIL: one near-zero rotation entry, not a changed read (2026-12-05 07:50Z)

Question (architect): the NCD blob failed the hardware output gate; which values differ, and does clearing "cache"
change what an operand reads. Source: `.local/experiments/EXP3103-hint/evidence/gate/k48gate-{aF,aND,aNCD}.bin`,
decoded offline with `tools/agx_trav_gate.py` of gpu/hint-replace (its own pairing, launch position 2, the run's
UMD log), with the float comparison replaced by a printing one. All M.

What failed. The verdict line is `FAIL (records differ (w6 sign))`, `OUTSIDE w6 signx1`: exactly one float word
of one record, out of 39793 records. Everything else in the aNCD arm passes the same rules as aF and aND:
record and leaf counters equal between our compile and the blob (41245 / 2104), leaf records equal, every id and
integer word equal, and the operand-scale distribution is the same as in the two passing arms (p50 0.25, p99
1.00, max 2.00 ulp of scale in all three).

The record: id 5, integer words 0x150322 0x1725 0x50001 0x0, composition depth 5, word 6 (rotation row 0,
column 2).

| | row 0 (rotation x3, translation) |
|---|---|
| our compile | -0.0219019484, -1.68182135, +4.56305571e-08, -2902.94922 |
| NCD blob | -0.0219019484, -1.68182135, -1.11801208e-08, -2902.94897 |

The two values differ by 5.68e-08 = 0.48 ulp of the row scale (1.68). The registered bound for a rotation entry
at depth 5 is 16 x 5 = 80 ulp. The entry is a cancellation residue at zero; the two compiles round it to
opposite sides. The gate's sign test runs before the magnitude test and has no zero neighbourhood, so it fails
a difference that is 160 times inside the bound.

Why only the NCD arm. The same record key exists in all three gate files; it is a rotating instance and the
gated launch is a different frame in each arm (142 / 143 / 143, record counts 39752 / 39690 / 39793):

| arm | word 6, our compile | word 6, blob |
|---|---|---|
| aF | 0.193822622 | 0.193822607 |
| aND | 0.116891794 | 0.116891749 |
| aNCD | 4.56305571e-08 | -1.11801208e-08 |

In aF and aND no rotation word of any record lies within 1e-6 of zero on either side, so the sign test could
not fire there. In aNCD exactly one does, and it is this one. The other five differing words of the same record
differ in the last digits, as they do in aF and aND.

Answer. The gate data does not show that clearing "cache" changes what an operand reads. A source read from a
different place would give gross differences or different integer words and counters; there are none in 39793
records and 2104 leaves. The FAIL is a false positive of the sign rule, produced by the scene (an entry passing
through zero in the gated frame), and it would hit the m183 blob itself on the same frame: the difference is of
the same size as the fused / unfused rounding differences the gate already accepts.

Proposed gate correction (the tool is the GPU line's; text only): a sign difference is OUTSIDE only if
|b - c| exceeds the same C x depth x ulp(scale) bound; otherwise it is counted under the bound like any other
word. With that rule the stored k48gate-aNCD.bin reads PASS_FLOAT_OPSCALE (checked by running the decoder with
the sign test removed: same verdict path as aF and aND). The stored file can be re-read; no bench time.

NOT PROVEN: one launch per arm is a functional check of the paths that launch took, as for every other blob.
I did not read the pinned compiler or the kext for the meaning of the cache bit; the statement rests on the
hardware outputs only. Whether the NCD arm returns to KIT-HINT2 is the architect's decision.

## 69. EXP3104: the split groups are not additive - the traversal gain is 0.031 ms, not 0.097 (2026-12-05 10:07Z)

Question (architect): traversal -0.097 plus de951f8f -0.036 is -0.133, the frame moved -0.0685. Counterexample to
the run rule (other changed kernels slower) or non-additive groups? Answer: non-additive groups. Nothing got
slower. All M, from the five timed arms' UMD logs in `.local/experiments/EXP3104-rowb/evidence/gate`.

Cause, read in the kit's reader (`l1_summary.py`, function `segments`): a segment runs from a tag's split replay
to the next replay of a DIFFERENT tag, and its time is the sum of the compute jobs in between.

- The five traversal launches of a frame are consecutive, so launch 1's segment holds all five traversal jobs,
  launch 2's the last four, ... launch 5's the last one. These are the "shapes" 5j..1j. They are nested, not
  five separate things. Summing the five shape differences counts the last job five times and the first once.
- The de951f8f segment has shape (9, 5): de951f8f's own job plus the four untagged compute jobs that follow it
  before the first traversal launch. Those four hold the other changed kernels (C4 and the rest).

Frame layout (12 compute jobs per frame in every arm, 2431-2466 frames per arm): k48, k49, de951f8f, four
untagged, five traversal. Each job labelled by the last split replay before its own submit (disjoint), job
times = firmware exact, medians, rb mean minus off mean:

| job | off (three arms) | rb (two arms) | difference | off spread |
|---|---|---|---|---|
| k48 | 0.7664 0.7657 0.7659 | 0.7657 0.7661 | -0.0001 | 0.0007 |
| k49 | 0.2543 0.2547 0.2546 | 0.2546 0.2542 | -0.0001 | 0.0003 |
| de951f8f own job | 0.4079 0.4084 0.4085 | 0.4082 0.4083 | 0.0000 | 0.0006 |
| untagged 1 | 2.3513 2.3522 2.3330 | 2.3457 2.3574 | +0.0061 | 0.0192 |
| untagged 2 | 2.0801 2.0935 2.0657 | 2.0461 2.0594 | -0.0270 | 0.0278 |
| untagged 3 | 0.6933 0.6955 0.6919 | 0.6952 0.6965 | +0.0023 | 0.0036 |
| untagged 4 | 2.6285 2.6345 2.6292 | 2.6319 2.6316 | +0.0010 | 0.0060 |
| traversal 1 | 0.0257 x3 | 0.0256 0.0256 | -0.0002 | 0.0000 |
| traversal 2 | 0.0910 0.0913 0.0910 | 0.0896 0.0897 | -0.0015 | 0.0003 |
| traversal 3 | 1.3143 1.3140 1.3106 | 1.2902 1.2919 | -0.0220 | 0.0037 |
| traversal 4 | 0.3535 0.3543 0.3538 | 0.3437 0.3441 | -0.0100 | 0.0008 |
| traversal 5 | 0.3461 0.3465 0.3467 | 0.3461 0.3459 | -0.0004 | 0.0005 |

Disjoint sums per frame: traversal (five jobs) -0.0337; de951f8f segment (five jobs) -0.0376, all of it in the
untagged jobs; k48 and k49 0.000; twelve jobs -0.052 by medians, -0.059 by means. The kit's frame number is
-0.0685. The books close: -0.034 - 0.038 = -0.071.

Cross-check against the kit's own lines: its 5j shape (= all five traversal jobs) moved -0.0306 / -0.0297; its
shape differences are the suffix sums of my per-job differences (job 5 alone 0.000; jobs 4-5 -0.009; jobs 3-5
-0.029; ...). My window is the jobsplit3 window (anchor + 10 s), the kit's is first present + 10 s, so levels
differ (the scene moves) and differences agree to 0.003.

Consequences.

1. Run rule, registered test: the traversal moved **-0.031 ms per frame** (-0.0306 / -0.0297 on the kit's 5j
   line, -0.034 on mine). The registered range was -0.03..-0.14. That is the lower edge, one arm 0.0003
   outside it. Sign and location are right (the gain is in the two jobs with the deep launches); the size is
   1.6 % of the traversal's 2.1 ms for 35 % fewer runs. The coefficient fitted on k48 (0.375) predicted 13 %.
   It over-predicts the traversal about eight times. The rule is a direction, not a price.
2. No counterexample: no job is slower beyond its off spread. Untagged 1 (+0.006) is inside a spread of 0.019.
3. The other changed kernels gained about -0.037 together, mostly in one job (untagged 2, -0.027, but its off
   spread is 0.028; the kit's scene-aligned reading of the whole segment is -0.036 with CI [-0.045, -0.030]).
   I did not determine which untagged job holds C4.
4. Every earlier "traversal per launch shape" dT that was a sum over the five shapes carries the same weighting
   (job k of the frame counted k times): the C-ROW kit, EXP3083 C-ORDER, EXP3099 KIT-VEC, KIT-DMASK. Their
   traversal numbers are not ms per frame; the 5j shape alone is. Verdicts taken on the frame are unaffected.
   The 0.3185 transplant gap came from a different reader (one job per launch with SPLIT_AFTER); I did not
   re-check it here.
5. Class B: at the measured price (19 runs for 0.031 ms) the 13 runs class B removes are worth about 0.02 ms
   per frame, below the 0.05 keep line on its own.

NOT PROVEN: which kernels sit in each untagged job; the per-job numbers use my window, not the kit's.

## 70. Run rule restated on disjoint readings; G = 0.3185 stands; class B in corrected units (2026-12-05 10:09Z)

Ordered by the architect after the nested-shape finding (section 69). All M unless labelled.

### 70.1 G = 0.3185 is not inflated

EXP3048 and the EXP3076 cut series did not use the nested reader. They used `agx_k48_timing.py --per-launch` with
SPLIT_AFTER on the traversal: every launch is its own job (kernel alone) and the reading is per position in the
frame. From `EXP3048-trk49t/evidence/gate/run.log` (K48_LAUNCH_CLASS lines):

| position | off median | m183 median | D |
|---|---|---|---|
| 0 | 0.0259 | 0.0198 | 0.0061 |
| 1 | 0.0831 | 0.0667 | 0.0165 |
| 2 | 1.0807 | 0.8755 | 0.2052 |
| 3 | 0.2995 | 0.2088 | 0.0907 |
| 4 | 0.0008 | 0.0008 | 0.0000 |

The five positions are five different jobs; 0.3185 is their plain sum, each counted once. The off medians are
the per-job values that the nested EXP3104 shapes give after differencing (0.026, 0.083, 1.076, 0.297). The
cut series read position 2 or 3 against D_p (0.2052, 0.0907) with the same reader (EXP3076 BEFORE, "the EXP3048
traversal knobs"). So G = 0.3185 ms per frame on the old base and the cut figures 0.0296 / 0.0612 / 0.0902 stand
as recorded. The traversal alone is 1.49 ms per frame there; Apple's code is 21 % faster. Today's G is not
re-measured (KIT-HINT's aF arm does that).

Affected by the nested sum are only the kits read with `l1_summary.py` per shape (section 69, item 4).

### 70.2 The run rule, restated

Two hardware points now exist, both on disjoint single-job readings:

| kernel | runs | time, ms | relative runs | relative time | ratio |
|---|---|---|---|---|---|
| k48, C-ROW (the fit) | 69 -> 42 | 0.7299 -> 0.6229 | -39 % | -14.7 % | 0.375 |
| traversal, C-ROW per block | 54 -> 35 | 1.49 -> about 1.46 (-0.031) | -35 % | -2.1 % | 0.06 |

The k48 fit itself is sound (k48's segment is one job, shape (1, 1)). But one constant does not carry: the
traversal's ratio is six times lower. Statement that the data supports: fewer issue runs was faster in both
kernels and in the untagged jobs (-0.037 together), never slower; the size is not predictable from the static
run count. "Confirmed" holds for the direction only. The registered range was met at its lower edge by luck of
a wide range, not by the constant.

Where the runs sit (fixture listings, static): k48 lost 25 of 60 runs outside its loop and 2 of 9 inside; the
traversal lost 12 of 33 outside and 7 of 21 inside its loop. A third of the loop's runs went and the kernel
gained 2 %. H (labelled): in the traversal loop most threads are parked by the mask most of the time, so a
load issue there is not what a thread waits on; the per-iteration cost is elsewhere. Not tested.

### 70.3 What this does to the gap bound

Section 65 said the run rule could own at most two thirds of 0.3185. Withdrawn. At the measured price (19 runs
for 0.031 ms) going from 54 runs to Apple's 22 is worth about 0.05 ms: 16 % of G. Runs are a small owner of the
traversal gap. About 0.27 of 0.3185 has no owner again, less whatever the hint arms assign.

### 70.4 Class B in corrected units

Class B takes the traversal from 35 to 22 runs. At the measured traversal price that is about 0.02 ms per frame
(range 0.01..0.03), read on the 5j shape or on disjoint jobs. That is below the 0.05 keep line on its own; it
could pass only bundled with something else. My recommendation stays: do not build it now.

### 70.5 Compile cost of the per-block trial (my design)

The bench measured +3.1 s CPU per launch: one compile per visited block whenever the whole-function rewrite is
refused, most of them keeping nothing. I reported only the host figure (1.7 -> 2.3 s over 82 kernels) and did
not project it to the guest; that was a gap in my hand-over. The GPU line's pre-check is the right fix. Any
later patch of mine states compile count per kernel as a hand-over item.

## 71. G proven per job, the frame budget in disjoint units, and the gap as a ledger (2026-12-05 10:14Z)

Ordered by the architect. All M from stored UMD logs unless labelled I (inference) or R (from the record, not
re-read today). Method everywhere: compute jobs in sequence order, each labelled by the last split replay
before its own UMD submit (submits paired with completions, VA match 1.000 in every log), cut into frame cycles
at a fixed label; window = the jobsplit3 window (anchor + 10 s, 60 s). Times = firmware exact per job.

### 71.1 G on disjoint jobs (EXP3048, traversal arms toff1b, toff2, ton1, ton2)

With SPLIT_AFTER the cycle has 14 compute jobs: five traversal jobs, each followed by a small untagged job
(0.008 ms), then five untagged jobs. 3095-3162 cycles per arm, every cycle has that pattern. One launch = one job.

| job | off (2 arms) | m183 (2 arms) | D |
|---|---|---|---|
| traversal 1 | 0.0259 0.0261 | 0.0199 0.0197 | 0.0062 |
| traversal 2 | 0.0874 0.0878 | 0.0714 0.0710 | 0.0164 |
| traversal 3 | 1.2617 1.2595 | 1.0290 1.0306 | 0.2308 |
| traversal 4 | 0.3404 0.3413 | 0.2411 0.2406 | 0.1000 |
| traversal 5 | 0.0008 0.0008 | 0.0008 0.0008 | 0.0000 |
| nine other jobs together | | | -0.0077 |

G = 0.353 ms per frame in this window (medians), the whole 14-job cycle falls by 0.33 (11.26 / 11.30 ->
10.94 / 10.96). The recorded 0.3185 is the same five jobs in the kit's window (first present + 10 s); the scene
differs between the windows (job 3: 1.08 there, 1.26 here). G is real and disjoint: 0.32-0.35 ms per frame,
20 % of the traversal's own 1.5-1.7 ms. Nothing else in the frame moved.

### 71.2 Cut series on disjoint jobs (EXP3076 boot B, position 3 = traversal job 4)

Same 14-job pattern in all eight arms. Job 4 medians: off 0.3399 / 0.3411, ours relocated 0.3422, m183 0.2403;
cut 1 ours 0.0715 / Apple 0.0377; cut 2 ours 0.1306 / Apple 0.0619. Differences: 0.034 after region 1, 0.069
after region 2, 0.100 for the whole kernel: 0.034 / 0.035 / 0.031 per region. The recorded 0.0296 / 0.0612 /
0.0902 are the same in the kit's window. "Equal thirds" stands. The other traversal jobs are unchanged in every
arm (the cut arms shorten one later untagged job by 0.15, as a truncated kernel must).

### 71.3 Where the frame goes (EXP3104, means per frame cycle)

Standing-type arms p1 / p2 (package 3050 without split tags; 3436 / 3433 cycles):

| part | ms per frame | share |
|---|---|---|
| frame interval | 17.45 / 17.47 | |
| compute, 4 jobs (firmware exact) | 10.77 / 10.77 | 62 % |
| render, 4 jobs (span, includes kick) | 6.27 / 6.28 | 36 % |
| neither | 0.42 / 0.43 | 2.4 % |

The GPU works serially through eight jobs and is busy 97.6 % of the frame. There is no slack to remove outside
the jobs; the frame is the sum of the jobs.

The same frame in the split arms off1-off3 (12 compute jobs, 3203-3212 cycles; means, the three arms agree to
0.004):

| compute job | ms | kernels known to be in it |
|---|---|---|
| U4 (before the first traversal launch) | 2.650 | by order: frame start .. ff3ed609 .. (I) |
| traversal 1-4 | 0.026 + 0.083 + 1.143 + 0.323 = 1.574 | one traversal launch each (M, 71.1) |
| traversal 5 + tail | 0.315 | the fifth launch is 0.0008 alone (71.1); the rest is the tail up to k48, which holds 9f0d0b9d (I, by dispatch order; the segment has one submit) |
| k48 | 0.670 | k48 alone |
| k49 | 0.252 | k49 alone |
| de951f8f own job | 0.371 | de951f8f and what follows to the next flush |
| U1 | 2.364 | unknown |
| U2 | 2.025 | unknown; holds what the per-block switch sped up |
| U3 | 0.695 | unknown |
| sum | 10.916 | |

In p1 / p2 these are four jobs: 5.68 (= U4, traversal, tail, k48, k49, de951f8f), 2.36 (U1), 2.03 (U2), 0.70
(U3). The split costs 0.14 ms of compute and 1.08 ms of "neither" for eight more jobs (interval 18.68-18.73):
0.135 ms outside the GPU per extra job boundary.

Medians are not usable for this table: job times follow the scene (k48 p10 0.065 / p90 1.02; U1 0.49 / 4.23).

C4 and 9726b186 come after de951f8f in dispatch order and before the next frame's traversal, so they are in
U1, U2 or U3 (or the de951f8f job); which one is NOT PROVEN. The submit receipts carry no dispatch list. Proof
needs one arm on 3050 with bdb1944a (and 9726b186) added to APPLE_AGX_D3D12_SPLIT_TAGS - an environment word,
no build - so each becomes its own job; or a launch dump (LAUNCH_DUMP=bdb1944a) whose time falls between two
submits.

### 71.4 EXP3104 per job, means over all cycles, and the price per run

| job | off | rb | difference | off spread |
|---|---|---|---|---|
| U2 | 2.0250 | 1.9909 | -0.0342 | 0.0020 |
| traversal 1-4 | 1.5743 | 1.5441 | -0.0303 | 0.0015 |
| traversal 5 + tail (9f0d0b9d) | 0.3153 | 0.3149 | -0.0004 | 0.0005 |
| U1 | 2.3635 | 2.3635 | 0.0000 | 0.0029 |
| U3 | 0.6949 | 0.6974 | +0.0025 | 0.0042 |
| U4, k48, k49, de951f8f | | | 0.0000 to +0.0002 | |
| all twelve | 10.916 | 10.854 | -0.062 | |

Static runs removed against the time gained, per kernel:

| kernel | runs removed | gain, ms per frame | ms per run |
|---|---|---|---|
| k48 (C-ROW kit, R) | 27 | 0.107 | 0.0040 |
| traversal | 19 | 0.030 | 0.0016 |
| U2: C4 (36) and / or 9726b186 (10) | 36-46 | 0.034 | 0.0007-0.0009 |
| 9f0d0b9d | 28 | 0.0004 | 0.0000 |

The price differs per kernel by more than a factor of five and is zero for one. A static run count does not
price anything. What is missing is how often each load site executes and for how many live threads; no receipt
gives that today.

### 71.5 The gap to macOS as a ledger

Units (I): score taken as proportional to frame rate. 9041 against 10113, and 8978 against 10140, put the macOS
frame at 15.6 / 15.5 ms against our 17.46: the gap is **1.85-2.0 ms per frame**. The earlier "1.2 ms" applied
the 11 % to the compute part only; render is 36 % of the frame and has never been compared with macOS.

| class | item | ms per frame | basis |
|---|---|---|---|
| measured, removable, not yet standing | C-ROW per block | 0.06-0.07 | EXP3104 KEEP (M) |
| located, mechanism not owned | traversal: Apple's kernel code on our stack | 0.29-0.32 | G 0.32-0.35 old base less the 0.03 taken (M / I) |
| located, mechanism not owned | k48 remainder after C-ROW | about 0.1 | transplant gap 0.19-0.21 less 0.107 (R) |
| located, mechanism not owned | k49 | at most 0.16 | transplant gap parameter 0.157 (R); C-ROW's share not re-read |
| parked, priced | class B 0.02; C4 further runs (55 -> 28) about 0.02 at U2's price; KIT-VEC DROP | 0.04 | 70.4, 71.4 |
| pending verdict | hint bits (KIT-HINT3), a share of the traversal line above, not additional | | |
| unexplained, not located | everything else | **1.2-1.5** | 1.85-2.0 less the lines above |

The unexplained part is two thirds to three quarters of the gap. It has no location: 7.7 ms of compute (U1,
U2, U3, U4) and 6.3 ms of render have no macOS reference at job or pass level. If the gap were spread evenly it
would put 0.7 ms in render and 0.85 ms in those four compute jobs. The traversal (1.57 ms, 9 % of the frame) is
the largest piece with a proven Apple-side number, not the largest piece of the frame. The planet fragment
shader's run count (162 against 61) has no price at all: no fragment kernel has been measured with fewer runs.

What would shrink the unknown, in order of information per bench hour (proposals, not requests):
1. Split tags on bdb1944a and 9726b186 in one off arm of 3050: which job each owns and what it costs.
2. A macOS-side per-pass GPU time for the same frame (compute encoders and render passes separately). Without
   it no further "ours against Apple" statement can be made outside k48, k49 and the traversal.
3. A transplant of Apple's C4 (m164) as was done for the traversal: C4 is the largest kernel by instructions.

NOT PROVEN: kernels of U1-U4; that score is proportional to frame rate; the k48 / k49 remainders (from the
record); today's G (old base 3022 / 3027; KIT-HINT's aF arm re-measures it).

## 72. CORRECTION to 71.5, and today's gap per group against the macOS capture (2026-12-05 10:19Z)

71.5 is wrong in three statements. I wrote it after a context reset without re-reading sections 1-5 of this note.
71.1-71.4 stand.

- WRONG: "render has never been compared with macOS" and "U1-U4 and render have no macOS reference". A macOS
  per-encoder capture exists (`MACOS-20261105-metal-timing/split-hd.csv.gz`, every encoder its own command
  buffer) and section 3.2 compared all eight groups with it on 30.0.3040.0.
- WRONG: "the gap is 1.85-2.0 ms per frame". The score counts frames of a fixed 167.1 s window and includes the
  start stall (about 185 points, section 3.1). The steady gap was 1.50 ms on 3040.
- WRONG: "1.2-1.5 ms not located". The gap is located per group. What has no owner is the mechanism inside
  some groups.
- Also resolved by section 3.5: the four unsplit compute jobs are the groups. 5.68 = C0, 2.36 = C2 (U1 in 71),
  2.03 = C4 (U2), 0.70 = C6 (U3). C4 is one dispatch, bdb1944a. So the per-block gain of 0.034 in U2 is C4's
  (36 runs, 0.0009 ms per run), and 9726b186 sits in C2 and gained 0.000 for 10 runs.

Today's comparison (M): `gap_groups.py` (section 2) on EXP3104 p1 / p2 - package 3050 without split tags, the
3047 compile with the per-block switch off - against the same macOS capture, benchmark window 14-84 s.

| group | ours p1 / p2 | macOS | delta | on 3040 (section 3.2) |
|---|---|---|---|---|
| C0 | 5.78 / 5.78 | 5.60 | +0.18 | +0.33 |
| C2 | 2.47 / 2.46 | 2.33 | +0.13 | +0.17 |
| C4 | 2.11 / 2.11 | 1.86 | +0.25 | +0.25 |
| C6 | 0.70 / 0.70 | 0.64 | +0.06 | +0.07 |
| compute | 11.06 / 11.04 | 10.43 | +0.62 | +0.82 |
| R1 | 2.10 / 2.10 | 2.09 | +0.01 | +0.01 |
| R3 | 2.03 / 2.03 | 1.93 | +0.10 | +0.10 |
| R5 | 1.80 / 1.79 (3D 1.61) | 1.46 | +0.33 | +0.33 |
| R7 | 0.47 / 0.48 (3D 0.29 / 0.30) | 0.33 | +0.14 | +0.14 |
| render | 6.39 / 6.40 | 5.82 | +0.58 | +0.59 |
| other | 0.42 / 0.43 | 0.35 | +0.08 | +0.08 |
| frame | 17.87 / 17.87 | 16.59 | +1.28 (ratio 1.077) | +1.50 |

The ledger, steady state, ms per frame:

| class | item | ms |
|---|---|---|
| measured, removable, not yet standing | C-ROW per block: C4 0.034, C0 0.030 | 0.06 |
| compute, located, mechanism not owned | C4 after per block | 0.22 |
| compute, located, mechanism not owned | C0 after per block | 0.15 |
| compute, located, no work started | C2 | 0.13 |
| compute, located, no work started | C6 | 0.06 |
| render, located, no active lever | R5 (3D stage alone is 0.15 above Apple's whole encoder) | 0.33 |
| render, located, no active lever | R7 (its 3D stage is below Apple's whole encoder; all of it is before the 3D stage) | 0.14 |
| render, located, no active lever | R3 | 0.10 |
| outside the jobs | | 0.08 |
| total | | 1.28 |
| separate, not steady state | start stall in the scored window | about 185 points |

What this says.

1. After the per-block switch the gap is 1.22 ms: compute 0.56, render 0.58. Render is now the larger half and
   nothing on the bench queue touches it. R5 and R7 together (0.47) are larger than any compute group.
2. An inconsistency I cannot resolve offline: the traversal transplant gap G is 0.32-0.35 ms (old base, 71.1) but
   the whole of C0 is only 0.18 above macOS today. Either G has shrunk since the old base (PO1, the barrier
   word), or the rest of C0 is faster than Apple's by 0.15, or the two windows differ. KIT-HINT3's aF arm
   re-measures G on today's compile; until then the traversal line of the ledger is "at most C0's 0.18".
3. Limits of the reference: one macOS capture of 2026-11-05 (score 10073 with the capture against 10117
   without); Apple's time per encoder has overlap charged to the earlier encoder; good to about 0.1 ms.

Consequences for the rulings on 71: the map kit is not needed to name C4's job (it would split only C0's
2.65 ms head and C2's 2.36 ms); a macOS session is a refresh and an extension of an existing measurement, not a
first one. The plan is `investigation/analysis/MACOS-SESSION-PLAN-2026-12-05.md`.

## 73. Per group: gap, what is owned inside it, what is not (2026-12-05 10:21Z)

Ordered by the architect. Gap column = section 72 (M, today's 3047-level compile against the 2026-11-05 macOS
capture, window 14-84 s). The "owned" columns come from sections 11-16, 24-27, 63 and 69-71 of this note, which I
re-read for this section, and from the record (R) where marked. Sizes inside a group are measured on our stack
(transplants, switches); they are not macOS numbers and need not add up to the group's gap.

| group | gap | owned inside it | size | state | unowned remainder |
|---|---|---|---|---|---|
| C0 | +0.18 | barrier word | done | standing (3047) | |
| | | C-ROW per block, traversal | 0.030 | KEEP, not standing | |
| | | traversal: Apple's code on our stack | 0.32-0.35 on the old base | mechanism open (hints pending) | see note 1 |
| | | k48 / k49 remainders | about 0.08 each (R, 16.4) | mechanism named: register copies and branches in the loop (16.3), not built | |
| | | two folded expansion kernels for R1 | 0.03-0.05 (I, 16.1) | work macOS does not have | |
| | | 89 small launches, 2.65-2.8 ms | no Apple-side number | nobody's table | all of it |
| C2 | +0.13 | one folded expansion kernel for R3 | 0.02 (I) | | |
| | | 9726b186 per block | 0.000 | measured | |
| | | 38 launches, 27 kernels | none | no work started | about 0.11 |
| C4 | +0.25 | C-ROW per block | 0.034 | KEEP, not standing | |
| | | four folded expansion kernels for R5 + one timestamp kernel | 0.07-0.10 (I, 63.1) | the group's constant part | |
| | | array-layer round and clamp in the shadow loop (LAYER-LICM) | 0.05-0.15 predicted, not measured | spare arm, patch exists | |
| | | | | | 0 to 0.1, depending on the two inferred sizes |
| C6 | +0.06 | nothing | | no work started | 0.06 |
| R1 | +0.01 | | | parity | 0 |
| R3 | +0.10 | fragment shader loses 20 of 21 row gaps offline (12) | below 0.05 expected | not requested | about 0.1 |
| R5 | +0.33 | before the pixel stage: 0.18-0.19, of which 0.04 start latency and 0.14 geometry work that waits for C4; Apple starts this pass beside C4 in 100 % of frames (11.2) | at most 0.14 | lever known (OV5 + moving the expansion kernels, 15.5), five steps, parked | |
| | | pixel stage 1.61 against Apple's whole 1.46: the planet fragment shader, 5860 instructions against Apple's 3494, inner body 46.8 against 40.8 instructions, 448 threads (24, 27) | 0.15 above Apple's whole encoder; 22-25 % proportional | LAYER-LICM shared head 0.03-0.12 predicted; allocator traffic in the outer loops has an owner but no size (63.2) | at least 0.1 with no sized lever |
| R7 | +0.14 | all of it is before the pixel stage (0.18; its pixel stage 0.29 is below Apple's whole 0.33). Shaders are trivial (24). OV5 fires for R7 and measured +0.02 % / -0.28 % in an A/B (R) | | the one lever tried was neutral | 0.14, mechanism unknown |
| other | +0.08 | time between jobs | | not worth a run | |

Note 1 (C0): the items listed exceed the group's gap (traversal alone 0.32 on the old base against 0.18 for all of
C0 today). Not resolved offline; three readings in section 72. Until today's G is measured, C0's rows must not be
added up.

What is known about R5 and R7, in one place.

- R5 is one heavy fragment shader (428487dae22a5191, "planet") plus three trivial ones; four counted indexed
  draws; loads depth and colour 0; no partial render (15.1, 15.7, 24).
- Its excess has two parts. (a) 0.14 ms of geometry work that cannot start until C4 ends on our stack, because
  the draws' expansion kernels sit at C4's tail and the app's own barrier orders the two; macOS starts the pass
  with C4. (b) A pixel stage whose shader has 68 % more static instructions and a 15 % longer inner body than
  Apple's, with three times the register moves in the outer loops; Apple spills to the stack outside the loops
  instead (27).
- On macOS the R5 slot is two encoders: one long, one of 0.07 ms (15.7). What the second is, is unknown.
- R7 is six direct draws with trivial shaders. Its excess is entirely before the pixel stage, and the overlap
  waiver did not change the frame. So R7's 0.18 ms is not "waiting for C6" in a way the waiver removes. What it
  is (geometry work itself, or the wake-up of the geometry stage) is not known: the render rows of our stage
  receipt carry no fresh geometry-start stamp (11.1).
- Closed for both without a lever (R, GPU state 2026-12-04): render-command fields, render registers, fender
  gating, the R5 placement option as a near-term item.

Comparability limits of the macOS reference.

- One capture, 2026-11-05, a month old; macOS 15.7.8 then (the FULL reference of 2026-11-20 was the same
  version). Score 10073 with the capture tool against 10117 plain: the tool costs 0.4 %.
- Scene window: both sides are cut to benchmark seconds 14-84 by the same anchor rule (frame after the last gap
  of 1 s or more in the first 60 s). The comparison has never been repeated on another window of the macOS file
  except 14-44 and 44-84, which agreed (3.2).
- Thermal: the capture logged no temperatures. The machine is fanless; the 2026-11-20 session showed the FULL
  score holds for the first run from idle (R). Our arms are cold-gated. A warm macOS capture would overstate
  Apple's times, i.e. understate the gap.
- Method: every encoder was its own command buffer, which serialises submission; Apple's per-encoder time has
  overlap charged to the earlier encoder. Geometry and pixel stage are not separated on the macOS side at all.
- Accuracy: about 0.1 ms per group (3.2). Rows of 0.06-0.13 (C6, R3, C2) are at that limit.

What a macOS session would add that nothing on disk gives, in order of value: geometry / pixel stage per render
pass with real overlap (decides R7 and part (a) of R5); the call list of R5's and R7's encoders and of C0's six
compute encoders (decides what the 89 small launches correspond to); a same-week refresh of the table. Plan:
`MACOS-SESSION-PLAN-2026-12-05.md`. The matching receipt on our side (geometry-stage start per render job) does
not exist in the standing build and is needed first, or the macOS stage numbers have no counterpart.

## 74. Render line: what R5 and R7 are, visible structural differences, planet transplant, R5 part (a) (2026-12-05 10:28Z)

Ordered by the architect. Sources: sections 11-16, 24-27, 29, 38-40 (re-read), the two planet listings (ours
`.local/night-20261110/.../428487dae22a5191-s4-r0.txt`, 5853 instructions, an older compile of today's 5860;
Apple's m245 from the oracle), the replace hook's header at gpu/hint-replace. M / R / I / H as before; CA =
confirmed in Apple's assembly earlier.

### 74.1 What the two passes are (M unless marked)

- R5 follows C4 (one dispatch, bdb1944a, which writes R5's colour target). Four counted indexed draws, each with
  a count buffer and MaxCommandCount 120000: fragment shaders 52669b33 (19 instructions), bf31f405 (4),
  e22a5191 = 428487dae22a5191, the planet shader (5860 instructions, 37 loops, 231 half-registers, 448 threads),
  10f243e9 (6). 1280x720, one sample, 8 bytes per sample, 32x32 tiles. Clears nothing; loads depth and colour 0.
  No partial render. The planet shader is the pass's pixel stage: 187 device loads in 162 runs against Apple's
  137 in 61 sit here, in a fragment shader, where no run reduction has ever been measured.
- R7 follows C6 (six dispatches). Six direct draws: 42322fdf (24 instructions), fa88b38b (12), 59351205 x4 (9).
  Clears depth, stencil and colour 0. Its shaders are trivial.
- Times today (72): R5 span 1.80 = 0.19 before the pixel stage + 1.61 pixel stage; R7 0.47 = 0.18 + 0.29.

### 74.2 Structural differences already visible

Measured or read:
1. Apple's R5 slot is two application encoders (16 long, 17 of 0.07 ms starting 0.04 ms after 16 ends); the
   Direct3D port issues one pass (M, 15.7; R, 29). What encoder 17 draws is unknown.
2. Apple starts encoder 16 beside compute 15 in 100 % of frames and encoder 20 beside compute 18 in 99 %; R1 and
   R3 never start early (M, 11.2). Ours starts every render after its compute.
3. Planet shader, instruction kinds (M, both listings):

   | | ours | Apple m245 |
   |---|---|---|
   | instructions | 5853 | 3494 |
   | texture samples | 79 | 52 |
   | waits | 208 | 123, plus 3 pixel waits |
   | device loads | 187 | 137 |
   | reciprocals | 199 | 78 |
   | sine pairs | 64 | 24 |
   | selects | 560 | 304 |
   | register moves / swaps | 335 / 75 | 62 / 16 |
   | stack stores / loads | 0 / 0 | 31 / 31 |
   | varying reads | 22 interpolated + 8 flat | 1 projected + 41 flat |

   The 8 : 3 of the sines is the unrolled middle loop of section 27. Reciprocals at 2.5 : 1 are more than that
   duplication explains (H: perspective division done per use on our side; not traced).
4. Apple's shader reads the tile buffer once, a 16-bit integer value from attachment slot 1, just before its
   single output store to slot 0 as 16-bit float (M, m245 listing). So Apple's pass has a second attachment
   that the shader reads in place. Ours has one colour target in R5 and no such read in the shader body. H: the
   Metal port keeps a value in a second attachment that the Direct3D port samples as a texture or recomputes.
5. Apple's shader writes its own texture state: 28 state slots filled in the preamble from a table reached
   through a uniform, then sampled by slot (M, listing). How ours binds textures in this shader: NOT READ.
6. Attachments are tiled and losslessly compressed on both sides; the 18 per-pass registers are the same set
   (M / CA, 29 and 40). No difference found there.
7. Stores: our driver never drops a store (R, 38: the discard entry is empty, there is no pass begin / end
   entry). R5 stores depth that R7 then clears; R7's depth and stencil stores are dead if nothing reads them
   (I). Apple writes exactly what the application's store actions ask for (CA). What the Metal port asks for is
   unknown until the call-list tool runs on macOS; whether the Direct3D port calls the discard entry is unknown
   (no receipt).
8. Parameter buffer: 813 pages in every job, no overflow (M). Multisampling: none on our side, so no resolve.
   Apple's tile size and sample count: unknown (the call-list tool reports the sample count and attachments).

Hypotheses for R7's 0.18 ms before the pixel stage, none tested: (a) geometry-stage wake-up after the compute
job, a fixed cost per render job; (b) the clear of three attachments is set up before the pixel stage on our
side; (c) real vertex work for six draws. KIT-RSTAGE's wait and geometry columns separate (a) from (b, c).

### 74.3 Planet shader transplant (Apple's m245 into our R5 draw)

The hook (R, `agx_win32_shader_replace.h`): after our compile of the named shader, the code bytes of the
compiled part are swapped for the blob; our bindings, push ranges and uniforms hw0.. stay; the blob's preamble
fills what it needs beyond them. The swap sets the texture-state and sampler-state counts to zero. The lookup
receives the stage. It has run for compute kernels only.

What a fragment shader adds, item by item:

| item | Apple's shader | binds without rewriting? |
|---|---|---|
| uniforms | preamble writes 26 uniforms, reads a table base and a level-of-detail value from uniforms | as for the traversal: the blob's uniform sources must be relocated to ours. Same kind of work as m183 |
| textures | 28 state slots written by the preamble from a table, 52 samples by slot | no. Our driver would have to build a table in Apple's order and format at the address the preamble reads, and the swap must stop zeroing the state counts. New diagnostic driver code |
| samplers | sampler operand per sample (a register) | not read; same table question |
| varyings | 41 flat reads + 1 projected, coefficient indices fixed by Apple's linker | only by editing the index operands to our vertex shader's order (same instruction length). Needs Apple's vertex-side order, which nobody has paired |
| outputs | one store to slot 0 (16-bit float), one READ of slot 1 (16-bit integer) | no. Our pass has no slot 1. The read would return garbage until that attachment exists or the read is understood and edited out |
| pixel-stage extras | 3 pixel waits, coordinate reads | hardware conventions, expected to carry (I) |
| epilog | Apple stores inside the shader | our linked epilog would store a second time; the pair must be reconciled |

Verdict: NOT feasible with the existing hook. Three of the tables need new work and the slot-1 read is a pass
difference, not a shader one. It is days of work with a correctness risk that the image gate catches late.

Cheapest alternatives that isolate the shader's share of R5's pixel stage, in order:
1. Existing evidence (M, section 23): over the scene R5's pixel stage follows Apple's with slope 1.22-1.25 and a
   negative constant. A pass set-up cost would be a constant. So the excess already reads as proportional, i.e.
   shader-owned; what is missing is a size per cause.
2. LAYER-LICM arm (patch exists, commit 781adfcf0, one switch): one named compiler difference in this shader
   and in C4. Registered: R5 pixel stage -0.03..-0.12, C4 -0.05..-0.15. First measurement that the pixel stage
   responds to shader code at all.
3. "Ours as a blob" for the fragment stage: extend the hook's lookup to the fragment shader and feed it OUR OWN
   compile with a change made offline in the host fixture (spills hoisted out of the loops by an allocator
   variant, the middle loop kept as a loop). No relocation at all: it is our code with our tables. Driver work:
   the stage in the lookup and the layout check for a fragment part. Gate: the kit's image compare of a fixed
   frame against the off arm, bit-exact expected for register-only changes. This turns the host fixture into a
   source of R5 experiments without a package build per idea, which is what the traversal blobs did for C0.
   Recommended as the enabler. Not written.

### 74.4 R5 part (a): the five parked steps with today's numbers

Size today: 0.19 ms before the pixel stage, of which about 0.04 is start latency (11.1); at most 0.14-0.15 ms
could be hidden beside C4. KIT-RSTAGE replaces these two figures with measured wait and geometry.

| step | change | what it shows alone |
|---|---|---|
| 1 | replay looks ahead and places R5's four expansion kernels at C2's tail instead of C4's | C4 exact falls by the kernels' time, C2 rises by it, frame unchanged; CPU cost of the lookahead |
| 2 | the fold mark names the pair (R5 with C2), so R5 stays refusable against C2 only | R5's verdict leaves "folded" |
| 3 | the application's global barrier between C4 and R5 becomes a range test | verdict becomes "none" or "range conflict" |
| 4 | if a range conflict appears: the vertex-stage root binding counted as a whole resource | verdict "none" |
| 5 | the geometry-stage waiver in the kernel driver on (it is off after a neutral A/B on R7) | the gain itself, at most 0.14-0.15 ms |

Independently measurable first: step 1 with receipts only. Prediction: C4 exact -0.07..-0.10 ms, C2 +0.07..+0.10,
frame within 0.02, the counted-fold receipt shows four kernels folded into C2, and R5's verdict code changes
from "folded" to the barrier code. It tests the per-kernel cost (16.1, inferred until now) and exposes step 3's
premise by receipt, with no behaviour change for the GPU.

A separate, smaller lever on the same kernels that needs none of the five steps: one expansion launch per pass
instead of four (63.1). At 0.017-0.025 ms per launch that is 0.05-0.075 ms off C4, and the same idea gives one
launch back on C0 (R1 has two). Not written. The per-launch figure comes from November prelude timings; step 1
above would re-measure it.

NOT PROVEN in this section: every H above; texture binding of our planet shader; sampler handling in m245;
Apple's vertex-side varying order; what attachment slot 1 is; the Metal port's load / store actions.

## 75. Planet shader: what the static excess is, by class (2026-12-05, during EXP3105, file reads only)

Ordered by the architect: classify our excess of texture samples (79 against 52), reciprocals (199 against 78) and
sine pairs (64 against 24) as (a) duplicates of one operation on the same operands, (b) values recomputed per
iteration, (c) different source. Written without the shell from sections 25-27 and 30-31 of this note, which I
re-read; those sections already hold most of the answer. The part that needs a script over our NIR is listed at
the end and is NOT DONE.

### 75.1 The main class is none of the three: the same code instantiated more often

Source-level counts from the Metal library's own code for this shader (M, section 26): 4 + 4 sine / cosine
calls in one helper, 30 texture samples, 62 divides, 30 reciprocal square roots.

| | source (Metal library) | Apple compiled | ours compiled | ours / Apple |
|---|---|---|---|---|
| sine evaluations | 8 | 24 | 64 | 8 : 3 |
| texture samples | 30 | 52 | 79 | 1.52 |
| reciprocals | 62 divides | 78 | 198-199 | 2.5 |
| innermost loops | | 12 | 32 | 8 : 3 |

- A "sine pair" in the listings is the two steps of ONE sine evaluation, not a sine and a cosine. So 64 is the
  helper's 8 evaluations instantiated 8 times, and 24 is the same helper 3 times. Neither side shares work
  between the sine and the cosine of one angle.
- Both compilers duplicate the source (Apple 3 times, ours 8 times). The factor 8 : 3 appears in the innermost
  loops (32 : 12) and again in the C4 kernel (16 : 6 loops, 32 : 12 sines), a different shader with the same
  helper. That is one decision made differently on the same structure: a middle loop with a constant trip count
  is fully unrolled before our backend sees it (by the HLSL compiler or the translation, 26 addendum) and kept
  as a loop by Apple.
- Unrolled copies run once each where the loop ran its trips. They cost code size, not executed work. The line's
  re-rolled count for C4 says so directly: 1.8 times the static instructions, 1.06-1.07 times the executed ones.
- So for sines and for the samples inside the shadow loops the answer is: not (a), not (b), not (c). No pass
  "should have removed" them; they are executed the same number of times on both sides (I for the planet
  shader: its ray-march trip counts depend on data and nobody has executed counts; M-by-method for C4).
- Class (c), different source: no evidence for it. The static source counts above come from Apple's side only;
  the HLSL side was never read (no DXIL disassembler on the host). The 8 : 3 regularity in two shaders argues
  against a source difference (I).

### 75.2 Class (b) exists, is already measured statically, and is the LAYER-LICM item

- 6.1 loop-invariant instructions per innermost body on our side against 2.1 on Apple's (M, section 30):
  per body one round-to-even, one float-to-integer conversion, two selects (the clamp of the array layer at 0
  and at the layer count) and about two copies; plus fixed factors of the sample radius multiplied again in
  every iteration.
- Example 1: the array layer of the shadow sample. The coordinate does not change inside the loop; ours rounds,
  clamps and converts it in every iteration (5 instructions), Apple converts once per iteration with one.
- Example 2: the sample radius. Ours multiplies by the loop value, by 2.0 and by two values fixed in the loop,
  one after the other; Apple has the fixed factors combined (5 against 3).
- Example 3: the 16-bit copy of the clamped layer made for the sample instruction, once per iteration.
- Pass that should remove it: loop-invariant code motion. Why it does not: neither Asahi's pipeline nor ours
  runs one (R, section 17.2); the texture lowering and our Direct3D layer-clamp pass emit the chain beside each
  sample, inside the loop. Example 2 needs float products regrouped, which NIR does not do and which is legal
  only where the source permits it.
- Size: without the invariant instructions our body is Apple's size (45.7 -> 39.6 against 40.8). Per iteration
  that is the whole 15 % excess. LAYER-LICM v2 takes about half of it within the register limit (body 42.8).
- These counts touch none of the three operations asked about: the invariant chain holds no sample, no sine and
  no reciprocal.

### 75.3 Class (a): one concrete candidate for the reciprocals, not counted yet

- Reciprocals are the one operation whose excess is not explained by 75.1: ours has 3.2 times the source's
  divides, Apple 1.26 times, and the ratio between us (2.5) is not 8 : 3 applied to the looped part only as far
  as I can tell from static counts.
- H1: a vector divided by a scalar reaches our backend as one divide per component after the DXIL translation's
  scalarisation, and the divide is turned into "multiply by reciprocal" late, after the last common-subexpression
  pass. Each component then carries its own reciprocal of the same divisor: three where one would do. The pass
  that would remove it is common-subexpression elimination, and it cannot see the duplicates because they do
  not exist yet when it runs. NOT VERIFIED: neither the order of the lowering and the last CSE in our pipeline
  nor the listing was read for this.
- H2: perspective division repeated per use of an interpolated value (22 interpolated reads on our side against
  1 projected read on Apple's).
- The same script answers the samples: are there two samples of one texture at one coordinate on one path.

### 75.4 What the shell must add (at GAP OPEN; inputs are on disk)

1. On our listing: for reciprocals, group by source register and reaching definition within a block and
   count groups larger than one (class a); for samples the same with texture, sampler and coordinate.
2. On our NIR before the backend (the offline dump of this shader holds it): count identical expressions on
   identical operands per dominating path for divide, reciprocal, texture and sine; read where the divide
   lowering sits relative to the last CSE.
3. Per loop: which reciprocals and samples have loop-invariant operands (class b beyond 75.2).
4. Report per operation: instances explained by the 8 : 3 instantiation, by (a), by (b), unexplained.

### 75.5 C4 in one paragraph

The same pattern, and the same conclusion (M / R, section 31): ours 16 sine loops against Apple's 6 (8 : 3), 32
sine evaluations against 12, static instructions 1.8 times Apple's but executed 1.06-1.07 times; 4.9
loop-invariant instructions per inner body against 1.0 (the same layer round and clamp), inner body 48.0 against
43.6 and 43.1 without the invariants. So C4's proportional excess is class (b), the LAYER-LICM item, not
duplicated source. C4's constant part is the folded expansion kernels of R5 (63.1).

### 75.6 Answer to "is there a front-end or middle-end lever larger than LICM"

Not shown by anything on disk. The large static differences are instantiation count, which does not execute
more. The executed difference found so far is the loop-invariant chain (class b) and the register traffic in
the outer loops (allocator, no size). The open candidate that could add to it is 75.3 H1 for reciprocals; its
ceiling is small unless the duplicated reciprocals sit inside the ray-march bodies, which the script decides.

## 76. Fragment-stage hook for our own offline-modified compile: plan only (2026-12-05, file reads only)

Purpose: run a variant of OUR compile of a fragment shader on hardware without a package build per idea, as the
compute blobs did for the traversal. Not built; the architect builds nothing until section 75's script says what
to modify.

What the existing hook does (R, `agx_win32_shader_replace.h`, diagnostic build only): after our compile of the
shader named by hash, swap the code bytes of the compiled part for a blob; copy from the blob header the
preamble and main offsets, register counts and push count; set read-only data size, scratch sizes and the
texture- and sampler-state counts to zero.

What a fragment part of our own compile needs beyond that:

| item | why | carried how |
|---|---|---|
| stage in the lookup | the named hash must match a fragment shader of a draw, not a compute kernel | the lookup already receives the stage; the name gets a stage letter |
| texture- and sampler-state counts | the swap zeroes them; a fragment shader that samples through state slots would lose its slots | blob header carries both counts; the swap copies them instead of zeroing. If our fragment compile is bindless they are zero anyway (NOT READ which it is) |
| read-only data | our compile may keep constants beside the code; the swap drops them | the blob is the whole part as our compiler laid it out (code and constants), with its size in the header |
| scratch (spill) size | a variant with hoisted spills needs stack space; the swap sets it to zero | header field, copied |
| linked pieces | a fragment shader runs with a prolog and an epilog chosen by a key (output formats, sample mask) | unchanged: the variant comes from the same fixture path with the same key, so the main part keeps its interface. The fixture must be in production shape for fragment shaders (my two-line lift exists as a local patch, one instruction off the guest receipt: section 33) |
| varyings and uniforms | fixed by our own linker and push ranges | unchanged, because it is our compile of the same input; the loader REFUSES a blob whose push count, varying layout word or register counts exceed what our compile of that hash produced |

Fail-closed rules: wrong magic, version, stage, sizes or a failed refusal check keeps our compile and writes a
receipt with the reason; a successful swap writes the code size and a hash of the code, as today.

Gate before any timing arm, in the kit:
1. Fixture identity: the blob's unmodified twin ("ours as built by the fixture") must reproduce the guest
   compile's size and hash receipt for that shader. Until it does, nothing is timed. This closes the
   one-instruction gap of section 33 first.
2. Image compare: one fixed frame (GravityMark's image output at a fixed benchmark time) with the blob against
   the off arm. Register-only and code-motion variants: bit-exact expected. Variants that reorder float
   arithmetic: a registered tolerance, as the traversal gate does for its float words.
3. The usual: no reset, no device removal, correctness suite rows for array textures.

Reading: R5's pixel stage (the job's end minus its geometry end) per frame, off against blob, alternating arms,
the frame rule for KEEP. The unmodified twin as an arm of its own shows what the hook itself costs (expected
nothing).

Cost estimate (I): header and swap changes are small; the fixture's production shape for fragment shaders and
its identity with the guest compile is the real work.

## 77. Planet shader duplicates counted; KIT-HINT3 read; G against C0 (2026-12-05 12:06Z)

### 77.1 Duplicate count on our NIR (closes 75.3 and 75.4; M)

Input: the NIR of 428487dae22a5191 before the backend, from the offline dump of 2026-11-10 (5755 instructions,
37 loops; its statistics equal today's receipt). Counted by operation and operand text.

| operation | instances | repeating an operand already used | inside loops | note |
|---|---|---|---|---|
| reciprocal | 203 | 0 | 188 | 166 are used once; 29 take an operand defined outside their loop |
| sine | 64 | 0 | 64 | |
| texture sample | 79 | 0 | 56 | |
| reciprocal square root | 70 | 10 | 54 | two values, each recomputed in six unrolled copies |
| all pure operations | 4534 | 101 (2.2 %) | | round-to-even 28, negate 23, multiply 15, compare 9, reciprocal square root 9 |

- Class (a) for the three operations asked about: ZERO. Hypothesis H1 of 75.3 (one reciprocal per component of a
  scalarised vector divide) is refuted: no two reciprocals share an operand, and no divide is left in the NIR.
- The 101 duplicates that do exist are 2 % of the shader and sit at loop depth 1 (84 of them): once per unrolled
  copy of the outer body, not in the ray-march bodies. Examples: the negation of one component repeated in 12
  copies; three products of the same two values in six copies each; the layer rounding of 75.2. Common
  subexpression elimination cannot merge them because the copies do not dominate one another; a hoisting pass
  could. Their executed cost is small (once per outer trip).
- Class (b) beyond 75.2: 29 reciprocals inside loops with an operand from outside. Not sized; at most one
  instruction each per iteration of the loop they sit in.
- So the answer to the architect's question stands as in 75.6, now with the count: the static excess is
  instantiation; no front-end or middle-end lever larger than loop-invariant motion is visible.

### 77.2 What MT-CF1 is, and what its 0.12 ms means

Read from the blob's manifest and diff (`.local/traversal-transplant`), and the GPU line's design note:

- MT-CF1 is Apple's traversal code with 36 inert control-flow instructions ADDED per loop trip: after each of the
  14 plane tests two "else" instructions that cancel each other, and after four of them a loop-exit test and a
  jump. Nothing else changes: same tests, loads, waits, registers (1024 threads).
- It was built to imitate our loop shape (a break after each group of tests instead of Apple's single nest).
- Per trip, ours against Apple's code (M, today's listings): control-flow instructions 126 against 117. By
  kind: else 19 / 5, loop-exit tests 6 / 1, conditional jumps 20 / 36, if 38 / 37, pop 40 / 37.
- So the blob adds 28 "else" where our real excess is 14, adds 4 exit tests where ours is 5, and adds 4 jumps
  where we have 16 FEWER than Apple. It over-states our form.

Meaning for the compiler (I):
- Proven by the arm: control-flow instructions executed in this loop are not free. 36 per trip cost 0.1225 ms
  per frame, 0.0034 ms each.
- NOT proven: that our real form costs 0.12. At the blob's price our 19 extra else / exit instructions are worth
  0.065 ms; if Apple's 16 extra jumps cost the same, the net is about 0.01. The buildable prize of a
  "break-to-nest" pass is therefore 0.01-0.07 ms, not 0.12.
- It is buildable (the design note names the transform: a new NIR pass, the inverse of Mesa's loop-terminator
  flattening; stock loop-terminator merging does not fire here, measured by the line). It is not an artefact of
  the blob in kind, only in size.
- Cheapest discriminator for the size, no build: two more blobs by the same tool in one kit - one with only the
  four exit tests and no else pairs, one with 36 inert arithmetic instructions at the same places. The first
  prices the instruction kinds separately; the second says whether any instruction in this loop costs 0.0034 ms
  or only control flow does (on k48 inert arithmetic cost nothing, EXP3023).

### 77.3 The 0.20 ms without an owner: candidates and the cheapest discriminator for each

G 0.3196 = discard marks 0.009 + cache marks 0.031 + control-flow blob 0.1225 (an upper figure, see above) +
remainder 0.197. Per loop trip our code against Apple's (M): instructions 561 / 602, waits 28 / 16, device loads
21 / 18 in 21 / 14 runs before the per-block switch, shared-memory loads 45 / 43, atomics 6 / 6, stores 6 / 7,
register moves 30 / 22.

| candidate | static difference per trip | priced so far | cheapest discriminator |
|---|---|---|---|
| waits | 12 more (28 against 16) | 0.02-0.03 by earlier kits, on other shapes | the wait-mutation blob that already exists beside MT-CF1 (MTW1), one arm |
| load issue runs | 7 more in the loop, 32 more in the kernel | 0.031 measured for 19 of them (per block); about 0.05 for all | per block is the measurement; the rest is class B, parked |
| control-flow form | see 77.2 | 0.01-0.07 | the two blobs of 77.2 |
| masked execution (my hypothesis: with few live threads the per-trip cost is control flow and waits, not arithmetic) | not a static count | none | the arithmetic-padding blob of 77.2: no cost = supports it |
| device loads | 3 more | none | a blob with three inert loads grouped into existing runs |
| register moves | 8 more | none; cost nothing on k48 | covered by the arithmetic-padding blob |
| something not visible in listings (code placement, launch state) | | | "ours relocated" already ran equal to ours (EXP3076 oR): placement is excluded |

The remainder is 0.20 only if the blob effects add; they were measured one at a time on Apple's code. Honest
statement: waits and control flow are the two per-trip differences large enough to matter; neither is priced on
this kernel in our own form. The MT-CF1 result makes "per-trip control instructions in a masked loop" the
leading family, and the uniform cost per region of the cut series fits a per-trip cost of that kind.

### 77.4 G = 0.32 against C0 = +0.18 above macOS: the numbers do not close

All in ms per frame, benchmark window 14-84 s where a window applies.

- Today's G (EXP3105, 3042 source, full barrier in every arm, one traversal launch per job): 0.3196. The
  barrier word is in both arms, so it is not in G.
- C0 on 3047 (lean barrier): ours 5.78, macOS 5.60, +0.18. On 3040 (full barrier) it was +0.33; the lean
  barrier took 0.15 off C0 (EXP3098). So on G's own basis C0 was +0.33.
- Apple's code on our stack would take C0 down by 0.32 (traversal) + about 0.08 (k48) + about 0.08 (k49, both
  from the record, after C-ROW) = 0.48.
- 5.78 - 0.48 = 5.30, which is 0.30 BELOW macOS's 5.60. With per block's 0.03 already in, 0.27.
- Our C0 by part (EXP3104 split arms scaled to this window, less the split's own 0.14): head before the
  traversal 2.70, traversal 1.60, tail 0.32, k48 0.68, k49 0.26, de951f8f job 0.38.
- Windows: G is 0.32 in the kit's window and 0.35 in the jobsplit window; not a factor of two. The macOS split
  tool costs 0.07 ms on the whole frame (score 10073 against 10117), so it cannot inflate C0 by 0.3.

So of the three explanations offered, the barrier and the windows are excluded by numbers, and what remains is:
the rest of C0 (head, tail, de951f8f: 3.4 ms on our side) runs about 0.3 ms faster on our stack than the same
work on macOS, OR Apple's three kernels do not gain on macOS what they gain on our stack. The data on disk
cannot separate these two. The macOS session decides it: its call list names which of Apple's six C0 encoders
hold the five traversal dispatches, k48 and k49 (by dispatch grid), and its stage file times each encoder.
Apple's six C0 encoders today read 0.52 / 0.85 / 0.00 / 1.32 / 2.76 / 0.15 (M, 16.2); if 1.32 is the traversal
encoder, macOS's own traversal is only 0.17-0.28 below ours, not 0.32, and 2.76 against our head's 2.70 says
the head is at parity. That reading is a guess until the call list arrives.

Consequence for the ledger of 73: C0's rows must not be summed; "at most 0.18" stays the group's gap, and the
transplant figures are sizes on our stack, not shares of the macOS gap.

## 78. Sizing blobs for the traversal-mutation kit, and what each outcome means (registered 12:09Z, before data)

Ordered by the architect. Blobs are under `.local/gap-review-mt/` (untracked: they contain Apple's code), with
their builders, manifests, diffs and SHA256SUMS. Base of all: the m183 transplant blob (sha256 f8c9793d...).
Built with the GPU line's rewriter and the reference disassembler, as MT-CF1 was.

| blob | what is added per loop trip | register count | sha256 | loader receipt (code size, hash) |
|---|---|---|---|---|
| MT-EXIT | MT-CF1's four neutral exit tests only (4 exit tests + 4 jumps to the next instruction), no else pair | 102 | cc6268486602ca659058620accbc958333d50ceb73b293e5af8b509bcccfc731 | 00001d10 4b214f7f |
| MT-PAD | 36 inert adds on a register Apple's code does not use, at MT-CF1's 14 places in MT-CF1's counts (2, or 4 after tests 5, 10, 13, 14) | 104 | 6e3c21e496d4f9bd8703ec210bddc33adaf62ca27682907fc78f89a794bd49d1 | 00001e00 abd6ac1b |
| MT-WAITL (not ordered; see below) | 11 waits, one right after every in-loop device load that Apple does not already wait for at once | 102 | 518419b7df83f424ef3be681e97d028b6d214428f29d42c9463ac7b7ddd6e26e | 00001cf6 650b1c13 |

Acceptance, all three (builder's own check, PASS): stub and preamble identical to the base; Apple's 1060
instructions unchanged byte for byte apart from re-targeted branches; every branch lands on the image of its
target; only the declared instructions are added. MT-EXIT and MT-PAD in addition: the reference disassembler's
listing with the added lines removed equals the listing of Apple's code (1060 lines), and the added groups leave
every register (but the one MT-PAD writes) and the execution mask unchanged on 2000 random 32-lane states of the
disassembler's execution model.

Differences from MT-CF1 that are not the variable (stated so they are not discovered later):
- MT-PAD's adds are 8 bytes each, MT-CF1's instructions 6: code grows 288 bytes per trip against 216.
- MT-PAD raises the register count from 102 to 104 half-registers, as MT1 and MT2 did (same 1024-thread tier).
- MT-PAD's 36 adds form one dependency chain through their register.

Why MT-WAITL: the existing MTW1 cannot size what was asked. Its four waits sit in the entry code before the
loop (M: sites 0x4a, 0x52, 0x13c, 0x51c; the loop is 0xc3a..0x1bd2), so they run once per thread, not once per
trip. The per-trip difference is 12 waits (ours 28, Apple 16). MT-WAITL applies MTW1's own rule inside the loop
and adds 11. Seven of the 11 fall between two adjacent loads, so the blob also turns Apple's 14 in-loop issue
runs into 21, which is our number: it prices our wait form and our run form together. Whether it rides in the
kit is the architect's decision; MTW1 stays as ordered.

Reading: every arm as "back from aF", summed over the five launch positions, as in KIT-HINT3. Reference in the
same kit: CF1_back (0.1225 in EXP3105, confidence interval about 0.006 either way).

| outcome | meaning | consequence |
|---|---|---|
| PAD_back >= 0.08 | any instruction costs in this loop; the kind does not matter | masked-loop reading supported: the loop is limited by instructions issued per trip. Then our 41 FEWER instructions per trip should already be a gain, and the gap is elsewhere (waits). A break-to-nest pass is priced by its instruction count only |
| PAD_back <= 0.02 | arithmetic is free there; control-flow kind carries MT-CF1's cost | go to the EXIT rows |
| PAD_back between 0.02 and 0.08 | mixed | no decision from PAD; EXIT and WAITL are read on their own |
| EXIT_back >= 0.06 (half of CF1 from 8 of its 36 instructions) | exit tests are the expensive kind | break-to-nest pass sized at EXIT_back x 5 / 4 (we have 5 more exit tests than Apple, the blob adds 4) |
| EXIT_back <= 0.04 (uniform share would be 0.027) | exit tests are not special; the else pairs carry it, about (CF1 - EXIT) / 28 each | our 14 extra else at that price, less Apple's 16 extra jumps at the price EXIT gives for a jump: the pass is small |
| EXIT_back between 0.04 and 0.06 | not separated | sized as 0.04-0.07 |
| WAITL_back >= 0.05 | in-loop waits and the runs they break own a sized part | per wait WAITL_back / 11; our excess is 12. The lever is the scheduler's wait placement in loops, to be compared with per block's measured 0.031 |
| WAITL_back <= 0.02 | waits are not an owner in this loop | drop waits for the traversal |
| MTW1_back | information only | expected below 0.01 (four waits outside the loop) |

Validity as in KIT-HINT3 (gates with the corrected sign rule, at least 500 jobs per class, off arms agreeing).
If CF1_back in the new kit is not within 0.02 of 0.1225, the kit is read against its own CF1_back and the
thresholds scale with it.

NOT PROVEN: that the disassembler's execution model matches hardware for the added instructions (the output gate
on hardware is the check, as for MT-CF1); MT-WAITL was not run through the line's second independent checker.

## 79. EXP3106 produced no capture; cause, fix, and what the host canary already shows (2026-12-05 13:59Z)

EXP3106 (macOS under the hypervisor) ran and scored (F1 10121, S1 10130, T1 10124, L1 10128, F2 10116) but wrote
no capture file. Cause (M, on the host): the installed GravityMark is signed with the hardened runtime and
ignores an inserted library; with the split tool inserted it wrote no file, while an ad-hoc re-signed copy of
the same app wrote 36197 rows in 15 s. The captures of 2026-11-05 used such a copy in the user's diagnostics
folder (R, the scripts of that day and the hazard README). My script used the installed app, and my host test
used my own test program, which could not show this. My miss.

Fix (`rstage.command` v2, folder hash list renewed): every run uses an ad-hoc signed copy (the existing one if
present, else a copy made in the session folder and signed there; the installed app and the system are not
touched); a canary of 15 s per tool must produce data rows before the idle or the script stops; idle and pauses
shortened, about 25 minutes. The script's own canary passed on the host with the real application.

The reader was hardened on that real output: an encoder with no work writes no sample and its slots keep old
values, so the tick fit now uses each command buffer's latest sample and drops samples outside their own
command buffer; such encoders count as zero.

What the host canary already gives. The application is the same build (1.89) as on the bench machine; the GPU
is not (the host's is a later model), so call structure and pass set-up carry over (I: the application does not
choose its calls by GPU; not verified on the M1), times do not.

Application facts of one frame (M, 2694 frames with one pattern, 21 encoders):
- Every compute encoder is serial.
- The render passes draw by executing indirect command buffers with a GPU-side range: 2 executions in R1, 1 in
  R3, 3 in the first R5 pass, 1 in the second. No counted multi-draw exists on this side at all. This is the
  answer to section 15.6's open question: where the Direct3D port issues seven counted indexed draws, which our
  driver expands with seven compute kernels placed at the tail of the preceding compute job, the Metal port
  hands the hardware a prepared command list. Apple's side has no expansion work, and nothing ties the
  geometry stage of R5 to the end of C4.
- R1: one 4096x4096 depth target, cleared, stored. R3: four colour targets (16-bit float, 16-bit normalised,
  10-bit, 8-bit) and depth, all cleared and stored.
- R5 is two passes on the same colour and depth targets. The first loads both and does NOT store depth; the
  second loads both and stores both. So between them the depth the second pass loads is the one from before the
  first pass: the first pass's depth writes are thrown away by the application.
- R7: an 8-bit colour target with a combined depth and stencil target, all cleared and stored; nine direct
  indexed draws (ours: six).
- C4 is one dispatch of 160x90 groups of 8x8 threads. C6 is six dispatches.
- Blits: five small buffer copies per frame (16 to 2496 bytes).

Stage structure on the host's GPU (M; times are that machine's and are not comparable):
- R5's first pass starts its geometry stage while C4 runs in 100 % of frames (overlap 0.39 ms there), its pixel
  stage starts when C4 ends. R7 the same against C6 (100 %). R1, R3 and R5's second pass never start early.
- R7's geometry stage is 0.007 ms and its pixel stage 0.057 ms on that GPU; all of its "time before the pixel
  stage" is waiting beside the compute, hidden from the frame.

What this changes on our side (I):
- R7's 0.18 ms before the pixel stage (72, 74) is then not vertex work to be made faster; on Apple's stack the
  same phase is hidden beside C6. The waiver A/B on R7 was neutral on ours, which now needs explaining: either
  the waiver did not actually start the geometry stage early, or our geometry stage for R7 is not small.
  KIT-RSTAGE's wait and geometry columns for R7 answer exactly this.
- R5 part (a) has a different root than "the expansion kernels are in the wrong batch": the kernels exist only
  because counted draws are expanded in compute. A native path for a prepared command list would remove the
  kernels (0.07-0.10 ms in C4, more in C0 and C2) and the dependency at once. Whether the hardware interface our
  driver uses can express that is NOT KNOWN to me; it is the question to put to the Asahi sources next.
- The discarded depth store of the first R5 pass is a load / store difference our single pass cannot have.

The full reader output of the host canary is kept untracked under `.local/gap-review-macos-host/`.
NOT PROVEN: any of the above on the M1; the session on the bench machine is still needed for times.

## 80. How a GPU-driven draw list reaches the geometry stage: Apple's driver, Asahi, and our options (14:04Z)

Ordered by the architect. Sources: Apple's G13 user driver as shipped on the host (macOS 27; the same caveat as
section 21: not the bench machine's 15.7.8 build; disassembly untracked under
`.local/reference/agxmetal13_3-host-macos27`), the pinned Mesa tree under `.local/reference/mesa`. CA = confirmed
in assembly (call structure, symbol names), R = read in source, I = inferred.

### 80.1 Apple: the draw list is consumed inside the render job's own geometry stage

- The render encoder's "execute commands with an indirect range" entry binds the range buffer as a resource of
  the pass and calls one common function (CA). That function contains NO compute dispatch and no call into the
  compute path. What it does call (CA): the vertex-program emitter twice, the primitive-type encoder twice, a
  "state-load program" emitter four times, and the ordinary render-state emit.
- The class that owns this path has four named pieces (CA, names): a "range execution" program variant, a "VDM
  patch-up" program variant, "patch the vertex control stream and reset", and the state-load program emitter.
  "Variant" is the driver's word for a vertex or fragment program, as opposed to the compute side of the same
  feature, which has a "range execution SHADER" and a "patch execution SHADER" of its own.
- Reading (I): for a render pass the driver puts two internal draws into the pass's own control stream. Their
  vertex programs run in the geometry stage, read the range from the application's buffer, and patch the part of
  the control stream that follows so that it links into the prepared commands of the indirect command buffer
  (the function builds stream-link headers, CA: the link block type constant is OR-ed into four words). The
  prepared commands themselves live in GPU memory as stream fragments written when the application encoded them.
- So Apple neither hands the hardware an application-written stream as it is, nor runs a hidden compute kernel
  in a compute job. It runs a small PROGRAM IN THE GEOMETRY STAGE that edits the stream ahead of the reader.
- This explains the stage data without anything else: R5's first pass needs only the range buffer and the
  prepared commands. Neither is written by C4 (one image-writing dispatch), so its geometry stage starts beside
  C4 in every frame and only its pixel stage waits for C4's image. A pass whose range IS written by the compute
  just before it must wait, which fits R1 and R3 never starting early (I).
- NOT READ: the two programs' code, the exact words they patch, what the "reset" restores, how the reader is
  kept from running past the patch point before it is written (a barrier word in the stream is the obvious
  candidate; the stream's barrier has a cache-invalidate bit), and the blit-encoder helpers named "copy / reset
  indirect command buffer with the geometry stage", which show the same technique used for copies.

### 80.2 Asahi / Mesa: a compute kernel every time; the stream has call and return but no counted form

- Stream format (R, `src/asahi/genxml/cmdbuf.xml`): the vertex control stream has a link block with a "with
  return" bit (a call), a barrier block with a "returns" bit (the return), and a draw block that can take its
  arguments from an "indirect buffer" address: one draw whose counts are read from memory. There is no block
  that repeats, counts from memory or branches on memory. The file's own comment says conditional branching
  and calls "may be supported" by analogy with another vendor's format: not established.
- Helpers (R, `src/asahi/libagx/libagx_dgc.h`): jump, call and return writers for both streams, meant for
  kernels that write stream fragments on the GPU.
- OpenGL driver (R, `src/gallium/drivers/asahi/agx_state.c`): a single indirect draw is native (the draw block
  reads the argument buffer). Anything with a draw count from memory, or needing primitive-restart unrolling,
  goes through a compute kernel that writes a stream fragment into a heap, and the main stream calls it.
- Vulkan driver (R, `src/asahi/vulkan/hk_cmd_draw.c`, the indirect-count entry): a compute kernel over the
  maximum draw count copies the records into a private buffer and neutralises those past the count; then the
  CPU emits one native indirect draw per record up to the MAXIMUM count. With GravityMark's maximum of 120000
  per call that is 120000 draw blocks per call; not usable here.
- So Asahi has no path without a compute kernel for a GPU-side count, and nothing in Mesa uses a geometry-stage
  program to edit the stream. Our expansion kernels are Asahi's design, tuned (capacity sizing, folding).

### 80.3 Options for ExecuteIndirect with a count buffer, ranked

Sizes on our side: R5's wait before its pixel stage up to 0.14-0.15 ms; the seven kernels 0.12-0.16 ms per
frame by the model of 16.1 (four of them in C4: 0.07-0.10).

| option | removes | interface risk |
|---|---|---|
| A. Apple's way: an internal draw at the head of the pass whose vertex program reads the count and the records and writes the draw blocks into stream space the main stream then calls | all seven kernels and R5's dependency on C4: up to 0.25-0.30 ms | high. Unknown: whether the stream reader sees words written by a geometry-stage program earlier in the same stream, what must separate writer and reader, whether a vertex program may write memory in that position on our firmware interface. Nothing in Asahi does it |
| B. keep the kernels, place them in the batch that last wrote the count (74.4 step 1), then the waiver steps | R5's dependency (up to 0.14); no kernel time | low: all on interfaces we use; five steps |
| C. one expansion launch per pass instead of one per draw | 0.05-0.075 in C4, one launch in C0 | low |
| D. Asahi's Vulkan form (neutralise + native draws up to the maximum) | nothing: still a kernel, and 120000 draw blocks per call | not usable |

B and C can be combined and are independent of A. A is the only one that reaches Apple's structure.

Smallest hardware discriminator for A (a firmware-interface experiment, so it needs explicit permission and its
own BEFORE): one pass with two draws in a test program. Draw 1's vertex shader writes a fixed pattern into a
buffer that the stream calls right after it; the pattern is either a valid one-triangle draw block followed by
a return, or a bare return. Draw 2 follows. Readings: the triangle appears or not; the pass completes or
faults. Three arms: no separator between writer and call, a stream barrier between them, the barrier with its
cache-invalidate bit. If no arm shows the written block executed, A is closed on our interface. Before any of
that, offline: read the two Apple programs and the patch function (80.1 NOT READ list); that may name the
separator and make the experiment a confirmation instead of a search.

### 80.4 For the bench session's call list

Which compute encoder writes what R5's first pass executes cannot be read from my call-list tool: it logs
calls, not resource identities. The resource-tracking capture of 2026-11-05 (`MACOS-20261105-hazard`) logs
buffers and their uses per encoder and may answer it from disk: not read yet.

NOT PROVEN: everything marked I; that the bench machine's driver build behaves as the host's; that our
firmware interface allows A.

## 81. ONE-LAUNCH written: the counted draws of a pass share one expansion dispatch (14:12Z)

Ordered by the architect (option C of 80.3). Branch `claude/gpu-gap-one-launch`, commit
fd45e9696fe0986bcec5bea980473858d1d0bf6d on the candidate line's tip 1cdb603c8; patch
`patches/ONELAUNCH-v1-on-1cdb603c8.patch` (sha256 7f0bfee1ae7eb4e39923b71e41c46d1a5f4ac8030363e22c2bc8de6b6447c2ad).
Switch `APPLE_AGX_D3D12_STREAM_ONE_LAUNCH=1` exactly; default off. Not compiled with MSVC. No hardware.

What it does.
- Today every counted draw launches its own expansion kernel into the pass's launcher (the folded compute
  batch, an expansion batch, or the render's own compute stream): four launches for R5, two for R1, one for R3.
- With the switch the first counted draw opens a small table in the launcher's pool and launches ONE dispatch
  of a second kernel entry that reads the table. The launch takes its grid from the table (the hardware's
  indirect-grid launch form, the one application indirect dispatches already use), so a later draw is added by
  writing its parameter block address and its range of work-items into the table; no further launch.
- A draw is added only if the table's launch is still the last thing in the launcher's compute stream, the
  table was opened for the same render batch, and one of its eight slots is free. Otherwise the draw opens a new
  table with its own launch. So the expansion of an added draw runs where its own launch would have run.
- Each draw keeps its own parameter block and its own output buffers. A work-item finds its draw by range and
  then runs the unchanged per-draw code with its own index inside that draw.

Invariants and tests (`tests/test_stream_one_launch.py`, 4 tests; the 41 tests of the stream family pass,
including the host compile of the projected driver sources with the generated launch macros):
- Byte identity: for five draws of different shapes (indexed and not, with and without a count buffer, bounded
  grid, per-record parameters, GPU count above capacity, GPU count zero) the table kernel writes exactly the
  bytes the per-draw kernel writes - records, terminator, shader-parameter slots, tails and guard bytes - and
  the same feedback words; checked after every prefix of the table (1 to 5 draws), running every work-item of
  the rounded-up grid and 96 beyond, in reverse order, under the address and undefined-behaviour sanitisers.
  A draw not in the table is untouched; an empty table writes nothing.
- The existing kernel's compiled code is unchanged for both chip targets (hash pinned): with the switch off the
  hardware runs the validated binary. The generator reproduced the checked-in binary before my change.
- Text pins for the switch reader, the three clauses of the add rule, the grid rounding and the batch-field
  reset. Two mutations of the table kernel (wrong local index; off-by-one range) fail the byte-identity test.

Compile cost, as promised: none at run time. The kernel is precompiled at build; the build carries one more
precompiled entry (1123 words per chip target against 1080 for the existing one). No shader is compiled per
launch or per draw.

Registered prediction (unchanged): C4 exact -0.05..-0.075 ms per frame (three launches fewer at 0.017-0.025 ms
each by the model of 16.1); C0 one launch fewer (-0.017..-0.025); C2 unchanged (one draw); renders unchanged;
frame about -0.07..-0.10. Below the 0.05 line only if the per-launch model is high by half. Stream bytes equal,
so the image must be equal.

NOT DONE / NOT PROVEN:
- The emitter path with the switch ON is compiled on the host but not executed there: the two existing emitter
  harnesses model only the per-draw launch. Its logic rests on the text pins and on reading.
- An indirect-grid launch of an INTERNAL kernel is new: internal launches have used fixed grids so far. The
  hardware form itself is in daily use for application dispatches. First hardware gate: the correctness suite
  and GravityMark's image compare with the switch on, before any timing.
- The fold receipts still count draws, not launches (seven per frame either way); the only run-time trace of
  the switch is two note texts ("table opened", "draw appended"). A launch counter receipt is not added.
- MSVC; the full host suite; a CHANGES row.

## 82. Option A, offline part 1: what Apple writes around an indirect command buffer range (14:15Z)

Build read: the G13 user driver as shipped on the HOST (macOS 27.0.1). The bench machine's 15.7.8 build is not
on disk; everything below could differ there. CA = confirmed in assembly; I = inferred.

### 82.1 The two programs are vertex programs compiled by the system's shader compiler

- The "range execution" and "VDM patch-up" pieces are each built once per device as a VERTEX program variant
  (CA: the builder constructs a vertex program variant, a vertex state configuration and a render pipeline and
  sets the variant as the pipeline's vertex program). They are requested from the shader compiler by a
  program key with a fixed stream token (two different tokens) in the driver-shader compilation mode.
- So their code is not in the user driver: the compiler service generates it from the token. Reading the
  programs themselves needs the compiler's binary or a compiled copy captured on a machine. NOT DONE.
- The compute encoder's version of the feature uses two compute shaders obtained the same way.

### 82.2 The words the driver itself writes at the end of an execute (CA, one function read in full)

The function that closes an execute ("patch the vertex control stream and reset") writes only two kinds of
word, into two separate stream segments of the pass plus one earlier location it was handed:

- a stream link (jump, no return bit) to an address: block type 4 with the target's high 8 and low 32 bits;
- a barrier word immediately before a link at the end of a segment. Two values: 0x21000160 at the end of the
  second segment and 0x21000960 at the end of the first. In Asahi's field names for the vertex-stream barrier
  both set "unk 5", "unk 6", "unk 8" and "unk 24"; the second also "unk 11". Neither sets the
  shader-cache-invalidate bit (bit 3) nor the "returns" bit.

Sequence: the location it was handed is patched with a link into a pending segment (or straight to the
continuation); the second segment gets barrier + link onward; the first segment gets barrier + link to the
address the caller passes as the place to resume; a word count the caller keeps is bumped per barrier; a stored
count is written into a header word of the prepared commands; the pending state is cleared.

So the answer to "what separates writer and reader" on this build is: a vertex-stream BARRIER word followed by
a LINK into another stream segment. No call / return pair, no shader-cache invalidate, nothing outside the
stream. The link targets are computed on the CPU at encode time; what the vertex programs write at run time is
then inside the linked segments (I: not read, see 82.1).

### 82.3 The same separator exists in Asahi

- Asahi's helper for a vertex-stream barrier on the M1's chip sets "unk 5", "unk 6", "unk 8", "unk 11" and
  "unk 20" (R, libagx_dgc.h): word 0x20100960. Apple's first-segment word is 0x21000960: the same low bits, with
  "unk 24" where Asahi has "unk 20". Asahi sets "unk 24" only for the larger chips.
- Asahi emits that barrier in exactly one situation in the OpenGL driver (R, agx_state.c, after a draw): when a
  geometry-stage program has written memory (transform feedback) "for consistency", i.e. so that later work in
  the same stream sees those writes. That is the use Apple makes of it here.
- New relative to Asahi: the memory written is control-stream words that the stream reader itself consumes
  after the barrier and link. Asahi never does that.

### 82.4 Against the architect's three questions

1. Which words are written and where: by the driver, links and barrier words at segment ends (82.2). By the
   two vertex programs: not read (compiler-generated).
2. What separates writer and reader: a barrier word, then a link into a different stream segment.
3. Anything in the render command structure that our firmware path does not set: nothing in this function
   touches the render command; it only edits stream memory and counts barrier words. The count it bumps and
   the "stored count written into the prepared commands" header are driver bookkeeping (I). Whether the
   submission carries that barrier count to the firmware is NOT READ; if it does, it is a field to compare
   with our render command.

What the single-arm confirmation would be, if ordered: draw 1's vertex shader writes a draw block and a link
back into a second stream segment; the main stream has barrier 0x20100960 (Asahi's validated word for this
chip) and a link to that segment; reading = the block's triangle appears. One fallback arm with Apple's
0x21000960. Not requested by me; the decision and the recovery path are the owner's.

NOT PROVEN: the vertex programs' behaviour; that "unk 24" against "unk 20" is a chip difference and not a
requirement of this use; the bench machine's build; anything on hardware.

Addendum to 81 (14:52Z): receipt added at the GPU line's request, commit
d8353850f5a37f438ed2272cf8f6f17534d18952 on `claude/gpu-gap-one-launch`; both commits as
`patches/ONELAUNCH-v2-on-1cdb603c8.patch` (sha256 396cbf9a00f051ac1298ea90618c57fb6104360b4290a6619ee5fbb8e938be89).
`measure-d3d12-stream-one-launch {tables opened, draws appended, stream draws, switch state}`, one row per
present beside the counted-fold row, printed with the switch off too. "Stream draws" counts every counted draw
that took the GPU stream path, folded or not; with the switch on opened + appended = stream draws. Expected per
frame in GravityMark: on 3 / 4 / 7 / 1, off 0 / 0 / 7 / 0. The switch reader moved to the header the receipt
code shares; one reader. Tests: 5 in the new file, the stream family passes. The scene and owner files that
print the receipt are Windows code and are NOT compiled on the host: their part rests on text pins until MSVC.

## 83. From the M1's own resource capture: what each render pass executes and who writes it (14:53Z)

Source: `MACOS-20261105-hazard/hazard-fhd.csv.gz`, recorded on the bench machine itself under macOS 15.7.8 on
2026-11-05 (full-HD run, 300 frames after warm-up; every frame has the same 21 encoders). It logs, per encoder,
the kind, the dispatch type, the pass attachments with load and store actions, the number of work items and
every bound resource with its stage bits. All M. This closes several "not proven on the M1" items of 79 without
a new session.

Per frame on the M1:
- All eleven compute encoders are serial.
- Work items: C0's six encoders 1 / 11 / 0 / 55 / 57 / 10; R1 2; C2's two encoders 34 / 10; R3 1; C4 1;
  R5's two passes 3 and 1; C6's two encoders 4 / 2; R7 6.
- Pass set-up (clear, load, store, discard):
  - R1: depth cleared, stored.
  - R3: four colour targets and depth, all cleared and stored.
  - R5 first pass: colour loaded and stored; depth loaded and NOT stored.
  - R5 second pass: colour loaded and stored; depth loaded and stored.
  - R7: colour, depth and stencil cleared and stored.
  This equals the host canary of 79 except R7's draw count (6 here, as on our side; 9 on the host's GPU).

What the render passes execute:
- R1, R3 and both R5 passes bind the same two resources with the "indirect" stage bit: one object that only
  render passes bind (the prepared command list) and one 1 MiB buffer.
- That 1 MiB buffer is also bound, as a compute resource, by exactly two compute encoders: the LAST encoder of
  C0 (index 9, ten dispatches) and the LAST encoder of C2 (index 13, ten dispatches). C4's encoder does not bind
  it. No compute encoder binds the prepared command list.

So on Apple's side (I, from the bindings; a binding does not say read or write, but no other encoder could
write it):
- The ranges R1 executes are written by the encoder right before it; the same for R3. Those two passes cannot
  start early, and they do not (0 % in 11.2).
- The ranges both R5 passes execute were last written by C2's last encoder, two jobs earlier. C4 has nothing to
  do with them. That is why R5's geometry stage starts beside C4 in every frame: it has no dependency on C4 at
  all. Only its pixel stage does (C4 writes the image it loads).
- The prepared command list itself is static during the frame.

This is the same fact section 15.3 found on our side from the other direction (R5's argument and count buffers
were last written by C0 or C2, not C4). The dependency of R5's geometry on C4 exists only on our stack, created
by where the expansion kernels are placed. Option B's premise is therefore confirmed from Apple's side, and the
target batch for R5's kernels is C2's tail (with R3's), which is where the counts are final.

A consequence for sizes (I): the ten dispatches at the end of C0 and of C2 are the culling step that produces
the ranges. On our side the corresponding kernels are followed by our expansion kernels; on Apple's by nothing.

NOT PROVEN: read against write for the 1 MiB buffer (bind only); the HD run (this file is the full-HD run; the
application's structure does not depend on resolution, I).

Reader for KIT-RSTAGE (14:54Z): `patches/rstage_ours.py <tools dir> <umd log>` prints, per render job
(R1 R3 R5 R7) over benchmark seconds 14-84, wait (geometry start minus the previous compute's end; negative =
started while it ran), geometry, pixel, span, the share of frames that started early, and - if the pixel-start
stamp is fresh - gap and pixel alone. Each row says FRESH, STALE or MIXED for the geometry-start stamp, so an arm
without the device value cannot be read as numbers. Tested: on EXP3104 p1 (value off) all four rows say STALE and
pixel / span equal section 72's (0.743 / 2.101, 0.956 / 2.026, 1.615 / 1.795, 0.297 / 0.470); on a synthetic log
with known stamps it returns the inputs exactly. The rows map one to one onto the macOS reader's RENDER rows.

Addendum to 82.4 item 3 (14:55Z, same host build, CA): the count that the patch function bumps is a
field of the render context that every barrier emitter of a pass uses - the application's memory-barrier
entries, the queue-stage barrier entries, the protected-content barrier and the end of the pass. So it is the
pass's general count of barrier words in its vertex stream, not something specific to indirect command buffers.
The patch function is called from exactly those places: the end of a pass and the memory-barrier entries, i.e.
a pending indirect range is closed off whenever a barrier or the pass end comes. Where the count is consumed
(whether it is copied into the submission) was not found with one search of the disassembly: still NOT READ.
The indirect-command objects also have a per-command barrier flag in the application interface (set / clear /
query), which fits the same mechanism: a barrier word between prepared commands.

## 84. C0's encoders mapped to our kernels; G against C0 again; the on-screen score (15:23Z)

### 84.1 Our dispatch sequence and Apple's are the same sequence (M)

Sources: the M1 capture with dispatch records (`MACOS-20261105-hazard/split2-hd.csv.gz`: per encoder, per
dispatch the kernel object, direct or indirect, grid and threads per group) and one frame of our dispatch
receipts (EXP3104 p1). Aligned by the grid of each dispatch (indirect ones as "indirect"):

- Ours 173 dispatches per frame, Apple 185. The two sequences are identical except for 12 dispatches that only
  Apple has: one direct and five indirect dispatches of 64-thread groups at the start of the LAST encoder of C0
  and again of the LAST encoder of C2. Those are the two encoders that bind the range buffer the render passes
  execute (83). So the Metal port prepares its draw ranges with six extra application dispatches twice per
  frame, where the Direct3D port leaves the count to the driver's expansion.
- Apple's encoder boundaries in our dispatch numbering (0-based): C0 = encoder 0: dispatch 0; encoder 1: 1-11;
  encoder 5: 12-66; encoder 7: 67-123; encoder 9: 124-127 plus the six extra. C2 = encoder 11: 128-161;
  encoder 13: 162-165 plus six. C4 = encoder 15: 166 (bdb1944a). C6 = encoders 18, 19: 167-172.
- Our tracked kernels: the five traversal launches (89-93), 9f0d0b9d (113), k48 (115), k49 (116) and de951f8f
  (117) are ALL in Apple's encoder 7. 9726b186 (156) is in encoder 11. So my guess in 77.4 that Apple's
  1.3 ms encoder was the traversal was wrong: the traversal sits in the 2.7 ms encoder with 52 other
  dispatches. Apple's own traversal time cannot be read from any capture on disk.

### 84.2 What that does to "G 0.32 against C0 +0.18"

Apple's own time per C0 encoder in this capture (benchmark seconds 14-84, 4260 frames): 0.516 / 0.842 / 0 /
1.266 / 2.708 / 0.142, sum 5.48. The other capture (`split-hd`, used in 72) gives 5.60 for C0. The two macOS
captures of the same day differ by 0.12 ms in C0 alone: the reference is not better than that.

Ours, same window (EXP3104 split arms scaled, split overhead removed): dispatches 0-88 (the job before the
traversal) 2.70; traversal 1.60; 94-114 0.32; k48 0.68; k49 0.26; 117-127 0.38; sum 5.80 (5.78 unsplit).

- Against this capture C0 is +0.30, not +0.18. With the transplant sizes (0.32 + 0.08 + 0.08 = 0.48, all inside
  encoder 7's range) the rest of C0 would have to be 0.18 ahead of Apple, not 0.30.
- Range by range, as far as boundaries allow: our dispatches 89-127 take 3.24 ms; Apple's encoders 7 and 9
  together (dispatches 67-127 plus six of its own) take 2.85. So in that range we are at least 0.39 behind, and
  more by whatever our dispatches 67-88 cost. Then our dispatches 0-66 must be ahead of Apple's encoders 0, 1
  and 5 (2.62) by the same amount: ours is 2.70 minus the cost of 67-88.
- So the picture is consistent in direction: the part of C0 with the traversal, k48 and k49 is behind by about
  what the transplants say, and the first 67 dispatches (mostly a group of six small kernels repeated nine
  times) run faster on our stack than on macOS. The size of that lead (0.1-0.3) is not measured: no boundary of
  ours coincides with Apple's except the ends of C0.
- What would measure it (proposal, no build): one arm that cuts our C0 at Apple's encoder boundaries, i.e.
  before dispatches 1, 12, 67 and 124 of the frame. The existing split is by kernel tag; the tags at 12 and 67
  occur many times per frame, so this needs a split by dispatch position, or tags only at 1 (351c2c36, twice per
  frame) and 124 / 162 (b0680339, exactly the two last-encoder starts). The second form needs no new code and
  already separates "encoder 9 and 13" on our side.

### 84.3 The score, and what the owner saw on screen

- The final score is the number of frames finished in the fixed 167.1 s window (M: macOS EXP3106 F1 has 10122
  time lines for score 10121; EXP2831 F1 10118 for 10117; ours EXP3086 f1 8908 for 8907; the reported frame
  rate is the score divided by 167.1). The model of section 3.1 holds.
- A running projection "frames so far / time so far x 167.1" reads, on macOS EXP3106 F1: 9720 after 5 s, 9978
  after 7 s, 10101 after 10 s. So "about 9500 with 160 s left" fits a display of that kind a few seconds in (I:
  I have not read how the application computes the displayed number). It is low at the start because of one
  0.32 s frame early in that run; the T1 run of the same session has no such frame and reads 10373 after 7 s.
- The same projection on ours (EXP3086 f1) reads 4211 after 7 s and 5784 after 10 s, because of the two
  frames of 2.90 s and 0.82 s. So the start stall is what such a display shows most strongly early in a run;
  its size is unchanged: 3.72 s lost on ours against 0.32 s (F1) or nothing (T1) on macOS.

## 85. Option A, offline part 2: the range-execution vertex program itself (15:25Z)

Where it is: the driver bundle ships its built-in programs precompiled, one archive per chip. The archive for
the M1's chip on the host (macOS 27.0.1; sha256 437bd0d4a195f7d2d4baab01ba80ef6aea12da402df1edea21d4b80151bed919,
copied untracked to `.local/reference/ds-g13g-host-macos27/`) holds 60 compiled programs in the same container
format as the application kernels of the oracle. Among them, by name: a graphics "execute indirect range"
program, a graphics "execute indirect state-load patch-up" program, a compute range-execution and a compute
patch program, and a blit program for indirect command buffers. Disassembled with the reference disassembler.
M for what the listing shows; I for what it means. Still the host's build, not 15.7.8.

The range-execution program (vertex stage, 29 instructions, 6 memory loads, 2 memory stores, no texture, no
output varying):
1. From its vertex index it addresses one 32-byte record of a table given by uniform.
2. It loads a pointer from the record and, through it, one word. If that word is zero it does nothing.
3. Otherwise it loads a second word through the same pointer, a 64-bit base address from the record, and two
   more 64-bit destination addresses from the record; and one 64-bit value from a fixed offset behind the base.
4. It computes "value + word x factor" as a 40-bit address, splits it into the high 8 and low 32 bits, and
   subtracts a uniform from the high part: the two-word layout of a stream link (82.2) with the block-type
   bits supplied by the uniform (I).
5. It waits for its loads, then STORES one word to the first destination and the two-word link to the second.

So the program does exactly what option A needs and nothing more: per record, read a range from application
memory, compute where the prepared commands of that range start, and write a stream link to that place into
stream memory, together with one word (the range's count, I) for the code that closes the range. It runs one
vertex per record; the "draw" that carries it produces no geometry.

The patch-up program is larger (638 instructions, 23 loads, mostly bit-field inserts and selects, 17 uniform
writes in its preamble): it assembles state words. NOT READ beyond its instruction mix. The compute
counterparts (73 instructions for the range kernel) do the same job for compute dispatch lists.

What this settles for option A:
- A geometry-stage program that writes stream-link words into the control stream of its own pass exists as
  shipped, compiled code for this chip. The mechanism is not an inference any more (for the host's build).
- The separator is the barrier word plus link of 82.2; the writer is this 29-instruction program.
- For our counted draws the equivalent would be a vertex program that reads the count and the argument
  records and writes draw blocks, not just one link, because our records are argument structs and not
  prepared stream fragments. That is more stores per record than Apple's program makes, but the same kind of
  write. Whether a vertex program may write that much, and what the barrier costs in the geometry stage, is
  not known.

NOT PROVEN: hardware behaviour on our firmware path; the 15.7.8 build; the patch-up program's role; which
uniform values the driver passes (table address, factor, link header).

## 86. Start stall: status of the work already done, checked against today's build (15:26Z)

Asked again by the architect as a score item. This note already holds the analysis (sections 10, 48, 48a, 49,
52, 54, 55, 59), which I re-read before writing; nothing below is new except the check on today's log. Score
ledger only; no steady-state ms here.

Size (M): ours loses 3.72 s in benchmark frames 2 and 3 (2.90 + 0.82, FULL run on 3040); macOS loses 0.23-0.32 s
in one early frame, or nothing (EXP2831 F1 0.234, EXP3106 F1 0.317, EXP3106 T1 none). About 185 points.

Today's build (M, EXP3104 p1, package 3050, traced PERF run): the stall frame is still there, 3.11 s (3.33 s on
3040's traced run). Inside it: 2760 texture copies, 323 level uploads, 36 buffer creations, 22 residency calls,
81 allocation queries - and 5 pipeline creations with their shader compiles.

1. What is inside the two frames (M, section 48, traced run on 3040; one thread does all of it):

   | part | frame 2, s | frame 3, s |
   |---|---|---|
   | physical allocation of 32 new buffers, 571 MiB (2.7 ms per MiB) | 1.56 | 0.12 with binding |
   | GPU address binding (0.31 of it waiting for the paging fence at creation) | 0.62 | |
   | one scene set-up call (grows the tile buffer; very likely the same pool path, 48a) | 0.41 | 0.04 |
   | texture level uploads on the CPU (three passes over the texels) | 0.11 | 0.41 |
   | about 7,700 small calls | 0.64 | 0.31 |

   Compiles: the eager compute compile and almost all pipeline creation happen before the benchmark window
   (242 pipeline receipts in the run, 5 inside the stall frame; on 3040 those were under 0.06 s together).
   So "compile before the window opens" and the shader-cache session are worth at most 0.06 s, about 3 points.
   They are not levers for this item.

2. macOS at the same point (R / I, 48 and 48a): its system page is the GPU page (16 KiB), so there is no
   contiguity search; resource memory is created unwired and wired at first use, so creating 600 MiB is
   bookkeeping and the cost is spread over the frames that touch it. Not read: where it zero-fills, and its
   buffer-to-texture path.

3. Levers, ranked, each with what exists:

   | lever | size, s | points | exists | proving receipt |
   |---|---|---|---|---|
   | keep the pool's slabs between launches (retention) | 1.1-1.6, plus 0.4 if the scene call follows | 60-100 | patch P3, two registry values, default unchanged | pool receipt: fast / chunked slab counts over the launch; allocation sum in frame 2 |
   | reserve taken at boot for the first launch | same part, first launch | same | patch P2, default off | pool receipt: slabs adopted before launch 1 |
   | relaxed-contiguity probe (can 16 KiB groups be had cheaply at all) | decides a redesign | - | patch P1, existing probe switch | probe receipt, yield and ms per MiB |
   | texture uploads with fewer CPU passes | 0.52 | 27 | timing receipt only (P4a) | per-level copy-out / re-arrangement / ring times |
   | paging-fence wait moved from creation to first use | 0.31 | 16 | written (deferred fence wait, section 59), default off | its own receipt: binds that did not wait, waits made later |
   | small calls | 0.9 | 45 | no owner found | none |

   All of these are on branch `claude/gpu-gap-stall` (five commits; NOT compiled with MSVC). KIT-STALL (one
   boot, three launches: control, retention, control) and KIT-STALL-R (boot reserve) are specified in section
   52 with predictions and keep rules. The GPU state of 2026-12-04 lists them at the end of the bench order;
   whether they are still queued I do not know.

What existing receipts cannot tell, and the smallest receipt that would:
- Whether slabs are released before the stall: no release receipt in the user log; the pool receipt read
  before and after a launch (already in KIT-STALL) answers it.
- How the scene set-up call splits between pool work and page-table updates: two more numbers in the
  per-process receipt; I did not add them blind (52, P4b). KIT-STALL's retention launch separates them
  without new code: the call falls below 0.1 s if it is pool-bound.
- Kernel against user time inside each part: not in any receipt; not needed to decide the levers above.
- The first launch after boot against later launches: KIT-STALL-R.

## 87. Option A, offline part 3: the patch-up vertex program, in outline (15:27Z)

Same archive and build as 85 (host, macOS 27.0.1). Outline from the listing (M); its purpose is I.

- 638 instructions. A preamble reads nine fields of a parameter block and writes 17 uniforms. The main part
  has 14 memory loads through structure pointers, three loops (two walk the set bits of a mask, one counts to
  a small fixed number) and FIVE memory stores: one word early, a read-modify-write of one 64-bit field, two
  single words into fixed slots of one record after long bit-field assembly, and one last word.
- Most of the code is bit-field extraction, insertion and selects: it assembles packed state words.
- Reading (I): it rewrites the state-load words inside the prepared commands so that they pick up state the
  encoder supplies at execute time - the application interface lets a prepared command inherit its pipeline
  and its buffers from the encoder, and the driver builds a binding-remap object next to this program (CA,
  82.1). It does not walk the range and does not write links; that is the range-execution program's job (85).

For option A on our side this program is NOT needed: our counted draws do not inherit state at execute time,
every record uses the pass's one pipeline and the draw block is written whole. What we would need is one
program of the range-execution kind, extended to write a draw block per record.

So the complete picture of Apple's mechanism on this build:
1. range execution (vertex program, 29 instructions): per range, compute the first prepared command's address
   and write a stream link to it, plus the count for the closing code;
2. patch-up (vertex program, 638 instructions): fix the inherited state words of the prepared commands;
3. the driver, at the next barrier or pass end: barrier word + link at each segment end (82.2).

NOT PROVEN: the purpose in the second bullet beyond its instruction mix and the neighbouring driver objects;
the 15.7.8 build; our hardware.
