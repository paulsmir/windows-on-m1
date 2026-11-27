# Readback memory is write-combined for every application (GPU line, 2026-11-27, offline; architect question after EXP3023)

**Trigger.** EXP3023's gate steps receipt: copy 291 ms for ~72 MB from a readback buffer = ~250 MB/s.
Source audit (standing tree e1f86b64d; R = read in source, I = inferred, U = unknown):

## Finding: a product defect, not an internal-path artefact
**D3D12 READBACK heap.** (R) d3d12/agx_d3d12_ddi.cpp:2228-2240 CreateHeap: WRITE_BACK -> SetReadbackIntent(TRUE) ->
AgxD3d12OwnerCreateBuffer. This is the same sequence the k48 gate uses.
- The intent only selects the native reserve, not a cache type (agx_d3d12_windows.cpp:1942; umd_win32_screen.c:869-891).

**Backing paths, all write-combined.**
- (R) Native staging arena (slices <= 16 MiB): MmAllocatePagesForMdlEx(..., MmWriteCombined) and
  MmMapLockedPagesSpecifyCache(UserMode, MmWriteCombined) (render-admission/src/native_staging_windows.c:219-233).
- (R) Larger buffers: the canonical CPU-visible allocation through pfnLockCb. CreateAllocation sets only CpuVisible, never
  Cached, with the comment "never Cached for write-only" (allocation_windows.c:652-657). No segment sets CacheCoherent.
  (I) That this gives a WC user mapping.

**D3D11 staging Map(READ).** (R) Mesa d3d10umd maps it to PIPE_USAGE_STAGING. Asahi gallium asks for AGX_BO_WRITEBACK
(agx_pipe.c:567-570). Our winsys accepts the flag (agx_win32_asahi_bo.c:475) but never acts on it.
- (R/I) It ends on the same canonical allocation path, so it is WC too.

**Earlier evidence that WC reads are slow.** EXP1855: descriptor walks in WC memory cost 7 ms/frame, fixed with a cached
VirtualAlloc shadow (agx_d3d12_ddi.cpp:3549-3552).

## Contract and reference
- D3D12 D3D12_CPU_PAGE_PROPERTY_WRITE_BACK is what the runtime hands us for READBACK heaps (R).
- From the Microsoft documentation (memory, not checked here): READBACK = write-back cacheable CPU reads; UPLOAD = write-combined.
- WDDM: DXGK_ALLOCATIONINFOFLAGS_WDDM2_0.Cached plus coherency (a CacheCoherent segment, or an aperture without
  NoCacheCoherentApertureMemory) (d3dkmddi.h:3758 / 3806 / 2569 / 1956, R).
- Asahi:
  - AGX_BO_WRITEBACK -> DRM_ASAHI_GEM_WRITEBACK -> a cacheable CPU mapping (gem.rs:195 map_wc = !WRITEBACK, R).
  - Requested for PIPE_USAGE_STAGING, MAP_COHERENT and query heaps.
  - Honeykrisp maps HOST_CACHED to it.
  - GPU side: user BOs are "shared / coherent" leaves (pgtable.rs:162-167, R). No CPU cache maintenance in Mesa (I).

## Application impact (I)
- Every CPU read of GPU output runs at ~250 MB/s, about 20-50x below a cached memcpy:
  - screenshots and CopyTextureRegion into readback buffers;
  - video capture and encoders;
  - compute results;
  - query / timestamp resolves;
  - D3D11 staging Map(READ), D3D11On12 and D2D readback.
- One 4K BGRA frame (33 MB) takes ~130 ms to read: capture cannot reach 30 / 60 fps.
- Upload and write-only staging are correctly WC.

## Price: probe step AGX_D3D12_RBBW (+ D3D11 twin AGX_D3D11_STAGERB)
1. GPU-fill a 64 MiB DEFAULT buffer, copy it to a READBACK resource, signal a fence and wait.
2. Map, then memcpy into VirtualAlloc memory 3x and check the pattern.
3. Reference: a VirtualAlloc -> VirtualAlloc memcpy.
4. Print `AGX_D3D12_RBBW: PASS|FAIL rb_mbps ref_mbps ratio`. FAIL when ratio < 0.5 (WC today ~0.05) or the pattern is
   wrong.
5. Repeat with a new GPU pattern without unmapping. This is the stale-line (coherency) check.
6. Sizes 1 MiB (native arena slice) and 32 MiB (pfnLockCb path).

## Fix (owning layers; not built)
**UMD.** Carry a cached / readback request from CreateHeap (WRITE_BACK), PIPE_USAGE_STAGING and AGX_BO_WRITEBACK down to
the allocation description.
- A separate cached native arena is needed: one MDL cannot carry two cache types.
- Stop dropping AGX_BO_WRITEBACK.

**KMD.**
- MmCached pages / mapping for that arena.
- DXGK Cached for the canonical path, with the matching coherency caps / segment flag.
- The GpuMmu PTE validator currently refuses pte->CacheCoherent (gpuva_g3_paging_windows.c:945, 1890) and must accept it.

**Coherency conditions.**
- (U) Whether AGX "shared" accesses snoop the CPU caches on M1. Asahi's practice suggests yes (I).
- (U) The m1n1 stage-2 attribute for guest RAM must be Normal-WB for a cached stage-1 mapping to help. EXP1855's cached
  shadow suggests it is (I).
- If the GPU is not coherent, the CPU needs DC IVAC over the range at fence completion before it reads.
- Never alias one PA as WC and WB: the arena pages are also mapped WC in the kernel pool.

**Order.**
1. The probe on the accepted package: price and correctness baseline.
2. m1n1 stage-2 attribute check.
3. A coherency test with a cached mapping (stale-line probe).
4. Then the UMD + KMD change behind a switch, class C (contract: READBACK = WRITE_BACK), kept when correct, regardless of FPS.
