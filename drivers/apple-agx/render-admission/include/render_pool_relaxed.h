#ifndef APPLE_AGX_RENDER_POOL_RELAXED_H
#define APPLE_AGX_RENDER_POOL_RELAXED_H

/* Relaxed-contiguity slab construction (design: shared note relaxed-contiguity-design-2026-12-06; P1 = EXP3114 launch 1, arm E1:
 * a 2 MiB request WITHOUT MM_ALLOCATE_REQUIRE_CONTIGUOUS_CHUNKS gave complete 64 KiB-aligned groups of sixteen 4 KiB frames for
 * 97.3 % of its frames AS A SET (sorted), at 0.030 ms per MiB, against ~2 ms per MiB for the 32 x 64 KiB chunked attempt; in raw
 * MDL order no ascending aligned block sat at a slot position, GranulesOk 0 of 256).
 *
 * A slab is still 32 granules of 64 KiB (ADMISSION_POOL_DEMAND_GRANULE), each a physically contiguous, 64 KiB-aligned block: the
 * slab's per-slot physical address (ADMISSION_POOL_SLAB.Pa) is what the window MAP_AT, the demand pool, the broker and VidMm's 64 KiB
 * PTEs see. Only how the blocks are found changes: one unconstrained pages-for-MDL allocation of the slab plus a slack, its frame
 * numbers sorted (a COPY: the MDL itself is never reordered), and the first Need complete aligned blocks taken in ascending order.
 * A block's 16 pages may lie anywhere in the MDL, so a lease is cleared page run by page run through partial MDLs
 * (pool_windows.c AdmissionPoolZeroLease). The leftover frames of a kept MDL stay allocated until the slab is freed whole: waste,
 * charged by the caller. Too few blocks is a fallback: the caller frees the whole MDL and takes the chunked path. Pure C, no WDK:
 * host-tested (tests/test_render_pool_relaxed.py). */

#define ADMISSION_POOL_RELAXED_GROUP_FRAMES 16u            /* 64 KiB of 4 KiB frames */
#define ADMISSION_POOL_RELAXED_SLAB_RUNS 32u               /* one 2 MiB slab */
/* The request: the slab plus 1/8 slack (yield floor 32 / 36 = 0.889). */
#define ADMISSION_POOL_RELAXED_REQUEST_FRAMES \
  (ADMISSION_POOL_RELAXED_SLAB_RUNS * ADMISSION_POOL_RELAXED_GROUP_FRAMES * 9u / 8u)

typedef enum _ADMISSION_POOL_RELAXED_STATUS {
  AdmissionPoolRelaxedOk = 0,         /* Need blocks returned; Waste = Count - 16 * Need */
  AdmissionPoolRelaxedShort = 1,      /* fewer than Need complete aligned blocks: fallback, nothing written */
  AdmissionPoolRelaxedDuplicate = 2,  /* a frame number appears twice (corrupt MDL): refused, nothing written */
  AdmissionPoolRelaxedInvalid = 3     /* NULL pointer, Need 0, or Count below 16 * Need */
} ADMISSION_POOL_RELAXED_STATUS;

/* In-place ascending heap sort of Count frame numbers (no allocation, O(n log n), any order in). */
void AdmissionPoolRelaxedSort(unsigned long long *Frames, unsigned long long Count);

/* Frames: Count frame numbers in ANY order; sorted in place (pass a COPY of the MDL's PFN array). On Ok, RunFirst[0 .. Need) holds
 * the first frame of each chosen block: ascending, each a multiple of 16, each block's 16 frames present, no frame in two blocks;
 * *Waste = Count - 16 * Need. On any other status nothing is written to RunFirst and *Waste is Count. */
ADMISSION_POOL_RELAXED_STATUS AdmissionPoolRelaxedGroup(unsigned long long *Frames, unsigned long long Count, unsigned int Need,
                                                        unsigned long long *RunFirst, unsigned long long *Waste);

/* The MDL positions of one block's 16 frames, ascending (for the lease clear): Positions[0 .. 16) on 1; 0 when a frame of the
 * block is missing or appears twice. Frames is the MDL's PFN array, read only. */
int AdmissionPoolRelaxedBlockPositions(const unsigned long long *Frames, unsigned long long Count, unsigned long long First,
                                       unsigned int *Positions);

/* Receipt Wom1PoolRelaxedReceipt (pool_windows.c AdmissionPoolRelaxedReceipt; REG_BINARY in the device key). Written only on a
 * Wom1PoolRelaxed boot, by the pool's periodic worker (idle), when a count changed; absent on every other boot. Slabs: relaxed
 * slabs built; Fallbacks: relaxed attempts that fell back to the chunked one; WasteNow / WastePeak: 4 KiB pages held outside
 * granules by live relaxed slabs; AllocUs: time of the relaxed MmAllocatePagesForMdlEx calls that produced a slab; Freed: relaxed
 * slabs returned to Windows; HeldSlabs: slabs held (all shapes); ChunkedSlabs: slabs built by the 32 x 64 KiB attempt. */
#define ADMISSION_POOL_RELAXED_RECEIPT_VERSION 1u
typedef struct _ADMISSION_POOL_RELAXED_RECEIPT {
  unsigned int Version, Bytes, Enabled, Reserved;
  unsigned long long Slabs, Fallbacks, WasteNow, WastePeak, AllocUs, Freed;
  unsigned long long HeldSlabs, ChunkedSlabs;
} ADMISSION_POOL_RELAXED_RECEIPT;   /* 80 bytes */

#endif
