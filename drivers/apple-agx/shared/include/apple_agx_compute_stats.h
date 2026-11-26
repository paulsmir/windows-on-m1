#ifndef APPLE_AGX_COMPUTE_STATS_H
#define APPLE_AGX_COMPUTE_STATS_H

/* B9 (B6 audit 2026-11-26). Where the firmware writes compute statistics.
 *
 * - Asahi points every StartCompute / FinalizeCompute at the global
 *   GpuStatsComp named by RuntimePointers (queue/compute.rs
 *   runtime_pointers.stats.comp, an opaque 0x3000 buffer).
 * - TA / 3D on our stack already use the global objects.
 * - Compute uses a work-queue-private block at sidecar + 0x8600, only 0x180
 *   bytes before the firmware stamp (0x8780) and the Barrier words
 *   (0x8800-0x885f).
 * - RegionB StatsCp (0x1180 bytes, macOS-captured size, page-rounded
 *   allocation) is published in RuntimePointers but no job names it.
 *
 * Lever: Wom1ComputeStatsGlobal = 1 (default absent) sets
 * APPLE_AGX_RENDER_SHARED_MEMORY_OWNER.ComputeStatsGpuAddress.
 *
 * Instrument (receipt only, with the GP1 export, both modes): Wom1ComputeStats
 * counts the non-zero bytes and the end of the last non-zero byte in both
 * places. It shows where the firmware writes, and whether it ever writes past
 * the private block's 0x180 bytes (which would reach the stamp).
 * Read-only, plain loads of firmware-shared memory. */
#define APPLE_AGX_COMPUTE_STATS_VERSION 1u
#define APPLE_AGX_COMPUTE_STATS_PRIVATE_BYTES 0x180u

typedef struct _APPLE_AGX_COMPUTE_STATS_RECEIPT {
  unsigned int Version, Bytes, Mode, Samples;
  /* Mode: 0 private block, 1 global StatsCp (lever applied), 2 refused */
  unsigned int GlobalNonzero, GlobalEnd, PrivateNonzero, PrivateEnd;
  unsigned int GlobalBytes, PrivateBytes;
  unsigned long long GlobalGpuAddress;
} APPLE_AGX_COMPUTE_STATS_RECEIPT;

typedef char apple_agx_compute_stats_size[
    sizeof(APPLE_AGX_COMPUTE_STATS_RECEIPT) == 48u ? 1 : -1];

static inline void AppleAgxComputeStatsScanOne(const volatile unsigned char *p,
    unsigned int bytes, unsigned int *nonzero, unsigned int *end) {
  unsigned int i, n = 0u, e = 0u;
  for (i = 0u; p && i < bytes; ++i)
    if (p[i]) { ++n; e = i + 1u; }
  *nonzero = n;
  *end = e;
}

/* Global may be NULL (StatsCp not found); Private may be NULL (no queue). */
static inline void AppleAgxComputeStatsSample(
    APPLE_AGX_COMPUTE_STATS_RECEIPT *r, unsigned int Mode,
    unsigned long long GlobalGpuAddress,
    const volatile unsigned char *Global, unsigned int GlobalBytes,
    const volatile unsigned char *Private) {
  if (!r) return;
  r->Version = APPLE_AGX_COMPUTE_STATS_VERSION;
  r->Bytes = (unsigned int)sizeof(*r);
  r->Mode = Mode;
  r->GlobalGpuAddress = GlobalGpuAddress;
  r->GlobalBytes = Global ? GlobalBytes : 0u;
  r->PrivateBytes = Private ? APPLE_AGX_COMPUTE_STATS_PRIVATE_BYTES : 0u;
  AppleAgxComputeStatsScanOne(Global, r->GlobalBytes, &r->GlobalNonzero,
                              &r->GlobalEnd);
  AppleAgxComputeStatsScanOne(Private, r->PrivateBytes, &r->PrivateNonzero,
                              &r->PrivateEnd);
  ++r->Samples;
}

#endif
