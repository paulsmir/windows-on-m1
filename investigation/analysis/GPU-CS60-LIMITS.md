# What holds Counter-Strike 1.6 below 60 fps, and what would get it over (offline, 2026-11-19)

Scope: offline analysis of evidence that already exists. No bench run, no code change. Question: the CS 1.6
timedemo `agxbench` (3771 frames) runs at 52.5 fps (19.05 ms) on the accepted package. The owner's target is at
least 60 fps (16.67 ms). That needs -2.38 ms per frame. Labels used below: MEASURED (a receipt or counter in the
cited file), DERIVED (arithmetic on measured values), HYPOTHESIS (a mechanism no receipt shows yet), INFERENCE
(reasoning about Windows/x86 emulation that the evidence does not show directly).

## 0. Answer in four lines

1. **The benchmark is capped at 60 Hz by how it is built.** The operator's `config.cfg` has `gl_vsync "1"`
   (EXP1207). The ICD paces every swap on the display's vblank (G3, `agx_wgl_framebuffer.c`), and it presents
   through a 2-buffer FLIP_DISCARD swap chain that latches at vblank. When `hl.exe` runs on the P cluster, every
   steady 120-frame window is exactly 16.73 ms per frame, and the thread waits up to 7.5 ms per frame for the
   vblank (MEASURED, EXP2468 pk1/pk2). Under this setup the timedemo average is always below 60, so "at least
   60" cannot be reached without changing what is measured.
2. **The largest cost inside the timed demo is a start-up phase that our driver does not hide.** About 3771 x
   16.7 ms is steady rendering. The rest is a ~4.2 s (P cluster) / ~6.5-6.9 s (E cluster) phase at the start:
   4513 submits, 2667 allocations, 14.7k CPU waits on the GPU (~2.1 s waited) and 18k escapes. Only ~6 presents
   happen in that phase. Averaged over the demo this costs 1.5-1.6 ms per frame on E and 0.9 ms on P (MEASURED
   size; attributing it to first-use materialisation in the ICD is a HYPOTHESIS).
3. **On the E cluster (the default, because the P cores are parked) the steady frame is 17.8 ms.** 13.4 ms of it
   is the game thread's CPU time (x86-emulated game + ICD + D3D11 UMD, all on one thread). 1.6 ms is CPU waits
   on the GPU, including the present's synchronous fence wait. 0.7-1.1 ms is vblank waits. ~1.9 ms is not
   attributed.
4. **The GPU is not the limit.** It stays at its lowest p-state (396 MHz) for 100 % of every sampled CS run and is
   ~27 % busy. GPU latency adds to the frame only through the synchronous waits.

## 1. Evidence used

| Source | What was read |
|---|---|
| `.local/experiments/EXP2719-gcombo2/evidence/{EXP2719-gate,gc2}/cs-*/cs-bench-mem.csv, cs-bench.log` | hl CPU seconds per 3 s sample, working set, page faults, result line (accepted-package gate runs, 51.3-52.6 fps) |
| `EXP2731-r1r3`, `EXP2481-benchint`, `EXP2366-dp1`, `EXP2380-hold1full`, `EXP2459-combo1r`, `EXP2460-prio`, `EXP2467-fgab`, `EXP2469-cpc1`, `EXP2468-park` `.../cs-*/` or `prio-*/` | the same per-run receipts (33 runs) |
| `EXP2468-park/evidence/EXP2468/umd-session.log` (58 MB) | the ICD's receipts every 120 presents for 6 CS runs in one boot, per hl pid: `measure-wgl-kmtpresent` (frame interval, present time), `-dxgi` (blit fence wait), `-kmt` (D3DKMT calls and microseconds by group), `-threadtime` (game-thread and process CPU), `-vblank`, `-pace`, `-draws`; plus every `measure-umd-submit` line with QPC |
| `EXP2468-park/evidence/EXP2468/prio-*/{prio.txt,m1n1-cppc.txt}` | placement, dram_fast, P state per arm |
| `EXP2366-dp1/evidence/EXP2366/gpuperf-cs-{r2,r3,warm}.txt`, `gpuperf-f0a.txt`; `EXP2396-u1obs/evidence/EXP2396/gpuperf-cs-r2.txt` | Wom1GpuPerf state residency during CS (and GravityMark for contrast) |
| `EXP2396-u1obs/evidence/EXP2396/kmd-receipts-cs-{r2,win}-mid.txt`; `EXP2366-dp1/.../kmd-receipts-ring-cs-r2-{pre,post}.txt` | Wom1JobTiming971Hot ring (last 64 jobs) taken during and after CS, decoded with `tools/agx_gpu_frame_breakdown.py` structures |
| `drivers/apple-agx/windows/icd/agx_wgl_icd.cpp` (wgl_dxgi_present, receipts), `agx_wgl_framebuffer.c` (pacing) | present path and receipt meaning |
| `investigation/GPU_CURRENT_STATE.md` 2026-11-14T22:24Z .. 2026-11-15T12:12Z, 2026-11-12 FS-1b/HOLD entries; git `701ca9e8b` (EXP2723), `877968e8e` | placement story, direct scan-out, DRAM verdict |
| `investigation/EXPERIMENTS.md` EXP1207, EXP1208, EXP1209, EXP1219 | gl_vsync 1 in config.cfg, ICD sampling profile, swap pacing |
| `.local/scratchpad-tools-backup/bench/{agxbench_play.cfg,cs-bench.ps1}` | harness: `fps_max 999`, `-full -w 2560 -h 1600`, no `gl_vsync` override |

Scratch decoders (not in the repo): `/private/tmp/claude-502/-Volumes-pwdev-public-windows--claude-worktrees-gpu-perf-parity-aaa98a/1195473d-ec0c-4270-94bb-41e492deea07/scratchpad/cs60/{cpu.py,wgl.py,resid.py,seq.py,ring.py,ring2.py}`.

## 2. Measured frame decomposition

### 2.1 CPU per frame from `cs-bench-mem.csv` (hl CPU seconds, all threads, slope from t >= 10 s)

| Placement | Runs | fps | hl CPU / wall | CPU per frame | frame |
|---|---|---|---|---|---|
| E cluster (default; P parked) | 27 warm runs, EXP2366..EXP2731 | 50.2-52.8 | 0.71-0.79 | 13.5-15.3 ms | 18.96-19.6 ms |
| P cluster: pinned 0xF0 (EXP2459 pin1/2, EXP2469 pin1/2) or CPMINCORES1=100 (EXP2468 pk1/2) | 6 | 55.98-56.76 | 0.355-0.414 | 6.3-7.3 ms | 17.62-17.86 ms |

The process is single-thread bound in the sense that it has one working thread. The ICD receipt shows process
CPU almost equal to game-thread CPU (13.63 vs 13.46 ms per frame, ctl1). That thread is not saturated on E
(~76 % busy) and is about 40 % busy on P. Working set is 182-192 MB in every run, and hl page faults are ~0 in
steady state, so paging is not a factor.

### 2.2 ICD receipts, same boot, EXP2468 (per frame, mean of the 31 steady 120-frame windows)

| Quantity (receipt) | E: ctl1 / ctl2 / rs1 | P: pk1 / pk2 |
|---|---|---|
| timedemo | 51.72 / 51.74 / 51.89 fps (19.31 ms) | 56.71 / 56.76 fps (17.63 ms) |
| steady interval (`kmtpresent`[1]) | 17.84 / 17.74 / 17.77 ms | 16.73 / 16.73 ms |
| game-thread CPU (`threadtime`[0]) | 13.46 / 13.41 / 13.15 ms | 6.59 / 6.41 ms |
| D3DKMT CPU waits (`kmt` group 2) | 6.24 waits, 1.66 / 1.59 / 1.57 ms | 6.25 waits, 1.80 / 1.22 ms |
| present's blit fence wait (`dxgi`[2]) | 2.20 / 2.14 / 2.09 ms | 2.13 / 1.51 ms |
| vblank waits (`vblank`[2]/120) | 0.67 / 1.06 / 1.10 ms (33-51 of 120 swaps wait) | 2.9 / 7.7 ms (pk2: 119 of 120 swaps wait) |
| escapes (`kmt` group 7) | 12.7 calls, 0.59 / 0.60 / 0.56 ms | 12.7 calls, 0.39 / 0.35 ms |
| submits / batches / draws | 3.18 / 3.18 / 333 | 3.18 / 3.18 / 337 |
| present call total (`kmtpresent`[0]) | 5.06 / 4.84 / 4.65 ms | 8.17 / 3.42 ms (11-12 ms in windows with 0 vblank waits) |

E steady frame 17.78 ms = 13.35 game-thread CPU + 1.61 GPU waits + 0.94 vblank waits + ~1.9 not attributed.
The unattributed part is present blocking inside DXGI/flip, plus scheduling on the E cluster. Escape time is
already counted in the CPU time.

P steady frame = 16.73 ms in every window = the 60 Hz refresh. In pk1 windows 1-10 the ICD waits 6.1-8.7 ms per
frame for vblank. In windows 12-26 it waits 0 ms and calls every swap "late", but the interval stays at 16.66 ms
and the present call takes 10-12 ms. Once the ICD's own wait is gone, the 2-buffer flip-discard chain blocks in
Present until a buffer flips at vblank (this is a HYPOTHESIS about where that block sits, but the cap itself is
MEASURED). Uncapped P work per frame ≈ 16.67 - 7.5 = ~9.2 ms (DERIVED from windows 1-10).

### 2.3 The start-up residual inside the timed demo

DERIVED with `resid.py`. Timedemo seconds minus the sum of the 31 steady windows (3720 frames) leaves 51 demo
frames carrying:

| Run | residual | excess over steady, per demo frame |
|---|---|---|
| ctl1 / ctl2 / rs1 (E) | 6.54 / 6.90 / 6.57 s | 1.49 / 1.59 / 1.50 ms |
| pk1 / pk2 (P) | 4.25 / 4.19 s | 0.90 / 0.88 ms |
| cs0 (first run of the boot, E) | 9.65 s | 2.89 ms |

Timeline of pk1 from the `measure-umd-submit` QPCs. The first submit is at 403.1 s. From 403.5 to 407.3 s there
are 1200-1240 submits/s, but only ~6 presents in that span. From 407.5 s it settles at a steady 240 submits/s
(4 per frame at 60 fps). The last submit is at 473.1 s. Of the ~3937 presents, ~160 run at 60 Hz after the demo
ends (hl stays alive; the EXP2366 post-CS ring shows hl at a clean 16.7 ms cadence). Only ~3.6 s of non-16.7 ms
time can reconcile 3771 frames = 66.5 s, and the loading-rate phase supplies it. So the timer covers that phase.

The ICD's first 120-present window contains that phase. On P: 4514 submits, 14,746 CPU waits totalling
2.09 s, 2667 allocations, 18,055 escapes (0.55 s), 56.7k draws. On E: the same counts, 2.03 s of waits, 0.77 s
of escapes. In steady state the same window has ~400 submits, ~800 waits and ~0-35 allocations. The waits take
the same time on E and P, so they are GPU/KMD round trips. The rest scales with core speed (CPU work).

### 2.4 GPU

- Wom1GpuPerf: during CS the GPU is in state 1 (396 MHz) for 100.0 % of the sampled time. EXP2366 r2 76.8 s, r3
  77.0 s, warm 121.1 s; EXP2396 r2 79.8 s. GravityMark in the same boot: 96.9 % at state 6 (1278 MHz). MEASURED
  on the Nov 12-13 packages only. EXP2459's CS gpuperf blobs are empty (0 bytes), so this is not re-measured on
  the accepted package.
- Mid-CS job ring, EXP2396 r2 (full screen, E, 50.2 fps). One hl frame = 4 jobs, submitted over 4.1-9.6 ms,
  with 4.3-5.5 ms of GPU occupancy at 396 MHz (1.2-1.4 ms per job; DWM's small jobs take 0.3-0.6 ms, which is
  roughly the per-job floor). Over the 150.7 ms ring the GPU is busy 27 % of wall time. Frame period is 19.9-24.7
  ms. Between one frame's last completion and the next frame's first submit there are 13.7-15.4 ms, which is CPU
  time. In the windowed run (cs-win) the GPU is 10 % busy at 0.74 ms per job.
- Windowed 1600x1000 instead of 2560x1600: 54.25 fps vs 51.8-52.35 fps in the same boot (EXP2459), i.e. -0.7 to
  -0.9 ms. That part of the frame scales with resolution: the present's two full-screen copies and the fill.

### 2.5 Present path

The present is direct scan-out. Full-screen CS runs as the lone plane (FS-1b, EXP2378), and with a cursor it is
two planes plus a scratch layer (CUR-1, EXP2384). Composition vs direct made no difference to fps (51.9 vs ~52;
"render-bound", GPU_CURRENT_STATE 2026-11-12T21:34Z).

`wgl_dxgi_present` (agx_wgl_icd.cpp:1472) runs per frame:

1. GPU blit of the GL back buffer into a shared D3D11 texture.
2. `flush` and then `fence_finish(~0)`: a synchronous CPU wait for the whole frame's GPU work.
3. D3D11 `CopyResource` into the swap-chain back buffer.
4. `Present(0,0)` on a 2-buffer FLIP_DISCARD chain.

So each frame copies the full screen twice on the GPU and serialises CPU and GPU once.

## 3. Ranked limits

The share column is relative to the 19.0-19.3 ms average frame of the accepted package on the E cluster, unless
it says otherwise.

| # | Limit | Evidence (file, numbers) | Share of the ~19.0 ms frame it can explain | Lever | Expected gain (arithmetic) | Cost | What would falsify it |
|---|---|---|---|---|---|---|---|
| 1 | **Core parking keeps hl on the E cluster** (2.0 GHz Icestorm; P parked, ~664 MHz, dram_fast 0) | EXP2468 ctl 51.72/51.74 vs CPMINCORES1=100 56.71/56.76; EXP2459/2469 pinned 0xF0 56.2/56.0; game-thread CPU 13.4 -> 6.5 ms (x0.49); GPU_CURRENT_STATE 2026-11-15T12:12Z | Explains 6.9 ms of steady CPU time, but on P only 1.71 ms is realised because the 60 Hz cap takes over (row 2) | Ship P-core availability for a single busy thread: power provisioning (documented OEM route) or the owner-approved PARK-1 setting | MEASURED: 19.34 -> 17.63 ms = -1.71 ms (+9.6 %). Applied to 52.5: 19.05 x 17.63/19.34 = 17.37 ms -> 57.6 fps; in practice it saturates at ~56.7 (row 2) | Platform deliverable, idle-power validation; owner approval (granted for PARK-1, 2026-11-18) | Already confirmed in three boots. Open: how much of the +9.6 % is dram_fast (row 8) |
| 2 | **60 Hz cap: `gl_vsync 1` + ICD vblank pacing + 2-buffer flip at vblank** | EXPERIMENTS.md EXP1207 (config.cfg gl_vsync "1"), EXP1219 (G3 pacing); EXP2468 pk1/pk2 steady 16.73 ms in 31/31 windows, waits up to 7.5 ms/frame; windows with 0 ICD waits still 16.66 ms with 11 ms present calls; E: 0.67-1.10 ms/frame of vblank waits | On P the whole residual gap to 60 is the cap plus start-up. On E 0.7-1.1 ms (3.5-5.7 %) | Change what is measured: add `gl_vsync 0` to `agxbench_play.cfg` (the cfg already says "uncapped": `fps_max 999`). Then make the full-screen present non-blocking (3 buffers with latest-wins, or immediate/tearing flips) | E: at least -0.7..-1.1 ms MEASURED waits -> ~54.5 fps. P: steady 16.73 -> ~9.2 ms DERIVED; timedemo 3771 x 9.2 ms + 4.2 s = 38.9 s -> ~97 fps | cfg line: free, but resets the perf baseline (owner decision). Non-blocking present: KMD/ICD work (flip queue) | A P-placed run with gl_vsync 0 that still shows 16.67 ms intervals means the flip path caps on its own (then the present change is needed). An E run with gl_vsync 0 and an unchanged interval would refute the E share |
| 3 | **Start-up first-use phase inside the timed demo** | §2.3: residual 6.5-6.9 s (E) / 4.2 s (P) for 51 frames; window 0 has 4513 submits, 2667 allocations, 14.7k waits = 2.1 s, 18k escapes = 0.55-0.77 s; steady windows have ~0 allocations | 1.49-1.59 ms per average frame on E (7.8-8.3 %); 0.88-0.90 ms on P | Make first use cheap: batch the uploads and allocations of the first frames, no submit + CPU wait per new resource, fewer escapes per submit (HYPOTHESIS: this is ICD materialisation, not game loading) | If the phase dropped to ~0.9 s: E 72.9 -> 67.3 s -> 56.0 fps (-1.48 ms). P 66.5 -> 63.1 s -> 59.76 fps (-0.89 ms, then the cap) | ICD/UMD work, medium | Two timedemo passes in one hl process: if the second pass starts just as slowly, it is game loading, not our first-use cost. Or: the window-0 waits turn out to come from the pre-demo map load (they then do not count) |
| 4 | **Present path: synchronous fence wait plus two full-screen GPU copies per frame** | agx_wgl_icd.cpp:1472-1510; `dxgi` blit-wait 2.09-2.20 ms (E), 1.5-2.1 (P); `kmt` CPU waits 1.6 ms/frame; ring: 4 jobs/frame, last completion -> next frame's first submit 13.7-15.4 ms; windowed -0.7..-0.9 ms | 1.6-2.2 ms (8-11 %) on E; hidden by the cap on P | GPU-side ordering between the GL context and the D3D11 device (shared fence / keyed mutex) instead of `fence_finish`; or render straight into the swap-chain buffer (removes both copies) | HYPOTHESIS: -1.5..-2.0 ms steady on E (the GPU is 27 % busy, so the work can overlap). 17.8 -> ~16.0 ms steady, then capped at 16.67 | ICD present redesign, medium-high | A diagnostic build that skips the wait (accepting a wrong frame) does not move the E interval. Or a mid-CS ring shows the wait is dominated by the KMD round trip rather than GPU work (then the lever is the round trip) |
| 5 | **GPU at its lowest p-state (396 MHz) throughout CS** | EXP2366/EXP2396 gpuperf: state 1 = 100.0 %; GM 96.9 % at 1278 MHz; jobs 1.2-1.4 ms each | Shortens rows 3-4: the GPU-execution part of 1.6-2.2 ms/frame and of the 2.1 s start-up waits | PT1 switch `Wom1PerfTgtUtilization` (exists, 50..85, never run with CS), or a p-state floor while a full-screen 3D app presents | HYPOTHESIS: -0.5..-1.3 ms/frame on E (if 2/3 of the waited time is clock-bound: 1.6-2.0 x 0.68 at 3.2x clock); start-up waits only partly (small jobs are latency-bound) | Switch exists; power cost while gaming | A PT1=50 run where the GPU still sits in state 1, or the dxgi/kmt waits do not shrink |
| 6 | **Escapes on the game thread** | `kmt` group 7: 12.7 escapes/frame = 0.56-0.60 ms (E), 0.35-0.39 (P); 18k at start-up = 0.55-0.82 s | 0.6 ms (3 %), inside the CPU time | Remove per-submit escapes (4 per submit) or fold them into the submit's private data | HYPOTHESIS: -0.4..-0.6 ms E steady, -0.15 ms/frame start-up | ICD/KMD, low-medium | Code reading shows the escapes are required per submit by the KMD contract (then they move into the KMD) |
| 7 | **Game + ICD + D3D11 UMD CPU under x86 emulation** | game thread 13.4 ms (E) / 6.5 ms (P) per frame; EXP1208 sampling (Oct, with Steam overlay): ICD 41 % of samples, of which GL 1.1 immediate-mode entry through the CHPE opengl32 ~16 %; EXP1206 34-77 ns per transition | Up to 13.4 ms; the ICD's current share is not measured (INFERENCE: ~40-55 %) | Fewer emulated GL entry transitions (wider immediate-mode merge, more work in the native gate) | Unknown. Matters only once rows 2-4 are removed (E) or for uncapped P | High | A sampled run (APPLE_AGX_ICD_SAMPLE=1) showing hw.dll/game code dominates rather than the ICD |
| 8 | **DRAM fast-mode confounder** inside row 1 | m1n1 enables dram_fast only with the P cluster >= 2184 MHz (pk arms dram_fast 1, ctl 0); EXP2723: P4 spinner with DRAM fast = no GravityMark change, the P7 slowdown is processor-specific | Unknown, ≤ 1.71 ms (part of row 1) | Comes with row 1; separately only through an m1n1 policy | Not separable from the current evidence | - | Arm "P unparked + hl pinned to E (0x0F)": if fps matches control, DRAM contributes ~0 |
| 9 | **UMD diagnostic trace during benchmark runs** | umd-session.log carries a `measure-umd-submit` + `measure-native-ready-cache` line per submit (~9 lines/frame) for every CS run | HYPOTHESIS ≤ 0.3 ms | Bench without the trace (production has none) | ≤ +1 fps | Free | A trace-off run within the ±0.5 % band |

Not limits (measured): harness priority, foreground state and the _CPC scale (EXP2460/2467/2469 rejected);
page faults and memory (hl page faults ~0, working set flat); GPU throughput (27 % busy, lowest p-state);
composition vs direct scan-out (EXP2378: no difference); Wi-Fi/radio load (EXP2724).

## 4. Plan to 60

Arithmetic base: 52.5 fps = 19.05 ms, 60 fps = 16.67 ms, need -2.38 ms. In P-cluster terms: the timedemo is
3720 x 16.73 ms + start-up, with no further gain possible below the 16.67 ms floor while vsync is on.

**Decision first (owner).** With `gl_vsync 1` the timedemo average is mathematically below 60.00. Every frame
takes at least one refresh and the start-up phase adds time. The best reachable value is 59.7-59.9 fps (DERIVED
below). "At least 60" therefore means one of two things:
(a) accept the refresh-locked result: steady windows at 16.67 ms plus a near-zero start-up gives ≥ 59.7, reported
as "at refresh"; or
(b) measure uncapped: `gl_vsync 0` in the bench cfg plus a present path that does not block on the flip queue.
Option (b) re-bases the perf baseline.

Order of levers (each step: measured / hypothesis, then cumulative estimate):

1. **P-cluster placement (MEASURED, row 1).** 52.5 -> 56.7-57.6 fps. The DERIVED upper value is 17.37 ms =
   57.6 fps. The measured P runs give 17.63 ms = 56.7 fps, because the steady frames already sit at the cap.
   Remaining gap: 17.63 - 16.67 = 0.96 ms, and that is all start-up.
2. **Start-up first-use cost (size MEASURED, attribution HYPOTHESIS, row 3).** On P, the residual 4.22 s for 51
   frames would drop to 51 x 16.67 ms = 0.85 s: 66.47 - 3.37 = 63.10 s -> **59.76 fps**. This is the ceiling under
   (a). Under (a) the steps sum to -1.71 - 0.89 = -2.60 ms, nominally more than -2.38 ms, but the 16.73 ms
   steady floor cuts the result to 59.8.
3. **Only route over 60: lift the cap (row 2, MEASURED that it binds; present-path part HYPOTHESIS).** With
   `gl_vsync 0` and a non-blocking full-screen present, P steady ≈ 9.2 ms. Timedemo 3720 x 9.2 + 51 x 9.2 = 34.7 s,
   plus 4.2 s of start-up = 38.9 s -> ~97 fps, or ~106 fps if step 2 is also done. Even without P placement
   (E only, steady ~16.9 ms after the vblank waits are removed): 3720 x 16.9 + 6.5 s = 69.4 s -> 54.3 fps. So on
   E the cap is not the main limit.
4. **If P placement cannot ship (E only, vsync on).** Start-up (-1.5 ms average), present synchronisation
   (-1.5..-2.0 ms steady, HYPOTHESIS) and escapes (-0.4..-0.6 ms, HYPOTHESIS) bring the steady 17.8 ms down to
   ~15.2-15.9 ms, below the 16.67 floor. The demo then becomes refresh-locked as in step 2: ~59.x fps (expected
   59.0-59.7 because E-frame variance makes some frames miss a vblank). PT1 (row 5) is the cheap amplifier of
   the present-sync lever.

**Combined expected value.** Under (a), P placement plus the start-up fix gives 59.7-59.8 fps; the ceiling is
60.0. Under (b), the same two plus uncapping give ~97-106 fps (HYPOTHESIS: needs the present path not to block),
and E-only would need rows 3, 4 and 6 to pass 60 uncapped: 3771 x (17.8 - 1.8 - 0.5 - 0.9) ms + 0.9 s = 55.9 s ->
67 fps (HYPOTHESIS).

## 5. Cheapest measurement for each hypothesis

| Hypothesis | Single cheapest measurement | Expected if true |
|---|---|---|
| Start-up phase is our first-use cost, not game loading (row 3) | One hl process that plays `timedemo agxbench` twice (cfg only, no package change), ICD receipts on | Second pass ≥ 3 s shorter on E (≥ 2.5 s on P); its window 0 without ~2.7k allocations / 14.7k waits |
| The flip path caps at 60 even without ICD pacing (row 2) | Add `gl_vsync 0` to the bench cfg in a run with hl pinned 0xF0 (P, no power-setting change) | If capped: intervals stay 16.67 ms with `vblank` waits 0. If not: interval ~9 ms and timedemo > 60 |
| E share of the cap (row 2) | Same cfg line, default (E) placement | Interval 17.8 -> ≤ 17.1 ms (-0.7..-1.1 ms) |
| Present wait is mostly GPU execution at 396 MHz (rows 4-5) | One CS run with `Wom1PerfTgtUtilization=50` (PT1, existing switch) and gpuperf + ICD receipts | GPU leaves state 1; `dxgi` wait 2.1 -> ≤ 1.2 ms; E interval -0.5..-1.0 ms |
| Present wait can overlap with the next frame (row 4) | Mid-CS Wom1JobTiming971Hot snapshot on the accepted package together with the `dxgi` receipt (read-only, existing tooling) | The GL frame's last job plus the blit covers ≥ 70 % of the 2.1 ms wait, and the GPU is idle for the rest of the frame |
| Escapes are removable (row 6) | Offline: name the escape issued 4x per submit (bridge `escape()` callers in the Mesa winsys) | A per-submit query/notify that the submit's private data could carry |
| ICD share of game-thread CPU (row 7) | One sampled run (`-Sample`, APPLE_AGX_ICD_SAMPLE=1; costs ~20 % fps, use the shares only) | ICD ≥ 40 % of samples: worth a CPU line; otherwise game code dominates and only placement helps |
| DRAM fast contributes to the P gain (row 8) | P unparked (PARK-1 setting) with hl pinned to E (0x0F) | fps equal to control -> DRAM ~0 for CS (consistent with EXP2723 for GravityMark) |
| Trace overhead (row 9) | One CS run with the UMD trace disabled | Within ±0.5 % -> drop the row |

## 6. Caveats

- The ICD receipt numbers come from one boot (EXP2468, package 536f2357, Nov 15). The accepted package now gives
  52.5 (vs 51.7 there), with the same CPU pattern (hl CPU/wall 0.72-0.77 in the EXP2719/2731 gates).
- The GPU p-state residency and the job ring come from Nov 12-13 packages. They have not been re-measured on the
  accepted package (the EXP2459 gpuperf blobs are empty).
- Process CPU times from `GetProcessTimes` are clock-tick sampled. Over 70 s the error is small, and the 0.49 E/P
  ratio is consistent across 6 P runs and 27 E runs.
- The start-up attribution depends on where the GoldSrc timedemo timer starts. The reconciliation in §2.3
  (3771 frames, 16.67 ms steady, 66.5 s total) leaves only the loading-rate phase to account for the ~3.6 s of
  non-steady time on P. Run the two-pass measurement before acting on it.
- x86 emulation facts (CHPE opengl32 transitions, an x86 process needing an x86 ICD and x86 D3D11 UMD, all
  emulated by xtajit) are INFERENCE apart from the EXP1206/EXP1208 numbers quoted.
