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
