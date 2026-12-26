#ifndef AGX_D3D12_COPY_RUNS_H
#define AGX_D3D12_COPY_RUNS_H
/* COPY-RUNS receipt (GPU-COLD-3 §11b, receipt only): the run structure of the application's CopyBufferRegion
 * commands as replayed, i.e. what draft (C) - one launch per run of barrier-free copies - would merge. A run is a
 * sequence of consecutive copies with no application barrier and no other GPU-work command between them (the GS / HS
 * / DS bind records do no GPU work and keep a run open). A copy that conflicts with a copy already in the run
 * (destination overlapping an earlier destination or source, or source overlapping an earlier destination, on the
 * same heap) or that would make the run longer than AGX_D3D12_COPY_RUN_MAX starts a new run, as the draft's planner
 * would. Today every copy is one or two Gallium launches (libagx_copy_uint4 over the 16-byte-aligned bulk +
 * libagx_copy_uchar over the tail, Asahi agx_blit.c); "aligned" = dst, src and size multiples of 16 with size >= 16
 * (one launch), "tail" = anything else (a uchar launch). Pure bookkeeping: nothing here touches the command stream. */
#include <stdint.h>

#define AGX_D3D12_COPY_RUN_MAX 64u
#define AGX_D3D12_COPY_RUN_VALUES 9u

struct AgxD3d12CopyRunEntry { const void *dst, *src; uint64_t dlo, dhi, slo, shi; };
struct AgxD3d12CopyRuns {
    /* per receipt: copies, runs, longest run, runs of >= 2 copies, copies inside those, aligned copies, tail copies,
     * conflict splits, KiB copied */
    uint32_t Copies, Runs, MaxRun, Runs2, Copies2, Aligned, Tails, Conflicts;
    uint64_t Bytes;
    uint32_t Open;
    AgxD3d12CopyRunEntry Entry[AGX_D3D12_COPY_RUN_MAX];
};

static inline bool AgxD3d12CopyRangesOverlap(uint64_t alo, uint64_t ahi, uint64_t blo, uint64_t bhi) {
    return alo < bhi && blo < ahi;
}
static inline void AgxD3d12CopyRunsClose(AgxD3d12CopyRuns *r) {
    if (!r || !r->Open) return;
    if (r->Open > r->MaxRun) r->MaxRun = r->Open;
    if (r->Open >= 2u) { ++r->Runs2; r->Copies2 += r->Open; }
    r->Open = 0;
}
/* one replayed copy; heaps are compared by identity (the same D3D12 heap object = the same backing) */
static inline void AgxD3d12CopyRunsCopy(AgxD3d12CopyRuns *r, const void *dst, uint64_t dst_offset, const void *src,
                                        uint64_t src_offset, uint64_t bytes) {
    if (!r || !bytes) return;
    const uint64_t dlo = dst_offset, dhi = dst_offset + bytes, slo = src_offset, shi = src_offset + bytes;
    bool conflict = false;
    for (uint32_t i = 0; i < r->Open && !conflict; ++i) {
        const AgxD3d12CopyRunEntry &e = r->Entry[i];
        conflict = (dst == e.dst && AgxD3d12CopyRangesOverlap(dlo, dhi, e.dlo, e.dhi)) ||
                   (dst == e.src && AgxD3d12CopyRangesOverlap(dlo, dhi, e.slo, e.shi)) ||
                   (src == e.dst && AgxD3d12CopyRangesOverlap(slo, shi, e.dlo, e.dhi));
    }
    if (conflict) ++r->Conflicts;
    if (conflict || r->Open == AGX_D3D12_COPY_RUN_MAX) AgxD3d12CopyRunsClose(r);
    if (!r->Open) ++r->Runs;
    r->Entry[r->Open++] = AgxD3d12CopyRunEntry{dst, src, dlo, dhi, slo, shi};
    ++r->Copies;
    r->Bytes += bytes;
    if (!(dst_offset & 15u) && !(src_offset & 15u) && !(bytes & 15u) && bytes >= 16u) ++r->Aligned;
    else ++r->Tails;
}
/* an application barrier or any other GPU-work command ends the open run */
static inline void AgxD3d12CopyRunsBreak(AgxD3d12CopyRuns *r) { AgxD3d12CopyRunsClose(r); }
/* the receipt values since the last take; resets the counters (an open run is closed first) */
static inline void AgxD3d12CopyRunsTake(AgxD3d12CopyRuns *r, uint32_t out[AGX_D3D12_COPY_RUN_VALUES]) {
    AgxD3d12CopyRunsClose(r);
    out[0] = r->Copies; out[1] = r->Runs; out[2] = r->MaxRun; out[3] = r->Runs2; out[4] = r->Copies2;
    out[5] = r->Aligned; out[6] = r->Tails; out[7] = r->Conflicts;
    out[8] = r->Bytes >> 10 > 0xffffffffull ? 0xffffffffu : (uint32_t)(r->Bytes >> 10);
    r->Copies = r->Runs = r->MaxRun = r->Runs2 = r->Copies2 = r->Aligned = r->Tails = r->Conflicts = 0;
    r->Bytes = 0;
}
#endif
