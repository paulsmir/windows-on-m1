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
  return 1;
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

static unsigned long long Reclaim(ADMISSION_POOL_DEMAND *Pool, int Aged,
                                  unsigned long long Now,
                                  unsigned long long Limit,
                                  unsigned long long SkipFirst,
                                  unsigned long long SkipEnd);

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
      Consider(Pool, i);
    }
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
  /* OOM B1 (a): released slots before Windows memory. A page-in (or move)
   * short of the room the held slabs give releases releasable granules
   * elsewhere first - exactly the shortfall, never one of its own range -
   * so it asks Windows only when nothing releasable is left. */
  if (Pool->Ops.Room != 0 && Pool->Candidates != 0u) {
    unsigned long long need = 0u, room;
    for (i = first; i < end; ++i)
      if (!Pool->Granules[i].Committed) ++need;
    if (need != 0u) {
      room = Pool->Ops.Room(Pool->Ops.Context);
      if (room < need) (void)Reclaim(Pool, 0, 0u, need - room, first, end);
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
    ++g->PagingRefs;
    g->IdleSince = 0u;
  } else if (Delta < 0) {
    if (g->PagingRefs == 0u) {
      ++Pool->Stats.RefUnderflows;
      return;
    }
    if (--g->PagingRefs == 0u) Consider(Pool, Offset / G);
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

/* Limit 0: no limit. [SkipFirst, SkipEnd): granules kept as candidates
 * untouched (the range a placement is about to own). */
static unsigned long long Reclaim(ADMISSION_POOL_DEMAND *Pool, int Aged,
                                  unsigned long long Now,
                                  unsigned long long Limit,
                                  unsigned long long SkipFirst,
                                  unsigned long long SkipEnd) {
  unsigned long long read, kept = 0u, released = 0u;
  if (Pool == 0) return 0u;
  for (read = 0u; read < Pool->Candidates; ++read) {
    unsigned long long index = Pool->CandidateList[read];
    ADMISSION_POOL_GRANULE *g = &Pool->Granules[index];
    ADMISSION_POOL_RELEASE result;
    if ((Limit != 0u && released >= Limit) ||
        (index >= SkipFirst && index < SkipEnd)) {
      Pool->CandidateList[kept++] = index;
      continue;
    }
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
  return Reclaim(Pool, 0, 0u, 0u, 0u, 0u);
}

unsigned long long AdmissionPoolDemandReclaimAged(ADMISSION_POOL_DEMAND *Pool,
                                                  unsigned long long Now) {
  return Reclaim(Pool, 1, Now, 0u, 0u, 0u);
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

unsigned long long AdmissionPoolPressureNextWait(ADMISSION_POOL_PRESSURE *Pressure,
                                                 unsigned long long NowMs,
                                                 unsigned long long ChargedMs) {
  unsigned long long left;
  if (Pressure == 0 || Pressure->BudgetMs == 0u ||
      ChargedMs >= Pressure->BudgetMs)
    return 0u;
  /* Only a creation that has not waited yet looks at the window: one that
   * is already waiting keeps its budget. */
  if (ChargedMs == 0u && NowMs < Pressure->FastFailUntilMs) {
    ++Pressure->FastFails;
    return 0u;
  }
  left = Pressure->BudgetMs - ChargedMs;
  return left < ADMISSION_POOL_PRESSURE_STEP_MS ? left :
                                                  ADMISSION_POOL_PRESSURE_STEP_MS;
}

void AdmissionPoolPressureDone(ADMISSION_POOL_PRESSURE *Pressure,
                               unsigned long long NowMs,
                               unsigned long long ChargedMs,
                               unsigned long long WallMs, int Reserved) {
  if (Pressure == 0 || ChargedMs == 0u) return;
  ++Pressure->Waits;
  Pressure->WaitMs += WallMs;
  if (WallMs > Pressure->WaitMsMax) Pressure->WaitMsMax = WallMs;
  if (Reserved) {
    ++Pressure->Recovered;
    Pressure->FastFailUntilMs = 0u;
  } else {
    ++Pressure->TimedOut;
    Pressure->FastFailUntilMs = NowMs + ADMISSION_POOL_PRESSURE_FAST_FAIL_MS;
  }
}

void AdmissionPoolDrillDecode(ADMISSION_POOL_DRILL *Drill, unsigned int Value) {
  if (Drill == 0) return;
  Drill->Ordinary = Drill->MustComplete = Drill->ReserveEmpty = Drill->ClearFailed = 0u;
  Drill->Pid = Drill->Skip = 0u;
  Drill->Refusals = Drill->Arms = 0u;
  if ((Value & 0x7f000000u) != 0u) return;
  Drill->Ordinary = Value & 0xffffu;
  Drill->MustComplete = (Value >> 16) & 0xffu;
  Drill->ReserveEmpty = Drill->MustComplete != 0u && (Value & 0x80000000u) != 0u ? 1u : 0u;
}

void AdmissionPoolDrillArmOnce(ADMISSION_POOL_DRILL *Drill, unsigned int Value,
                               unsigned int Pid, unsigned int Skip,
                               ADMISSION_POOL_DRILL_CLEAR Clear, void *Context) {
  unsigned long long refusals, arms;
  if (Drill == 0) return;
  /* C2: the cumulative counts survive every arm. */
  refusals = Drill->Refusals;
  arms = Drill->Arms;
  AdmissionPoolDrillDecode(Drill, 0u);
  Drill->Refusals = refusals;
  Drill->Arms = arms;
  if (Value == 0u) return;
  /* Consume, then arm: the stored value is gone before a count exists. */
  if (Clear == 0 || Clear(Context) == 0) {
    Drill->ClearFailed = 1u;
    return;
  }
  AdmissionPoolDrillDecode(Drill, Value);
  Drill->Pid = Pid;
  Drill->Skip = Skip;
  Drill->Refusals = refusals;
  Drill->Arms = arms + 1u;
}

int AdmissionPoolDrillAdopt(ADMISSION_POOL_DRILL *Drill, const ADMISSION_POOL_DRILL *Fresh) {
  if (Drill == 0 || Fresh == 0 || AdmissionPoolDrillPending(Drill) != 0u) return 0;
  if (Fresh->ClearFailed != 0u) {
    Drill->ClearFailed = 1u;
    return 1;
  }
  if (Fresh->Arms == 0u) return 0;
  Drill->Ordinary = Fresh->Ordinary;
  Drill->MustComplete = Fresh->MustComplete;
  Drill->ReserveEmpty = Fresh->ReserveEmpty;
  Drill->Pid = Fresh->Pid;
  Drill->Skip = Fresh->Skip;
  Drill->ClearFailed = 0u;
  Drill->Arms += Fresh->Arms;
  return 1;
}

void AdmissionPoolDrillPollArmOnce(ADMISSION_POOL_DRILL *Drill, unsigned int Value,
                                   ADMISSION_POOL_DRILL_CLEAR Clear, void *Context) {
  if (Drill == 0) return;
  Drill->PollEnabled = Drill->PollClearFailed = 0u;
  if (Value != 1u) return;
  /* Consume, then enable: the stored 1 is gone before the poll exists. */
  if (Clear == 0 || Clear(Context) == 0) {
    Drill->PollClearFailed = 1u;
    return;
  }
  Drill->PollEnabled = 1u;
}

unsigned long long AdmissionPoolDrillReceiptPending(const ADMISSION_POOL_DRILL *Drill) {
  if (Drill == 0) return 0ULL;
  return (unsigned long long)AdmissionPoolDrillPending(Drill) |
         (Drill->ClearFailed != 0u ? ADMISSION_POOL_DRILL_PENDING_CLEAR_FAILED : 0ULL) |
         (Drill->PollEnabled != 0u ? ADMISSION_POOL_DRILL_PENDING_POLL_ENABLED : 0ULL) |
         (Drill->PollClearFailed != 0u ? ADMISSION_POOL_DRILL_PENDING_POLL_CLEAR_FAILED : 0ULL) |
         ((Drill->Arms & ADMISSION_POOL_DRILL_PENDING_ARMS_MASK)
          << ADMISSION_POOL_DRILL_PENDING_ARMS_SHIFT);
}

unsigned int AdmissionPoolDrillTake(ADMISSION_POOL_DRILL *Drill, int MustComplete,
                                    unsigned int ProcessId) {
  unsigned int result = ADMISSION_POOL_DRILL_FLOOR;
  if (Drill == 0) return 0u;
  /* C3: only a reservation the drill could refuse is matched, skipped or
   * counted. */
  if ((MustComplete ? Drill->MustComplete : Drill->Ordinary) == 0u) return 0u;
  if (Drill->Pid != 0u && Drill->Pid != ProcessId) return 0u;
  if (Drill->Skip != 0u) {
    --Drill->Skip;
    return 0u;
  }
  if (!MustComplete) {
    --Drill->Ordinary;
    return result;
  }
  if (Drill->ReserveEmpty) result |= ADMISSION_POOL_DRILL_RESERVE_EMPTY;
  if (--Drill->MustComplete == 0u) Drill->ReserveEmpty = 0u;
  return result;
}

unsigned int AdmissionPoolDrillPending(const ADMISSION_POOL_DRILL *Drill) {
  if (Drill == 0) return 0u;
  return Drill->Ordinary | (Drill->MustComplete << 16) |
         (Drill->ReserveEmpty ? 0x80000000u : 0u);
}

void AdmissionPoolLowSpanSample(ADMISSION_POOL_LOW_SPAN *Span, unsigned int Low,
                                int Refusal, unsigned long long NowMs) {
  if (Span == 0) return;
  if (Low == 1u) {
    if (Refusal) {
      ++Span->SetCount;
      if (!Span->Open) {
        Span->Open = 1u;
        Span->OpenSinceMs = NowMs;
      }
    }
    if (Span->Open) Span->LastSetMs = NowMs;
  } else if (Low == 0u && Span->Open) {
    unsigned long long ms = NowMs > Span->OpenSinceMs ? NowMs - Span->OpenSinceMs : 0u;
    if (ms > Span->LongestSetMs) Span->LongestSetMs = ms;
    Span->Open = 0u;
    Span->OpenSinceMs = 0u;
    Span->LastClearMs = NowMs;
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

unsigned long long AdmissionPoolRestartStart(
    ADMISSION_POOL_RESTART_RECORD *Record, unsigned int State,
    unsigned long long ShareBytes, unsigned long long BaseBytes,
    unsigned long long *PreviousBytes) {
  unsigned long long previous = AdmissionPoolRestartPrevious(
      State == ADMISSION_POOL_RESTART_ABSENT ? 0 : Record,
      State == ADMISSION_POOL_RESTART_VALID, ShareBytes, BaseBytes);
  unsigned long long chosen =
      AdmissionPoolDemandRestartBytes(BaseBytes, ShareBytes, previous);
  if (PreviousBytes != 0) *PreviousBytes = previous;
  /* A 0-byte instance is recorded too (F1): Chosen 0 raises nothing, so an
   * unconfirmed 0 keeps the older budget as Previous until it confirms. */
  AdmissionPoolRestartOnStart(Record, State, ShareBytes, BaseBytes, chosen);
  return chosen;
}

int AdmissionPoolRestartConfirmBytes(int StartWritten,
                                     unsigned long long PoolBytes,
                                     unsigned long long *Own) {
  if (Own == 0 || (!StartWritten && PoolBytes == 0u)) return 0;
  *Own = PoolBytes;
  return 1;
}
