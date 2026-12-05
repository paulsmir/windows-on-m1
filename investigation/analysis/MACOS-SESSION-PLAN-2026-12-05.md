# macOS session plan: place the GravityMark gap on a pass and on a stage (2026-12-05)

Author: gpu-gap-review. Status: tools written and host-tested; the session itself has not been run. Labels: M measured, R from the record, I inference.

## 1. What is already known, and what the session must add

A per-encoder macOS capture exists (2026-11-05, macOS 15.7.8 on the bench J313, GravityMark HD). Against today's
build it gives a steady gap of +1.28 ms per frame (review note section 72): compute +0.62 (C0 +0.18, C2 +0.13,
C4 +0.25, C6 +0.06), render +0.58 (R5 +0.33, R7 +0.14, R3 +0.10, R1 +0.01), outside the jobs +0.08.

So "compute or render" is answered: about half each. The session is worth an owner's hour only for what the old
capture cannot give:

| # | Question | Why it decides something |
|---|---|---|
| Q1 | Is the per-encoder reference still right (one capture, one day, 0.1 ms accuracy)? | every row of the ledger hangs on it |
| Q2 | Per render pass on macOS: how long is the geometry stage, how long the pixel stage, and do they overlap the neighbouring compute? | R5 and R7 are 0.47 ms; on our side R7's whole excess is before its pixel stage |
| Q3 | GPU performance-state residency during the same window | closes "clock" for the day of the capture (R: 97 % top state on ours) |
| Q4 | Dispatch type of each compute encoder (serial or concurrent) | open list item; one column |
| Q5 | Call list of one frame per encoder (draws, dispatches, blit copies, indirect buffers) | open list item; needed before any pass-level comparison of R5 / R7 |

Not in scope: Apple's GPU counters by Instruments (prepared separately in `.local/experiments/MACOS-next`, needs
Xcode on the J313), the shared-cache copy (a file copy, can ride along, section 6).

## 2. Tools: written and host-tested (2026-12-05 10:25Z)

Everything runs as the logged-in user, no sudo, no installs, started with `open rstage.command` from Finder or
SSH (R: GUI apps started from a plain SSH shell die). The session folder is `.local/experiments/MACOS-next-pass`
(untracked; its SHA256SUMS lists every file). It is copied to the user's `gmdiag` directory on the J313; output
goes to a dated folder beside the script and is copied back to `.local/experiments/` afterwards.

| Tool | What it records (behaviour) | State |
|---|---|---|
| `mtlsplit` | every encoder in its own command buffer; start and end of GPU execution per encoder | as used on 2026-11-05, rebuilt |
| `mtlstage` (new) | the app's own command buffers untouched; per render encoder four GPU timestamps (geometry start, geometry end, pixel start, pixel end), per compute encoder two (start, end) and its dispatch type; per command buffer start and end | host test PASS |
| `mtllog` (new) | per encoder: kind, dispatch type, number of calls; for a chosen window of command buffers also the pass description (each attachment's size, format, sample count, load and store action, resolve target present or not, tile size) and one line per draw, dispatch and copy call with its counts | host test PASS |
| `gpu_pstates`, `hid_temps` | performance-state residency and temperatures | as used in EXP2831 |
| `probe` | counter sets and supported sampling points of the device | host test PASS |
| `rstage.command` | the whole session, ends by itself | syntax checked; not run end to end (needs GravityMark) |

Host tests (M, host Mac with an M4-class GPU, macOS 27; test program `mtltest`: 300 frames of compute, two render
passes, a copy, compute):
- `mtlstage`: 1200 encoder rows for 300 command buffers, no unresolved sample, no sample out of order; the
  encoders' span is 0.97 of the command buffer's own span; a render encoder reads geometry 14 us, gap 0.1 us,
  pixel 803 us; overlap is visible (the second pass's geometry stage runs before the first pass's pixel stage).
- `mtllog`: the test frame reads back exactly as written (clear / store, then load / store and load / discard;
  an instanced draw, an indirect draw, a whole-texture copy, a grouped and a per-thread dispatch; dispatch types
  concurrent and serial).
- `mtlsplit`: rows as in the 2026-11-05 capture.

Found while testing (M): a device hands out at most 32 timestamp sample buffers; the 33rd request fails. The
timing tool of 2026-11-05 asked for 64, failed, and silently fell back to command-buffer times only: its file's
first line says stage sampling off and it holds no encoder rows. So no stage-level number from macOS has ever
existed. `mtlstage` uses 16 buffers.

Not hooked by `mtllog` (their encoders are still counted): buffer-to-texture and texture-to-buffer copies, fills,
synchronise calls, state-setting calls other than the pipeline. Pipelines are named only if the app labels them.

Still to verify on the J313 itself, by the script's first lines: that stage-boundary sampling is offered by the
M1 on its OS build (`probe`; the host says yes for its own GPU), that library insertion still works for
GravityMark, and whether a compiler is present (the script builds there if so, else uses the shipped arm64
libraries built on the host for macOS 11 or later).

## 3. Runs (one boot, about 45 minutes)

GravityMark arguments in every run, identical to the Windows arms and to EXP2831:
`-temporal 0 -fps 1 -info 1 -benchmark 1 -close 1 -count 1 -metal -asteroids 100000 -width 1280 -height 720`,
plus `-times <file>` (per-frame times) and `-image <file>`.

| Step | What | Time | Output |
|---|---|---|---|
| 0 | preflight: OS version, model, power source, `pmset -g therm`, `xcrun --find xctrace`, counter sets, build the dylibs, hashes of every file | 2 min | env, build log |
| 1 | idle 300 s, temperatures and performance states logging from here to the end | 5 min | temps, states |
| 2 | F1: plain run (control score, frame times) | 3.5 min | score, times |
| 3 | S1: run under `mtlsplit` | 3.5 min | per-encoder CSV, score |
| 4 | T1: run under `mtlstage` | 3.5 min | per-frame and per-stage CSV, score |
| 5 | L1: run under `mtllog`: pass descriptions and call list for 3 command buffers, dispatch type and call count of every encoder for the whole run | 3.5 min | call list, score |
| 6 | F2: plain run (drift check against F1) | 3.5 min | score, times |
| 7 | optional, only if `xctrace` exists: 90 s Metal System Trace of one run, exported tables | 6 min | trace, XML tables |
| 8 | idle 60 s between runs throughout; done marker | | |

Each run under a tool is preceded by nothing but the 60 s idle; the order F1 S1 T1 L1 F2 puts the two plain
runs around the instrumented ones.

## 4. What each output looks like and how it maps to our jobs

- Plain run: `Score: N` and one line per frame with its time. Used for the scene alignment and as the control.
- `mtlsplit` CSV: one row per encoder, `kind, command buffer number, encoder index, start s, end s`. A frame is
  21 encoders with the kind pattern `ccbcbcbcbcrcbcrcrrccr` (c compute, b blit, r render). Mapping (R, section
  3.2 of the review note): encoders 0-9 = our job C0, 10 = R1, 11-13 = C2, 14 = R3, 15 = C4, 16-17 = R5,
  18-19 = C6, 20 = R7. Our unsplit frame is exactly these eight jobs in this order, so the table of section 72
  is rebuilt by `gap_groups.py` without change.
- `mtlstage` CSV: per frame one `cb` row (the app's own single command buffer: start, end)
  and per render encoder four times. From them: geometry-stage length, pixel-stage length, the gap between
  them, and whether a render encoder's geometry stage starts before the previous compute encoder ends (overlap,
  seen only here because `mtlsplit` serialises submission). Our side has per render job: span, pixel-stage
  time, detect delay, parameter-buffer pages (section 5). The comparison is pass by pass: ours (span - pixel
  stage) against Apple's geometry stage, ours pixel stage against Apple's pixel stage.
- Performance states: residency per state per second; compare the share at the top state in benchmark seconds
  14-84 with ours.
- Call list: per encoder, the sequence of call kinds with counts (draw, indexed draw, indirect draw with its
  count, dispatch with its grid, copy kinds). Behaviour only; no Apple code. It is compared with our command
  stream of one frame (R: R5 = four indirect draws, R7 = six direct draws).

## 5. What can make the numbers incomparable

| Risk | Guard |
|---|---|
| Resolution or window mode | fixed arguments above; record the drawable size the app reports in its output; windowed on both systems |
| Presentation pacing | GravityMark runs unsynchronised (about 64 frames per second on a 60 Hz panel, R); confirm from the frame-time file that no frame sits at 16.67 ms multiples |
| Scene alignment | benchmark start = the frame after the last gap of 1 s or more in the first 60 s; compare only benchmark seconds 14-84; never compare runs by wall time |
| Thermal state (fanless machine) | 300 s idle first; temperatures logged; `pmset -g therm` before each run; F1 against F2 must agree within 0.5 % or the session is read as drifting |
| Power | on the charger, Low Power Mode off, recorded in preflight |
| The tool changes the run | `mtlsplit` cost 0.4 % of score in 2026-11-05, the old timing tool 1.7 % (without stage samples; `mtlstage` with them is not measured); each instrumented score is compared with F1; `mtlsplit` serialises encoders, so it hides overlap - overlap is read only from T1 |
| Apple's per-encoder time includes waiting | in S1 an encoder's own time is "end - max(start, latest earlier end)"; T1's stage samples say whether a pass waits or works |
| Different OS build from the reference | 15.7.8 expected; recorded; a different build makes Q1 a new reference, not a refresh |
| Different day from our arms | our side is re-read from a standing-package PERF run of the same week; frame time in window 14-84 s on both |

## 6. Items that ride along if cheap

- Copy of the user-space GPU driver's shared cache for this OS build: a file copy by the operator, about 2 GB,
  only if disk allows; stays under `.local`.
- Trip counts and residency under GravityMark: covered by step 1's loggers.

## 7. Cross-check without macOS: our render side

What our receipts already give per render job (M, EXP3104 p1, window 14-84 s, ms per frame):

| job | span | pixel stage | span - pixel stage | detect | macOS whole encoder |
|---|---|---|---|---|---|
| R1 | 2.10 | 0.74 | 1.36 | 0.04 | 2.09 |
| R3 | 2.03 | 0.96 | 1.07 | 0.05 | 1.93 |
| R5 | 1.80 | 1.61 | 0.19 | 0.06 | 1.46 |
| R7 | 0.47 | 0.29 | 0.18 | 0.06 | 0.33 |

- The span is bounded by the kernel driver (previous completion to this job's mapped end) and so contains the
  kick. "Span - pixel stage" lumps kick, any preparatory compute step of the pass and the geometry stage.
- The geometry-stage start stamp exists in the kernel driver behind a device value (`Wom1TaStartTimestamps`, read
  in source; recorded as validated in EXP2126). It is off in the standing profile, so the stage receipt's start
  words for render jobs are stale. With it on, each render job gives wait (geometry start minus the previous
  compute's end), geometry stage and pixel stage on the firmware timebase.
- A separate receipt for a render job's own preparatory compute step exists but has zero rows by design: the
  expansion kernels now run at the tail of the preceding compute job and are inside its time.
- Parameter-buffer pages are reported (813 in every job of the window): no overflow, no partial renders (0).
- Not given by any receipt: time per draw or per pipeline inside a pass; whether the geometry stage of a pass
  ran while the previous compute job was still running.

What one diagnostic arm adds (ordered by the architect as KIT-RSTAGE; the receipt and reader specification went
to the GPU line on 2026-12-05): one PERF arm with that device value on and one off arm in the same boot, so that
each render job reports wait, geometry stage and pixel stage separately. With that, R7's 0.18 and R5's 0.19 before the pixel stage are split into "waiting to start" and
"geometry work", which is exactly the quantity Q2 measures on macOS. Without it the macOS numbers for Q2 have
nothing on our side to be compared with.

## 8. Not verified

- Stage-boundary sampling on the M1 under its OS build (first lines of the session output decide).
- Library insertion for GravityMark on the current OS build (it worked on 2026-11-05).
- The command-buffer number that corresponds to benchmark second 40 for the call list (the script logs three
  command buffers from number 3000; the dispatch type and call count of every encoder are logged for the whole run).
- `rstage.command` end to end: only its syntax was checked on the host.
- The reader (`investigation/analysis/patches/rstage_read.py`) was written during a bench stop and has not been
  run yet, not even on the host test files. Its first run is on the host files at the next gap.

## 9. Reading the session, and when it is INVALID

One command reads the whole output folder: `python3 rstage_read.py <out folder>`. It prints, in this order:

| lines | content |
|---|---|
| SCORES | the five scores F1, S1, T1, L1, F2 |
| STAGE_HEADER, STAGE_TICKS | whether stage sampling was on; the fitted tick length (no unit is assumed) and the fit residual |
| STAGE_SIGNATURES, STAGE_WINDOW | the encoder patterns found; frames and period in benchmark seconds 14-84 |
| RENDER, one per render encoder (R1, R3, R5a, R5b, R7) | wait (geometry start minus the end of the encoder before it; negative = started while that one ran), geometry, gap, pixel, whole; share of frames that started early; mean overlap; pixel start minus the previous encoder's end. Means in ms per frame |
| GROUP, one per C0 .. R7 | own time by the split capture's rule and the group's span; then their sum against the period |
| DISPATCH_TYPE | per compute encoder, serial or concurrent |
| CALLS_ENCODERS | per encoder index: kind, dispatch type, calls per frame over the whole run |
| CALLS_FRAME | for one command buffer logged in full: per render encoder every attachment with size, format, sample count, load and store action, resolve target; per encoder the call kinds with counts and its first and last call |
| CALLS_STABLE | whether the command buffers logged in full agree |
| SESSION | VALID, or INVALID with every reason |

What each open question reads from: R5's two application encoders are rows R5a and R5b plus their two pass
descriptions; "what attachment slot 1 is" is the second colour attachment in R5a's or R5b's pass description
(format, load and store action); the load / store question of section 7 of the review's render notes is the
pass descriptions of R5 and R7; overlap with the preceding compute is the wait and early columns.

The session is INVALID, for the stage table or as a whole, if any of these holds (the bench can judge from the
session's own log and the SESSION line without the author):
- the first line of `T1-stage.csv` says stage sampling off, or the file has no encoder rows: no stage numbers
  exist; S1 and L1 can still be used if their own checks pass;
- a run under a tool has no score or exits at once: library insertion was refused;
- F1 and F2 differ by more than 0.5 %: the machine drifted during the session (thermal or background work);
- S1 is more than 2 % below F1, or T1 or L1 more than 3 % below F1: the tool changed the run too much to read
  absolute times (the split tool cost 0.4 % on 2026-11-05);
- `pmset -g therm` before any run shows a CPU speed limit below 100, or the session log shows a thermal warning;
- the machine was on battery or in Low Power Mode (first lines of the session's environment file);
- fewer than 100 frames with the expected encoder pattern fall in benchmark seconds 14-84 (the pattern changed:
  a different GravityMark build or arguments);
- the fitted tick residual is above 50 microseconds at the median (the stage samples do not sit on the command
  buffer's own start and end);
- the OS build is not the one of the 2026-11-05 capture: not invalid, but then S1 is a new reference and must
  not be mixed with the old table.
An INVALID stage table does not void the call list, and the other way round; each is judged by its own lines.
