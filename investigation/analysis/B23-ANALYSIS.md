# B23 analysis: D1 reachability, U4, T1, H1, H2

Date 2026-11-27 (UTC). Read-only, offline. No hardware was run, no code was changed, nothing was committed.

Trees read:
- AppleAgx: `.worktrees/standing` (`gpu/standing-b19c4`, HEAD c96dd5862).
- m1n1: gitlink 882985fb, read with `git show`. Copies are in `uataudit/m1n1/`.
- Asahi: `.local/reference/asahi-linux-asahi/drivers/gpu/drm/asahi` (prefix `asahi:`).
- Ledger: the standing worktree's `investigation/EXPERIMENTS.md` (prefix `EXP:` + line).

Labels: R = read in code or ledger (file:line), I = inferred, U = unknown. AppleAgx paths are relative to `drivers/apple-agx/`.

---

## 0. D1 reachability: call-graph verdict (already reported separately)

**Verdict: MAY BE OPEN.** No KMD check closes the path. The only open question is a dxgkrnl decision that cannot be settled offline.

| # | Gate | file:line | User controls input? | Effect |
|---|---|---|---|---|
| 1 | Adapter caps: VirtualAddressingSupported=1, GpuMmuSupported=1 | `render-admission/src/lifecycle.c:1379-1394`; `shared/include/apple_agx_gpuva_g3_caps.h:85-97` | no | none by itself |
| 2 | Node 0 GpuMmuSupported | `render-admission/src/callbacks.c:662-673` | no | none by itself |
| 3 | dxgkrnl device/context addressing mode (`D3DKMT_CREATEDEVICEFLAGS.LegacyMode`; runtime interface) | `.local/reference/wdk26100/d3dkmthk.h:34` | **yes** (caller's flags) | **U: the deciding gate** |
| 4 | CreateContext flag mask lets VirtualAddressing be absent | `render-admission/src/callbacks.c:466-468`; `render-admission/include/render_objects.h:19-23` | no (dxgkrnl flags) | lets it through |
| 5 | Win32 context-create blob: shape check only | `render-admission/src/callbacks.c:476-489`; `render-admission/src/render_win32_transport.c:233-266` | **yes** | lets it through |
| 5a | Legacy non-Win32 path: closed in the G3 build (legacyQualification FALSE, because the G3 build excludes SubmitQualification) | `callbacks.c:473-475`; `render-admission/scripts/build-driver.ps1:70-71` | no | **closed** |
| 6 | G3 attach ignores the VA flag; a non-VA context gets a patch list | `render-admission/src/gpuva_g3_windows.c:3506-3523`; `callbacks.c:578-583` | no | lets it through |
| 7 | `AdmissionDdiRender`: no G3/VA refusal; Win32 Draw goes to the dynamic build | `render-admission/src/umd_render_windows.c:287-421`; `render-admission/src/render_dynamic_windows.c:299` | yes (command contents) | lets it through (shape checks) |
| 8 | `DxgkDdiSubmitCommand` → `AdmissionDdiSubmitRender` → prepatched adopt | `render-admission/src/paging_windows.c:719-724`; `render-admission/src/submission_windows.c:18-140`; `render-admission/src/gdi_windows.c:223-292` | indirectly | lets it through (shape/scheduling) |
| 9 | `AdmissionExternalBuildJob`: a mixed-batch compute stream gets `VmSlot = 63`; plain render gets slot 1 (U1), or 63 with RetainedSlots off | `render-admission/src/backend_platform_windows.c:5178-5182, 5254-5259, 9694-9698` | yes (CommandVersion) | **lands in slot 63 or slot 1** |

The VA-context route into the same SubmitRender (`gpuva_g3_windows.c:6863-6888`) needs a RenderPacket for that context, and only the Render/prepatch path or the KMD's own paths prepare one. So it is not reachable on its own (I).

History (R, `EXP:2397-2437`): EXP520 tried `LegacyMode=1` on the earlier physical (non-GpuMmu) adapter. The KMD saw unchanged device flags and Render was not entered. That was a different adapter configuration, so it does not settle gate 3 here.

Minimal probe (description only):
- A test process opens the adapter.
- Variant A: create a device with `LegacyMode=1`, then a node-0 context with a well-formed Win32 context blob.
- Variant B: the same without `LegacyMode` (control).
- Record the two statuses and the KMD context-input receipt (`callbacks.c:463-464`), which shows `Flags.VirtualAddressing`.
- Destroy everything. No allocation and no submission.
- A context accepted with VirtualAddressing=0 means OPEN.

Fix regardless of the outcome: when G3 is active, refuse non-VA non-system non-GDI contexts in CreateContext, and remove `VmSlot = 63` at `:5259`.

---

## 1. U4: firmware-read tiler page and block lists in user-writable memory

**What Asahi relies on (R):**
- **The firmware-owned control state never sits in user-writable memory.** `buffer::Info` (counts, `page_count`, `block_count`, `last_page`, `max_pages`, and pointers to the lists) is in `alloc.private`, which is firmware-only. `block_ctl` (`total`, `wptr`) and `counter` are in `alloc.shared`, firmware-only (asahi:buffer.rs:354-357, 362-405). Stats and the kernel buffer are also kernel-shared (asahi:buffer.rs:408-415).
- **Only the two arrays are user-reachable.** `page_list` and `block_list` come from `ualloc_priv`, which is `PROT_GPU_FW_PRIV_RW` in the per-file user VM (asahi:buffer.rs:358-361; asahi:file.rs:405-413).
- **Entries are page numbers inside that same user VM.** The kernel writes `block.gpu_va() >> PAGE_SHIFT` (asahi:buffer.rs:512-519). The blocks are GPU-only allocations from the same file's `ualloc` (asahi:buffer.rs:503-505).
- **The isolation argument is therefore the address space.** A corrupted entry points the tiler at another page *of the same user VM*. On G13 that VM has no kernel half (asahi:gpu.rs:663-669; asahi:mmu.rs:1493-1497).
- Asahi has no code that re-validates entries before a submission (R: no reads of `page_list`/`block_list` outside `ensure_blocks`, asahi:buffer.rs:485-536). It contains no security comment on them (the grep for "security|untrusted|malicious|validate" in buffer.rs, queue/render.rs and file.rs finds only file.rs:359, the VM range check).

**Does the firmware validate entries? U.** No source states it. What is known: the firmware treats out-of-range or exhausted heaps as "out of pages", which leads to a partial render (asahi:buffer.rs:13-17, R). Nothing shows how it handles a page index that is in range but nonsensical, or duplicated entries.

**Our layout (R):** the same split. `APPLE_AGX_G3_PRIVATE_MANAGER.Extents[0..1]` are the page list and block list, and `Extents[2]` is the heap (`shared/include/apple_agx_g3_private_storage.h:14-22`). They are mapped AP_GPU RW in the process private window (`gpuva_g3_windows.c:712-727`). The BM Info/Control/Counter/Misc objects are template objects 1 and 20-22 in the backend arena, reached by the firmware through context 0 (`shared/src/apple_agx_render_template.generated.c:1710, 1729-1731`). They are **not** in the process graph (R). They do sit inside context 63's GPU-RW window, which is D1.

**Assessment:**
- I: CONTAINED for memory isolation, with the same argument as Asahi. The tiler writes go through the process's own slot.
- U: firmware robustness. A hostile list could, at worst, assert the firmware. Under T1 that is a system-level TDR failure (0x116), not a per-process removal.
- Settles it: (a) macOS kext RE (allowed, MEMORY "macOS kext RE allowed"), to see whether Apple keeps these arrays GPU-writable for user contexts; (b) one preregistered fault-injection run that writes garbage into the lists from a test shader and observes firmware behaviour. That second item is a hardware experiment, not part of B23.
- Mitigation: re-write the lists from the KMD's CPU copy before each scene that uses the manager (cheap: 32 blocks / 128 pages, `apple_agx_g3_private_storage.h:11-12`), or map them GPU-RO in the user graph if the firmware only reads them through context 0 (U: whether the hardware tiler itself writes them).

---

## 2. T1: what our TDR path restores for other processes

**Mechanism (R):**
- `DxgkDdiResetEngine` → `AdmissionResetEngineInternal`. It first poisons the owning context (`GpuvaG3Poisoned`) and any kicked G4 successor's context. It freezes dispatch (`SchedulerFaulted`), then waits up to `ADMISSION_RESET_QUIESCE_TIMEOUT_MS` (1000 ms) for the **firmware itself** to end the active job through the ordinary completion path. It reports that fence as LastAbortedFenceId and retires it, then clears the fault (`render-admission/src/scheduler_windows.c:630-680, 684-868`).
- `DxgkDdiResetFromTimeout` pauses the scan-out timeline and runs the same reset for node 0 and node 1. It then sets CompletedFence = LastSubmittedFence (`scheduler_windows.c:964-1000`).
- `RestartFromTimeout` refuses while faulted, otherwise it only resumes scan-out (`:1002-1009`).
- **No path restarts the GPU firmware.** The design comment says so (`scheduler_windows.c:630-643`). The restart mechanism is drill-only and untested (investigation/analysis/TDR-FIRMWARE-RESTART-RECOVERY.md §0.1-0.3; GPU_CURRENT_STATE.md:2557).

**What is restored (R, ledger):** when the firmware ends the job itself (it runs to the end, or a firmware Timeout/Fault event followed by a resume that retires it), only the owning context is lost, and the rest of the system continues.
- EXP2032 drill: resets 2/2 succeeded, the app saw DEVICE_HUNG, DWM and explorer kept their PIDs, and GravityMark rendered normally afterwards (`EXP:69676-69686`).
- Repeated in EXP2034 (`EXP:69759`), EXP2042 (`EXP:70011`), EXP2094 (5/5, `EXP:71286`), EXP2099 (`EXP:71406`), EXP2221 (`EXP:74147`) and EXP2292 (`EXP:75276`).
- Caveat (from the TDR design doc): these drills had the firmware complete the job, so they never exercised a firmware that does not retire (TDR-FIRMWARE-RESTART-RECOVERY.md §1.1, "Controls that do recover").

**What is not restored (R): the whole system bugchecks (0x116, P3 0xC0000483)** when the firmware does not retire the job. TDR-FIRMWARE-RESTART-RECOVERY.md §1.1 lists three failure classes:
- F1: halted, resumed, never retires;
- F2: RTKit crash;
- F3: silent.

These include faults on **unmapped control-stream fetches** (EXP1964/1965 on real workloads, EXP2005/2007 with the injected CDM fault drill: `EXP:68956, 69008`).

**Soft faults (R, `EXP:69189-69194`, EXP2013):**
- Under fault_control 0xb, shader *data reads* of unmapped VA return 0 with no fault event. "Only driver-built control-stream faults remain fatal."
- U: whether shader *writes* to unmapped VA are also soft.
- U: whether every control stream the UMD supplies is validated against the process graph before the kick. The G4 parser proves mappings for named attachments and ranges (`apple_agx_g4_submit.h:66-73`). Stream-internal links were not checked in this pass.

**Classification update for T1:**
- Hang or fault that the firmware retires: GPU HANG RECOVERABLE BY TDR (R).
- Firmware does not retire (F1/F2/F3), including a control-stream fetch fault: system-wide loss, **not** recoverable by TDR today (R). That is a robustness defect reachable from user-written GPU commands wherever the control stream content is user-controlled (I).
- Fix direction (owning layer KMD+firmware session): the timeout-only firmware restart designed in TDR-FIRMWARE-RESTART-RECOVERY.md (stage H1). Until then, make the KMD-side parse of every UMD control stream (links/jumps resolved to mapped, executable process-graph ranges) a fail-closed gate.
- Settles it: an offline audit of the G4 envelope parser for stream links, plus the preregistered H1 hardware stage in that design.

---

## 3. H1: m1n1 broker hardening

### 3a. Exclusive local-page grants

- **Contract.** A local-reserve page (segment 2) has an exclusive grant: one owner at a time. A second owner may join only when the page was first granted in an explicit shared mode with the same allocation identity. This mirrors `REGISTER_SHARED_BACKING` for system pages, where only an owner presenting the exact shared identity may join (R m1n1 `hv_agx_gpuva_v5.c:494-501`). Today the local branch accepts any owner for any page as long as that owner does not already hold it (R m1n1 `hv_agx_gpuva_v5.c:482-487`). The per-page leaf refcount exists already (`local_leaf_ref`, `:39-52`).
- **Where to enforce.**
  - m1n1 `src/hv_agx_gpuva_v5.c:register_backing` (local branch): add a per-page grant mode (none / exclusive owner / shared + identity), stored next to `local_grants`. Refuse OWNERSHIP when another owner holds an exclusive grant, or on an identity mismatch.
  - m1n1 `src/hv_agx_gpuva_v5.c:revoke_backing` (local branch): drop the mode when the last owner leaves.
  - KMD: `shared/src/apple_agx_gpuva_g3_graph.c:AppleAgxGpuvaG3GraphTryLeafBackingEx` passes shared-ness for local pages. VidMm tells the KMD which allocations are shared or opened cross-process (DxgkDdiOpenAllocation).
- **What to test.** m1n1 `tests/hv_agx_gpuva_v5_test.c`:
  - owner B refused on A's exclusive page;
  - shared join with the matching identity accepted, and with a mismatched identity refused;
  - revoke by the last owner clears the mode;
  - existing replays still pass (`tests/g3_vidmm_replay*.c`, `tests/g3_system_lifetime_cases.c`).
  - KMD: a host replay of a DWM-shared local surface.
- **Risk.**
  - VidMm moves and reuses local pages between allocations. The broker must see the revoke before the new grant, which the KMD already orders (revoke refuses while referenced, `:555-558`). A missed revoke would turn into OWNERSHIP refusals: rendering stalls or "unavailable" fallbacks (`apple_agx_gpuva_g3_graph.c:715-728`), not a security loss.
  - The broker ABI version and the KMD must change together (ABI v6 → v7). Broker state memory grows by one byte per local page (65536 pages, `hv_agx_gpuva_v5.h:26`).

### 3b. Deny the backend arena (and non-VidMm local tails) on every grant path

- **Contract.** No user process graph may map:
  - the KMD backend arena: `[reserve + reserve_bytes - BACKEND_BYTES, reserve end)`;
  - the private span except as private backing (already enforced, `:489-491`);
  - the scan-out scratch: the top 128 KiB of segment 2 (`render-admission/include/render_memory.h:46-54`).
- **Where to enforce.**
  - m1n1 `src/hv_agx_gpuva_v5.c:register_backing` (system and shared branches) and `:table_add`: refuse OWNERSHIP if the PA falls in the backend arena.
  - The bounds come from the local-reserve receipt, the same arithmetic as `hv_agx_local_scanout_allows` (R m1n1 `hv_agx_local_reserve.c:26-37`).
  - Pass them in `hv_agx_gpuva_v5_configure_local` (`:402-420`), which today knows only `local_bytes` and `private_bytes`.
  - Optionally add a `grantable_local_bytes` limit so the scan-out scratch tail is refused too.
- **What to test.** m1n1 `tests/hv_agx_gpuva_v5_test.c`:
  - a backend-arena page refused for REGISTER_BACKING, REGISTER_SHARED_BACKING, REGISTER_SYSMEM_BACKING and as a table;
  - the last VidMm page accepted;
  - the first scratch page refused when the limit is set.
  - KMD and host tests that touch the local reserve: `tests/test_g3_kmd_local_reserve.py`, `tests/test_agx_local_reserve_launch.py`.
- **Risk.**
  - Low: no production path maps these pages (I, the KMD only maps VidMm frames and private extents). The risk is an off-by-one in the receipt arithmetic refusing the last VidMm page. Test the boundary on both sides.
  - The context-63 mapping (D1) is published by the KMD's own UAT publication, not by this broker, so this check does not cover it. D1 needs its own fix.

---

## 4. H2: UAT encoder, firmware AP only in context 0

- **Contract.** In every context except the firmware context (`J313_AGX_G2_UAT_FIRMWARE_CONTEXT`), the encoder emits only AP_GPU leaves (`AppleAgxUatGpu{Shared,Private}{ReadOnly,WriteOnly,ReadWrite}`). AP_FW and AP_FW_GPU leaves exist only in the firmware context. This matches Asahi, which uses `PROT_FW_*`/`PROT_GPU_FW_*` only for kernel-VM and firmware objects (asahi:gpu.rs:415-506). The exception is the per-file GPU-FW-private range for firmware-writable user objects (asahi:file.rs:405-413), which we do not need today (U4: our firmware reads the BM lists via context 0, I).
- **Where to enforce.** `shared/src/apple_agx_uat.c:AppleAgxUatProtectionBits`, the context/protection check at `:123-128`. `AppleAgxUatGpuPipelineShared` (AP_FW_GPU, `:113-118`) currently passes for any context. Make it firmware-context-only, or delete it. The same file is compiled into m1n1 (R m1n1 `hv_agx_gpuva_v5.c:3`), so the broker inherits the rule.
- **Caller to change first.** Context 63 maps the template fixed inputs and the shader aliases with `GpuPipelineShared` (`render-admission/src/memory_runtime_windows.c:433-441, 485-492`). Map them with `AppleAgxUatGpuSharedReadOnly` instead (code fetch from AP_GPU RO pages is the Asahi model for user shader code, asahi:file.rs:642-647, I), or retire context 63 under D1.
- **What to test.**
  - `tests/test_apple_agx_uat.py`: an encode matrix asserting UnsupportedProtection for AP_FW/AP_FW_GPU in contexts 1..63, and acceptance in the firmware context.
  - `tests/test_apple_agx_uat_table.py` and `tests/test_apple_agx_render_uat.py`: the context-63 build with the new protection.
  - m1n1 `tests/hv_agx_gpuva_v5_test.c` unchanged (it never requests FW AP).
- **Risk.**
  - Adapter start fails (`memory_runtime_windows.c:433-441` returns STATUS_INVALID_ADDRESS) if the encoder change lands before the caller change. Land them in one commit with the test.
  - U: whether the template fixed inputs must be firmware-readable in context 63. The firmware reads its objects through context 0 (I, `render_template.generated.c:1709-1735` firmware VAs), so it should not need them. Confirm with one boot of the changed package (a hardware checkpoint, later).

---

## 5. Changes to the audit note (task 3)

`GPU-USER-CONTEXT-MAPPINGS-AUDIT.md` was edited so that it holds only what the fixes need:
- the G2 row's hostile-effect text is reduced to the containment statement;
- D1 states the gates and the outcome, without a step-by-step sequence;
- section 5 points to this file for the probe;
- the D1 status and the T1 classification are updated from sections 0 and 2.

## EXP3035: B23A 30.0.3021.0 rejected at validity (2026-11-28)

- **Observation:** every DWM native render without a compute prelude was refused in BeginJobAs before submission.
  - Receipt: SchedulerFaulted 0x40000 | backend_platform_windows.c:8236, "faulted tag 4 line 8236".
  - One engine reset per refusal: 19 by the stop, fences advancing.
  - No GPU fault: Wom1GpuFault absent, RegionC fault_info zero, no firmware halt.
- **Cause:** C10 (c7feb82d6) put APPLE_AGX_G4_PARSE_KMD_SCENE_ONLY into AdmissionG4RenderParseFlags, which is used on every render parse.
  - That includes the BeginJob reparse of the bound image.
  - The bind (render_backend_image.c:368) stores the submission as a v2 header the KMD composes itself (AppleAgxG4ComposeHeaderV2, PROCESS_VA), with the lease kept apart in G4Lease. The KMD therefore refused its own recomposition.
- **Refuted by the receipts:** D1c (no GPU fault anywhere) and U1/U2 (JobSlotRefusals 0; both act after begin).
- **Fix:**
  - b841ab1e5: the bound reparse runs without the flag, and the leased scene is re-proved from G4Lease.
  - f7bf49297: the replays carry the production flags. The v3 private-scene section fails on dda47d3fc at BeginJob (RED) and passes with the fix.
- **Lesson:** a replay that does not carry the production flags does not test the production path.
  - The replays extracted BeginJobAs but not AdmissionG4RenderParseFlags, so ADMISSION_G4_RENDER_PARSE_FLAGS fell back to the shared header default (0u).
  - C10's own test asserted the flag on every parse and so encoded the bug.
  - Rule from now on: any replay of a production path compiles the production functions that select its flags and modes, and at least one section runs with exactly the production values.
- **Consequences:**
  - 3015 stays the confirmed candidate.
  - D1a ships alone first (30.0.3022.0, a7548c18a = 3015 + D1a).
  - The rest of the set follows behind a validity-only first stage.
