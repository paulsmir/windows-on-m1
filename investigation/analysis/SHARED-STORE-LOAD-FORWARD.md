# I1: workgroup-memory store-to-load forwarding (GPU line, 2026-12-02, offline; I-class)

Switch: APPLE_AGX_SHARED_FORWARD=1 (exactly "1"; read once per process). Default off until a hardware D test.
Code: drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py, SHARED_FORWARD (agx_win32_shared_forward). It is projected into
agx_compile.c and runs in agx_optimize_nir right before nir_opt_load_store_vectorize.
Tests: tests/test_d3d12_shared_forward.py (15 synthetic legality modes in tests/dxil_agx_cost_fixture.c
--synthetic-shared-forward=N, plus the real traversal capture).

## Sources and observation
- Our traversal 7aa43c6c (capture 97ae4b027aa43c6c, production-shape NIR --print-lowered):
  - the pre-loop section is `if (local_invocation_id.x == 0) { ... }`; the workgroup is 128x1x1 (receipt BLOCK 0x00400880);
  - the section ends at the first top-level workgroup barrier;
  - 19 load_shared lie in that section and re-read 4 slots the section itself stored: 0xc 9 times, 0x18 5, 0x1c 4, 0x14
    once. The NIR at that point holds 60 load_shared before the main loop and 202 in all, before vectorization.
- Per-lane attribution (e5de0bbc0): the per-workgroup part of D is in these SIMD-group-0 sections. The binary's pre-loop part
  has 25 local loads against Apple m183's 10.
- Mesa: nir_opt_load_store_vectorize merges adjacent accesses but does not forward. nir_opt_copy_prop_vars works on derefs,
  and shared memory is explicit (offsets) by this point. Nothing forwards these loads.
- Asahi: no shared-memory forwarding in agx_compile.c / agx_nir_*.

## Owning layer
The compiler (UMD, projected Mesa), compute shaders only. No KMD, firmware, m1n1 or Mu involvement.

## Legality rule (the pass forwards L from S only when all hold)
1. S dominates L. Both offsets are constant (base + constant source). L's bytes are whole components of S's value: same bit
   size, offset difference a multiple of the component size, all of L's components inside S's write mask. Neither access is
   volatile or atomic.
2. No instruction that can run after S and before L in this invocation is a barrier of ANY kind (execution or memory-only,
   any scope) or a workgroup-memory write that may overlap L's bytes. That includes S's later siblings, any shared atomic, and
   any shared write with a non-constant address, which overlaps everything.
   - "Can run between" = the rest of S's block, the part of L's block before L, and every block from which L's block is
     reachable without passing S's block (backward search from L, stopping at S).
   - S dominates L, so this set is exactly the blocks on some S -> L path. The first implementation searched forward from S
     and also scanned blocks that cannot reach L (past the section's merge up to the top-level barrier), which made every
     region dirty. The backward search is the exact set.
3. Every loop that contains L also contains S. Otherwise a later iteration's write, made after S, reaches L through the back
   edge without passing S.
4. No other invocation can write L's bytes while this invocation runs from S to L:
   - S lies in the then-branch of an if whose condition admits exactly one invocation: `local_invocation_index == 0`, or
     `local_invocation_id.x == 0` with a fixed workgroup size of y = z = 1 (seen through movs, either operand order);
   - every write that may overlap L's bytes in the same barrier segment lies in such a branch too.
   - Segments: the function is split at workgroup execution barriers that carry acquire-release semantics on shared memory
     at workgroup scope. The shader is refused (nothing forwarded) when any execution barrier is nested in control flow or
     lacks those semantics, or when there is a call or a deref access to workgroup memory. Then every invocation crosses the
     same barriers in the same order.

Why this is exact (L reads S's value in every execution):
- By rule 4, within the segment only invocation 0 writes those bytes. L runs only in invocations that ran S (dominance), so
  only in invocation 0.
- Writes from other invocations in earlier segments happen-before S: they precede the barrier that ends their segment,
  whose release/acquire orders them before S.
- Writes from later segments cannot start before invocation 0 reaches the next barrier, which is after L. Rule 2 also
  forbids a barrier between S and L.
- Invocation 0's own writes between S and L are excluded by rule 2, and rule 3 covers the loop case.
- So S is the only write that can be visible to L, and it is visible: same invocation, program order.

What ends a forwarding window: any nir_intrinsic_barrier between S and L (execution, memory-only, subgroup or workgroup scope),
any overlapping or unknown-address workgroup write, and leaving S's loop. A store that does not dominate L (if / else both
storing) never forwards: no phi is built.

## Offline result (fixture built from this tree, captures EXP1969)
- Traversal 97ae4b027aa43c6c, switch off -> on:
  - main lload 70 -> 59, lstore 79 -> 79, instructions 1118 -> 1107, code -88 bytes;
  - halfregs 79 and threads 1024 unchanged; waits 54 -> 54. The waits follow the device loads, which stay.
- Other GM shaders changed (verify against the EXP3048 receipts; only instruction counts move, no register or occupancy
  change):
  - ad199f974b58caf5 / e5ffd902fc968f7a -7;
  - 2286332c1f20788f -2, 6cf11e8ab1db88bf (k49) -2;
  - 10a6b9cc177a1bb3, 23a67e3a04ffee20, 49f23b26a3da7f9d, 83170880bf4cb687 -1;
  - the remaining 73 compared shaders are unchanged, including k48 and m164.
- Independent of SSV: SSV merges stores and I1 removes loads. Neither changes the other's legality, because rule 2 scans
  whatever stores exist.

## Tests (RED -> GREEN by mutation; host only)
- Forwarded with the right value:
  - mode 0: the lane-0 store/load;
  - mode 3: other lanes write the slot only after a top-level barrier;
  - mode 7: the latest of two stores, 0x42;
  - mode 9: component 1 of a vec2 store;
  - mode 13: a local_invocation_index guard in 8x8.
- Kept:
  - mode 1: memory-only barrier;
  - mode 2: other lanes store the slot in the segment;
  - mode 4: no guard;
  - mode 5: lane-dependent address in the segment;
  - mode 6: nested execution barrier;
  - mode 8: if/else stores;
  - mode 10: 16-bit store, 32-bit load;
  - mode 11: the load's loop lacks the store;
  - mode 12: lid.x == 0 in a 64x2 workgroup;
  - mode 14: shared atomic between.
- The switch acts only on exactly "1".
- Real traversal: (70, 79, 1118, 79, 1024) -> (59, 79, 1107, 79, 1024).
- Mutations killed:
  - rule 4 removed (2 failures);
  - barrier not a kill (1);
  - loop rule removed (1);
  - nested-barrier refusal removed (1);
  - unknown-address writer not a kill (1).

## Hardware checkpoint (not run; needs a package)
- First the output gate of our traversal at pos 0-3 with I1 on against Apple m183 (as KIT-SSV). The armcheck uses the
  compile receipt: traversal INSTRS 0x453 (1107), CODE 8026 - 88 = 7938 bytes (0x1f02), from the offline compile.
- Then a per-launch D test in the TRK49T form, off x2 / on x2.
- The switch is read through getenv in the UMD, so the knob already works in any package built from a tree carrying this
  change. No KMD or firmware change.
- Recovery: the kit's rollback to the standing package.
