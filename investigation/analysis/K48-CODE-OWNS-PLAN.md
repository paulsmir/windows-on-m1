# CODE_OWNS branch after EXP3022: compiler pass plan and transplant ceiling (GPU line, 2026-11-27, offline; nothing built)

EXP3022 (K48W2H) accepted:
- D = 0.1893 ms, CI [0.1883, 0.1902], code_share 0.906 -> CODE_OWNS.
- Apple's k48 code runs 26 % faster on our binding, launch, firmware and memory.
- Plan source: K48W-TWO-BRANCH-PLAN.md, section A.

## 0. Facts checked offline on the EXP3022 files

**Whole-frame effect (order 5).**
- fps: off 54.907 / 55.020 (mean 54.963), on 55.453 / 55.641 (mean 55.547), +1.06 %.
- Frame time: 18.194 -> 18.003 ms, so 0.191 ms saved per frame.
- k48 jobs per frame in the window: (3200 + 3203) / 2 / (54.963 x 60 s) = 0.971.
- Predicted saving: D x 0.971 = 0.184 ms, i.e. 55.524 fps, +1.02 %.
- It adds up within 4 % of the saving: k48 is on the frame's critical path, and the frame is GPU-bound in this section.

**Gate held_ms 4240 (order 4), from gm3022kg-umd.log; QPC at 24 MHz.**
- Timeline:
  - phase 0 -> phase 1 (allocation of the three 24.07 MB sets, with paging waits and three BO creates): 171 ms;
  - state 1, then the flush (measure-umd-submit, command VA 0x11_09190000): +14 ms;
  - that batch (job 5081, compute) was submitted by the KMD immediately and completed in 15.7 ms (firmware exact 15.13 ms);
  - measure-bo-cpu-access (VA 0xaa980000) at +4062 ms, state 2 at +8.5 ms after that, phase 2 right after.
- The next measure-umd-submit carries the thread's wait accounting since the gate's submit: 14.0 / 15.7 / 15.7 / 1.9 ms per
  class, i.e. the GPU completion wait only.
- So about 4.04 s is uninstrumented CPU time inside the gate's synchronous finish. It is not a fence wait, not a timeout,
  and not the GPU.
- Hypothesis (I), not proven:
  - WriteFile (72 MB) and the byte-wise FNV over B and C (48 MB) read the readback sets through their CPU mapping.
  - If that mapping is uncached or write-combined, a byte loop over 48 MB at ~30 MB/s costs ~4 s.
  - The bo-cpu-access receipt then marks the first set's release; phase 2 is logged 8.5 ms later.
- Effect: one ~4 s stall of GM in the gate arm only. The timing arms do not run the gate, so the measurement is unaffected.
- Fix, for the next K48-harness package (the transplant work in section 2 needs one anyway):
  - copy each set once into a cached heap buffer with one memcpy per region;
  - write the file and compute the hash from that copy;
  - add per-step QPC (map, copy, write, hash, free) to the mem receipt's phase 2, so the split is measured, not inferred.
  - Until then: documented here and in CHANGES.

**Alignment share (order 4).**
- agx_k48_timing.py prints K48_TIMING_ALIGN per arm (a49bb084c).
- EXP3022: va_match 1.0000 in all four arms (46849 / 46839 / 47209 / 47409 jobs, 9312 / 9310 / 9384 / 9424 replays).
- The verdict reproduces exactly offline.

## 1. Compiler: batch the dynamic CB row loads (order 1)

**Class O (optimisation)**, with an I part:
- The pass exists only for speed. It is default off behind a compiler limit flag (per-process diagnostic word in the
  harness) until the K48 harness shows the gain. It is enabled in the standing recipe only with that gain, beyond noise.
- Its receipt (waits and loads-per-wait per shader in measure-d3d12-shader-stats) is the I part: zero cost when off.

**Shader-lowering cost gate** (Mesa 9aa1215f, the tree in mesa-source.lock.json):
- Asahi compiler and Honeykrisp (src/asahi/compiler, shared by gallium asahi and the Vulkan driver) have:
  - agx_pressure_schedule.c: a bottom-up local scheduler that minimises register pressure, so it pulls loads down to their uses;
  - agx_insert_waits.c: scoreboard waits.
  - Nothing that clusters loads for latency.
- NIR has nir_opt_group_loads.c (MIT, AMD; used by radeonsi and i915, not by Asahi). It groups loads by indirection level
  inside a block, but:
  - it handles tex / image / load_ssbo / load_global only, not load_global_constant or load_ubo ("usually cheap"), and our
    k48 CB rows are load_global_constant;
  - it runs in NIR, and agx_pressure_schedule runs afterwards in the backend, pre-RA, and undoes the grouping (its goal is
    the opposite).
- So the existing pass is not usable as is. It stays the reference for the grouping rule (indirection levels). The new pass
  sits in the backend, after agx_pressure_schedule and before agx_ra, where the order it builds survives into RA.
- NIR cost: none added (backend pass).
- Static counts before / after on k48's listing:
  - ours: 54 dynamic CB loads, waits 54 vs Apple 32 (kernel-cost REPORT);
  - target: one wait per group, at most ~15 loads in flight (Apple's form).

**Design (ROW1-REPORT-3 §2, unchanged).**
- Per basic block, hoist independent device / uniform-indexed CB loads above their first use, in groups of at most K.
  - K = min(16 - live scoreboard entries: 2 slots x 8 pending, the AGX limit; the free GPR budget at that point recomputed
    with agx liveness so the kernel never leaves its threads/core tier: k48 832, our 127 GPRs).
- agx_insert_waits then emits one wait per group.
- Loads with a memory dependency (stores, atomics, barriers between them) are never moved across it.

**Tests (deterministic, host).**
1. k48's NIR (r11-c0-dynload a8260e4297efffb3.nir.txt) through the backend with and without the pass:
   - the instruction multiset is identical except waits;
   - every data dependency and memory order edge is preserved;
   - loads per wait goes up, waits go down;
   - the tier is unchanged (GPR count within the 832 tier).
2. The pass is off by default: the compile output is byte-identical to today for every shader of the corpus.
3. Unit cases: a store or barrier between two loads (no hoist); GPR budget exhausted (group split); a block with no loads
   (no-op).
4. Hardware: suite 119/0 with the pass on.

**Hardware instrument: the K48 harness.**
- Same boot: off = our k48 without the pass; on = our k48 with the pass (per-process word); split tags 97efffb3,b1db88bf in
  every arm; order off1 on1 off2 on2.
- Apple's 0.541 ms (EXP3022) is the reference. Optionally a fifth arm with the blob, same boot.

**Preregistered expectation** (my pricing, ROW1-REPORT-3 §1):
- Gain in k48 D_pass = 0.072 ms (C1-priced bound): k48 0.731 -> ~0.659 ms.
- HIT: D_pass >= 0.05 ms (>= 70 % of the price) with CI width <= 0.02 and off drift <= 0.02.
- PARTIAL: 0.02-0.05 ms.
- MISS: < 0.02 ms. Then the number of CB loads in flight is not what Apple's code buys. The remaining ~0.19 ms is in the
  per-group constant work (preamble / prologue, the two shared-memory phases) or the instruction form, and order 3 (the
  partial transplant: Apple main with our preamble against the reverse) becomes the discriminator.
- Outside k48 the same pass acts on k49 (54 dynamic CB loads, priced 0.12) and the C0 traversal (20, priced <= 0.06):
  frame ceiling 0.1-0.25 ms. Not claimed before the k48 result.

**Cost.** About one day for the implementation and host tests, one diagnostic package, and one bench run in the existing
K48 harness (~1.5 h; the gate arm is not needed for a pass on our own code, so the kit gets a timing-only knob).

## 2. The whole prize: transplant the next kernels (order 2)

**Ranking by per-frame excess, ours - Apple.**
- Job excess: C0 +0.55 / C2 +0.49 / C4 +0.32 / C6 +0.07 = +1.43 ms (ROW1-WORK-DEFICIT; per-encoder split, EXP2978).
- Per kernel: kernel-cost REPORT (2026-11-12) and ROW1-REPORT-3.

| kernel | job | per-frame excess ms | dynCB | status |
|---|---|---|---|---|
| 7aa43c6c C0 traversal (launches d23-d25) | C0 | ~0.31 (all launches) | 20 | top 1 |
| C4's single dispatch (BY_APPS C4 = 1) | C4 | ~0.23 (0.229, kernel-cost) | 0-1 | top 2 |
| 97efffb3 k48 | C0 | 0.209 | 54 | done: D 0.189 (EXP3022) |
| 6cf11e8a k49 | C0 | 0.157 | 54 | third: cheapest (same family and form as k48) |
| C2 traversal | C2 | 0.09-0.14 | | fourth |

**Per kernel, offline first** (the k48 path):
- the Apple binary from the Metal oracle (.local, every GravityMark kernel extracted);
- the input mapping (Metal arguments -> our root layout by access role);
- ABI_EQUALITY emulation of the preamble against our NIR's address expressions;
- the gate: full capture where all views fit in 96 MiB per set, otherwise store-site windows derived from Apple's listing
  as for k48 (the current windows are k48-specific);
- split tags = the kernel and its successor.
- The traversal has three launches per frame, so the gate takes the nth dispatch and timing reads every launch's job.

**Ceiling.**
- k48 measured 0.189 + traversal <= 0.31 + C4 <= 0.23 = <= 0.73 ms (51 % of 1.43). With k49: <= 0.89 ms (62 %).
- If each is code-owned like k48 (90 %): ~0.66 ms, or ~0.80 with k49.
- The countable-code pricing of 11-12 undercounts (k48 priced <= 0.09, measured 0.189), so the transplant D is the only
  ceiling I would put a number on. The rest of the 1.43 (C2 beyond its traversal, C6) stays with the memory path line.

**Cost.** About 1-1.5 days offline per kernel (mapping, ABI_EQUALITY, gate windows, host tests). One diagnostic package
can carry both transplants with separate tags, gates and timing arms (one boot), if the bench time is short.

## 3. Order 3 (partial transplant)
Only if order 1's result is PARTIAL or MISS.

## 4. WITHDRAWN 2026-11-27: the load-clustering pass for k48 (architect decision (a), after an offline check before any code)
- Production-form compile of k48:
  - tools/agx_shader_cost.py fixture, EXP2070 capture, --production --root-views=1f,3 --soft-fault-loads;
  - guest-equal: 127 GPR, 832 threads, 801 instructions.
- Main: 120 blocks, 69 loads, 70 waits. Loads covered per wait: 1 (12 waits), 2 (23), 3 (1), 4 (2). Only 3 waits target an
  empty slot.
- Apple m208 main (oracle disassembly): 71 loads / atomics, 47 waits. Loads per wait: 1 (15), 2 (20), maximum 5.
- The "about 15 in flight per wait" figure was the C1 microbenchmark form, not k48's code. The real difference is 23 waits,
  already measured in k48 at 0.004 ms (kernel-cost REPORT). A block-local clustering pass therefore predicts a MISS
  (< 0.02 ms).
- The robustness guards are not the cause. Production with root views already removes them (98 -> 37 ifs); the remaining
  branches are k48's own control flow.
- For k49, the pass is a candidate only after the same production-form check against its oracle twin, and only after a k49
  transplant shows that code owns its gap.
- Next: the partial k48 transplant (Apple main + our preamble, and the reverse) as the discriminator for the >= 0.1 ms the
  countable differences do not explain; and a per-group accounting of fixed work.

## 5. Source or compiler? (architect order 2026-11-27, items 1 and 3; evidence R unless marked)

**Apple's inputs.**
- The macOS Metal cache (.local/reference/macos-metal-cache-20261028, com.apple.metal/32024/libraries.data) holds 248
  metallibs with AIR bitcode. Homebrew llvm-dis reads them; the dumps are in .local/metal-oracle/air (.local only).
- GravityMark generates its MSL and its HLSL from one engine source.

| kernel | AIR twin (fingerprint) | loop shape, Apple vs ours | verdict |
|---|---|---|---|
| k48 97efffb3 (m208) | lib184 / lib200 (2 atomic add + 1 or, constants 55 and 0x2000, 9 vec4 record stores) | same guard chain and one data-dependent for.body on both sides | (C), no loop-level transformation |
| traversal 7aa43c6c (m183) | lib169 (9 buffers, 5 add + 3 or atomics, one loop with 18 device loads = m183's in-loop count) | one loop on both sides: ours 21 / Apple 18 in-loop loads | (C) |
| k49 6cf11e8a (m207, medium) | lib194 / lib199 (a826 family, loop 8 device + 1 threadgroup load) | one loop: ours 11 + 3 threadgroup / Apple 8 + 1 | (C) |

**k48, instruction level (production compile vs m208).**
- Before the loop: ours 620 instrs, 60 loads, 55 waits, 11 shared ops; Apple 592, 64, 35, 6.
- Loop: ours 173, 9 loads, 15 waits; Apple 142, 8 loads, 12 waits. Total 801 vs 745.
- Guard sequence: Apple "X LL w" against ours "B LL ww". The same guards and the same loads; no load is hoisted above an
  early exit.
- The extra waits are the per-slot split (two loads on slots 0 and 1 -> two waits). EXP2315 measured that kind of wait
  removal in k48 at -0.005 ms.
- So the counts explain little of the measured 0.189 ms (I). The remaining candidates are dynamic instruction forms:
  - load address arithmetic (a 64-bit address per load, the C1 form);
  - register-cache hints;
  - instruction order and pairing.

**Traversal and k49: the known form differences (T6, 2026-11-10).**
- Adjacent CB words (193 / 195) are loaded separately.
- CB reads whose index comes from threadgroup memory are not hoisted or merged: load_shared is not reorderable in NIR.
- In k49 the opt-in LICM switch skips the kernel, because its body sits in a one-pass wrapper loop headed by a barrier.
- These are compiler items, with legality on our side:
  - no threadgroup store, atomic or barrier in the loop;
  - CB size known, or soft-fault loads.
- EXP2183 (the switch on the traversal) showed no frame gain.

**Correction.** The earlier "loop 398 instrs / 42 loads" accounting was a parse error: our binary listing prints branch
targets in decimal, and I read them as hex.

## 6. The quantity we can legitimately chase (architect item 4)
- For each kernel: T_ours - T_best(our DXIL).
  - T_best is Apple's binary where the source is the same (all three kernels above are (C)).
  - Otherwise it is hand-written AGX for the hot loop.
- k48: 0.189 ms measured (EXP3022). Traversal and k49: their transplant D, once measured.
- Each measured D is an upper bound for what a compiler can reach on our input, because the algorithm is the same.
- The compiler work items come from the M1..M3 "mutation" variants: one of our forms inserted into Apple's binary per
  switch. They price each form instead of inferring it from static counts.

## Correction 2026-11-27 (after EXP3023): load shift count
- **Wrong claim.** The K48MUT preregistration (KIT-K48MUT-8729d2a8e/BEFORE-K48MUT.txt) said "our 69 loads all use lsl 0". It is wrong. The `#0x0` in Mesa's AGX IR print is the generic I->imm field (agx_print.c:195), not the load shift.
- **Actual counts (applegpu disassembly).**
  - Our production k48: 69 device_load, of which 40 have lsl 2, 1 has lsl 1 and 28 have none.
  - Apple m208: 72 loads, 65 with lsl 2.
- **What still holds.** EXP3023's M2 result (+0.094 ms for a separate dependent shift in front of 30 of Apple's loads) prices that op in Apple's code.
- **What does not carry over.** It is not the size of the same defect in ours: our k48 has 6 pure-shift sites of that form, 1 of them in the loop.
- **Static estimate of the fix.** The address-fusing fix (fold `amul(ishl(x,b),c)` in our D3D lowering, optional peel) removes 6-19 address ops in k48, a static estimate of 0.02-0.06 ms.
- **Larger static difference, still to be priced.** The loop has 38 register-to-register movs in ours vs 4 in Apple's, plus Apple's shared 64-bit row base in GPRs. Diagnosis evidence is in the GPU-line scratchpad m2diag/.

## Where the two candidate compiler items are decided today (architect item 3; note only, for use if M5 or M6 comes out OWNS)
Source: upstream Mesa 9aa1215 at `.local/reference/mesa/src/asahi/compiler`. Our projection touches only scheduling (agx_compile.c, agx_compiler.h, agx_pressure_schedule.c).

**M5: in-loop register moves (ours 38, Apple 4).**
- **Phi webs.** `agx_ra` builds phi webs with union-find (`agx_register_allocate.c:1430-1444`).
- **Allocation is greedy.** `pick_regs` tries to give a phi source the register of its phi: `try_coalesce_with`, then the already-assigned loop phi register (`:980-997`).
- **When that fails, RA inserts copies.** The register is taken by a value still live, which is likely at 127 GPRs (I). The copies are:
  - `agx_emit_move_before_phi` (`:556-600`);
  - predecessor-end parallel copies joined by a new phi (`:690-724`);
  - both lowered to movs/swaps by `agx_lower_parallel_copy.c`.
- **No coalescing pass.** There is no separate pre-RA coalescing pass. The decision is the greedy assignment order plus register pressure.
- **Fix sites, in order of locality:**
  - (a) Priority to phi webs on address chains inside `pick_regs`: reserve the web's register when the loop header is entered.
  - (b) Lower pressure ahead of RA so the greedy coalescing succeeds, in our projected `agx_pressure_schedule.c`.
  - (c) A pre-RA web-based coalescer: larger, upstream-shaped.
- **Measure first.** The xor swaps seen in the fold+peel builds come from the same parallel-copy lowering.

**M6: a shared 64-bit row base vs uniform base + per-load add.**
- **The base.** It is a `load_preamble` uniform, hoisted by `agx_nir_opt_preamble` (`agx_compile.c:2983`).
- **The per-load add.** Each load keeps `iadd(row, k)` as its 32-bit index. The k differ per load, so CSE cannot merge them: NIR `nir_opt_cse` (`agx_compile.c:2798`, `:3019`, `:3042`) and backend `agx_opt_cse` (`:3379`).
- **Apple's form already exists in Mesa, 64-bit only.** `fuse_lea` has it as `A + (#b + c)·2^s -> ulea(ulea(a, c, s), b, s)` (`agx_nir_algebraic.py`, 64-bit block at lines 239-265, rule at 244). That gives one shared 64-bit base `ulea(a, c, s)` and an immediate index b per load.
- **Why our offsets miss it.** They reach the pass as 32-bit `u2u64(iadd(#K, amul(c, d)))`, which the relaxed 32-bit rules (268-311) fold into a 32-bit index instead.
- **Work item.** A 32-bit-offset variant of the 244 rule, gated on sharing: the same `c` used by ≥ N loads in one block. The diagnosis's unconditional version (M2_FUSE mode 4) raised GPRs to 143 and occupancy fell to 704. The gate must be part of the rule, and the never-worse corpus gate applies.

## Measured code-owned gap (2026-12-02, measured values only)
- Compute job excess, ours vs macOS: +1.43 ms per frame (C0 +0.55 / C2 +0.49 / C4 +0.32 / C6 +0.07; EXP2978, this note line 107).
- Owned by the code, measured by transplant (Apple's binary in our driver, same DXIL):
  - k48: 0.189 ms (EXP3022, code_share 0.906);
  - traversal: 0.3185 ms per frame over 5 launches (EXP3048, code_share 1.027);
  - total 0.508 ms = 36 % of the 1.43 ms.
- Not yet measured: k49 (configured gap 0.157 ms, TRK49T k49 arms running); C0 = m164 (about 0.23 ms, no transplant yet).

### Update 2026-12-02 (EXP3048 complete: traversal, k49, H1)
| kernel | transplant D ms per frame | experiment | verdict as printed |
|---|---|---|---|
| k48 97efffb3 | 0.189 | EXP3022 | CODE_OWNS (share 0.906 of 0.209) |
| traversal 7aa43c6c (5 launches) | 0.3185 | EXP3048 | CODE_OWNS (share 1.027 of 0.31) |
| k49 6cf11e8a | 0.0858 (CI 0.0854-0.0862) | EXP3048 | MIXED (share 0.546 of 0.157) |
| total | 0.5933 = 41.5 % of 1.43 | | |
- The k49 "MIXED" is an artefact of its gap, not a finding. 0.157 is not like-for-like with the transplant arms:
  - it came from macOS per-dispatch rows set against one of our jobs (R11, 2026-11-10);
  - GPU_CURRENT_STATE.md 2026-11-10T04:30:46Z withdrew it as a piece-mapping error: our job held five dispatches (d49-d53);
  - Apple's per-dispatch rows carry a fixed cost of 0.014-0.016 ms each;
  - the corrected piece excess is 0.045-0.09 ms.
  - The transplant D 0.0858 lies inside that corrected range. The residual 0.157 - 0.0858 = 0.071 ms therefore has no
    like-for-like reference. A like-for-like k49 gap would be ours minus Apple in the same split job on our machine.
    That gap is the transplant D itself; nothing is left over.
- H1 (preamble frequency, EXP3048): dT 0.0004 ms, CI [-0.0007, 0.0017], class NONE.
  - Registered rule (KIT-TRK49 BEFORE, item 3): dT < 0.005 ms = preamble once per dispatch, the expected outcome. HELD.
  - So no part of the k48 residual 0.073 ms comes from preamble placement or frequency. 16 extra preamble loads cost
    < 0.002 ms per dispatch. The residual sits in the main program's per-thread work.
- The earlier static bound "codegen <= ~0.45 ms for the whole excess" (K48W-TWO-BRANCH-PLAN.md) is exceeded by two kernels alone. It was an undercount, as that note's own correction suspected.
- Ceiling: the compiler can recover at most the code-owned sum on our DXIL. Today that is >= 0.508 ms measured, plus whatever k49 and C0 show.

## EXP3057 (KIT-K48MUT4) recorded by its registered rules (2026-12-02)
Data (architect relay; k48-mut.txt 683e217e..., summary 2bc499fb... in EXP3057):
- off1 0.5412, off2 0.5397 ms;
- dT: M2pBF 0.0045, M2pBE 0.0032, M8a 0.0237 (CI 0.0227-0.0247), M8b 0.0051, M9 0.0022, M10 -0.0004, M6 0.0018, M6M9 0.0049,
  M_all4 0.0407 (CI 0.0395-0.0420).
- Host-suite overlap on off1 only (off1 - off2 = 0.0015 ms). NONE values under ~0.005 are unresolved; no class changes.

Rules as registered in BEFORE-K48MUT4.txt:
- CLASSES: M8a and M_all4 CONTRIBUTES (0.02-0.05); every other variant NONE (< 0.02); none OWNS.
- R3 RESIDUAL RULE: explained = M2pBE + M8a + M8b + M10 + M6M9 = 0.0032 + 0.0237 + 0.0051 - 0.0004 + 0.0049 = 0.0365 ms
  < 0.1134. **RESIDUAL**; 0.1525 ms of the 0.189 is unexplained.
- R2 (M6, before data: op-count 0.003 NONE, offset 0.085, depth sum 0.131): M6 = 0.0018 is below OWNS.
  - The depth-sum and offset readings are refuted for the pre-loop chain; the op-count reading holds.
  - Per R2, the residual moves to the loop or to non-address forms.
- M9: 0.0022 ms. Model (b), exec-mask ops cost only their issue (0.006 predicted), holds. Model (a), 3.14 us per dependent op
  (0.110), is refuted. That is the summary's "M9_MODEL issue-only closer".
- M10: -0.0004, NONE; reading (a) 0.000 is consistent.
- M6 x M9: pair 0.0049 vs sum 0.0040. Not below 0.7 x the sum, and the sum is under 0.02, so no double-count finding.
- INTERACTION: M_all4 0.0407 vs M2pBF + M8a + M8b + M10 + M6M9 = 0.0378. Additive within about 8 %.
- M3_SPLIT: M8a + M8b = 0.0288 vs M3 0.0207. The split exceeds M3 by 0.008 ms, at the resolution of the NONE terms.
- CALIBRATION: b = M2pBF - M2pBE = 0.0013, a = (0.0941 - 5b) / 18 = 0.0049 ms.
  - a > 0, so MODEL_FALSIFIED does not fire on a.
  - b's upper bound needs the M2pBF / M2pBE CIs, which the relay does not carry. The b clause stays unresolved.
- Together with the traversal: whole-kernel transplants own the gap (k48 0.189, traversal 0.3185 ms). Our forms put into
  Apple's code return a fifth or less (k48 M_all4 0.041; traversal MT1 + MT2 + SSV < 0.07).

## Concurrency model for the wait price (architect question, 2026-12-02)
- Resident work per core = whole workgroups that fit in the thread count:
  - k48 (97efffb3): workgroup 256x1x1 (receipt BLOCK 0x00400900), 832 threads per core -> 3 workgroups (768 threads) per core;
    with 8 cores, 24 workgroups (6144 threads) run concurrently.
  - Traversal (7aa43c6c): 128x1x1 at 1024 -> 8 per core, 64 concurrent (the model used for MTW1).
  - The kernels differ by workgroup size and tier, not by model.
- k48's dispatch is indirect. MT0 counts 50196 lanes with 50196 trips (one trip each): about 196 workgroups, so 8.2 waves.
  - The "60 waves" figure divided 50196 by 832 for the whole GPU, i.e. one core.
- Per wave, k48's D is 0.189 / 8.2 = 23 us. Spread over +18 extra raw waits, that is 1.28 us per wait. That is three times the
  DRAM latency (EXP2266: 64 / 130 / 417 ns).
  - So even if every staggered wait were a full exposure on the executed path, waits would explain at most
    18 x 417 ns x 8.2 = 0.062 ms, a third of k48's gap; 0.019 ms at the central 130 ns.
  - The serial model cannot own k48. It can at most contribute.

## K48SW registration (2026-12-02, before any run): does a staggered wait cost a full latency?
Kit KIT-K48SW-8729d2a8e (sealed: SHA256SUMS 1d55e2e89b19eb66214a10786b1b74e07a1723e675b36cecee852b136a151121; BEFORE-K48SW.txt
98a8c0d23ec0adb14f4a9a1955fca69352bdb1bf93dc44dc25e964d67c4c4abb; SELFTEST_PASS).
- Package 3016 (AGX-K48MUT-8729d2a8e-signed), the K48MUT4 form.

Variant SW1 = Apple m208 plus our staggering at 15 region-3 sites (k48-SW1.agxr
a7ce2f757f985b5c49f5a204d35b19f4dc13d8a6cb13ed626e4fef7f2ac35c84, build_k48_sw.py --verify; check_mutation2 CHECK PASS,
inserted 15, patched 15, undeclared 0; 120 halfregs, 832 tier).
- Why a slot change is needed: Apple puts each batch on slot 0 and waits once. Only 7 sites in m208 region 3 already have
  loads pending on the other slot, so insertion alone cannot reproduce our form, in which a batch spreads over both slots and
  the second slot is waited later.
- Per site:
  - the batch's last slot-0 load moves to slot 1 (field g only);
  - 'wait 1' goes right before its first reader, after Apple's 'wait 0', with at least one instruction between: a zero-load
    group that waits a load issued with the batch.
- Legality: load, wait and reader lie in one straight-line run with no branch target in between, so every reader sees the
  completed load.

Concurrency: k48 runs 256-thread workgroups at 832 threads per core, i.e. 3 per core and 24 concurrent; 50196 threads gives
8.2 waves.

Prices (dT = SW median - pooled off median):
- remainder model: <= 0.002 ms;
- serial model: 15 x L x 8.2 = 0.008 (64 ns) / 0.016 (130 ns) / 0.051 ms (417 ns), with at most 15 sites on a path.

Reading per arm (SW1, SW1R, the same blob): REMAINDER if the CI high < 0.004; SERIAL if the CI low >= 0.008; else INCONCLUSIVE.
SPLIT if the arms disagree.

Consequence:
- SERIAL: raw exposed waits are the metric, and wait placement / load issue order (agx_insert_waits) is the target.
- REMAINDER: the batch-wait metric stands.
- Even full SERIAL at DRAM latency covers a third of 0.189 ms.
- Traversal-loop mirror: not built yet. It needs the same slot move in m183's loop (+6 per trip) and is offered for the next
  boot.

## Cut series for k48 region 3 (architect order 2026-12-02; offline map and blobs, no run yet)

### Offline check: device loads and stores on both sides (item 4)
Inputs: our standing k48 main (a8260e4297efffb3, production compile, root views 1f,3) and Apple m208 (the k48 transplant main).

| | ours | m208 |
|---|---|---|
| device loads, whole kernel / region 3 | 69 / 65 | 72 / 67 (*) |
| 32-bit words loaded, whole kernel | 192 | 226 |
| masks x / xy / xyz / xyzw | 18 / 2 / 26 / 23 | 7 / 7 / 27 / 31 |
| addressing | base uniform + index register (lsl 2): du0 35, du4 25, du6 4, du8 3, du10 2 | 64-bit record pointer + immediate: r54_r55 30, u4_u5 27, u6_u7 4, u8_u9 3, u10_u11 3, r48_r49 2, r46_r47 2, r11_r12 1 |
| cascade loads (15 stages, 2 loads each) | 30, in pairs, same stage order | 30, xyzw + xyz per stage, same order |
| device stores | 10 (9 xyzw + 1 x), spread over 0x12aa..0x1418 with computation between | 10 (9 xyzw + 1 x), back to back at 0x12b4..0x12fc, 8 B apart |
| device atomics | 3 (add with return, or, add), inside the loop | 3, the same kinds, inside the loop |
| threadgroup loads in region 3 | 8, the same word (u25l) reloaded | 1 |
| threadgroup stores / barriers in region 3 | 0 / 0 | 0 / 0 |

(*) applegpu decodes the load at 0xcc (right after the second barrier) as the variant `device_load.TODO`. Counting it, Apple
has 67 region-3 loads, not 66.

Same on both sides:
- the record fields are loaded in the same order;
- the store count and widths match.

Different:
- Apple loads wider vectors (34 more words in all);
- Apple addresses through a pointer plus an immediate;
- Apple stores back to back;
- we reload the threadgroup word in region 3 eight times where Apple loads it once.

### Structure and cut points
The kernel has three parts:
- the first nest (if r == 2 / else);
- a 15-stage early-out cascade: each stage tests, loads two record fields, computes, and leaves the next test's value;
- a post-cascade part, then the loop that does the 3 atomics and the 10 stores.

The two compilers build the cascade differently:
- Apple nests all 15 stages; a failing lane stays masked to the end.
- We split it into three groups of 5 / 6 / 4 stages. Each else sets the flag r42l = 0, and the next group's `if r42l != 0`
  restores Apple's active set.

At each cut point, the active lanes on both sides are exactly those that passed every test so far.

| cut | where | ours: offset, depth, region-3 loads before, instrs before | m208: offset, depth, loads, instrs |
|---|---|---|---|
| K1 | before stage 1's test (after the first nest and the record loads) | 0x612, 2, 17, 207 | 0x650, 2, 22, 204 |
| K2 | before stage 6's test | 0x846, 2, 27, 292 | 0x88a, 7, 32, 284 |
| K3 | before stage 12's test | 0xad8, 3, 39, 391 | 0xb36, 13, 44, 380 |
| K4 | before the post-cascade guard | 0xc9c, 4, 47, 459 | 0xd38, 14, 52, 451 |
| K5 | loop entry (inside the pre-loop guard) | 0x101a, 7, 56, 591 | 0x101a, 17, 59, 556 |
| K6 | right after the loop exit (control: all work done) | 0x1456, 8, 65, 764 | 0x13c6, 19, 67, 699 |

Region-3 loads per segment, ours / m208:

| segment | loads |
|---|---|
| start..K1 | 17 / 22 |
| K1..K2 | 10 / 10 |
| K2..K3 | 12 / 12 |
| K3..K4 | 8 / 8 |
| K4..K5 | 9 / 7 |
| K5..K6 | 9 / 8 |

### Instrument
A cut blob is the base blob with one sequence inserted before P, which takes P's branch label:
- `wait 0; wait 1;`
- `pop_exec r0l, depth` (split into pieces of at most 3);
- `stop`.

Every invocation that reaches P therefore waits for its loads in flight, ends with the full mask as at the normal end, and
does nothing after P.

Tool: .local/k48-cuts/tools/build_k48_cuts.py. It is fail-closed:
- the op at P, the region-3 load count and the depth must equal the table;
- the tool asserts that region 3 holds no barrier and no threadgroup store.

`--verify` re-decodes each blob and checks that:
- every original instruction is byte-identical except branch offsets;
- every branch lands on its target's image;
- a branch to P lands on the cut.

m208 cuts: all 6 verify OK.

| cut | blob sha256 |
|---|---|
| K1 | 6e282ed3cc83a4fd732d282a9f43d9d3a633364917b888c183d049ee3b80dfb3 |
| K2 | afcc41553e5c9e1f69658f66fa5f70ec4c7bdd16a20731c238ae29c5c21b526b |
| K3 | 67b752315399b1c422729bde6f04fa6873f0e51f8ddb7690c620519d8d707687 |
| K4 | 317ea83367c710d9429256824aa4f61fed54b2a65d06c20fd239ad1ab9bbc1d9 |
| K5 | 1fd6fc7451d3d889084f05694b56a3c181d5b467e92701f6a29cbb17543fe309 |
| K6 | def5785f2cb4d068b8de41b33cf609eeb4a649a4de3a3c4dc61a6985e9ce87fb |

Ours-relocated (host gap 2026-12-02, after EXP3059):
- built with .local/ours-agxr/tools/build_ours_agxr.py, --verify OK, from the production compile of a8260e4297efffb3
  (root views 1f,3, soft-fault loads, no APPLE_AGX_ switches);
- k48-ours.agxr sha256 6eedf78927bc777c91b843dfc8a2e387301be5485f202d66b2c2e93ef8142a8b, loader receipt 00001598 e3203ffb;
- layout: 12-instruction rodata stub (uniforms 50..61), then our 22-instruction preamble, then main at 256 (5272 bytes,
  unchanged); 128 GPRs, 8 preamble GPRs, push 62.
- Correction to the builder's verify: Mesa ends each function with its trap footer (0x0800 halfwords after stop,
  agx_pack.c "Match the blob"). The check now strips that footer before requiring stop.
- The hardware PASS_EXACT gate (ours-relocated vs the standing pipeline) is the first arm of the cut kit after the survival
  arm.

Ours cuts: all 6 points match the table (op, loads, depth), which also confirms that the relocated main is the standing
listing. All verify OK.

| cut | blob sha256 |
|---|---|
| K1 | 2f5777383d60d1eb364dbb10cb49c92f062d37df44df251ec21e15d5d2cc97e7 |
| K2 | 0138f2e1f2b9a2894ca5df5cb951e019e960ed516424885ed6e6248164325822 |
| K3 | de3d5383bb7277c3d8bb7764ca0b5e72c23e1edd7d56fa97776abed468e7cebb |
| K4 | 9c85e58343ffa76b1b2e2799b9027e604e1b44ac9c5b50fd4c56300d24a52b67 |
| K5 | 35d914e14ed90c90c97864d5ae0b33b8a177ffdbcc47e23c556713a23f6da8b4 |
| K6 | f5eba9403fcd9716b8232894575d7c989c6f56ece2faa8baaaa6ceadbbe1e267 |

### Reading, registered before data
Notation:
- Δ_i = median per-dispatch time of ours-cut_i minus median of m208-cut_i (the same launch, interleaved arms);
- Δ_full = ours-relocated minus m208 full;
- r = the base repeat spread, 0.0006..0.0015 ms; the rule uses r = 0.0015;
- segment increments: δ_1 = Δ_K1 (the prefix), δ_i = Δ_Ki - Δ_K(i-1).

Instrument checks (before any shape word):
- on each side |cut_K6 - full| <= r; otherwise INSTRUMENT_FAIL and no shape is read;
- ours-relocated is PASS_EXACT against the standing pipeline, and its time is within r of the standing time.

Shape words:
- NOISE: max_i Δ_Ki - min_i Δ_Ki < 2r. The gap does not accrue inside region 3 at this resolution, or Δ_full itself is
  below it.
- FLAT_THEN_STEP: one segment s has δ_s >= 4r and δ_s >= 0.5 (Δ_K6 - min_i Δ_Ki), and every other |δ_i| < 2r. The step is
  named by its segment.
- LINEAR: no segment holds 0.5 of the rise; every δ_i >= -2r; and a least-squares line of Δ_Ki against our region-3
  instruction count before K_i leaves every residual < 2r.
- Anything else: UNCLASSIFIED, with no claim.

### Risks stated for the BEFORE
- No output gate is possible for K1..K5: they drop the atomics and stores. Instrument correctness rests on:
  - cut_K6 == full within r on both sides;
  - the ours-relocated PASS_EXACT.
- K1..K5 also skip the loop's slot-allocating atomic add and its 10 stores. Downstream passes then read stale data.
  Whether GM survives that is unproven:
  - the first arm is short and runs under the watchdog;
  - a TDR or device removal stops the series.
- Barriers: region 3 contains no threadgroup barrier and no threadgroup store (the tool checks both), so a cut cannot
  deadlock or skip a barrier another lane waits on. Both barriers and all 12 B of threadgroup memory writes come before
  region 3.

### Architect notes on the cut kit (2026-12-02, accepted)
- The words loaded (192 vs 226 with the same field order) and the threadgroup reloads (8 vs 1) are observed differences
  only. Neither gets a price until the cut series shows where the time goes.
- The first hardware use of a cut is also the GM survival test. Arm 1 of the kit is therefore the m208 K1 cut, which leaves
  the most downstream data stale. It runs short, under the watchdog, before any series arm. A TDR or device removal stops
  the kit.

## EXP3059 (KIT-K48SW) recorded by its registered rule (2026-12-02)
Source: architect relay of the bench summary (k48-sw.txt a309ee19..., summary 3da29648..., in the EXP3059 evidence).

Validity: gate PASS_FLOAT, va_match 1.0000, no host suite during the arms.
- The base repeat spread was 0.0024 ms, the widest so far and clean.
- The architect's rm overlapped SW1's first minute. SW1 and SW1R agree to 0.0002 ms.

| arm | median (ms) | dT vs pooled off (ms) | 95 % CI |
|---|---|---|---|
| off1 / off2 | 0.5397 / 0.5421 | - | - |
| SW1 | 0.5610 | 0.0200 | [0.0191, 0.0209] |
| SW1R (the same blob) | 0.5612 | 0.0202 | [0.0192, 0.0212] |

Verdict: SERIAL. Both CI lows are >= 0.008 (registered rule).

Mean dT 0.0201 ms over 15 zero-load waits and 8.2 waves gives 163 ns per wait per wave. That matches the registered serial
model at L = 130 ns (0.016) and exceeds it slightly.

Consequences:
- The remainder assumption is refuted: a wait on a load of a batch already being waited costs about a full latency.
- The batch-wait metric was the wrong one. The tables must be redone on raw wait counts.
- The next step is the per-wait cost check (architect hypothesis: a fixed cost per executed wait, whether or not its load is
  still pending), using the existing data first.

## Per-wait cost check on existing data (architect hypothesis after EXP3059, 2026-12-02; offline)
Hypothesis (architect, to be attacked): a wait costs a fixed amount per executing SIMD group whether or not its load is
pending.

Price units: per executed SIMD-group wait, as a whole-GPU throughput cost. This needs no "one of four SIMD groups"
factor; that factor belongs only to a latency-per-wave view.

### (1) The two direct measurements

| measurement | waits added | executions | price per SIMD-group wait |
|---|---|---|---|
| K48SW (EXP3059), dT 0.0201 ms | 15 staggered (load already issued with its batch) | 15 x 1569 groups (50196 / 32), every group at every site; an upper weight, since the sites sit in cascade stages that fully failed groups skip | <= 0.85 ns, i.e. a lower bound |
| MTW1 pos 2 (EXP3058), 0.0093 ms | 4 right after their load (genuinely pending) | 4 x 4001 (SIMD group 0 of each WG only) | 0.58 ns (0.93 per exposed latency at n = 2.5) |
| MTW1 pos 3, 0.0030 ms | the same | 4 x 2113 | 0.36 ns (0.57 per exposed) |

- In throughput units the two kinds agree within about 2.4x: 0.36-0.93 ns. A wait on a load that should already be complete
  (K48SW) costs as much as one on a load just issued (MTW1). That supports the hypothesis at this level.

### (2) Changes that moved no wait
- MT1 / MT2, M_all4 and SSV added or removed no waits and came out small. That is consistent with the hypothesis, but they
  carry no information about wait cost.

### (3) Raw-wait excess priced at p = 0.85 ns
Counts are from today's fixture compile, cells raw waits / wait groups (wait groups = runs of consecutive waits).

| kernel, region | ours | Apple | executions | prediction | measured |
|---|---|---|---|---|---|
| k48 region 3 | 66 / 60 | 43 / 42 | 1569 groups (upper) | 23 x 1569 x 0.85 = 0.031 ms (groups: 0.024) | code-owned D 0.189 ms |
| k49 region 2 | 71 / 64 | 42 / 41 | k49's launched threads are not in my data | break-even for the whole D 0.0858 at 29 excess: 3480 groups = 111k threads | 0.0858 |
| traversal region 1 | 22 / 20 | 13 / 13 | 6369 WGs per frame x 1 group | 9 x 6369 x 0.85 = 0.049 ms (groups: 0.038) | MTW1 calibrates its own price here |
| traversal loop, per trip | 28 / 22 | 16 / 16 | >= 1,727,266 lane-trips / 32 = 53,977 group-trips (more with divergence) | >= 12 x 53977 x 0.85 = 0.55 ms (groups: 0.28) | fit's per-trip term b x lane-trips = 0.053 ns x 1.727M = 0.092 ms |

How the single price fits:
- It undershoots k48: waits are at most 16 % of 0.189 ms.
- It overshoots the traversal loop by >= 6x on raw waits (>= 3x on groups) at the minimum weight. Divergence only raises the
  weight, so it makes the overshoot worse.
- So the per-wait cost is not fixed. It depends on how much other work can hide it:
  - the loop runs 32 SIMD groups per core in scattered phases;
  - k48 runs 26 groups per core in near-lockstep phases (H).

Counter-evidence on k48 itself, EXP2315:
- SS1 (`APPLE_AGX_WAIT_SINGLE_SLOT=1`) took the same k48 form (fixture counts then 70 / 43, identical to today's) from 64 to
  43 wait groups.
- It measured 0.871 -> 0.866 ms per dispatch, i.e. -0.005 ms, against 21 x 1569 x 0.85 = 0.028 ms predicted: a 5.6x
  overshoot.
- Either the fixed cost is wrong, or SS1's merging cancels it. On one slot, a wait also covers loads issued after the batch
  it serves.
- K48SW (+1 wait per site, +0.020) and SS1 (-21 groups, -0.005) are asymmetric by about 6x per wait.

### (4) What the sources say a wait does
- applegpu: `wait_for_loads()`, with "TODO: queue loads" in its executor. No timing statement.
- Mesa agx_insert_waits.c:
  - the slot choice is "first slot with nr_pending == 0", so a batch spreads over both slots;
  - the local pass drains every slot at each non-exit block end ("This should be optimized");
  - no statement of a wait's cost.
- No m1n1 or Asahi experiment on wait cost was found.
- Whether a wait blocks until its slot is ready or yields / reschedules is UNKNOWN from primary sources. The Metal oracle
  shows only Apple's practice: a batch on slot 0, waited once, and the other slot for a second batch in flight (7 such sites
  in m208 region 3).

### Fix design (class O, deterministic offline)
The "one slot per batch, one wait per batch" form already exists as SS1, and W1 removes the block-end drains. Today's counts:

| | k48 region 3 | k49 region 2 | traversal region 1 | traversal loop |
|---|---|---|---|---|
| default | 66 / 60 | 71 / 64 | 22 / 20 | 28 / 22 |
| SS1 | 39 / 39 | 52 / 52 | 16 / 16 | 20 / 20 |
| W1 | 60 / 57 | 65 / 61 | 19 / 18 | 25 / 21 |
| SS1 + W1 | 36 / 36 | 49 / 49 | 15 / 15 | 19 / 19 |
| Apple | 43 / 42 | 42 / 41 | 13 / 13 | 16 / 16 |

- SS1 + W1 puts k48 below Apple. k49 stays 7 above, and the loop 3 above.
- What SS1 does not reproduce: Apple's second slot for a batch issued while the previous one is still pending. On one slot,
  that wait merges the two.
- Two-slot batch policy, if needed (not implemented):
  - each load gets its first-reader index (deadline) in the block;
  - a load joins the open slot when its deadline is not before that slot's earliest pending deadline (one wait covers both
    without stalling the earlier reader on a later load);
  - otherwise it takes the other slot;
  - hazard, barrier and overflow rules are unchanged.

### Smallest discriminating measurement
Blobs (ours-as-AGXR, --verify OK, the same instrument as the cut series):
- k48 ours: 6eedf789... (loader 00001598 e3203ffb);
- k48 ours SS1: 0ccd3184011f0db183967cce8a5c7d63332aa716aebc84db023daf8987cad161 (loader 00001562 9ec65071);
- k48 ours SS1+W1: 82fe071014033570bd8892df744b2315ee5e63553da77f4ac9bdc6b921be11ea (loader 0000155e 03055f37).

Readings per arm (dT = SS1 median - ours median):
- FIXED: dT <= -0.020 (fixed cost, 21 groups x 1569 x 0.85 ns = -0.028);
- MERGE_CANCELS: |dT| < 0.006, reproducing EXP2315;
- INCONCLUSIVE otherwise.

At the 0.0024 repeat spread this separates the two readings, which EXP2315's scene-aligned method could not do at this
size. Arms of ours vs SS1 also give the per-wait sign on k48 directly.

## KIT-K48CUT registration notes (2026-12-02)
Kit: .local/experiments/KIT-K48CUT-8729d2a8e, preregistration BEFORE-K48CUT.txt. Two boots by cut index:
- A: instrument gate, survival arm (m208 K1, FAST), bases, K1..K3, bases;
- B: instrument gate, bases, K4..K6, bases, then the SS1 / SS1+W1 gates and arms and a closing ours-full arm.
Within a boot the side order alternates by cut index. Delta_Ki is a within-boot difference, so boot offsets cancel.

Deviation from "PASS_EXACT only" for the instrument gate, stated before the run:
- k48 appends its items through an atomic counter, so two runs of the same code differ in append order.
- agx_k48_gate.py PASS_SORTED is the bit-identical-up-to-order verdict: every byte outside the appended ranges equal, and
  the same (slot, record) multiset.
- Every prior k48 gate (Apple vs ours) was PASS_FLOAT; none was PASS_EXACT.
- So the gate accepts PASS_EXACT or PASS_SORTED. PASS_FLOAT or worse is INSTRUMENT_FAIL.

What the wait arms close (architect question):
- SS1+W1 gives our k48 36 raw waits against Apple's 43, and our traversal loop 19 against 16. With it we would wait less
  than Apple on k48.
- If the SS1 arm reads MERGE_CANCELS again (|dT| < 0.006 ms, as EXP2315), wait count is not a lever on k48 at all, and
  both wait switches stay off (APPLE_AGX_WAIT_SINGLE_SLOT, APPLE_AGX_WAIT_GLOBAL).
- If it reads FIXED (dT <= -0.020 ms), SS1 / SS1+W1 become a compiler candidate for an acceptance kit.
- The topic closes either way.

SPEC1 keep rule: moved from batch-waits to raw waits (every wait instruction of the main part). EXP3059 refuted the
batch-wait metric. There is no SPEC1 arm in this kit; its test expectations are recomputed with the next host build.
