# K48W verdict: two-branch plan (GPU line, 2026-11-27, offline; no builds until the architect picks the branch)

Inputs:
- k48 gap ours - Apple = 0.209 ms/frame (EXP2310: 0.870 vs 0.656 ms; 1748 groups, 119.5 ns/group excess).
- C1-form price 0.072 ms (ROW1-REPORT-3 §1).
- Unexplained per-group constant ~38 ns/group in k48, k49 and the C0 traversal (≈ 0.066 ms in k48).
- Codegen bound for the whole +1.43 ms compute excess: ≤ ~0.45 ms (C1 form ≤ 0.25 + other countable terms ≤ 0.2).
- code_share = (T_off - T_on) / 0.209 ms.

## A. CODE_OWNS (code_share ≥ 0.7: Apple's instructions on our binding recover ≥ 0.146 ms)
**What it implies about the pricing:**
- The countable terms priced 0.072 of k48's 0.209, so ≥ 0.074 ms of k48's code cost is outside them. The per-group constant is then code, not launch.
- The same constant sits in k49 (54 dynamic CB loads, ~2920 groups) and the traversal (35-43 ns/group).
- The ≤ 0.45 ms codegen bound is therefore an undercount. Corrected range: 0.45 ms + the C0 per-group constants (k48 0.066, k49 ≈ 0.11, traversal ≈ 0.1 at 38 ns/group) ≈ 0.6-0.7 ms of the 1.43 ms.
- The memory path keeps the rest. EXP2982 shows it at parity at throughput, so its share shrinks to the latency-shaped rows.

**Ranked code-form differences k48 (ours) vs m208 (Apple), priced share of 0.209 ms:**
1. Dynamic CB row loads: ours one load in flight per wait (`iadd idx; load du8, lsl 2`, consumed at once), Apple a 64-bit base built once and up to ~15 loads per wait. **0.072 ms** (C1 price).
2. Per-group constant work: preamble/prologue per workgroup, the two shared-memory phases with barriers Apple drops, no thread-0 skip. **≈ 0.066 ms** (38 ns × 1748). This is the share a CODE_OWNS verdict newly attributes to code.
3. Remaining instruction form: addressing chains vs lsl-folded indices, compare/select shape. **≤ 0.07 ms** (the residual 0.209 - 0.072 - 0.066).
4. Registers / occupancy: same threads-per-core tier (832; ours 127 GPRs, Apple 120 half-regs). **0.**
5. Float-expression form at the record's distance word w8 (found by the EXP3015 gate, BEFORE-K48W2F; `investigation/analysis/K48-GATE-W8-OPERAND-SCALE.md`):
   (a) the sphere radius: Apple takes one square root of the product, sqrt(maxcol^2 * ext^2) (one rsqrt_special + fmul32). Ours takes the product of two square roots, sqrt(maxcol^2) * sqrt(ext^2) (NIR `fmul(fsqrt, fsqrt)`: two rsqrts + two fmuls).
   (b) Apple fuses the eye distance into the subtraction: `fmadd32 rsqrt(d2) * d2 - r`. Ours rounds sqrt(d2) on its own (fmul) and fuses the radius product instead.
   (c) d2 is accumulated x, y, z by Apple and y, x, z by us.
   Cost: one rsqrt and one fmul per item thread (a, b), executed once per appended item (~50k per dispatch), so **≈ 0 ms** (≤ 0.002 ms). (c) costs nothing.
   They are codegen items: `fsqrt(a) * fsqrt(b) -> fsqrt(a * b)` as an inexact algebraic rule gated by NIR `exact`, and contraction of the lowered `x * rsqrt(x)` into a following fadd (fsqrt lowering happens after `nir_opt_algebraic`'s ffma fusion). They explain the gate's rounding, not the time.

**Compiler change first:** the pre-RA load-clustering pass (design in ROW1-REPORT-3 §2).
- It hoists independent device/CB loads ahead of first use in groups bounded by the free GPR budget, without dropping the kernel's threads-per-core tier.
- It acts on item 1 in k48, k49 and the traversal: frame ceiling 0.1-0.25 ms, the only code lever already designed.
- Before it, one bench run in the existing K48 harness sub-splits item 2: Apple's main with our preamble against Apple's preamble with our main. That decides whether the second change is preamble/prologue shape or the barrier/phase structure.

## B. NOT_CODE (code_share ≤ 0.3: the gap stays with Apple's code on our binding/launch)
Remaining owners of the ~1 ms compute residual, ranked by evidence:
1. **Per-workgroup launch / binding cost** (strongest).
   - The per-group constant appears in every C0 kernel independent of countable code; with NOT_CODE it is not the code either.
   - Our launch pushes the root layout (the transplant runs with push_count 66: view table, params, five root UAVs, pushed constants), sets threadgroup memory and the workgroup shape from our metadata, and emits our CDM launch words.
   - The WIC compute diff (K1-K5) found no work-item parameter that differs in a priced way. So the candidate is the per-dispatch CDM stream: launch words and uniform setup. WIC cannot read it (user-half buffer, privacy rule).
2. **Inter-dispatch CDM barriers inside our 4 compute jobs.**
   - Apple submits 13-14 compute encoders per frame; we fold them into 4 jobs with barriers between dispatches.
   - C2 (1.16) and C4 (1.21), the multi-dispatch jobs, carry the highest ratios. measure-d3d12-cdm-barriers counts them.
3. **Data placement / page mapping** for latency-bound gathers (EXP2388: 1.19-1.43 on identical instructions at 1-64 MB, before SLC/perf-state). EXP2982 now shows throughput parity, so this is the weakest.

**One discriminating experiment for owner 1:** launch-shape A/B on the transplant.
- Apple's code fixed (the K48W blob), split-tag timing exactly as K48W.
- One variable: the dispatch's uniform register count, our 66 vs the 33 words the blob reads (u0..u32; remap table, ABI_EQUALITY).
- Everything else identical (threadgroup memory, workgroup, CDM words).
- If T falls by ≥ 0.07 ms (a third of the gap): the per-workgroup uniform load owns it, and the fix is a tight push range in our binding for every compute pipeline.
- If not: the next variable is the CDM launch-word set (one word group per run), then owner 2 (barrier count A/B).

## SUPERSEDED 2026-12-02 (the old text above is kept as written)
The static bound "codegen <= ~0.45 ms for the whole +1.43 ms compute excess" is superseded by measurement: transplants
own 0.189 ms (k48, EXP3022) + 0.3185 ms (traversal, EXP3048) = 0.508 ms with k49 and C0 still unmeasured. See the measured
table in K48-CODE-OWNS-PLAN.md, section "Measured code-owned gap (2026-12-02, measured values only)".
