# Depth and stencil clears that were a pass with no draw

Status: the stencil part is written and tested offline, not run on the machine. The full clear is not written.

Stopped here on 2026-12-29 (sound goes first). Open before a package: the full Windows compile (only the changed files had
a syntax check), and the wide test run, which was ended at 285 of 344 modules: 8 failed, all 8 fail on the base too;
modules ended by the time limit (`test_apple_agx_win32_pipe_screen`, `test_code_spares`, `test_g4_paging_bulk`) were not repeated.

Portal 2 (EXP3436) records two kinds of full-size passes without a draw (12,480 presents, 37,980 executes, 291,219 passes):

| Pass | How often | What follows |
|---|---|---|
| depth and stencil clear | 13,427, 1.08 per present | 91.2 % overwritten by the next whole clear, always in a later Execute and a later present; 0 % overwritten in the same Execute; 8.8 % used in the same Execute |
| stencil clear | 6,934, 0.56 per present | 100 % used in the same Execute, 97.1 % by the very next pass |

## 1. What must force a pending clear out

"Pending" is a clear that is in no render batch yet. Line numbers: `O` = `mesa/winsys/agx_d3d12_windows.cpp`, `D` =
`d3d12/agx_d3d12_ddi.cpp`. The occlusion resolve (`owner_occlusion_order`, `owner_occlusion_drain`) is kept pending in the
same way, so its places are the list to start from.

| Event | Where | Why |
|---|---|---|
| read by a draw or dispatch, slot or table | O:6849 for tables; slot views are not covered by the occlusion code, which only knows buffers | the shader reads memory |
| bound as depth target, any level or layer | `AgxD3d12OwnerDraw`, not covered today | the pass loads memory; another level or layer is another clear |
| copy, map, resolve | O:2764, 2796, 2797, 5982, 4677; texture to texture copy and resolve not covered today | reads or partly overwrites |
| clear of a part, UAV clear | O:4252; rect clears not covered today | order of writes |
| barrier | O:4552 (buffers only); texture barriers are not replayed at all | aliasing: other resource, same memory |
| present | O:4936 | the picture may depend on it |
| query | O:4449, 4669 | order of the batches that count |
| discard | D:5740 does nothing | could drop the clear, needs no write |
| freeing | O:2740, 2112 | the clear can be dropped, its pointer must go |
| residency | D:1984, 1990 do nothing here; the kernel pages the memory | must be written before the memory can leave |
| device removal | O:4486 drops the work of a faulted context | nothing to write, the pointer must go |
| end of the list | none: lists are replayed at Execute | a pending clear may cross lists of one Execute |
| **end of Execute** | O:4563-4564, called at D:9447 and D:9674 | see below |

The driver is not told of a fence signal: `pfnSignalFence` is rejected (D:11698) and the runtime signals by itself. After
the end of an Execute another queue, another process (shared heap, D:3142) or the processor may wait for that signal and
look. So the end of Execute is the last point at which the driver can still write, and it forces everything out.

**What that leaves of the full clear:** the overwriting clear comes in a later Execute in every case, so dropping the dead
clear wins nothing. The 8.8 % that are used in the same Execute could become that pass's load-time clear: 0.09 per present
at 0.29 ms, about 0.03 ms. Not worth the list above. Two other ways, neither written:

- Keep it pending per resource across Executes for depth buffers that are private to one device and queue, not placed and
  not shared; whoever uses the resource next writes it first. Wins up to 0.29 ms per present. It breaks the rule "nothing
  pending beyond the end of Execute" and rests on knowing every later user.
- Let the next pass of the same size without depth carry the clear (step 2 of the pass-join page). Saves the pass, not
  the store of the depth buffer. Not measured.

## 2. The stencil clear, written

A stencil clear ahead of a draw becomes the clear value of the stencil plane of that draw's pass. It is never pending in the
sense above: it goes into the open batch at once, and everything that submits that batch writes it.

- Depth and stencil are loaded, cleared and stored by separate bits (`agx_pack_zls_control`, `asahi/lib/agx_helpers.h`;
  `batch->load & ~batch->clear`, `agx_pipe.c`). OpenGL clears one plane of an open pass in the same way.
- Condition: no draw of the open pass has used stencil (`AgxWin32AsahiClearIsFast`). Otherwise the clear has its own pass.
- The clear applies ahead of all draws of the pass. Those before it did not use stencil, so they cannot tell. In 98.4 % of
  the cases the pass before the clear has the same targets, so that pass, the clear and the pass after it become one.
- New risk: the clear's own pass also put the depth of earlier draws into memory. `agx_batch_reads` does not submit the
  batch that asks. So a pass that took such a clear ends ahead of a draw that can read one of its targets, by slot or by
  table, with the check of the pass-join change ("Joined views: read" in the receipt).
- A joined pass (sRGB and linear view) goes on over a stencil clear: there is no colour to encode.
- Switch: `APPLE_AGX_STENCIL_CLEAR_JOIN=0` (exactly) is the code of before. Independent of `APPLE_AGX_PASS_JOIN`.
- Receipt: `measure-d3d12-pass-end` with clear mask 2 and draws; the passes with clear mask 2 and no draw disappear.

Expected: 0.68 passes per frame at 0.19 ms (study window of 5,702 frames), 0.13 ms per frame. The load and store saved
when the passes around it become one come on top; not measured.

## 3. Test order on the machine

1. `tools/passjoin/run.sh` with the probe of this branch: step `PASSJOIN`, now with the case `stencil-clears` (stencil
   test, counting up, depth and stencil compared). The second arm has both switches off. The verdict needs a pass with
   draws that holds a stencil clear with the switches on, and none with them off.
2. The Portal 2 replay with only this switch changed. Passes with clear mask 2 and no draw should fall from 0.56 per
   present to about 0.02.
