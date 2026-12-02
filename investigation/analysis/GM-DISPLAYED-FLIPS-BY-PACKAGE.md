# Windowed GM: layer-1 flips per package, 2883 -> 3022 (GPU line, 2026-12-02T16:35Z, offline, existing evidence only)

Question (architect): EXP2996 showed about 48 MPO flips/s on layer 1 (ETW), EXP3037 21.2/s (receipt). Is that a drop in GM frames
on screen, and does the standing 3022 show fewer than 2883?

## Instruments (R), checked on one arm that has all three (EXP2996 gm2996dx, package 2883, windowed 1280x720 PERF)
- Receipt: Wom1MpoReceipt AcceptedIds1 (mpo_windows.c:671-677). It counts every PresentId of an accepted Set3 on layer 1,
  which is a flip handed to us. Decoded with tools/agx_mpo_receipt.py f0a8392e4. Delta over the arm: +3989.
- Arm span: the kmd snapshots are taken before and after the GM task, 193 s apart. GM itself presents for 97.6 s: first to
  last measure-d3d12-present of the UMD log, 4113 presents.
- So 3989 / 193 s = 20.6 /s is the arm-span average; 3989 / 97.6 s = 40.9 /s while GM presents. 97.0 % of the UMD presents
  became accepted layer-1 flips.
- ETW (B24): 386 MMIOFlipMultiPlaneOverlay3 414 in an 8.6 s window inside GM's steady state = 48 /s, at a steady-state point
  of the same arm. The 48 /s (ETW window) and the 21 /s (receipt delta / arm span) measure different denominators. They are
  not a drop.

## Table (R): windowed 1280x720 GM PERF arms with pre/post receipts and a UMD log
| package | arm | rendered fps_frames | UMD presents / s (GM span) | layer-1 flips / s (GM span) | flips / presents |
|---|---|---|---|---|---|
| 2883 | EXP2996 gm2996dx | 55.797 | 42.1 | 40.9 | 97.0 % |
| 2975 | EXP2974 p1 | 55.704 | 42.1 | 40.9 | 97.0 % |
| 2977 (PIPE-PRIO2) | EXP2985 p1 | 55.698 | 42.1 | 40.8 | 97.0 % |
| 2995 (C84 receipts) | EXP2994 p1 | 55.970 | 42.1 | 40.9 | 97.0 % |
| 3010 (B19) | EXP3021 p1 | 55.832 | 41.8 | 40.6 | 97.0 % |
| 3014 | EXP3022 p1 | 55.805 | 42.6 | 41.4 | 97.1 % |
| 3015 | EXP3030 p1 / p2 | 55.772 / 55.898 | (no UMD log) | arm total 4058 / 4053 | - |
| 3018 C2 off | EXP3037 p1 / poff | 55.706 / 55.693 | 42.0 / 42.7 | 40.8 / 41.5 | 97.1 / 97.2 % |
| 3018 C2 on | EXP3037 pon | 54.827 | 26.7 | 25.5 | 95.4 % |
| 3022 (standing) | EXP3042 p1 / p2 | 55.886 / 55.790 | 42.2 / 42.0 | 40.9 / 40.8 | 97.1 % |
| 3017 (TRK49) | EXP3048 p1 | 55.797 | 42.0 | 40.8 | 97.1 % |
Arm totals of layer-1 flips in every other windowed PERF arm on these packages (receipt only) lie between 3972 and 4091. FULL
arms: 7081-7166 per 336 s arm.

## Answer
- **No drop. The standing 3022 shows the same GM frames on screen as 2883:** 40.8-40.9 layer-1 flips per GM second against 40.9;
  97.1 % against 97.0 % of the UMD presents; rendered 55.8 fps in both.
- The only lower rows are C2-on arms (25.5 /s). That is the known C2 effect, and C2 is not promoted (B24).
- The acceptance gate has no displayed-frames blind spot between 2883 and 3022. A displayed-frames criterion is still cheap and
  would catch a future one: layer-1 flips per UMD present, receipt + UMD log, already in every kit arm.
- What remains is above the UMD: UMD presents (42 /s over the GM span) against rendered frames (55.8 fps_frames). These are
  different windows (fps_frames is GM's own measured window; the present span includes GM's load and end), so no refusal share
  is computed from them here. The B24 ETW figure (47.7 Present calls/s against 55.7 rendered) stays the reference.

## 2026-12-02 dated note: 55.8 rendered fps vs 42 UMD presents/s (25 %) against B24's 14 % - which is right
- Instrument: the measure-d3d12-present rows of GM's process per second, EXP3042 p1 (standing 3022, fps_frames 55.886).
  - Seconds 0-12 of the 98.4 s present span carry 45 presents: GM is loading.
  - From second 13 on: 50-56 /s, with scene dips to 31-44 /s.
  - Steady windows: 46.8 /s over 10-70 s, 47.65 /s over 20-80 s.
- So the 42 /s of the table is the whole-span average (4148 presents / 98.4 s) and includes the load phase. Over GM's measured
  window the UMD sees 47-48 presents/s: 14.7 % below the 55.886 rendered fps.
- This agrees with B24's ETW count (47.7 Present calls/s against 55.7 rendered, 14 %). **B24's 14 % is right**, by two
  instruments over the same steady window (ETW Present calls, UMD present rows). The 25 % mixes a span-average numerator with a
  window-average denominator.
- The flips-per-present share (97 %) is not affected: numerator and denominator cover the same span.
- The displayed-frames guard (tools/agx_displayed_frames.py) therefore compares presents/s only against the base arm of the
  same boot (same span definition), never against fps_frames.
- Guard window (architect 2026-12-02): tools/agx_displayed_frames.py compares PERF-window presents/s (the agx_gm_perf.py
  window) against a pinned standing reference. REF_PPS = 47.58, the mean of EXP3042 p1 47.600 and p2 47.567. FAIL below
  45.20. The flips-per-present share stays whole-arm (receipt delta / all GM presents), FAIL below 95.0 %.
