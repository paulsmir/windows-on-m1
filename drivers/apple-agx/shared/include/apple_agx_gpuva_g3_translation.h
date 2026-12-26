#ifndef APPLE_AGX_GPUVA_G3_TRANSLATION_H
#define APPLE_AGX_GPUVA_G3_TRANSLATION_H

#define APPLE_AGX_GPUVA_G3_LOGICAL_PAGE 0x1000u
#define APPLE_AGX_GPUVA_G3_NATIVE_PAGE 0x4000u
#define APPLE_AGX_GPUVA_G3_LOGICAL_LEAF_ENTRIES 8192u
#define APPLE_AGX_GPUVA_G3_VALID 1u
#define APPLE_AGX_GPUVA_G3_WRITE 2u

/* DXGK_UPDATEPAGETABLEFLAGS.Repeat provides one PTE for the entire span. */
static inline unsigned int AppleAgxGpuvaG3PteInputIndex(
    unsigned int Index, unsigned int Repeat) {
  return Repeat ? 0u : Index;
}

/* DXGK_PTE stores address bits 63:12; G3 segment and IPA helpers use bytes. */
static inline int AppleAgxGpuvaG3PteAddressBytes(
    unsigned long long PtePageNumber, unsigned long long *Bytes) {
  if (Bytes == 0 || PtePageNumber > (~0ULL >> 12)) return 0;
  *Bytes = PtePageNumber << 12;
  return 1;
}

static inline int AppleAgxGpuvaG3TableSpanWithinLocal(
    unsigned long long LocalGuestIpa, unsigned long long LocalBytes,
    unsigned long long TableGuestIpa, unsigned long long TableBytes) {
  return TableBytes != 0ULL && LocalBytes >= TableBytes &&
         LocalGuestIpa <= (~0ULL) - LocalBytes &&
         TableGuestIpa >= LocalGuestIpa &&
         TableGuestIpa - LocalGuestIpa <= LocalBytes - TableBytes;
}

typedef struct _APPLE_AGX_GPUVA_G3_LOGICAL_PTE {
  /* Already resolved and validated guest IPA, never DXGK_PTE.PageAddress. */
  unsigned long long GuestIpa;
  unsigned int SegmentId;
  /* Only VALID and WRITE are representable by the current v5 leaf wire. */
  unsigned int Flags;
  /* Optional VidMm allocation provenance; never a registration authority. */
  unsigned long long Allocation, AllocationOffset;
  /* KMD resident metadata: acknowledged native translation, or zero for an
   * omitted group. GuestIpa remains the original CPU paging endpoint. This
   * is not a broker grant and does not authorize new backing by itself. */
  unsigned long long NativeIpa;
} APPLE_AGX_GPUVA_G3_LOGICAL_PTE;

/* The 8192-entry work table of a leaf update (Wom1PagingLeafBuffer, off by
 * default). Off: a new table per update, zeroed and copied whole. On: Buffer
 * is kept between updates, under the G3 lock. Only the 16-KiB groups of the
 * update in progress are valid in it; everything else is stale. Counters:
 * [0] updates with a new table, [1] with the kept one; the bytes zeroed and
 * copied for the work table and the resident record, and the clock's ticks
 * for that, including the pool calls. */
typedef struct _APPLE_AGX_GPUVA_G3_LEAF_WORK {
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *Buffer;
  unsigned int On;
  unsigned long long Allocated, Refused;
  unsigned long long Updates[2], Bytes[2], Ticks[2];
  /* Receipt only (Wom1PagingPhaseReceipt), of every UpdatePageTable that got
   * past its waits: how many, and the clock's ticks in each part. */
  unsigned long long PhaseUpdates, Phase[7];
  /* Receipt only, the same receipt: ticks taking the G3 lock (and the longest
   * of one update), in the check whether an update may run beside a job, in
   * the check of the private links after an update, and in parent updates
   * (part of ALL); PTEs of leaf updates; copies back, whole and in part. */
  unsigned long long LockTicks, LockMaxTicks, CheckTicks, LinkTicks, ParentTicks;
  unsigned long long ValidPtes, InvalidPtes, Copies[2];
  /* VidMm's page of a table equals the broker's table except in the entries of
   * the update in progress, if its last copy was made in this CopyEpoch. The
   * epoch moves with every other change of either page. TablePages: one bit
   * for each 16-KiB page of the local segment, set once it held a table;
   * pages 512 MiB apart share a bit, which costs whole copies only. */
  volatile long long CopyEpoch;
  volatile int TablePages[1024];
} APPLE_AGX_GPUVA_G3_LEAF_WORK;
#define APPLE_AGX_GPUVA_G3_TABLE_PAGE_WORD(page) (((page) >> 5) & 1023u)
/* Phase[]: a new table checked, cleared and registered; pool placement (page
 * commits); frame references; leaves published (broker calls); old mappings
 * released and the records written; the table copied back to VidMm's page;
 * everything from the lock to its release. */
#define APPLE_AGX_GPUVA_G3_PHASE_TABLE 0
#define APPLE_AGX_GPUVA_G3_PHASE_PLACE 1
#define APPLE_AGX_GPUVA_G3_PHASE_FRAMES 2
#define APPLE_AGX_GPUVA_G3_PHASE_PUBLISH 3
#define APPLE_AGX_GPUVA_G3_PHASE_RECORD 4
#define APPLE_AGX_GPUVA_G3_PHASE_MIRROR 5
#define APPLE_AGX_GPUVA_G3_PHASE_ALL 6

typedef struct _APPLE_AGX_GPUVA_G3_NATIVE_LEAF {
  unsigned long long GpuVa;
  unsigned long long GuestIpa;
  unsigned int SegmentId;
  unsigned int ValidMask;
  unsigned int WritableMask;
} APPLE_AGX_GPUVA_G3_NATIVE_LEAF;

typedef enum _APPLE_AGX_GPUVA_G3_RESULT {
  AppleAgxGpuvaG3Ok = 0,
  AppleAgxGpuvaG3Unmap,
  AppleAgxGpuvaG3Invalid,
  AppleAgxGpuvaG3Unrepresentable
} APPLE_AGX_GPUVA_G3_RESULT;

APPLE_AGX_GPUVA_G3_RESULT AppleAgxGpuvaG3PlanSpan(
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *Entries,
    unsigned int StartIndex, unsigned int Count,
    unsigned long long FirstGpuVa, unsigned int LocalSegmentId,
    unsigned int SegmentPageBytes, APPLE_AGX_GPUVA_G3_NATIVE_LEAF *Leaves,
    unsigned int LeafCapacity, unsigned int *LeafCount);

/* A 64-KiB VidMm leaf entry expands to four native 16-KiB AGX leaves. */
APPLE_AGX_GPUVA_G3_RESULT AppleAgxGpuvaG3Plan64KSpan(
    const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *Entries,
    unsigned int StartIndex, unsigned int Count,
    unsigned long long FirstGpuVa, unsigned int LocalSegmentId,
    APPLE_AGX_GPUVA_G3_NATIVE_LEAF *Leaves,
    unsigned int LeafCapacity, unsigned int *LeafCount);

APPLE_AGX_GPUVA_G3_RESULT AppleAgxGpuvaG3ResolvePageAddress(
    unsigned int SegmentId, unsigned long long PageAddress,
    unsigned int LocalSegmentId, unsigned long long LocalGuestIpaBase,
    unsigned long long LocalBytes, unsigned long long *GuestIpa);
/* M2-f2: a segment-3 (KMD-populated pool) PTE offset -> pool IPA. */
APPLE_AGX_GPUVA_G3_RESULT AppleAgxGpuvaG3ResolvePoolPage(
    unsigned long long address, unsigned long long pool_base,
    unsigned long long pool_bytes, unsigned long long *guest_ipa);

#endif
