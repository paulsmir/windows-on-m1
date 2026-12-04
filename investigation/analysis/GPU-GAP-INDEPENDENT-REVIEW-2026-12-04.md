# GravityMark gap to macOS: independent review (2026-12-04)

Author: the independent review session (branch `claude/gpu-gap-review-345755`). Offline only: existing logs, no
hardware run. M = measured by me today from the named file; I = inferred; H = hypothesis.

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
