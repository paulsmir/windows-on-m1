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
  /* Eviction tracking: a number no other allocation ever had; 0 not yet. */
  unsigned long long Id;
  /* Granules of it that went GONE where it is placed now, and where it was
   * before, without a user PTE since. */
  unsigned long long Away, Left;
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
  /* Backs granules [First, First + Count) with pages that hold only zeros and
   * maps them, all or nothing; nonzero on success. VidMm takes a range that
   * the same process used last without a Fill, but the frames behind it may
   * have served any other process since; a slot does not say whose content it
   * holds, so there is no exception. M2-f3c: one call per run
   * (EXP1258: one page allocation per 64 KiB cost 460-875 us). */
  int (*Commit)(void *Context, unsigned long long First,
                unsigned long long Count);
  ADMISSION_POOL_RELEASE (*Release)(void *Context, unsigned long long Index);
} ADMISSION_POOL_DEMAND_OPS;

typedef struct _ADMISSION_POOL_DEMAND_STATS {
  unsigned long long CommittedGranules, PeakGranules;
  unsigned long long Commits, CommitFailures;
  unsigned long long Releases, BusyRetries, ReleaseFailures;
  unsigned long long Places, Moves, Kills, Unplaces;
  unsigned long long PinnedGranules, Unaligned, RefUnderflows;
  unsigned long long CommitCalls; /* M2-f3c: runs committed */
} ADMISSION_POOL_DEMAND_STATS;

/* Eviction tracking (REG_DWORD Wom1PoolEvictTrack, read at start: 0 off, 1
 * observe). VidMm does not say when an allocation has left segment 3. This
 * derives it for each granule, and here only counts: nothing below changes
 * Owner, the reclaim list or what is released.
 * A granule is GONE (its content is safe in system memory) when
 *   1. a page-out covered each of its pages that the allocation uses,
 *   2. those very records have executed with success,
 *   3. no user process has a valid PTE on it, and
 *   4. no later paging record names it.
 * Whatever may change the content starts the page-out proof again: a page-in,
 * a fill, a new user PTE, a new placement, the loss of the owner. */
#define ADMISSION_POOL_EVICT_OFF 0u
#define ADMISSION_POOL_EVICT_OBSERVE 1u
#define ADMISSION_POOL_EVICT_SCAN 8192u /* granules per 500 ms wake */
typedef struct _ADMISSION_POOL_EVICT {
  unsigned long long Id;     /* whose content this is about; 0: nobody's */
  unsigned long long Epoch;  /* records up to this one are about older content */
  unsigned long long OutAfter; /* >= Epoch: page-outs up to it prove nothing */
  unsigned long long OutSeq; /* newest page-out counted in OutMask */
  unsigned long long GoneAt; /* 1 + time */
  unsigned long long UnmappedAt; /* 1 + time the last user PTE went; 0: mapped
                                  * now or never since the placement */
  unsigned int UserRefs;     /* user-process 4 KiB PTEs into it */
  /* One bit for each 4 KiB page. */
  unsigned short OutMask;    /* paged out, executed */
  unsigned short Unused;     /* past the end of the allocation */
  unsigned short InBuilt, InDone; /* written again since GONE */
  unsigned char Gone;
  unsigned char Owed;        /* was GONE; no user PTE has come back since */
  unsigned char New;         /* no user PTE since its last owner came or went */
} ADMISSION_POOL_EVICT;

/* Receipt v20 in this order. Granules unless named otherwise. */
typedef struct _ADMISSION_POOL_EVICT_STATS {
  unsigned long long Mode;
  unsigned long long Gone, GonePeak, GoneTotal;
  /* A user PTE of the same allocation came back to a GONE granule: with no
   * complete page-in built (the number that must stay 0), with one built but
   * not executed, with one executed. The first of the first kind: 1 + segment
   * offset, newest record number, process. */
  unsigned long long ReturnedNoIn, ReturnedInBuilt, ReturnedInDone;
  unsigned long long FirstReturn, FirstReturnSeq, FirstReturnProcess;
  /* Page-outs that executed while user PTEs were valid or not. */
  unsigned long long OutMapped, OutUnmapped;
  /* Which came last before GONE: the PTE's end or the page-out. */
  unsigned long long GoneByPte, GoneByOut;
  unsigned long long LateOuts; /* page-outs of older content, ignored */
  /* GONE but still mapped by the paging process: now, peak, longest ms. */
  unsigned long long Held, HeldPeak, HeldMsMax;
  /* Last complete scan: owned, once mapped, no user PTE now, not GONE; of
   * these with some pages out; longest such time in ms. */
  unsigned long long NoCopy, Partial, NoCopyMsMax;
  /* Physical paging operations on segment 3 (records do not cover them). */
  unsigned long long Discards, Physical;
  /* Leaf updates that left both PTE sets referenced; poisoned processes. */
  unsigned long long UncertainLeaves, PoisonedProcesses;
  unsigned long long UserRefUnderflows;
  /* A user PTE of an allocation with GONE granules came to a granule that did
   * not hold them: it returned at another place, or someone else was at the old
   * one meanwhile. At most as many as went GONE. */
  unsigned long long ReturnedElsewhere;
} ADMISSION_POOL_EVICT_STATS;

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
  /* Eviction tracking; Evict 0: off, and nothing below is used. BuiltSeq is
   * the newest record number built, NowMs the time: the caller sets both. */
  ADMISSION_POOL_EVICT *Evict; /* Count entries */
  unsigned long long BuiltSeq, NowMs, NextId;
  unsigned long long ScanAt, ScanNoCopy, ScanPartial, ScanMsMax;
  ADMISSION_POOL_EVICT_STATS EvictStats;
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

#define ADMISSION_POOL_DEMAND_RECEIPT_VERSION 20u /* v20: eviction tracking */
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
  /* v17 (v16 was the rejected pool ladder): bytes held now for a refused
   * creation (ADMISSION_POOL_HOLD_MS), one-step waits inside the FastFail
   * window, and creations that a dropped promise served while they waited. */
  unsigned long long HoldBytes, PressureWindowWaits, PressureDropRetries;
  /* v18: ADMISSION_POOL_PAGE_FLOW. */
  unsigned long long PagedOutBytes, PagedInBytes;
  unsigned long long PageInFlightMax, PageInNeedMax;
  /* v19: granules that got a used slot and were cleared in the commit (Us:
   * included in CommitUs), used slots the periodic worker cleared before their
   * next use, its time and its longest hold of the pool lock for it, clears it
   * could not do (no mapping), and free slots not cleared yet. */
  unsigned long long CommitZeroGranules, CommitZeroUs;
  unsigned long long AheadZeroGranules, AheadZeroUs, AheadZeroUsMax;
  unsigned long long AheadZeroFailures, DirtyFreeGranules;
  ADMISSION_POOL_EVICT_STATS Evict; /* v20; all 0 with the switch off */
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

/* Eviction tracking. Each call does nothing while tracking is off.
 * Track holds Count zeroed entries. */
void AdmissionPoolEvictStart(ADMISSION_POOL_DEMAND *Pool, ADMISSION_POOL_EVICT *Track);
/* A page-table update placed Owner (AdmissionPoolDemandPlace returned Placed,
 * also for an unchanged placement); Size is the allocation's own size. */
void AdmissionPoolEvictPlaced(ADMISSION_POOL_DEMAND *Pool,
                              const ADMISSION_POOL_PLACEMENT *Owner,
                              unsigned long long Size);
/* A user process's PTE of allocation Owner (0: not known) to the page at
 * Offset is about to be published (+1), or an acknowledged one ended (-1). */
void AdmissionPoolEvictUserRef(ADMISSION_POOL_DEMAND *Pool, unsigned long long Offset,
                               const ADMISSION_POOL_PLACEMENT *Owner,
                               unsigned long long Process, int Delta);
/* Record Seq, which writes [Offset, + Bytes), was built. */
void AdmissionPoolEvictWriteBuilt(ADMISSION_POOL_DEMAND *Pool, unsigned long long Offset,
                                  unsigned long long Bytes, unsigned long long Seq);
/* Record Seq itself has executed with success: it copied [Offset, + Bytes) to
 * system memory (Out), or it wrote it. */
void AdmissionPoolEvictExecuted(ADMISSION_POOL_DEMAND *Pool, unsigned long long Offset,
                                unsigned long long Bytes, unsigned long long Seq, int Out);
/* Looks at the next Max granules for NoCopy, Partial and the longest hold. */
void AdmissionPoolEvictScan(ADMISSION_POOL_DEMAND *Pool, unsigned long long Max);

/* Counts only. What Windows pages out of the pool and back. OutBytes and
 * InBytes: transfers that have executed. InFlightMax: the most bytes on their
 * way back at one time (encoded, not executed). NeedMax: the most memory that
 * had to come back before page-outs completed after it gave as much: the
 * reserve a pool would need that lends out the backing of what is paged out.
 * A record that is dropped before it executes (device reset) stays in flight. */
typedef struct _ADMISSION_POOL_PAGE_FLOW {
  unsigned long long OutBytes, InBytes, InFlight, InFlightMax, Need, NeedMax;
} ADMISSION_POOL_PAGE_FLOW;
void AdmissionPoolPageInEncoded(ADMISSION_POOL_PAGE_FLOW *Flow, unsigned long long Bytes);
void AdmissionPoolPageExecuted(ADMISSION_POOL_PAGE_FLOW *Flow, unsigned long long OutBytes,
                               unsigned long long InBytes);

/* rc104 (EXP2033 arm e): a creation refused at the Windows memory floor
 * (LowMemoryCondition set, ADMISSION_POOL_REFUSAL_LOW_MEMORY) waits for the
 * memory manager to rebalance, then retries, instead of failing on one
 * sample. The floor itself is unchanged: no slab is taken while LowMemory is
 * set, the wait runs without the pool lock, and only that refusal reason
 * waits (backing, missing signal and arithmetic refusals fail at once).
 * BudgetMs bounds the wait of one creation (0: never wait, the pre-rc104
 * behaviour). A creation that waited its whole budget and still failed opens
 * a FastFail window in which a later floor refusal waits one step at most,
 * and WINDOW_STEPS of them in the whole window (a doomed workload fails in
 * about one budget, not one budget per creation); the floor is still sampled
 * fresh by every creation, so memory that recovers inside the window is used
 * at once. A waiting creation also retries, without taking a slab, as soon as
 * ended promises cover it. All calls under the pool lock. */
#define ADMISSION_POOL_PRESSURE_STEP_MS 50ULL
/* rc115: growth past the default share allowed while Windows reports
 * neutral memory (neither HighMemory nor LowMemoryCondition set). */
#define ADMISSION_POOL_NEUTRAL_HEADROOM 0x20000000ULL /* 512 MiB */
#define ADMISSION_POOL_PRESSURE_DEFAULT_BUDGET_MS 2000ULL
#define ADMISSION_POOL_PRESSURE_MAX_BUDGET_MS 10000ULL
#define ADMISSION_POOL_PRESSURE_FAST_FAIL_MS 5000ULL
#define ADMISSION_POOL_PRESSURE_WINDOW_STEPS 10u /* 500 ms per window */
/* EXP3286 o3319: 19.4 MiB freed after a refusal went back to Windows, and the
 * retry of 1.4 MiB was refused. After a floor refusal the pool keeps freed
 * slabs up to the refused size, for this long after the last such refusal.
 * The cap bounds what LowMemory can be denied; a larger request holds nothing. */
#define ADMISSION_POOL_HOLD_MS 5000ULL
#define ADMISSION_POOL_HOLD_MAX_GRANULES 2048ULL /* 128 MiB */
typedef struct _ADMISSION_POOL_PRESSURE {
  unsigned long long BudgetMs;
  unsigned long long FastFailUntilMs;
  /* Receipt: creations that waited, their total and longest wait (ms, wall),
   * those that then reserved, those that still failed (budget spent, or a
   * later non-floor refusal), and floor refusals that did not wait because
   * of the FastFail window. */
  unsigned long long Waits, WaitMs, WaitMsMax, Recovered, TimedOut, FastFails;
  unsigned long long WindowWaits, DropRetries;
  unsigned int WindowStepsLeft;
} ADMISSION_POOL_PRESSURE;
/* Registry value -> budget: 0 stays 0, larger values are clamped. */
unsigned long long AdmissionPoolPressureBudget(unsigned long long RequestedMs);
/* What a creation the floor just refused may wait in all: the budget, one
 * step inside the FastFail window (*InWindow 1) or 0. */
unsigned long long AdmissionPoolPressureGrant(ADMISSION_POOL_PRESSURE *Pressure,
                                              unsigned long long NowMs,
                                              int *InWindow);
/* The next wait (ms) of a creation granted GrantMs that was charged ChargedMs
 * of waiting; 0: stop waiting and fail. */
unsigned long long AdmissionPoolPressureNextWait(unsigned long long GrantMs,
                                                 unsigned long long ChargedMs);
/* End of a creation the floor refused at least once: ChargedMs as above,
 * WallMs the time it actually slept, Reserved its outcome, Dropped 1 when
 * ended promises served it (that says nothing about Windows' memory, so an
 * open window stays). */
void AdmissionPoolPressureDone(ADMISSION_POOL_PRESSURE *Pressure,
                               unsigned long long NowMs,
                               unsigned long long ChargedMs,
                               unsigned long long WallMs, int InWindow,
                               int Reserved, int Dropped);

#endif
