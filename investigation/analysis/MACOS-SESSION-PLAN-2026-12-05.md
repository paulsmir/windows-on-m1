# macOS session plan: place the GravityMark gap on a pass and on a stage (2026-12-05)

Author: gpu-gap-review. Status: plan only. Nothing here was run. Labels: M measured, R from the record, I inference.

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

## 2. Tools: what exists, what must be prepared before the session

Everything runs as the logged-in user, no sudo, no installs, started with `open <file>.command` from Finder or
SSH (R: GUI apps started from a plain SSH shell die). Output goes to a folder under the user's `gmdiag`
directory and is copied to `.local/experiments/` afterwards. The pattern is the one of EXP2831.

| Tool | State | Needs |
|---|---|---|
| GravityMark 1.89 app | on the J313 (R, EXP2831) | run from its own `Contents/MacOS` directory |
| `mtlsplit.m` (every encoder in its own command buffer; start and end of GPU execution per encoder) | exists, used on 2026-11-05 | clang (Command Line Tools) on the J313, or a dylib built on the host |
| `mtltime.m` (one command buffer per frame as the app made it; start and end per command buffer, and per encoder from timestamp samples at stage boundaries) | exists | same |
| `gpu_pstates.m`, `hid_temps.m` (performance-state residency and temperatures, no sudo) | exist, used in EXP2831 | same |
| stage split for render encoders | NOT WRITTEN | `mtltime.m` today records "geometry start .. pixel end" as one interval. Q2 needs four samples per render encoder (geometry start, geometry end, pixel start, pixel end). A small change to the same file. |
| dispatch type and call list | NOT WRITTEN | a logging variant of `mtlsplit.m`: the hook already receives the dispatch type; the call list needs one line per draw / dispatch / copy call for a bounded number of frames |
| `xctrace` (Metal System Trace) | only if Xcode is on the J313: unknown | preflight `xcrun --find xctrace`; never install in the session |

The two NOT WRITTEN items are host work before the session (build with clang on the host for arm64, minimum
macOS 11; test against any Metal program on the host). I have not started them. Without them the session still
answers Q1 and Q3; Q2 falls back to `xctrace` if Xcode is present, else stays open.

Assumption to verify in preflight (I): the Metal timestamp counter set supports stage-boundary sampling on the
M1 (R: on an M4 it is the only set and samples at stage boundaries; the M1 was "expected the same or less").
`mtlcounters` from `MACOS-next` prints it; the run records the answer first.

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
| 4 | T1: run under `mtltime` with the stage split | 3.5 min | per-frame and per-stage CSV, score |
| 5 | L1: run under the logging variant, call list for 3 frames near benchmark second 40, dispatch types for the whole run | 3.5 min | call list, score |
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
- `mtltime` CSV with the stage split: per frame one `cb` row (the app's own single command buffer: start, end)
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
| The tool changes the run | `mtlsplit` cost 0.4 % of score in 2026-11-05, `mtltime` 1.7 %; each instrumented score is compared with F1; `mtlsplit` serialises encoders, so it hides overlap - overlap is read only from T1 |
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
- The receipts that would separate those three (start and end of the preparatory step, end of the geometry
  stage as its own interval) are absent in this build: zero coverage in every render job of p1.
- Parameter-buffer pages are reported (813 in every job of the window): no overflow, no partial renders (0).
- Not given by any receipt: time per draw or per pipeline inside a pass; whether the geometry stage of a pass
  ran while the previous compute job was still running.

What one diagnostic arm would add (proposal, not a request): one PERF arm on a build with the render-stage
receipts enabled, so that each render job reports kick, preparatory step, geometry stage and pixel stage
separately. With that, R7's 0.18 and R5's 0.19 before the pixel stage are split into "waiting to start" and
"geometry work", which is exactly the quantity Q2 measures on macOS. Without it the macOS numbers for Q2 have
nothing on our side to be compared with.

## 8. Not verified

- Whether Xcode or the Command Line Tools are on the J313 today.
- Whether stage-boundary sampling works on the M1 for render encoders.
- Whether library insertion still works for GravityMark on the current OS build (it did on 2026-11-05).
- The two tool changes of section 2 are not written.
