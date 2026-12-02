# EXP3041 (TRK49R) traversal timing: cause of INVALID and offline reading (GPU line, 2026-11-28, recorded 2026-12-02)

**Status: offline reading, NOT a verdict.** The registered traversal timing verdict of EXP3041 is INVALID and stays INVALID.

## Cause (package defect, read in source and logs)
- Package 30.0.3017.0 (gpu/trav-gate 7711ad8e8), `drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp:542`:
  `shader_replace_load` returns when `APPLE_AGX_D3D12_SHADER_REPLACE` is unset. That return comes before it reads
  `GATE_PROFILE`, `LAUNCH_DUMP`, `SPLIT_AFTER` and `TRAV_OBSERVE`, and before the setup receipt.
  On gpu/trk49-fold the same return also hides `FOLD_GATE` and `K48_GATE`.
- UMD logs (hashes in `.local/experiments/EXP3041-trk49r/evidence/gate/TRAV-TIMING-UMD-SHA256.txt`):

  | arm | setup receipt | launch | trav-observe | split-replay |
  |---|---|---|---|---|
  | toff1 / toff2 | 0 | 0 | 0 | 22925 / 22720 |
  | ton1 / ton2 | 1 each, flags 0x3d | 22235 / 22375 | 22208 / 22336 | 22235 / 22375 |

- So the off arms ran with split-before only: no split after the kernel, no observer, no launch dump. The two arms had
  different job structures.
- `APPLE_AGX_UMD_REFUSALS_ONLY=1` is not involved: it was set in both arms.
- Fix: b866355e2 (gpu/trk49-fold), with host test `tests/test_d3d12_diag_knobs_without_replace.py` (RED on the old body).
- Rerun kit on 3017 without a new package: KIT-TRK49T-4377491b9. Its off arms set
  `SHADER_REPLACE=0000000000000000:<absent file>`.

## Not affected (checked in logs)
- **EXP3022 (K48W2H, package 3014):**
  - Off arms set only `SPLIT_TAGS=97efffb3,b1db88bf`, which the DDI reads (`agx_d3d12_ddi.cpp:5579` at ce51b949d).
  - In all four arms, every k48 replay (4656 / 4655 / 4692 / 4712) is followed by exactly one compute submit before the
    next split.
  - Rerun of the timing tool: D 0.1893 ms, CI [0.1883, 0.1902], code_share 0.906, CODE_OWNS.
- **EXP3023 (K48MUT, 3016):** every timed arm carries a blob; setup hr=0 in every arm.
- **KIT-K48MUT3R:** its rendered guest scripts give base and all 7 variants a `SHADER_REPLACE` blob, in both timing and
  gate arms.

## Offline per-position reading (labelled, not registered)
Median firmware-exact time of the job submitted after each traversal replay, within the PERF window. Position = index of
the launch since the last present.

| pos | on (ms, both pairs) | off (ms, both pairs) |
|---|---|---|
| 0 | 0.0197 | 0.0259 |
| 1 | 0.0674 | 0.0837 |
| 2 | 0.882 | 1.083 |
| 3 | 0.210 | 0.302 |
| 4 | 0.0008 (empty job, attribution unresolved) | 1.71 |

- On arms: the job is the traversal alone, because they split both before and after it.
- Off arms: the job is the traversal plus all work up to the next split. Off pos 4 is the rest of the frame.
- **Off arms therefore contain no traversal-only time, and no per-position off/on comparison exists from this boot.**
- Whole frame: toff1 53.759, ton1 52.425, toff2 53.78, ton2 52.726 fps; standing p1/p2 in the same boot 55.756 / 55.710.
  - Split-before alone costs about 3.5 %.
  - The extra ~2 % in the on arms mixes the transplant with split-after and observer cost.
  - The architect withdrew the "2.2 % lower with the transplant" observation.

## Second defect found while building the rerun kit
- EXP3041's `GATE-FILES-SHA256.txt` lists T0, T4, K, H and C as `k48-gate-verdict-<key>.prior.txt`.
- KIT-TRK49R accepted only `<key>.txt`, so a rerun from that prior would have refused every class.
- KIT-TRK49T accepts either form, each hash-checked against the pinned list. Its `selftest/admit-check.sh` case 10 shows
  the old lookup gives TRAV=0 POS0=0 K49=0 H1=0 CTL=0.
