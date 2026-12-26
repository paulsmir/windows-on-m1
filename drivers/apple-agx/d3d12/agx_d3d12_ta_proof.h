/* SPDX-License-Identifier: MIT
 * R5 overlap (device value Wom1Ov5TaWaiver): may the geometry (TA) of the render about to be submitted run while the
 * compute batch submitted directly before it still runs? The KMD then moves the render's wait from its TA to its 3D
 * queue (render_job_window.h AdmissionJobWindowOv5WaiverRefusal), so pixel-stage dependencies need no proof here.
 *
 * The proof is on memory ranges alone. D3D12 barriers are not consulted: they order accesses to the same memory, and
 * the verdict is "yes" only when the two sides share none. "Yes" needs all of:
 *   - every vertex-stage access of the render (index, vertex, argument, count and stream-output buffers, and the root
 *     and table CBV / SRV / UAV of every stage before the rasterizer) is placed, and none overlaps an access of the
 *     compute batch when at least one of the two writes;
 *   - every launch of that compute batch is an application dispatch or a query resolve; any other driver launch
 *     (copy, blit, decompression, folded stream expansion, statistics) writes memory this proof does not see;
 *   - the submission directly before the render is that compute batch, of the same ExecuteCommandLists, owner and
 *     thread. In particular it is not the render's own expansion batch E: the render's TA fetches E's stream. Work
 *     ahead of the compute batch, E included, has completed before the KMD kicks the render behind it (kick refusal 50:
 *     the firmware holds the compute job alone).
 * Driver-owned memory: the expanded stream is written by E; uniforms, descriptors and vertex uploads are written by
 * the CPU before the submission; a compute prelude (reason 9) and a folded expansion (13) are refused.
 * Anything unknown refuses, which is today's behaviour.
 *
 * Accesses of the active command are staged and join the open batch when the command ends: a submission inside a
 * command normally ends the batch before it. Whether the active dispatch already launched is read from the winsys
 * launch counter; the staged vertex accesses always count.
 *
 * Plain C, no Windows headers: tests/test_ta_proof.py. */
#ifndef AGX_D3D12_TA_PROOF_H
#define AGX_D3D12_TA_PROOF_H
#include <stddef.h>
#include "agx_d3d12_job_barriers.h"

/* extra access flags next to AGX_D3D12_JOB_SRC_*; the job tracker never sees them */
#define AGX_D3D12_TA_NO_STORE 0x1000u /* a UAV binding the compiled shader stores nothing to: a read */
#define AGX_D3D12_TA_FLAGS 0x1000u
/* AgxD3d12OwnerJobHeapAlias: memory other heaps may also map */
#define AGX_D3D12_TA_HEAP_TILED 1u  /* reserved resource: its tiles are other heaps' memory */
#define AGX_D3D12_TA_HEAP_SHARED 2u /* shareable surface */

#define AGX_D3D12_TA_RANGES 256u
#define AGX_D3D12_TA_LOST_UNPLACED 1u
#define AGX_D3D12_TA_LOST_FULL 2u
#define AGX_D3D12_TA_LOST_DRIVER 4u /* the batch holds a launch that is neither a dispatch nor a query resolve */
typedef struct AGX_D3D12_TA_RANGE {
  const void *Heap;
  unsigned long long Lo, Hi;
  unsigned Flags; /* bit 0 write, AGX_D3D12_JOB_SRC_* of everything merged into it */
} AGX_D3D12_TA_RANGE;
typedef struct AGX_D3D12_TA_SET {
  unsigned Count, Lost;
  AGX_D3D12_TA_RANGE R[AGX_D3D12_TA_RANGES];
} AGX_D3D12_TA_SET;

#define AGX_D3D12_TA_PREVIOUS_NONE 0u
#define AGX_D3D12_TA_PREVIOUS_RENDER 1u
#define AGX_D3D12_TA_PREVIOUS_COMPUTE 2u
#define AGX_D3D12_TA_PREVIOUS_EXPANSION 3u
typedef struct AGX_D3D12_TA_PROOF {
  unsigned Open;     /* inside an execution this proof can follow */
  unsigned Active;   /* the active command's kind, 0 between commands */
  unsigned Launches; /* the winsys launch counter when the active command began */
  unsigned Previous; /* AGX_D3D12_TA_PREVIOUS_* */
  unsigned TableNoStore; /* the active dispatch stores through no descriptor table */
  AGX_D3D12_TA_SET Compute, ComputeStaged, LastCompute, Vertex, VertexStaged;
} AGX_D3D12_TA_PROOF;

static inline void AgxD3d12TaSetClear(AGX_D3D12_TA_SET *s) { s->Count = s->Lost = 0u; }
static inline void AgxD3d12TaSetAdd(AGX_D3D12_TA_SET *s, const void *heap, unsigned long long lo,
                                    unsigned long long hi, unsigned flags) {
  unsigned i;
  if (!heap || lo >= hi) {
    s->Lost |= AGX_D3D12_TA_LOST_UNPLACED;
    return;
  }
  /* newest first: consecutive commands name the same views */
  for (i = s->Count; i-- > 0u;) {
    AGX_D3D12_TA_RANGE *r = &s->R[i];
    if (r->Heap != heap || ((r->Flags ^ flags) & 1u) || lo > r->Hi || r->Lo > hi) continue;
    if (lo < r->Lo) r->Lo = lo;
    if (hi > r->Hi) r->Hi = hi;
    r->Flags |= flags;
    return;
  }
  if (s->Count == AGX_D3D12_TA_RANGES) {
    s->Lost |= AGX_D3D12_TA_LOST_FULL;
    return;
  }
  s->R[s->Count].Heap = heap;
  s->R[s->Count].Lo = lo;
  s->R[s->Count].Hi = hi;
  s->R[s->Count++].Flags = flags;
}
static inline void AgxD3d12TaSetMerge(AGX_D3D12_TA_SET *into, const AGX_D3D12_TA_SET *from) {
  unsigned i;
  into->Lost |= from->Lost;
  for (i = 0; i < from->Count; ++i)
    AgxD3d12TaSetAdd(into, from->R[i].Heap, from->R[i].Lo, from->R[i].Hi, from->R[i].Flags);
}
/* the first pair that shares memory with at least one writer */
static inline unsigned AgxD3d12TaSetConflict(const AGX_D3D12_TA_SET *a, const AGX_D3D12_TA_SET *b,
                                             AGX_D3D12_TA_RANGE *x, AGX_D3D12_TA_RANGE *y) {
  unsigned i, k;
  for (i = 0; i < a->Count; ++i)
    for (k = 0; k < b->Count; ++k) {
      const AGX_D3D12_TA_RANGE *p = &a->R[i], *q = &b->R[k];
      if (p->Heap != q->Heap || p->Lo >= q->Hi || q->Lo >= p->Hi || !((p->Flags | q->Flags) & 1u)) continue;
      if (x) *x = *p;
      if (y) *y = *q;
      return 1u;
    }
  return 0u;
}

static inline void AgxD3d12TaReset(AGX_D3D12_TA_PROOF *p) {
  p->Open = p->Active = p->Launches = p->Previous = p->TableNoStore = 0u;
  AgxD3d12TaSetClear(&p->Compute);
  AgxD3d12TaSetClear(&p->ComputeStaged);
  AgxD3d12TaSetClear(&p->LastCompute);
  AgxD3d12TaSetClear(&p->Vertex);
  AgxD3d12TaSetClear(&p->VertexStaged);
}
/* an ExecuteCommandLists begins; followed: it is not nested and no owner work from before it is still pending (that
 * work would join this execution's first batches unseen) */
static inline void AgxD3d12TaBegin(AGX_D3D12_TA_PROOF *p, unsigned followed) {
  AgxD3d12TaReset(p);
  p->Open = followed ? 1u : 0u;
}
static inline void AgxD3d12TaCommandBegin(AGX_D3D12_TA_PROOF *p, unsigned kind, unsigned launches) {
  p->Active = kind ? kind : 0xffu;
  p->Launches = launches;
  p->TableNoStore = 0u;
}
static inline void AgxD3d12TaCommandEnd(AGX_D3D12_TA_PROOF *p) {
  AgxD3d12TaSetMerge(&p->Compute, &p->ComputeStaged);
  AgxD3d12TaSetMerge(&p->Vertex, &p->VertexStaged);
  AgxD3d12TaSetClear(&p->ComputeStaged);
  AgxD3d12TaSetClear(&p->VertexStaged);
  p->Active = 0u;
}
/* the active draw accesses [lo, hi) of heap; only stages before the rasterizer count */
static inline void AgxD3d12TaDraw(AGX_D3D12_TA_PROOF *p, const void *heap, unsigned long long lo,
                                  unsigned long long hi, unsigned flags, unsigned alias) {
  if (!p->Open || !(flags & AGX_D3D12_JOB_VERTEX)) return;
  /* a shared surface may be written under another identity */
  if (alias) heap = 0;
  AgxD3d12TaSetAdd(&p->VertexStaged, heap, lo, hi, flags & (1u | AGX_D3D12_JOB_SRC_MASK));
}
/* the active dispatch or query resolve accesses [lo, hi) of heap */
static inline void AgxD3d12TaCompute(AGX_D3D12_TA_PROOF *p, const void *heap, unsigned long long lo,
                                     unsigned long long hi, unsigned flags, unsigned alias) {
  if (!p->Open) return;
  /* a shared surface keeps its identity here: the vertex side refuses every access to one */
  if (alias & AGX_D3D12_TA_HEAP_TILED) heap = 0;
  if (flags & AGX_D3D12_TA_NO_STORE) flags &= ~1u;
  AgxD3d12TaSetAdd(&p->ComputeStaged, heap, lo, hi, flags & (1u | AGX_D3D12_JOB_SRC_MASK));
}
/* ... through a descriptor table */
static inline void AgxD3d12TaComputeTable(AGX_D3D12_TA_PROOF *p, const void *heap, unsigned long long lo,
                                          unsigned long long hi, unsigned flags, unsigned alias) {
  AgxD3d12TaCompute(p, heap, lo, hi, p->TableNoStore ? flags | AGX_D3D12_TA_NO_STORE : flags, alias);
}
/* the active draw (dispatch 0) or dispatch (1) reaches memory nobody placed */
static inline void AgxD3d12TaUnplaced(AGX_D3D12_TA_PROOF *p, unsigned dispatch) {
  (dispatch ? &p->ComputeStaged : &p->VertexStaged)->Lost |= AGX_D3D12_TA_LOST_UNPLACED;
}
/* a batch is submitted (kind 1 render, 2 compute). expansion: only stream-expansion kernels of the render behind it;
 * driver: it holds unexplained driver launches; launches: the winsys launch counter now; only: no other render batch
 * stays open */
static inline void AgxD3d12TaSubmit(AGX_D3D12_TA_PROOF *p, unsigned kind, unsigned expansion, unsigned driver,
                                    unsigned launches, unsigned only) {
  if (!p->Open) return;
  if (kind == 2u && expansion) {
    p->Previous = AGX_D3D12_TA_PREVIOUS_EXPANSION;
    return;
  }
  if (kind == 2u) {
    p->LastCompute = p->Compute;
    if (p->Active && launches != p->Launches) AgxD3d12TaSetMerge(&p->LastCompute, &p->ComputeStaged);
    if (driver) p->LastCompute.Lost |= AGX_D3D12_TA_LOST_DRIVER;
    AgxD3d12TaSetClear(&p->Compute);
    p->Previous = AGX_D3D12_TA_PREVIOUS_COMPUTE;
    return;
  }
  p->Previous = AGX_D3D12_TA_PREVIOUS_RENDER;
  if (only) AgxD3d12TaSetClear(&p->Vertex);
}
/* Why the render about to be submitted keeps its TA wait; 0 = its TA is free. The codes of AgxD3d12JobRenderTaRefusal
 * (1 not followed, 2 no compute batch directly before, 6 driver launches in it, 9 prelude, 10 conflict, 11 unplaced,
 * 13 folded), and 14 the submission directly before is its own expansion batch, 15 only the active command's accesses
 * conflict. prelude: bit 0 compute prelude, AGX_D3D12_JOB_FOLDED. */
#define AGX_D3D12_TA_REASONS 16u
static inline unsigned AgxD3d12TaRefusal(const AGX_D3D12_TA_PROOF *p, unsigned prelude, AGX_D3D12_TA_RANGE *x,
                                         AGX_D3D12_TA_RANGE *y) {
  if (!p->Open) return 1u;
  if (AgxD3d12JobFoldRefusal(prelude)) return AGX_D3D12_JOB_REFUSAL_FOLDED;
  if (p->Previous == AGX_D3D12_TA_PREVIOUS_EXPANSION) return 14u;
  if (p->Previous != AGX_D3D12_TA_PREVIOUS_COMPUTE) return 2u;
  if (prelude & 1u) return 9u;
  if (p->LastCompute.Lost & AGX_D3D12_TA_LOST_DRIVER) return 6u;
  if (p->LastCompute.Lost || p->Vertex.Lost || p->VertexStaged.Lost) return 11u;
  if (AgxD3d12TaSetConflict(&p->Vertex, &p->LastCompute, x, y)) return 10u;
  if (AgxD3d12TaSetConflict(&p->VertexStaged, &p->LastCompute, x, y)) return 15u;
  return 0u;
}
/* May the active counted draw's stream expansion run ahead of the OPEN compute batch? Next to the job tracker's gate
 * (AgxD3d12JobExpandBeforeRefusal), which does not see a copy, clear or blit in that batch. driver: the open batch
 * holds unexplained driver launches. Returns AGX_D3D12_JOB_EB_*. */
static inline unsigned AgxD3d12TaExpandRefusal(const AGX_D3D12_TA_PROOF *p, unsigned driver) {
  const unsigned inputs = AGX_D3D12_JOB_SRC_IND_ARGS | AGX_D3D12_JOB_SRC_IND_CNT | AGX_D3D12_JOB_SRC_IB;
  unsigned i, k, any = 0u;
  if (!p->Open || !p->Active || driver || p->Compute.Lost || p->ComputeStaged.Count || p->ComputeStaged.Lost ||
      p->VertexStaged.Lost)
    return AGX_D3D12_JOB_EB_UNPROVEN;
  for (i = 0; i < p->VertexStaged.Count; ++i) {
    const AGX_D3D12_TA_RANGE *x = &p->VertexStaged.R[i];
    if (!(x->Flags & inputs)) continue;
    any = 1u;
    for (k = 0; k < p->Compute.Count; ++k) {
      const AGX_D3D12_TA_RANGE *y = &p->Compute.R[k];
      if (x->Heap == y->Heap && x->Lo < y->Hi && y->Lo < x->Hi && (y->Flags & 1u))
        return AGX_D3D12_JOB_EB_WB_WRITES_INPUT;
    }
  }
  return any ? AGX_D3D12_JOB_EB_HOIST : AGX_D3D12_JOB_EB_UNPROVEN;
}

/* receipt (measure-d3d12-ta-proof, one row per position of a render behind a compute batch in its execution): {version,
 * position, executions, renders, count of each refusal reason 0-15, then the last conflicting pair: vertex side heap id,
 * offset / 256, bytes, flags, compute side the same}. No row has more than 32 values: the log writer drops longer ones. */
#define AGX_D3D12_TA_POSITIONS 8u
#define AGX_D3D12_TA_VERSION 1u
#define AGX_D3D12_TA_VALUES (4u + AGX_D3D12_TA_REASONS + 8u)
typedef struct AGX_D3D12_TA_COUNTS {
  unsigned Position;
  unsigned Reason[AGX_D3D12_TA_POSITIONS][AGX_D3D12_TA_REASONS];
  unsigned Pair[AGX_D3D12_TA_POSITIONS][8];
} AGX_D3D12_TA_COUNTS;
static inline void AgxD3d12TaPair(unsigned out[4], const AGX_D3D12_TA_RANGE *r) {
  const unsigned long long bytes = r->Hi - r->Lo, at = r->Lo >> 8;
  out[0] = AgxD3d12JobBarrierId((unsigned long long)(size_t)r->Heap);
  out[1] = at > 0xffffffffull ? 0xffffffffu : (unsigned)at;
  out[2] = bytes > 0xffffffffull ? 0xffffffffu : (unsigned)bytes;
  out[3] = r->Flags;
}
static inline void AgxD3d12TaNote(AGX_D3D12_TA_COUNTS *c, unsigned reason, const AGX_D3D12_TA_RANGE *x,
                                  const AGX_D3D12_TA_RANGE *y) {
  if (c->Position < AGX_D3D12_TA_POSITIONS) {
    AgxD3d12JobAdmitCount(&c->Reason[c->Position][reason < AGX_D3D12_TA_REASONS ? reason : 1u]);
    if (reason == 10u || reason == 15u) {
      AgxD3d12TaPair(&c->Pair[c->Position][0], x);
      AgxD3d12TaPair(&c->Pair[c->Position][4], y);
    }
  }
  ++c->Position;
}
static inline void AgxD3d12TaValues(const AGX_D3D12_TA_COUNTS *c, unsigned position, unsigned executions,
                                    unsigned renders, unsigned values[AGX_D3D12_TA_VALUES]) {
  unsigned i;
  values[0] = AGX_D3D12_TA_VERSION;
  values[1] = position;
  values[2] = executions;
  values[3] = renders;
  for (i = 0; i < AGX_D3D12_TA_REASONS; ++i) values[4u + i] = c->Reason[position][i];
  for (i = 0; i < 8u; ++i) values[4u + AGX_D3D12_TA_REASONS + i] = c->Pair[position][i];
}
#endif
