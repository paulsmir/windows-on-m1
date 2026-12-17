# B21: cached (write-back) readback memory, contract and design (GPU line, 2026-11-27, offline; no code, no hardware)

Follows `investigation/analysis/READBACK-WC-DEFECT.md` (finding: every CPU-visible buffer is write-combined; ~250 MB/s
CPU reads, EXP3023). Class C (contract).

Labels: **R** = read in source or documentation (file:line or URL), **I** = inferred, **U** = unknown,
**M** = reported by the m1n1 line (not read by us).

Trees read:
- standing driver tree `.worktrees/standing` c96dd5862 (`drivers/apple-agx`, below abbreviated `agx/`);
- pinned WDK headers `.local/reference/wdk26100`;
- Mesa reference `.local/reference/mesa` 9aa1215f;
- Asahi kernel reference `.local/reference/asahi-linux-asahi` 77cb8f24c.

Microsoft documentation is paraphrased with its URL; one short verbatim quote (copyright limit).

---

## 1. Windows contract

### 1.1 D3D12 heaps and CPU page properties
- **R** [D3D12_HEAP_TYPE](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_heap_type)
  describes READBACK as optimized for CPU reads of GPU output, best for GPU-write-once / CPU-readable data:
  "The CPU cache behavior is write-back, which is conducive for multiple sub-cache-line CPU reads."
  - The same page says an UPLOAD heap's CPU address is commonly not efficient for CPU reads.
- **R** [D3D12_CPU_PAGE_PROPERTY](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_cpu_page_property):
  WRITE_COMBINE and WRITE_BACK are distinct page properties.
  - DDI side: `D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE = 1`, `D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK = 2`
    (wdk26100/d3d12umddi.h:297-298).
  - Field: `D3D12DDI_CPU_PAGE_PROPERTY CPUPageProperty;` (d3d12umddi.h:324).
- **R** [GetCustomHeapProperties](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-getcustomheapproperties(uint_d3d12_heap_type))
  conversion table:
  - READBACK -> CPUPageProperty WRITE_BACK, pool L0, in all three architectures: NUMA, UMA without cache coherency,
    and cache-coherent UMA.
  - UPLOAD -> WRITE_COMBINE, except on cache-coherent UMA, where it is WRITE_BACK.
  - So READBACK = write-back is architecture-independent. Our UMA, non-cache-coherent answer does not relax it.
- **R** [D3D12_FEATURE_DATA_ARCHITECTURE](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_architecture):
  - With UMA true and CacheCoherentUMA false, the distinguishing trait is that upload heaps stay write-combined.
  - CacheCoherentUMA means caches are largely unified between CPU and GPU, and upload heaps become write-back.
  - The page warns that UMA alone does not mean all GPU memory can be made CPU-accessible.
- **R** DDI caps: `D3D12DDI_MEMORY_ARCHITECTURE_CAPS { BOOL UMA; BOOL IOCoherent; BOOL CacheCoherent; }`
  (d3d12umddi.h:158-163).
  - D3D11 twin: `D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS { BOOL UMA; BOOL CacheCoherent; }` (d3d10umddi.h:7386-7390).
- **R** Our answer today: `UMA = TRUE; IOCoherent = TRUE; CacheCoherent = FALSE` (agx/d3d12/agx_d3d12_ddi.cpp:521-523).
  - The comment (:514-520) already claims that AGX system-memory accesses are coherent with the CPU caches, citing
    Asahi.
  - IOCoherent TRUE is required by D3D12Core on UMA (EXP1821).
  - (I) IOCoherent TRUE is already a coherency promise. A cached READBACK mapping does not add a new promise. It makes
    the existing one load-bearing for CPU reads.

### 1.2 D3D11 staging
- **R** [D3D11_USAGE](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_usage):
  - STAGING is the usage for copy transfers from the GPU to the CPU. It is the only usage with CPU-Read in the usage
    table.
  - DYNAMIC memory may use a caching scheme that favours CPU writes and hinders reads; this is not said of STAGING.
  - (I) The documentation does not state a cache type for STAGING. The practice (Asahi agx_pipe.c, below) maps it
    write-back.

### 1.3 WDDM allocation, segment, aperture and PTE flags (pinned headers, exact lines)
- `d3dkmddi.h:3804  UINT    CpuVisible                      : 1;    // 0x00000001` (DXGK_ALLOCATIONINFOFLAGS_WDDM2_0)
- `d3dkmddi.h:3806  UINT    Cached                          : 1;    // 0x00000004`
- `d3dkmddi.h:3756/3758` same two bits in the legacy DXGK_ALLOCATIONINFOFLAGS.
- `d3dkmddi.h:2567  UINT    CpuVisible                        : 1;    // 0x00000004` (DXGK_SEGMENTFLAGS)
- `d3dkmddi.h:2569  UINT    CacheCoherent                     : 1;    // 0x00000010`
- `d3dkmddi.h:1956  UINT    NoCacheCoherentApertureMemory   : 1;    // Driver does not support cache coherent aperture memory.`
  (DXGK_PRESENTATIONCAPS, WIN8+). This is the current name of the aperture coherency capability.
- `d3dkmddi.h:2123  UINT CacheCoherentMemorySupported           : 1;` (DXGK_GPUMMUCAPS)
- `d3dkmddi.h:4668  UINT    CacheCoherent   : 1;    // 0x00000001` (DXGK_MAPAPERTUREFLAGS)
- `d3dukmdt.h:323   ULONGLONG CacheCoherent         :  1;` (DXGK_PTE, bit 2)
- Also present: `d3dkmddi.h:2186 GpuVaIommuCacheCoherent` (WDDM3.1 IOMMU caps). Not used by us.

Semantics (R, paraphrased):
- [DXGK_ALLOCATIONINFOFLAGS_WDDM2_0](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_allocationinfoflags_wddm2_0):
  - **Cached**: the backing store is allocated cached; the default is write-combined.
    - When a Cached allocation is used in a segment that is not cache coherent (the page names memory segments and
      AGP), VidMm keeps it coherent by flushing it from the CPU cache at appropriate times.
    - The driver should set Cached for allocations read by the application or the UMD, and never for write-only
      allocations.
    - Cached requires CpuVisible and is not allowed on the primary.
  - **ExistingSysMem + Cached**: tells VidMm that the existing memory was mapped cacheable. Omitting Cached on
    cacheable existing memory leaves coherency to the driver.
- [DXGK_SEGMENTFLAGS](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_segmentflags):
  - **CacheCoherent**: the aperture segment can keep coherency with cacheable pages mapped into it. Valid only with
    Aperture; it has no meaning for a memory segment.
  - **CpuVisible**: a memory segment is CPU-accessible at CpuTranslatedAddress.
  - SupportsCachedCpuHostAperture exists, for host-aperture designs only.
- [DXGK_PTE](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-_dxgk_pte):
  CacheCoherent means the page is cache coherent between the CPU and the GPU.
- [DXGK_GPUMMUCAPS](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_gpummucaps):
  CacheCoherentMemorySupported means the driver honours the PTE CacheCoherent bit and can do I/O-coherent transfers to
  system memory.
- [DXGK_PRESENTATIONCAPS](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_presentationcaps):
  - NoCacheCoherentApertureMemory: the driver does not support cache-coherent aperture memory.
  - SupportKernelModeCommandBuffer should only be reported when a cache-coherent aperture segment exists.

What VidMm requires for a Cached CPU-visible allocation:
- **R** Coherency must come from either:
  - (a) a CacheCoherent aperture segment, with GpuMmu, PTE CacheCoherent plus GPUMMUCAPS.CacheCoherentMemorySupported;
    or
  - (b) VidMm flushing the CPU cache itself, for a segment that is not coherent.
- **U** When and how VidMm performs (b) under GpuMmu, where VidMm does not see GPU writes. The documentation describes
  (b) only for paging into memory and AGP segments.
- **U** The CPU cache attribute VidMm uses for the user view of an allocation that lives in a *memory segment*
  (CpuTranslatedAddress).
  - The Cached text calls memory segments "not cache coherent".
  - (I) VidMm maps the segment view write-combined whatever Cached says. Cached then affects only the system-memory
    backing store.

---

## 2. AGX / Asahi contract

**Mesa (userspace)**
- **R** `AGX_BO_WRITEBACK = 1 << 3`, commented "mapped write-back on the CPU (else, write combine)"
  (mesa src/asahi/lib/agx_bo.h:29-30).
- **R** It becomes `DRM_ASAHI_GEM_WRITEBACK` (agx_device.c:177-178). It is the only CPU cache selector.
- **R** Gallium sets it in three places:
  - for `PIPE_USAGE_STAGING` or `PIPE_RESOURCE_FLAG_MAP_COHERENT` (agx_pipe.c:567-571), and under `AGX_DBG_NOWC`
    (:574-576);
  - for shadow reallocations that need a CPU copy (:684, "cached-coherent memory");
  - for query heaps (agx_query.c:72, :167) and timestamps (agx_pipe.c:1836).
  - Default: WC (agx_pipe.c:564-565).
- **R** Honeykrisp:
  - `HOST_CACHED` -> `AGX_BO_WRITEBACK` (hk_device_memory.c:213-214).
  - It advertises a memory type that is `HOST_VISIBLE | HOST_COHERENT | HOST_CACHED` (hk_physical_device.c:1310-1314).
  - Vulkan HOST_COHERENT means no vkInvalidate/vkFlush is needed. (R spec meaning; I that Asahi relies on it.)
- **R** Mesa does no CPU cache maintenance for BOs.
  - A grep for `dc civac|dc ivac|__builtin___clear_cache|dcache|dma_sync|sync_bo` over src/asahi and
    src/gallium/drivers/asahi finds none.
  - `hk_cdm_cache_flush` (hk_cmd_dispatch.c:45-53) is a *GPU* CDM barrier, not CPU maintenance.

**Kernel (drivers/gpu/drm/asahi)**
- **R** `map_wc = flags & DRM_ASAHI_GEM_WRITEBACK == 0` (gem.rs:195). Kernel objects use `map_wc: false` (gem.rs:165).
- **R** gem_create accepts only WRITEBACK | VM_PRIVATE (file.rs:476-478).
- **R** The shmem helper applies WC only in the user mmap: `pgprot_writecombine` when map_wc
  (drm_gem_shmem_helper.c:750-751).
  - The page-array WC conversion is `#ifdef CONFIG_X86` only (drm_gem_shmem_helper.c:228-236).
  - (I) On arm64 Linux a WC user mapping coexists with the cacheable linear-map alias of the same pages. Linux does
    not avoid that alias.
- **R** GPU page attributes:
  - Every user bind uses `PROT_GPU_SHARED_RW/RO/WO` (file.rs:640-648; also file.rs:398, :430, gpu.rs:496).
  - These are `AP_GPU` + `MEMATTR_UNCACHED` (= 2), commented "GPU shared/coherent" (pgtable.rs:162-167).
  - Constants: `MEMATTR_CACHED 0, DEV 1, UNCACHED 2` (pgtable.rs:81-83).
  - The user BO leaf attribute does not depend on WRITEBACK: one GPU attribute for both CPU cache types.
- **R** GPU-side "cached non-coherent" (MEMATTR_CACHED with non-GPU AP) is used for firmware-private objects only.
  - At unmap it is remapped uncached and flushed through a firmware cache-invalidate request
    (pgtable.rs:232-234; mmu.rs:785-801, :661).
  - This is GPU cache maintenance, not CPU.
- **R** BO pages are pinned with `dma_map_sgtable(..., DMA_BIDIRECTIONAL)` once (drm_gem_shmem_helper.c:821;
  mmu.rs:1090/1137/1196 use `owned_sg_table`).
  - **R** The t8103 `gpu@206400000` node has no `dma-coherent` (t8103.dtsi:477-500). Only PCIe carries it
    (t8103.dtsi:1731).
  - **I** So arm64 does one cache clean at pin time. There is no per-job `dma_sync_*` anywhere in the driver: a grep
    for dma_sync / dcache / sync_for finds none.
- **I (strong)** Asahi's runtime correctness for cached BOs therefore relies on hardware coherency:
  - GPU accesses through a "shared" leaf snoop, or are coherent with, the CPU caches;
  - the only maintenance is the one-time clean at pin;
  - HOST_COHERENT | HOST_CACHED is advertised.
- **U** No Asahi source states the fabric property explicitly. The evidence is practice, not documentation.

---

## 3. Our current translation (standing c96dd5862)

**D3D12 READBACK path.**
- **R** CreateHeap: `readback = arg.CPUPageProperty == ..._WRITE_BACK` -> `AgxD3d12OwnerSetReadbackIntent(owner, TRUE)`
  -> `AgxD3d12OwnerCreateBuffer` (agx/d3d12/agx_d3d12_ddi.cpp:2234-2242).
  - The intent only selects the native readback reserve (agx/mesa/winsys/agx_d3d12_windows.cpp:1942-1945;
    agx/render-admission/umd/src/umd_win32_screen.c:869-895). It carries no cache type.
- **R** `AgxD3d12OwnerCreateBuffer` builds every heap, DEFAULT and UPLOAD included, with `templ.usage =
  PIPE_USAGE_STAGING` (agx_d3d12_windows.cpp:1907; also the upload ring :1707 and texture staging :4532/:4600).
  - **I** Asahi gallium therefore already asks for `AGX_BO_WRITEBACK` on every D3D12 heap BO (agx_pipe.c:567-571).
  - Consequence: honouring the flag naively would make DEFAULT and UPLOAD heaps cached too. See 4.1.
- **R** Winsys: `allowed = AGX_BO_LOW_VA|AGX_BO_EXEC|AGX_BO_WRITEBACK|AGX_BO_READONLY`
  (agx/mesa/winsys/agx_win32_asahi_bo.c:475). The flag passes validation.
  - It does not affect class or access (:494-505). It is lost there.
  - The BO cache key includes the flags (`cache_take(b,bytes,(unsigned)flags,cls)`, :518), so cached and WC BOs would
    not mix.

**D3D11 STAGING path.**
- **R** d3d10umd maps `D3D10_DDI_USAGE_STAGING` to `PIPE_USAGE_STAGING` (mesa
  src/gallium/frontends/d3d10umd/Resource.cpp:83-84).
- **R/I** That requests WRITEBACK and ends in the same winsys drop.

**Backings, all write-combined.**
- **R** Native staging arena (slices up to 16 MiB):
  - `MmAllocatePagesForMdlEx(..., MmWriteCombined, MM_ALLOCATE_REQUIRE_CONTIGUOUS_CHUNKS | ...)`
    (agx/render-admission/src/native_staging_windows.c:219-221).
  - `MmMapLockedPagesSpecifyCache(ring->Mdl, UserMode, MmWriteCombined, ...)` (:232-233).
  - That user view is the **only CPU mapping** of arena pages: no KernelMode map in the file (grep).
  - VidMm sees a slice as an `ExistingSysMem` allocation, aperture segment 1, with no Cached flag
    (allocation_windows.c:670-689). The UMD passes the arena user VA as `pSystemMem` (umd_win32_screen.c:1072-1080).
  - The UMD zeroes the slice through that view on every reuse (umd_win32_screen.c:1074-1077).
- **R** Canonical path (larger buffers, pfnLockCb): `info->FlagsWddm2.CpuVisible = description->CpuVisible`, with no
  Cached. The comment cites "never Cached for write-only" (allocation_windows.c:653-657).
  - These live in memory segments: 2, the firmware-reserved DDR (memory_windows.c:99-115), and 3, the driver pool
    (memory_windows.c:118-127).
- **R** Pool segment 3 pages are allocated `MmWriteCombined` and also mapped **KernelMode WC**:
  - pool_windows.c:136-138 and :376-377 (allocation);
  - :1138 (demand granule kernel map);
  - :2196-2197 (whole-pool kernel map `Context->PoolCpu`).
  - **I** The VidMm user view of segment 3 maps CpuTranslatedAddress, which is the pool window IPA
    (memory_windows.c:126-127; pool_windows.c:21-22). Its cache type is VidMm's choice (U, see 1.3).
- **R** Segments: no segment sets `CacheCoherent` (memory_windows.c:21-60 sets only Aperture / CpuVisible /
  PopulatedFromSystemMemory / Use64KB / budget group).
  - `NoCacheCoherentApertureMemory` is never set (grep).
  - `SupportKernelModeCommandBuffer = 0`, with the comment "GPU aperture is not declared cache-coherent"
    (lifecycle.c:1375-1378).
- **R** GpuMmu caps: `RtlZeroMemory(caps)` and then no `CacheCoherentMemorySupported` (lifecycle.c:1428-1440), so it is
  0. VidMm should never send PTE CacheCoherent.
  - The validator refuses it anyway: `if (pte->Zero || pte->CacheCoherent || pte->NoExecute || ...)`
    (gpuva_g3_paging_windows.c:945, :1890).
- **R** GPU page attribute of user / readback pages today:
  - GpuMmu leaves are published by the m1n1 broker through `AGX_GPUVA_V5_UPDATE_LEAF`, Flags = 15, with no
    PRIVATE_CACHED (agx/shared/src/apple_agx_gpuva_g3_graph.c:739-747; `cached` is set only for opted-in GPU-private
    leaves, :645).
  - The broker ABI says the default leaf is the "shared/coherent" one and that bit 4 asks for MEMATTR 0 instead
    (agx/shared/include/apple_agx_gpuva_broker_v5.h:63-68).
  - The KMD's own UAT encoder maps `AppleAgxUatGpuSharedReadWrite` to `ATTR_SHARED_INNER_NC = 2`, `AP_GPU`
    (agx/shared/src/apple_agx_uat.c:24-26, :95-99). It is used for residency objects (apple_agx_residency.c:169-176,
    :241-246).
  - **I** This is Asahi's `PROT_GPU_SHARED_*` (MEMATTR 2, AP_GPU). The leaf bits written by m1n1 itself were not read
    here (U).

---

## 4. Proposed translation (design only)

### 4.1 Switch and request plumbing
- **Switch:** registry DWORD `AgxReadbackCached` under the adapter key. The KMD reads it at StartDevice and echoes it in
  a receipt. The UMD reads it through the existing adapter-info escape, not its own registry read, so one value
  governs both sides.
  - Build default 0 until the stale-line probe passes on hardware; then default 1.
  - The switch is ANDed with the per-GPU coherency field (4.4). With the field false, the switch has no effect.
- **The cached request is an explicit allocation attribute `CpuCached`** in the UMD -> KMD allocation description.
  It comes from these sources:
  1. D3D12 `CreateHeap` with `CPUPageProperty == WRITE_BACK`, which covers READBACK and CUSTOM WRITE_BACK. It extends
     the existing readback-intent window (agx_d3d12_ddi.cpp:2234-2242) to carry a cache type as well as the reserve.
  2. D3D11 / d3d10umd `D3D10_DDI_USAGE_STAGING` resources with CPU read access (`D3D10_DDI_CPU_ACCESS_READ`).
  3. Winsys `AGX_BO_WRITEBACK`, **only when it does not come from the D3D12 owner's blanket `PIPE_USAGE_STAGING`**.
     - Mechanism: the owner sets a per-call `CacheIntent` (WC | WB) on the backend around `resource_create`, the same
       pattern as `EncoderAllocationIntent` (agx_win32_asahi_bo.c:496). The winsys honours `AGX_BO_WRITEBACK` only
       when CacheIntent is WB, or when no owner intent is active (D3D11, query heaps, shadows).
     - Without that, every DEFAULT and UPLOAD heap would turn cached, which the contract does not ask for
       (GetCustomHeapProperties: UPLOAD = WC on non-CC UMA).
- Query heaps and timestamp BOs (agx_query.c:72/167, agx_pipe.c:1836) get WB through (3). This matches Asahi.

### 4.2 Backing: a separate cached native arena (SUPERSEDED by 4.5 after the architect review; kept for the record)
- One MDL has one cache type (`MmAllocatePagesForMdlEx` CacheType). The cached request therefore uses **a second
  native arena family** (`NativeStagingCached[]`) beside today's WC rings. (Note: "native_staging" names one MDL
  per ring.)
  - Allocation: `MmAllocatePagesForMdlEx(low, high, skip=64 KiB, bytes, MmCached, REQUIRE_CONTIGUOUS_CHUNKS |
    FULLY_REQUIRED)`.
  - Mapping: `MmMapLockedPagesSpecifyCache(UserMode, MmCached, ...)`.
  - Same geometry gate (NativeGeometry, 16 KiB groups), token, owner and retirement rules as the WC ring.
- KMD create-allocation for a cached slice: `ExistingSysMem = 1`, `Cached = 1`, `CpuVisible = 1`, aperture segment 1,
  as today plus Cached.
  - Per 1.3, Cached + ExistingSysMem is the documented way to tell VidMm the existing memory is cacheable.
- Slices above 16 MiB:
  - (a, proposed) raise the cached slice limit up to the ring size (NATIVE_RING_MAX_BYTES = 128 MiB,
    native_staging_windows.c:21) and fall back to WC when the cached arena is full;
  - (b, rejected for now) Cached on the canonical memory-segment path. The documentation gives memory segments no
    coherent mode (CacheCoherent is aperture-only), and the CPU view of segment 3 aliases kernel WC mappings (4.3).
  - The canonical path stays WC. A cached-arena miss is counted in a receipt (`measure-readback-cached-fallback`).
- Should a canonical cached path be needed later: the documented form is a **CacheCoherent aperture segment** plus
  GPUMMUCAPS.CacheCoherentMemorySupported plus PTE CacheCoherent acceptance. The validator change is then:
  - accept `pte->CacheCoherent` only when the segment is the aperture, the per-GPU coherency field is true and the
    switch is on;
  - keep refusing it on segments 2 and 3.
  - It must not be built before the probe proves coherency. It is not needed for the arena path, because VidMm sends
    PTE CacheCoherent only when the cap is set (I).

### 4.3 Invariant: never alias one physical page as WC and WB
- **Enforcement today (R):**
  - WC native arena pages have exactly one CPU mapping (user, WC). There is no kernel VA (native_staging_windows.c:232;
    no other MmMapLockedPages* in the file).
  - Pool pages have two WC mappings (kernel PoolCpu / granule maps and the VidMm view) and no cached one.
- **Cached arena rule:**
  - Pages come from their own MDL allocated `MmCached`, are mapped only `MmCached`, and are never handed to the pool,
    the WC ring, or any `MmWriteCombined` map.
  - The KMD never maps them KernelMode. Any future kernel touch (receipts, zeroing) must use `MmCached`.
  - Assert at map time: `ring->CacheType == requested CacheType`, with a receipt on refusal.
  - Slices are never moved between families; a recycled ring keeps its family.
  - **I** Windows' own linear / PFN tracking: Mm records the cache attribute requested at
    `MmAllocatePagesForMdlEx`. Mapping with the same type creates no mismatched alias. (U whether Mm overrides a
    conflicting MapLocked request on ARM64; the rule avoids the case.)
- **GPU side:** the UAT leaf stays the shared leaf (MEMATTR 2, AP_GPU), the same attribute as today. The cached
  family changes only the CPU stage-1 attribute.
  - Under m1n1 (M, 6.1) that attribute combines with stage-2 Normal-WB into Normal-WB.

### 4.4 Coherency from the GPU description, not a constant
- Add a per-part field `CpuIoCoherent` (values: Coherent / NonCoherent / Unknown) to the per-generation GPU
  description. That is the table GPU_DRIVER_ARCHITECTURE.md section 6 extends for the M4 Pro port. Exact header to be
  chosen with that table.
  - G13 / J313 = Unknown until the probe; then Coherent or NonCoherent from the EXP verdict.
  - Every other part = Unknown until probed.
- Logic reads only the field:
  - **Coherent:** cached arena with no CPU maintenance (the Asahi model).
  - **NonCoherent:** cached arena plus explicit maintenance by the KMD, at EL1, through a KMD escape/fence hook:
    - **before GPU use:** clean (`DC CVAC`) the range after any CPU write. This covers the UMD's zero-on-reuse
      (umd_win32_screen.c:1076). Otherwise a dirty zero line evicted later would overwrite GPU output.
    - **after GPU completion, before the CPU read:** clean+invalidate (`DC CIVAC`) the slice when its fence completes,
      i.e. at the Map/Lock that waits on it.
    - `DC IVAC` is acceptable only for ranges known clean. CIVAC is the safe default.
    - Line size from `CTR_EL0.DminLine` read in the KMD.
  - **Unknown:** stay WC (today's behaviour), with the switch forced off and a receipt reason.
- The D3D12 caps answer (`IOCoherent TRUE`, `CacheCoherent FALSE`) does not change in any branch.
  CacheCoherentUMA would also make UPLOAD write-back, which is a separate decision.


### 4.5 Revision 2 (architect review of df500c1f3): every readback size, not only arena slices

**Review gap.** With the canonical path left write-combined, readback buffers above the 16 MiB arena slice stay slow.
Those are the cases that matter: a 4K BGRA frame is about 33 MB, and capture and compute results are large.

**What bounds each backing today (R).**
| backing | size limit | who manages residency / trim | CPU attribute |
|---|---|---|---|
| native staging arena slices (ExistingSysMem, aperture segment 1) | slice <= 16 MiB; ring <= `ADMISSION_NATIVE_STAGING_MAX_BYTES` 128 MiB (render_win32_transport.h:15); all native staging charged against `ADMISSION_NATIVE_STAGING_BUDGET_BYTES` 64 MiB and a quarter of the aperture CommitLimit (:20-21, pool_windows.c:1075-1084, RC62 / EXP1984) | the driver (rings, retirement); VidMm sees pinned ExistingSysMem | WC |
| aperture segment 1 (DXGK_SEGMENTTYPE_SYSMEM, memory_windows.c AdmissionDescribeSegment5) | `ADMISSION_APERTURE_BYTES` = 0x10000000 = 256 MiB GPU VA window (memory_runtime_windows.c:9-10); EXP1984: a 256 MiB NON_LOCAL budget | VidMm (budget group NonLocal) | per allocation (Cached flag) |
| canonical allocations (segments 2 firmware DDR and 3 driver pool) | segment sizes (GBs) | VidMm, segment 3 backed by the driver pool | VidMm's CPU view of CpuTranslatedAddress; pool pages also have kernel WC mappings |

**Size distribution the fix must cover.**
- **D3D12 READBACK and CUSTOM WRITE_BACK heaps** are created rarely and stay alive: query and timestamp resolves (bytes), per-frame captures (8 MB at 1080p, 33 MB at 4K BGRA, about 66 MB at 4K FP16), and compute outputs (unbounded).
- **D3D11 STAGING:** the same, plus per-frame Map of small staging textures.
- **GM itself:** not known. measure-d3d12-heap carries no CPU page property, so GM's READBACK sizes are not visible in the EXP3022 receipts. EXP3022 shows 3 query heaps. The diagnostic package (sequence step 2) adds the page property and size to that receipt. Expected beneficiaries: capture, compute and the RBBW probe sizes (1 / 32 / 64 MiB), not GM's score.
- **Rule.** Every size up to the largest single allocation the GPU can keep resident must be cached. Only an allocation that cannot be resident at all may fall back.

**Choice: VidMm-managed cached allocations in a cache-coherent system-memory (aperture) segment.** No cached arena; this
replaces 4.2.
- **Documented form (R, pinned WDK 26100 headers; semantics in 1.3).**
  - `d3dkmddi.h:3806 Cached` (DXGK_ALLOCATIONINFOFLAGS_WDDM2_0): the backing store is cached. Requires CpuVisible. Meant for allocations the application or UMD reads.
  - `d3dkmddi.h:2569 CacheCoherent` (DXGK_SEGMENTFLAGS): an aperture segment that keeps coherency with cacheable pages mapped into it. Aperture-only.
  - `d3dkmddi.h:2123 CacheCoherentMemorySupported` (DXGK_GPUMMUCAPS): the driver honours `d3dukmdt.h:323` DXGK_PTE.CacheCoherent.
  - `d3dkmddi.h:1956 NoCacheCoherentApertureMemory` (DXGK_PRESENTATIONCAPS): stays 0. We already never set it.
- **Why VidMm and not a grown arena.** The architect's list for a large cached arena is limit, growth, trim under memory pressure, and exhaustion behaviour. That list is exactly what VidMm already does for system-memory segment allocations: budget per NonLocal group, trim, eviction, offer/reclaim. With an arena we would re-implement it and still be bound by the same aperture budget (RC62: arena BOs over the NonLocal budget made MakeResident fail with CantTrimFurther). VidMm allocates fresh pages per allocation with the requested cache type and the KMD never maps them, so the WC / WB alias rule (4.3) holds by construction.
- **Why not Cached on the canonical memory-segment path.**
  - The documentation gives memory segments no coherent mode: CacheCoherent is aperture-only.
  - The cache type of VidMm's CPU view of a memory segment is not documented (U, 1.3).
  - Segment 3 pool pages already carry kernel WC mappings (pool_windows.c:136-138, :1138, :2196-2197). A cached user view would alias them, violating 4.3.
- **Changes, all behind `AgxReadbackCached` AND `CpuIoCoherent == Coherent` (4.4).**
  1. **Segment 1:** `Flags.CacheCoherent = 1` in AdmissionDescribeSegment5. Non-Cached allocations in it stay WC: the flag says the segment *can* keep coherency, not that every page is cached.
  2. **GpuMmu caps:** `CacheCoherentMemorySupported = 1` (lifecycle.c:1428-1440 today zeroes caps). VidMm then sets PTE.CacheCoherent for Cached allocations (I, per the caps text).
  3. **PTE validator** (gpuva_g3_paging_windows.c:945, :1890):
     - accept `pte->CacheCoherent` only for segment 1 pages, only when the field is Coherent and the switch is on; refuse it on segments 2 and 3 as today;
     - the GPU leaf keeps the shared attribute (MEMATTR 2, AP_GPU), with no new UAT attribute. RBSTALE proves that this attribute snoops.
  4. **Create-allocation for a CpuCached request (4.1):**
     - `FlagsWddm2.Cached = 1`, `CpuVisible = 1`;
     - not ExistingSysMem;
     - `PreferredSegment.SegmentId0 = 1`, Supported{Read,Write}SegmentSet = aperture only (allocation_windows.c:542-552 today prefer segment 2).
  5. **Aperture size:** `ADMISSION_APERTURE_BYTES` 256 MiB -> 2 GiB.
     - Cost: the aperture page map grows from 65536 to 524288 entries (ApertureEntries, 4 KiB pages, 8 bytes each = 4 MiB of nonpaged map) plus 1.75 GiB more GPU VA in the window at 0x1600000000. The window must not collide with the local GPU VA layout; to check in the GPU VA map before code.
     - **I:** VidMm's NonLocal budget follows the segment size (EXP1984 budget 256 MiB = the aperture). To be confirmed on the first boot with the larger aperture: the guest's QueryVideoMemoryInfo NonLocal budget.
     - This is the only change that touches every aperture user, so it is staged separately (stage 2 below).
- **Exhaustion.**
  - A cached allocation larger than half the aperture is not attempted cached: the UMD routes it to the canonical WC path and writes `measure-readback-cached-fallback {bytes, reason 1 size}`.
  - A cached create or MakeResident that fails is retried once on the canonical WC path: same receipt, reason 2 create / 3 residency.
  - The application never sees a failure caused by the cache choice.
- **Stages.**
  - **Stage 1:** steps 1-4 with the 256 MiB aperture. Every readback up to 128 MiB is cached; larger ones fall back and are counted. This is the stated first stage, not the end state.
  - **Stage 2:** step 5, the 2 GiB aperture. Readbacks up to 1 GiB are cached.
  - Each stage has its own RBBW ratio acceptance at 1 / 32 / 64 MiB plus one size above the previous stage's limit (256 MiB for stage 2).
- **NonCoherent result (RBSTALE mismatch).**
  - The documentation describes VidMm flushing Cached allocations only for non-coherent *segments* in the paging sense (1.3, U under GpuMmu). It does not see GPU writes.
  - So the field becomes NonCoherent, the switch has no effect, and readback stays WC.
  - A maintenance design (DC CIVAC at fence completion, DC CVAC before GPU use, 4.4) is priced separately before any build.

### 4.6 D3D11 STAGING Map(READ_WRITE), D3D12 CUSTOM WRITE_BACK, and resources both written and read
| request | backing | why |
|---|---|---|
| D3D11 STAGING with CPU_ACCESS_READ (Map READ or READ_WRITE) | cached (4.5) | the contract: staging is CPU-read memory; READ_WRITE adds CPU writes to the same pages |
| D3D11 STAGING with CPU_ACCESS_WRITE only | WC (today) | write-only: Cached is documented for read allocations only (`Cached` text) |
| D3D12 READBACK heap | cached | CPUPageProperty WRITE_BACK |
| D3D12 CUSTOM heap, CPUPageProperty WRITE_BACK (any MemoryPool L0) | cached | the application asked for WRITE_BACK explicitly |
| D3D12 CUSTOM heap WRITE_COMBINE, UPLOAD heap, DEFAULT heap | WC / not CPU-visible (today) | not a cache request; 4.1 keeps the blanket PIPE_USAGE_STAGING from turning them cached |

**A resource the application both writes and reads on the CPU** (READ_WRITE staging, a CUSTOM WRITE_BACK heap used as an upload source and a readback target, a UAV in a WRITE_BACK custom heap):
- It stays on one cached allocation. It is never split, never remapped, and never moved to WC while alive (4.3).
- It is correct only if coherency holds in both directions:
  - a GPU read must see CPU-written lines that are still dirty in the CPU cache;
  - a CPU read must see GPU writes without a stale line.
- RBSTALE therefore tests both orders (CPU write -> GPU read; GPU write -> CPU read), at line and page boundaries and across sizes, repeated (architect's sequence step 2).
- Coherent in one direction only gives NonCoherent: the whole cached path stays off. No per-direction half-measure.
- A UAV in a WRITE_BACK custom heap is GPU-accessed through the same shared leaf (MEMATTR 2). Nothing changes on the GPU side.


### 4.7 Before code (architect, rev 2 accepted): exact header lines, obligations, existing segment-1 users
**Header lines** (pinned WDK 26100, `.local/reference/wdk26100`, re-read 2026-11-27):
- `d3dkmddi.h:2569  UINT    CacheCoherent                     : 1;    // 0x00000010`
  - It sits in DXGK_SEGMENTFLAGS (struct at d3dkmddi.h:2560-2600). DXGK_SEGMENTDESCRIPTOR5 carries the segment's flags (`d3dkmddi.h:11105 DXGK_SEGMENTFLAGS Flags;`). That is the descriptor we return from AdmissionDdiQuerySegment5 (memory_windows.c, AdmissionDescribeSegment5).
- `d3dkmddi.h:2123  UINT CacheCoherentMemorySupported           : 1;` (DXGK_GPUMMUCAPS).
- `d3dkmddi.h:4668  UINT    CacheCoherent   : 1;    // 0x00000001`
  - This is DXGK_MAPAPERTUREFLAGS, carried in DXGKARG_BUILDPAGINGBUFFER.MapApertureSegment.Flags (`d3dkmddi.h:4957 DXGK_MAPAPERTUREFLAGS Flags;`).
- `d3dukmdt.h:323   ULONGLONG CacheCoherent         :  1;` (DXGK_PTE).
- `d3dkmddi.h:1956  UINT    NoCacheCoherentApertureMemory   : 1;` stays 0.

**Segment 1 is mapped in two ways (R), and both must honour the flag.**
1. **Aperture mapping.** VidMm calls DXGK_OPERATION_MAP_APERTURE_SEGMENT. Our handler (paging_windows.c:62-74) passes offset, MDL and page count to AdmissionMemoryRuntimeMapAperture and **ignores MapApertureSegment.Flags** today.
2. **Process GPU VA.** GpuMmu UpdatePageTable PTEs with Segment 1 go through the G3 validator (gpuva_g3_paging_windows.c:945, :1890), which refuses PTE.CacheCoherent today.

**Obligations of declaring segment 1 CacheCoherent** (R for the fields, documentation in 1.3; I where marked):
- (a) A cacheable page that VidMm maps into the segment must be accessed coherently by the GPU. VidMm therefore does no CPU cache flushing for Cached allocations in this segment (1.3, Cached: VidMm flushes only for non-coherent segments).
  - So `MapApertureSegment.Flags.CacheCoherent = 1` must map those pages with the snooping GPU attribute.
  - `PTE.CacheCoherent = 1` must be accepted for Segment 1 and mapped with the same attribute.
- (b) **I.** VidMm sets those bits only for allocations created with `Cached = 1` (the Cached text in 1.3 ties coherent treatment to the allocation flag). Every other allocation in segment 1 arrives with Flags.CacheCoherent = 0 / PTE.CacheCoherent = 0.
  - This is checked by receipt: the first diagnostic boot counts map operations by flag value. A coherent map for an allocation we did not create Cached stops the experiment.
- (c) GPUMMUCAPS.CacheCoherentMemorySupported = 1 is the GpuMmu half of (a). Without it VidMm would not send PTE.CacheCoherent (I) and the process-VA view of a Cached allocation would be mapped without the coherent attribute.
- (d) **SupportKernelModeCommandBuffer stays 0.** Declaring the aperture coherent makes it *allowed*, not required (DXGK_PRESENTATIONCAPS text in 1.3). Out of scope.

**What changes for the existing WC users of segment 1: nothing.**
- **Native staging arena slices** are ExistingSysMem, aperture segment 1, created without Cached (allocation_windows.c:670-689). Their MapApertureSegment.Flags.CacheCoherent stays 0 (I, (b)). They keep today's mapping, i.e. the same UAT leaf attribute, and their CPU view remains the arena's user WC map.
- **Other segment-1 allocations** (CpuVisible fallbacks with no Cached): unchanged, for the same reason.
- **Guarantee in code:**
  - the mapping attribute is chosen per map operation from the flag, never per segment;
  - the default branch is exactly today's call;
  - a regression test pins that `Flags.Value == 0` produces a byte-identical aperture mapping (same leaf words) before and after the change.
- **On the GPU side, MEMATTR is unchanged too.** If RBSTALE shows today's shared leaf (MEMATTR 2) is already snooping, the "coherent attribute" *is* today's attribute, and the flag only gates acceptance. If it is not snooping, the coherent case needs a different leaf attribute; that option is not designed until RBSTALE says so.

**Sequence (architect):**
1. RBBW baseline on 2883 (slotted now).
2. Diagnostic package: switch default off, RBSTALE both orders, plus the map-flag receipt from (b).
3. Only then the stage-1 product change, with the RBBW ratio as acceptance.

---

## 5. Stale-line probe design (catches a non-coherent GPU)

**Step `AGX_D3D12_RBSTALE`, D3D11 twin `AGX_D3D11_STAGESTALE`.**
- Runs on the cached arena with the switch on, after `AGX_D3D12_RBBW` (bandwidth) from the defect note.
- **Writers:** two GPU producers, because coherency may differ per path:
  - W1: CopyBufferRegion from a DEFAULT buffer;
  - W2: compute UAV store directly into the readback-backed buffer. W2 uses CUSTOM WRITE_BACK, because READBACK must
    stay COPY_DEST.
- **Patterns:** each 32-bit word = `seed ^ (byte_offset * 0x9E3779B1)`. Seeds A, B, C differ per phase, so a stale word
  identifies its phase.
- **Phases, without unmapping between them** (Map once, persistent pointer):
  - **P1 GPU-first:** GPU writes A, fence; CPU reads the range and checks A.
  - **P2 stale line:** the CPU has just read A, so the lines are resident. GPU writes B, fence; CPU reads and checks
    B. A word reading A = stale CPU line.
  - **P3 CPU-first:** CPU writes C over the range (dirty lines). The GPU then writes A with no CPU read in between;
    fence; CPU reads.
    - Expect A. A word reading C = a CPU dirty line surviving the GPU write (the zero-on-reuse hazard).
    - Then sleep 50 ms, re-read, expect A again. A late eviction of the dirty line would show C now.
  - **P4 GPU-reads-CPU:** CPU writes C, then the GPU copies the readback range to a DEFAULT buffer and that to a
    checker buffer. Expect C. This is the CPU -> GPU direction, for the UPLOAD / CUSTOM-WB use.
- **Geometry:** each phase runs over these ranges:
  - offsets 0, 60, 64, 120, 128, 4092, 4096, 16380, 16384, 65532 bytes;
  - lengths 4, 60, 64, 68, 124, 128, 132, 4096, 16384, 16388, 1 MiB.
  - This crosses 64 B and 128 B lines, the 4 KiB Windows page and the 16 KiB UAT page.
  - Partial-range reads: the CPU reads only the sub-range [off, off+len). The GPU writes the whole 1 MiB slice, so
    untouched neighbours keep earlier lines cached.
- **Line size:** report `GetLogicalProcessorInformationEx(RelationCache)` L1D/L2 LineSize. The KMD receipt adds
  CTR_EL0.DminLine.
- **Sizes:** 1 MiB (cached arena) and 15 MiB (top of the cached slice range). 32 MiB too if 4.2(a) raises the limit.
- **Repetitions:** 64 rounds per phase and range, alternating W1 and W2.
- **Output** (one line per phase and size, repo style):
  - `AGX_D3D12_RBSTALE: PASS phase=P2 writer=W1 size=1048576 ranges=11 rounds=64 bad_words=0 first_bad=-1 line=128 coherent_field=Unknown switch=1`
  - `AGX_D3D12_RBSTALE: FAIL phase=P3 writer=W2 size=1048576 off=4096 len=68 bad_words=17 first_bad=4100 seen=C expected=A`
  - Summary: `AGX_D3D12_RBSTALE: PASS|FAIL total_bad=<n> phases=4 verdict=Coherent|NonCoherent`.
- **Verdict mapping:**
  - all PASS -> `CpuIoCoherent = Coherent` for G13;
  - any P2 or P3 FAIL -> NonCoherent. Rerun with the 4.4 maintenance on, which must PASS; otherwise stay WC.
  - A P4 FAIL alone -> CPU -> GPU incoherence. Only CPU-written cached memory is affected. Keep READBACK cached only
    with a clean before GPU use.
- **D3D11 twin:** STAGING buffer and a 2D STAGING texture (linear). The GPU writes through CopyResource or
  CopySubresourceRegion; Map(READ) with no Unmap is not allowed in D3D11, so Map/Unmap around each read. Same phases
  and output prefix `AGX_D3D11_STAGESTALE:`.

---

## 6. Evidence from the m1n1 line (M) and what is still unknown

### 6.1 m1n1 stage 2 (M: reported by the m1n1 line, source m1n1 bf9b7b8f + bench proxyclient LCV2-pc-81c450e2; not read by us)
- **M** Stage 2 maps all guest RAM with MemAttr `0b1111` = Normal Outer-WB / Inner-WB, inner shareable.
  - It is uniform for every RAM page, GPU-visible buffers and the AGX pool window included.
  - There is no per-page attribute.
  - Sources cited by that line: hv_vm.c:24-30, hv_map_hw :410-412, :454; proxyclient hv/__init__.py:27-31;
    run_uefi.py:328.
- **M** HCR_EL2 (hv.c:295-318): FWB, DC, CD and ID are clear and never set later. So the standard combine rule
  applies: the more restrictive of stage 1 and stage 2 wins.
  - The guest stage-1 attribute decides: Normal-WB stays cached, and today's Normal-NC (WC) stays non-cacheable.
- **I** Consistent with EXP1855: a cached VirtualAlloc shadow removed the 7 ms descriptor-walk cost.
- Consequence: a stage-1 `MmCached` arena gives a truly cached CPU view. The CPU half of the design has no hypervisor
  blocker.

### 6.2 Remaining unknowns
1. **U, primary: GPU/CPU coherency of the user/readback UAT attribute.**
   - The AGX reaches these pages through its UAT, not through CPU stage 2.
   - Today user leaves are the broker's default "shared/coherent" kind (broker_v5.h:63-66; graph.c:742, no
     PRIVATE_CACHED). The KMD encoder writes `ATTR_SHARED_INNER_NC = 2` for GPU-shared protections
     (apple_agx_uat.c:26, :95-96), the same index as Asahi's `MEMATTR_UNCACHED` "GPU shared/coherent"
     (pgtable.rs:83, :162-167).
   - Does a GPU write through MEMATTR 2 snoop or invalidate CPU L1/L2 lines, and does a GPU read see dirty CPU lines?
   - Asahi's practice says yes (I, section 2). No source states it. The probe (section 5) decides.
   - Also unread here: the exact leaf bits m1n1's broker writes. Ask the m1n1 line for the UPDATE_LEAF encoding to
     confirm it equals AP_GPU + attr 2.
2. **U** The cache attribute VidMm gives the user view of an `ExistingSysMem + Cached` aperture allocation on ARM64:
   - does pfnLockCb return the UMD's own pSystemMem VA (I: yes for ExistingSysMem, the documented lock semantics of
     PermanentSysMem), or a new VidMm view?
   - does VidMm issue its own CPU cache flushes for Cached allocations in a non-CacheCoherent aperture under GpuMmu?
     Cost and correctness impact unknown. Measure with the probe and an ETW VidMm trace.
3. **U** The VidMm CPU view type for memory segments (CpuTranslatedAddress). This decides whether the canonical path
   could ever be cached without a coherent aperture. (I: WC.)
4. **U** Whether Windows ARM64 Mm overrides a MapLocked cache type that differs from the PFN's allocation-time type.
   The design avoids the case.
5. **U** The M1 CPU cache-line size as Windows reports it (expected 128 B on Firestorm L2 / 64 B L1, I). The probe
   prints it.
6. **U** Per-part behaviour on later SoCs (G14 / G15 / G16, M4 Pro). The field defaults to Unknown, which means WC.
