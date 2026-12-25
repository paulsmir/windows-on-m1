#ifndef APPLE_AGX_G3_PRIVATE_POOL_H
#define APPLE_AGX_G3_PRIVATE_POOL_H

/* Caller serializes all operations. This is allocation accounting only:
 * Free is legal only after GPU unlink/TLB/revoke and zeroing have completed.
 * Quarantined extents deliberately remain allocated. No physical addresses
 * or user pointers are accepted here. */
#define APPLE_AGX_G3_PRIVATE_UNIT 0x10000u
/* Global physical backing is independent of each process reservation. */
#define APPLE_AGX_G3_PRIVATE_UNITS 1024u
/* EXP1116: 192 units (12 MiB). Two submissions in flight (EXP1093) left
 * DWM's 128-unit budget (66-unit full-screen manager plus 7-11 units per
 * scene) evicting a cached scene on nearly every miss; EXP1094 raised it
 * while every process still held a 4 MiB heap and exhausted the pool.
 * EXP1115's on-demand heaps leave ~500 of 1024 units free.
 * EXP1139/EXP1140: with two submissions per context in flight, queued
 * scenes are not cacheable and DWM's quota (the EXP1122-EXP1142 builds
 * carried 128 units, not this branch's 192) forced 6734 pressure
 * evictions (one in flight: 262); scene misses rose 0.45 % -> 9.7 % (29 %
 * in a GDI-window drag), and each miss maps tables only after the
 * process's queue drains. 246 units (~15.4 MiB) adds 54 units: still two
 * 8 MiB extents, the same 18-unit remainder after a 66-unit manager and
 * 27-unit full-screen scenes as 192 (quota refusals stay partial), and
 * ~300 pool units left with today's load. */
#define APPLE_AGX_G3_PROCESS_UNITS 246u
#define APPLE_AGX_G3_PRIVATE_VA_BYTES 0x02000000ULL
#define APPLE_AGX_G3_PRIVATE_VA_UNITS 512u
/* P2a (EXP3194: Portal 2 2560x1600 4x MSAA, 11 render passes in flight of
 * 16 units each + a 66-unit manager = 242; the 12th ACQUIRE of a frame was
 * refused by the constant 246 while the pool had 170 units free). Asahi
 * buffer.rs allocates scene objects per job with no per-process quota; the
 * D3D12 owner keeps up to 16 submissions in flight (Q20). A process's limit
 * is raised (never lowered, never below 246, never above its private VA,
 * 512 units) to manager + APPLE_AGX_G3_SCENE_WINDOW x its largest scene.
 * Units above 246 are granted only while APPLE_AGX_G3_PROCESS_RESERVE_UNITS
 * stay free in the pool after the grant (a new process's manager + one
 * scene), checked in the same pass, under the caller's serialization, as
 * the grant itself. A process at or below 246 is unchanged. */
#define APPLE_AGX_G3_SCENE_WINDOW 16u
#define APPLE_AGX_G3_PROCESS_RESERVE_UNITS 82u
#define APPLE_AGX_G3_PROCESS_UNITS_MAX APPLE_AGX_G3_PRIVATE_VA_UNITS
#define APPLE_AGX_G3_PRIVATE_LIMITS 64u
/* AppleAgxG3PrivateQuotaDecision results (receipt only; a refusal leaves the
 * pool byte-identical, so nothing is stored in it). */
#define APPLE_AGX_G3_POOL_DECISION_BASE 1u    /* within 246 */
#define APPLE_AGX_G3_POOL_DECISION_GREW 2u    /* above 246, reserve kept */
#define APPLE_AGX_G3_POOL_DECISION_LIMIT 3u   /* refused: process limit */
#define APPLE_AGX_G3_POOL_DECISION_RESERVE 4u /* refused: pool reserve */
#define APPLE_AGX_G3_POOL_DECISION_SPACE 5u   /* refused: no contiguous run / VA */
/* The top 4 MiB of each process's private VA are the 32-block TVB heap
 * window (Asahi buffer.rs), backed on demand at fixed VA; general
 * allocations stay below it. */
#define APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET 0x01c00000u
#define APPLE_AGX_G3_PRIVATE_GENERAL_VA_UNITS \
  (APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET / APPLE_AGX_G3_PRIVATE_UNIT)

typedef struct {
  unsigned long long Owner, Generation;
  unsigned First, Count, VaFirst;
} APPLE_AGX_G3_PRIVATE_BLOCK;
typedef struct {
  unsigned long long Owner;
  unsigned Limit, Reserved;
} APPLE_AGX_G3_PRIVATE_LIMIT;
typedef struct {
  APPLE_AGX_G3_PRIVATE_BLOCK Blocks[APPLE_AGX_G3_PRIVATE_UNITS];
  unsigned long long NextGeneration;
  /* P2a: raised per-process limits; an owner absent here has 246. */
  APPLE_AGX_G3_PRIVATE_LIMIT Limits[APPLE_AGX_G3_PRIVATE_LIMITS];
  /* GPU clusters, which scene storage is sized for; 0: not known yet. */
  unsigned Clusters;
} APPLE_AGX_G3_PRIVATE_POOL;
typedef struct {
  unsigned long long Generation;
  unsigned Offset, Bytes, VaOffset;
} APPLE_AGX_G3_PRIVATE_EXTENT;

typedef struct {
  unsigned GlobalUnits, OwnerUnits, LargestFreeUnits;
} APPLE_AGX_G3_PRIVATE_POOL_STATS;

/* Observational only; caller holds the same serialization as allocation. */
static inline void AppleAgxG3PrivatePoolStats(
    const APPLE_AGX_G3_PRIVATE_POOL *p, unsigned long long owner,
    APPLE_AGX_G3_PRIVATE_POOL_STATS *out) {
  unsigned run=0;
  out->GlobalUnits=out->OwnerUnits=out->LargestFreeUnits=0;
  if (!p) return;
  for (unsigned i=0;i<APPLE_AGX_G3_PRIVATE_UNITS;++i) {
    if (p->Blocks[i].Owner) {
      ++out->GlobalUnits;
      if (owner && p->Blocks[i].Owner==owner) ++out->OwnerUnits;
      run=0;
    } else {
      ++run;
      if (run>out->LargestFreeUnits) out->LargestFreeUnits=run;
    }
  }
}

/* P2a: the owner's limit (246 unless raised). Caller's serialization. */
static inline unsigned AppleAgxG3PrivateOwnerLimit(
    const APPLE_AGX_G3_PRIVATE_POOL *p, unsigned long long owner) {
  if (p && owner)
    for (unsigned i=0;i<APPLE_AGX_G3_PRIVATE_LIMITS;++i)
      if (p->Limits[i].Owner==owner) return p->Limits[i].Limit;
  return APPLE_AGX_G3_PROCESS_UNITS;
}

/* P2a: raise only. Clamped to [246, 512]; a full table keeps 246. Returns
 * the owner's limit after the call. */
static inline unsigned AppleAgxG3PrivateRaiseOwnerLimit(
    APPLE_AGX_G3_PRIVATE_POOL *p, unsigned long long owner, unsigned want) {
  unsigned free_slot=APPLE_AGX_G3_PRIVATE_LIMITS;
  if (!p || !owner) return APPLE_AGX_G3_PROCESS_UNITS;
  if (want>APPLE_AGX_G3_PROCESS_UNITS_MAX) want=APPLE_AGX_G3_PROCESS_UNITS_MAX;
  for (unsigned i=0;i<APPLE_AGX_G3_PRIVATE_LIMITS;++i) {
    if (p->Limits[i].Owner==owner) {
      if (want>p->Limits[i].Limit) p->Limits[i].Limit=want;
      return p->Limits[i].Limit;
    }
    if (!p->Limits[i].Owner && free_slot==APPLE_AGX_G3_PRIVATE_LIMITS) free_slot=i;
  }
  if (want<=APPLE_AGX_G3_PROCESS_UNITS || free_slot==APPLE_AGX_G3_PRIVATE_LIMITS)
    return APPLE_AGX_G3_PROCESS_UNITS;
  p->Limits[free_slot].Owner=owner;
  p->Limits[free_slot].Limit=want;
  return want;
}

/* P2a: the process is gone (its extents already freed). */
static inline void AppleAgxG3PrivateForgetOwner(APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner) {
  if (p && owner)
    for (unsigned i=0;i<APPLE_AGX_G3_PRIVATE_LIMITS;++i)
      if (p->Limits[i].Owner==owner) {
        p->Limits[i].Owner=0; p->Limits[i].Limit=0;
      }
}

/* P2a: the quota rule alone, from the owner's and the pool's unit counts. */
static inline unsigned AppleAgxG3PrivateQuotaDecision(unsigned used,
    unsigned global, unsigned count, unsigned limit) {
  if (used>limit || count>limit-used) return APPLE_AGX_G3_POOL_DECISION_LIMIT;
  if (used+count>APPLE_AGX_G3_PROCESS_UNITS &&
      (global>APPLE_AGX_G3_PRIVATE_UNITS ||
       count+APPLE_AGX_G3_PROCESS_RESERVE_UNITS>APPLE_AGX_G3_PRIVATE_UNITS-global))
    return APPLE_AGX_G3_POOL_DECISION_RESERVE;
  return used+count>APPLE_AGX_G3_PROCESS_UNITS ? APPLE_AGX_G3_POOL_DECISION_GREW :
                                                  APPLE_AGX_G3_POOL_DECISION_BASE;
}

/* P2a, receipt only: how the quota rule would answer `count` more units for
 * owner now (no contiguity or VA check; the pool is not changed). */
static inline unsigned AppleAgxG3PrivateDecide(const APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner, unsigned count) {
  APPLE_AGX_G3_PRIVATE_POOL_STATS s;
  if (!p || !owner) return 0u;
  AppleAgxG3PrivatePoolStats(p,owner,&s);
  return AppleAgxG3PrivateQuotaDecision(s.OwnerUnits,s.GlobalUnits,count,
      AppleAgxG3PrivateOwnerLimit(p,owner));
}

/* va_unit ~0u: first fit below the heap window; otherwise exactly there. */
static inline int AppleAgxG3PrivateAllocateVa(APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner, unsigned bytes, unsigned va_unit,
    APPLE_AGX_G3_PRIVATE_EXTENT *out) {
  unsigned count, used=0, global=0, decision, run=0, first=0, va_run=0, va_first=0;
  unsigned char va_used[APPLE_AGX_G3_PRIVATE_VA_UNITS]={0};
  if (!p || !out || !owner || !bytes || bytes > (8u<<20) ||
      p->NextGeneration == ~0ULL) return 0;
  count=(bytes+APPLE_AGX_G3_PRIVATE_UNIT-1u)/APPLE_AGX_G3_PRIVATE_UNIT;
  for (unsigned i=0; i<APPLE_AGX_G3_PRIVATE_UNITS; ++i) {
    if (p->Blocks[i].Owner) ++global;
    if (p->Blocks[i].Owner==owner) {
      const APPLE_AGX_G3_PRIVATE_BLOCK *b=&p->Blocks[i];
      unsigned delta, va_index;
      if(i<b->First || i-b->First>=b->Count) return 0;
      delta=i-b->First;
      if(b->VaFirst>=APPLE_AGX_G3_PRIVATE_VA_UNITS ||
          delta>=APPLE_AGX_G3_PRIVATE_VA_UNITS-b->VaFirst) return 0;
      va_index=b->VaFirst+delta;
      if(va_index>=APPLE_AGX_G3_PRIVATE_VA_UNITS) return 0;
      if(va_used[va_index]) return 0;
      va_used[va_index]=1;
      ++used;
    }
  }
  /* P2a: the owner's limit, and the pool reserve for units above 246, from
   * the counts of this same pass, under the caller's serialization, before
   * the grant below (no window for another process to grow in between). */
  decision=AppleAgxG3PrivateQuotaDecision(used,global,count,
      AppleAgxG3PrivateOwnerLimit(p,owner));
  if (decision!=APPLE_AGX_G3_POOL_DECISION_BASE &&
      decision!=APPLE_AGX_G3_POOL_DECISION_GREW) return 0;
  for (unsigned i=0; i<APPLE_AGX_G3_PRIVATE_UNITS; ++i) {
    if (p->Blocks[i].Owner) run=0;
    else if (++run==count) { first=i+1-count; break; }
  }
  if (run!=count) return 0;
  if (va_unit!=~0u) {
    if (va_unit>=APPLE_AGX_G3_PRIVATE_VA_UNITS ||
        count>APPLE_AGX_G3_PRIVATE_VA_UNITS-va_unit) return 0;
    for (unsigned i=va_unit;i<va_unit+count;++i) if (va_used[i]) return 0;
    va_first=va_unit;
  } else {
    for(unsigned i=0;i<APPLE_AGX_G3_PRIVATE_GENERAL_VA_UNITS;++i) {
      if(va_used[i]) va_run=0;
      else if(++va_run==count) {va_first=i+1-count;break;}
    }
    if(va_run!=count) return 0;
  }
  ++p->NextGeneration;
  for (unsigned i=first; i<first+count; ++i) {
    p->Blocks[i].Owner=owner;
    p->Blocks[i].Generation=p->NextGeneration;
    p->Blocks[i].First=first;
    p->Blocks[i].Count=count;
    p->Blocks[i].VaFirst=va_first;
  }
  out->Generation=p->NextGeneration;
  out->Offset=first*APPLE_AGX_G3_PRIVATE_UNIT;
  out->Bytes=count*APPLE_AGX_G3_PRIVATE_UNIT;
  out->VaOffset=va_first*APPLE_AGX_G3_PRIVATE_UNIT;
  return 1;
}

static inline int AppleAgxG3PrivateAllocate(APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner, unsigned bytes, APPLE_AGX_G3_PRIVATE_EXTENT *out) {
  return AppleAgxG3PrivateAllocateVa(p,owner,bytes,~0u,out);
}

/* Fixed process VA offset (unit aligned), e.g. TVB heap blocks. */
static inline int AppleAgxG3PrivateAllocateAt(APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner, unsigned bytes, unsigned va_offset,
    APPLE_AGX_G3_PRIVATE_EXTENT *out) {
  if (va_offset & (APPLE_AGX_G3_PRIVATE_UNIT-1u)) return 0;
  return AppleAgxG3PrivateAllocateVa(p,owner,bytes,
      va_offset/APPLE_AGX_G3_PRIVATE_UNIT,out);
}

/* The blocks of `e` as allocated to `owner` with e's generation. */
static inline int AppleAgxG3PrivateOwned(const APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner, const APPLE_AGX_G3_PRIVATE_EXTENT *e,
    unsigned *first_out, unsigned *count_out) {
  unsigned first, count;
  if (!p || !e || !owner || !e->Generation || !e->Bytes ||
      ((e->Offset|e->Bytes|e->VaOffset)&(APPLE_AGX_G3_PRIVATE_UNIT-1)) ||
      e->Offset >= APPLE_AGX_G3_PRIVATE_UNITS*APPLE_AGX_G3_PRIVATE_UNIT ||
      e->Bytes > APPLE_AGX_G3_PRIVATE_UNITS*APPLE_AGX_G3_PRIVATE_UNIT-e->Offset ||
      e->VaOffset>=APPLE_AGX_G3_PRIVATE_VA_BYTES ||
      e->Bytes>APPLE_AGX_G3_PRIVATE_VA_BYTES-e->VaOffset) return 0;
  first=e->Offset/APPLE_AGX_G3_PRIVATE_UNIT;
  count=e->Bytes/APPLE_AGX_G3_PRIVATE_UNIT;
  if (first >= APPLE_AGX_G3_PRIVATE_UNITS ||
      count > APPLE_AGX_G3_PRIVATE_UNITS-first) return 0;
  for (unsigned i=first; i<APPLE_AGX_G3_PRIVATE_UNITS && i<first+count; ++i)
    if (p->Blocks[i].Owner!=owner || p->Blocks[i].Generation!=e->Generation ||
        p->Blocks[i].First!=first || p->Blocks[i].Count!=count ||
        p->Blocks[i].VaFirst!=e->VaOffset/APPLE_AGX_G3_PRIVATE_UNIT) return 0;
  *first_out=first; *count_out=count;
  return 1;
}

/* EXP1086: a released extent the same owner keeps (still mapped, its bytes
 * zeroed by the caller) takes a fresh generation, so leases naming the old
 * generation can no longer match it. */
static inline int AppleAgxG3PrivateRenew(APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner, APPLE_AGX_G3_PRIVATE_EXTENT *e) {
  unsigned first, count;
  if (!AppleAgxG3PrivateOwned(p,owner,e,&first,&count) ||
      p->NextGeneration == ~0ULL) return 0;
  ++p->NextGeneration;
  for (unsigned i=first; i<first+count; ++i)
    p->Blocks[i].Generation=p->NextGeneration;
  e->Generation=p->NextGeneration;
  return 1;
}

static inline int AppleAgxG3PrivateFree(APPLE_AGX_G3_PRIVATE_POOL *p,
    unsigned long long owner, const APPLE_AGX_G3_PRIVATE_EXTENT *e) {
  unsigned first, count;
  if (!AppleAgxG3PrivateOwned(p,owner,e,&first,&count)) return 0;
  for (unsigned i=first; i<first+count; ++i)
    p->Blocks[i]=(APPLE_AGX_G3_PRIVATE_BLOCK){0};
  return 1;
}
#endif
