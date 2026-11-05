#ifndef AGX_D3D12_JOB_BARRIERS_H
#define AGX_D3D12_JOB_BARRIERS_H

/* OV1 receipt-only (investigation/analysis/OV1-render-compute-overlap.md):
 * which D3D12 ResourceBarrier calls the application recorded between two
 * consecutive GPU jobs, to decide whether the KMD may overlap a compute job
 * with the following render job. Every barrier stays a no-op.
 *
 * The replay feeds the barriers recorded before each command (Add), marks the
 * owner work of each command (Begin ... End) and every submitted Mesa batch
 * takes one summary (Batch, receipt measure-d3d12-job-barriers). Mesa flushes
 * a batch lazily: a hazard or a pass change submits the earlier batch while
 * the first command of the next job is replayed. A submission inside a
 * command's owner work therefore reports the barriers between the previous
 * work command and that command (the job boundary); one between commands
 * (upload boundary, the replay's end) reports those since the last work
 * command. Each set is reported once; a gap no submission took was inside a
 * batch and only counts in Total.
 *
 * Barrier types and flags as d3d12umddi.h (agx_d3d12_barrier_stats.h).
 * Plain C: also host-tested. */
#define AGX_D3D12_JOB_BARRIER_IDS 32u
#define AGX_D3D12_JOB_BARRIER_VALUES 13u

typedef struct AGX_D3D12_JOB_BARRIER_SET {
  unsigned Count, Transitions, Uav, GlobalUav, Aliasing;
  unsigned StateBefore, StateAfter, Flags;
  unsigned Ids, IdHash, IdOverflow;
  unsigned Id[AGX_D3D12_JOB_BARRIER_IDS];
} AGX_D3D12_JOB_BARRIER_SET;

typedef struct AGX_D3D12_JOB_BARRIERS {
  AGX_D3D12_JOB_BARRIER_SET Before; /* the gap before the active command */
  AGX_D3D12_JOB_BARRIER_SET Open;   /* since the last command's Begin */
  unsigned Active;                  /* command kind in owner work, 0 none */
  unsigned Total;                   /* every barrier since the last batch */
  unsigned PreviousKind;
} AGX_D3D12_JOB_BARRIERS;

/* a 32-bit identity of a D3D12DDI_HRESOURCE pDrvPrivate value; 0 = null */
static inline unsigned AgxD3d12JobBarrierId(unsigned long long pointer) {
  unsigned h;
  if (!pointer) return 0u;
  h = (unsigned)(pointer ^ (pointer >> 32)) * 2654435761u;
  return h ? h : 1u;
}

static inline void AgxD3d12JobBarrierSetClear(AGX_D3D12_JOB_BARRIER_SET *s) {
  unsigned i;
  s->Count = s->Transitions = s->Uav = s->GlobalUav = s->Aliasing = 0u;
  s->StateBefore = s->StateAfter = s->Flags = 0u;
  s->Ids = s->IdHash = s->IdOverflow = 0u;
  for (i = 0; i < AGX_D3D12_JOB_BARRIER_IDS; ++i) s->Id[i] = 0u;
}

static inline void AgxD3d12JobBarriersInit(AGX_D3D12_JOB_BARRIERS *j) {
  AgxD3d12JobBarrierSetClear(&j->Before);
  AgxD3d12JobBarrierSetClear(&j->Open);
  j->Active = j->Total = j->PreviousKind = 0u;
}

/* type 0 transition, 1 aliasing, 2 UAV (id 0 = global), 3 0022 ranged
 * (aliasing with flag 0x8); before/after: transition states, else 0 */
static inline void AgxD3d12JobBarrierAdd(AGX_D3D12_JOB_BARRIERS *j, unsigned type, unsigned flags,
                                         unsigned before, unsigned after, unsigned id) {
  AGX_D3D12_JOB_BARRIER_SET *s = &j->Open;
  unsigned i;
  ++j->Total;
  ++s->Count;
  s->Flags |= flags;
  if (type == 0u) {
    ++s->Transitions;
    s->StateBefore |= before;
    s->StateAfter |= after;
  } else if (type == 1u || (type == 3u && (flags & 0x8u))) {
    ++s->Aliasing;
  } else if (type == 2u) {
    ++s->Uav;
    if (!id) ++s->GlobalUav;
  }
  if (!id) return;
  for (i = 0; i < s->Ids && i < AGX_D3D12_JOB_BARRIER_IDS; ++i)
    if (s->Id[i] == id) return;
  if (s->Ids < AGX_D3D12_JOB_BARRIER_IDS) {
    s->Id[s->Ids++] = id;
    s->IdHash ^= id;
  } else {
    s->IdOverflow = 1u;
  }
}

/* a command's owner work begins (kind = its recorded command kind) */
static inline void AgxD3d12JobBarrierBegin(AGX_D3D12_JOB_BARRIERS *j, unsigned kind) {
  j->Before = j->Open;
  AgxD3d12JobBarrierSetClear(&j->Open);
  j->Active = kind ? kind : 0xffu;
}

static inline void AgxD3d12JobBarrierEnd(AGX_D3D12_JOB_BARRIERS *j) { j->Active = 0u; }

/* a batch of kind (1 render, 2 compute) is submitted: values {kind,
 * previous kind, barriers, transitions, UAV, aliasing, OR StateBefore,
 * OR StateAfter, distinct resources, xor of their ids, global UAV barriers,
 * trigger (bits 0-7 active command kind or 0, 8 more than
 * AGX_D3D12_JOB_BARRIER_IDS resources, 16-19 OR of the barrier flags),
 * every barrier since the previous batch} */
static inline void AgxD3d12JobBarrierBatch(AGX_D3D12_JOB_BARRIERS *j, unsigned kind,
                                           unsigned values[AGX_D3D12_JOB_BARRIER_VALUES]) {
  AGX_D3D12_JOB_BARRIER_SET *s = j->Active ? &j->Before : &j->Open;
  values[0] = kind;
  values[1] = j->PreviousKind;
  values[2] = s->Count;
  values[3] = s->Transitions;
  values[4] = s->Uav;
  values[5] = s->Aliasing;
  values[6] = s->StateBefore;
  values[7] = s->StateAfter;
  values[8] = s->Ids;
  values[9] = s->IdHash;
  values[10] = s->GlobalUav;
  values[11] = (j->Active & 0xffu) | (s->IdOverflow << 8) | ((s->Flags & 0xfu) << 16);
  values[12] = j->Total;
  AgxD3d12JobBarrierSetClear(s);
  j->Total = 0u;
  j->PreviousKind = kind;
}

/* OV2 (investigation/analysis/OV1-render-compute-overlap.md; default off,
 * KMD REG_DWORD Wom1Ov2NoHazardLead = 1 on Q2c, reported to the UMD as
 * AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE): may a compute batch C
 * run without waiting for the render batch R submitted just before it?
 *
 * Windows contract (D3D12 resource barriers): work recorded on one queue
 * may overlap unless the application recorded a barrier between a hazard's
 * two accesses; a transition (or aliasing) barrier orders every access
 * kind, a UAV barrier only UAV accesses. So C depends on R only through a
 * barrier recorded after some command of R and before some command of C:
 *   - a barrier between R's first command and C's first command (inside R
 *     after a writer, or in the R -> C gap);
 *   - a transition/aliasing barrier inside C (a UAV barrier there cannot
 *     order R's accesses: R binds no UAV, below).
 * The rule (conservative, deterministic; any doubt -> dependent):
 *   (a) R and C were both built and submitted in the current
 *       ExecuteCommandLists (one D3D12 queue, one WDDM context) and R is the
 *       submission right before C (the winsys tracks its own order);
 *   (b) no barrier of any type at a position in (R first, C first];
 *   (c) only UAV barriers in (C first, C last];
 *   (d) no draw in [R first, C last] bound a UAV (root views or heap
 *       ranges reaching a UAV descriptor);
 *   (e) no other GPU command (copies, clears, resolves, queries, UAV
 *       clears, CPU-expanded ExecuteIndirect) in [R first, C last], and R
 *       and C hold only work their D3D12 draws / dispatches added
 *       (winsys capsule: created and entered only under that tag);
 *   plus every barrier of every replayed list was recorded (not poisoned)
 *   and the history still covers the range.
 * Positions: every replayed command takes the next Seq of the execution
 * (1-based); a barrier takes the Seq of the command it precedes. A draw
 * that absorbed deferred clears (rc76) covers their positions too (Lo). */
#define AGX_D3D12_OV2_HISTORY_SLOTS 64u
#define AGX_D3D12_OV2_CLASS_NONE 0u     /* no D3D12 job work (binds, absorbed clears, outside a command) */
#define AGX_D3D12_OV2_CLASS_DRAW 1u
#define AGX_D3D12_OV2_CLASS_DISPATCH 2u
#define AGX_D3D12_OV2_CLASS_OTHER 3u    /* any other GPU command */
/* reasons (0 = independent), stable receipt values */
#define AGX_D3D12_OV2_INDEPENDENT 0u
#define AGX_D3D12_OV2_NO_RENDER 1u      /* the previous submission is no render batch */
#define AGX_D3D12_OV2_FOREIGN 2u        /* R or C holds untagged or other-class work */
#define AGX_D3D12_OV2_GENERATION 3u     /* not both of the current execution */
#define AGX_D3D12_OV2_ORDER 4u          /* R's commands do not all precede C's */
#define AGX_D3D12_OV2_POISONED 5u       /* a replayed list's barriers were not all recorded */
#define AGX_D3D12_OV2_GAP_BARRIER 6u    /* (b) */
#define AGX_D3D12_OV2_INNER_BARRIER 7u  /* (c) */
#define AGX_D3D12_OV2_OTHER_COMMAND 8u  /* (e) */
#define AGX_D3D12_OV2_UAV_DRAW 9u       /* (d) */
#define AGX_D3D12_OV2_HISTORY 10u       /* events in range may have left the history */
#define AGX_D3D12_OV2_REASONS 11u
/* the winsys's view of the pair (agx_win32_ov2.h AgxWin32Ov2Pair) */
#define AGX_D3D12_OV2_PAIR_VALUES 9u    /* R render, R clean, R gen, R first, R last, C clean, C gen, C first, C last */

typedef struct AGX_D3D12_OV2_EVENTS {
  unsigned Position[AGX_D3D12_OV2_HISTORY_SLOTS];
  unsigned Uav[AGX_D3D12_OV2_HISTORY_SLOTS];
  unsigned Count; /* events since Begin (the newest SLOTS are kept) */
} AGX_D3D12_OV2_EVENTS;

typedef struct AGX_D3D12_OV2 {
  unsigned Gen;      /* execution generation, never 0 once begun */
  unsigned Seq;      /* Seq of the newest replayed command, 0 before the first */
  unsigned Poisoned;
  AGX_D3D12_OV2_EVENTS Barriers, Others, UavDraws;
} AGX_D3D12_OV2;

static inline void AgxD3d12Ov2EventsClear(AGX_D3D12_OV2_EVENTS *e) {
  unsigned i;
  for (i = 0; i < AGX_D3D12_OV2_HISTORY_SLOTS; ++i) e->Position[i] = e->Uav[i] = 0u;
  e->Count = 0u;
}
static inline void AgxD3d12Ov2EventAdd(AGX_D3D12_OV2_EVENTS *e, unsigned position, unsigned uav) {
  const unsigned slot = e->Count % AGX_D3D12_OV2_HISTORY_SLOTS;
  e->Position[slot] = position;
  e->Uav[slot] = uav;
  ++e->Count;
}
/* 0 none, 1 an event with Low < position <= High (non-UAV only when
 * HardOnly), 2 the history may have lost one */
static inline unsigned AgxD3d12Ov2EventIn(const AGX_D3D12_OV2_EVENTS *e, unsigned low, unsigned high,
                                          unsigned hard_only) {
  const unsigned kept = e->Count < AGX_D3D12_OV2_HISTORY_SLOTS ? e->Count : AGX_D3D12_OV2_HISTORY_SLOTS;
  unsigned i, oldest = 0xffffffffu;
  for (i = 0; i < kept; ++i) {
    const unsigned p = e->Position[i];
    if (p < oldest) oldest = p;
    if (p > low && p <= high && !(hard_only && e->Uav[i])) return 1u;
  }
  /* dropped events lie at or before the oldest kept one */
  return e->Count > AGX_D3D12_OV2_HISTORY_SLOTS && oldest > low ? 2u : 0u;
}

/* an ExecuteCommandLists replay begins */
static inline void AgxD3d12Ov2Begin(AGX_D3D12_OV2 *o) {
  o->Gen = o->Gen + 1u ? o->Gen + 1u : 1u;
  o->Seq = 0u;
  o->Poisoned = 0u;
  AgxD3d12Ov2EventsClear(&o->Barriers);
  AgxD3d12Ov2EventsClear(&o->Others);
  AgxD3d12Ov2EventsClear(&o->UavDraws);
}
static inline void AgxD3d12Ov2Poison(AGX_D3D12_OV2 *o) { o->Poisoned = 1u; }
/* a recorded barrier (type as AgxD3d12JobBarrierAdd), before the next command */
static inline void AgxD3d12Ov2Barrier(AGX_D3D12_OV2 *o, unsigned type) {
  AgxD3d12Ov2EventAdd(&o->Barriers, o->Seq + 1u, type == 2u ? 1u : 0u);
}
/* the next replayed command (AGX_D3D12_OV2_CLASS_*); returns its Seq */
static inline unsigned AgxD3d12Ov2Command(AGX_D3D12_OV2 *o, unsigned cls) {
  ++o->Seq;
  if (cls == AGX_D3D12_OV2_CLASS_OTHER) AgxD3d12Ov2EventAdd(&o->Others, o->Seq, 0u);
  return o->Seq;
}
/* the draw being replayed binds a UAV in some stage */
static inline void AgxD3d12Ov2DrawUav(AGX_D3D12_OV2 *o) { AgxD3d12Ov2EventAdd(&o->UavDraws, o->Seq, 1u); }

/* the decision for compute batch C after render batch R (pair as above) */
static inline unsigned AgxD3d12Ov2Independent(const AGX_D3D12_OV2 *o, const unsigned pair[AGX_D3D12_OV2_PAIR_VALUES]) {
  const unsigned r_first = pair[3], r_last = pair[4], c_first = pair[7], c_last = pair[8];
  unsigned hit;
  if (!pair[0]) return AGX_D3D12_OV2_NO_RENDER;
  if (!pair[1] || !pair[5]) return AGX_D3D12_OV2_FOREIGN;
  if (!o->Gen || pair[2] != o->Gen || pair[6] != o->Gen) return AGX_D3D12_OV2_GENERATION;
  if (!r_first || r_first > r_last || r_last >= c_first || c_first > c_last || c_last > o->Seq)
    return AGX_D3D12_OV2_ORDER;
  if (o->Poisoned) return AGX_D3D12_OV2_POISONED;
  hit = AgxD3d12Ov2EventIn(&o->Barriers, r_first, c_first, 0u);
  if (hit) return hit == 1u ? AGX_D3D12_OV2_GAP_BARRIER : AGX_D3D12_OV2_HISTORY;
  hit = AgxD3d12Ov2EventIn(&o->Barriers, c_first, c_last, 1u);
  if (hit) return hit == 1u ? AGX_D3D12_OV2_INNER_BARRIER : AGX_D3D12_OV2_HISTORY;
  hit = AgxD3d12Ov2EventIn(&o->Others, r_first - 1u, c_last, 0u);
  if (hit) return hit == 1u ? AGX_D3D12_OV2_OTHER_COMMAND : AGX_D3D12_OV2_HISTORY;
  hit = AgxD3d12Ov2EventIn(&o->UavDraws, r_first - 1u, c_last, 0u);
  if (hit) return hit == 1u ? AGX_D3D12_OV2_UAV_DRAW : AGX_D3D12_OV2_HISTORY;
  return AGX_D3D12_OV2_INDEPENDENT;
}

#endif
