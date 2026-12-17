# GPU user-context mappings audit (AppleAgx, read-only)

Date 2026-11-27 (UTC). Read-only source audit. No hardware was run, no code was changed, nothing was committed.

Trees read:
- AppleAgx: `.worktrees/standing`, branch `gpu/standing-b19c4`, HEAD `c96dd5862`.
- m1n1: the standing worktree's gitlink `882985fb` (`m1n1_windows`), read with `git show`. Copies are in `uataudit/m1n1/`. The bench m1n1 named in GPU_CURRENT_STATE (brokerlock lineage) was not checked separately. A `git diff 882985fb 0467d900 -- src/hv_agx_gpuva_v5.c` printed nothing (U: either the files are identical or the commit is not in this repo).
- Asahi: `.local/reference/asahi-linux-asahi/drivers/gpu/drm/asahi`.

Labels: **R** = read in code (file:line), **I** = inferred, **U** = unknown. Paths are relative to `drivers/apple-agx/` unless they start with `m1n1:` (the broker sources at 882985fb) or `asahi:`.

Premise (R): `mesa/winsys/agx_win32_d3d_robustness.h:204-211, 293`. Root-descriptor accesses (`ACCESS_IN_BOUNDS`) carry no bound check, so a shader can load or store at any VA in the TTBR0 of the slot it runs in. That is normal for any D3D12 driver. Isolation therefore has to come from what is mapped in that slot.

---

## 0. The isolation mechanism as built

| Property | Evidence |
|---|---|
| Each user process gets its own UAT root (process graph). The KMD asks m1n1 for every change through broker ABI v6. | R `shared/src/apple_agx_gpuva_g3_graph.c:640-760`, m1n1:`hv_agx_gpuva_v5.c:432-457` (create) |
| User slots have **TTBR1 = 0**. `lease` writes `(root_pa \| 1 \| slot<<48, 0)`. `check()` taints the broker if any occupied user slot has a non-zero high word. | R m1n1:`hv_agx_gpuva_v5.c:745-748`, `:186-196`; `hv_agx_retained_platform.c:106-113` (`write_slot` refuses `high != 0`) |
| User leaves can only be **AP_GPU** (GPU-only) RO or RW, uncached (`SHARED_INNER_NC`), non-global, encoded by m1n1 and never by the KMD. | R m1n1:`hv_agx_gpuva_v5.c:645-649, 693-697`; encoder `shared/src/apple_agx_uat.c:83-100, 130-141` |
| The encoder refuses firmware AP values (`AP_FW`, `AP_FW_GPU`) in non-firmware contexts. The one exception is `GpuPipelineShared` (`AP_FW_GPU`), which is legal in any context. | R `shared/src/apple_agx_uat.c:113-118, 123-128` |
| Page-table pages can never be mapped as leaves, and a mapped page can never become a table. The broker mailbox page cannot be mapped either. | R m1n1:`hv_agx_gpuva_v5.c:474-477` (backing refuses a table PA or the mailbox), `:263-292` (table_add refuses a backing or granted page and a non-zero page) |
| Every leaf or parent change invalidates every occupied slot of that owner. Changes are refused while that owner has a job running. Each lease invalidates the slot's ASID. | R m1n1:`hv_agx_gpuva_v5.c:300-322`, `:747-748`; `hv_agx_retained_platform.c:121-129` |
| System backing must be guest-normal RAM inside `[phys_base, phys_base+mem_size)`, outside the retained root region, and allowed by the launch-memory contract. SW, MMIO and private carveouts do not resolve. | R m1n1:`hv_agx_retained_platform.c:55-73` |

Asahi comparison (R):
- `asahi:mmu.rs:94-117`: user VA is `[0x4000, 2^39)`. Kernel VA is the upper half (`0xffffff8000000000..`) and driver objects sit at `0xffffffa0_00000000..0xffffffb0_00000000`.
- `asahi:mmu.rs:1477-1513`: `bind()` gives a user slot `ttb1 = kernel_ttb1` only when `map_kernel_to_user`, and otherwise 0. It runs `tlbi_asid` on every rebind (`:1513`).
- `asahi:gpu.rs:663-669`: `map_kernel_to_user = false` for G13 (M1, including J313). Only G14X turns it on, with the comment that a Scene field "requires write access from user contexts".
- `asahi:pgtable.rs:85-119, 147-167`: `AP_FW_GPU=0` (firmware and GPU), `AP_FW=1` (firmware only), `AP_GPU=2` (GPU only). Bit 55 is GPU_ACCESS, bit 54 UXN, bit 53 PXN. They select the RO/RW/WO variants, and our encoder matches them bit for bit (`apple_agx_uat.c:12-29` vs `pgtable.rs:85-119, 171-181`).
- `asahi:gpu.rs:415-499`: all firmware and kernel allocators (Private `FW_PRIV_RW`, Shared `FW_SHARED_RW`, Shared-RO, GPU `GPU_FW_SHARED_RW`, GPU-RO `GPU_RO_FW_PRIV_RW`) live in `kernel_vm`, which is TTBR1 of context 0 only on G13. `buffer_mgr_ctl` gets a low alias in `kernel_lower_vm`, which is context 0's TTBR0 and not a user VM (`:493-506`).
- `asahi:file.rs:360-430`: each DRM file's VM has a user-chosen `kernel_range` inside the user half. It is split into "GPU Shared" (`PROT_GPU_SHARED_RW`) and "GPU FW Private" (`PROT_GPU_FW_PRIV_RW`) allocators, plus a zero dummy page at `IOVA_UNK_PAGE`. These objects can be reached by that file's shaders and by nothing else.
- `asahi:buffer.rs:355-360, 503-505, 562-628`: the TVB buffer manager's page list and block list (`ualloc_priv`, firmware-writable), heap blocks (`ualloc.array_gpuonly`), and the scene's user_buffer, preempt buffers and meta all live in that per-file range. **Asahi accepts that user shaders can write firmware-parsed BM lists, contained to the file's own VM.**
- `asahi:asahi.rs:55-58` and `mmu.rs:1477-1483`: `robust_isolation` limits the driver to one user slot.

**Conclusion (R/I):** the G3 user-slot design is structurally the same as Asahi on G13. TTBR1 is empty, there are only GPU-AP leaves, kernel and firmware objects stay out of user slots, each process has its own root, and slots are flushed when reassigned. The defects found are in what sits *outside* that design: context 63, slot fallbacks, and opt-in experiments.

---

## 1. Enumeration of everything mapped where user code can run

### 1a. G3 process graph (TTBR0 of user slots 1..5). This is the production D3D11/D3D12/DWM path.

| # | Region / VA | Who allocates | Backing and sharing | Leaf permissions | User-addressable? | Hostile R/W effect | Class |
|---|---|---|---|---|---|---|---|
| G1 | VidMm-managed GPU VA (anything VidMm or the UMD places, including the USC code window `0x1100000000..0x11FE000000`, `apple_agx_g4_submit.h:74-75`) | VidMm via the KMD's UpdatePageTable, published by `UPDATE_LEAF` | Segment 0/3 system frames (shared only through VidMm shared or opened allocations, `REGISTER_SHARED_BACKING`), segment 2 local-reserve grants, segment 1 aperture (R `render-admission/include/render_memory.h:15-22`; graph `apple_agx_gpuva_g3_graph.c:700-716`) | AP_GPU RO or RW, from the KMD `writable` bit (R m1n1:`:693-697`) | Yes | Its own allocations, plus whatever WDDM sharing granted it (shared handles, DWM redirection surfaces, shared fences). That is WDDM's contract. | CONTAINED |
| G2 | KMD private window `0x11FE000000..0x1200000000` (32 MiB, the top leaf of the USC window) | KMD: `DxgkCbReserveGpuVirtualAddressRange` with `AllowUserModeMapping` 0 (R `gpuva_g3_windows.c:3102-3137`; `apple_agx_g4_submit.h:76-82`) | Extents of a global 64 MiB private pool (1024 units of 64 KiB, 246 per process), each extent owned by one process (R `shared/include/apple_agx_g3_private_pool.h:7-35`; m1n1 private span refuses `shared` and requires IPA==PA, `:489-491`; size fixed at 64 MiB `:412`). Zeroed on free (R `gpuva_g3_windows.c:701-711`) and on scene prepare (R `apple_agx_g3_private_storage.h:115`). Quarantined extents stay allocated (R `apple_agx_g3_private_pool.h:3-6`). | AP_GPU **RW** (`publish != FALSE` → writable, R `gpuva_g3_windows.c:712-727`) | **Yes**: VidMm keeps the UMD from *mapping* there, but the range sits in the same TTBR0 | Contents: TVB BM page list, block list and heap floor (`Extents[0..2]`), six per-scene ranges (TPC, tilemap, meta, ...), and the present arena with the KMD's present-blt USC code and parameters (R `apple_agx_g3_private_storage.h:14-37, 93-118`; `gpuva_g3_windows.c:3444-3466`). Everything here belongs to the calling process, and the present job runs in that same process graph (`gpuva_g3_windows.c:6216`), so a write here affects only that process. The BM lists are also read by the firmware (see U4). | CONTAINED (firmware-robustness caveat U4) |
| G3 | TVB growth window `0x1200000000..0x1210000000` (256 MiB, 8 leaf tables) | KMD reserve (R `gpuva_g3_windows.c:3139-3150`; `shared/include/apple_agx_g3_tvb.h:13-22`) | Per-process 64 KiB slab leases of Windows memory, handed out zeroed (R `render-admission/src/render_pool_slab.c:54, 182, 220-234, 284-288`) | AP_GPU RW (private backing) | Yes | Only its own TVB data | CONTAINED |
| G4 | Native staging rings (128 MiB max, 4 rings) | KMD `MmAllocatePagesForMdlEx` (zeroed write-combined pages), with ownership tied to the PEPROCESS (R `render-admission/src/native_staging_windows.c:1-35`) | One owning process per ring (I: `Owner`/`GpuProcess` fields; the foreign attach path is only for unmap) | AP_GPU (system backing) | Yes | Its own staging data | CONTAINED (I) |
| G5 | Process page tables (root, middle, leaf; private middle/leaf from the pool, `gpuva_g3_windows.c:735-771`) | KMD, registered with the broker | Per process | Never mappable as leaves (R m1n1:`:474-477`, `:263-292`) | No | n/a | CONTAINED (not reachable) |
| G6 | TTBR1 half | n/a | none | TTBR1 = 0 (R m1n1:`:745-748, 186-196`) | No | n/a | Not reachable |
| G7 | Firmware context 0 objects (initdata, channels, rings, stamps, event control), also with `FirmwareGpuSharedReadWrite` (R `shared/src/apple_agx_initdata_memory.c:339, 373, 581-650`; `apple_agx_channel_memory.c:65`) | KMD in context 0 | Global | FW-AP leaves only, never in user contexts (R `apple_agx_uat.c:123-128`) | No (no user job runs in context 0, TTBR1 empty) | n/a | Not reachable from G3 slots |
| G8 | Scan-out scratch (top 128 KiB of segment 2) | KMD | Driver-owned | Excluded from VidMm's segment 2 (R `render-admission/include/render_memory.h:46-54`; `render_memory.c:377-381`) | No in G3 (it appears only in the context 63 local window, see C1) | n/a | Not reachable from G3 |

### 1b. Context 63: the legacy KMD-published UAT context, still built at every start

R `render-admission/src/memory_runtime_windows.c:4, 9-10, 370-441, 480-492, 515-534`; `render-admission/include/render_memory.h:10`:

| # | VA | Content | Permissions |
|---|---|---|---|
| C1 | `0x1500000000 + [0, LocalObject.Length)` (the "local GPU VA base") | **The whole local reserve.** That is segment 2 (every process's VidMm local allocations), the 64 MiB private pool (every process's G2 extents), the scan-out scratch, and the **backend arena** at `BackendOffset = AllocationBytes + PrivateBytes` (R `render_memory.c:94-97, 118`). The backend arena holds the render template objects that the firmware consumes: `GPUContextData`, `CommandQueueInfo`, `GPUWorkQueue.RB`/`gpu_buf` (rings), TA/3D stamps, `EventControl`, `event_count`, `GPUMicroSequence`, `WorkCommand3D/TA/InitBM/Barrier`, `JobList`, `CommandQueuePointers`, BM info and control, and the timestamps. Their runtime GPU addresses are `0x15038xxxxx` (R `shared/src/apple_agx_render_template.generated.c:1709-1744`, column 7). | `AppleAgxUatGpuSharedReadWrite` (AP_GPU **RW**) over the whole object (R `shared/src/apple_agx_residency.c:169, 176`; called at `memory_runtime_windows.c:385-388`) |
| C2 | `0x1600000000 + 256 MiB` ("aperture window") | Software aperture for segment 1 system pages (R `memory_runtime_windows.c:9-10, 531-534`; `render_memory.c:202-254`) | AP_GPU (I: same residency path) |
| C3 | `0x1100010000` (16 KiB), `0x1100020000` (256 KiB), plus the dynamic-overlay shader aliases | Render-template fixed USC inputs and shader aliases, backed from the backend arena | `AppleAgxUatGpuPipelineShared` = **AP_FW_GPU** RW, uncached (R `memory_runtime_windows.c:413-441, 480-492`; `apple_agx_uat.c:113-118`) |

Any shader that runs in slot 63 can therefore read and write other processes' local memory and private pool, the firmware work-queue rings, microsequences, stamps and event control, and the code of the template shaders. **CROSS-PROCESS and FIRMWARE-REACHING by construction (R).** Whether *untrusted* code can run there is discussed in D1.

Asahi has no counterpart. No Asahi VM maps the firmware rings or other files' memory GPU-accessible to a context that runs user code (R `asahi:gpu.rs:415-506`, `file.rs:360-430`).

---

## 2. Findings and classification

### Defects: CROSS-PROCESS / FIRMWARE-REACHING

**D1. Context 63 maps firmware queue structures and every process's local memory GPU-RW, and remains a job context with one hard-coded user-stream path into it.** Impact is the highest of all findings if reachable: a firmware ring or microsequence write takes down the GPU for everyone (the firmware cannot be restarted without a reboot, I), and the same access reads or writes every other process's local allocations.
- Mapping: R. See C1/C3 above (`residency.c:169,176`; `memory_runtime_windows.c:385-388, 433-441, 485-492`; `render_memory.c:94-97, 118`; `render_template.generated.c:1709-1744`).
- Slot selection: R. The non-G4 (legacy) build path assigns VM slot 63 to one UMD-supplied compute-stream case unconditionally (`render-admission/src/backend_platform_windows.c:5254-5259`). The render template keeps its baked slot 63 when no slot is leased and retained slots are disabled (`backend_platform_windows.c:5178-5182, 9694-9698`; `render-admission/src/render_backend_image.c:739-750`; `shared/src/apple_agx_render_template_vm_slot.c:25-46`).
- Reachability (B23 call graph, `B23-ANALYSIS.md` §0): **MAY BE OPEN.** No KMD gate refuses a non-virtual-addressing user context or its Render submissions while G3 is active (`render-admission/src/callbacks.c:466-489, 570-583`; `render-admission/src/umd_render_windows.c:287-421`; `render-admission/src/submission_windows.c:18-140`). The deciding gate is dxgkrnl's admission of a non-VA device on a GpuMmu adapter, which is U offline. A create-only probe that submits nothing settles it.
- Unknown (U): which VM slot GDI submissions (`ContextIdentity = 63`, `backend_platform_windows.c:7714, 8025`) run in, and whether win32k-supplied GDI rectangles are bounds-checked before a KMD shader writes in a context that maps C1.
- Smallest fix (design direction):
  1. KMD `CreateContext`: when G3 is active, refuse non-VirtualAddressing contexts other than system/GDI (fail closed).
  2. Never select slot 63 for a stream the UMD wrote. Delete the hard-coded `VmSlot = 63` in the mixed-batch path, and treat `JobVmSlot == 0` with slot 63 as a build failure.
  3. Owning layer, KMD memory runtime: stop mapping the backend arena into any GPU-executable context. Restrict the context 63 local window to segment 2 only, leaving out the backend and private ranges. Better, retire context 63 once no production job uses it. Firmware objects belong only in context 0 with FW-only AP, as Asahi does (`gpu.rs:415-499`).
  4. Never encode `GpuPipelineShared` (AP_FW_GPU) outside context 0 (`apple_agx_uat.c:123-128`).

**D2. GC private-cached leaves are unmapped without a GPU cache invalidation (opt-in, inert at m1n1 882985fb).** When `Wom1GpuPrivateCached` is set *and* the m1n1 build accepts the flag, freed pages can be reassigned to another process while that process's earlier cached lines still exist. That is cross-process data leakage or corruption.
- R `shared/include/apple_agx_uat.h:31-35`; `shared/include/apple_agx_gpuva_broker_v5.h:30-31, 63-68` ("Unmaps do not issue the Asahi FwCtl cache invalidation: measurement only, not production"); KMD selection at `render-admission/src/gpuva_g3_paging_windows.c:787-806` and `apple_agx_gpuva_g3_graph.c:645-646, 742`.
- Inert today: R. m1n1 882985fb rejects `UPDATE_LEAF` flags above 15 (`hv_agx_gpuva_v5.c:215-217`). Asahi does the invalidation (`asahi:mmu.rs` FwCtl, as cited in the uat.h comment).
- Fix: ship private-cached mappings only with an invalidation (FwCtl or equivalent) between unmap and page reuse, in the broker or KMD unmap path. Until then, the KMD should refuse the switch in release builds.

### GPU HANG RECOVERABLE BY TDR (robustness)

**T1** (updated by `B23-ANALYSIS.md` §2). When the firmware ends a hung or faulting job itself, the TDR engine reset removes only the owning context, and DWM and other processes continue (R: EXP2032, EXP2034, EXP2042, EXP2094, EXP2099, EXP2221, EXP2292). When the firmware does not retire the job (halt without retirement, RTKit crash, silent stall), including after an unmapped control-stream fetch, the reset fails and the system bugchecks with 0x116 (R: EXP1964/1965/2005/2007; no firmware restart exists, `scheduler_windows.c:630-643`). Shader data reads of unmapped VA are soft faults (R: EXP2013). Classification: GPU HANG RECOVERABLE BY TDR for retired jobs. For non-retiring jobs it is a system-wide robustness defect until the timeout-only firmware restart (TDR-FIRMWARE-RESTART-RECOVERY.md) lands and UMD control streams are parse-gated.

### UNKNOWN (what would settle each)

- **U1. The slot-1 fallback can run a job in another process's translation.** R: G4 compute, the prelude and the template use `JobVmSlot ? JobVmSlot : 1` (`backend_platform_windows.c:4976-4978, 5297-5299, 5178-5182`). Slot 1 is leased per job by an *unattached* graph (`render-admission/src/gpuva_g3_private.h:63-70`). With job window depth 2 and cross-process pairs (`render-admission/include/render_job_window.h:37, 101-112`), process B could be kicked with `JobVmSlot == 0` while process A holds slot 1 for its in-flight job. Settles it: prove that every kick path refuses `JobVmSlot == 0` (BeginJob must succeed first), or make the fallback fail closed. This is an offline check.
- **U2. The shared template arena is retargeted in place.** `AppleAgxRenderTemplateRetargetVmSlot` rewrites seven `context_id` fields in the single backend arena per job (`shared/src/apple_agx_render_template_vm_slot.c:50-83`). If two jobs from different processes share arena objects while both are in flight, the first could start in the second's slot. Settles it: confirm per-job copies of WorkCommand/Start/Finalize (G4Manager slots, `backend_platform_windows.c:5203-5214`) before any retarget, or confirm a single-in-flight rule for the unmanaged arena.
- **U3. GDI work in context 63.** Same blast radius as D1 if the VM slot is 63 (see D1(c)).
- **U4. Firmware-parsed BM lists are user-writable.** The page list and block list live in G2 with AP_GPU RW. A shader can feed the firmware buffer manager arbitrary page/block entries. If the firmware dereferences them only through the user slot, the damage stays in that process (CONTAINED). If it validates them poorly, the firmware can assert, and the GPU is lost for everyone. Asahi has the same exposure (`asahi:buffer.rs:355-360`, `ualloc_priv` = `PROT_GPU_FW_PRIV_RW`, `file.rs:405-413`). Settles it: macOS kext RE (allowed) for where Apple keeps these lists, or a fuzz run.

### Hardening (no current exploit path found)

- **H1.** The broker does not make local-reserve grants exclusive across owners. Any owner may be granted any local page; only the KMD and VidMm keep allocations apart (R m1n1:`hv_agx_gpuva_v5.c:482-487`). The system path accepts any guest-RAM page, *including the KMD backend arena*, which is not in the broker's local or private ranges (R m1n1:`hv_agx_retained_platform.c:55-73`; `hv_agx_gpuva_v5.c:489-524`). A KMD mapping bug would therefore become cross-process or firmware-reaching with no hypervisor backstop. Direction: have the broker deny the backend arena and scan-out scratch ranges, and require exclusive local grants unless the page was registered as shared.
- **H2.** The encoder allows `GpuPipelineShared` (AP_FW_GPU) in user contexts (R `apple_agx_uat.c:113-118, 123-128`). Today it is used only in context 63, and the broker never emits it. Direction: restrict it to context 0.

---

## 3. Summary table

| ID | Object / path | User slot reachable | Class | Evidence |
|---|---|---|---|---|
| G1 | VidMm allocations (all segments) | yes | CONTAINED | m1n1 v5.c:645-697; g3_graph.c:700-760 |
| G2 | Private window 0x11FE000000 (BM lists, TVB floor, scene scratch, present arena) | yes (RW) | CONTAINED (+U4) | g4_submit.h:76-82; g3_windows.c:701-727, 3102-3137, 3444-3466 |
| G3 | TVB window 0x1200000000 | yes | CONTAINED | g3_tvb.h:13-22; pool_slab.c:54-288 |
| G4 | Native staging rings | yes | CONTAINED (I) | native_staging_windows.c:1-35 |
| G5 | Process page tables | no | not reachable | m1n1 v5.c:263-292, 474-477 |
| G6/G7 | TTBR1 / context 0 firmware objects | no | not reachable | m1n1 v5.c:186-196, 745-748; uat.c:123-128 |
| D1 | Context 63: local window 0x1500000000 (all local + backend firmware rings), aperture 0x1600000000, AP_FW_GPU template code | only if untrusted code runs in slot 63 | **FIRMWARE-REACHING + CROSS-PROCESS (mapping R, reachability MAY BE OPEN)** | residency.c:169,176; memory_runtime_windows.c:385-441, 480-492; backend_platform_windows.c:5254-5259; callbacks.c:570-583 |
| D2 | GC private-cached leaves without invalidation | when enabled | **CROSS-PROCESS (opt-in, inert at 882985fb)** | broker_v5.h:63-68; uat.h:31-35; m1n1 v5.c:215-217 |
| T1 | Hostile shader hang or fault | own context | GPU HANG / TDR when firmware retires the job; system 0x116 when it does not (control-stream fetch faults) | scheduler_windows.c:630-868; EXP2032; EXP2005/2007; B23-ANALYSIS §2 |
| U1 | Slot-1 fallback with JobVmSlot 0 | possibly | UNKNOWN | backend_platform_windows.c:4976-4978, 5297-5299; gpuva_g3_private.h:63-70 |
| U2 | In-place slot retarget of the shared arena | possibly | UNKNOWN | render_template_vm_slot.c:50-83 |
| U3 | GDI jobs in context 63 | KMD shaders | UNKNOWN | backend_platform_windows.c:7714, 8025 |
| U4 | Firmware-parsed BM lists in user-writable memory | yes | UNKNOWN (Asahi parity) | g3_private_storage.h:14-37; asahi buffer.rs:355-360 |
| H1 | Broker: non-exclusive local grants, backend arena not denied | KMD-bug only | hardening | m1n1 v5.c:482-524; retained_platform.c:55-73 |
| H2 | Encoder: AP_FW_GPU allowed outside ctx 0 | ctx63 only | hardening | uat.c:113-128 |

## 4. Defects ranked by impact

1. **D1, context 63 (FIRMWARE-REACHING + CROSS-PROCESS).** Evidence chain: the local window is mapped AP_GPU RW over the whole reserve (residency.c:169,176 ← memory_runtime_windows.c:385-388). The backend arena holding the firmware rings and microsequences lies inside it (render_memory.c:94-97,118; template generated.c:1709-1744). The legacy build path still assigns slot 63 (backend_platform_windows.c:5254-5259), and no KMD gate refuses non-VA user contexts under G3 (callbacks.c:466-489, 570-583). Reachability: MAY BE OPEN; the dxgkrnl admission gate is U (B23-ANALYSIS §0). Fix direction:
   - KMD: refuse non-VA user contexts under G3, and never use slot 63 for UMD streams.
   - KMD memory runtime: take the backend and private ranges out of the context 63 window, or retire context 63.
   - Keep firmware objects in context 0 with FW-only AP, as Asahi does.
2. **D2, private-cached leaves (CROSS-PROCESS when enabled).** Evidence chain: broker_v5.h:63-68 → no invalidation on unmap → reused page served from stale lines. Fix direction: add an FwCtl-style invalidation to the unmap path, and gate the switch until then.

Defect count by class: FIRMWARE-REACHING/CROSS-PROCESS **2** (D1 latent, reachability MAY BE OPEN; D2 opt-in, inert at 882985fb). GPU HANG/TDR **1** (T1; the non-retiring case is a system-wide robustness defect, B23-ANALYSIS §2). UNKNOWN **4** (U1-U4). CONTAINED **4** mapped regions (G1-G4), plus G5-G7 not reachable. Hardening **2**.

## 5. Smallest falsifiable checkpoints (software only, no hardware)

- D1: the offline call graph is done (`B23-ANALYSIS.md` §0, MAY BE OPEN). The remaining checkpoint is the create-only acceptance probe described there; it allocates and submits nothing. Recovery: none needed. The CreateContext refusal fix applies whatever the outcome.
- U1/U2: offline proof or regression test that a G3 kick with `JobVmSlot == 0` is refused, and that the unmanaged arena is never retargeted with a job in flight.

## D1 status update (2026-11-27)
- **Admission step reachable (EXP3033, accepted driver 30.0.2883.0).** An ordinary process obtained a context without virtual addressing through the non-virtual context-creation call. This happened with and without the legacy device flag. Nothing beyond create/destroy was exercised.
- **Rest of the path not exercised.** The rest of the path (render/submit in slot 63) was not exercised, and is closed independently by the B23 fixes D1b, D1c and U1.
- **D1a is now a defect fix:** it refuses such contexts under G3. Every product path (D3D11/DXGI/DWM UMD, D3D12, OpenGL ICD) creates virtual-addressing contexts; GDI and system contexts are exempt.
- **Regression check:** the probe stays in every later acceptance. On a fixed driver both variants must be refused with STATUS_NOT_SUPPORTED.
