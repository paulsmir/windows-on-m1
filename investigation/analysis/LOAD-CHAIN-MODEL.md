# Load-address chains: ours vs Apple for k48, traversal, k49 (GPU line, 2026-12-02, offline)

Evidence labels: R = read in a binary / source, M = measured in a named experiment, H = hypothesis.
Tool: `tools/agx_load_chain.py` (test `tests/test_agx_load_chain.py`).

## Method
- **Our binaries (R).** The production compile of each GM kernel: `agx_shader_cost.py`'s fixture, `--production`, the GM root-view masks, soft-fault loads, address fold off (= standing 3022). The output was re-disassembled with applegpu (`mesa-to-applegpu`), so ours and Apple's are parsed by one disassembler. Sizes: k48 a8260e4297efffb3 801 instrs (binary fnv a504c537 = the guest's receipt), traversal 97ae4b027aa43c6c 1118, k49 6cf11e8ab1db88bf 810.
- **Apple's binaries (R).** The metal-oracle listings m208 (k48), m183 (traversal), m207 (k49). Main program only: the preamble runs once per workgroup and is not modelled.
- **Per device_load.**
  - Chain depth = the longest path of dependent operations from a loaded value (device or threadgroup load) to this load's base or index.
  - Sites = the distinct operations on such paths.
  - Loop = backward branch range. One loop per kernel on each side. The in-loop load counts match K48-CODE-OWNS-PLAN.md section 5 (k48 9/8, traversal 21/18, k49 11/8), which validates the loop and load parsing.
- **Price (M).** EXP3023 M2 added one dependent operation on 30 of Apple's k48 load-address paths: +0.094 ms per dispatch, so 3.13 µs per unit.
- **Limits.**
  - Static: a loop body is counted once, so loop trips are not weighted.
  - Latency hiding makes the price per unit non-constant (H).

## Results (R)

| | loads | chain sum | depth histogram | sites | constant-offset iadd on paths | in-loop chain sum |
|---|---|---|---|---|---|---|
| k48 ours | 69 | 166 | 1:14 2:14 3:36 4:4 | 82 | 52 | 26 |
| k48 Apple | 71 | 118 | 0:1 1:23 2:42 3:1 4:2 | 73 | 25 | 20 |
| traversal ours | 54 | 87 | | 65 | 25 | 39 |
| traversal Apple | 51 | 110 | | 59 | 23 | 28 |
| k49 ours | 71 | 151 | | 81 | 49 | 27 |
| k49 Apple | 70 | 162 | | 78 | 25 | 23 |

- **The dominant difference is a constant-offset add in front of the load.**
  - Form: `iadd rX, <imm>, rY`, e.g. k48 0xf8 `iadd r10, 193, r3.sx` after `imadd r3, r1l, 228` after `mov r1l, r6h`.
  - Ours carries about twice Apple's count in k48 (+27) and k49 (+24); the traversal is at parity (+2).
  - In k48 it moves 35 loads from depth 2 to depth 3.
  - Apple's sites carry 17 movs, where ours carry 1: its form differs, not only its count.

## Predictions (to be tested by the reports, not fitted to them)

**k48: gap 0.189 ms (EXP3022), decomposed by EXP3023.**
- Measured decomposition: M2 address form 0.094, M3 hints 0.021, residual 0.073.
- Chain-sum excess +48 × 3.13 µs = 0.150 ms, against the chain-type share 0.189 − 0.021 = 0.168 (89 %).
- The excess constant-offset sites, +27 × 3.13 µs = 0.085 ms, have the order of magnitude of the unexplained 0.073 ms. **The model reproduces the residual (H, from the price of M2).**
- No KIT-K48MUT3R variant reintroduces the constant-offset form.
  - Prediction: its sum (M2pBF … M10), M9 excepted, leaves about 0.07–0.09 ms unexplained again.
  - M9 (35 serial ops before the loop) may overlap part of it. If M9 comes out OWNS at about 0.11 ms with M_all3 near 0.19 ms, the overlap is the explanation and the offset form is smaller than predicted.

**k49: gap 0.157 ms (TRK49 config). The two metrics disagree, and TRK49T discriminates.**
- Constant-offset excess +24 predicts transplant D ≈ +0.075 ms.
- The chain-sum excess is −11, which predicts D ≈ −0.03 ms.
- A measured D near +0.07 means the offset count is the causal quantity; near 0 or negative means it is the depth sum.

**Traversal: 5 launches per frame.**
- Constant-offset parity; chain sum ours −23 overall, +11 inside the loop.
- Static prediction per launch: 3.13 µs × (11·N − 34), with N = loop trips per thread; break-even N ≈ 3.
- So the per-class transplant D should be small (|D| ≲ 0.03 ms per launch) unless the loop runs more than ~3 trips. A large positive D would falsify the chain model for the traversal and point at another cost (M5-type in-loop register moves, or scheduling).

## Ranking
Only these three kernels (plus C0 = m164) have a verified Apple twin. A ranking over all GM kernels by excess × dispatches needs each kernel paired by op signature first (metal-oracle method). That is the next step if the k49 / k48 reports confirm the offset metric. Until then the ranking is k48 > k49 > traversal by excess constant-offset sites per frame (27 / 24 / ≈0).

## Compiler item if confirmed (not started)
- What it is: fold a constant offset into the load base.
  - For a uniform base (root descriptor / CB), compute base + offset·4 once in the preamble (a uniform pair).
  - Otherwise keep the add.
- The cost is uniform registers. It lives next to `agx_nir_lower_address` in the projection.
- Apple's 25 remaining offset adds show it is not universal: it is a selection, which the same never-worse rule as M2's fold would govern.

## Correction 2026-12-02 (same day, before any data): the constant-offset count is a form, not extra work (k48)
- Ops on load-address paths by region, ours / Apple (R, same tool):
  - before the loop: 58 / 57. Ours = 48 imm-add + 9 reg-add + 1 mov; Apple = 21 imm-add + 19 reg-add + 17 mov.
  - in the loop: 16 / 13.
- Our extra imm-adds are the per-stage `iadd rT, k, r36` of the 16-stage early-exit chain (0x4f8..0xccc). Apple re-forms its row base at every stage with `iadd r55, r47, u1 ; mov r54, r46`: two ops per stage, as ours (.local/k48-mutations2/REPORT.md, premise correction 2).
- The "+27 offset sites -> 0.085 ms" prediction above is therefore withdrawn as a count of extra work; it stays registered as the offset reading of the test below.
- What remains is the depth-sum reading: +48 units, +42 of them before the loop (0.131 ms). Equal op count, longer serial paths from the loaded row in our form (H).
- The test is the existing mutation M6 (our base form at the 32 pre-loop loads of Apple's k48; k48-M6.agxr ff25f5c5..., CHECK PASS, M6_ADDR_EQ PASS, ABI_EQUALITY PASS, 128 GPRs, 832-thread tier). Three registered readings:
  - op count: 0.003 ms (NONE);
  - offset count: 0.085 ms;
  - pre-loop depth sum: 0.131 ms.
- k49 shows the same split (49 / 25 imm-adds with 17 movs on Apple's side), so its offset reading is weakened the same way; its TRK49T transplant D still decides between the readings.

## Test 1: the traversal (EXP3048 TRK49T, validated; architect 2026-12-02)
Measured per launch class (M, verbatim):

| pos | off (ms) | on (ms) | D (ms) | off/on | D/off |
|---|---|---|---|---|---|
| 0 | 0.0259 | 0.0198 | 0.0061 | 1.308 | 0.236 |
| 1 | 0.0831 | 0.0667 | 0.0165 | 1.246 | 0.197 |
| 2 | 1.0807 | 0.8755 | 0.2052 | 1.234 | 0.190 |
| 3 | 0.2995 | 0.2088 | 0.0907 | 1.434 | 0.303 |
| 4 | 0.0008 | 0.0008 | 0 | - | - |

D_frame 0.3185 ms, code_share 1.027.

**The registered prediction failed in its absolute form.**
- I predicted |D| ≲ 0.03 ms per launch "unless the loop runs more than ~3 trips". D at pos 2 is 0.205 ms.
- With the k48 price (3.13 µs per unit per dispatch), the per-launch formula 3.13 × (11·N − 34) needs N ≈ 9.1 trips at pos 2, 5.7 at pos 3, 3.6 at pos 1 and 3.3 at pos 0.
- The receipts carry no per-thread trip count, so N cannot be checked directly.
- More importantly, the k48 price is per dispatch of one kernel of fixed size. It does not transfer to a kernel whose work per launch varies 40× between positions. So the absolute form was not a valid prediction for this kernel. That is a model defect: the price must be per executed unit (threads × trips), not per dispatch.

**The relative form holds.** The cost scales with the work: D/off is 0.19–0.30 at every non-empty position, while the work spans 0.026 to 1.08 ms. So the per-trip ratio of the loop body predicts off/on. Loop body only, ours / Apple (R, same tool):

| quantity | ours | Apple | ratio | measured off/on it matches |
|---|---|---|---|---|
| instructions | 561 | 602 | 0.93 | none: it predicts ours faster, so it is refuted as the cost |
| ALU | 331 | 395 | | |
| waits | 28 | 16 | 1.75 | |
| device loads | 21 | 17 | 1.24 | pos 2 (1.234), which carries 64 % of D |
| chain sum | 39 | 28 | 1.39 | pos 3 (1.434) and pos 0 (1.31) |

- Reading: our traversal loop runs about as long as the load-address path says (load count or summed chain depth), not as long as its instruction count says. This is the second kernel where the address path, not the instruction count, owns the gap (H, from two quantities that both fit within the spread).
- Next discriminator: a mutation that moves Apple's loop to our load count without changing its depth, and one that changes only the depth. That is the traversal set.

## Traversal site map, first pass (R; input to the MT mutation set; not yet a per-site correspondence)
Device loads in the loop body, our production compile against Apple m183 (tool listing; d = chain depth):
- **Adjacent words loaded separately (MT1 form).**
  - Ours issues single-word `x` loads where Apple issues one vector load:
    - ours 0x1722 / 0x1732 / 0x1742 (x, x, x, d2–d3) against Apple 0x1708 / 0x1710 (xyz, xyz, d2);
    - ours 0x17dc / 0x17ec (x, x, d3).
  - Ours has 21 device loads in the loop, Apple 18.
- **Apple's row base in a GPR pair with an immediate index (MT2 form).**
  - Apple: 0x14ac / 0x14b4 `r9_r10, 49 / 50` (d2) and 0x1758 `r13_r14, 48` (d1). The address is a base pair plus a constant: no index chain per load.
  - Ours at the matching places uses a uniform base with a computed index: 0x1644 / 0x1654 `u0_u1, r14 / r13` (d2), and several `u6_u7, rN` loads at d3.
  - This is the inverse of k48's M6 form: there Apple used a GPR base and ours a uniform base plus iadd index. Here Apple keeps the GPR pair and saves the per-load index op.
- Still to map: which of our d3 loads correspond to which of Apple's d1 vector loads, the CB reads indexed from threadgroup memory (MT3), and the bounds-check form (MT4). After that come the prices per variant, registered before any run.

## MT price registration rule (architect 2026-12-02; prices filled in from the site map BEFORE any run)
- Each MT variant (Apple m183 with one of our forms) gets two registered predictions, as off/on ratios per launch class at
  pos 2 and pos 3 (variant time / Apple time):
  - the LOAD-COUNT reading: ratio = (Apple loop device loads + loads the variant adds) / Apple loop device loads;
  - the DEPTH reading: ratio = (Apple loop chain sum + depth the variant adds) / Apple loop chain sum.
- Verdict per variant and class:
  - LOAD_COUNT if the measured ratio's CI contains the load-count prediction and not the depth one;
  - DEPTH in the mirror case;
  - MIXED if it lies between the two and its CI contains neither (no win for either reading);
  - NEITHER if it lies outside both;
  - TIED if the CI contains both (the variant cannot discriminate; this should not happen for MT1 vs MT2 by construction).
- MT1 (adjacent words split: +loads, depth unchanged) and MT2 (deeper chains, load count unchanged) are built so that the two
  readings predict different ratios; that is the discriminator.

## Correction 2026-12-02 (form map, before any MT run): Apple's traversal loop has 18 device loads, not 17
- `agx_load_chain.py forms` (R, test `Forms.test_real_traversal_counts`) on the oracle listing m183_e5c40.s: 18 device loads in
  the loop 0xd3a..0x1cd2, the same count as the Method line above (K48-CODE-OWNS-PLAN section 5: traversal 21/18). The Test-1
  table's "device loads 21 | 17 | 1.24" used 17; that row is wrong.
- Corrected load-count ratio 21 / 18 = 1.167. It lies below every measured off/on (pos 0 1.308, pos 1 1.246, pos 2 1.234,
  pos 3 1.434), so "the load count matches pos 2" is WITHDRAWN. The chain-sum ratio 39 / 28 = 1.39 is unchanged (pos 3, pos 0).
- Form map, loop body (R):

  | | loads | words loaded | single-word loads | GPR-pair base + immediate index | depth sum |
  |---|---|---|---|---|---|
  | ours | 21 | 52 | 9 | 0 | 39 |
  | Apple | 18 | 61 | 0 | 3 | 28 |

  Apple loads more words (61 vs 52) in fewer loads: ours splits words (MT1 form) and never uses Apple's base-pair + constant
  index (MT2 form: 0x14ac / 0x14b4 / 0x1758 in the oracle listing, = 0x13ac / 0x13b4 / 0x1658 in the main-only numbering of the blob
  builders, where the loop head is 0xc3a).
- Consequence for the MT price registration: the LOAD-COUNT reading uses Apple's 18 as the base (MT1 adding k single-word
  loads predicts (18 + k) / 18), and words loaded is a third reading (it predicts the opposite sign: Apple loads more words).

## MT price registration, first part (2026-12-02, before any MT build or run; static, loop body once; ratio = variant / Apple)
Base (R, forms map, m183 loop): 18 device loads, chain sum 28, 61 words. Registered per class pos 2 and pos 3 alike (the static
model has no per-position term; the verdict tool reads each class against the same pair):

| variant | construction (Apple m183 + one of our forms) | load-count reading | depth reading |
|---|---|---|---|
| MT1 adjacent words split | the two xyz loads 0x1708 / 0x1710 (depth 2) become three single-word loads each, as ours at 0x1722..0x1742: word 0 keeps the index (lsl 2, depth 2); words 1, 2 use `iadd r51, k, rIdx, lsl 2` (depth 3) | (18 + 4) / 18 = 1.2222 | (28 + 2 x (2 + 3 + 3 - 2)) / 28 = (28 + 12) / 28 = 1.4286 |
| MT2 deeper chains | one dependent op (`iadd r51, rIdx, 0`, index taken from r51) on the 11 register-index loads with a load-derived index 0x0d64 0x0d6c 0x1698 0x16d0 0x1708 0x1710 0x1760 0x17a4 0x17ec 0x17f4 0x17fc (ours' loop excess is +11) | 18 / 18 = 1.0000 | (28 + 11) / 28 = 1.3929 |

- Why MT2 is not "our form at Apple's GPR-pair sites" (R): Apple forms the row base once, `imadd r13_r14, r18, u30l, u0 ;
  iadd r10, r14, u1 ; mov r9, r13` (oracle 0x1496..0x14a6), and loads [r9_r10, 49] / [r9_r10, 50] at depth 2; our form there
  (uniform base u0_u1 + computed index, ours 0x1644 / 0x1654) is also depth 2. The difference at those sites is the number of
  index operations (one shared pair formation vs one index op per load), not depth. That is an op-count form, registered with
  MT3 / MT4 once the remaining sites are mapped.
- MT1 vs MT2 discriminate by construction: MT2 is 1.00 under the load reading and 1.39 under the depth reading; MT1 is
  1.22 / 1.43. If MT2 measures near 1.0 the load count owns the traversal gap; near 1.39 the depth does.
- Free registers: only r51 (Apple's main uses r0..r50; 104 halfregs = the 1024-thread tier). Both variants need one temporary
  at a time; r51 is reused (a device_load reads its index at issue).
- MT3 (CB reads indexed from threadgroup memory) and MT4 (bounds-check form) are not registered: their sites are not mapped yet.
- Measured base for the comparison: the MT0 trip counts convert these per-trip ratios into per-executed-unit prices; the
  ratios themselves need no trip count.

## Test 2: k49 (EXP3048 TRK49T, validated; architect 2026-12-02). Recorded against the rule written before data
Measured (M, verbatim): K48_LAUNCH_CLASS pos 0 off 0.2617 on 0.1759 D 0.0858 CI [0.0854, 0.0862]; K48_LAUNCH_VERDICT MIXED
D_frame 0.0858 ms code_share 0.546 (gap 0.157). Armcheck passed in all four arms, va_match 1.0000, drops 0, overflow 0.
Registered (section "Predictions", before data): offset reading D ~ +0.075 ms; depth-sum reading D ~ -0.03 ms; rule "a measured D
near +0.07 means the offset count is the causal quantity; near 0 or negative means it is the depth sum". No numeric tolerance
was registered.
- By that rule: D = +0.0858 is "near +0.07", not "near 0 or negative". The depth-sum reading's prediction (-0.03) is REJECTED
  (opposite sign, CI 0.0854-0.0862). The offset reading's direction and order HELD; its value (0.075) lies outside the
  measured CI (measured 14 % higher). With no tolerance written, "held within tolerance" is not claimed.
- Registered caveat, also before data (Correction section above): the offset count is a form, not extra work in k48, and k49's
  offset reading "is weakened the same way". This result does not lift that caveat; it rejects the depth-sum reading for k49.
- The configured gap 0.157 is not a like-for-like figure (see K48-CODE-OWNS-PLAN.md, measured code-owned gap): code_share
  0.546 and the "MIXED residual 0.071 ms" are not findings.

## MT1 / MT2 blobs built (2026-12-02, offline; .local only, Apple bytes)
Builder `.local/traversal-transplant/tools/build_traversal_mt.py` (sha256 624d173b...), from the m183 transplant blob, every
instruction assembled from text. The assembler reproduces each of Apple's 11 affected loads byte for byte.
| variant | blob sha256 | loop loads / words / single-word / depth sum (R, forms map) | checker | ABI |
|---|---|---|---|---|
| MT1 | 02e7629e2ddf15e4a3bc1d897f1c6dbab4779dfdedc18ab30380b9fedeb7c899 | 22 / 61 / 6 / 40 (registered 22 / 40) | CHECK PASS, 10 replaced, 0 undeclared | PASS 26 rows |
| MT2 | 525edc6975767b85c59622ec439b101cdba130fc0c16ae6fde4ce5888cb59659 | 18 / 61 / 0 / 39 (registered 18 / 39) | CHECK PASS, 22 replaced, 0 undeclared | PASS 26 rows |
- Both have 104 halfregs (r51 is the only added register): the 1024-thread tier, the same as the transplant.
- No hazard is added:
  - MT1's extra index ops read r9 / r11 at the place where Apple's own load read them, after the same wait.
  - MT2's 0x0c6c load overwrites its own index register r5. With r51 as the index this is unchanged in effect.
- Not done yet:
  - a gate (the traversal output gate must pass each variant before any timing);
  - the kit (MT series: Apple base arms + MT1 + MT2 per launch class, agx_k48_timing.py --per-launch --variant --prices
    from gpu/trav-gate 981c5dc7f, prices = the registration above).

## Address note 2026-12-02T16:24Z (before any MT run; architect asked; the ratios do not move)
- The registration ("MT price registration, first part") gives addresses in the oracle listing's numbering
  (.local/metal-oracle/m183_e5c40.s, main program at +0x100):
  - MT1 loads 0x1708 / 0x1710;
  - MT2 loads 0x0d64 0x0d6c 0x1698 0x16d0 0x1708 0x1710 0x1760 0x17a4 0x17ec 0x17f4 0x17fc.
- The blob section and the builder use the main-only numbering of the transplant blob (oracle minus 0x100): 0x1608 / 0x1610,
  0x0c64 ... 0x16fc.
- Both name the same instructions. Checked: the builder's 11 sites decode to the same text and bytes as the oracle lines
  0x100 higher.
- Neither registered text was wrong; only the numbering differed and was not stated.

## MT0 counts and the per-lane / per-trip split (2026-12-02T16:37Z, offline; MT0 = EXP3051, D = EXP3048; MT1/MT2 registrations unchanged)
Counts (M, EXP3051, all gates PASS):
- lanes entering / lane-trips: pos 0 2048 / 6682; pos 1 30592 / 96170; pos 2 512128 / 1304494; pos 3 270464 / 319920; pos 4 0;
  k48 50196 / 50196.
- pos 0 is a direct 16x1x1 launch, and its 2048 lanes = 16 x 128, so every launched thread entered the loop. The other classes
  are indirect; their launched-thread count is not in the dump, so threads that never enter cannot be counted. Any such threads
  fall into the per-launch and per-lane terms below.
Fit (H, model D = c + a x lanes + b x lane-trips, coefficients equal for every class):
- least squares over pos 0-3 (4 points, 3 parameters, 1 degree of freedom): c = 4.4 us per launch, a = 0.256 ns per lane,
  b = 0.053 ns per trip. Residuals <= 0.001 ms.
- the a / b split rests on pos 2 against pos 3 (2.55 against 1.18 trips per lane). Over the measured CIs of D at those two
  classes: a 0.267-0.290 ns per lane, b 0.041-0.056 ns per trip.
- per-lane share of D: 0.65-0.74 at pos 2, 0.80-0.86 at pos 3; per-trip share 0.26-0.35 and 0.14-0.20.
- What it cannot support:
  - a per-lane term absorbs everything that scales with entering lanes: pre-loop code, the loop's first-trip setup, per-thread
    memory effects;
  - it cannot tell code from data, since the classes traverse different data;
  - one spare degree of freedom does not test the linear model; it only fits it.
  - A records-appended regressor instead of lanes fails: negative coefficient, pos 1 off by 65 %.
- Consequence (H): the loop body carries about a third of the traversal gap at pos 2 and a fifth at pos 3. MT1 / MT2 change
  only in-loop loads, so their whole-launch ratios are expected well below the registered loop-body prices. A reading of
  NEITHER near 1.0 would confirm this fit, not refute the loads-versus-depth question. The registrations stay as written.
Per-lane code, ours / Apple (R, same tool; pre-loop = kernel entry to the loop head; post-loop = 2 instructions on both sides):
- instructions 555 / 470;
- device loads 33 / 33;
- chain sum 48 / 82 (ours is shallower);
- waits 26 / 16;
- threadgroup-memory ops 104 / 37 (stores 79 / 27, loads 25 / 10), almost all inside if-blocks (ours 102 of 104, Apple 35 of
  37: thread-0 or index-limited sections), so how many each lane executes is not static.
- The load-chain model does not explain the per-lane part: ours is shallower there and still slower. The candidates are
  waits (+10) and threadgroup traffic (+67 ops), whose per-lane execution count is unknown.
k48 against the traversal (H):
- k48 runs 1 trip per lane: 0.189 ms / 50196 lanes = 3.77 ns per lane, with a chain-sum excess of +48 units per thread.
- The traversal's per-lane part costs about 0.27 ns per lane with a pre-loop chain-sum excess of -34.
- One price per depth unit cannot cover both: the traversal pays per lane with fewer depth units. Refuted for the per-lane part.
MT5 (our pre-loop form in Apple's kernel) cannot be registered from this pass:
- the pre-loop is not one local form; it needs a site map of our 79 / 25 threadgroup ops against Apple's 27 / 10 and of the
  10 extra waits, inside their guards.

## Fit prediction for KIT-MT12, registered 2026-12-02T16:46Z (before data; the MT1 / MT2 loop-body registrations above are unchanged)
Model (H): the fit's per-trip term b is the cost of OUR loop excess over Apple per lane-trip. That excess is +3 loads and +11
depth units per trip. Put into Apple's kernel, a variant adds:
- load reading: (added loads / 3) x b x lane-trips;
- depth reading: (added depth / 11) x b x lane-trips.
The whole-launch ratio is 1 + added / Apple's on-arm median (EXP3048: pos 2 0.8755 ms, pos 3 0.2088 ms). Lane-trips from
EXP3051: pos 2 1304494, pos 3 319920. b = 0.053 ns (range over the CIs 0.041-0.056):
| variant | added per trip | pos 2 load / depth reading | pos 3 load / depth reading |
|---|---|---|---|
| MT1 | +4 loads, +12 depth | 1.105 (1.081-1.111) / 1.086 (1.067-1.091) | 1.108 (1.084-1.114) / 1.089 (1.069-1.094) |
| MT2 | 0 loads, +11 depth | 1.000 / 1.079 (1.061-1.083) | 1.000 / 1.081 (1.063-1.086) |
Registered readings (a number for "near 1.0"):
- FIT_HOLDS: at both classes MT1 lies in [1.04, 1.16] and MT2 in [1.00, 1.12]. These bands are the b range widened by +-0.03
  for the model.
  - Inside that, MT2 <= 1.03 favours the load reading of the in-loop part; MT2 in [1.05, 1.12] favours the depth reading.
- FIT_REFUTED (the loop body owns more than the fit allows): MT1 >= 1.20 or MT2 >= 1.20 at either class, which is the
  neighbourhood of the loop-body prices 1.22 / 1.39 / 1.43.
- Between the bands: MIXED. The series tool's own LOAD_COUNT / DEPTH / ... readings against the loop-body prices stay the
  registered verdict; this block is the fit's test.

## Per-lane part: source attribution, first pass (2026-12-02T16:49Z, offline)
Sources:
- ours: the production NIR of 7aa43c6c (.local/traversal-transplant/trav.dump, final NIR, workgroup 128x1x1, shared_size 548)
  and the binary listing;
- Apple: AIR lib169.ll (compute_main -> ShaderMain body, 984 lines, first loop at line 609) and the m183 listing.
1. What our 104 pre-loop threadgroup ops are (R). The NIR has exactly 104 shared ops before the loop, the same count as the
   binary:
   - 79 store_shared, all wrmask=x: one word each;
   - 25 load_shared.
   - Apple stores 76 words in 27 instructions (12 xyzw, 6 xyz, 1 xy, 8 x) and loads with 10.
   - The data volume is the same (79 / 76 words). Ours is scalarized.
   - Example, the same source construct on both sides: the thread-0 copy of one 16-byte record from device memory into
     threadgroup memory.
     - Apple's AIR has llvm.memcpy.p3.p1.i64(..., i64 16) (lib169.ll:109), one xyzw store.
     - Our NIR loads a vec4 (@load_agx 32x4) and stores four scalar @store_shared at offsets 16, 20, 24, 28.
   - Which pass: DXIL has no vector groupshared store, so the DXIL->NIR path arrives scalar. The dense shared-store vectorizer
     (APPLE_AGX_SHARED_STORE_VECTORIZE, CHG 8c94634a) exists but is off by default. On the K3 fixture it takes 7aa43c6c from
     79 to 37 local stores.
2. Guard weighting (R, NIR guards):
   - %3 = lid.x == 0 (thread 0 only): 58 stores + 10 loads over exclusive branches (%42, %284, %55); about 25 stores on any
     one path;
   - %468 = lid.x < 6: 14 stores + 8 loads;
   - %591 = lid.x < 4: 7 stores + 4 loads;
   - unguarded: 2 loads.
   - All guarded sections run in SIMD group 0 of the workgroup. The other three SIMD groups wait at the two pre-loop
     threadgroup barriers.
   - So the cost is per workgroup, not per lane. The fit's a = 0.27 ns per lane is about 35 ns per 128-lane workgroup of
     serial SIMD-group-0 work plus barrier.
   - Per workgroup, SIMD group 0 issues about 25 + 14 + 7 = 46 scalar shared stores where Apple issues its vector form.
     Apple has the same guard structure (its if-depth split 23 / 12 / 2 against ours 44 / 58 / 2).
3. The 10 extra waits (R): ours 26 / Apple 16 before the loop.
   - Waits after a mixed device + threadgroup load group: ours 12, Apple 2, all in guarded code.
   - Ours re-reads threadgroup memory it has just written in the same thread (25 load_shared against Apple's 10); Apple keeps
     those values in registers.
   - So the extra waits are forced by form: store, then reload, then wait. Scheduling does not force them.
4. Candidates, classified (GPU_DRIVER_ARCHITECTURE C / I / O / D):
   - D (no compiler change, existing switch): per-launch timing of our own kernel with APPLE_AGX_SHARED_STORE_VECTORIZE 0 / 1
     (TRK49T series form, our kernel both arms).
     - The only earlier measurement was whole-frame GM fps (EXP pairs c->d -0.24 %, f->e -0.09 % at 41 fps). The traversal's
       per-lane part is about 0.2 ms, about 0.8 % of that frame. Weak evidence against; it does not exclude.
   - I: store-to-load forwarding for shared memory in one invocation when no barrier lies between the store and the load
     (copy-prop of nir_var_mem_shared; deterministic NIR test: a store then a load of the same constant offset in one block ->
     no load_shared). This removes the re-reads and their waits.
   - Smallest pair: the D test first (no package, the switch exists); the I change after it.
5. Predicted gain (H). Assumption: the per-workgroup cost is proportional to SIMD-group-0 shared instructions.
   - The vectorizer removes 42 of our 52 excess stores. 0.81 x the per-lane part = about 0.106 ms at pos 2 and 0.056 ms at
     pos 3, about 0.17 ms per frame.
   - Forwarding (15 of the 25 loads, with their waits) is not priced: no per-op price exists for a wait.
   - If the D test reads below 0.03 ms per frame, store count is excluded and forwarding (waits) is next.
- k48's per-lane price (3.77 ns, 14 x) is left unexplained; no model is forced onto both kernels.
- MT5 is not needed for this: the D test separates the store-count candidate on hardware without a blob.

## EXP3054 (KIT-MT12) result, recorded 2026-12-02 against the registrations above (9701f7b67 series, b51d87608 fit)
Data (architect relay, summary sha256 af63ece8...; every arm VALID, fingerprints match, va_match 1.0000, drops 0):
| variant | pos 2 ratio (CI), dT | pos 3 ratio (CI), dT | series reading |
|---|---|---|---|
| MT1 | 1.0166 (1.0114-1.0209), 0.0146 ms | 1.0157 (1.0122-1.0194), 0.0033 ms | CONSISTENT NEITHER |
| MT2 | 1.0276 (1.0216-1.0321), 0.0242 ms | 1.0255 (1.0213-1.0295), 0.0054 ms | CONSISTENT MIXED |

Registered outcomes, applied as written:
- Series (9701f7b67 prices, the registered verdict): MT1 NEITHER and MT2 MIXED at both classes. Neither the load-count nor the
  depth price of the loop-body model holds.
- Fit (b51d87608): **not FIT_HOLDS** (MT1 lies below [1.04, 1.16] at both classes) and **not FIT_REFUTED** (no ratio >= 1.20).
  - By the registration's catch-all that is MIXED. The registration named no case below the FIT_HOLDS band; the observed case is
    that one.
  - MT2 (1.026-1.028) lies inside its band [1.00, 1.12] but between the two sub-readings (<= 1.03 load, >= 1.05 depth): no
    sub-reading.
  - Direction: the fit's per-trip coefficient b over-prices both forms (MT1 by ~6x, MT2 by ~3x against the depth reading).
- What follows: the two in-loop forms together cost 0.018 ms (MT1) and 0.030 ms (MT2) per frame of the traversal's
  0.3185 ms D_frame (EXP3048). The loop-body load forms are not where the traversal gap is. The per-lane (per-workgroup,
  pre-loop) part is at least as dominant as the fit said. That is the target of SSV (EXP3055) and I1.

Why MT2 (one dependent op on 11 loads, no extra load) costs more than MT1 (four extra loads) - HYPOTHESIS:
- Added instructions (checker, traversal-MT-summary.json): MT1 1060 -> 1068 (+8: the split loads and their address ops), MT2
  1060 -> 1071 (+11 iadd).
- Price per added instruction per lane-trip (lane-trips from EXP3051):
  - MT1: 1.40 ps at pos 2, 1.29 ps at pos 3;
  - MT2: 1.69 ps at pos 2, 1.53 ps at pos 3.
- The two variants cost nearly the same per added instruction, whatever its kind. A load costs no more than an ALU op: load
  latency is hidden at this occupancy. MT2's ops are ~20 % dearer each, the share their position on the load-address
  dependency adds.
- Hypothesis H-ISSUE: the traversal loop is issue-bound; cost tracks issued instructions (issue slots) with a small
  dependency surcharge, not load count or chain depth.
- Falsifiable offline: at ~1.5 ps per instruction per lane-trip, the fit's b (0.053 ns per lane-trip) would need ~35 extra
  issued instructions per trip in our loop over Apple's. Count the static per-trip instruction difference of the two loops
  (agx_load_chain.py forms walk): ~35 supports H-ISSUE as the per-trip term; far fewer means b is not a loop-instruction
  cost.
- No new MT variant until EXP3055's verdict (architect).
- Falsifier, answered from the loop table above (static, same tool): our loop body has 561 instructions against Apple's 602
  (41 fewer, not ~35 more).
  - H-ISSUE can explain the MT1 / MT2 prices (added instructions inside Apple's loop), but not the fit's b: our per-trip excess
    is not an instruction-count excess.
  - The static difference left that can carry a per-trip term is the waits (28 vs 16). A wait is a stall on a load-result
    scoreboard, which an added independent instruction does not create, so it is consistent with MT1 / MT2 being cheap.
  - H-WAIT (hypothesis, not tested): b is the price of our +12 waits per trip. Offline next: whether MT1 / MT2 added waits
    (wait count in the MT blobs vs the base), and the wait count per trip of our loop on the hot path.
  - Checked: the MT1 / MT2 diffs (traversal-MT1/MT2.diff.txt) add and remove no wait. That is consistent with H-WAIT: both
    forms added issue only, and were cheap. The test that separates H-WAIT is a variant that adds waits without
    instructions, which per the architect is not before EXP3055's verdict.

## 2026-12-02 after EXP3055 (SSV EXCLUDED, 0.022 ms): global properties, ours vs Apple (architect step a; existing data, no run)
Sources:
- ours: production-shape offline compile (= guest receipts EXP3048 / EXP2211);
- Apple: transplant blob headers and applegpu disassembly of main;
- tiers: Mesa agx_performance.c {104: 1024, 112: 896, 128: 832, ...};
- threadgroup memory of the TIMED transplant arms: the hook keeps ours (traversal-transplant REPORT.md: 548 >= 448).

| property | traversal ours 7aa43c6c | Apple m183 | k48 ours 97efffb3 | Apple m208 |
|---|---|---|---|---|
| halfregs -> threads/core | 79 -> 1024 | 102 (hdr; 104 encoded) -> 1024 | 127 -> 832 | 120 -> 832 |
| threadgroup memory (as timed) | 548 B | 548 B (Apple's own 448) | 12 B | 12 B |
| workgroup | 128x1x1 | same dispatch | (ours) | same dispatch |
| main instructions / code | 1118 / 8026 B | 1060 / 7392 B (blob) | 801 / 5400 B | 745 / 5508 B (blob) |
| preamble instructions | 30 | 22 | 22 | 20 hdr preamble_gprs |
| barriers | 2 (at instr 400, 547) | 2 (at 337, 447) | 2 | 2 |
| region 1 (entry -> barrier 1): instrs / waits / tg-load / tg-store / dev-load | 400 / 22 / 11 / 58 / 29 | 337 / 13 / 0 / 21 / 29 | 12 / 1 / 0 / 2 / 1 | 16 / 1 / 0 / 2 / 2 |
| region 2 (barrier 1 -> 2) | 147 / 3 / 12 / 21 / 3 | 110 / 2 / 8 / 6 / 3 | 16 / 3 / 2 / 1 / 3 | 19 / 3 / 2 / 1 / 3 |
| region 3 (loop + exit) | 571 / 29 / 47 / 0 / 22 | 613 / 17 / 45 / 0 / 19 | 773 / 66 / 8 / 0 / 65 | 710 / 43 / 1 / 0 / 67 |

Answer (a): **no global property differs.**
- Same thread tier in both kernels (traversal 1024 / 1024, k48 832 / 832), the same threadgroup memory as timed, the same
  barrier count and region structure.
- No dead-register tier discriminator is needed: the tier is already equal.
- k48's 14x per-lane price is not a tier effect either. Its difference is local: region 3 has +63 instructions, +23 waits and
  +7 shared loads.

What (a) does localize for the traversal (R; the reading is H):
- Region 1 is the lane-0 / SIMD-group-0 section the other lanes wait for at barrier 1. There one lane runs, so a wait on a
  device load is NOT hidden by other threads.
- Ours has the same 29 device loads there but 22 waits against 13: +9 exposed full-latency stalls per workgroup.
- Order of magnitude: pos 2 runs 512128 lanes = 4001 workgroups, in ~63 waves at 8 cores x 8 workgroups. The fit's per-lane
  part (0.65-0.86 of D 0.2052) is ~0.15 ms, about 2.4 us per workgroup per wave. That equals 9 x ~270 ns, i.e. one device-load
  latency per extra wait.
- Stores (SSV, measured) and shared re-reads (I1, offline) do not touch these waits. That fits SSV's 0.022 ms.

## Step (b) feasibility: region splices at the two barrier seams
Both kernels have the same 3 regions split by the 2 barriers, so the seams are natural cut points. What a splice "Apple with
OUR region k" needs:
1. Threadgroup-memory slot map (the blocking item): regions communicate only through threadgroup memory at the barriers, and
   the layouts differ (ours 548 B, 58 + 21 stores; Apple 448 B, 21 + 6 stores). A splice must make our region write Apple's
   slots, or rewrite Apple's readers. Needed: a slot correspondence, which of our offsets holds which of Apple's words.
   - Derivable offline from the NIR (our store offsets with their DXIL expressions) and Apple's AIR / disassembly, checked by
     the same ABI_EQUALITY value method (25 uniform rows already mapped).
   - Estimate: the largest single piece.
2. Registers live across a seam: lane state only (lid, workgroup id, base pointers). Moves at the seam map them. Ours (79
   halfregs) fits Apple's 102 budget, so the tier stays 1024.
3. Uniforms: our region references our preamble's uniforms. The hybrid needs both preambles' outputs without overlap (push
   66 / u0..u32 Apple). ABI_EQUALITY already maps Apple's uniforms to our expressions.
4. Gate and timing: the existing traversal gate (vs Apple m183) and the per-launch series, unchanged.

Feasible set, by cost:
- R1 (ours in Apple): slot map for the region-1 stores, then the seam.
  - Highest value: it is where the per-workgroup term plausibly lives (+9 exposed waits).
  - Registered price if it holds: R1-hybrid D_pos2 / D ~ 0.65-0.86 (the per-lane share).
- R2: small (147 vs 110 instructions) and needs the same slot map. Build it together with R1 once the map exists.
- R3 (the loop): the MT series already priced its forms (< 0.05 ms). Region 3 has no shared stores, but it reads region 1 / 2
  slots, so it needs the same map.

Smallest cut available with no splice at all: Apple's own m183 with the 9 extra region-1 waits inserted. Waits are
position-only scoreboard instructions, so the variant is waits added without instructions, which is H-WAIT's test, localized
to region 1. It is buildable with the existing mutation builder and checker, and its price is registrable from the estimate
above. It needs the architect's go (H-WAIT is held).

## MTW1 registration (2026-12-02, before any kit run; architect go 2026-12-02)
Blob traversal-MTW1.agxr (.local, build_traversal_mtw1.py):
- sha256 1bd32562b4058b23125c69229309ec05adee2e72fd8f9c9eaf98cf32d5fd791f, loader receipt 00001ce8 e79ea568;
- independent checker CHECK PASS (1060 -> 1064, inserted 4, undeclared 0), ABI_EQUALITY PASS 26 rows, 102 halfregs (tier
  1024, as base).
Variant: Apple m183 plus 4 scoreboard waits in region 1, each the instruction right after a device_load on the same slot. Each
lands on a load issued one instruction earlier, which cannot have completed (minimum latency 64 ns, EXP2266).

How "our positions" map onto m183's region 1 (R: disassembly of both; matching by binding, component shape and block order,
H where noted):
| m183 site (main) | inserted | Apple batch | ours at the same place | exposed latencies Apple -> MTW1 |
|---|---|---|---|---|
| after 0x4a | wait 0 | entry: u6_u7 loads 0x4a (s0), 0x52, 0x5a (s1), waited 0x80 / 0x8e | 0x76 / 0x98 / 0xb2, each load -> wait | 1 -> 3 |
| after 0x52 | wait 1 | (same batch) | | |
| after 0x13c | wait 0 | u8_u9 x3 (s0) then pointer loads imm 8..11 (s1), waits 0x164 / 0x1de | du8 x3 (0x128..0x148) waited, then xyz 0x2f6 -> wait (H: the imm-11 xyz match) | 1 -> 2 |
| after 0x51c | wait 0 | u8_u9 x3 (s0) then xyz imm 11 (s1), waits 0x52c / 0x6ac | du8 x3 (0x6c4..0x6e4) waited, then xyz 0x78c -> wait (H) | 1 -> 2 |

- Correction to the "+9 waits" of the table above: it counts static waits. Back-to-back waits (ours `wait a; wait b`) share one
  latency, and our else-block 0xa2c..0xae6 (4 serialized loads) has no m183 counterpart, so it is not reproduced.
- MTW1 adds +2 exposed latencies on every lane-0 path (the entry batch) and +1 on the paths through 0x13c or 0x51c: 2-3 per
  workgroup.

Price (from the per-workgroup model, independent latency):
- Formula: D_W(p) = median(MTW1) - median(base) = waves_p x n x L.
- Waves: workgroups / 64 resident (8 per core x 8 cores). Workgroups: pos 0 16 (gate file), pos 1 239, pos 2 4001, pos 3
  2113 (MT0 entries / 128). That gives 0.25 (counted as 1), 3.73, 62.5 and 33.0 waves.
- n = 2.5 exposed latencies per workgroup (range 2-3); L = 130 ns central (EXP2266 256 KiB chase), range 64 ns (same line)
  to 417 ns (64 MiB, DRAM).

| | pos 0 | pos 1 | pos 2 | pos 3 | D_frame |
|---|---|---|---|---|---|
| central (n 2.5, L 130 ns) | 0.0003 | 0.0012 | 0.0203 | 0.0107 | 0.033 ms |
| low (n 2, L 64 ns) | 0.0001 | 0.0005 | 0.0080 | 0.0042 | 0.013 ms |
| high (n 3, L 417 ns) | 0.0013 | 0.0047 | 0.0782 | 0.0413 | 0.125 ms |

Reading (SSV form; per-launch tool, D_W per class with its 95 % CI and the tool's validity rules; D_frame = the sum, bounds =
the sums of the CI ends):
- EXCLUDED: the highs sum < 0.03 ms. Exposed region-1 load latency is not where the traversal gap is.
- CONFIRMED: the lows sum >= 0.03 and D_frame >= 0.0875 (70 % of the high case). Region-1 load latency is a major share of the
  0.25 ms unassigned.
- PARTIAL: the lows sum >= 0.03 and D_frame < 0.0875. Real but minor.
- INCONCLUSIVE: otherwise. INVALID: any class INVALID, or pos 2 / 3 absent.
- Expected at the central latency: near the 0.03 boundary (PARTIAL / INCONCLUSIVE). CONFIRMED only if these loads go to DRAM.
- Consequence:
  - CONFIRMED / PARTIAL: the compiler target is region-1 load scheduling (batch independent loads before the first wait, as
    Apple's 29 loads behind 13 waits).
  - EXCLUDED: the R1 splice and its slot map are built next (architect).

## 2026-12-02 while KIT-MTW1 waits: where our region-1 waits come from (R: source and our listing; no run)
Our entry section, in order (7aa43c6c main, offline production compile = 3017 receipt):
- `load du4 [r2]` -> `wait` -> 4 lstore of the result -> `lload r2_r3` re-reads two of the just-stored words (an I1 forwarding
  site) -> index math;
- then three device loads with independent indices (all from r2 / r3): `load du6 [r4]` -> wait -> lstore x2;
  `load du6 [r3+17]` -> wait -> lstore; `load du6 [r2+16]` -> wait -> lstore x2.
- Apple issues the matching three loads back to back into distinct registers and waits once per slot.

Why ours serializes:
- Asahi's pressure scheduler (agx_pressure_schedule.c create_dag, pinned 9aa1215f, lines 88-95) puts every load and every store
  of any address space into ONE serialization chain: loads `serialize(node, &memory_store)`, stores `add_dep(node,
  memory_load)` plus the same chain.
- A device_load therefore cannot move above an earlier local_store (threadgroup memory), although the two spaces cannot alias.
  The source order (each loaded value stored to threadgroup memory before the next load) is kept.
- agx_insert_waits then places each wait right before the first use, the lstore that follows the load.
- Our RC96 second pass reuses the same DAG ("loads, stores, atomics, barriers ... serialized as before"), so it cannot lift
  these loads either.
- Upstream Mesa main could not be checked: gitlab.freedesktop.org refuses automated fetches (Anubis), and the GitHub mirror
  repository is gone. The pinned tree is the reference.

Candidate fix (C/I-class compiler change, only if MTW1 is CONFIRMED / PARTIAL; registered here, not implemented):
- split the DAG's memory chains by address space: device (global, image, atomic), local (threadgroup), stack. A load is ordered
  only against stores of its own space; barriers still serialize everything.
- Expected effect on region 1: the three du6 loads issue together, one exposed latency instead of three, as MTW1 measures in
  reverse.
- Legality: distinct address spaces never alias on AGX. local_* addresses threadgroup memory only; device_* goes through the
  UAT.

## 2026-12-02 exposed waits against device loads: bound, batch-waits, mechanism (offline computation, no run)
Method (scratchpad loaddag.py; R on the listings, the same rules for both compilers):
- Chain bound B: the longest load -> address -> load chain through register dataflow, over the region as one sequence.
  Dependences carried through threadgroup memory (store, then reload) are not followed.
- "Batch-waits": wait groups that wait on at least one device load issued since the previous wait group. A wait group
  with no new load waits on a load already in flight since an earlier group (staggered `wait b ... wait a`) and costs at most
  the remainder of that same latency.

| region | ours: wait groups / batch-waits / loads / B | Apple: wait groups / batch-waits / loads / B |
|---|---|---|
| traversal region 1 | 20 / 16 / 29 / - (MC1: 16 / 10) | 13 / 8 / 29 / 5 |
| traversal loop | 22 / 12 / 21 / 4 | 16 / 10 / 18 / 4 |
| k48 region 3 | 60 / 34 / 65 / 6 | 42 / 35 / 67 / 5 |
| k48 loop | 13 / 7 / 9 / 4 | 11 / 8 / 8 / 4 |
| k49 region 2 | 64 / 47 / 68 / 6 | 41 / 35 / 67 / 5 |
| k49 loop | 14 / 8 / 11 / 4 | 11 / 8 / 8 / 4 |

Readings:
1. Neither compiler is near its chain bound (B 5-6 against 35-47 batch-waits in the big regions), because the regions are
   chains of data-dependent branches: each arm loads, waits and branches on the value. The dependency depth is the same for
   both (B 6 vs 5), so the excess is not dependency structure (the architect's case 3 is ruled out).
2. "We wait once per load" was mostly staggered waits. Counting batch-waits, k48 has NO exposure excess: region 3 34 vs 35,
   loop 7 vs 8. Its 26 zero-load groups (Apple 8) wait on loads already in flight.
   - So k48's 0.189 ms (the 14x per-lane price) is not wait exposure. Item 4 does not reproduce it: the batch-wait delta is
     about 0, and even the raw delta (60 - 42) prices staggered waits that cost at most a fraction of one latency.
3. The real exposure excess:
   - traversal region 1 (+8; MC1 closes it to +2: the store-chain cause);
   - traversal loop (+2);
   - k49 region 2 (+12, not touched by MC1).
4. k49 region 2 mechanism (R, listing of 6cf11e8ab1db88bf):
   - redundant reloads: `lload r2, u24l` -> `load r2, du0, [r2]` -> wait -> `if` (0x112 / 0x122 / 0x12c), then inside the
     taken arm `lload r2, u24l` -> `load r2, du0, [r2]` again (0x140 / 0x150) with its own batch-wait 0x158. Same buffer, same
     address expression, no store in between: a dominated identical load is re-executed instead of reused.
   - The same pattern repeats with u27l / u27h / u26l re-reads before du4 loads (0xb0 .. 0x17c).
   - Upstream form (H): the device loads are not CSE'd because the UAV is writable (no ACCESS_CAN_REORDER); the shared
     re-reads are the I1 pattern outside a lane-0 section.
   - Legality: re-using the first value is a valid execution (no intervening store in this invocation, no synchronization
     with other writers).
   - Candidate change: redundant device-load elimination along dominance with no intervening store or barrier.
     Not built; needs its own registration.
5. Consequence for the hardware path: item 4 does not support building ours-as-AGXR for k48. For the traversal, MTW1 (queued)
   prices the region-1 entry exposure that MC1 removes. k49's +12 is a separate candidate.

## EXP3058 (KIT-MTW1) recorded by its registered rule (2026-12-02)
Source: architect relay of the bench summary (sha256 1b4b7e5c..., in the EXP3058 evidence).

Validity: every gate PASS_FLOAT_OPSCALE, loader receipts matched in every arm (MTW1 [00001ce8 e79ea568]), va_match 1.0000,
no host suites during the arms.

| | pos 0 | pos 1 | pos 2 | pos 3 | pos 4 | D_frame |
|---|---|---|---|---|---|---|
| measured D_W (ms) | 0.0002 | 0.0011 | 0.0093, CI [0.0060, 0.0123] | 0.0030, CI [0.0023, 0.0037] | 0 | 0.0136, bounds [0.0094, 0.0176] |
| registered central (ms) | 0.0003 | 0.0012 | 0.0203 | 0.0107 | - | 0.033 |

Verdict: EXCLUDED. The high bound, 0.0176 ms, is below the 0.03 ms rule. Positions 2 and 3 fall below the central prediction.
pos 2 is near the low case (0.0080); pos 3 is under it (0.0042).

Consequences:
- The exposed region-1 load latency is not the traversal's per-lane cost.
- MC1, which removes exactly these exposures, is worth about 0.014 ms per frame. It stays as a small correct improvement for
  the switches package, with no ours-as-AGXR kit for MC1 alone.
- Traversal tally so far (four form and exposure tests):

  | | ms |
  |---|---|
  | in-loop load forms | < 0.05 |
  | stores | 0.022 |
  | region-1 waits | 0.014 |
  | still unassigned, of 0.3185 | about 0.23 |

  The cut series (POS knob, needs the package) is therefore the plan for the traversal too. The k48 cut series is the next
  hardware step that can localize anything.
