# SSV D test: preregistration (GPU line, 2026-12-02, written before any run)

Kit KIT-SSV-981c5dc7f (.local, sealed: SHA256SUMS 0c4e63a93094f6dc0a8649feddc5264f30bfaeedec46d3581824c0b50e32efda; BEFORE-SSV.txt
d5442d02c19662f34947f05b5282481b21fc189f299240226dbe204593cd082e). Self-test SELFTEST_PASS.

- Package: 30.0.3017.0 (TRK49 diagnostic build) over STANDING 30.0.3022.0, rollback to 3022.
- Variable: APPLE_AGX_SHARED_STORE_VECTORIZE in the GravityMark process; unset (scalar, the default) vs 1.
- Shader: OUR traversal 7aa43c6c. No blob runs in timing.

## The switch
- Where it lives: CHG 8c94634a, the dense full-mask 32-bit store_shared merge in the projected compiler (read once per process
  through getenv). It is present in the 3017 and 3022 UMDs.
- Why it was off:
  - estimated ~0.09 ms/frame, "below run-to-run noise; not hardware-tested";
  - EXP2211 then measured it whole-frame only (pairs -0.24 % / -0.09 %, "SSV REJECTED (no gain)"). A 0.17 ms gain is 0.7 % of
    a ~24.4 ms frame, which that instrument cannot resolve.
  - No correctness concern was recorded. Its outputs were never compared: the gate below does that.

## What it changes (offline production-shape compile = hardware receipts)
| shader | local stores | instructions | code bytes | receipt INSTRS CODE unset -> SSV=1 |
|---|---|---|---|---|
| traversal 97ae4b027aa43c6c | 79 -> 37 | 1118 -> 1080 | 8026 -> 7714 | 0000045e 00001f5a -> 00000438 00001e22 |
| k49 6cf11e8ab1db88bf | 9 -> 3 | 810 -> 808 | 5434 -> 5410 | 0000032a 0000153a -> 00000328 00001522 |
| k48 a8260e4297efffb3 | 3 -> 2 | 801 -> 800 | 5400 -> 5392 | 00000321 00001518 -> 00000320 00001510 |
| C0 = m164 806ee7b1bdb1944a | unchanged | | | |

- The receipt columns are exactly EXP2211's arms c / f (unset) and d / e (SSV=1).
- At the unset setting the offline compile equals the 3017 receipts of EXP3048 (agx_shader_cost.py verify EQUAL).
- 38 of the 82 compared GM shaders change.
  - Large store reductions without a per-launch harness: 2308298b 159 -> 113, ad199f97 / e5ffd902 64 -> 23, 6b1bbe13 44 -> 25,
    fc87b286 44 -> 26, de951f8f 45 -> 28.
  - 9aa3f9aaf71c9106 gets +24 halfregs and 448 -> 384 threads: a possible loss. The flip package's whole-frame perf gate decides
    the frame.

## Registered prediction and reading (architect 2026-12-02)
- D = median(unset) - median(SSV=1) per launch class; D > 0 means faster.
  - D_2 = 0.106 ms, D_3 = 0.056 ms, about 0.17 ms per frame.
  - Exclusion: 0.03 ms per frame.
- ssv_summary.py, on agx_k48_timing.py --per-launch (gpu/trav-gate 981c5dc7f, the tool's validity rules):
  - D_frame = the sum of class D, with bounds [sum of CI lows, sum of CI highs];
  - EXCLUDED if the highs < 0.03 (REGRESSION if < 0);
  - CONFIRMED if the lows >= 0.03 and D_frame >= 0.119 (70 % of 0.17);
  - PARTIAL if the lows >= 0.03 and D_frame < 0.119;
  - INCONCLUSIVE otherwise; INVALID on any invalid or absent registered class.
- Consequence:
  - CONFIRMED: the default flips in the next package, subject to its own perf gate;
  - PARTIAL: KEEP / DROP by the architect;
  - otherwise: stays off.

## Arms
- Gates first: the vectorized shader's traversal output gate at pos 0-3 (nth 601-604), reference Apple m183. Our scalar form
  passed against the same reference at pos 0-3 in EXP3041 / EXP3048 / EXP3051.
  - No byte-exact gate against our scalar output exists: SSV is one process-global switch, so one process never holds both
    forms, and inputs differ between runs.
  - A gate arm without the SSV=1 fingerprint is INVALID. Timing runs only after all four are PASS_*.
- Timing: toff1 ton1 toff2 ton2 in the TRK49T form (all-zero SHADER_REPLACE, every knob read, nothing replaced).
  - Knob parity: the arm scripts differ only in the SSV line.
  - Armcheck: setup 0x38, 0 replace receipts, the registered fingerprint of the arm's setting for the traversal, k49 and k48,
    and launches = split replays.

## EXP3055 result, recorded 2026-12-02 by the registered rule
Relayed verbatim by the architect (summary sha256 898c5378... in EXP3055):

| class | D (ms) | CI | prediction | reading |
|---|---|---|---|---|
| pos 0 | 0.0004 | | | |
| pos 1 | 0.0009 | | | |
| pos 2 | 0.0116 | [0.0085, 0.0150] | 0.106 | BELOW |
| pos 3 | 0.0095 | [0.0086, 0.0104] | 0.056 | BELOW |
| pos 4 | 0 | | | |

- D_frame 0.0224 ms, bounds [0.0181, 0.0271].
- The highs sum to 0.0271 < 0.03, so **SSV_VERDICT EXCLUDED** (not REGRESSION: the highs are > 0).
- Armcheck: off [0000045e 00001f5a] and on [00000438 00001e22] in both pairs; k49 / k48 fingerprints changed as registered.
  va_match 1.0000, drops 0.
- Gates pos 0-3: all PASS_FLOAT_OPSCALE against Apple m183. SSV=1 arms: wer 0, err empty, suite 119/0.
- Consequence, by the registered rule: the default stays off. The architect will decide KEEP / DROP later together with I1 in
  a package; the 448 -> 384 thread case of 9aa3f9aaf71c9106 decides it.
- The shared-store prediction (0.17 ms from the per-lane attribution) over-priced the stores ~8x. Store instruction count is
  not where the per-lane part of D lives.
