# TRK49 boot 1 (EXP3034, package 30.0.3017.0): T1 / T2 traversal gate FAIL analysis

Offline, from the bench's gate files. Hashes checked against `.local/experiments/EXP3034-k48/evidence/gate/GATE-FILES-SHA256.txt`
(`shasum -c`: all 15 OK). Tool: `tools/agx_trav_gate.py` 4aed60f2 (gpu/trav-gate 4aff48f89, identical to the kit copy).
Scripts: scratchpad `trk49/an.py`, `scale.py`, `absbin.py` (they wrap `verdict()` and capture the record lists it compares).
Traversal timing stays withheld; nothing here reads timing.

## 1. What is outside

| arm | pos | records appended | differing float words | outside 1e-4 rel | where |
|---|---|---|---|---|---|
| T1 | 1 | 1460 (2 -> 1462) | 6592 | 3 | w5, w11, w12 (one each) |
| T2 | 2 | 39789 (1469 -> 41258) | 131482 | 39 (the bench's "36" was a hand count; the tool's OUTSIDE list sums to 39) | all twelve float words w4..w15, w7 most (9) |

- Integer words 0..3, the id word, the leaf records (3999 / 2097) and the counters/flags are equal on both sides. There are no class or sign mismatches.
- 98-100 % of the records differ in at least one float word, at every depth (w2 >> 16 = 1..6). The difference is systematic in the code, not sporadic.
- Values outside the bound are small results:
  - rotation entries of magnitude 1e-6..4e-4;
  - translations of 0.1..1 in a world whose translation median is 1.5e3 (p99 1.76e4).

## 2. Pairing artefact: ruled out

- Every key `(u10 id, words 0..3)` is unique: T1 has 1460 groups of size 1, T2 has 39789 groups of size 1.
- With one record per group, the sorted pairing inside a group is the identity, so cross-pairing is impossible.
- An exhaustive best-assignment re-pairing gives the same outside count (T1 3, T2 39).

## 3. The ULP 100-1500 (and up to 65536) explained

The error is fixed at operand scale. Read against the result value, it looks large only where the result is a cancellation.

**Rotation entries (cols 0..2):** the absolute difference does not depend on the value's magnitude.
- For |value| from 2^-19 to 2^-1, the median is 0.7e-8..6e-8 and the max is ≤ 6e-8 (= 1 ULP at [0.5, 1)).
- At [1, 2) every difference is 1.19e-7 = 1 ULP.
- So every rotation difference is ≤ 1 ULP of the unit-scale operands. An entry of 1e-5 is a cancellation of O(1) products, and a 1-ULP-of-1 difference reads as 1e-3 relative / 65536 ULP of the result.

**Translations (col 3):** the absolute difference has a floor of ~1.2e-4..1.8e-4 for every |t| below 2^10, and grows as 1 ULP of t above it.
- Examples: 2^10 gives 1.22e-4, 2^11 gives 2.44e-4, 2^13 gives 9.77e-4, 2^14 gives 1.95e-3.
- The floor is ~1 ULP of the world-coordinate operands (~2^10..2^11). A translation near 0 is a difference of world-scale terms.
- Error in ULPs of operand scale over all differing words:
  - T1: p50 0.5, p90 2, p99 11 (vs the row/translation magnitude, a lower bound on the operand scale);
  - T2: p50 1, p90 1, p99 13.

**Float-semantics site:** FMA contraction choice, not a transcendental.
- Op census of the same kernel:
  - ours (7aa43c6c selected code, t6 sel dump 2026-11-10, a pre-3017 compile, so the counts are labelled as such): 273 ffma, 133 fmul, 11 fadd, 3 rsqrt, 2 rcp;
  - Apple m183 (metal-oracle m183_e5c40.s): 263 fmadd32, 141 fmul32, 19 fadd32, 3 rsqrt, 2 rcp.
- Both fuse. The rsqrt/rcp sites are the same hardware instruction on the same count, so they give identical results for identical inputs.
- We fuse about 10 mul+add pairs that Apple keeps separate (fmul -8, fadd -8, ffma +10). Each such site differs by ≤ 0.5-1 ULP of its operands (one rounding fewer). Composed down the instance hierarchy, that gives the observed 0.5-2 ULP at operand scale.
- The individual sites are not yet aligned instruction by instruction. That alignment is only needed if the repeat criterion below fails.
- Both compilers are within IEEE-permitted contraction (D3D/HLSL and Metal fast-math both allow it). Neither result is "wrong"; the gate's metric is.

**Why K / H / C / T0 passed:**
- T0 appends 2 records.
- K / H / C are the k48 profiles, whose records are not cancellation-heavy transform compositions.
- Same tool bound, different data.

## 4. Launch-class notes (correction of TRAV-GATE-AUDIT-2026-11-27.md "Launches per present")

Output per position, from the gate counters (A -> B):

| pos | dispatch | records appended | leaves |
|---|---|---|---|
| 0 | direct 16x1x1 | 2 | 238 |
| 1 | indirect | 1460 | 3999 (the most of any position) |
| 2 | indirect | 39789 (~86 % of the frame's records) | 2097 |
| 3 | indirect | not captured (T3 not started); the counters imply ~4897 (46155 - 41258), but across frames 142 / 143, so this is an inference | not captured |
| 4 | indirect | 0 (records 46155 unchanged) | 0 |

- "Indirect" does not mean small. Pos 1 and pos 2 carry nearly all the appended output, and pos 1 carries the most leaves.
- The CPU sees groups (0,0,0) for every indirect launch. The real group counts are read by the GPU from counters written by the previous launch.
- An "empty" class (pos 4 here) is empty because its counters say so, not because it is a no-op dispatch. Whether it does read-only work is not known from these files.
- Which position does the bulk of the time is a timing question and stays withheld.

## 5. Repeat criterion (registered before any new data)

The traversal gate keeps rules 1-4 and 6 unchanged. Rule 5's float bound becomes an operand-scale bound, derived from the code form, not fitted to this trace:

- **Integer, id, leaf, counter and flag words:** byte-equal (unchanged).
- **Sign and class:** equal (unchanged).
- **Rotation entry (row r, col 0..2):** `|b - c| <= 2 * d * ulp(max(1.0, max|rot entries of row r in b and c|))`.
- **Translation (col 3):** `|b - c| <= 2 * d * ulp(S_t)`, where S_t = max |translation| over all appended records of B and C in that launch. S_t is the largest coordinate that can enter a translation dot product of that launch.
- **Definitions:** d = the record's depth (w2 >> 16, minimum 1). The factor 2 per level allows two rounding differences per entry per composition step: a 3-term dot product evaluated with one fma fewer or more.
- **Pairing:** exact key match. A key group of size > 1 is paired by minimum-cost assignment and its count is printed. The old sorted pairing goes away.
- **Report always:** the old rel-1e-4 count (as information) and the operand-scale ULP p50 / p99 / max.
- **Verdict:** PASS_FLOAT_OPSCALE if every differing word is within the bound, FAIL otherwise.
- **Sensitivity limit, stated:** small translations get a loose bound (2·d·ulp(S_t) ≈ 2-23e-3 absolute at S_t ≈ 1.8e4). A real defect (a wrong operand, a missing term) gives errors of order the value or the operand, orders of magnitude above the bound. A sub-percent translation drift would pass.
- **Retroactive check (not a pass claim, only consistency):** the rule is implemented in gpu/trav-gate 4377491b9 (`tools/agx_trav_gate.py` sha256 88f1cbbe…, tests 27 OK, including a cancellation case, an error of the order of the value, the translation bound, depth scaling and equal-key assignment). Run on the EXP3034 files:
  - T0: S_t 16765, max 0.50 ULP of operand scale;
  - T1: S_t 18100, p50 0.25, p99 1.00, max 1.00 (the 3 relative outliers are information only);
  - T2: S_t 18102, p50 0.25, p99 1.00, max 1.00 (39 relative, information only);
  - T4: nothing appended;
  - no key group > 1 in any file.
- **Next run:** T1, T2 and T3 are re-gated under this rule in the revised kit. A FAIL there is a real finding and leads to per-instruction alignment of the contraction sites.
