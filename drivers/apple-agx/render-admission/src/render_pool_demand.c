#include "render_pool_demand.h"

#define G ADMISSION_POOL_DEMAND_GRANULE

int AdmissionPoolDemandInit(ADMISSION_POOL_DEMAND *Pool,
                            ADMISSION_POOL_GRANULE *Granules,
                            unsigned long long *CandidateList,
                            unsigned long long Count,
                            const ADMISSION_POOL_DEMAND_OPS *Ops) {
  ADMISSION_POOL_DEMAND_STATS zero = {0};
  if (Pool == 0 || Granules == 0 || CandidateList == 0 || Count == 0u ||
      Count > ~0ULL / G || Ops == 0 || Ops->Commit == 0 || Ops->Release == 0)
    return 0;
  Pool->Ops = *Ops;
  Pool->Granules = Granules;
  Pool->CandidateList = CandidateList;
  Pool->Count = Count;
  Pool->Candidates = 0u;
  Pool->ExecutedSeq = 0u;
  Pool->AnyExecuted = 0;
  Pool->ReleaseDelay = 0u;
  Pool->MaxRun = 0u;
  Pool->Stats = zero;
  Pool->Evict = 0;
  return 1;
}

#define ALL_PAGES 0xffffu
#define PAGE 0x1000ull

void AdmissionPoolEvictStart(ADMISSION_POOL_DEMAND *Pool, ADMISSION_POOL_EVICT *Track) {
  ADMISSION_POOL_EVICT_STATS zero = {0};
  if (Pool == 0 || Track == 0) return;
  Pool->BuiltSeq = Pool->NowMs = Pool->NextId = 0u;
  Pool->ScanAt = Pool->ScanNoCopy = Pool->ScanPartial = Pool->ScanMsMax = 0u;
  Pool->EvictStats = zero;
  Pool->EvictStats.Mode = ADMISSION_POOL_EVICT_OBSERVE;
  Pool->Evict = Track;
}

static void NoteHeld(ADMISSION_POOL_DEMAND *Pool, const ADMISSION_POOL_EVICT *Track) {
  unsigned long long ms = Pool->NowMs + 1u - Track->GoneAt;
  if (ms > Pool->EvictStats.HeldMsMax) Pool->EvictStats.HeldMsMax = ms;
}

static void Hold(ADMISSION_POOL_DEMAND *Pool) {
  if (++Pool->EvictStats.Held > Pool->EvictStats.HeldPeak)
    Pool->EvictStats.HeldPeak = Pool->EvictStats.Held;
}

static void LeaveGone(ADMISSION_POOL_DEMAND *Pool, unsigned long long Index) {
  ADMISSION_POOL_EVICT *e = &Pool->Evict[Index];
  if (!e->Gone) return;
  if (Pool->Granules[Index].PagingRefs != 0u) {
    NoteHeld(Pool, e);
    --Pool->EvictStats.Held;
  }
  e->Gone = 0u;
  --Pool->EvictStats.Gone;
}

/* The page-out proof starts again with the next record. */
static void ContentMayChange(ADMISSION_POOL_DEMAND *Pool, unsigned long long Index) {
  ADMISSION_POOL_EVICT *e = &Pool->Evict[Index];
  LeaveGone(Pool, Index);
  e->OutMask = 0u;
  if (e->OutAfter < Pool->BuiltSeq) e->OutAfter = Pool->BuiltSeq;
}

/* The owner is gone or another one came: reports still to come are about the
 * older content. Id stays, so that a return of the same allocation is known. */
static void ContentEnds(ADMISSION_POOL_DEMAND *Pool, unsigned long long Index) {
  ADMISSION_POOL_EVICT *e = &Pool->Evict[Index];
  ContentMayChange(Pool, Index);
  if (e->Epoch < Pool->BuiltSeq) e->Epoch = Pool->BuiltSeq;
  e->InBuilt = e->InDone = 0u;
  e->UnmappedAt = 0u;
  e->New = 1u;
}

static void Evaluate(ADMISSION_POOL_DEMAND *Pool, unsigned long long Index, int ByOut) {
  ADMISSION_POOL_GRANULE *g = &Pool->Granules[Index];
  ADMISSION_POOL_EVICT *e = &Pool->Evict[Index];
  if (e->Gone || g->Owner == 0 || e->OutMask == 0u) return;
  if ((e->OutMask | e->Unused) != ALL_PAGES) return;
  if (e->UserRefs != 0u) return;
  if (g->Recorded && g->RecordSeq > e->OutSeq) return;
  if (!e->Owed) ++g->Owner->Away;
  e->Gone = e->Owed = 1u;
  e->GoneAt = Pool->NowMs + 1u;
  e->InBuilt = e->InDone = 0u;
  if (ByOut) ++Pool->EvictStats.GoneByOut;
  else ++Pool->EvictStats.GoneByPte;
  ++Pool->EvictStats.GoneTotal;
  if (++Pool->EvictStats.Gone > Pool->EvictStats.GonePeak)
    Pool->EvictStats.GonePeak = Pool->EvictStats.Gone;
  if (g->PagingRefs != 0u) Hold(Pool);
}

/* The pages of granule Index that [Offset, End) covers completely (Whole) or
 * touches. */
static unsigned int PagesOf(unsigned long long Index, unsigned long long Offset,
                            unsigned long long End, int Whole) {
  unsigned int i, mask = 0u;
  for (i = 0u; i < 16u; ++i) {
    unsigned long long page = Index * G + i * PAGE;
    if (Whole ? Offset <= page && End >= page + PAGE : Offset < page + PAGE && End > page)
      mask |= 1u << i;
  }
  return mask;
}

/* The granules of [Offset, *End); *End is cut to the segment. */
static int RangeOf(const ADMISSION_POOL_DEMAND *Pool, unsigned long long Offset,
                   unsigned long long Bytes, unsigned long long *End) {
  if (Pool == 0 || Pool->Evict == 0 || Bytes == 0u || Offset > ~0ULL - Bytes ||
      Offset >= Pool->Count * G)
    return 0;
  *End = Offset + Bytes < Pool->Count * G ? Offset + Bytes : Pool->Count * G;
  return 1;
}

void AdmissionPoolEvictPlaced(ADMISSION_POOL_DEMAND *Pool,
                              const ADMISSION_POOL_PLACEMENT *Owner,
                              unsigned long long Size) {
  unsigned long long i, end;
  if (Pool == 0 || Pool->Evict == 0 || Owner == 0 || Owner->Bytes == 0u) return;
  end = (Owner->Base + Owner->Bytes) / G;
  for (i = Owner->Base / G; i < end; ++i) {
    ADMISSION_POOL_EVICT *e = &Pool->Evict[i];
    if (e->Id != Owner->Id) {
      ContentEnds(Pool, i);
      e->Id = Owner->Id;
      e->Owed = 0u;
    }
    e->Unused = (unsigned short)(ALL_PAGES &
                                 ~PagesOf(i, Owner->Base, Owner->Base + Size, 0));
  }
}

void AdmissionPoolEvictUserRef(ADMISSION_POOL_DEMAND *Pool, unsigned long long Offset,
                               const ADMISSION_POOL_PLACEMENT *Owner,
                               unsigned long long Process, int Delta) {
  ADMISSION_POOL_EVICT *e;
  ADMISSION_POOL_EVICT_STATS *stats;
  ADMISSION_POOL_PLACEMENT *own;
  unsigned long long index = Offset / G;
  if (Pool == 0 || Pool->Evict == 0 || index >= Pool->Count || Delta == 0) return;
  e = &Pool->Evict[index];
  stats = &Pool->EvictStats;
  if (Delta < 0) {
    if (e->UserRefs == 0u) {
      ++stats->UserRefUnderflows;
      return;
    }
    if (--e->UserRefs != 0u) return;
    e->UnmappedAt = Pool->NowMs + 1u;
    Evaluate(Pool, index, 0);
    return;
  }
  own = Pool->Granules[index].Owner;
  if (own != Owner || own == 0 || own->Id != e->Id) own = 0;
  if (e->Owed && Owner != 0 && Owner->Id == e->Id) {
    if (own != 0 && own->Away != 0u) --own->Away;
    else if (own != 0 && own->Left != 0u) --own->Left;
    if (((e->InDone | e->Unused) & ALL_PAGES) == ALL_PAGES) {
      ++stats->ReturnedInDone;
    } else if (((e->InBuilt | e->Unused) & ALL_PAGES) == ALL_PAGES) {
      ++stats->ReturnedInBuilt;
    } else if (stats->ReturnedNoIn++ == 0u) {
      stats->FirstReturn = Offset + 1u;
      stats->FirstReturnSeq = Pool->BuiltSeq;
      stats->FirstReturnProcess = Process;
    }
    e->Owed = 0u;
  } else if (own != 0 && e->New && own->Left != 0u) {
    --own->Left;
    ++stats->ReturnedElsewhere;
  }
  e->New = 0u;
  ContentMayChange(Pool, index);
  e->UnmappedAt = 0u;
  ++e->UserRefs;
}

void AdmissionPoolEvictWriteBuilt(ADMISSION_POOL_DEMAND *Pool, unsigned long long Offset,
                                  unsigned long long Bytes, unsigned long long Seq) {
  unsigned long long i, end;
  if (!RangeOf(Pool, Offset, Bytes, &end)) return;
  if (Seq > Pool->BuiltSeq) Pool->BuiltSeq = Seq;
  for (i = Offset / G; i * G < end; ++i) {
    ContentMayChange(Pool, i);
    Pool->Evict[i].InBuilt |= (unsigned short)PagesOf(i, Offset, end, 1);
  }
}

void AdmissionPoolEvictExecuted(ADMISSION_POOL_DEMAND *Pool, unsigned long long Offset,
                                unsigned long long Bytes, unsigned long long Seq, int Out) {
  unsigned long long i, end;
  if (!RangeOf(Pool, Offset, Bytes, &end)) return;
  for (i = Offset / G; i * G < end; ++i) {
    ADMISSION_POOL_EVICT *e = &Pool->Evict[i];
    unsigned short pages = (unsigned short)PagesOf(i, Offset, end, 1);
    if (!Out) {
      if (Seq > e->Epoch) e->InDone |= pages;
      continue;
    }
    if (e->UserRefs != 0u) ++Pool->EvictStats.OutMapped;
    else ++Pool->EvictStats.OutUnmapped;
    if (Seq <= e->OutAfter) {
      ++Pool->EvictStats.LateOuts;
      continue;
    }
    e->OutMask |= pages;
    if (Seq > e->OutSeq) e->OutSeq = Seq;
    Evaluate(Pool, i, 1);
  }
}

void AdmissionPoolEvictScan(ADMISSION_POOL_DEMAND *Pool, unsigned long long Max) {
  if (Pool == 0 || Pool->Evict == 0) return;
  for (; Max != 0u; --Max) {
    const ADMISSION_POOL_EVICT *e = &Pool->Evict[Pool->ScanAt];
    const ADMISSION_POOL_GRANULE *g = &Pool->Granules[Pool->ScanAt];
    if (e->Gone && g->PagingRefs != 0u) NoteHeld(Pool, e);
    if (g->Owner != 0 && !e->Gone && e->UserRefs == 0u && e->UnmappedAt != 0u) {
      unsigned long long ms = Pool->NowMs + 1u - e->UnmappedAt;
      ++Pool->ScanNoCopy;
      if (e->OutMask != 0u) ++Pool->ScanPartial;
      if (ms > Pool->ScanMsMax) Pool->ScanMsMax = ms;
    }
    if (++Pool->ScanAt < Pool->Count) continue;
    Pool->EvictStats.NoCopy = Pool->ScanNoCopy;
    Pool->EvictStats.Partial = Pool->ScanPartial;
    Pool->EvictStats.NoCopyMsMax = Pool->ScanMsMax;
    Pool->ScanAt = Pool->ScanNoCopy = Pool->ScanPartial = Pool->ScanMsMax = 0u;
    return;
  }
}

/* A granule that may have become releasable joins the reclaim list once. */
static void Consider(ADMISSION_POOL_DEMAND *Pool, unsigned long long Index) {
  ADMISSION_POOL_GRANULE *g = &Pool->Granules[Index];
  if (!g->Committed || g->Pinned || g->Owner != 0 || g->PagingRefs != 0u ||
      g->Candidate)
    return;
  g->Candidate = 1u;
  Pool->CandidateList[Pool->Candidates++] = Index;
}

/* Granules [First, First + Count), all uncommitted, in one call. */
static int CommitRun(ADMISSION_POOL_DEMAND *Pool, unsigned long long First,
                     unsigned long long Count) {
  unsigned long long i;
  if (!Pool->Ops.Commit(Pool->Ops.Context, First, Count)) {
    ++Pool->Stats.CommitFailures;
    return 0;
  }
  for (i = First; i < First + Count; ++i) {
    ADMISSION_POOL_GRANULE *g = &Pool->Granules[i];
    g->Committed = 1u;
    g->Recorded = 0u;
    g->Busy = 0u;
    g->IdleSince = 0u;
  }
  Pool->Stats.Commits += Count;
  ++Pool->Stats.CommitCalls;
  Pool->Stats.CommittedGranules += Count;
  if (Pool->Stats.CommittedGranules > Pool->Stats.PeakGranules)
    Pool->Stats.PeakGranules = Pool->Stats.CommittedGranules;
  return 1;
}

static int Commit(ADMISSION_POOL_DEMAND *Pool, unsigned long long Index) {
  return Pool->Granules[Index].Committed || CommitRun(Pool, Index, 1u);
}

/* Owner's granules lose it; the caller decides whether that is a kill. */
static void Disown(ADMISSION_POOL_DEMAND *Pool, ADMISSION_POOL_PLACEMENT *Owner) {
  unsigned long long i, first = Owner->Base / G, end = first + Owner->Bytes / G;
  for (i = first; i < end; ++i)
    if (Pool->Granules[i].Owner == Owner) {
      Pool->Granules[i].Owner = 0;
      if (Pool->Evict != 0) ContentEnds(Pool, i);
      Consider(Pool, i);
    }
  Owner->Left += Owner->Away;
  Owner->Away = 0u;
  Owner->Base = Owner->Bytes = 0u;
}

ADMISSION_POOL_PLACE AdmissionPoolDemandPlace(ADMISSION_POOL_DEMAND *Pool,
                                              ADMISSION_POOL_PLACEMENT *Owner,
                                              unsigned long long Base,
                                              unsigned long long Bytes) {
  unsigned long long i, first, end;
  if (Pool == 0 || Owner == 0 || Bytes == 0u || ((Base | Bytes) & (G - 1u)) ||
      Base > ~0ULL - Bytes || (Base + Bytes) / G > Pool->Count)
    return AdmissionPoolPlaceInvalid;
  if (Owner->Bytes == Bytes && Owner->Base == Base) return AdmissionPoolPlaced;
  if (Owner->Bytes != 0u) {
    Disown(Pool, Owner);
    ++Pool->Stats.Moves;
  }
  first = Base / G;
  end = first + Bytes / G;
  /* VidMm never overlaps two resident allocations: an owner found in the
   * new range was freed (or moved) without the driver being told. */
  for (i = first; i < end; ++i) {
    ADMISSION_POOL_PLACEMENT *stale = Pool->Granules[i].Owner;
    if (stale != 0) {
      Disown(Pool, stale);
      ++Pool->Stats.Kills;
    }
  }
  /* One commit per run of uncommitted granules, before any is owned. */
  for (i = first; i < end;) {
    unsigned long long j = i;
    if (Pool->Granules[i].Committed) {
      ++i;
      continue;
    }
    while (j < end && !Pool->Granules[j].Committed &&
           (Pool->MaxRun == 0u || j - i < Pool->MaxRun))
      ++j;
    if (!CommitRun(Pool, i, j - i)) {
      /* Nothing in the range is owned yet: committed granules go back. */
      for (j = first; j < end; ++j) Consider(Pool, j);
      return AdmissionPoolPlaceNoMemory;
    }
    i = j;
  }
  for (i = first; i < end; ++i) {
    Pool->Granules[i].Owner = Owner;
    Pool->Granules[i].IdleSince = 0u; /* in use: the idle clock restarts */
  }
  Owner->Base = Base;
  Owner->Bytes = Bytes;
  if (Owner->Id == 0u) Owner->Id = ++Pool->NextId;
  ++Pool->Stats.Places;
  return AdmissionPoolPlaced;
}

void AdmissionPoolDemandUnplace(ADMISSION_POOL_DEMAND *Pool,
                                ADMISSION_POOL_PLACEMENT *Owner) {
  if (Pool == 0 || Owner == 0 || Owner->Bytes == 0u) return;
  Disown(Pool, Owner);
  ++Pool->Stats.Unplaces;
}

int AdmissionPoolDemandPin(ADMISSION_POOL_DEMAND *Pool,
                           unsigned long long Offset, unsigned long long Bytes) {
  unsigned long long i, end;
  if (Pool == 0 || Bytes == 0u || Offset > ~0ULL - Bytes ||
      Offset + Bytes > Pool->Count * G)
    return 0;
  end = (Offset + Bytes + G - 1u) / G;
  for (i = Offset / G; i < end; ++i) {
    if (!Commit(Pool, i)) return 0;
    if (!Pool->Granules[i].Pinned) {
      Pool->Granules[i].Pinned = 1u;
      ++Pool->Stats.PinnedGranules;
    }
  }
  return 1;
}

void AdmissionPoolDemandPagingRef(ADMISSION_POOL_DEMAND *Pool,
                                  unsigned long long Offset, int Delta) {
  ADMISSION_POOL_GRANULE *g;
  if (Pool == 0 || Offset / G >= Pool->Count) return;
  g = &Pool->Granules[Offset / G];
  if (Delta > 0) {
    if (g->PagingRefs++ == 0u && Pool->Evict != 0 && Pool->Evict[Offset / G].Gone) {
      Hold(Pool);
    }
    g->IdleSince = 0u;
  } else if (Delta < 0) {
    if (g->PagingRefs == 0u) {
      ++Pool->Stats.RefUnderflows;
      return;
    }
    if (--g->PagingRefs == 0u) {
      if (Pool->Evict != 0 && Pool->Evict[Offset / G].Gone) {
        NoteHeld(Pool, &Pool->Evict[Offset / G]);
        --Pool->EvictStats.Held;
      }
      Consider(Pool, Offset / G);
    }
  }
}

void AdmissionPoolDemandRecord(ADMISSION_POOL_DEMAND *Pool,
                               unsigned long long Offset,
                               unsigned long long Bytes,
                               unsigned long long Seq) {
  unsigned long long i, end;
  if (Pool == 0 || Bytes == 0u || Offset > ~0ULL - Bytes ||
      Offset >= Pool->Count * G)
    return;
  end = (Offset + Bytes + G - 1u) / G;
  if (end > Pool->Count) end = Pool->Count;
  for (i = Offset / G; i < end; ++i) {
    ADMISSION_POOL_GRANULE *g = &Pool->Granules[i];
    if (!g->Recorded || Seq > g->RecordSeq) g->RecordSeq = Seq;
    g->Recorded = 1u;
  }
}

void AdmissionPoolDemandExecuted(ADMISSION_POOL_DEMAND *Pool,
                                 unsigned long long Seq) {
  if (Pool == 0) return;
  if (!Pool->AnyExecuted || Seq > Pool->ExecutedSeq) Pool->ExecutedSeq = Seq;
  Pool->AnyExecuted = 1;
}

static unsigned long long Reclaim(ADMISSION_POOL_DEMAND *Pool, int Aged,
                                  unsigned long long Now) {
  unsigned long long read, kept = 0u, released = 0u;
  if (Pool == 0) return 0u;
  for (read = 0u; read < Pool->Candidates; ++read) {
    unsigned long long index = Pool->CandidateList[read];
    ADMISSION_POOL_GRANULE *g = &Pool->Granules[index];
    ADMISSION_POOL_RELEASE result;
    if (!g->Committed || g->Pinned || g->Owner != 0 || g->PagingRefs != 0u) {
      g->Candidate = 0u; /* Consider() puts it back when it qualifies. */
      g->IdleSince = 0u;
      continue;
    }
    if (g->Recorded &&
        (!Pool->AnyExecuted || g->RecordSeq > Pool->ExecutedSeq)) {
      Pool->CandidateList[kept++] = index;
      continue;
    }
    if (g->Busy && g->BusyAnyExecuted == Pool->AnyExecuted &&
        g->BusySeq == Pool->ExecutedSeq) {
      Pool->CandidateList[kept++] = index;
      continue;
    }
    if (Aged) {
      if (g->IdleSince == 0u) g->IdleSince = Now + 1u;
      if (Now + 1u - g->IdleSince < Pool->ReleaseDelay) {
        Pool->CandidateList[kept++] = index;
        continue;
      }
    }
    result = Pool->Ops.Release(Pool->Ops.Context, index);
    if (result == AdmissionPoolReleased) {
      g->Committed = 0u;
      g->Recorded = 0u;
      g->Candidate = 0u;
      g->IdleSince = 0u;
      --Pool->Stats.CommittedGranules;
      ++Pool->Stats.Releases;
      ++released;
    } else if (result == AdmissionPoolReleaseBusy) {
      g->Busy = 1u;
      g->BusyAnyExecuted = (unsigned char)Pool->AnyExecuted;
      g->BusySeq = Pool->ExecutedSeq;
      ++Pool->Stats.BusyRetries;
      Pool->CandidateList[kept++] = index;
    } else {
      ++Pool->Stats.ReleaseFailures;
      ++Pool->Stats.PinnedGranules;
      g->Pinned = 1u;
      g->Candidate = 0u;
    }
  }
  Pool->Candidates = kept;
  return released;
}

unsigned long long AdmissionPoolDemandReclaim(ADMISSION_POOL_DEMAND *Pool) {
  return Reclaim(Pool, 0, 0u);
}

unsigned long long AdmissionPoolDemandReclaimAged(ADMISSION_POOL_DEMAND *Pool,
                                                  unsigned long long Now) {
  return Reclaim(Pool, 1, Now);
}

unsigned long long AdmissionPoolDemandSegmentBytes(unsigned long long RamBytes,
                                                   unsigned long long WindowBytes) {
  return AdmissionPoolDemandSegmentBytesEx(RamBytes, WindowBytes, 0u);
}

unsigned long long AdmissionPoolDemandSegmentBytesEx(unsigned long long RamBytes,
                                                     unsigned long long WindowBytes,
                                                     unsigned long long BrokerBytes) {
  return AdmissionPoolDemandSegmentBytesReserve(RamBytes, WindowBytes, BrokerBytes,
                                                ADMISSION_POOL_DEMAND_APERTURE_RESERVE);
}

unsigned long long AdmissionPoolDemandSegmentBytesReserve(
    unsigned long long RamBytes, unsigned long long WindowBytes,
    unsigned long long BrokerBytes, unsigned long long ApertureReserve) {
  return AdmissionPoolDemandSegmentBytesShare(
      RamBytes, WindowBytes, BrokerBytes, ApertureReserve,
      AdmissionPoolGraphicsShareBytes(RamBytes, 0));
}

void AdmissionPoolGraphicsPolicyDefault(ADMISSION_POOL_GRAPHICS_POLICY *Policy) {
  if (Policy == 0) return;
  Policy->Percent = ADMISSION_POOL_POLICY_PERCENT;
  Policy->MaxPercent = ADMISSION_POOL_POLICY_MAX_PERCENT;
  Policy->CpuOnlyMiB = ADMISSION_POOL_POLICY_CPU_ONLY_MIB;
  Policy->WrittenAfterBoot = 0u;
}

/* floor(Bytes * Percent / 100) without overflow (Percent <= 100). */
static unsigned long long PercentOf(unsigned long long Bytes, unsigned int Percent) {
  return Bytes / 100u * Percent + Bytes % 100u * Percent / 100u;
}

unsigned long long AdmissionPoolGraphicsShareBytes(
    unsigned long long RamBytes, const ADMISSION_POOL_GRAPHICS_POLICY *Policy) {
  ADMISSION_POOL_GRAPHICS_POLICY defaults;
  unsigned int percent, max;
  unsigned long long cpu_only, low, above, share;
  if (Policy == 0) {
    AdmissionPoolGraphicsPolicyDefault(&defaults);
    Policy = &defaults;
  }
  /* dxgmms2 0xaa5a0-0xaa628: P in [5, 100]; M = MAX(P, MIN(Max, 100)). */
  percent = Policy->Percent;
  if (percent < ADMISSION_POOL_POLICY_MIN_PERCENT)
    percent = ADMISSION_POOL_POLICY_MIN_PERCENT;
  if (percent > 100u) percent = 100u;
  max = Policy->MaxPercent < 100u ? Policy->MaxPercent : 100u;
  if (max < percent) max = percent;
  cpu_only = (unsigned long long)Policy->CpuOnlyMiB << 20;
  /* dxgmms2 0x74924-0x74960. */
  low = PercentOf(RamBytes, percent);
  above = RamBytes > cpu_only ? RamBytes - cpu_only : 0u;
  share = above > low ? above : low;
  if (share > PercentOf(RamBytes, max)) share = PercentOf(RamBytes, max);
  return share;
}

unsigned long long AdmissionPoolDemandShareBytes(
    unsigned long long RamBytes, const ADMISSION_POOL_GRAPHICS_POLICY *Policy,
    unsigned int PoolPercent) {
  unsigned long long builtin = AdmissionPoolGraphicsShareBytes(RamBytes, 0);
  unsigned long long os, want;
  if (PoolPercent == ADMISSION_POOL_PERCENT_KILL || Policy == 0) return builtin;
  os = AdmissionPoolGraphicsShareBytes(RamBytes, Policy);
  /* VidMm may still hold the values the key had at boot: never more than
   * the default share then (a lowered value is still honoured). */
  if (Policy->WrittenAfterBoot && os > builtin) os = builtin;
  want = PercentOf(RamBytes, PoolPercent < 100u ? PoolPercent : 100u);
  if (want < builtin) want = builtin;
  return want < os ? want : os;
}

unsigned long long AdmissionPoolDemandSegmentBytesShare(
    unsigned long long RamBytes, unsigned long long WindowBytes,
    unsigned long long BrokerBytes, unsigned long long ApertureReserve,
    unsigned long long ShareBytes) {
  unsigned long long broker = BrokerBytes ? BrokerBytes
                                          : ADMISSION_POOL_DEMAND_BROKER_BYTES;
  unsigned long long cap = broker > ADMISSION_POOL_DEMAND_BROKER_RESERVE
                               ? broker - ADMISSION_POOL_DEMAND_BROKER_RESERVE : 0u;
  unsigned long long bytes;
  /* The segment must stay below VidMm's share by its 8 MiB margin. */
  if (ApertureReserve < ADMISSION_POOL_POLICY_SEGMENT_MARGIN)
    ApertureReserve = ADMISSION_POOL_POLICY_SEGMENT_MARGIN;
  if (WindowBytes < cap) cap = WindowBytes;
  if (RamBytes == 0u) {
    bytes = ADMISSION_POOL_DEMAND_DEFAULT_BYTES;
  } else {
    if (ShareBytes <= ApertureReserve) return 0u;
    bytes = ShareBytes - ApertureReserve;
  }
  if (bytes > cap) bytes = cap;
  bytes &= ~(ADMISSION_POOL_DEMAND_SIZE_STEP - 1u);
  return bytes < ADMISSION_POOL_DEMAND_MIN_BYTES ? 0u : bytes;
}

unsigned long long AdmissionPoolPressureBudget(unsigned long long RequestedMs) {
  return RequestedMs < ADMISSION_POOL_PRESSURE_MAX_BUDGET_MS ?
      RequestedMs : ADMISSION_POOL_PRESSURE_MAX_BUDGET_MS;
}

unsigned long long AdmissionPoolPressureGrant(ADMISSION_POOL_PRESSURE *Pressure,
                                              unsigned long long NowMs,
                                              int *InWindow) {
  *InWindow = 0;
  if (Pressure == 0 || Pressure->BudgetMs == 0u) return 0u;
  if (NowMs >= Pressure->FastFailUntilMs) return Pressure->BudgetMs;
  *InWindow = 1;
  if (Pressure->WindowStepsLeft == 0u) {
    ++Pressure->FastFails;
    return 0u;
  }
  --Pressure->WindowStepsLeft;
  ++Pressure->WindowWaits;
  return Pressure->BudgetMs < ADMISSION_POOL_PRESSURE_STEP_MS ?
      Pressure->BudgetMs : ADMISSION_POOL_PRESSURE_STEP_MS;
}

unsigned long long AdmissionPoolPressureNextWait(unsigned long long GrantMs,
                                                 unsigned long long ChargedMs) {
  unsigned long long left;
  if (ChargedMs >= GrantMs) return 0u;
  left = GrantMs - ChargedMs;
  return left < ADMISSION_POOL_PRESSURE_STEP_MS ? left :
                                                  ADMISSION_POOL_PRESSURE_STEP_MS;
}

void AdmissionPoolPressureDone(ADMISSION_POOL_PRESSURE *Pressure,
                               unsigned long long NowMs,
                               unsigned long long ChargedMs,
                               unsigned long long WallMs, int InWindow,
                               int Reserved, int Dropped) {
  if (Pressure == 0 || ChargedMs == 0u) return;
  ++Pressure->Waits;
  Pressure->WaitMs += WallMs;
  if (WallMs > Pressure->WaitMsMax) Pressure->WaitMsMax = WallMs;
  if (Reserved) {
    ++Pressure->Recovered;
    if (Dropped) ++Pressure->DropRetries;
    else Pressure->FastFailUntilMs = 0u;
  } else if (!InWindow) {
    ++Pressure->TimedOut;
    Pressure->FastFailUntilMs = NowMs + ADMISSION_POOL_PRESSURE_FAST_FAIL_MS;
    Pressure->WindowStepsLeft = ADMISSION_POOL_PRESSURE_WINDOW_STEPS;
  }
}

unsigned long long AdmissionPoolDemandRestartBytes(
    unsigned long long SegmentBytes, unsigned long long ShareBytes,
    unsigned long long PreviousBytes) {
  unsigned long long cap;
  if (PreviousBytes == 0u) return SegmentBytes;
  if (ShareBytes <= PreviousBytes ||
      ShareBytes - PreviousBytes <= ADMISSION_POOL_POLICY_SEGMENT_MARGIN)
    return 0u;
  cap = ShareBytes - PreviousBytes - ADMISSION_POOL_POLICY_SEGMENT_MARGIN;
  cap -= cap % ADMISSION_POOL_DEMAND_SIZE_STEP;
  if (SegmentBytes < cap) cap = SegmentBytes;
  return cap < ADMISSION_POOL_DEMAND_MIN_BYTES ? 0u : cap;
}

/* KMD-D1: previous-instance record (see render_pool_demand.h). */
static int AdmissionPoolRestartUsable(const ADMISSION_POOL_RESTART_RECORD *Record,
                                      int Valid, unsigned long long ShareBytes) {
  return Record != 0 && Valid &&
         Record->Version == ADMISSION_POOL_RESTART_RECORD_VERSION &&
         Record->Bytes == (unsigned int)sizeof(*Record) &&
         Record->ShareBytes == ShareBytes;
}

unsigned long long AdmissionPoolRestartPrevious(
    const ADMISSION_POOL_RESTART_RECORD *Record, int Valid,
    unsigned long long ShareBytes, unsigned long long BaseBytes) {
  if (Record == 0) return 0u;
  if (!AdmissionPoolRestartUsable(Record, Valid, ShareBytes)) return BaseBytes;
  return Record->ConfirmedBytes > Record->UnconfirmedMaxBytes
             ? Record->ConfirmedBytes : Record->UnconfirmedMaxBytes;
}

void AdmissionPoolRestartOnStart(ADMISSION_POOL_RESTART_RECORD *Record,
                                 unsigned int State, unsigned long long ShareBytes,
                                 unsigned long long BaseBytes,
                                 unsigned long long Chosen) {
  if (Record == 0) return;
  if (!AdmissionPoolRestartUsable(Record, State == ADMISSION_POOL_RESTART_VALID,
                                  ShareBytes)) {
    Record->Version = ADMISSION_POOL_RESTART_RECORD_VERSION;
    Record->Bytes = (unsigned int)sizeof(*Record);
    Record->ShareBytes = ShareBytes;
    Record->ConfirmedBytes = 0u;
    /* A present but unusable record hid the last budgeted size: keep the
     * conservative base as a floor until an instance confirms. */
    Record->UnconfirmedMaxBytes =
        State == ADMISSION_POOL_RESTART_ABSENT ? 0u : BaseBytes;
    Record->Instances = 0u;
    Record->UnconfirmedStarts = 0u;
  }
  Record->BaseBytes = BaseBytes;
  if (Chosen > Record->UnconfirmedMaxBytes) Record->UnconfirmedMaxBytes = Chosen;
  ++Record->Instances;
  ++Record->UnconfirmedStarts;
}

void AdmissionPoolRestartOnConfirm(ADMISSION_POOL_RESTART_RECORD *Record,
                                   unsigned long long Own) {
  if (Record == 0 || Record->Version != ADMISSION_POOL_RESTART_RECORD_VERSION)
    return;
  Record->ConfirmedBytes = Own;
  Record->UnconfirmedMaxBytes = 0u;
  Record->UnconfirmedStarts = 0u;
}

void AdmissionPoolPageInEncoded(ADMISSION_POOL_PAGE_FLOW *Flow, unsigned long long Bytes) {
  Flow->InFlight += Bytes;
  if (Flow->InFlight > Flow->InFlightMax) Flow->InFlightMax = Flow->InFlight;
  Flow->Need += Bytes;
  if (Flow->Need > Flow->NeedMax) Flow->NeedMax = Flow->Need;
}

void AdmissionPoolPageExecuted(ADMISSION_POOL_PAGE_FLOW *Flow, unsigned long long OutBytes,
                               unsigned long long InBytes) {
  Flow->OutBytes += OutBytes;
  Flow->InBytes += InBytes;
  Flow->InFlight -= InBytes < Flow->InFlight ? InBytes : Flow->InFlight;
  Flow->Need -= OutBytes < Flow->Need ? OutBytes : Flow->Need;
}
