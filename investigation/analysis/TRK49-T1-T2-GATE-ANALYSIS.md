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

## 5b. Revision of the constant (architect review 2026-11-28, before the kit is sealed, no new data)

**Objection:** the old data "reaches the bound". Clarification: the figures printed by the tool (p99 1.00, max 1.00) are in ulp(scale), not fractions of the bound.
- The old bound 2·depth is at least 2 ulp, so the observed maximum was 50 % of the bound at depth 1 and ≤ 25 % at depth ≥ 2.
- It still had no derivation, so it is replaced.

**Derivation from the code forms (one composition step):**
- *Rotation entry:* a 3-term dot product.
  - Fused form: mul + 2 fma = 3 roundings. Unfused form: 3 mul + 2 add = 5 roundings. The binaries differ only in which pairs they fuse (op census, section 3), so 3 vs 5 is the extreme pairing.
  - Each rounding is ≤ 0.5 ulp of its result.
  - Every partial sum is ≤ |row|₂·|col|₂ = the output row's 2-norm (a scaled rotation), which is ≤ √3·max|entry|. That is ≤ 2·ulp(scale), with scale = max(1, max|entry|).
  - Worst case: (3 + 5) · 0.5 · 2 = **8 ulp(scale)**.
- *Translation:* a 4-term sum, P_i·l + p_i.
  - Fused form: mul + 3 fma = 4 roundings. Unfused form: 3 mul + 3 add = 6 roundings.
  - Partial sums: |P_i·l| = |t_i − p_i| ≤ 2·S_t per component. Over the whole vector ‖P l‖ ≤ 2√3·S_t, plus |p_i| ≤ S_t, so ≤ 4.5·S_t. That is at most two binades above S_t: ≤ 8·ulp(S_t).
  - Worst case: (4 + 6) · 0.5 · 8 = **40 ulp(S_t)**.
- *Several levels inside one thread:*
  - For rotations, propagation through a scaled orthonormal multiply preserves the norm of the error vector. Each level adds ≤ 8·√3 ≈ 14 ulp, which is linear in depth.
  - For translations, the parent's rotation error enters multiplied by |l|, so growth is at most quadratic.

**What the data says about depth** (shares in ulp(scale), every word, equal words counted as 0):

| arm, kind | depths | = 0 | ≤ 0.5 | ≤ 1 | max |
|---|---|---|---|---|---|
| T1 rotation | 2-6 | 64-67 % | 95.4-98.7 % | 100 % | 1.00 |
| T2 rotation | 1-6 | 73-77 % | 96.5-98.0 % | 100 % | 1.00 |
| T1 translation | 2-6 | — | 95.3-100 % | 100 % | ≤ 1.00 |
| T2 translation | 1-6 | — | 96.7-100 % | 100 % | ≤ 1.00 |

- The error does **not** grow with depth: the same shares and the same max at depth 1 and depth 6.
- Inside these launches every record is therefore one composition step from inputs that are identical on both sides. That falsifies in-register multi-level composition here, and it is why the maximum sits at whole or half ULPs at every depth (quantisation at the top binade of the scale).

**Registered bound:** 2 × the single-step worst case, multiplied by depth (kept as margin for a launch that does compose several levels; at linear growth 14·d it stays inside the rotation bound):
- rotation |b − c| ≤ **16 · depth · ulp(scale)**;
- translation |b − c| ≤ **80 · depth · ulp(S_t)**.
- Tool: `tools/agx_trav_gate.py` gpu/trav-gate f7a2e6639 (C_ROT 16, C_TRN 80), sha256 f8127d4d22c5044418d3e1ac4bb2bd57d2d3d299ba6bb6cb5b18d636c6e152e1, tests 27 OK.
- Exact-key pairing with minimum-cost assignment and the informational relative count are unchanged.

**Sensitivity that remains** (smallest error the rule still catches):
- *Rotation* (|entries| < 2, ulp(scale) = 1.19e-7 or 2.4e-7): absolute threshold 1.9e-6 at depth 1, up to 2.3e-5 at depth 6. A wrong operand or a missing term in a unit-scale rotation (order 0.01-1) is caught by 3-5 orders of magnitude.
- *Translation* (S_t ≈ 1.8e4, ulp(S_t) = 1.95e-3): absolute threshold 0.16 at depth 1, 0.94 at depth 6. A missing term of order the world coordinates (10²-10⁴) is caught. A translation error below 0.16-0.94 world units (≈ 1e-4-6e-4 of the median |t| 1.5e3) passes. This weakness is stated, not hidden.

**Consistency check on EXP3034 (not a pass claim):** T0, T1 and T2 all PASS_FLOAT_OPSCALE. The observed maximum is 1 ulp: 6 % of the depth-1 rotation bound, 1.25 % of the translation bound.
