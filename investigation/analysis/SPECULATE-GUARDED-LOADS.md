# SPEC1: hoist guarded speculatable buffer loads above their if (GPU line, 2026-12-02, offline; I-class)

Switch: APPLE_AGX_SPEC_GUARDED.
- "1": on, with the keep rule.
- "2": measurement only, keeps any hoisted result, even at a lower thread count.
- Anything else: off. Read once per process.

Code: drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py, SPEC_GUARDED and SPEC_KEEP.
- The pass runs in agx_optimize_nir before the load vectorizer.
- The keep rule wraps agx_compile_shader_nir.

Tests: tests/test_d3d12_spec_guarded.py (fixture --synthetic-spec=0/2/3/5 and real captures).

## Why (LOAD-CHAIN-MODEL.md b16d05a89 and the k49 correction)
- k49 (6cf11e8ab1db88bf) region 2 has 47 batch-waits against m207's 35.
- The shape is short-circuit conditions on fields of one record: load field 193 -> test -> if -> load field 195 inside the arm.
- m207 loads the record once (`device_load xyzw, r1_r2, 48`) before one branch.

## Soft-fault proof (the legality base)
- Hardware: EXP2013 RC82A PASS. A compute read of the unmapped 64 KiB guard tile (VA 0x11001a0000) returned 0, with no device
  removal, no TDR and no Wom1GpuFault, under RegionC fault_control 0xb (SGX 0x17620 = 0x17630 = 8). EXP2014 made Wom1SoftFaults
  the default.
- Who sets it:
  - the KMD writes fault_control 0xb at RegionC 0x10fd8 (apple_agx_regionc.c:184);
  - it reads the published word back and reports AGX_WIN32_DEVICE_FEATURE_SOFT_FAULTS only when it is 0xb and Wom1SoftFaults is
    not 0 (backend_platform_windows.c:9022-9035, 9697-9699);
  - the UMD marks buffer loads ACCESS_CAN_SPECULATE only when that feature is reported (agx_win32_soft_fault.h,
    native-asahi-batch-lifecycle.py:1210-1211).
- Standing 3022 (EXP3042): the UMD receipt measure-soft-faults reads 1, 3, 0x61 (bit 0 = soft faults).
- Asahi: fault_control defaults to 0xb ("macOS default", asahi.rs:45-49); DRM_ASAHI_FEATURE_SOFT_FAULTS is set only when it
  is 0xb (file.rs:333-335); Mesa's set_speculate then marks loads.
- Not covered: the texture unit. SPEC1 moves buffer loads only (load_global, load_global_constant, load_ssbo).

## Rule
A load L in the first block of an if's then- or else-arm moves to the end of the block before the if when:
1. L is a buffer load with ACCESS_CAN_SPECULATE and without VOLATILE / COHERENT / ATOMIC.
   - 22 of the 82 GravityMark kernels have VOLATILE or COHERENT buffer loads in arms (globallycoherent UAVs: dxil-spirv
     decorates them Coherent); SPEC1 leaves those where they are. That covers flag and lock words.
2. Every source is defined outside the arm, or by ALU / load_const instructions earlier in the block whose own sources obey
   the same rule. At most 8 such instructions move with L, in order.
3. No store, atomic, barrier, call or other side-effecting intrinsic precedes L in that block.
4. At most 2 loads leave one arm per round, over 4 rounds, so a load climbs at most 4 nested ifs.

Why it is legal:
- The block before an if ends at the if, so L crosses only the branch and the computation of its condition: register reads
  and no memory write of this invocation.
- On the untaken path L reads either mapped memory of the same process VM (the value is unused) or an unmapped page (zero,
  no fault).
- A loop is never left: an if inside a loop has its preceding block in the same loop.
- A polling read stays one read per iteration.

## Keep rule (RC96 kind)
- Each compute shader is compiled twice, as is and with SPEC1.
- The SPEC1 result is kept only if the pass moved a load, the thread count holds, and the main part's batch-waits do not
  rise. Batch-waits are counted on the final binary: wait groups that wait on a device load issued since the previous group,
  walked with agx2_disassemble_instr.
- Otherwise the unchanged result is used.
- No shader-specific or number-tuned admission.

## Load merging (architect item 3): why the hoisted fields do not merge
- Each field load is `load_global(iadd(base64, u2u64(off32)))`, with its own 32-bit offset, e.g. 4 * (228 x + 193) and
  4 * (228 x + 195).
- nir_opt_load_store_vectorize cannot prove u2u64(a + 772) and u2u64(a + 780) adjacent without knowing that the 32-bit adds
  do not wrap. D3D raw-buffer offsets are 32-bit and wrap-defined, so that knowledge is not available.
- Asahi's callback also refuses any hole (agx_mem_vectorize_cb: hole_size > 0), and 193 / 195 leave word 194 between them.
- Apple reaches the fields from a 64-bit record pointer computed once, plus immediate offsets (`r1_r2, 48`): a different
  addressing form.
- A merge therefore needs either a no-wrap proof for the record offset or a rewrite to pointer + immediate. That is not part
  of SPEC1; a hole-tolerant callback alone was tried and merges nothing.

## Static result (all 82 GravityMark kernels; offline production compile)

| | batch-waits | instructions | tier drops |
|---|---|---|---|
| off | 767 | 36077 | - |
| "1" keep rule | 711 | 36039 | none (33 kernels keep the SPEC1 result) |
| "2" measurement | 697 | 35856 | 7 kernels |

Tier drops at "2" (batch-waits off -> "2", halfregs / threads):

| kernel | batch-waits | halfregs | threads |
|---|---|---|---|
| 289fbf2f9f0d0b9d | 40 -> 43 | 127 -> 135 | 832 -> 768 |
| 6b1bbe13e4d8b786 | 9 -> 6 | 95 -> 107 | 1024 -> 896 |
| k49 6cf11e8ab1db88bf | 50 -> 40 | 111 -> 127 | 896 -> 832 (m207: 120 halfregs, 832) |
| C0 / m164 806ee7b1bdb1944a | 36 -> 33 | 207 -> 227 | 512 -> 448 |
| 9aa3f9aaf71c9106 | 23 -> 21 | 223 -> 255 | 448 -> 384 |
| k48 a8260e4297efffb3 | 38 -> 41 | 127 -> 135 | 832 -> 768 |
| e415b41eb74fd86e | 51 -> 44 | 111 -> 127 | 896 -> 832 |

- Worse without a tier drop: de951f8f520e6881 50 -> 55 at 832 (rejected by the batch-wait half of the keep rule).
- Traversal 97ae4b027aa43c6c: 32 -> 28 batch-waits, 79 -> 95 halfregs, 1024 threads, kept by the rule.
- k48 with SPEC1: worse at every bound except one load per arm and one round (36 at 832). No claim until K48MUT4's data.
- Bound sweep on k49 (per arm, rounds -> batch-waits, halfregs / threads): (1, 1) 49, 111 / 896; (1, 2) 41, 119 / 832;
  (2, 1) 43, 119 / 832; (1, 4) and (2, 4) 40, 127 / 832. k49 reaches Apple-like batching only at Apple's tier.

## Tests (RED -> GREEN by mutation)
- Synthetic:
  - mode 0: the guarded load moves (hoisted 1, 2 loads before the if), but not without the soft-fault pass;
  - mode 2: a store in the arm blocks it;
  - mode 3: a dependent speculatable pair moves (2);
  - mode 5: in a loop, it moves above the if and stays in the loop;
  - only exactly "1" / "2" enable.
- Real captures:
  - k49: "1" unchanged (50, 111 / 896), "2" (40, 110 moves, 127 / 832);
  - k48 and de951f8f: unchanged under "1";
  - traversal: "1" keeps (28, 35 moves, 95 / 1024).
- Mutations killed: no stop at a side effect in the arm; candidate without CAN_SPECULATE; keep rule without the thread check;
  keep rule without the batch-wait check.

## Hardware
- Measured through the ours-as-AGXR instrument (next), per launch, one variable per arm:
  - traversal with "1";
  - k49 with "2" as the batching-versus-occupancy measurement (not admission).
- The first SPEC1 hardware arm runs after the full suite and a robustness probe step on a fresh device: a guarded load with
  an out-of-range address and its guard false, before any timing.
- Prices are registered with that kit, from the static deltas above.
