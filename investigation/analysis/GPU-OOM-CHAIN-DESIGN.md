# GPU out-of-memory chain + R5 (on-demand locking): design note (offline, 2026-11-19)

Scope: the completeness item "out-of-memory chain" together with R5 of the pool design note. Offline only:
nothing built, nothing run, no code changed. Line numbers are `gpu/pool-reserve-r1r3-impl` at `1128b9030`
(marked [cand]; = package 30.0.2742.0 source) unless marked otherwise. Inference is marked INFERENCE.

Sources read: shared notes `gpu-pool-low-memory-design.md` (sections 0, 3, 6, 7) and
`gpu-exp2719-device-removed.md`; `investigation/analysis/GPU-POOL-R1R3-CHECKPOINT.md`,
`GPU-F1-RESTART-SIZING.md`, `EXP1926-reservation-residency-bound.md`; `investigation/GPU_CURRENT_STATE.md:7085-7110`
(EXP2465); EXP2465 evidence `.local/experiments/EXP2465-pd1b/evidence/EXP2465/gm2465r2-{umd.log,out.txt,done.txt}`;
[cand] `src/allocation_windows.c`, `src/pool_windows.c`, `src/render_pool_slab.c`, `include/render_pool_slab.h`,
`src/render_pool_demand.c`, `src/paging_windows.c`, `src/gpuva_g3_paging_windows.c`, `umd/src/umd_gpuva_windows.c`,
`d3d12/agx_d3d12_ddi.cpp`, `mesa/winsys/agx_d3d12_windows.cpp`, `mesa/winsys/agx_win32_asahi_bo.c`; pinned WDK
`.local/reference/wdk26100/d3dkmddi.h`, `d3d12umddi.h`; Asahi kernel `.local/reference/asahi-linux-asahi/drivers/gpu/drm/asahi/`
and Mesa `.local/reference/mesa/src/asahi/lib/agx_bo.c`; five Microsoft Learn pages (URLs in section 2).
The "2230 UMD traces, no unimplemented DDI any more" scan is the architect's finding; not re-derived here.

## 1. The chain as measured

Layer vocabulary: KMD = `DxgkDdiCreateAllocation` returns STATUS_NO_MEMORY (`allocation_windows.c:606-612` [cand]);
runtime turns it into `pfnAllocateCb` 0x8007000e; UMD/Mesa decides what that means; the D3D12 runtime turns a
Create-DDI failure into an application HRESULT (the `reject-cxx-throw` lines in the UMD log are d3d12.dll /
D3D12Core unwinding with 0x8007000e, e.g. gm2465r2-umd.log:5958-5978); a command-list error goes through
`pfnSetCommandListErrorCb` (`ListError`, `agx_d3d12_ddi.cpp:4277-4280` [cand]); an ExecuteCommandLists failure
through `pfnSetErrorCb` -> device removed.

### 1a. EXP2719 r2/r3 (GravityMark after CS, 4096 MiB segment): DRIVER-INTERNAL conversion
Receipts in `gpu-exp2719-device-removed.md` section 1 and pool note section 0:
1. KMD floor: LowMemoryCondition set (UMD sample 397..431 MB available, 3.7 GB commit free; pool note 7),
   `AdmissionPoolMayGrow` refuses (`pool_windows.c:735-753` [cand]); 2 pressure waits (4053 ms) failed, 3 fast
   fails; ReserveFailures 0 -> 6, RefusalCounts[LOW_MEMORY] 6; pool held 2890 MiB, request 15 MiB.
2. UMD: `measure-memory-refusal hr=0x8007000e` (class 1, flags 0x2c GPU-only, 6/6/15 MiB) -> `reject-screen-create`.
   These are buffers Mesa creates lazily inside the ExecuteCommandLists replay (no unwind in Mesa).
3. Mesa: BO-cache drop and one retry (`agx_win32_asahi_bo.c:545` "BO cache pressure retry" [cand]), then the
   context is marked faulted (`measure-d3d12-first-fault`, `agx_d3d12_windows.cpp:1567` [cand]).
4. D3D12 owner: `owner_failure` -> DXGI_ERROR_DEVICE_HUNG (0x887a0006) from ExecuteCommandLists
   (`measure-d3d12-execute hr=0x887a0006`); GravityMark: "device removed" 6.3 s into the run.
   CONVERSION POINT: step 3->4, ours. The application never saw an out-of-memory it could handle.
   Remedy in work: R1 reserve (`render_pool_slab.h:43`, 16 slabs) + R3/R3b truthful code
   (`agx_d3d12_windows.cpp:389-398` [cand]: DRIVER_INTERNAL_ERROR); hardware checkpoint pending (CHECKPOINT
   note "Checkpoint for this build").
5. Same boot, runs y1/y2 (pool note 7): the refused creation was an APPLICATION one -
   `measure-d3d12-committed-texture hr=0x8007000e` (BC6 cube 512x512, 16.5 MiB): CreateCommittedResource returned
   E_OUTOFMEMORY, GravityMark logged "out of memory ... can't create Cube" and ran on to 102 s. Contract-correct,
   device intact. The 64 KiB class-2 (shader EXEC, flags 0x6) refusal in y1 is the F2 shape: in EXP2733 A2 it
   became an access violation (NULL fragment shader in the draw path); guarded in `a06174bb8` (CHECKPOINT note).

### 1b. EXP2733 F1 (first D3D12 app after an APPL0002 restart, 896 MiB segment): DRIVER-INTERNAL conversion
Receipts in `GPU-F1-RESTART-SIZING.md` section 0: two `measure-cpu-pool-rehome hr=0x8007000e` ->
`reject-native-allocation 0x8007000e` -> `reject-batch` -> `measure-d3d12-first-fault` -> device removed at
4.4-4.8 s, 3 of 3 starts on 896 MiB instances; clean on 4096 MiB. Mechanism: segment 3 full -> VidMm places a
CPU-visible pool BO in system memory (4 KiB pages, no UAT leaf possible, `allocation_windows.c:571-581` [cand]
comment M2-f2: "VidMm makes such a BO resident in 4 KiB system pages the UAT cannot map"); rc107
`rehome_cpu_pool` trims and pages it back (`umd_gpuva_windows.c:2092-2216` [cand]); VidMm places it outside
again; native proof fails, `GpuvaFailure = E_OUTOFMEMORY` -> context faulted.
CONVERSION POINT: VidMm's legal placement (system memory) is illegal for the AGX UAT. No application
creation failed; the device was lost on residency, not on allocation. Root of F1 is sizing (its own item);
the CLASS (VidMm over-commits segment 3, UAT cannot follow) is the R5 problem in miniature.

### 1c. EXP2465 r2 (GravityMark, `Wom1PoolHalfSize=1`, 2 GiB segment; `GPU_CURRENT_STATE.md:7089-7094`):
BOTH kinds in one run, gm2465r2-umd.log:
1. :5934, :5953 `measure-cpu-pool-rehome hr=0x8007000e` -> :5954 `reject-cpu-pool-map` -> :5955
   `reject-batch hr=0x80004005`. Same class as 1b. No `first-fault` line exists in this log (grep), and draws
   continue afterwards. INFERENCE: in that package the rejected batch was dropped without faulting the context.
2. :5957 `measure-d3d12-heap hr=0x8007000e {2, 0x800, 0}`: an application CreateHeap of 128 MiB through the
   owner-buffer path (receipt layout `agx_d3d12_ddi.cpp:2248-2251` [cand]) refused; :5979-6024 three
   CreateCommittedResource textures (2048^2, 4096^2, 512^2) refused; :6039.. six more 32 MiB heaps refused.
   Each returned E_OUTOFMEMORY to the application (runtime exception path). Contract-correct so far.
   Which layer refused (KMD floor, AllocateCb, or the `MakeResident MustSucceed` in the heap path,
   `agx_d3d12_ddi.cpp:2297-2304` [cand]) is not recorded: this package had no `measure-memory-refusal` (0 lines).
3. GravityMark did not stop (gm2465r2-out.txt has no error line; it reached "Creating 100,000 Asteroids").
4. :6160 `measure-d3d12-draw hr=0x80004001 {6, 6, 1, 1, 4, 0, ps}`: non-indexed triangle-list draw refused with
   reason 6 = a root descriptor or descriptor-table VA that lies in no registered owner heap (`HeapAt`,
   `agx_d3d12_ddi.cpp:2128-2141`; `BindTable` :5751-5756; `ResolveRoot` :5965-5999; `RecordDraw` :6073-6112
   [cand]). The draw path reports E_NOTIMPL through `pfnSetCommandListErrorCb` (dispatch reason 6 reports
   E_INVALIDARG, :6046-6047). gm2465r2-done.txt: REMOVED at 15 s, WER 0.
   CONVERSION POINT: the APPLICATION's own recoverable out-of-memory became a lost device because the
   application kept going and bound a GPU VA of memory that does not exist (INFERENCE: a VA from a resource
   or heap whose creation failed; the receipt does not name it). Our refusal is the converter, and its code
   (E_NOTIMPL) also makes the trace scan count it as "unimplemented".

Summary of the three: two of three device losses (1a, 1b, 1c.1) are driver-internal and happen with the
application never told; one (1c.4) is an application continuing past its own E_OUTOFMEMORY. Common cause
upstream of all: the pool cannot lock more than its floor allows and holds every live allocation locked for
its lifetime (EXP1926: `render_pool_slab.c:28-33` [cand] promise = MIN(Reserved, ReserveCap) + private +
reserve; released only at destroy, `allocation_windows.c:789-791` [cand]).

## 2. WINDOWS CONTRACT

Microsoft Learn, read 2026-11-19:
- GPU segments (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-segments): a memory
  segment is "VRAM on a discrete GPU or firmware/driver-reserved memory on an integrated GPU"; VidMm manages it
  "as a pool of physical pages that are either 4 KB or 64 KB" and copies data in and out with
  Fill/Transfer/Discard paging operations. The system memory segment is implicit, SegmentId 0.
- GpuMmu model (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpummu-model): "System memory
  is managed at 4-KB physical granularity while memory segments are managed at either 4 KB or 64 KB". "Access to
  an invalid range of GPU virtual addresses results in an access violation and termination of the context
  and/or device".
- Driver residency (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/driver-residency-in-wddm-2-0):
  VidMm makes every allocation on a device's residency list resident before the device's contexts run; GPU
  access to a non-resident allocation "will result in the device removed".
- Process residency budgets (https://learn.microsoft.com/en-us/windows-hardware/drivers/display/process-residency-budgets):
  budgets "generally will only be imposed when the system is under memory pressure"; Evict, failed MakeResident
  and TrimToBudget return NumBytesToTrim; segments join the budget by flag; "For integrated GPUs, the main
  aperture segment will usually be the one marked."
- D3D12 residency (https://learn.microsoft.com/en-us/windows/win32/direct3d12/residency): over budget "the process
  will be intermittently frozen ... and/or the creation APIs will return failure"; UMA adapters have one pool;
  "Simple applications may ... create committed resources until experiencing out-of-memory failures"; budget
  via IDXGIAdapter3::QueryVideoMemoryInfo / RegisterVideoMemoryBudgetChangeNotificationEvent.
- Already recorded with URLs in the pool note section 1 and F1 note section 2: DxgkDdiCreateAllocation may return
  STATUS_NO_MEMORY; LowMemoryCondition is a request to give back unused memory, not a rule to stop allocating;
  DedicatedSystemMemory (sum of PopulatedFromSystemMemory segments) is bounded by
  TotalSystemMemoryAvailableForGraphics.

Pinned WDK: `d3dkmddi.h:2571` PopulatedFromSystemMemory, `:2586-2587` Local/NonLocalBudgetGroup; no DDI in the
header lets a KMD shrink a memory segment or veto a VidMm page-in (grep "budget|SegmentSize|Offer|LowMemory" in
d3dkmddi.h: only the flags) - INFERENCE from absence, the header was searched, not the whole DDK.

What follows for us:
- The fallible points the contract offers are CreateAllocation (STATUS_NO_MEMORY), MakeResident (E_OUTOFMEMORY +
  NumBytesToTrim) and the application's own creation calls. Paging (BuildPagingBuffer / UpdatePageTable) is not
  one: our page-in failure poisons the process (`render_pool_slab.h:96-97`, `gpuva_g3_paging_windows.c:507-511`
  [cand]: PlaceNoMemory -> STATUS_INSUFFICIENT_RESOURCES).
- The normal integrated-GPU shape is an aperture segment of pageable system memory that VidMm locks only while
  resident, budgeted as the application target. Ours is a PopulatedFromSystemMemory MEMORY segment (flags 0x80044,
  F1 note section 1) whose pages the driver locks itself, plus a fixed firmware segment 2.
- An application that uses memory it failed to create is in the "invalid range" case; on any GpuMmu driver that
  ends in device removal if the GPU touches it. Our record-time refusal reaches the same end earlier and
  without knowing whether the shader would touch it (INFERENCE: the identity-binding path at :5980-5999 cannot
  tell use from declaration).
- The budget our applications see is derived from segment 3 (LocalBudgetGroup, 4 GiB) and does not move when
  our floor starts refusing; QueryVideoMemoryInfo therefore cannot warn an application before our refusal
  (INFERENCE: not measured, U2).

## 3. AGX / ASAHI CONTRACT

- UAT granule is 16 KiB; the pool hands out 64 KiB-aligned granules from 2 MiB slabs (`render_pool_slab.h:2-9`,
  `ADMISSION_POOL_SLAB_SLOTS` 32). Windows system pages are 4 KiB and scattered: VidMm's system-memory placement
  is unmappable by the UAT (EXP1026 hang, EXP1265-D/1267/1268, cited at `allocation_windows.c:571-581` [cand]).
  Asahi avoids the problem by construction: `drivers/gpu/drm/asahi/Kconfig` "depends on PAGE_SIZE_16KB".
- Segment-3 granules are reached through the hypervisor pool window: a commit maps slab pages with
  `AGX_POOL_WINDOW_CMD_MAP_AT` (`pool_windows.c:619-640` [cand]); release needs the BUSY-unmap/paging-epoch
  rule (EXP1926 note). So every page-in/page-out of segment 3 costs window calls besides the copy.
- Must stay locked and mapped: anything reachable from a job queued to or running on the firmware; firmware
  shared structures and segment 2; scene/TVB memory of live contexts; scanout surfaces; page-table pages.
  May be paged: allocations no queued or running job references and no CPU mapping pins (EXP1931 fixed CPU maps
  pinning idle backing). VidMm already moves segment-3 content to system memory by TRANSFER
  (`paging_windows.c:87-113`); what does not move is OUR lock: eviction does not reduce the promise (EXP1926).
- Asahi: GEM shmem objects; pages are pinned when the object is mapped into a GPU VM (`mmu.rs:1078-1096`
  `owned_sg_table`) and stay pinned while mapped. The driver has no shrinker (grep "shrink|evict|purge" in the
  asahi driver: only "never shrinks" heap comments, `alloc.rs:676`, `buffer.rs:17`). Mesa answers a failed BO
  allocation by flushing its BO cache and retrying once (`agx_bo.c:374-385`), as our winsys does. So Asahi
  locks every mapped BO for its lifetime too; Linux simply lets those pages count as ordinary memory and
  reclaims elsewhere (no separate floor). Asahi is therefore NOT a reference for R5; it is the reference for
  "lifetime pinning works when nothing else refuses".
- macOS: no behaviour on record in this repository (grep of investigation/ for wired/purgeable/compress found
  nothing). Unknown U6.

## 4. TRANSLATION - options, ranked

### (a) Memory pressure ends in a recoverable application error, never in a lost device

A1. Finish the in-work line: R1 reserve + R1b (move lazy replay-time creations to Create DDIs) + R3/R3b truthful
    code + F2 guards. Mechanism and receipts: CHECKPOINT note. Layers: KMD pool, UMD owner, Mesa winsys.
    Covers 1a. Cost: 32 MiB locked per session. Risk: low (fail-closed, kill switch
    `Wom1PoolMustCompleteReserve=0`). First step: the approved checkpoint of 30.0.2742.0 (not offline).
A2. Residency failures are never fatal mid-batch (covers 1b, 1c.1). Today a CPU-visible pool BO that VidMm puts
    in system memory faults the context after rehome fails. Mechanism: before the submission is built, ask for
    the batch's whole residency set with MakeResident (fallible, NumBytesToTrim), trim own idle slots, retry;
    if it still fails, return E_OUTOFMEMORY from ExecuteCommandLists' residency step BEFORE any work is
    accepted, leaving the device intact (the batch is dropped as a whole, like a refused creation).
    Layers: UMD residency (`residency_request`, `umd_gpuva_windows.c:418-481` [cand]), D3D12 owner error path.
    Cost: small. Risk: whether the D3D12 runtime keeps the device after an ExecuteCommandLists error is the
    same open question as R3 (pool note 6: E_OUTOFMEMORY from ExecuteCommandLists was NOT adopted) - so A2 by
    itself probably only changes the code, not the outcome. Its real value is moving the failure before
    acceptance, which A4/B1 then make rare.
    Smallest deterministic step (offline): host test of the rehome path with a fake VidMm that places the BO
    outside the pool N times: assert one E_OUTOFMEMORY outcome, no context fault, no submission.
A3. Unresolved-VA draws (1c.4). Two sub-options, a DECISION (D1, D2): (i) keep the refusal (contract: invalid
    VA = device removal) but report it truthfully - E_INVALIDARG like dispatch, not E_NOTIMPL; (ii) bind an
    unresolved, non-zero VA to a driver-owned zero page so a shader that never reads it renders and one that
    reads it gets zeros (more tolerant than GpuMmu requires). Layers: D3D12 DDI only. Cost: (i) one line,
    (ii) a scratch allocation per device + binding code. Risk (ii): hides application bugs, diverges from
    reference drivers. Deterministic step: owner host test that records a draw with a root CBV VA outside every
    heap and asserts the chosen code.
A4. R4 - the floor asks Windows for small requests (pool note 7). Reduces how often any of the above starts.
    Layers: KMD pool. Cost: none at rest. Risk: EXP1911 (DWM c00001ad under a lower floor). Deterministic step:
    the read-only trial counter (attempt slab on a floor refusal, free at once, count) in the host slab tests
    with a fake allocator; it changes no behaviour on hardware.
A5. R2 longer wait for must-complete creations: only if the LowMemoryCondition span receipt (v17 LowLongestSetMs)
    shows dips of seconds; pool note 7 found a persistent low state in y1/y2. Last.

### (b) R5 - a 3 GiB working set fits beside other processes because idle allocations are not locked

B1. Promise follows residency, not lifetime (RECOMMENDED direction; the full WDDM shape within the UAT limit).
    Mechanism: the KMD keeps held slabs >= MIN(promised-resident, cap) + reserve, where an allocation is
    promised from the moment its owner asks for residency until the owner evicts it - not from creation to
    destroy. The UMD already trims idle slots with pfnEvictCb (`trim_residency_with`, `umd_gpuva_windows.c:
    308-406` [cand]); it would add a KMD escape (the escape channel exists, `copy_escape` :1015) "promise"
    before MakeResident (fallible: STATUS_NO_MEMORY -> UMD trims its own idle set and retries, then
    E_OUTOFMEMORY at a legal point) and "unpromise" after a successful Evict. VidMm then pages the evicted
    allocation out by TRANSFER (existing), `AdmissionPoolDemandUnplace` frees its granules, aged reclaim
    returns empty slabs to Windows (`render_pool_demand.c:247-254`). CreateAllocation stops taking pages (keeps
    a size check only). Page-in of a promised allocation still never fails.
    Layers: KMD pool (promise accounting, escape), UMD residency (escape around MakeResident/Evict, budget
    trims become real releases), D3D12 owner (application MakeResident/Evict DDIs map to the same calls),
    Mesa batch unchanged (the batch's set is made resident before submission, as today).
    Costs: page-out/page-in = TRANSFER copy + window unmap/map per granule; a trimmed-then-reused texture
    costs a copy back (INFERENCE: GravityMark frames touch most of the set; U1 decides whether anything is
    idle enough to matter). VidMm backing-store commit is already paid (GravityMark 3.4 GB private beside
    2.9 GB GPU, pool note 7) - INFERENCE that this commit is the backing store, not measured.
    Risks: (1) VidMm may page in an allocation the UMD has evicted without a MakeResident (CPU Lock of an
    evicted CPU-visible BO, VidMm restore after its own budget eviction) - an unpromised page-in would poison
    the process (U3, D4); (2) cross-process/shared allocations (DWM primaries, PL-1 retained primaries) must
    stay promised by whoever holds them; (3) the CPU-visible class still cannot live outside segment 3 (1b).
    Smallest deterministic step (offline): extend the host slab/demand tests with a promise/unpromise model
    and two invariants - (I1) every Place of a promised allocation succeeds without MayGrow; (I2) after
    unpromise + Unplace + reclaim, held slabs fall to promised + reserve. Pure arithmetic on
    `render_pool_slab.c`/`render_pool_demand.c`, no Windows types; RED first (today held never falls below
    MIN(Reserved, cap)).
B2. Cut duplication (minor for physical memory). The physical footprint is pool pages (~3.0 GB) + working set
    (~0.45 GB) (pool note 7); private commit (3.4 GB) is mostly not resident. Helps commit headroom, not the
    floor. Only after U1.
B3. Smaller segment, VidMm overcommits inside it (EXP1926 `Wom1PoolHalfSize`): REJECTED by evidence - EXP1927/
    1928 residency did not converge; EXP2465 (2 GiB) and EXP2733 F1 (896 MiB) end in rehome failures (1b, 1c.1)
    because CPU-visible BOs cannot follow VidMm to system memory.
B4. Standard iGPU aperture model (pageable system memory locked by VidMm while resident): BLOCKED by the UAT -
    4 KiB scattered system pages (GpuMmu page above) vs 16 KiB UAT granules; would need 16 KiB-contiguous
    guest pages from Windows or a hypervisor remap per page. Recorded so it is not re-proposed without new
    hardware facts.
B5. Fail page-in late and recover (accept a fallible paging path): REJECTED - paging failure poisons the process
    by contract of our own paging code and VidMm has no failure path for it (section 2).

Order: A1 (in work) -> A3(i) (one line, truthful code) -> A4 -> B1 offline model + U1/U3 receipts -> A2 with B1 ->
A5 only on span evidence. B1 is a project; its first two steps are offline and deterministic.

### CAUSAL DESIGN DECISIONS for the architect (not settled here)

- D1. Unresolved non-zero VA at record time: keep refusing (device loss, contract-aligned) or bind a zero page
  (tolerant)? Decides whether 1c-class runs survive their own out-of-memory.
- D2. The HRESULT for draw refusal reason 6: E_NOTIMPL (today; also pollutes the "unimplemented DDI" trace
  scan) or E_INVALIDARG (as dispatch). Same truthfulness argument as R3.
- D3. Where the lock is taken: at creation (today) or at residency request (B1). Everything in (b) depends on it.
- D4. What happens to a VidMm-initiated page-in of an unpromised allocation under B1: keep every
  VidMm-evicted (not UMD-evicted) allocation promised (safe, saves less), or treat it as impossible and prove
  it (U3). Decides B1's safety model.
- D5. With B1, whether the LowMemoryCondition floor stays at CreateAllocation (where it would no longer take
  pages) or moves to the promise escape; and how R4's bounded "ask Windows" applies there (EXP1911 guard).
- D6. Whether the budget applications see (QueryVideoMemoryInfo from segment 3) should be reconciled with what
  the pool can lock, and by which mechanism (no KMD DDI found to move it; U2 first).
- D7. Whether A2's "refuse the whole batch before acceptance" is reported as E_OUTOFMEMORY or
  DRIVER_INTERNAL_ERROR at ExecuteCommandLists (follows the R3 decision unless U4 shows the runtime keeps the
  device on E_OUTOFMEMORY).

## 5. WHAT IS STILL UNKNOWN (one measurement each)

- U1. How much of GravityMark's ~2.9 GiB is idle (not referenced by any submission for N frames) - the whole
  value of B1. Measurement: one UMD receipt at mid-run from the trim view (`LastUseFence`/`TrimRecency` per
  slot, `umd_gpuva_windows.c:333-353` [cand]): bytes idle >= 1 s / >= 5 s / never used after creation.
- U2. What QueryVideoMemoryInfo returns on the guest (local/non-local Budget, CurrentUsage) at GravityMark start
  and while the floor refuses. Measurement: one sample from a small DXGI tool at those two moments.
- U3. Whether VidMm ever pages in an allocation the UMD evicted without a new MakeResident. Measurement: KMD
  counter of Place on allocations tagged "UMD-evicted" (escape bit), one GravityMark run with eager trims.
- U4. What the D3D12 runtime does after `pfnSetCommandListErrorCb(E_NOTIMPL / E_INVALIDARG)` and after
  E_OUTOFMEMORY from ExecuteCommandLists: Close/Execute result and GetDeviceRemovedReason. Measurement: one probe
  step that injects each code (no memory pressure needed).
- U5. Which layer refused EXP2465's application heaps (KMD floor, AllocateCb, or MakeResident MustSucceed).
  Measurement: the next real or drilled occurrence with the v17 receipt and `measure-memory-refusal` present.
- U6. macOS behaviour for idle AGX memory under pressure (wired vs purgeable/compressed). Measurement: `vm_stat`
  + `footprint` of the GravityMark process on macOS with and without a memory hog (behaviour only).
- U7. Per-granule cost of a page-out/page-in round trip (TRANSFER copy + window unmap/map). Measurement: the
  existing paging profile receipts (`PagingProfile`, `paging_windows.c:249-251`) over one forced eager trim of a
  known byte count.
- U8. Whether VidMm evicts segment-3 allocations at all during today's GravityMark runs (local budget 4 GiB).
  Measurement: count of TRANSFER segment 3 -> 0 in the paging receipts of one run.
- U9. Which GravityMark resource the reason-6 draw referenced (1c.4). Measurement: extend the draw refusal
  receipt with the unresolved VA and the root parameter index (receipt-only), read on the next occurrence.

## 6. B1 step 1 decisions (architect, 2026-11-19)

- (a) FIXED on gpu/pool-reserve-r1r3-impl (own commit, after b88e38804): a placement (VidMm page-in or move) that is
  short of the slots the held slabs can give (`AdmissionPoolSlabRoom`: free slots beyond the emergency reserve's)
  first releases releasable granules outside its own range - exactly the shortfall - and asks Windows for a slab
  only when nothing releasable is left. Mechanism: optional `ADMISSION_POOL_DEMAND_OPS.Room`, wired in
  `pool_windows.c` (`AdmissionPoolCommitRoom`); the release path is the ordinary Reclaim (owner, pin, paging
  reference, record sequence and busy-unmap checks unchanged). Reason: a request for new memory under pressure while
  free slots exist is one link of the device-loss chain (a failed page-in poisons the process, section 2).
- (b) ACCEPTED as hysteresis: after aged reclaim the pool keeps at most ADMISSION_POOL_SPARE_SLABS (one) empty 2 MiB
  slab above promise + reserve. Pressure reclaim keeps none. The strict test became the pin "at most one spare slab".
- Decision table for D1..D7: `GPU-OOM-DECISIONS-TABLE.md`.

## 7. D1 as decided (architect, 2026-11-19) and its stated limit

- Mapped path (SM5.1 DXBC, DXIL; PSO binding map active): `ResolveMappedRoot` resolves only root parameters a
  shader binding matches, so a stale VA on an unreferenced parameter is already ignored. Accepted as conforming;
  a reason 6 there stays a refusal (now E_INVALIDARG, D2).
- Identity path (SM5.0 DXBC): every visible root CBV/SRV/UAV/table with a non-zero VA is resolved. No per-PSO
  declared-register mask is built until one U9 reading shows reason 6 there for a parameter no stage declares.
- U9 receipt `measure-d3d12-root-unresolved` {0 draw | 1 dispatch, stage, root parameter (~0 none), parameter
  type, VA low, VA high, path 0 identity / 1 mapped / 2 indexed draw without index buffer, declared 1/0/2 unknown}.
  On the identity path "declared" comes from parsing the PSO's stored SM5.0 tokens with the DXBC parser on the
  refusal path only (no new PSO state).
- STATED LIMIT of the rule: "referenced" means DECLARED by a stage (dcl_* / DXIL resource), not proven read on a
  live path. FXC/DXC drop unused resources, so declared approximates used; a declared-but-unread resource with a
  stale VA is still refused.
