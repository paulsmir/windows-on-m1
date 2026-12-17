# Render work items: macOS 15.7.8 (EXP3005) vs ours 13.5 (EXP2997), field by field

GPU line, 2026-11-27. Order: architect, "work-item comparison" (offline, single variable, priced before hardware).
Target: the ~0.9 ms render residual in GM HD, 0.37 ms of it TA (ROW1-REPORT-2 sec. 3).

## Sources and inputs
- Inputs:
  - Apple: EXP3005 a1 PARTIAL-USABLE (`wic-104616-a1.bin`, sha256 1dfb7772…02a4).
  - Apple: EXP3005 a2 FULL (`wic-105035-a2.bin`, d8c1c6fb…a922).
  - Ours: EXP2997 (`wicdump-2997.bin`, f92d00b4…0c05; 36 frames).
- Field names come from the 13.5 layout of m1n1 `proxyclient/m1n1/fw/agx/cmdqueue.py` and `microsequence.py` (m1n1_windows c6d10e04), flattened by `tools/agx_wic_fielddiff.py --make-fieldmap`. Cached map: `.local/analysis/wicdiff/fieldmap-v13_5-g13.json`, 090d7eca….
  - The flattened sizes match our items exactly: WorkCommandTA 0x61c, WorkCommand3D 0x974.
- Semantics:
  - Asahi kernel `drivers/gpu/drm/asahi/queue/render.rs`, `buffer.rs`, `fw/microseq.rs`.
  - Mesa `src/gallium/drivers/asahi/agx_pipe.c` (ZLS strides, rsrc_spec), `src/asahi/genxml/cmdbuf.xml` (Counts, ZLS Control), `src/asahi/lib/agx_helpers.h`.
- Method (`tools/agx_wic_fielddiff.py`):
  - Each side's items become columns: u32 per word over all items of that role.
  - The columns are aligned globally. Equal constants score, equal classes score, and pointers score by their target (a work-item field, the CQ, or an offset into the item).
  - Every 13.5 field is classified SAME / ADDR / TARGET / PRESENCE / VALUE / LAYOUT. 15.7.8 words aligned to no 13.5 field are listed as INSERT.
  - Microsequences are split by each firmware's op table and diffed the same way.
  - Passes are compared like for like by scene key: TA x_max/y_max, 3D tile_count.
- Full outputs (Apple-derived, kept local):
  - `.local/analysis/wicdiff/diff-a2-2997.txt` (3392297e…) — 720p passes.
  - `diff-a1-2997.txt` (8cebe599…) — 720p passes; identical classes to a2.
  - `diff-a1-2997-shadow.txt` (e20f4185…) — 4096² pass.

## 1. Layout of the 15.7.8 items
- **Size:** TA item 0x640 bytes (ours 0x61c), 3D item 0x9c0 (ours 0x974).
  - The size is detected from the next item's header, which follows contiguously in both rings.
- **Common prefix:**
  - TA: identical offsets up to 0x4b0 (struct_2, tiling_params, registers, tpc, microsequence pointer, struct_3 head).
  - 3D: identical offsets up to 0x8f8 (struct_2, struct_1, struct_3, encoder params, JobMeta head).
- **TA inserts:** 4 B at 0x4b4, 0x544, 0x560, 0x5a4 and 0x5c4; 16 B at 0x58c.
- **3D inserts:** 4 B at 0x8fc and 0x91c; 64 B at 0x934.
- **Microsequence:** the same five ops per job on both sides — Start, Timestamp, Timestamp, Finalize, Retire.
  - No added waits, barriers or extra ops.
  - Op sizes:

    | Op | ours | Apple |
    |---|---|---|
    | StartTA | 0x18c | 0x19c |
    | FinalizeTA | 0x84 | 0x9c |
    | Start3D | 0x1ac | 0x1b4 |
    | Finalize3D | 0xb4 | 0xb4 |
    | Timestamp | 0x40/0x3c | 0x40/0x3c |
  - StartTA has an 8-byte pointer inserted before context_id; FinalizeTA has one before struct3_addr.
  - The 15.7.8 op numbering is: StartVertex 0x05, FinalizeVertex 0x06, StartFragment 0x07, FinalizeFragment 0x08, Timestamp 0x80000003/0x03, RetireStamp 0x40000002.
  - **ROW1's hypothesis (b) is excluded:** a fixed per-render cost from microsequence op count or waits does not exist on 15.7.8.

## 2. Field classes
### (a) Version layout only
- The inserts listed in section 1.
- The 15.x-only words:
  - a slot copy in TA unk_3e8[0] and 3D struct_1 pad[0], equal to buffer_mgr_slot;
  - a stamp pointer and value copy in 3D unk_buf2.unk_0/unk_8;
  - an extra pointer in StartTA/FinalizeTA.
- The Timestamp op's unk_addr: ours 0xdeadbeef, Apple a pointer.
- Microsequence size fields, restart_branch_offset, and the Finalize3D tail.

### (b) Scene or content dependent
- All buffer and VA pointers: TVB, depth/stencil, scissor, depth-bias, VDM stream, pipeline addresses.
- Event, stamp and uuid values, buffer_mgr_slot, context_id (5 vs 3).
- Bookkeeping that Apple numbers and we leave constant: counter (ours TA 1, 3D 0; Apple and Asahi increment), submission_id, encoder_id, StartTA unk_48.
- The per-pass ZLS sets on the shared 720p passes are identical:
  - 0x80044: Z store;
  - 0x88044: Z load + store;
  - 0xc0154: Z+S store.
- The vertex/fragment sampler heap (sampler_array/count/max):
  - Apple binds a 12-entry hardware sampler heap in TA and 3D; ours binds no heap (count 0, max 1).
  - This is a binding-model and compiler difference, not a job parameter. The firmware only programs a base register, so the price is 0.
- Helper program (scratch) on Apple's extra 720p pass: Apple's compiler spills there, ours does not.

**Identical on both sides, main and 4096² passes** (the TA parameters ROW1 suspected):
- tiling_params (all 13 words) and TA tiling_control 0xa041.
- utile_config (0xa000) and ppp_multisamplectl (0x88).
- iogpu_unk_54/55/56, unk_48/50.
- 3D tile_blocks, merge_upper, tile_count, tile_config, mtile stride, isp_ctl 0xc000, samples.
- pipeline_base, unk_140/158/118.
- Depth dimensions and clear values.

### (c) Real parameter differences

| # | Field (13.5 name / Asahi name) | Ours | Apple 15.7.8 | Asahi | What it controls (source) | Price per GM frame |
|---|---|---|---|---|---|---|
| C1 | 3D bg / eot / partial_bg / partial_eot `rsrc_spec` (m1n1 pipeline_bind) on the depth-only 4096² pass (R7) | 0xffff1012 / 0x1012: 1 uniform group, 1 texture group (8 states), 1 preshader group (16 regs) | 0x2: 1 uniform group, no texture, no preshader | mesa: the counts of its own meta programs (like ours) | Resources loaded for, and the preshader run with, the per-tile background and end-of-tile USC programs (genxml `Counts`; agx_pipe.c 1361-1376). R7 has 16384 tiles. | I: 0.03–0.15 ms. The ceiling is R7 3D excess: ours R7 3D is 0.30 ms and Apple R7 total is 0.24 ms (ROW1-2), so the excess is ≥ 0.06 ms. The 720p passes have 920 tiles each, ~0.005 ms (they also differ: Apple bg 0xffff8212/0xffff8002, ours 0xffff1212/0xffff1012; Apple eot 0x12, ours 0x1012). |
| C2 | TA `tvb_size` = Asahi `tpc_size` | 0x4000 on every pass | 0x3000 (720p), 0x20000 (4096²) | `4*tpc_mtile_stride*mtiles*layers*clusters` (render.rs 117-121): 0x3000 and 0x20000 | Size of the TA tail-pointer cache buffer. The hardware gets the address (TE_TPC_ADDR) and the stride from tiling_params, which match Apple. The size is used by the firmware only; its consumer is unknown. | 0 in steady state, because the hardware path is equal. On R7 our value is 8x under the formula: a latent fault if the firmware saves or clears the TPC (preemption, partial render). Conformance item. |
| C3 | TA struct_2 `unk_f0` = Asahi `vtx_unk_f0` | 0x20 | 0x1c | 0x1c + align(meta1_blocks, 4), with meta1 = 0 on single-cluster G13 → 0x1c | G14X register 0x1c9a8; Asahi comment "+ meta1_blocks? min_free_tvb_pages?" | 0 unless a TVB overflow / partial render occurs. If it is a min-free threshold, ours triggers 4 pages earlier. |
| C4 | TA struct_2 `core_mask` | 0xffffffff'ffffffff | 0 | gpu.core_masks_packed(), real CORE_MASK (0xfe on J313) | Cores the TA work is distributed to (Asahi). Apple 15.x leaves it 0. | Unknown. B8 is already built (B6L 2940) and has not run (ROW1-2). |
| C5 | 3D struct_3 `unk_290` | 0x04040404 | 0 | g14_unk: 0x4040404 on G14 only, 0 on G13 | Unknown | Unknown. Ours carries the G14 value on G13. Conformance item. |
| C6 | 3D `aux_fb.width/height` (struct_2 and struct_3) | 16 x 16 | framebuffer px: 1280x720, 4096x4096, 2880x1800 | `cmdbuf.width_px/height_px` (render.rs 613-621) | Dimensions of the 0x8000-byte firmware aux framebuffer (AXFB); use unknown | Unknown. Asahi sets it like Apple. |
| C7 | Start3D `attachments` / `num_attachments` | 2-5 (720p), 1 (4096²) | 0 or 2 (720p), 0 (4096²) | mesa: one entry per bound surface | Microseq `has_attachments`: the firmware checks DCMP error bits per attachment ("bits 2,3: 1=ktrace 2=log 3=panic", fw/microseq.rs 240) | ≤ 0.01 ms: a few register reads per job, 8 jobs per frame |
| C8 | Timestamp requests: ts_pointers start/end, user_ts_pointers, client_sequence | Set on every TA and 3D job | User ts 0; end 0; start set on 3D only | Set on every job (kernel timestamps) | Firmware timestamp writes at job start and end | ≤ 0.01 ms (16 writes per frame) |
| C9 | ZLS layer strides: z/s load/store/partial stride and comp_stride | mesa form `((pages-1)<<14)\|1` and `(lines-1)<<14` | 0 | mesa form, like ours | Per-layer stride for layered depth/stencil (agx_pipe.c 1287-1338) | 0: every GM pass is single layer |
| C10 | 3D shadow `depth_flags` (zls_ctrl) bit 0 | 0x80044 | 0x80045 | mesa never sets "Unknown 0" (agx_helpers.h) | genxml ZLS Control bit 0 "Unknown 0" | Unknown. Asahi is like us. |
| C11 | 3D shadow `tib_blocks` / `sample_size` (struct_1 unk_2c, struct_3 aux_fb_unk0 / unk_378) | 0 / 0 | 4 / 8 | blocks_per_utile / sample_size_B | Tile-buffer allocation per tile | ≤ 0: a smaller allocation can only raise occupancy. Ours has no colour attachment. |
| C12 | `no_clear_pipeline_textures` (struct_6 unk_34), `flush_stamps` (struct_7 unk_24), encoder_params unk_8 | 1 / 1 / 0 | {0,1} / {0,1} / {0,1} | 1 / last render of submission / 0 | Unknown / stamp flush per command buffer / unknown | ~0. Every one of our jobs is its own submission, so flush_stamps=1 matches Asahi. |

**Unknown means unknown:**
- The consumers of C2, C5, C6 and C10 and the exact semantics of C3 have no primary source. They are not given semantics here.
- The prices of C4, C5, C6 and C10 cannot be bounded offline beyond "≤ the pass's excess".

## 3. Job structure (KSEQ doorbells; 3D on Apple runs without its own doorbell)
- **Apple** (a1, 3279 frames): median period 17.1 ms.
  - The CPU submits each frame in a 3.0–3.4 ms burst of 18–19 doorbells: compute (0x0a) ×13–14 and TA (0x08) ×5.
  - Dominant order: `c×8 T c×3 T c T T c T` (1752/3279; the next one adds one compute).
  - There is no 3D doorbell. The 3D ring advances after each TA through the firmware's own TA→3D barrier.
  - Priority group 2 (doorbells 0x08 vertex / 0x0a compute), already in ROW1.
- **Ours** (2997): 4 renders per frame, each kicked as compute (6), then 3D (5), then TA (4). We kick the 3D before its TA (EXP2987), priority group 1. Compute goes as 4 KMD submissions (C0 C2 C4 C6) against Apple's 13–14 encoders.
- **Render passes per frame:**
  - Apple: four 1280x720 3D passes, the 4096² depth-only pass, and an occasional 2880x1800 pass (4/40 in a2, 1/64 in a1; a full render with its own TA, x_max 2879).
    - The four 720p passes are the three we also have (ZLS 0x80044, 0x88044, 0xc0154) plus a fourth: ZLS 0x8044 (Z load only, no store), with a fragment helper program.
    - (I) That is the 5-TA frame of EXP2915 (R1 R3 R5 R7 + e17).
  - Ours: three 720p passes plus the 4096² pass.
  - Apple does strictly more render passes, so pass count is not where our excess comes from.
- **TA overlap:**
  - Apple's TA doorbells sit between compute doorbells; the last three TA go within ~0.5 ms (`T c T T c T`). The TA of a later render is queued while earlier compute and 3D are still pending, and the firmware barriers order them.
  - Our KMD submits each render after its compute. In the EXP2997 traced run (29 ms frames) the kicks were 2–5 ms apart. That run cannot show whether the GPU overlapped them; its timing is not representative.

## 4. Conclusion and the one to test first
- The TA job parameters and the microsequence equal Apple's on both pass types, except C2, C3 and C4:
  - C2 has an equal hardware path;
  - C3 is inert without TVB overflow;
  - C4 is unknown and its test is already built.
- So the firmware job parameters do not explain the 0.37 ms TA excess, unless C4 does. The remaining owners are the vertex/VDM content (b) and the memory path that also gives compute its 1.13 ratio.
- **Test first: C1.**
  - What: tile programs of the depth-only pass. For a render with no colour attachment, use a background / end-of-tile program shaped like Apple's (Counts 0x2: no texture state, no preshader).
  - Why first: it is the only (c) item with a concrete per-tile mechanism on the pass with the largest ratio (R7 ≈ 2.1x Apple), and it has a bounded price: 0.03–0.15 ms per frame, ceiling = R7 3D excess ≥ 0.06 ms.
  - Single variable: depth-only pass tile programs, one UMD switch.
  - Offline gate: depth buffer bytes of the 4096² pass identical with the switch on and off; the output gate comes before any timing.
- **Conformance items without a performance price:** C2 (per-pass tpc_size from the Asahi formula), C3 (0x1c), C5 (0 on G13), counter increment. Each is cheap and can carry a later package as its own variable, not as a performance lever.
- C4 stays the existing B8 candidate.

## Correction 2026-11-27 (C1 withdrawn before any build; the table above is kept as written)
- Primary source missed in the first pass: mesa `src/asahi/genxml/agx_pack_header.h`.
  - `__gen_to_groups()` cannot represent zero ("Zero is not representable, clamp to minimum": 0 -> 1 group).
  - `__gen_from_groups()` decodes a field value of 0 as the maximum: `group_size * (1 << length)`.
  - mesa's own precompiled launch says `texture_state_register_count = 8 /* same encoding as 0 */`.
- So our 0x1012 / 0xffff1012 (uniform 1, texture 1, preshader 1 group) is mesa's encoding of "none or a few":
  - `agx_build_bg_eot` (gallium agx_state.c 3053-3245) packs nr_tex = 0 and no preshader for a batch without colour attachments, and the packer turns each 0 into 1 group.
  - Apple's 0x2 leaves those fields 0. Under the genxml reading that is the maximum, not none; what the hardware does with 0 is not documented.
- The C1 mechanism ("ours loads 8 texture states and runs a 16-register preshader per tile that Apple does not") is therefore not supported by the evidence.
  - Both sides launch a per-tile background and end-of-tile program on the 4096² pass (Apple's addresses are non-zero too).
  - The remaining field differences are encodings: the upper 16 bits 0xffff on our background spec, mesa `cfg.unknown = 0xFFFF` for non-store programs, and the 0 vs 1 group fields.
- **C1 revised price: about 0 (I).** Not a lever and not a hardware experiment.
  - What could still differ is program content, not counts. Offline check before any change: disassemble our depth-only background / end-of-tile programs (expected: no tile-buffer work, a stop).
  - A program that does real work there would reopen C1 with a measured instruction count.
- **First hardware test after this correction:** none from this diff on performance grounds.
  - C4 (core_mask, package already built) is the only remaining (c) item whose price is not bounded at ~0.
  - The conformance set (C2, C3, C5, C6) stays a conformance item.

## C1 closed (architect 2026-11-27: "close or reopen C1 from the disassembly")
- The tile programs our D3D12 path uses are mesa's (agx_win32_asahi_batch.c captures `drm_asahi_cmd_render` bg/eot/partial programs built by gallium `agx_build_bg_eot`).
- For a render without colour attachments every `key.op[rt]` is `AGX_BG_EOT_NONE`.
- `agx_get_bg_eot_shader` (src/asahi/lib/agx_bg_eot.c 182-201) builds an end-of-tile shader only when some op is `AGX_EOT_STORE`. Otherwise both the background and the end-of-tile slot get `agx_build_background_shader` with no `nir_store_output`, i.e. an empty fragment program (105-140).
- `agx_build_bg_eot` then packs nr_tex = 0, no sampler, and the empty program's push_count / nr_preamble_gprs, which the genxml packer clamps to one group each: our 0x1012.
- The programs are generated at run time, so there is no binary to disassemble offline. The NIR is empty by construction (S). The compiled code is the compiler's minimal fragment program for an empty shader (I: a stop).
- **Verdict: C1 CLOSED, no per-tile work on the depth-only pass beyond the launch itself, which Apple also pays.** Not reopened.

## Job-structure price (architect item 5; EXP3005 / EXP2997 doorbell timestamps only)
- **Apple** (a1, 2335 frames of the two dominant patterns):
  - the frame's 18-19 doorbells go out in a 3.09 ms burst (median kick-to-kick 0.16 ms);
  - each TA doorbell follows the compute doorbell before it by a median 0.159 ms (p90 0.285 ms);
  - the 3D has no doorbell; the firmware starts it behind the TA.
- **Ours** (EXP2997, 144 render triples): compute, then 3D after a median 3.39 ms, then TA 1.09 ms later. That is 4.43 ms from compute doorbell to TA doorbell, in a traced run with 28.6 ms frames.
- **Arithmetic:**
  - The only GPU work our order can lose against Apple's is TA beside the preceding compute. The 3D cannot overlap there: Apple's 3D waits on the compute output too (GMCPU-ANALYSIS correction of 2026-11-26).
  - Per pair, the hideable time is min(TA span, the compute's remaining span after the TA doorbell).
  - Apple's TA doorbell lands 0.16 ms into the preceding compute, so its TA can hide almost all of itself.
  - Ours lands 4.43 ms after the compute doorbell. GM's compute jobs run 0.6-0.9 ms, so in this run our TA never overlaps compute.
  - Therefore the cost of our order is the TA span of the pairs Apple overlaps: R5 to_ta 0.19 ms + R7 0.18 ms of ours. Against Apple's own pairs (c15/R16, c19/R20) the bound stays **≤ 0.22 ms HD**.
  - **The new data do not move the bound.** They confirm only that Apple's submission order makes it reachable and ours, as captured, does not.
- **3D doorbells:** ours rings 4 per frame that Apple does not. We ring the 3D before the TA (EXP2987), and the 3D waits on the TA barrier in firmware, so the doorbell adds no GPU-visible time. CPU cost is one MMIO write plus a firmware ring scan per job, µs-scale: **≈ 0 ms/frame**.
- **Caveat:** EXP2997 is a traced dump run (28.6 ms frames). The 4.43 ms is a CPU replay figure (EXP2985: 9.9 ms CPU per Execute), not a production gap. The standing-run TA doorbell timing is unmeasured.
- **No package** (architect). The lever, if pursued, is submit order: TA submitted beside the compute of the same Execute, which needs the C84 ingress work and R6's dependency answer first. Bound 0.22 ms.

## Compute work items (architect 2026-11-27 item 1)
- **Capture:**
  - EXP3005 a1 holds exactly one Apple compute item: ring 9, item 1, one submission = a type-3 RunCompute plus a type-4 barrier, 12 pointee reads of 0x200, no 2 KiB read.
  - a2 captured no compute ring (rings 7 and 8 only, safe preset).
  - Ours (EXP2997): 144 type-3 items, 36 per position C0 C2 C4 C6.
  - One Apple item gives one value per field: "varies" on our side only, and Apple's spread is unknown.
- **Layout:**
  - Apple RunCompute is 0x340 bytes (ours 0x320). Identical offsets up to 0x2a4; inserts of 4 B at 0x2a8 and 20 B at 0x2e8.
  - 15.7.8 compute ops: StartCompute 0x0b, FinalizeCompute 0x0c (13.5: 0x29 / 0x2a, a 0x1e shift; render ops shift 0x1d). StartCompute is 8 bytes longer.
  - Apple's microsequence is 0x280 bytes, so the 0x200 read cuts the FinalizeCompute body.
  - Full output: .local/analysis/wicdiff/diff-a1-2997-compute.txt.
- **(c) items:**

| # | Field | Ours | Apple | Asahi | Price |
|---|---|---|---|---|---|
| K1 | compute_info helper_cfg / iogpu_unk_40 (+0xc0 / +0xd0) | 0 / 0. Our C0 and C6 run a helper program (0x11e81) with both 0 | 0x40 / 0x1c with its helper (0x41) | helper.cfg (mesa: preamble scratch << 16, its `|= 0x40` commented out) / 0. compute.rs comments: "0x40 if internal program used", "0x1c if internal program used" | ~0 (I). The helper positions show the lowest per-job ratios vs Apple (C0 1.08, C6 1.10 against C2 1.16, C4 1.21; ROW1-2), so the helper path is not an excess source. Semantics unknown. |
| K2 | encoder_params unk_mask (+0x270) | 0 | 0xffffffff | 0xffffffff | 0: CM-1, tested on hardware and rejected (ROW1-2) |
| K3 | encoder_params sampler heap (seq_buffer / count / max) | none | 12-entry heap | cmdbuf.sampler_heap | 0: binding model, as render |
| K4 | StartCompute attachment list | 0 entries | 5 entries | from the submission | ≤ 0.01 ms: firmware DCMP error checks |
| K5 | timestamps (ts / user ts pointers) | set | user ts 0, end a global | set | ≤ 0.01 ms (as C8) |

- Bookkeeping fields (counter, encoder_id, stamp slot, evctl_index 2 vs 0) are (b), price 0.
- **Verdict:** no compute work-item parameter carries the ~1 ms compute residual. This agrees with the proportional per-job ratios (1.08-1.21) that ROW1-2 found.
- **Capture change for a real compute diff** (m1n1 line, one variable against the a2 safe preset): WIC_RINGS=9 only, WIC_N=40, everything else unchanged.
  - WIC_SUB_BYTES stays 0x200, so the FinalizeCompute body stays cut. A full microsequence needs 0x400, a separate later variable.
  - Why ring 9 stopped at one item in a1 (53931 compute doorbells in 120 s) is for the m1n1 line to read from its WIC ITEM lines.

## Note 2026-11-27: WIC item order is void (m1n1 v15 parse paired some rings with the wrong write-pointer cells)
- **Item order and "newest item" are void.** Captured ring-7/8 items are real, but not the newest and not in order.
- **What still stands:**
  - Every field value in the render and compute diffs. They come from item content grouped by scene key (TA x_max/y_max, 3D tile_count), never from item order.
  - The job-structure section and its price (77aed0079). They use only the KSEQ doorbell timestamps: frame bursts, the `c×8 T c×3 T c T T c T` order, TA 0.159 ms after the compute doorbell before it, and no 0x09 doorbell. 0x0a = group-2 compute holds by the doorbell encoding (pipe | group << 2), as the m1n1 line now confirms.
- **Downgraded from R to I:** "the 2880x1800 pass is occasional (4/40 in a2, 1/64 in a1)" and the per-kind shares of the sampled 3D items.
  - Those are sample proportions of a capture that is neither ordered nor uniform.
  - The pass set (four 720p ZLS kinds, 4096², 2880x1800) is still R as content: each kind exists. How often each occurs per frame is not established.
  - The Metal per-frame structure is R from the Metal hazard trace (MACOS-20261105-hazard, 300/300 command buffers): 11 compute + 5 blit + 5 render encoders.
- No statement in the render or compute diff uses a per-frame item count or a pass sequence taken from captured item order.
- The single Apple compute item stays the only one until the fixed capture (GM, runtime-derived ring→cell map).
