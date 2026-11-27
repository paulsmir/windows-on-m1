# Traversal transplant gate: architect conditions 1-6 and constants audit against GM (GPU line, 2026-11-27)

Scope: the traversal kernel 7aa43c6c, to be replaced by Apple's m183. This covers the gate, the timing and the ABI proof
that must be in place before the traversal + k49 package. Offline only: no package, no hardware.

Code: branch `gpu/trav-gate` in the k48replace worktree (commit in CHANGES).
- Driver, diagnostic builds only (`APPLE_AGX_D3D12_SHADER_REPLACE_BUILD`):
  - `agx_d3d12_trav_gate_windows.h`;
  - profile 1 in `agx_d3d12_k48_gate.h`;
  - `agx_d3d12_trav_observe.h`;
  - hooks in `ReplayDispatch`.
- Tools:
  - `tools/agx_trav_gate.py`;
  - `tools/agx_k48_timing.py --per-launch`.
- Tests:
  - `tests/test_agx_trav_gate.py`;
  - `TravGateHost` in `tests/test_agx_k48_gate_host.py`, which compiles the real header on the host.
- Builder compile: `agx_d3d12_windows.cpp` and `agx_d3d12_ddi.cpp` with the diagnostic define, ARM64 `/W4 /WX`, rc=0 (copy `syncheck-trav`).

Apple bytes and listings stay in `.local/traversal-transplant` (REPORT.md, tools).

Labels used below:
- **HW**: ran on hardware with GM's value.
- **REAL-TRACE**: offline run on fetched GM logs (EXP3022 off1 / on1 / kg UMD logs).
- **HOST**: host test.
- **FIRST-RUN**: nothing has exercised it with GM's value yet.

## Conditions

### 1. ABI_EQUALITY level-mask row
- **Defect.** The row compared Apple's `(m + u31l) & 0xffff & tid` with our `(m - 1) & tid` for tid < 128 only. In that range every u31 ≡ -1 (mod 128) passes, so 0x7f, 0x1ff, 0x3ff and 0xffff were indistinguishable.
- **Fix, part 1: domain.** tid is now drawn from the Metal-legal [0, 1024) (3 of 4 trials), m from 512..1. This kills every value not ≡ -1 mod 1024 (0x7f, 0x1ff, 0x3fe, 0x400).
- **Fix, part 2: byte row.** A new row compares the blob's u30..u32 after the stub with Apple's `constant_program` words read from the oracle binary (`m183_e5c40.bin` @ 8392, the unique 12-byte occurrence). It does not compare against a copy in the tool.
- **Values that still pass the functional rows.** 0xffff and 0x7ff are equivalent to 0x3ff on every legal tid, so no functional row can separate them. Only the byte row does.
- **u30 (0xffff0390).** The low half is the 912-byte view stride (row "view table entry"); the high half is the sign-extended -1 marker (row "invalid marker", inputs include 0xffffffff and 0xffff).
- **u32.** 26-bit node index mask, random 32-bit inputs.
- **Mutation sweep.** `mutate_sweep_traversal.sh` tries 14 wrong immediates (u31: 0x7f, 0x1ff, 0x3fe, 0x400, 0xffff, 0x7ff; u30: lo ±, hi 0x7fff / 0x00ff; u32: 0xffffffff, 0x1ffffff, 0x3fffffe, 0x7ffffff). All are killed (`MUTATE_SWEEP PASS`), each by the byte row plus, except 0xffff and 0x7ff, the functional row of its role.
- **Result.** `ABI_EQUALITY PASS rows 26 trials 2000 mismatches 0`.

### 2. Which launch the gate compares; timing per launch class
GM's real launch structure, REAL-TRACE from EXP3022 `measure-d3d12-dispatch`; the same in off1, on1 and kg:
- **Launches per present.** 3612 of 4169 presents carry 5 traversal launches: position 0 is a direct 16x1x1 dispatch, positions 1-4 are indirect (groups unknown on the CPU). 522 presents carry 10, i.e. two cycles between present records. 35 carry none.
- **Gated launch.** Seq 600 (the K48 gate's default nth) is position 4, an indirect launch. Seq 601 is position 0, the direct 16x1x1 launch. Identical in all three runs.
- **Rate.** 16010 launches in the PERF window (10-70 s), about 3200 per class per arm.

Driver:
- **Launch dump.** `APPLE_AGX_D3D12_LAUNCH_DUMP=7aa43c6c` writes `measure-d3d12-launch {tag, pso, seq, x, y, z, readable, cb0..cb5, guard bytes UAV5, UAV6}` for every dispatch. seq is the pipeline's dispatch count, the same counter as the gate's nth.

Verdict tool:
- **Position.** Index since the last present, modulo the period: the most common nonzero count per present, 5 in GM. A present whose count is not a multiple of the period is excluded and counted, never mislabelled.
- **Class check, before any comparison.** The tool requires `--launch-pos P` and `--dump`. The gated seq must sit at P, with b1 and workgroups equal to the file. Otherwise the verdict is INCONCLUSIVE with the reason.
- **Class table.** It prints `TRAV_LAUNCH_CLASS` per position: workgroups, number of distinct b1 tuples, cb5 values. This answers open question U2 of the traversal report (shared cb5 or not).

Timing:
- **One job per launch.** `APPLE_AGX_D3D12_SPLIT_AFTER=7aa43c6c` ends the batch at each traversal dispatch, and `SPLIT_TAGS` includes it.
- **Pairing.** `agx_k48_timing.py --per-launch` pairs each replay of the tag with its launch record in order (unequal counts = INVALID). The launch's job is the FIRST UMD submit after its replay.
- **Per class.** D_p = median(off) - median(on) per position, with a 95 % bootstrap CI. A class is INVALID on < 500 jobs per arm, CI width > 0.02, off drift > 0.02, an observed overflow, or observer coverage < 99 %.
- **Frame total.** D_frame = sum of the valid classes' D_p (each class runs once per cycle). code_share = D_frame / gap. The verdict needs every class valid.
- **Why split tags separate the classes.** Split tags alone cannot tell the five launches apart, because all carry the same tag. The pairing does: one replay record and one launch record per dispatch, in the same order.

### 3. Overflow
- **Within the gate.** Counters (u14[cb5+8], u16[cb5+31]) and flags (u16[cb5]) are byte-exact first. Any difference is FAIL, whether or not either side overflowed, because demand is deterministic.
- **Equal counters and flags, but flag 4 or 128 newly set** (on either side vs A): INCONCLUSIVE (overflow). The surviving records are scheduling-dependent in both kernels.
- **No new flag:** the strict sorted comparison applies.
- **Timing.** `APPLE_AGX_D3D12_TRAV_OBSERVE=1` copies the three words before and after every timed launch into a 16 x 64-entry readback ring (1024 launches, about 3.8 s at 267 launches/s). Placement keeps the observer out of the timed job:
  - phase 0 runs before the launch's split, so it lands in the previous job;
  - phase 1 runs after the split-after, so it lands in the next job;
  - the traversal's own job holds no observer work.
- **Rule.** A class with any observed newly set flag in any arm is INVALID: timing is not read from a run where either side overflowed. In off arms that side is ours; in on arms, Apple's.
- **Coverage.** Under 99 % is INVALID. Drops are receipted with a reason: no free chunk, params, bounds, copy.

### 4. Bounds
- **Difference.** Our kernel guards its three atomics with `word < view size`. Apple's has no guard. Root-view loads and stores are unguarded in both (ACCESS_IN_BOUNDS).
- **When the transplant is valid.** Only on in-bounds data. ABI rows "guard word" prove our guards test exactly the words Apple touches.
- **What the gate does.** It computes the same predicates on the CPU from b1 and the sizes the shader sees (`trav_guard_bytes` = the `set_shader_buffers` `buffer_size` formula of bind_stage). A role window outside its view refuses the gate: state 3, reason 7, detail slot. Store windows are checked the same way.
- **What can and cannot be asserted.** The gate cannot assert anything about data-dependent unguarded loads (view table, node indices). Those are unguarded in both kernels, so they do not differ between them.
- **App runs.** The dump records cb5 and the guard sizes of UAV 5 and 6 for every timed launch. An out-of-bounds launch in an on arm is therefore visible in the receipts.

### 5. Where the u18 / u19 sizes come from (source)
1. Root UAVs are bound by `ResolveRoot` (`agx_d3d12_ddi.cpp:5966`, `p.type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV`). `HeapAt(device, va, &offset)` finds the heap that holds the root VA.
2. The bindings become `uavs[u] = {HeapBuffer(heap), offset, 0}`: Bytes 0, because root descriptors carry no size.
3. `bind_stage` (`agx_d3d12_windows.cpp:5572`) sets `buffers[i].buffer_size = Bytes && Bytes < room ? Bytes : room`, with room = heap bytes - offset. For a root UAV this is the rest of its heap from the root VA. A heap over 4 GiB is refused, E_INVALIDARG.
4. The atomics' guards use Asahi's `get_ssbo_size` sysvals of these buffers (robustness header: "sizes come from get_ubo_size / get_ssbo_size"). u18 = UAV 5 (u14, leaf counter), u19 = UAV 6 (u16, flags + record counter).

Consequence: the guards fail only for an access past the end of the containing heap. GM's views span the rest of 128-256 MiB buffers (EXP3007, k48), so in-bounds is expected. The dump's guard bytes confirm it per launch.

### 6. Constants audit (gate and timing)
| item | (a) value | (b) GM real | (c) |
|---|---|---|---|
| params words | b1 words 0..5, CPU read (root constants or CPU view of the CBV) | k48's b1 was CPU-readable (EXP3015); the traversal's b1 binding is not yet observed | **FIRST-RUN**; the dump's `readable` field shows it in every timed arm. Proposed kit stop: the gate arm runs only if the earlier arms' dump has readable = 1 |
| CPU params == GPU copy | 6 words | k48: equal | HOST; FIRST-RUN for the traversal |
| slot map (UAV s = Metal s + 2) | push order hw0..35, SSBO k = u k | I (trav.dump: base 8 = u4 work items, pre16..32 = u8..u16) | the verdict's slot-map rule (INCONCLUSIVE if our run writes elsewhere); HOST |
| per-set cap / whole vs windows | 96 MiB; whole when all views fit | traversal view sizes not yet observed (k48's were 128-256 MiB) | HOST `trav` (whole) and `travbig` (windows); FIRST-RUN for the sizes; the dump's guard bytes show them |
| margin | 4096 B per side | - | HOST |
| record window | 64 x cb1 bytes | cb1 unknown | HOST; FIRST-RUN (with a cap of 150000 like k48's: 9.6 MB) |
| OOB refusal (reason 7) | core hi > guard bytes or > 2^32 | - | HOST `travoob`; FIRST-RUN; predicate checkable from any arm's dump before the gate arm |
| nth | 601 proposed = position 0 (direct 16x1x1); 600 = position 4 (indirect) | REAL-TRACE EXP3022 off1 / on1 / kg | REAL-TRACE |
| period / double cycles | most common count (5); non-multiples excluded | 3612 x 5, 522 x 10, 35 x 0 | REAL-TRACE (counts); HOST (positions) |
| launch-record / replay pairing | equal counts, else INVALID | - | **FIRST-RUN** (no old run has launch records) |
| kernel job = first submit after replay (with SPLIT_AFTER) | - | - | HOST; **FIRST-RUN** |
| observer ring | 16 x 64 launches, 6 x 4-byte copies per launch outside the timed job | 267 launches/s | HOST `travobs`; **FIRST-RUN** for coverage and overhead |
| min jobs per class per arm | 500 | about 3200 | REAL-TRACE (counts) |
| CI width / off drift per class | 0.02 / 0.02 ms | k48: CI 0.004 (EXP3022) | HW (k48 only) |
| UMD/completion alignment | >= 0.99 | 1.0000 (EXP3022) | HW |
| gap for code_share | 0.31 ms (all launches, K48-CODE-OWNS-PLAN) | estimate | to be replaced by the measured per-class Apple time if a traversal Apple-only arm is added |
| memory floor | 256 MB + 3 sets | 1053 MB at the k48 gate dispatch | HW EXP3020 (k48) |

Items still FIRST-RUN are each fail-closed: refusal or INVALID with a printed reason, never a silent PASS. Three of them (b1 readability, view sizes, OOB) can be read from the dump of the timed arms before the gate arm runs.

## Proposed for the BEFORE
- **Gate arms.** One per launch class: nth 601..605 = positions 0..4, each one-shot. If only one arm fits, take position 0, the direct launch known to carry work. Indirect positions may carry zero workgroups, which gives INCONCLUSIVE "nothing appended".
- **Timing arms.** All arms set `SPLIT_TAGS=7aa43c6c,<next>`, `SPLIT_AFTER=7aa43c6c`, `LAUNCH_DUMP=7aa43c6c`, `TRAV_OBSERVE=1`. Verdict: `agx_k48_timing.py --per-launch --tag 7aa43c6c`.

## k49 (second kernel of the package): offline state
Offline artifacts are in `.local/k49-transplant` (Apple bytes, untracked):
- blob `k49-transplant.agxr`, sha256 8297ee6426f7f42aad1eb9c01181cc4e874a45dec7c8e48ec7ddc6e8307fded0;
- `ABI_EQUALITY PASS rows 26 trials 2000`;
- `MUTATE_SWEEP PASS (31 mutants)`: 15 wrong immediates and 16 wrong stub CB word indices, each killed by a behaviour row and not only by the oracle-constant row;
- gate-windows self-test: 500 trials, 0 mismatches.

Identity and dispatch:
- **Hash and tag.** Full hash 6cf11e8ab1db88bf (capture file name EXP2070, EXP2310 shader-stats receipt). The gate and split tag is the low word `b1db88bf`; the plan's "6cf11e8a" is the high word.
- **Shared tag.** b1db88bf is also the "next" split tag of every k48 timing run: k49 runs right after k48.
- **Dispatch.** One indirect dispatch per frame, the same count as k48 (3543 receipts, EXP2310).

Gate:
- **Store sites.** m207's store sites have k48's layout: records UAV 1 at vec4 cb4 + 9n, slots UAV 3 at cb6 + n, counter UAV 4 at cb12 + 55, flag at cb12 (bit 0x2000).
- **Float words.** vec4 2.x/y and vec4 3..8 are the float words, i.e. words 8, 9, 12..35. That is the same set as agx_k48_gate.FLOAT_WORDS, so `agx_k48_gate.py` applies unchanged.
- **Profile 2.** Added on `gpu/trav-gate`: `APPLE_AGX_D3D12_GATE_PROFILE=k49` keeps k48's windows and verdict and adds the in-bounds refusal (reason 7) for the three role windows (HOST `K49GateHost`, including `k49oob`).

Timing:
- Tag b1db88bf, with `SPLIT_AFTER=b1db88bf` and `LAUNCH_DUMP=b1db88bf`, analysed with `--per-launch --no-observe`. The period is 1, so the pooled verdict equals the class verdict. With SPLIT_AFTER no next tag is needed.

Gap and open questions:
- **Gap.** The overflow observer is traversal-specific: it reads cb5 and UAV 5/6. k49's overflow flag (UAV 4 word cb12, bit 0x2000) is therefore not observed in timing arms. Generalising the observer by profile is about 20 lines; to be decided by the architect.
- **Open.** Whether k48's and k49's b1 share cb4/cb6/cb12, i.e. whether the counter accumulates across the two kernels. The launch dump of both tags in one run settles it.
