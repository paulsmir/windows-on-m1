#ifndef APPLE_AGX_RENDER_POOL_DEMAND_H
#define APPLE_AGX_RENDER_POOL_DEMAND_H

/* M2-f3 (investigation/analysis/M2-f3-demand-pool.md): segment 3 is backed
 * on demand, one 64 KiB granule at a time. VidMm places allocations in the
 * segment without telling the driver; the driver learns a placement from the
 * PTEs that reference it. A granule is committed before its first reference
 * is published and released only when no placement owns it, no
 * paging-process PTE maps it, every paging record that named it has
 * executed, and the window agrees to unmap it (no GPU backing). */
#define ADMISSION_POOL_DEMAND_GRANULE 0x10000ULL

/* One allocation's current segment-3 placement; Bytes 0 means none. Lives in
 * the allocation and must be unplaced before the allocation is freed. */
typedef struct _ADMISSION_POOL_PLACEMENT {
  unsigned long long Base;
  unsigned long long Bytes;
} ADMISSION_POOL_PLACEMENT;

typedef struct _ADMISSION_POOL_GRANULE {
  ADMISSION_POOL_PLACEMENT *Owner;
  unsigned long long RecordSeq; /* last paging record naming the granule */
  /* Aged reclaim: 1 + the time it was first seen releasable; 0 not yet. */
  unsigned long long IdleSince;
  /* Ordinary reclaim retries Busy only after a newer executed paging epoch.
   * The periodic Windows worker also clears Busy under the pool lock: broker
   * holds can end during graph teardown with no further paging execution. */
  unsigned long long BusySeq;
  unsigned char Busy;
  unsigned char BusyAnyExecuted;
  unsigned int PagingRefs;      /* paging-process 4 KiB PTEs into it */
  unsigned char Committed;
  unsigned char Pinned;         /* committed until the pool stops */
  unsigned char Recorded;       /* RecordSeq is meaningful */
  unsigned char Candidate;      /* on the reclaim list */
} ADMISSION_POOL_GRANULE;

typedef enum _ADMISSION_POOL_RELEASE {
  AdmissionPoolReleased = 0,
  AdmissionPoolReleaseBusy = 1,   /* a GPU backing still holds a page */
  AdmissionPoolReleaseFailed = 2  /* the granule is kept for good */
} ADMISSION_POOL_RELEASE;

typedef struct _ADMISSION_POOL_DEMAND_OPS {
  void *Context;
  /* Backs granules [First, First + Count) with fresh zeroed pages and maps
   * them, all or nothing; nonzero on success. M2-f3c: one call per run
   * (EXP1258: one page allocation per 64 KiB cost 460-875 us). */
  int (*Commit)(void *Context, unsigned long long First,
                unsigned long long Count);
  ADMISSION_POOL_RELEASE (*Release)(void *Context, unsigned long long Index);
  /* OOM B1 (a), optional: how many granules Commit can back right now
   * without asking Windows for memory. With it, a placement short of that
   * room first releases releasable granules outside its own range (only as
   * many as it is short) instead of growing; null keeps the old order. */
  unsigned long long (*Room)(void *Context);
} ADMISSION_POOL_DEMAND_OPS;

typedef struct _ADMISSION_POOL_DEMAND_STATS {
  unsigned long long CommittedGranules, PeakGranules;
  unsigned long long Commits, CommitFailures;
  unsigned long long Releases, BusyRetries, ReleaseFailures;
  unsigned long long Places, Moves, Kills, Unplaces;
  unsigned long long PinnedGranules, Unaligned, RefUnderflows;
  unsigned long long CommitCalls; /* M2-f3c: runs committed */
} ADMISSION_POOL_DEMAND_STATS;

typedef struct _ADMISSION_POOL_DEMAND {
  ADMISSION_POOL_DEMAND_OPS Ops;
  ADMISSION_POOL_GRANULE *Granules;
  unsigned long long *CandidateList; /* Count entries */
  unsigned long long Count, Candidates;
  unsigned long long ExecutedSeq;
  int AnyExecuted;
  /* M2-f3b: AdmissionPoolDemandReclaimAged keeps a releasable granule
   * committed (and mapped) until it has been idle this long, in the caller's
   * time unit: VidMm reuses freed ranges at once (EXP1257: 8k commits and
   * releases in one benchmark), and an idle granule is reused for free. */
  unsigned long long ReleaseDelay;
  /* Most granules one Commit call backs; 0: no limit. */
  unsigned long long MaxRun;
  ADMISSION_POOL_DEMAND_STATS Stats;
} ADMISSION_POOL_DEMAND;

typedef enum _ADMISSION_POOL_PLACE {
  AdmissionPoolPlaced = 0,
  AdmissionPoolPlaceInvalid = 1,   /* not granule-aligned or past the end */
  AdmissionPoolPlaceNoMemory = 2   /* a commit failed; nothing is owned */
} ADMISSION_POOL_PLACE;

/* Receipt Wom1M2PoolDemand (pool_windows.c), staged when the committed size
 * moves by ADMISSION_POOL_DEMAND_RECEIPT_STEP granules or a failure count
 * changes. Times are microseconds of commit (page allocation + MAP_AT) and
 * release (UNMAP_RANGE + page free). */
/* v9 records the event samples used by MayGrow, not a later resample.
 * Counts in the original prefix are after rollback, before pressure reclaim.
 * Decision granules describe the attempted floor before rollback; arithmetic
 * failure has RequiredGranules=0 (not evaluated). Events: 0 clear, 1 set,
 * 2 unavailable/not sampled. High/Low are sequential samples, not atomic. */
#define ADMISSION_POOL_REFUSAL_NONE 0u
#define ADMISSION_POOL_REFUSAL_LOW_MEMORY 1u
#define ADMISSION_POOL_REFUSAL_NO_SIGNAL 2u
#define ADMISSION_POOL_REFUSAL_BACKING 3u
#define ADMISSION_POOL_REFUSAL_ARITHMETIC 4u
#define ADMISSION_POOL_REFUSAL_COUNT 4u
/* rc109: growth past BaseSegmentBytes (the default-share size) while
 * HighMemoryCondition is clear or unavailable. Counted in the v15
 * HeadroomRefusals, not in RefusalCounts (whose v9 layout has 4 entries). */
#define ADMISSION_POOL_REFUSAL_HEADROOM 5u
typedef struct _ADMISSION_POOL_RESERVE_FAILURE {
  unsigned long long RequestBytes, ReservedBytes, HeldBytes, CommittedBytes;
  unsigned long long TimeMs;
  unsigned int HighMemory, LowMemory;
  unsigned int Reason, Reserved;
  unsigned long long RequiredGranules, HeldGranules, ReserveCapGranules;
  unsigned long long PrivateGranules;
} ADMISSION_POOL_RESERVE_FAILURE;

/* v16 is taken: the rejected POOL-LADDER receipt (808 bytes, archived
 * EXP2336 evidence; tools/decode_wom1_gpu_fault.py still decodes it). */
#define ADMISSION_POOL_DEMAND_RECEIPT_VERSION 17u /* v17: R1 emergency reserve */
#define ADMISSION_POOL_DEMAND_RECEIPT_STEP 256u /* 16 MiB */
typedef struct _ADMISSION_POOL_DEMAND_RECEIPT {
  unsigned int Version, Bytes, GranuleBytes, LastWindowResult;
  unsigned long long SegmentBytes;
  ADMISSION_POOL_DEMAND_STATS Stats;
  unsigned long long CommitUs, CommitUsMax, ReleaseUs, ReleaseUsMax;
  unsigned long long Candidates, ExecutedSeq;
  unsigned long long ReleaseDelayMs;
  /* v3: granules whose pages the driver holds (mapped or awaiting the rest
   * of their commit run). */
  unsigned long long HeldGranules;
  /* v4 (M2-f3e): 2 MiB slabs; contiguous or 32 x 64 KiB chunks. */
  unsigned long long Slabs, PeakSlabs, NewSlabs, NewSlabFailures, FreedSlabs;
  unsigned long long SlabContiguous, SlabChunked;
  /* v5 (M2-f4a): the RAM SegmentBytes was derived from. */
  unsigned long long RamBytes;
  /* v6 (M2-f5): pages promised to live segment-3 allocations at creation,
   * the peak, and creations refused for want of Windows pages. */
  unsigned long long ReservedBytes, PeakReservedBytes, ReserveFailures;
  /* v7 (M2-f6): the broker table the segment size used (0: built-in). */
  unsigned long long BrokerBytes;
  /* v8: retained even after subsequent successful reservations. */
  unsigned long long FloorRefusals;
  ADMISSION_POOL_RESERVE_FAILURE LastReserveFailure;
  /* Index is ADMISSION_POOL_REFUSAL_* minus one. Totals include every refusal,
   * even when registry staging coalesces multiple decisions. */
  unsigned long long RefusalCounts[ADMISSION_POOL_REFUSAL_COUNT];
  unsigned long long NativeStagingBytes, TotalPromisedBytes;
  /* v11 (rc86): where a creation's time goes, in microseconds. SlabAlloc*:
   * MmAllocatePagesForMdlEx calls (contiguous and chunked attempts, failed
   * ones included; Windows zeroes the pages inside the call). SlabCheck: the
   * PFN contiguity/alignment check. SlabFree: MmFreePagesFromMdl. Reserve*:
   * AdmissionMemoryPoolReserve under the pool lock (slab growth plus the
   * pressure reclaim); the rest of pfnAllocateCb is VidMm's. CommitUs above
   * is the window MAP_AT of placements. ReserveNoGrowth: reservations held
   * or cached slabs covered. LeaseZero*: rc80 TVB lease clears, and clears
   * skipped because the slot was still Windows-zeroed. SpareLimit/
   * EmptySlabs: the empty-slab cache; CacheDrops: times it was returned
   * (pressure or idle). */
  unsigned long long SlabAllocCalls, SlabAllocUs, SlabAllocUsMax, SlabCheckUs;
  unsigned long long SlabFreeUs, SlabFreeUsMax;
  unsigned long long ReserveCalls, ReserveUs, ReserveUsMax, ReserveNoGrowth;
  unsigned long long LeaseZeroCount, LeaseZeroUs, LeaseZeroSkips;
  unsigned long long SpareLimit, EmptySlabs, CacheDrops;
  /* v12 (rc88): slabs the background prefill added to the empty-slab cache,
   * its wall time (page allocation outside the pool lock, microseconds),
   * slabs it allocated but could not keep or could not get, and the time of
   * MmAllocatePagesForMdlEx calls whose result was not a usable slab (a
   * refused or non-contiguous 2 MiB attempt before its 64 KiB fallback). */
  unsigned long long PrefillSlabs, PrefillUs, PrefillDiscards, SlabFailUs;
  /* v13 (rc93): 2 MiB attempts refused at once because Windows' large-page
   * cache was empty (MM_ALLOCATE_FAST_LARGE_PAGES), the time of the attempts
   * that produced a slab by shape (2 MiB contiguous, 32 x 64 KiB chunked;
   * microseconds, so per-slab cost = Us / SlabContiguous or SlabChunked),
   * and 1 when Wom1PoolConstructLargePages=1 restored construction. */
  unsigned long long SlabFastMisses, SlabContiguousUs, SlabChunkedUs;
  unsigned long long ConstructLargePages;
  /* v14 (rc104): the floor wait (ADMISSION_POOL_PRESSURE; PressureBudgetMs
   * 0 = Wom1PoolPressureWaitMs kill switch), and the live allocations that
   * hold a segment-3 promise (ReservedBytes is their total). The periodic
   * worker also stages any change, so a receipt read once the pool is idle
   * is exact rather than up to one RECEIPT_STEP stale. */
  unsigned long long PressureBudgetMs, PressureWaits, PressureWaitMs;
  unsigned long long PressureWaitMsMax, PressureRecovered, PressureFailed;
  unsigned long long PressureFastFails, ReservedAllocations;
  /* v15 (rc109): the graphics share segment 3 was sized from
   * (AdmissionPoolDemandShareBytes), the size the default formula alone
   * gives (Wom1PoolPercent=0, after HalfSize/Fraction), the Wom1PoolPercent
   * used, the MemoryManager values read (defaults when absent),
   * ADMISSION_POOL_POLICY_FLAG_*, and growth refused past BaseSegmentBytes
   * for want of HighMemoryCondition (ADMISSION_POOL_REFUSAL_HEADROOM). */
  unsigned long long GraphicsShareBytes, BaseSegmentBytes;
  unsigned int PoolPercent, PolicyPercent, PolicyMaxPercent, PolicyCpuOnlyMiB;
  unsigned int PolicyFlags, PolicyReserved;
  unsigned long long HeadroomRefusals;
  /* v17 (R1, EXP2719), appended at byte 752; nothing before it moved.
   * The emergency reserve (render_pool_slab.h): slabs it holds now and its
   * target (0: Wom1PoolMustCompleteReserve=0, no reserve). HeldGranules and
   * Slabs above include the reserve's slabs.
   * MustCompleteReservations: creations that arrived with the must-complete
   * intent. MustCompleteDraws / MustCompleteDrawBytes: those a floor refusal
   * would have failed and the reserve covered, and the bytes (whole slabs)
   * it gave them. MustCompleteExhausted: attempts of marked creations the
   * reserve could not cover (they then took the ordinary refusal path).
   * ReserveRefills: slabs taken into the reserve (first fill included). */
  unsigned long long ReserveSlabsHeld, ReserveSlabsTarget;
  unsigned long long MustCompleteReservations, MustCompleteDraws;
  unsigned long long MustCompleteDrawBytes, MustCompleteExhausted;
  unsigned long long ReserveRefills;
  /* v17 measurement, no behaviour (ADMISSION_POOL_LOW_SPAN): refusals that
   * sampled LowMemoryCondition set; the longest span it was seen set, from
   * the first such refusal to the first later sample that saw it clear; the
   * last sample that saw it set inside a span; the last sample that closed
   * a span; and the start of a span still open (0: none). Pool clock (ms of
   * interrupt time, as LastReserveFailure.TimeMs). */
  unsigned long long LowSetCount, LowLongestSetMs, LowLastSetMs;
  unsigned long long LowLastClearMs, LowOpenSinceMs;
  /* v17 diagnostic drill (Wom1PoolRefuseDrill): floor refusals the drill
   * forced (they are also in ReserveFailures, FloorRefusals and
   * RefusalCounts[low_memory], like real ones), and what is left of the
   * drill in its registry encoding (0: off or used up); bit 32
   * (ADMISSION_POOL_DRILL_PENDING_CLEAR_FAILED): a value was found but could
   * not be cleared, so it was not armed; C4 (same size and version): bit 33
   * = Wom1PoolRefuseDrillPoll=1 found and consumed at pool start (run-time
   * poll enabled); G1: bit 34 = it read as 1 but could not be cleared (poll
   * off); C2:
   * bits 40-63 count the values consumed (arms) modulo 2^24, at pool start
   * or (poll enabled) by the periodic worker, so an arm without a restart is
   * visible. */
  unsigned long long DrillRefusals, DrillPending;
} ADMISSION_POOL_DEMAND_RECEIPT;

/* POOL-PROBE diagnostic receipt Wom1PoolAllocProbe (pool_windows.c,
 * AdmissionPoolAllocProbeLocked). Written once per boot, only when REG_DWORD
 * Wom1PoolAllocProbe=1, at the first AdmissionPoolNewSlab call whose slab
 * came from the 64 KiB rung. Every arm allocates PerArm MDLs of 2 MiB with
 * MmAllocatePagesForMdlEx (bounds 0 .. ADMISSION_HVC_PHYSICAL_LIMIT - 1, no
 * MM_ALLOCATE_FAST_LARGE_PAGES, no MM_DONT_ZERO_ALLOCATION), holds them all,
 * then frees them all before the next arm. Arms, in order
 * (CacheType / SkipBytes / Flags; CHUNKS = MM_ALLOCATE_REQUIRE_CONTIGUOUS_
 * CHUNKS | MM_ALLOCATE_FULLY_REQUIRED, PREFER = MM_ALLOCATE_PREFER_CONTIGUOUS
 * | MM_ALLOCATE_FULLY_REQUIRED):
 *   0 B1 MmCached        64 KiB CHUNKS     6 B4 MmCached        64 KiB CHUNKS
 *   1 B2 MmCached        64 KiB CHUNKS     7 C2 MmWriteCombined  1 MiB CHUNKS
 *   2 A1 MmWriteCombined 64 KiB CHUNKS     8 B5 MmCached        64 KiB CHUNKS
 *   3 A2 MmWriteCombined 64 KiB CHUNKS     9 D1 MmWriteCombined      0 PREFER
 *   4 B3 MmCached        64 KiB CHUNKS    10 B6 MmCached        64 KiB CHUNKS
 *   5 C1 MmWriteCombined 256 KiB CHUNKS   11 A3 MmWriteCombined 64 KiB CHUNKS
 * Layout: all unsigned long long, in this order:
 *   Version (1), Arms (12), PerArm (8), FieldsPerArm (9),
 *   TriggerSlabAllocCalls, TriggerSlabFastMisses, TriggerSlabChunked (the
 *     pool's SlabAllocCalls/SlabFastMisses/SlabChunked at the trigger, the
 *     triggering slab included),
 *   ProbeUs (wall time of the whole probe, microseconds),
 *   Arm[12][9], per arm in this field order:
 *     0 Calls       MmAllocatePagesForMdlEx calls (PerArm).
 *     1 Ok          calls that returned an MDL of exactly 2 MiB.
 *     2 SumUs       total time of the calls, failed ones included (us).
 *     3 MinUs       fastest call (us).
 *     4 MaxUs       slowest call (us).
 *     5 GranulesOk  over the Ok MDLs: 64 KiB granules (16 pages, 32 per MDL)
 *                   whose first frame is 64 KiB-aligned and whose 16 frames
 *                   are consecutive (the production slab check).
 *     6 Contig2M    Ok MDLs whose 512 frames are consecutive and whose first
 *                   frame is 2 MiB-aligned.
 *     7 Reused      first frames of this arm's granules (every 16-page group
 *                   of every Ok MDL) that also were first frames of the
 *                   previous arm's granules; 0 for arm 0.
 *     8 FreeUs      total time of the arm's MmFreePagesFromMdl calls (us).
 * A NULL MDL counts only in Calls and the time fields; a short MDL is held
 * with the others, freed with them (its free counts in FreeUs), and is not
 * inspected. */
#define ADMISSION_POOL_ALLOC_PROBE_VERSION 1u
#define ADMISSION_POOL_ALLOC_PROBE_ARMS 12u
#define ADMISSION_POOL_ALLOC_PROBE_PER_ARM 8u
#define ADMISSION_POOL_ALLOC_PROBE_FIELDS 9u
#define ADMISSION_POOL_ALLOC_PROBE_CALLS 0u
#define ADMISSION_POOL_ALLOC_PROBE_OK 1u
#define ADMISSION_POOL_ALLOC_PROBE_SUM_US 2u
#define ADMISSION_POOL_ALLOC_PROBE_MIN_US 3u
#define ADMISSION_POOL_ALLOC_PROBE_MAX_US 4u
#define ADMISSION_POOL_ALLOC_PROBE_GRANULES_OK 5u
#define ADMISSION_POOL_ALLOC_PROBE_CONTIG_2M 6u
#define ADMISSION_POOL_ALLOC_PROBE_REUSED 7u
#define ADMISSION_POOL_ALLOC_PROBE_FREE_US 8u
typedef struct _ADMISSION_POOL_ALLOC_PROBE_RECEIPT {
  unsigned long long Version, Arms, PerArm, FieldsPerArm;
  unsigned long long TriggerSlabAllocCalls, TriggerSlabFastMisses;
  unsigned long long TriggerSlabChunked, ProbeUs;
  unsigned long long Arm[ADMISSION_POOL_ALLOC_PROBE_ARMS]
                        [ADMISSION_POOL_ALLOC_PROBE_FIELDS];
} ADMISSION_POOL_ALLOC_PROBE_RECEIPT;

/* M2-f4a: the declared size of the demand-backed segment 3 for a machine.
 * Backing follows use, so the size only bounds what VidMm may place there.
 * Windows lets PopulatedFromSystemMemory segments total at most
 * TotalSystemMemoryAvailableForGraphics = MIN(80%, MAX(RAM - 16 GB, 50%)) of
 * RAM (Microsoft, "Calculating graphics memory"); the aperture keeps
 * ADMISSION_POOL_DEMAND_APERTURE_RESERVE of shared system memory. Every
 * published segment-3 page is one m1n1 GPU-broker system record
 * (HV_AGX_GPUVA_V5_BACKINGS x 16 KiB = 2 GiB, shared with VidMm's system
 * pages, which keep ADMISSION_POOL_DEMAND_BROKER_RESERVE). Result in 64 MiB
 * steps, at most WindowBytes; 0 below 256 MiB (no pool); RamBytes 0 (unknown)
 * gives ADMISSION_POOL_DEMAND_DEFAULT_BYTES. */
#define ADMISSION_POOL_DEMAND_BROKER_BYTES 0x80000000ULL      /* 2 GiB */
#define ADMISSION_POOL_DEMAND_BROKER_RESERVE 0x10000000ULL    /* 256 MiB */
#define ADMISSION_POOL_DEMAND_APERTURE_RESERVE 0x10000000ULL  /* 256 MiB */
#define ADMISSION_POOL_DEMAND_DEFAULT_BYTES 0x40000000ULL     /* 1 GiB (EXP1262) */
#define ADMISSION_POOL_DEMAND_SIZE_STEP 0x4000000ULL          /* 64 MiB */
#define ADMISSION_POOL_DEMAND_MIN_BYTES 0x10000000ULL         /* 256 MiB */
unsigned long long AdmissionPoolDemandSegmentBytes(unsigned long long RamBytes,
                                                   unsigned long long WindowBytes);
/* M2-f6: BrokerBytes is the GPU broker table m1n1 sized from RAM
 * (AGX_POOL_WINDOW_REG_BROKER_PAGES x 16 KiB); 0 means the built-in
 * ADMISSION_POOL_DEMAND_BROKER_BYTES table of an older hypervisor. */
unsigned long long AdmissionPoolDemandSegmentBytesEx(unsigned long long RamBytes,
                                                     unsigned long long WindowBytes,
                                                     unsigned long long BrokerBytes);
/* rc88: as Ex, with ApertureReserve in place of
 * ADMISSION_POOL_DEMAND_APERTURE_RESERVE. The shared system memory left to
 * the aperture (NON_LOCAL group: TotalSystemMemoryAvailableForGraphics less
 * the PopulatedFromSystemMemory segments) shrinks by what segment 3 gains.
 * ADMISSION_POOL_DEMAND_APERTURE_RESERVE_HALF is the only other reserve
 * pool_windows.c uses (Wom1PoolApertureReserveHalf=1): it keeps the native
 * staging cap (64 MiB, a quarter of the aperture CommitLimit) under half of
 * the NON_LOCAL budget VidMm derives from it (EXP1264: 90% of the group). */
#define ADMISSION_POOL_DEMAND_APERTURE_RESERVE_HALF 0x8000000ULL /* 128 MiB */
unsigned long long AdmissionPoolDemandSegmentBytesReserve(
    unsigned long long RamBytes, unsigned long long WindowBytes,
    unsigned long long BrokerBytes, unsigned long long ApertureReserve);

/* rc109 (EXP2046: FHD 200k outgrew the 3136 MiB segment). The 50% is not
 * this driver's choice: the guest's dxgmms2 (26200, sha256 abeb2c41...,
 * RVA 0xe4438-0xe448c) refuses a PopulatedFromSystemMemory segment larger
 * than VidMm's shared-system figure less 8 MiB (debug text "Driver
 * dedicated too much system memory for video, system policy violated.",
 * STATUS_UNSUCCESSFUL), so the adapter does not start. That figure
 * (RVA 0x74830) is TotalSystemMemoryAvailableForGraphics less the dedicated
 * system memory already counted (none before segment 3: segment 2 is
 * PopulatedByReservedDDRByFirmware). VidMm derives it from machine policy it
 * reads once, at its own initialization (RVA 0xaa3c8, RtlQueryRegistryValues
 * on HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\MemoryManager):
 *   P = SystemPartitionCommitLimitPercentage clamped to [5, 100] (default 50)
 *   M = MAX(P, MIN(SystemPartitionCommitLimitPercentageMax, 100)) (default 80)
 *   C = SystemPartitionCpuOnlyMemory, MiB (default 16384)
 *   Share = MIN(RAM * M%, MAX(RAM - C, RAM * P%))
 * which is Microsoft's documented formula with the defaults ("Calculating
 * graphics memory": dedicated system memory "can't be greater than"
 * TotalSystemMemoryAvailableForGraphics). VidMm's other path (a WIL feature
 * flag off) is RAM * P%, never larger than the above. */
#define ADMISSION_POOL_POLICY_PERCENT 50u
#define ADMISSION_POOL_POLICY_MAX_PERCENT 80u
#define ADMISSION_POOL_POLICY_CPU_ONLY_MIB 16384u
#define ADMISSION_POOL_POLICY_MIN_PERCENT 5u
#define ADMISSION_POOL_POLICY_SEGMENT_MARGIN 0x800000ULL /* dxgmms2: 8 MiB */
typedef struct _ADMISSION_POOL_GRAPHICS_POLICY {
  /* Registry values as read (defaults when absent); clamped when used. */
  unsigned int Percent, MaxPercent, CpuOnlyMiB;
  /* Nonzero: the MemoryManager key was written after this boot began, so
   * VidMm may still use older values; the share then never exceeds the
   * default one. */
  unsigned int WrittenAfterBoot;
} ADMISSION_POOL_GRAPHICS_POLICY;
void AdmissionPoolGraphicsPolicyDefault(ADMISSION_POOL_GRAPHICS_POLICY *Policy);
/* VidMm's TotalSystemMemoryAvailableForGraphics for Policy (0: defaults). */
unsigned long long AdmissionPoolGraphicsShareBytes(
    unsigned long long RamBytes, const ADMISSION_POOL_GRAPHICS_POLICY *Policy);

/* rc109: REG_DWORD Wom1PoolPercent (device key) asks for segment 3 plus the
 * aperture reserve to cover this percentage of RAM, like macOS letting the
 * GPU working set reach about 2/3-3/4 of RAM (recommendedMaxWorkingSetSize).
 * The result never exceeds the share VidMm enforces (above), never falls
 * below the default share, and 0 is the kill switch: the pre-rc109 size from
 * the default formula alone. Absent: ADMISSION_POOL_PERCENT_DEFAULT; above
 * 100: 100. With Windows' default policy (50%) every value gives the
 * pre-rc109 size; the segment grows only where the machine policy
 * (SystemPartitionCommitLimitPercentage) allows it. */
#define ADMISSION_POOL_PERCENT_DEFAULT 75u
#define ADMISSION_POOL_PERCENT_KILL 0u
/* Receipt v15 PolicyFlags: the MemoryManager key exists, it holds
 * SystemPartitionCommitLimitPercentage, it was written after boot (or its
 * time is unreadable), the device key holds Wom1PoolPercent. */
#define ADMISSION_POOL_POLICY_FLAG_KEY 1u
#define ADMISSION_POOL_POLICY_FLAG_PERCENT 2u
#define ADMISSION_POOL_POLICY_FLAG_AFTER_BOOT 4u
#define ADMISSION_POOL_POLICY_FLAG_POOL_PERCENT 8u
unsigned long long AdmissionPoolDemandShareBytes(
    unsigned long long RamBytes, const ADMISSION_POOL_GRAPHICS_POLICY *Policy,
    unsigned int PoolPercent);
/* As SegmentBytesReserve, from a graphics share (AdmissionPoolDemandShareBytes)
 * instead of the default formula; the result is at most ShareBytes less
 * ADMISSION_POOL_POLICY_SEGMENT_MARGIN. RamBytes 0 (unknown) keeps
 * ADMISSION_POOL_DEMAND_DEFAULT_BYTES. */
unsigned long long AdmissionPoolDemandSegmentBytesShare(
    unsigned long long RamBytes, unsigned long long WindowBytes,
    unsigned long long BrokerBytes, unsigned long long ApertureReserve,
    unsigned long long ShareBytes);

/* A5-F1 (EXP2459/EXP2461): within one boot VidMm's dedicated-system-memory
 * limit for a new adapter instance is the share less the dedicated bytes of
 * an instance budgeted before it, and destroying that instance does not give
 * them back (dxgmms2 disassembly; observed: a 4 GiB segment 3 fails the
 * second in-boot restart with "Driver dedicated too much system memory for
 * video" -> 0xC0000017, a 2 GiB one passes three restarts). A restarted
 * instance therefore sizes segment 3 so that it and the previous instance of
 * this boot fit the share together:
 *   bytes <= ShareBytes - PreviousBytes - ADMISSION_POOL_POLICY_SEGMENT_MARGIN
 * in ADMISSION_POOL_DEMAND_SIZE_STEP steps. PreviousBytes 0 (first start of
 * the boot) keeps SegmentBytes; a result below ADMISSION_POOL_DEMAND_MIN_BYTES
 * is 0 (no pool), as for AdmissionPoolDemandSegmentBytes. The rule holds
 * whether or not the boot-time instance counts against the limit. */
unsigned long long AdmissionPoolDemandRestartBytes(
    unsigned long long SegmentBytes, unsigned long long ShareBytes,
    unsigned long long PreviousBytes);

/* A5-F1b (KMD-D1): the previous-instance record behind PreviousBytes. It lives in
 * a volatile subkey of the device hardware key, so it exists exactly as long as
 * VidMm's in-memory limit (gone after a reboot). Previous = max(Confirmed,
 * UnconfirmedMax) keeps the invariant Previous >= the size of the last instance
 * VidMm budgeted even when an instance fails after its budget or confirmation
 * never arrives; absent -> 0 (first start of the boot); corrupt, wrong version or
 * a different share -> BaseBytes (conservative). */
#define ADMISSION_POOL_RESTART_RECORD_VERSION 1u
typedef struct _ADMISSION_POOL_RESTART_RECORD {
  unsigned int Version, Bytes;
  unsigned long long ShareBytes, ConfirmedBytes, UnconfirmedMaxBytes;
  /* Base size of the start that wrote the record (the conservative floor kept
   * when a corrupt record is replaced). */
  unsigned long long BaseBytes;
  unsigned int Instances, UnconfirmedStarts;
} ADMISSION_POOL_RESTART_RECORD;
#define ADMISSION_POOL_RESTART_ABSENT 0u
#define ADMISSION_POOL_RESTART_VALID 1u
#define ADMISSION_POOL_RESTART_CORRUPT 2u
/* Valid: the record was read with the expected size. */
unsigned long long AdmissionPoolRestartPrevious(
    const ADMISSION_POOL_RESTART_RECORD *Record, int Valid,
    unsigned long long ShareBytes, unsigned long long BaseBytes);
/* StartDevice chose Chosen bytes (written before StartDevice returns). State is
 * ADMISSION_POOL_RESTART_{ABSENT,VALID,CORRUPT} as read. A valid record with this
 * share is updated; otherwise a fresh record starts, and when a record was present
 * but unusable its UnconfirmedMax starts at max(Chosen, BaseBytes), so a failure
 * between this write and VidMm's budget cannot hide the unknown older budget. */
void AdmissionPoolRestartOnStart(ADMISSION_POOL_RESTART_RECORD *Record,
                                 unsigned int State, unsigned long long ShareBytes,
                                 unsigned long long BaseBytes,
                                 unsigned long long Chosen);
/* The first non-system CreateDevice of the instance that started with Own. */
void AdmissionPoolRestartOnConfirm(ADMISSION_POOL_RESTART_RECORD *Record,
                                   unsigned long long Own);
/* F1: one instance start. Sizes segment 3 from the record as read (State,
 * BaseBytes = the size before the restart rule) and turns *Record into the
 * record THIS start writes, whatever the size: an instance that starts
 * without segment 3 (0) is recorded too, so its confirmation (Own 0) lets the
 * next restart size against 0 instead of an older instance. Returns the
 * chosen bytes (0 = no segment 3); *PreviousBytes receives the size sized
 * against. */
unsigned long long AdmissionPoolRestartStart(
    ADMISSION_POOL_RESTART_RECORD *Record, unsigned int State,
    unsigned long long ShareBytes, unsigned long long BaseBytes,
    unsigned long long *PreviousBytes);
/* F1: whether an instance confirms its record at the first non-system
 * CreateDevice, and with which size (*Own). StartWritten: this instance's
 * start wrote the record. An instance that wrote it confirms with PoolBytes,
 * 0 (no segment 3) included; otherwise only a non-empty pool confirms (the
 * fixed-pool path, unchanged). */
int AdmissionPoolRestartConfirmBytes(int StartWritten,
                                     unsigned long long PoolBytes,
                                     unsigned long long *Own);

/* Granules and CandidateList hold Count zeroed entries each. */
int AdmissionPoolDemandInit(ADMISSION_POOL_DEMAND *Pool,
                            ADMISSION_POOL_GRANULE *Granules,
                            unsigned long long *CandidateList,
                            unsigned long long Count,
                            const ADMISSION_POOL_DEMAND_OPS *Ops);

/* Owner now occupies [Base, Base + Bytes): an older placement of Owner and
 * every other placement overlapping the range lose their granules. */
ADMISSION_POOL_PLACE AdmissionPoolDemandPlace(ADMISSION_POOL_DEMAND *Pool,
                                              ADMISSION_POOL_PLACEMENT *Owner,
                                              unsigned long long Base,
                                              unsigned long long Bytes);
void AdmissionPoolDemandUnplace(ADMISSION_POOL_DEMAND *Pool,
                                ADMISSION_POOL_PLACEMENT *Owner);
/* Commits the granules under [Offset, Offset + Bytes) for good (a reference
 * outside the placement contract); zero when a commit failed. */
int AdmissionPoolDemandPin(ADMISSION_POOL_DEMAND *Pool,
                           unsigned long long Offset, unsigned long long Bytes);
/* A paging-process PTE to the page at Offset was set (+1) or replaced (-1). */
void AdmissionPoolDemandPagingRef(ADMISSION_POOL_DEMAND *Pool,
                                  unsigned long long Offset, int Delta);
/* Paging record Seq (increasing) reads or writes [Offset, Offset + Bytes). */
void AdmissionPoolDemandRecord(ADMISSION_POOL_DEMAND *Pool,
                               unsigned long long Offset,
                               unsigned long long Bytes,
                               unsigned long long Seq);
/* Every record up to Seq has executed. */
void AdmissionPoolDemandExecuted(ADMISSION_POOL_DEMAND *Pool,
                                 unsigned long long Seq);
/* Releases every releasable granule; returns how many were released. */
unsigned long long AdmissionPoolDemandReclaim(ADMISSION_POOL_DEMAND *Pool);
/* As Reclaim, for granules releasable for ReleaseDelay by Now (increasing). */
unsigned long long AdmissionPoolDemandReclaimAged(ADMISSION_POOL_DEMAND *Pool,
                                                  unsigned long long Now);

/* rc104 (EXP2033 arm e): a creation refused at the Windows memory floor
 * (LowMemoryCondition set, ADMISSION_POOL_REFUSAL_LOW_MEMORY) waits for the
 * memory manager to rebalance, then retries, instead of failing on one
 * sample. The floor itself is unchanged: no slab is taken while LowMemory is
 * set, the wait runs without the pool lock, and only that refusal reason
 * waits (backing, missing signal and arithmetic refusals fail at once).
 * BudgetMs bounds the wait of one creation (0: never wait, the pre-rc104
 * behaviour). A creation that waited its whole budget and still failed opens
 * a FastFail window in which later floor refusals do not wait (a doomed
 * workload fails in about one budget, not one budget per creation); the
 * floor is still sampled fresh by every creation, so memory that recovers
 * inside the window is used at once. All calls under the pool lock. */
#define ADMISSION_POOL_PRESSURE_STEP_MS 50ULL
/* rc115: growth past the default share allowed while Windows reports
 * neutral memory (neither HighMemory nor LowMemoryCondition set). */
#define ADMISSION_POOL_NEUTRAL_HEADROOM 0x20000000ULL /* 512 MiB */
#define ADMISSION_POOL_PRESSURE_DEFAULT_BUDGET_MS 2000ULL
#define ADMISSION_POOL_PRESSURE_MAX_BUDGET_MS 10000ULL
#define ADMISSION_POOL_PRESSURE_FAST_FAIL_MS 5000ULL
typedef struct _ADMISSION_POOL_PRESSURE {
  unsigned long long BudgetMs;
  unsigned long long FastFailUntilMs;
  /* Receipt: creations that waited, their total and longest wait (ms, wall),
   * those that then reserved, those that still failed (budget spent, or a
   * later non-floor refusal), and floor refusals that did not wait because
   * of the FastFail window. */
  unsigned long long Waits, WaitMs, WaitMsMax, Recovered, TimedOut, FastFails;
} ADMISSION_POOL_PRESSURE;
/* R1 measurement (EXP2719: the dip cleared by itself within minutes; whether
 * within seconds was not measured): how long LowMemoryCondition stays set
 * around floor refusals. Read-only: the pool samples the event exactly where
 * it sampled it before (AdmissionPoolMayGrow, the refill sample, the pressure
 * wait loop); no thread, no wait and no decision depends on this record.
 * A span opens at the first refusal sample that saw the event set and closes
 * at the first later sample that saw it clear. Between two samples the event
 * may have cleared and set again unseen: a span is "set at every sample
 * taken", not a continuous observation. */
typedef struct _ADMISSION_POOL_LOW_SPAN {
  unsigned long long SetCount, LongestSetMs, LastSetMs, LastClearMs;
  unsigned long long OpenSinceMs;
  unsigned int Open, Reserved;
} ADMISSION_POOL_LOW_SPAN;
/* Low: the sample (0 clear, 1 set, 2 no signal). Refusal: nonzero when this
 * sample refused a reservation for low memory. Under the pool lock. */
void AdmissionPoolLowSpanSample(ADMISSION_POOL_LOW_SPAN *Span, unsigned int Low,
                                int Refusal, unsigned long long NowMs);

/* R1 diagnostic drill, default off: REG_DWORD Wom1PoolRefuseDrill (device
 * key, read at pool start; C2/C4: also by the periodic worker while no drill
 * is pending, ONLY when REG_DWORD Wom1PoolRefuseDrillPoll=1 was found, and
 * consumed, at that pool start - PollEnabled, AdmissionPoolDrillAdopt) makes the next reservations meet a floor refusal
 * regardless of memory, so the refusal paths and the emergency reserve can be
 * exercised on demand. ONE-SHOT (D1): a non-zero value is written back as 0
 * and the key flushed before the drill is armed, so it arms one pool start
 * only (a value left in the key refused the next boot's first creations,
 * DWM's); when that write-back fails nothing is armed and ClearFailed is set
 * (receipt DrillPending bit 32). Encoding:
 *   bits 0-15   N: ordinary (unmarked) reservations to refuse;
 *   bits 16-23  M: must-complete reservations to refuse at the floor, so the
 *               reserve path runs (the reserve covers them when it can);
 *   bit 31      for those M: the reserve counts as empty (the exhausted path);
 *   bits 24-30  not defined; a value with any of them set is ignored (off).
 * Each affected reservation (one creation; its retries do not count) uses up
 * one count of its own kind; when both are zero the switch has no effect. A
 * drilled refusal runs the code of a real LOW_MEMORY floor refusal and is
 * counted with them (plus Refusals here), but does not wait the pressure
 * budget: it would wait for an event that is not set. */
#define ADMISSION_POOL_DRILL_FLOOR 1u
#define ADMISSION_POOL_DRILL_RESERVE_EMPTY 2u
typedef struct _ADMISSION_POOL_DRILL {
  /* ClearFailed: a non-zero value was read but could not be consumed. */
  unsigned int Ordinary, MustComplete, ReserveEmpty, ClearFailed;
  /* C3 filter, armed and consumed with the value: Pid (REG_DWORD
   * Wom1PoolRefuseDrillPid; 0: any process) - only reservations made in the
   * context of that process id count (pool_windows.c passes
   * PsGetCurrentProcessId() of the DxgkDdiCreateAllocation call); Skip
   * (REG_DWORD Wom1PoolRefuseDrillSkip) - ONE count shared by both kinds:
   * matching reservations of a kind that still has a count left pass, each
   * using up one Skip, before the first refusal. Not in the receipt. */
  unsigned int Pid, Skip;
  /* C4/G1: Wom1PoolRefuseDrillPoll=1 found and consumed at pool start
   * (AdmissionPoolDrillPollArmOnce): the periodic worker may arm the drill at
   * run time (receipt DrillPending bit 33). PollClearFailed: a 1 was found
   * but could not be cleared, so the poll stays off (bit 34). Set only by
   * the pool start; no decode, arm or adoption changes them. */
  unsigned int PollEnabled, PollClearFailed;
  /* Reservations the drill made fail (receipt DrillRefusals). C2: values
   * consumed (a successful clear; an undefined encoding counts and arms
   * nothing). Both accumulate over the pool's life: an arm never resets
   * them (receipt DrillPending bits 40-63 for Arms). */
  unsigned long long Refusals, Arms;
} ADMISSION_POOL_DRILL;
/* Pure decode of an already consumed value; AdmissionPoolDrillArmOnce is the
 * only caller outside the tests. */
void AdmissionPoolDrillDecode(ADMISSION_POOL_DRILL *Drill, unsigned int Value);
/* D1, one pool start: Value is what the device key held. Zero: off, Clear is
 * not called. Non-zero (undefined encodings included): Clear(Context) must
 * first store 0 durably and return nonzero; only then is Value decoded and
 * Arms counted. A Clear that fails, or none: nothing is armed, ClearFailed
 * is set. Refusals and Arms are kept (C2). C3: Pid and Skip are the filter
 * values read with Value; Clear must store 0 in all three; they are armed
 * only with a non-zero Value whose clear succeeded (a filter alone is inert
 * and is left in the key). */
typedef int (*ADMISSION_POOL_DRILL_CLEAR)(void *Context);
void AdmissionPoolDrillArmOnce(ADMISSION_POOL_DRILL *Drill, unsigned int Value,
                               unsigned int Pid, unsigned int Skip,
                               ADMISSION_POOL_DRILL_CLEAR Clear, void *Context);
/* C2, the periodic worker: Fresh is a drill AdmissionPoolDrillArmOnce built
 * outside the pool lock from the value it just consumed. Under the pool
 * lock, while Drill has nothing pending: a Fresh whose clear failed sets
 * ClearFailed (nothing armed); a Fresh that consumed a value replaces the
 * counts, clears ClearFailed and adds its Arms; Refusals and Arms are kept.
 * Returns nonzero when Drill changed. A pending Drill is never replaced (the
 * worker does not read while a drill is pending). */
int AdmissionPoolDrillAdopt(ADMISSION_POOL_DRILL *Drill, const ADMISSION_POOL_DRILL *Fresh);
/* G1, one pool start: Value is what Wom1PoolRefuseDrillPoll held. ONE-SHOT
 * like the drill value: only 1 enables, and only after Clear(Context) stored
 * 0 durably and returned nonzero; a Clear that fails, or none (the key could
 * not be opened for writing): the poll stays off and PollClearFailed is set.
 * 0, absent or any other value: Clear is not called, the poll stays off. */
void AdmissionPoolDrillPollArmOnce(ADMISSION_POOL_DRILL *Drill, unsigned int Value,
                                   ADMISSION_POOL_DRILL_CLEAR Clear, void *Context);
/* Receipt DrillPending: AdmissionPoolDrillPending in bits 0-31, bit 32 when
 * the last value read could not be consumed (then bits 0-31 are 0), bit 33
 * (C4) when the run-time poll is enabled (PollEnabled), bit 34 (G1) when
 * Wom1PoolRefuseDrillPoll read as 1 but could not be cleared
 * (PollClearFailed; the poll is off), bits 35-39 zero, and (C2) Arms modulo
 * 2^24 in bits 40-63. */
#define ADMISSION_POOL_DRILL_PENDING_CLEAR_FAILED 0x100000000ULL
#define ADMISSION_POOL_DRILL_PENDING_POLL_ENABLED 0x200000000ULL
#define ADMISSION_POOL_DRILL_PENDING_POLL_CLEAR_FAILED 0x400000000ULL
#define ADMISSION_POOL_DRILL_PENDING_ARMS_SHIFT 40u
#define ADMISSION_POOL_DRILL_PENDING_ARMS_MASK 0xffffffULL
unsigned long long AdmissionPoolDrillReceiptPending(const ADMISSION_POOL_DRILL *Drill);
/* The drill for one new reservation made in the context of ProcessId: 0, or
 * ADMISSION_POOL_DRILL_FLOOR, with ADMISSION_POOL_DRILL_RESERVE_EMPTY for a
 * must-complete one when bit 31 was set. Uses up one count. C3: no count of
 * its kind left, or Pid set and not ProcessId: 0 and nothing is used up;
 * else, while Skip is non-zero: 0 and one Skip is used up. Under the pool
 * lock. */
unsigned int AdmissionPoolDrillTake(ADMISSION_POOL_DRILL *Drill, int MustComplete,
                                    unsigned int ProcessId);
/* What is left, in the registry encoding (0: nothing). */
unsigned int AdmissionPoolDrillPending(const ADMISSION_POOL_DRILL *Drill);

/* Registry value -> budget: 0 stays 0, larger values are clamped. */
unsigned long long AdmissionPoolPressureBudget(unsigned long long RequestedMs);
/* The next wait (ms) of a creation that the floor refused after it was
 * charged ChargedMs of waiting; 0: stop waiting and fail. */
unsigned long long AdmissionPoolPressureNextWait(ADMISSION_POOL_PRESSURE *Pressure,
                                                 unsigned long long NowMs,
                                                 unsigned long long ChargedMs);
/* End of a creation the floor refused at least once: ChargedMs as above,
 * WallMs the time it actually slept, Reserved its outcome. */
void AdmissionPoolPressureDone(ADMISSION_POOL_PRESSURE *Pressure,
                               unsigned long long NowMs,
                               unsigned long long ChargedMs,
                               unsigned long long WallMs, int Reserved);

#endif
