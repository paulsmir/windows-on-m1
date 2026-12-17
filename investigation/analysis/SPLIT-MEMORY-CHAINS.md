# MC1: one scheduler memory chain per address space (GPU line, 2026-12-02, offline; I-class)

Switch: APPLE_AGX_SPLIT_MEM_CHAINS=1 (exactly "1"; read once per process). Default off.
Code: drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py, projected into agx_pressure_schedule.c create_dag. The
pinned pass and the RC96 second pass both build their DAG there.
Tests: tests/test_d3d12_split_mem_chains.py (fixture --synthetic-mem-chains=0..5 and the real captures).

## Sources
- Pinned Mesa 9aa1215f agx_pressure_schedule.c create_dag (lines 52-59, 84-96): one `memory_store` chain that every load,
  store, atomic and barrier serializes into, plus `memory_load` (atomics and barriers) that stores depend on.
  - So a device_load cannot be scheduled above any earlier local_store (threadgroup memory) or stack_store.
- agx_opcodes.py, the schedule classes:
  - load: device_load, local_load, stack_load, image_load;
  - store: device_store, local_store, stack_store, stack_adjust, image_write, block_image_store;
  - atomic: atomic, local_atomic;
  - barrier: threadgroup_barrier, memory_barrier, image_barrier_*, wait_pix, signal_pix, the *_barrier forms.
- Upstream main not checked: gitlab.freedesktop.org refuses automated fetches (Anubis), and the GitHub mirror repository is gone.
  The pinned tree is the reference.
- Observed (LOAD-CHAIN-MODEL.md 8fbee11d0): the traversal's lane-0 entry stores each loaded value to threadgroup memory before
  the next independent device load, so it pays load -> wait three times where m183 issues the three loads together.

## Owning layer
The UMD compiler backend (projected Mesa), all shader stages. No KMD, firmware or ABI change.

## Rule (switch on)
- Chains: device, local, stack.

| class | ops | chain |
|---|---|---|
| device | device_load, device_store, atomic, image_load, image_write, block_image_store | device |
| local | local_load, local_store, local_atomic | local |
| stack | stack_load, stack_store, stack_adjust | stack |
| everything else with schedule class load / store / atomic (none today) | | every chain |
| barrier class (all barriers, wait_pix / signal_pix) | | every chain |

- Within a chain the original rules hold unchanged:
  - a store depends on the chain's last atomic / barrier;
  - loads, stores and atomics serialize in the chain, so loads keep their order among themselves;
  - an atomic and a barrier also serialize the chain's atomic/barrier link.
- An op that joins every chain (barrier, unknown) is ordered against every chain on both sides. Discard-like ops
  (sample_mask, zs_emit) depend on every chain's last store.
- Switch off: the original code runs (the off branch is the pinned text), so the off compile is byte-identical to today's.

Legality:
- Device memory (buffers and images through the UAT), threadgroup memory (local_*, on-core) and the stack (stack_*, per-thread
  scratch) are disjoint storage on AGX. No address in one space names a byte in another, so reordering accesses of different
  spaces cannot change any value read or written.
- Device loads and device stores of possibly aliasing buffers keep their mutual order: they share the device chain. No
  per-buffer chains are attempted.
- Atomics, and anything whose side effects other threads can see, stay ordered with barriers:
  - a barrier joins every chain, so no memory op of any space crosses it;
  - an atomic is ordered within its own space against all loads and stores of that space;
  - visibility to other threads goes through barriers, which still order everything.
- Image ops and texture loads: image_load is in the device chain; texture_load has schedule class none (read-only, already
  freely reordered by Asahi).
- RC96 second pass: it uses the same create_dag, so it sees the split graph. Its keep rule is unchanged: thread count, spills
  and scratch kept, at most +1/32 instructions, otherwise the pinned result.

## Tests (RED -> GREEN by mutation)
- Fixture modes:
  - 0: device load B after the threadgroup store of load A: B moves above the store only with the switch on.
  - 4: the traversal entry shape: with the switch on, all four loads issue before the first threadgroup store.
  - 1 / 2 / 3: a device store, a workgroup barrier or a device atomic between: B stays after it in both settings.
  - 5: three stored loads, a barrier, three more loads: exactly three loads on each side of the barrier in both settings.
    This is the case where crossing would pay.
- The switch acts only on exactly "1".
- Real captures:
  - traversal 97ae4b027aa43c6c (1118, 54 waits, 79 halfregs, 1024) -> (1114, 50, 79, 1024);
  - k48 a8260e4297efffb3 and k49 6cf11e8ab1db88bf unchanged.
- Mutations killed: local ops in the device chain (3 failures); device_store in the stack chain (1); a barrier joining only
  the local chain (1, mode 5); the switch always on (3).
- Surviving by design: device_store unclassified. It then joins every chain, which is more conservative, not illegal.

## Static result (offline production compile vs Apple; LOAD-CHAIN-MODEL.md)
- Traversal region 1: exposed waits 20 -> 16 (m183 13); the entry path goes from 3 exposed latencies to 1 per workgroup.
- Traversal loop, k48, k49: unchanged (no threadgroup store between their loads). Their wait excess has another cause.
- All 82 GM kernels: 5 change, exposed waits 1370 -> 1363 in total, no thread-tier change (33603dd6: 33 -> 39 halfregs,
  still 1024).

## Hardware path
- The 3017 replace path cannot take our own binary as it is: our preamble lies after main (BAD_LAYOUT), and the swap drops
  rodata (traversal 89 halfwords).
- An "ours-as-AGXR" builder (preamble relocated before main, a stub writing the rodata constants into their uniforms) or a
  replace header v2 is needed.
- Decision: wait for MTW1 (EXP queued), which measures the same entry exposure in reverse. EXCLUDED means MC1's gain is under
  0.03 ms per frame and needs no kit.
- Result 2026-12-02: EXP3058 MTW1 EXCLUDED (D_frame 0.0136 ms, bounds [0.0094, 0.0176]); MC1 is worth about 0.014 ms per
  frame. It stays as a small correct improvement for the switches package; no ours-as-AGXR kit for MC1 alone.
